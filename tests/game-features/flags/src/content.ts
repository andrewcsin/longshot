// A flag of the mod's own in the game's flag list (content.flag): not saved, back to its default when the game's resets
// set it so (no reset bits: none).

import { flag } from "longshot/content";
import log from "longshot/log";

log.info(`flag: ${flag({ id: "Seen", kind: "bool" })}`);
