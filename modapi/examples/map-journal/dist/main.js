// Built from src/main.ts by longshot-mod build (typescript 7.0.2). Do not edit: change the source and build again.
// Map Journal: the game's moments (docs/modding/game-events.md), each heard when it happens instead of found by reading
// the state every frame.
//
//  - mapLoading and mapLoaded: a line for each map entered, with the map left and how long the load took;
//  - saveWriting: a line when the game saves, naming the maps entered since the last save;
//  - flagChanged: Link's life and rupees watched by name (the game reads only the flags some listener names, once a
//    frame), a line when he loses a heart or more at once, or gains 50 rupees or more;
//  - paused: a line when the game's own pause menu (or a mod's pause) holds it, and how long it held;
//  - textShown, where the build has it (not yet: has() says false) and the player granted the optional state.write:
//    runs of spaces in the texts shown made one.
//
// TypeScript, built to dist/main.js by `longshot-mod build`. The flags are the game's own names, as the host's source
// has them.
import { has, UnknownNameError } from "longshot";
import { flagChanged, frame, mapLoaded, mapLoading, paused, saveWriting, textShown } from "longshot/game";
import log from "longshot/log";
import permissions from "longshot/permissions";
let time = 0;
frame.on((f) => {
    time += f.dt;
});
/** When the load under way began (real seconds), or null. */
let loadStart = null;
/** The maps entered since the last save. */
let since = [];
mapLoading.on(() => {
    loadStart = time;
});
mapLoaded.on((e) => {
    const took = loadStart === null ? "" : ` (${(time - loadStart).toFixed(1)} s)`;
    loadStart = null;
    since.push(e.map);
    log.info(`entered ${e.map}${e.from === null ? "" : ` from ${e.from}`}${took}`);
});
if (has("game.saveWriting"))
    saveWriting.on(() => {
        const n = since.length;
        log.info(`saved: ${n} map${n === 1 ? "" : "s"} since the last save${n ? `: ${since.join(", ")}` : ""}`);
        since = [];
    });
/** When the pause under way began (real seconds), or null. */
let pauseStart = null;
if (has("game.paused"))
    paused.on((e) => {
        if (e.paused && pauseStart === null) {
            pauseStart = time;
            log.info(`paused (${e.game ? "the game's menu" : "a mod"})`);
        }
        else if (!e.paused && pauseStart !== null) {
            log.info(`running again after ${(time - pauseStart).toFixed(1)} s`);
            pauseStart = null;
        }
    });
// One listener a flag: what it is told of is what it names, and nothing else is read
const WATCH = [
    ["PlayerStatus.Life", (e) => (e.previous - e.value >= 4 ? `ouch: ${e.previous - e.value} quarter hearts at once` : null)],
    ["PlayerStatus.CurrentRupee", (e) => (e.value - e.previous >= 50 ? `rich: +${e.value - e.previous} rupees` : null)],
];
for (const [flag, say] of WATCH) {
    try {
        flagChanged.on((e) => {
            const line = say(e);
            if (line)
                log.info(line);
        }, { flag });
    }
    catch (err) {
        if (!(err instanceof UnknownNameError))
            throw err;
        log.warn(`map-journal: this build has no flag ${flag}`); // (refused at on(): the game's list does not have it)
    }
}
if (has("game.textShown") && permissions.has("state.write"))
    textShown((draft) => {
        draft.text = draft.text.replace(/ {2,}/g, " ");
    });
