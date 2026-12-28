// SPDX-License-Identifier: AGPL-3.0-or-later
import { execFileSync } from "node:child_process";
import { rmSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { hostC } from "../../../host/testing.ts";
import { tmpDir } from "../../../host/leftovers.ts";

const { after, test } = hostC;
const HERE = dirname(fileURLToPath(import.meta.url));
const TMP = tmpDir("headphones-");
after(() => rmSync(TMP, { recursive: true, force: true }));

const run = (name: string) => {
  const bin = join(TMP, name);
  execFileSync("cc", ["-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-std=gnu11", "-o", bin, resolve(HERE, `${name}_test.c`), resolve(HERE, "../avrcp.c"), "-lm"]);
  execFileSync(bin, { stdio: "inherit" });
};

test("saved headphones, names from the air and SBC capabilities", () => run("devices"));
test("a clip's sound track, damaged clips, and keeping in step with the player", () => run("clip"));
