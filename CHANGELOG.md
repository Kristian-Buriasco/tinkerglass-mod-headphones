# Changelog

## 0.4.1

- Built with SDK 1.6.0, the version the tinkerglass mod review accepts. For that, one call that newer SDKs added is gone: when you leave the app during a scan or while it connects, its window can stay a moment longer.
- The description says that turning Bluetooth off when a drone connects is not tested yet.
- README: using it next to the Jellyfin mod.

## 0.4.0

First public release (alpha).

- Scan for Bluetooth headphones, pair, choose and forget them, and play a test melody.
- Album clips recorded with AAC sound play in the headphones.
- The goggles' beeps play in the headphones while they are connected.
- Settings: Stay connected, Beeps in the headphones, Headphone volume.
- One background process keeps the connection, so opening the app no longer drops it.
- Headphones that start silent for a new source are turned up once.

Not tried yet: headphones other than AirPods Pro, and Bluetooth turning off when a drone connects.
