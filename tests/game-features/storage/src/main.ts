// Feature tests: longshot/storage. Its three scopes: global (the starts counted on this PC), profile (a note kept per
// mod list) and save (the frames of play this playthrough, committed with the game's save); keys, sizes, the data
// version, the slot, save.loaded.

import { global, profile, save } from "longshot/storage";
import { update } from "longshot/game";
import log from "longshot/log";

const starts = (typeof global.get("starts") === "number" ? global.get("starts") as number : 0) + 1;
global.set("starts", starts);
if (!profile.has("note"))
  profile.set("note", "kept per mod list");
if (global.dataVersion() === 0)
  global.setDataVersion(1);
log.info(`storage: starts ${starts}, keys ${global.keys().join(",")}, ${global.usedBytes() > 0 ? "some" : "no"} bytes, data ${global.dataVersion()}`);

save.loaded.on(() => log.info(`save loaded: slot ${save.slot()}, played ${save.get("played") ?? 0}`));
let told = false;
update.on(() => {
  if (save.slot() === null)
    return;
  const played = (typeof save.get("played") === "number" ? save.get("played") as number : 0) + 1;
  save.set("played", played);
  if (!told) {
    told = true;
    log.info(`save: slot ${save.slot()}, keys ${save.keys().join(",")}`);
  }
});
