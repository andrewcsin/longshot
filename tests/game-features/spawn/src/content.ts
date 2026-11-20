// The mod's flags in the game's flag list (content.flag), which its tests set to ask for each step: in the game a test's
// game.setFlag is game.flags.set, and the game has only the names in its list. Their game names are the mod's word, "M"
// and the FNV-1a 32 of "features/spawn" (Ma405dbba), then the id: main.ts and the tests name them so.

import { flag } from "longshot/content";
import log from "longshot/log";

const ask = flag({ id: "Ask", kind: "int" });
const type = flag({ id: "Type", kind: "int" });
const remove = flag({ id: "Remove", kind: "int" });
log.info(`flags: ${ask}, ${type}, ${remove}`);
