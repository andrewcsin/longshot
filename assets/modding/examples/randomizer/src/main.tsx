// Randomizer: OoT Randomizer's seeds (its 9.1 logic, presets, hints) played in the remake, through Longshot's API.
//
// What happens, in order:
//   1. the seed's text and settings are read (mod.json's settings: src/game/input.ts); no text, no seed, nothing done;
//   2. the game's own checks are read from the player's game: every map's placements that drop something
//      (content.read.placements), bound by the worker to OoTR's locations (src/game/bind.ts: no table of ids here);
//   3. the worker makes the seed (src/engine/: the fill, the solver's proof that it is beatable, the hints) in steps;
//   4. each bound location's reward is set (rules.rewards: the game gives it from the chest itself), the starting
//      items granted once to a new playthrough (items.grant), the spoiler log kept (storage, none in a race), the
//      hash shown (HUD and the Mods tab's page), and every check logged by its OoTR name for trackers.
// What the API cannot do yet (songs, NPCs' gifts, shops, the world's state, the game's own texts) stays the game's own,
// and the seed's logic knows it: README.md's "What the game cannot do yet".

import { has } from "longshot";
import type { Rule, Value } from "longshot";
import settings from "longshot/settings";
import { read } from "longshot/content";
import { rewards } from "longshot/rules";
import { checked, granted, grant, held } from "longshot/items";
import { start } from "longshot/worker";
import { global, save } from "longshot/storage";
import { state, update } from "longshot/game";
import { list } from "longshot/actors";
import player from "longshot/player";
import log from "longshot/log";
import { Column, Hud, SettingsPage, Text, mount, useGame, useSetting } from "longshot/ui";
import type { Seed } from "./engine/index.js";
import { inputOf } from "./game/input.js";
import { ALL_MAPS, type Binding, type DropLocation, type Placed } from "./game/bind.js";
import { ITEM_ACTORS, progressive, tierActor } from "./game/names.js";
import { plain } from "./engine/hints.js";

type Phase = "off" | "reading" | "binding" | "making" | "ready" | "failed";

const view = {
  phase: "off" as Phase,
  status: "no seed (type one in the Mods tab)",
  icons: [] as string[],
  bound: 0,
  locations: 0,
  rewards: 0,
  warnings: [] as string[],
  hint: null as string | null,
};

let seed: Seed | null = null;
let binding: Binding | null = null;
const read0 = inputOf((id) => settings.get(id as never));
for (const p of read0.problems) { log.warn(p); view.warnings.push(p); }

// ---- 1 to 3: read the game's checks, bind them, make the seed ----

const worker = start("src/worker.ts");
let locations: DropLocation[] = [];
worker.error.on((e) => fail(`the generator failed: ${e.message}`));
worker.message.on((m) => {
  const msg = m as unknown as { kind: string; locations?: DropLocation[]; binding?: Binding; seed?: Seed; spoiler?: string | null;
    message?: string; step?: string };
  if (msg.kind === "locations") { locations = msg.locations ?? []; void readPlacements(); }
  else if (msg.kind === "bound") { binding = msg.binding!; makeSeed(); }
  else if (msg.kind === "progress") { view.status = `making the seed (${msg.step})`; worker.post({ kind: "continue" }); }
  else if (msg.kind === "seed") ready(msg.seed!, msg.spoiler ?? null);
  else if (msg.kind === "error") fail(msg.message ?? "the generator failed");
});

function fail(why: string): void {
  view.phase = "failed";
  view.status = why;
  log.error(why);
}

if (read0.input) {
  view.phase = "reading";
  view.status = "reading the game's checks";
  worker.post({ kind: "locations" });
}

async function readPlacements(): Promise<void> {
  if (!has("content.read.placements")) {
    view.warnings.push("this Longshot cannot read the game's placements: no reward can be set (the seed is its spoiler only)");
    binding = { placement: {}, map: {}, groups: [], learned: {}, report: [], unboundLocations: locations.map((l) => l.name) };
    makeSeed();
    return;
  }
  const placements: Record<string, Placed[] | null> = {};
  const answers = await Promise.all(ALL_MAPS.map((map) => read.placements(map, { param: "Drop__DropActor" }).catch(() => null)));
  ALL_MAPS.forEach((map, i) => { placements[map] = answers[i] as Placed[] | null; });
  const missing = ALL_MAPS.filter((m) => !placements[m]);
  if (missing.length) log.info(`maps this game does not have: ${missing.join(", ")}`);
  view.phase = "binding";
  view.status = "binding OoTR's locations to the game's";
  worker.post({ kind: "bind", locations, placements } as unknown as Value);
}

