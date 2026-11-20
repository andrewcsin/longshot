// Seven Rupee's script: gives Link one seven rupee, once (its key is kept, so a later start does not give it again).
// ":Rupee7" is this mod's own item by its id; "local/seven-rupee:Rupee7" names it from another mod.

import { grant } from "longshot/items";
import log from "longshot/log";

if (grant(":Rupee7", { key: "welcome" }) === "queued")
  log.info("a seven rupee is on its way");
