// Feature tests: longshot/actors' attach, detach, attached and answer. When a flag of the mod's changes (its own flags in
// the game's list, content.ts: game.setFlag("Mc2887b0a.Ask", n)), the mod attaches a child to the bone of Link's that
// "Mc2887b0a.Bone" names (BONES). The child is the kind "Mc2887b0a.Child" names (CHILDREN; a pot when it is not set): the
// nearest of its file within 10 m of Link, or one spawned 1 m ahead of him when there is none. Each kind is bound as its
// own row says: a Deku stick (Weapon_DekuStick, the equipment actor the game itself binds in Link's hand, which does not
// break) at the bone, turned with it; a pot (Obj_Pot_A_01) 0.6 m from the bone (in the bone's own axes), keeping its own
// turn ("trans", as the game binds a carried pot), since a pot bound into Link's hand broke there at once (the first
// game run that made a bind, 2026-11-20: died, a green rupee dropped, removed). Asked again, the child it attached is
// attached again (to the bone the flag names then); "Mc2887b0a.Detach" detaches it. Each change of attached() is
// logged, with the child's key ("child <key> <file>"), and the child dying ("died <file>"); "Mc2887b0a.Found" is the
// game test telling which bone the child followed (logged: 10 * the child's row + the bone's).
// "Mc2887b0a.Answer" (1 on, 0 off; 2 on, with an Octorok spawned 3 m ahead of Link first) answers isDead true
// for every Octorok within 4 m of Link (the query's output in their trees that ask it; what a tree does then is its
// own), logging the first actor it says so of;
// and the mod logs each Octorok and child removed (only those: a line for every actor of a map is more than the log's
// 100 a second).
//
// A pot's type is its life parameters' name, "Pot", which every pot's is, whatever its file (an actor's type is its life
// component's resource: "Enemy_Octorok", "Player"); its file, Obj_Pot_A_01, is what a spawn asks for, and what the list
// and the removed children are told by here (`file`), so the child found is one of the kind it would spawn.

import type { Actor } from "longshot";
import { answer, attach, attached, detach, died, list, removed, spawn } from "longshot/actors";
import { flags, update } from "longshot/game";
import log from "longshot/log";
import { state } from "longshot/player";

// (bones of Link's child model by their names in it; which one a bind follows is what a game run confirms: the game
// test tries each in turn)
const BONES = ["", "Weapon_R", "Head", "Spine_2", "Root"];
// (the children, by the flag Mc2887b0a.Child's values 1 and 2: what to spawn, and how it is bound)
const CHILDREN: { file: string; offset: { x: number; y: number; z: number }; mode: "rotTrans" | "trans" }[] = [
  { file: "", offset: { x: 0, y: 0, z: 0 }, mode: "trans" },
  { file: "Weapon_DekuStick", offset: { x: 0, y: 0, z: 0 }, mode: "rotTrans" },   // (as the game holds it)
  { file: "Obj_Pot_A_01", offset: { x: 0, y: 0.6, z: 0 }, mode: "trans" },   // (kept clear of Link's body)
];
const FILES = new Set(CHILDREN.map((c) => c.file).filter((f) => f));
// (content.flag's names: the mod's word, "M" and the FNV-1a 32 of "features/attach", then the flag's id)
const ASK = "Mc2887b0a.Ask", BONE = "Mc2887b0a.Bone", DETACH = "Mc2887b0a.Detach", ANSWER = "Mc2887b0a.Answer",
  FOUND = "Mc2887b0a.Found", CHILD = "Mc2887b0a.Child";
let asked = 0, detached = 0, was = false, answering = 0, found = 0, kind = 2;
let held: Actor | null = null, heldKey = "";
let hook: { off(): void } | null = null;

const near = (a: { x: number; z: number } | null, b: { x: number; z: number }, by: number) =>
  a !== null && Math.hypot(a.x - b.x, a.z - b.z) <= by;

const lost = (key: string) => {   // (the child held went or died: the next ask finds or spawns another)
  if (key === heldKey)
    held = null, heldKey = "";
};
removed.on((e) => {
  if (e.type === "Enemy_Octorok")
    log.info(`removed ${e.type}`);
  else if (FILES.has(e.file))
    log.info(`removed ${e.file}`), lost(e.key);
});
died.on((e) => {
  if (FILES.has(e.file))
    log.info(`died ${e.file}`), lost(e.key);
});
let told = false;

function attachTo(target: Actor, key: string) {
  const [link] = list({ type: "Player", limit: 1 });
  if (!link)
    return log.info("attach: no Link");
  const bone = BONES[flags.has(BONE) ? flags.get(BONE) : 1] || BONES[1];   // (0, its start: Weapon_R)
  const { file, offset, mode } = CHILDREN[kind];
  log.info(`child ${key} ${file}`);
  const done = attach(target, link.actor, { bone, offset, mode });
  if (done)
    held = target, heldKey = key;   // (the one asked again next time)
  log.info(`attach ${bone}: ${done}`);
}

update.on(() => {
  const me = state()?.position ?? null;
  const want = flags.has(CHILD) && CHILDREN[flags.get(CHILD)]?.file ? flags.get(CHILD) : 2;
  if (want !== kind)
    kind = want, held = null, heldKey = "";   // (another kind: found or spawned anew)
  if (flags.has(ASK) && flags.get(ASK) !== asked && me) {
    asked = flags.get(ASK);
    const file = CHILDREN[kind].file;
    const [one] = held !== null ? [] : list({ file, near: { position: me, within: 10 }, nearest: true, limit: 1 });
    if (held !== null)
      attachTo(held, heldKey);
    else if (one)
      attachTo(one.actor, one.key);
    else
      spawn({ type: file, position: { x: me.x, y: me.y, z: me.z + 1 } }).then((key) => {
        const [made] = key === null ? [] : list({ key });
        if (made)
          attachTo(made.actor, made.key);
        else
          log.info(`attach: no ${file}`);
      });
  }
  if (flags.has(FOUND) && flags.get(FOUND) !== found) {   // (the game test's word: the bone the child followed)
    found = flags.get(FOUND);
    log.info(`the ${CHILDREN[Math.floor(found / 10)]?.file ?? "?"} followed Link's ${BONES[found % 10] ?? "?"}`);
  }
  if (flags.has(DETACH) && flags.get(DETACH) !== detached) {
    detached = flags.get(DETACH);
    log.info(`detach: ${held !== null && detach(held)}`);
  }
  const now = held !== null && attached(held);
  if (now !== was)
    log.info(`attached: ${now}`), was = now;
  const on = flags.has(ANSWER) ? flags.get(ANSWER) : 0;
  if (on !== answering) {
    answering = on;
    hook?.off();
    hook = on ? answer("isDead", { type: "Enemy_Octorok" }, (a) => {
      if (!me || !near(a.position, me, 4))
        return null;
      if (!told)
        told = true, log.info(`answered isDead true for ${a.key}`);
      return true;
    }) : null;
    if (on === 2 && me)
      spawn({ type: "Enemy_Octorok", position: { x: me.x, y: me.y, z: me.z + 3 } }).then((key) => log.info(`octorok: ${key !== null}`));
    log.info(`answer: ${on ? "on" : "off"}`);
  }
});