function makeSeed(): void {
  const input = { ...read0.input! };
  const b = binding!;
  view.bound = Object.keys(b.placement).length;
  view.locations = locations.length;
  log.info(`bound ${view.bound} of ${view.locations} OoTR drop locations to the game's placements (${b.groups.length} groups)`);
  const unbound = b.report.filter((r) => !r.bound && r.locations && r.placements);
  if (unbound.length) log.debug(`counts that differ (not bound): ${unbound.map((r) => `${r.group} ${r.kind} ${r.locations}/${r.placements}`).join(", ")}`);
  input.available = Object.keys(b.placement);
  input.groups = b.groups;
  view.phase = "making";
  view.status = "making the seed";
  worker.post({ kind: "generate", input } as unknown as Value);
}

// ---- 4: the seed in the game ----

const rules = new Map<string, Rule>();         // location -> its reward rule
const placementOf = new Map<string, string>(); // placement id -> location
const checkedIds = new Set<string>();
const itemAt = new Map<string, string>();      // location -> the seed's item

/** how many tiers of a progressive item Link holds (the first tier he lacks is the next) */
function tiersHeld(item: string): number {
  const tiers = ITEM_ACTORS[item] ?? [];
  let n = 0;
  for (const t of tiers) if ((held(t) ?? 0) > 0) n++;
  return n;
}

function rewardFor(location: string, item: string): void {
  const id = binding?.placement[location];
  if (!id) return;
  const learned = new Map(Object.entries(binding!.learned));
  const actor = tierActor(item, progressive(item) ? tiersHeld(item) : 0, learned);
  if (!actor) { log.debug(`${location}: ${item} has no name in the game; its chest keeps its own`); return; }
  rules.get(location)?.remove();
  rules.set(location, rewards.add({ where: { location: id }, give: { item: actor } }));
}

// A callback has 5 ms: the seed's rewards and its spoiler log's parts are handed to the game a few each frame
const work: (() => void)[] = [];
const byItem = new Map<string, string[]>();   // a progressive item -> the locations holding it

function ready(s: Seed, spoilerText: string | null): void {
  seed = s;
  view.icons = s.icons;
  view.warnings.push(...s.warnings, ...s.adjusted.map((a) => `${a.setting}: ${JSON.stringify(a.to)} (${a.why})`));
  for (const [loc, id] of Object.entries(binding?.placement ?? {})) placementOf.set(id, loc);
  for (const p of s.placements) itemAt.set(p.location, p.item);
  const shuffled = s.placements.filter((p) => p.kind === "shuffled" && binding?.placement[p.location]);
  for (let i = 0; i < shuffled.length; i += 32) {
    const batch = shuffled.slice(i, i + 32);
    work.push(() => { for (const p of batch) rewardFor(p.location, p.item); view.rewards = rules.size; });
  }
  for (const p of shuffled) if (progressive(p.item)) {
    if (!byItem.has(p.item)) byItem.set(p.item, []);
    byItem.get(p.item)!.push(p.location);
  }
  work.push(() => {
    view.phase = "ready";
    view.status = `seed ready: ${view.rewards} rewards set (re-enter a map you are in for its chests to change)`;
    log.info(`seed ${s.digest.slice(0, 12)}: ${s.icons.join(" / ")}; ${s.placements.filter((p) => p.kind === "shuffled").length} shuffled, `
      + `${view.rewards} rewards; beatable (${s.spheres.length} spheres)`);
    startPlaythrough();
  });
  if (spoilerText !== null) keepSpoiler(s, spoilerText);
}

/** the spoiler log, in the mod's global storage, in parts (a value is 256 KiB at most as JSON), one a frame */
function keepSpoiler(s: Seed, text: string): void {
  const parts: string[] = [];
  for (let i = 0; i < text.length; i += 100000) parts.push(text.slice(i, i + 100000));   // (escaped as JSON, under 256 KiB)
  const key = `spoiler/${s.digest.slice(0, 16)}`;
  const set = (k: string, v: string | number) => () => {
    try { global.set(k, v); } catch (e) { log.warn(`the spoiler log could not be kept: ${(e as Error).message}`); }
  };
  parts.forEach((p, i) => work.push(set(`${key}/${i}`, p)));
  work.push(set(`${key}/parts`, parts.length));
  work.push(set("spoiler/last", key));
  work.push(() => log.info(`spoiler log kept: global storage ${key} (${parts.length} part${parts.length === 1 ? "" : "s"})`));
}

