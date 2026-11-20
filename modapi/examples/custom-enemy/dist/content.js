// Built from src/content.ts by longshot-mod build (typescript 6.0.3). Do not edit: change the source and build again.
// Custom Enemy's content module: run once while the game starts (docs/modding/content.md). A new enemy, the Brave Octorok:
// a copy of the game's Octorok with three times its life, a drop of its own, a behaviour tree of its own, and the mod's
// scripted component "custom-enemy.Flee" (src/flee.ts) on every one. Nothing of the game is in this file: the actor it
// copies is named, and its pack, on the player's PC, is what the new one is made of.
import { actor, text, tree } from "longshot/content";
import log from "longshot/log";
// Its behaviour tree: a copy of the Octorok's main one, the copy's own file in the new pack. A change names a node and a
// parameter of the tree, which are the game's data: they are not written in this repository, so TWEAKS is empty here and
// the copy behaves as the Octorok's own tree. Put yours in it ({ op: "param", node: 3, name: ..., value: ... }), read
// from your own copy of the tree (docs/modding/behaviour.md#trees); the fake game's test shows the form.
const TWEAKS = [];
const brave = tree({ id: "BraveAction", from: "AI/Enemy_Octorok.action.root.ainb", patch: TWEAKS });
const octorok = actor({
    id: "Brave",
    from: "Enemy_Octorok",
    components: {
        // its life: in the file the life component names (LifeParameters), three times the Octorok's
        Life: { "LifeParameters/MaxLife": { $mul: 3 } },
        // its drop: the Octorok's first drop table's sub-table's third item, a blue rupee three at a time
        Drop: {
            "DropTableResourceList/0/SubTableList/0/Items/2/DropActorName": "Work/Actor/Obj_Rupee_Blue.engine__actor__ActorParam.gyml",
            "DropTableResourceList/0/SubTableList/0/Items/2/DropCreateCount": 3,
        },
        // its behaviour: the tree above, in the Octorok's main slot
        BSA: { ActionSlotMainAin: brave },
    },
    scripts: ["custom-enemy.Flee"],
});
// its name, where the game names enemies
text({ file: "ActorMsg/Enemy.msbt", label: `${octorok}_Name`, text: { en: "Brave Octorok", fr: "Octorok brave" } });
log.info(`content: ${octorok} with ${brave}`);
