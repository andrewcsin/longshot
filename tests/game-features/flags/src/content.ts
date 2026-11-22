// Flags of the mod's own in the game's flag list (content.flag): not saved, back to their defaults when the game's resets
// set them so (no reset bits: none). "Sung" is bound to the ocarina: Longshot sets it as each song is recognised.

import { flag } from "longshot/content";
import log from "longshot/log";

log.info(`flag: ${flag({ id: "Seen", kind: "bool" })}`);
log.info(`bound flag: ${flag({ id: "Sung", kind: "bool", bind: "ocarina.sung" })}`);
