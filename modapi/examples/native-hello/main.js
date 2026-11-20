// Native Hello's script: it calls the add() its C exports (native/hello.c) through longshot/native, and logs the result.
// The C itself logs when it loads, counts the frames and the actors' updates, and says so every 600 frames. Plain
// JavaScript: no build step.

import { call } from "longshot/native";
import log from "longshot/log";

try {
  log.info(`add(2, 3) = ${call("add", [2, 3])}`);
} catch (e) {   // (a ModCallError: its native code is off, or was not built)
  log.warn(`no native add(): ${e.message}`);
}
