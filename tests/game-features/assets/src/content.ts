// The content module: a cucco of the mod's own wearing the mod's image on its body (content.actor's "skin") and playing
// the mod's "Wait" clip (its "animations": anims/puff.anim.bfres, made by longshot-mod anim from anims/puff.gltf), placed
// in Kokiri Forest (assets/modding/docs/assets.md).

import { actor, place } from "longshot/content";
import log from "longshot/log";

const red = actor({ id: "Red", from: "Animal_Cucco", skin: { Mt_Body_Animal_Cucco_Alb: "skins/red.png" },
  animations: ["anims/puff.anim.bfres"] });
const at = place({ id: "Red1", map: "KokiriForest", age: "child", actor: red, position: [-70, 117, 4] });
log.info(`content: ${red} at ${at}`);
