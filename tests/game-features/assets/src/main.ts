// Feature tests: the mod's assets. The entry reads back what the game made of its cucco: the model project its ModelInfo
// names (the skin's) and its AnimationResources (the mod's clip first).

import { read } from "longshot/content";
import log from "longshot/log";

type Row = { readonly [key: string]: unknown };
read.component(":Red", "ModelInfo").then((v) => log.info(`model: ${String((v as Row | null)?.ModelProjectName)}`),
  (e) => log.info(`model failed: ${e}`));
read.component(":Red", "Animation").then((v) => {
  const list = (v as Row | null)?.AnimationResources;
  log.info(`anims: ${Array.isArray(list) ? list.map((e) => String((e as Row).ModelProjectName)).join(",") : "none"}`);
}, (e) => log.info(`anims failed: ${e}`));
