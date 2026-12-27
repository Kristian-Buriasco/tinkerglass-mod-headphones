/*
 * Sends sound to headphones: AVDTP signalling and RTP packets of SBC, encoded with DJI's own libsbc.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "bt.h"
#include "tgc.h"

enum { DISCOVER = 1, GET_CAPS = 2, SET_CONFIG = 3, OPEN = 6, START = 7, CLOSE = 8, SUSPEND = 9, ABORT = 10, GET_ALL_CAPS = 12, DELAY = 13 };
enum { OUR_SEP = 1, SAMPLES = 128, PER_PACKET = 5, BITPOOL = 37, FRAME_MAX = 12 + 2 * BITPOOL };

/* libsbc.so's sbc_t, with room to spare */
typedef struct { unsigned long flags; uint8_t freq, blocks, subbands, mode, alloc, bitpool, endian; void *priv, *base; uint8_t spare[64]; } sbc;

static int connect_to(const device *d, int psm, int ms, char *err, size_t en)
{
    struct { uint16_t family, psm; uint8_t addr[6]; uint16_t cid; uint8_t type; } a = { .family = AF_BLUETOOTH, .psm = (uint16_t)psm };
    const uint8_t security[2] = { 2, 0 };       /* encrypted with the saved key */
    int e = 0;
    socklen_t el = sizeof e;
    memcpy(a.addr, d->addr, 6);
    const int fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0 || setsockopt(fd, 274, 4, security, sizeof security)) e = errno;
    else if (connect(fd, (struct sockaddr *)&a, sizeof a) && errno != EINPROGRESS) e = errno;
    else if (!bt_wait(fd, POLLOUT, ms)) e = ETIMEDOUT;
    else getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el);
    if (!e) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK); return fd; }
    if (fd >= 0) close(fd);
    return bt_fail(err, en, e == EHOSTDOWN || e == ETIMEDOUT ? "No answer. Wear them and turn off Bluetooth on your phone." :
                   e == EACCES || e == ECONNREFUSED ? "They refused. Forget them and pair again." : "Connection: %s", strerror(e));
}

/* ---- the headphones' own volume (AVRCP), 0-127. AirPods start at 0 for a source that never sets it. ---- */

enum { REMOTE_PSM = 23, SET_VOLUME = 0x50, NOTIFY = 0x31, VOLUME_CHANGED = 0x0d, LOW = 13, AUDIBLE = 51 };

static int remote_ask(int fd, int type, int pdu, const uint8_t *arg, int len)
{
    uint8_t q[20] = { 0, 0x11, 0x0e, (uint8_t)type, 0x48, 0, 0, 0x19, 0x58, (uint8_t)pdu, 0, 0, (uint8_t)len };
    memcpy(q + 13, arg, (size_t)len);
    return write(fd, q, (size_t)len + 13) == len + 13 ? 0 : -1;
}

/* Reads one message; -1 when the channel is gone */
static int remote_read(int fd)
{
    uint8_t b[672];
    const int n = (int)read(fd, b, sizeof b);
    if (n <= 0) return -1;
    if (n < 6) return 0;
    if (!(b[0] & 2)) {                       /* a command of theirs: not implemented */
        b[0] |= 2;
        b[3] = 8;
        return write(fd, b, (size_t)n) == n ? 0 : -1;
    }
    /* Only the volume at the start (interim answer): turning it down later is the user's choice */
    if (n < 15 || b[3] != 0x0f || b[9] != NOTIFY || b[13] != VOLUME_CHANGED || (b[14] & 127) >= LOW) return 0;
    tgc_log('I', "kb_headphones", "their volume was %d of 127: raised to %d", b[14] & 127, AUDIBLE);
    return remote_ask(fd, 0, SET_VOLUME, (uint8_t[]){ AUDIBLE }, 1);
}

/* Reads one control message. A request of theirs is answered: 0, or -1 when it ends the playback. Else its length. */
static int control(int fd, uint8_t *b, int max)
{
    static const uint8_t caps[] = { 1, 0, 7, 6, 0, 0, 0x22, 0x15, 2, BITPOOL };
    const int n = (int)read(fd, b, (size_t)max);
    if (n < 2) return -1;
    if (b[0] & 3) return n;
    uint8_t r[16] = { b[0] | 2, b[1] };
    size_t len = 2;
    if (b[1] == DISCOVER) { r[2] = OUR_SEP << 2; len = 4; }
    else if (b[1] == GET_CAPS || b[1] == GET_ALL_CAPS) { memcpy(r + 2, caps, sizeof caps); len += sizeof caps; }
    else if (b[1] != DELAY && b[1] != CLOSE && b[1] != SUSPEND && b[1] != ABORT) r[0] = b[0] | 1;
    if (write(fd, r, len) != (ssize_t)len) return -1;
    return b[1] == CLOSE || b[1] == SUSPEND || b[1] == ABORT ? -1 : 0;
}

/* Returns the length of what they accepted with (in b, from byte 2), or -1 */
static int request(int fd, int signal, const uint8_t *arg, int len, uint8_t *b, int max)
{
    static uint8_t label;
    uint8_t q[32];
    label = (label + 1) & 15;
    q[0] = (uint8_t)(label << 4);
    q[1] = (uint8_t)signal;
    memcpy(q + 2, arg, (size_t)len);
    if (write(fd, q, (size_t)len + 2) != len + 2) return -1;
    while (bt_wait(fd, POLLIN, 8000)) {
        const int n = control(fd, b, max);
        if (n < 0) return -1;
        if (n && b[0] >> 4 == label && b[1] == signal) return (b[0] & 0x0f) == 2 ? n - 2 : -1;
    }
    return -1;
}

