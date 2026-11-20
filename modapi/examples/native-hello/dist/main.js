// Built from src/main.ts by longshot-mod build (typescript 7.0.2). Do not edit: change the source and build again.
// Native Hello's script: it calls the add() its C exports (native/hello.c) through longshot/native, and logs the result.
// The C itself logs when it loads, counts the frames and the actors' updates, and says so every 600 frames. The
// script is TypeScript, built to dist/ by `longshot-mod build`; the C stays C, compiled by the player's build.
import { ModCallError } from "longshot";
import { call } from "longshot/native";
import log from "longshot/log";
try {
    log.info(`add(2, 3) = ${call("add", [2, 3])}`);
}
catch (e) {
    if (!(e instanceof ModCallError)) // (its native code is off, or was not built; anything else is a fault)
        throw e;
    log.warn(`no native add(): ${e.message}`);
}
