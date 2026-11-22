// The content module: a copy of the Octorok whose behaviour tree has two new nodes (content.tree's "add",
// assets/modding/docs/behaviour.md#new-nodes): a sequence its first command now starts at, of a hop (one of the game's own
// OneShot classes, an upward push of its rigid body, its name as docs/dev/reference/actors.md names it) and then what
// the command ran before. A flag of the mod's (its word, "M" and the FNV-1a 32 of "features/trees": Ma4f642d0) is what
// its tests set to ask for one.

import { actor, flag, tree } from "longshot/content";
import log from "longshot/log";

const hop = tree({
  id: "Hop",
  from: "AI/Enemy_Octorok.action.root.ainb",
  add: [
    { id: "Start", kind: "sequence", children: ["Push", { command: 0 }] },
    { id: "Push", class: "OneShotPhysicsRigidBodySetVelocityMps", inputs: { LinearVelocity: [0, 3, 0] } },
  ],
  patch: [{ op: "root", command: 0, to: "Start" }],
});
const hopper = actor({ id: "Hopper", from: "Enemy_Octorok", components: { BSA: { ActionSlotMainAin: hop } } });
const ask = flag({ id: "Ask", kind: "int" });
log.info(`content: ${hopper} with ${hop}, ${ask}`);
