// The mod's flags in the game's flag list (content.flag), which its tests set to ask for each step: in the game a test's
// game.setFlag is game.flags.set, and the game has only the names in its list. Their game names are the mod's word, "M"
// and the FNV-1a 32 of "features/attach" (Mc2887b0a), then the id: main.ts and the tests name them so.

import { flag } from "longshot/content";
import log from "longshot/log";

const ask = flag({ id: "Ask", kind: "int" });
const bone = flag({ id: "Bone", kind: "int" });
const detach = flag({ id: "Detach", kind: "int" });
const answer = flag({ id: "Answer", kind: "int" });
const found = flag({ id: "Found", kind: "int" });
const child = flag({ id: "Child", kind: "int" });
log.info(`flags: ${ask}, ${bone}, ${detach}, ${answer}, ${found}, ${child}`);
