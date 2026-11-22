// The content module (mod.json's "content"): what the mod adds to the game before it starts. A gem copied from the blue
// rupee (a name in every language), a pot placed in Kokiri Forest (seven-rupee's place), and a text of its own.

import { actor, item, place, text } from "longshot/content";
import log from "longshot/log";

const gem = item({ id: "Gem", from: "Obj_Rupee_Blue", name: { en: "Feature Gem", fr: "Gemme de test" },
  description: { en: "A gem the feature tests give." }, pouch: { BundleActorNum: 1 } });
const pot = actor({ id: "Pot", from: "Obj_Pot_A_01" });
const at = place({ id: "Pot1", map: "KokiriForest", age: "child", actor: pot, position: [-77, 117, -4], rotation: [0, 45, 0] });
const hello = text({ file: "ActorMsg/PouchContent.msbt", label: "FeatureHello", text: { en: "Hello from the feature tests" } });
log.info(`content: ${gem}, ${pot} at ${at}, text ${hello}`);
