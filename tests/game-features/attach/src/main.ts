// Feature tests: longshot/actors' attach, detach, attached and answer. When a flag of the mod's changes (its own flags in
// the game's list, content.ts: game.setFlag("Mc2887b0a.Ask", n)), the mod attaches the nearest pot within 10 m of Link
// (spawning one, Obj_Pot_A_01, 2 m ahead of him when there is none) to the bone of his that "Mc2887b0a.Bone" names
// (BONES), following its position only ("trans", as the game binds a carried pot); asked again, the pot it attached is
// attached again (to the bone the flag names then); "Mc2887b0a.Detach" detaches it. Each change of attached() is
// logged, with the pot's key ("pot <key>"); "Mc2887b0a.Found" is the game test telling which bone the pot followed
// (logged). "Mc2887b0a.Answer" (1 on, 0 off; 2 on, with an Octorok spawned 3 m ahead of Link first) answers isDead true
// for every Octorok within 4 m of Link (the query's output in their trees that ask it; what a tree does then is its
// own), logging the first actor it says so of;
// and the mod logs each Octorok and pot removed (only those: a line for every actor of a map is more than the log's 100
// a second).
//
// A pot's type is its life parameters' name, "Pot", which every pot's is, whatever its file (an actor's type is its life
// component's resource: "Enemy_Octorok", "Player"); its file, Obj_Pot_A_01, is what a spawn asks for, and what the list
// and the removed pots are told by here (`file`), so the pot found is one of the kind it would spawn.

import type { Actor } from "longshot";
import { answer, attach, attached, detach, list, removed, spawn } from "longshot/actors";
import { flags, update } from "longshot/game";
import log from "longshot/log";
import { state } from "longshot/player";

// (bones of Link's child model by their names in it; which one a bind follows is what a game run confirms: the game
// test tries each in turn)
const BONES = ["", "Weapon_R", "Head", "Spine_2", "Root"];
const POT_FILE = "Obj_Pot_A_01";
// (content.flag's names: the mod's word, "M" and the FNV-1a 32 of "features/attach", then the flag's id)
const ASK = "Mc2887b0a.Ask", BONE = "Mc2887b0a.Bone", DETACH = "Mc2887b0a.Detach", ANSWER = "Mc2887b0a.Answer",
  FOUND = "Mc2887b0a.Found";
let asked = 0, detached = 0, was = false, answering = 0, found = 0;
let pot: Actor | null = null, potKey = "";
let hook: { off(): void } | null = null;

const near = (a: { x: number; z: number } | null, b: { x: number; z: number }, by: number) =>
  a !== null && Math.hypot(a.x - b.x, a.z - b.z) <= by;

removed.on((e) => {
  if (e.type === "Enemy_Octorok")
    log.info(`removed ${e.type}`);
  else if (e.file === POT_FILE)
    log.info(`removed ${e.file}`);
});
let told = false;

function attachTo(target: Actor, key: string) {
  const [link] = list({ type: "Player", limit: 1 });
  if (!link)
    return log.info("attach: no Link");
  const bone = BONES[flags.has(BONE) ? flags.get(BONE) : 1] || BONES[1];   // (0, its start: Weapon_R)
  log.info(`pot ${key}`);
  const done = attach(target, link.actor, { bone, offset: { x: 0, y: 0.2, z: 0 }, mode: "trans" });
  if (done)
    pot = target, potKey = key;   // (the one asked again next time)
  log.info(`attach ${bone}: ${done}`);
}

update.on(() => {
  const me = state()?.position ?? null;
  if (flags.has(ASK) && flags.get(ASK) !== asked && me) {
    asked = flags.get(ASK);
    const [one] = pot !== null ? [] : list({ file: POT_FILE, near: { position: me, within: 10 }, nearest: true, limit: 1 });
    if (pot !== null)
      attachTo(pot, potKey);
    else if (one)
      attachTo(one.actor, one.key);
    else
      spawn({ type: POT_FILE, position: { x: me.x, y: me.y, z: me.z + 2 } }).then((key) => {
        const [made] = key === null ? [] : list({ key });
        if (made)
          attachTo(made.actor, made.key);
        else
          log.info("attach: no pot");
      });
  }
  if (flags.has(FOUND) && flags.get(FOUND) !== found) {   // (the game test's word: the bone the pot followed)
    found = flags.get(FOUND);
    log.info(`the pot followed Link's ${BONES[found] ?? "?"}`);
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
    hook = want ? answer("isDead", { type: "Enemy_Octorok" }, (a) => {
      if (!me || !near(a.position, me, 4))
        return null;
      if (!told)
        told = true, log.info(`answered isDead true for ${a.key}`);
      return true;
    }) : null;
    if (want === 2 && me)
      spawn({ type: "Enemy_Octorok", position: { x: me.x, y: me.y, z: me.z + 3 } }).then((key) => log.info(`octorok: ${key !== null}`));
    log.info(`answer: ${want ? "on" : "off"}`);
  }
});