static int64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}

int a2dp_play(const device *d, int (*next)(int16_t *pcm), char *err, size_t en)
{
    void *lib = dlopen("libsbc.so", RTLD_NOW);
    int (*init)(sbc *, unsigned long) = lib ? (int (*)(sbc *, unsigned long))dlsym(lib, "sbc_init") : NULL;
    ssize_t (*encode)(sbc *, const void *, size_t, void *, size_t, ssize_t *) =
        lib ? (ssize_t (*)(sbc *, const void *, size_t, void *, size_t, ssize_t *))dlsym(lib, "sbc_encode") : NULL;
    void (*finish)(sbc *) = lib ? (void (*)(sbc *))dlsym(lib, "sbc_finish") : NULL;
    sbc s = { 0 };
    uint8_t b[672], seps[64];
    int media = -1, remote = -1, rc = -1, sep = 0, bitpool = 0;
    if (!init || !encode || !finish || init(&s, 0)) return bt_fail(err, en, "The goggles' sound encoder is missing");
    const int fd = connect_to(d, 25, 20000, err, en);
    if (fd < 0) { finish(&s); return -1; }

    bt_fail(err, en, "They do not accept sound from the goggles");
    int n = request(fd, DISCOVER, NULL, 0, b, sizeof b);
    if (n > (int)sizeof seps) n = sizeof seps;
    if (n > 0) memcpy(seps, b + 2, (size_t)n);
    for (int i = 0; i + 1 < n && !bitpool; i += 2) {
        if ((seps[i] & 2) || seps[i + 1] >> 4 || !(seps[i + 1] & 8)) continue;    /* in use, not audio, not a sink */
        sep = seps[i] & 0xfc;
        const int c = request(fd, GET_CAPS, (uint8_t[]){ (uint8_t)sep }, 1, b, sizeof b);
        bitpool = c > 0 ? sbc_bitpool(b + 2, c) : 0;
    }
    if (!bitpool) goto out;
    if (bitpool > BITPOOL) bitpool = BITPOOL;
    /* 44.1 kHz, stereo, 16 blocks, 8 subbands, loudness */
    if (request(fd, SET_CONFIG, (uint8_t[]){ (uint8_t)sep, OUR_SEP << 2, 1, 0, 7, 6, 0, 0, 0x22, 0x15, 2, (uint8_t)bitpool }, 12, b, sizeof b) < 0 ||
        request(fd, OPEN, (uint8_t[]){ (uint8_t)sep }, 1, b, sizeof b) < 0) goto out;
    if ((media = connect_to(d, 25, 20000, err, en)) < 0) goto out;
    if (request(fd, START, (uint8_t[]){ (uint8_t)sep }, 1, b, sizeof b) < 0) goto out;

    char ignored[64];
    remote = connect_to(d, REMOTE_PSM, 3000, ignored, sizeof ignored);
    if (remote >= 0) remote_ask(remote, 3, NOTIFY, (uint8_t[]){ VOLUME_CHANGED, 0, 0, 0, 0 }, 5);
    s.freq = 2; s.blocks = 3; s.subbands = 1; s.mode = 2; s.alloc = 0; s.bitpool = (uint8_t)bitpool;
    const size_t frame = 12 + 2 * (size_t)bitpool;
    const int64_t t0 = now_us();
    int16_t pcm[PER_PACKET * SAMPLES * 2];
    bt_fail(err, en, "The connection dropped");
    for (uint32_t seq = 0; !bt_stop && next(pcm); seq++) {
        const uint32_t ts = seq * PER_PACKET * SAMPLES;
        uint8_t p[13 + FRAME_MAX * PER_PACKET] = { 0x80, 96, (uint8_t)(seq >> 8), (uint8_t)seq, (uint8_t)(ts >> 24), (uint8_t)(ts >> 16),
                                                   (uint8_t)(ts >> 8), (uint8_t)ts, 0, 0, 0, 1, PER_PACKET };
        for (size_t i = 0; i < PER_PACKET; i++) {
            ssize_t w = 0;
            if (encode(&s, pcm + i * SAMPLES * 2, SAMPLES * 4, p + 13 + i * frame, frame, &w) != SAMPLES * 4 || w != (ssize_t)frame) goto out;
        }
        const size_t len = 13 + PER_PACKET * frame;
        if (!bt_wait(media, POLLOUT, 3000) || write(media, p, len) != (ssize_t)len) goto out;
        struct pollfd c = { fd, POLLIN, 0 };
        b[1] = 0;
        if (poll(&c, 1, 0) > 0 && control(fd, b, sizeof b) < 0) {
            if (b[1]) bt_fail(err, en, "The headphones ended it (%d)", b[1]);
            goto out;
        }
        if (remote >= 0 && poll(&(struct pollfd){ remote, POLLIN, 0 }, 1, 0) > 0 && remote_read(remote) < 0) { close(remote); remote = -1; }
        const int64_t wait = t0 + (int64_t)(seq + 1) * PER_PACKET * SAMPLES * 1000000 / 44100 - now_us();
        if (wait > 0) usleep((useconds_t)wait);
    }
    request(fd, CLOSE, (uint8_t[]){ (uint8_t)sep }, 1, b, sizeof b);
    err[0] = 0;
    rc = 0;
out:
    if (remote >= 0) close(remote);
    if (media >= 0) close(media);
    close(fd);
    finish(&s);
    return rc;
}