/** a new playthrough of this seed gets its starting items once; a save of another seed is told */
function startPlaythrough(): void {
  if (!seed) return;
  const slot = save.slot();
  if (slot === null || state().mode !== "play") return;
  const mine = save.get("seed") as string | null;
  if (mine && mine !== seed.digest) {
    view.warnings.push("this save was started with another seed: its items are that seed's");
    return;
  }
  if (!mine) save.set("seed", seed.digest);
  let n = 0;
  for (const [item, count] of Object.entries(seed.startingItems)) {
    for (let i = 0; i < count; i++) {
      const actor = tierActor(item, i);
      if (!actor) continue;
      grant(actor, { key: `start:${seed.digest.slice(0, 16)}:${slot}:${item}:${i}` });
      n++;
    }
  }
  if (n) log.info(`starting items: ${n} granted to slot ${slot}`);
}

save.loaded.on(() => startPlaythrough());
let started = false;
update.on(() => {
  for (let i = 0; i < 2 && work.length; i++) work.shift()!();
  if (!started && seed && state().mode === "play") { started = true; startPlaythrough(); }
  if (state().mode !== "play") started = false;
  hints();
});

// every check by its OoTR name (a tracker reads these lines), kept with the save too
checked.on((e) => {
  if (!seed || e.resets) return;
  const loc = placementOf.get(e.id);
  if (!loc || checkedIds.has(e.id)) return;
  checkedIds.add(e.id);
  const item = itemAt.get(loc) ?? "?";
  log.info(`check: ${loc}: ${item}`);
  const done = (save.get("checks") as string[] | null) ?? [];
  done.push(loc);
  save.set("checks", done);
});

// a progressive item found: the places still holding one give its next tier from their next load
granted.on((e) => {
  if (!seed) return;
  for (const [item, locs] of byItem) {
    if (!ITEM_ACTORS[item]?.includes(e.item)) continue;
    for (const loc of locs) if (!checkedIds.has(binding?.placement[loc] ?? "")) rewardFor(loc, item);
  }
});

// ---- the hints: near a gossip stone, its hint on the HUD ----

let hintFrame = 0;
function hints(): void {
  if (!seed || !settings.get("show_hints") || ++hintFrame % 15) return;
  const me = player.state()?.position;
  view.hint = null;
  if (!me) return;
  const stones = list({ near: { position: me, within: 4 }, nearest: true, limit: 16 }).filter((a) => /Gossip/i.test(a.type));
  if (!stones.length) return;
  // (the map's stones in the order of their positions; each shows one of the seed's hints, the same one every time)
  const all = list({ near: { position: me, within: 300 } }).filter((a) => /Gossip/i.test(a.type) && a.position)
    .sort((a, b) => a.position!.x - b.position!.x || a.position!.z - b.position!.z);
  const i = all.findIndex((a) => a.key === stones[0].key);
  const told = seed.hints.filter((h) => h.stones.length);
  if (i < 0 || !told.length) return;
  const h = told[(hashMap(state().map ?? "") + i) % told.length];
  view.hint = plain(h.text).replace(/#/g, "");
}

function hashMap(s: string): number {
  let h = 0;
  for (const c of s) h = (h * 31 + c.charCodeAt(0)) >>> 0;
  return h;
}

// ---- the UI ----

function Status() {
  const [show] = useSetting("show_hash");
  const v = useGame(() => ({ mode: state().mode, phase: view.phase, status: view.status, icons: view.icons.join("  ·  "), hint: view.hint }),
    (a, b) => a.mode === b.mode && a.phase === b.phase && a.status === b.status && a.icons === b.icons && a.hint === b.hint);
  return (
    <Hud region="top-right" margin={24}>
      <Column gap={4}>
        {show && v.phase !== "off" && (v.mode !== "play" || v.phase !== "ready")
          ? <Text size={20} outline>{v.icons ? `Seed: ${v.icons}` : `Randomizer: ${v.status}`}</Text> : null}
        {v.hint ? <Text size={22} outline>{`Gossip Stone: ${v.hint}`}</Text> : null}
      </Column>
    </Hud>
  );
}

function Page() {
  const v = useGame(() => ({ status: view.status, icons: view.icons.join(" · "), bound: view.bound, locations: view.locations,
    rewards: view.rewards, warnings: view.warnings.slice(0, 12).join("\n") }),
    (a, b) => a.status === b.status && a.icons === b.icons && a.warnings === b.warnings && a.rewards === b.rewards);
  return (
    <SettingsPage>
      <Column gap={6}>
        <Text size={20}>{`Seed: ${seed?.text ?? "(none)"}  ${v.icons}`}</Text>
        <Text>{`State: ${v.status}`}</Text>
        <Text>{`Preset: ${seed?.preset ?? "-"}; ${seed?.race ? "race (no spoiler log)" : "spoiler log in the mod's storage"}`}</Text>
        <Text>{`The game's checks bound: ${v.bound} of ${v.locations}; rewards set: ${v.rewards}`}</Text>
        {v.warnings ? <Text size={14}>{v.warnings}</Text> : null}
      </Column>
    </SettingsPage>
  );
}

mount(<Status />);
mount(<Page />);
