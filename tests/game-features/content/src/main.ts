// Feature tests: longshot/content. The entry reads back what the content module added (its gem's name, its text) with
// content.read, and grants the gem by its id (":Gem").

import { read } from "longshot/content";
import { grant, granted } from "longshot/items";
import log from "longshot/log";

read.actorName(":Gem").then((n) => log.info(`gem's name: ${n}`), (e) => log.info(`gem's name failed: ${e}`));
read.text("ActorMsg/PouchContent.msbt", "FeatureHello").then((t) => log.info(`text: ${t}`), (e) => log.info(`text failed: ${e}`));
log.info(`grant: ${grant(":Gem", { key: "feature-gem" })}`);
granted.on((e) => log.info(`granted ${e.item}`));
