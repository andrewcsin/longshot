// Feature tests: longshot/actors' attach, detach, attached and answer. When a flag of the mod's changes (its own flags in
// the game's list, content.ts: game.setFlag("Mc2887b0a.Ask", n)), the mod attaches the nearest pot within 10 m of Link
// (spawning one 2 m ahead of him when there is none) to the bone of his that "Mc2887b0a.Bone" names (BONES), following
// its position only ("trans", as the game binds a carried pot); "Mc2887b0a.Detach" detaches it. Each change of
// attached() is logged. "Mc2887b0a.Answer" (1 on, 0 off; 2 on, with an Octorok spawned 3 m ahead of Link first) answers
// isDead true for every Octorok within 4 m of Link (their own trees are told they are dead), and the mod logs each actor
// removed.

import type { Actor } from "longshot";
import { answer, attach, attached, detach, list, removed, spawn } from "longshot/actors";
import { flags, update } from "longshot/game";
import log from "longshot/log";
import { state } from "longshot/player";

// (the game's data names Link's bones; these are the names a game run tries: not confirmed for this game)
const BONES = ["", "Weapon_R", "Head", "Spine_2"];
// (content.flag's names: the mod's word, "M" and the FNV-1a 32 of "features/attach", then the flag's id)
const ASK = "Mc2887b0a.Ask", BONE = "Mc2887b0a.Bone", DETACH = "Mc2887b0a.Detach", ANSWER = "Mc2887b0a.Answer";
let asked = 0, detached = 0, was = false, answering = 0;
let pot: Actor | null = null;
let hook: { off(): void } | null = null;

const near = (a: { x: number; z: number } | null, b: { x: number; z: number }, by: number) =>
  a !== null && Math.hypot(a.x - b.x, a.z - b.z) <= by;

removed.on((e) => log.info(`removed ${e.type}`));

function attachTo(target: Actor) {
  const [link] = list({ type: "Player", limit: 1 });
  if (!link)
    return log.info("attach: no Link");
  pot = target;
  const bone = BONES[flags.has(BONE) ? flags.get(BONE) : 1] || BONES[1];   // (0, its start: Weapon_R)
  log.info(`attach ${bone}: ${attach(target, link.actor, { bone, offset: { x: 0, y: 0.2, z: 0 }, mode: "trans" })}`);
}

update.on(() => {
  const me = state()?.position ?? null;
  if (flags.has(ASK) && flags.get(ASK) !== asked && me) {
    asked = flags.get(ASK);
    const [found] = list({ type: "Obj_Pot", near: { position: me, within: 10 }, nearest: true, limit: 1 });
    if (found)
      attachTo(found.actor);
    else
      spawn({ type: "Obj_Pot", position: { x: me.x, y: me.y, z: me.z + 2 } }).then((key) => {
        const [made] = key === null ? [] : list({ key });
        if (made)
          attachTo(made.actor);
        else
          log.info("attach: no pot");
      });
  }
  if (flags.has(DETACH) && flags.get(DETACH) !== detached) {
    detached = flags.get(DETACH);
    log.info(`detach: ${pot !== null && detach(pot)}`);
  }
  const now = pot !== null && attached(pot);
  if (now !== was)
    log.info(`attached: ${now}`), was = now;
  const want = flags.has(ANSWER) ? flags.get(ANSWER) : 0;
  if (want !== answering) {
    answering = want;
    hook?.off();
    hook = want ? answer("isDead", { type: "Enemy_Octorok" }, (a) => (me && near(a.position, me, 4) ? true : null)) : null;
    if (want === 2 && me)
      spawn({ type: "Enemy_Octorok", position: { x: me.x, y: me.y, z: me.z + 3 } }).then((key) => log.info(`octorok: ${key !== null}`));
    log.info(`answer: ${want ? "on" : "off"}`);
  }
});
