// The randomizer's worker: no game API (docs/modding/workers.md), only the generator. It answers three requests:
//
//   { kind: "locations" }                      the OoTR locations that are drops in the game, with their hint areas
//   { kind: "bind", locations, placements }    those bound to the game's placements (src/game/bind.ts)
//   { kind: "generate", input }                a seed, made in steps: the worker works for at most STEP_MS, then
//   { kind: "continue" }                       answers { kind: "progress" } and waits for "continue" (a message's
//                                              handling may take 10 s at most, and QuickJS is slower than Node)
//
// and posts { kind: "seed", seed } when done, or { kind: "error", message }.

import { parent } from "longshot/worker";
import log from "longshot/log";
import type { Value } from "longshot";
import { generateSteps, resolveSettings, type Seed, type SeedInput } from "./engine/index.js";
import { worldOf } from "./engine/generate.js";
import { DROP_TYPES } from "./engine/world.js";
import { bind, type DropLocation, type Placed } from "./game/bind.js";
import { check } from "./engine/verify.js";
import { spoilerText } from "./game/spoiler.js";
import type { Binding } from "./game/bind.js";

const STEP_MS = 2000;
let steps: Generator<string, Seed, void> | null = null;
let current: SeedInput | null = null;
let made: Seed | null = null;
let binding: Binding | null = null;   // (the last one made, for the spoiler log)   // (made, not yet checked: the check is a turn of its own)

function dropLocations(): DropLocation[] {
  const { settings } = resolveSettings({ text: "", preset: "Default", mode: "game" });
  const w = worldOf(settings, new Set(), []);
  // (not the freestanding rupees and hearts: in the game those are items placed as they are, not drops a reward changes)
  return w.locations.filter((l) => DROP_TYPES.has(l.type) && l.type !== "Freestanding" && l.vanilla).map((l) => ({ name: l.name, area: l.region.area, vanilla: l.vanilla! }));
}

function work(): void {
  if (made && current) {
    const seed = made;
    made = null;
    const problems = check(seed, current);   // (the solver plays it back from what it says)
    if (problems.length) parent.post({ kind: "error", message: `the seed did not check: ${problems.slice(0, 3).join("; ")}` });
    // (the spoiler log made here, where there is time for it, not in the mod's 5 ms)
    else parent.post({ kind: "seed", seed, spoiler: seed.race ? null : spoilerText(seed, binding) } as unknown as Value);
    return;
  }
  if (!steps || !current) return;
  const t0 = Date.now();
  for (;;) {
    const r = steps.next();
    if (r.done) {
      made = r.value;
      steps = null;
      parent.post({ kind: "progress", step: "checking", ms: Date.now() - t0 });
      return;
    }
    if (Date.now() - t0 > STEP_MS) {
      parent.post({ kind: "progress", step: r.value, ms: Date.now() - t0 });
      return;
    }
  }
}

parent.message.on((m) => {
  const msg = m as unknown as { kind: string; input?: SeedInput; locations?: DropLocation[]; placements?: Record<string, Placed[] | null> };
  try {
    if (msg.kind === "locations") parent.post({ kind: "locations", locations: dropLocations() } as unknown as Value);
    else if (msg.kind === "bind") {
      binding = bind(msg.locations ?? [], msg.placements ?? {});
      parent.post({ kind: "bound", binding } as unknown as Value);
    }
    else if (msg.kind === "generate" && msg.input) {
      current = msg.input;
      steps = generateSteps(msg.input);
      work();
    } else if (msg.kind === "continue") work();
  } catch (e) {
    steps = null;
    log.warn(`the generator stopped: ${(e as Error).message}`);
    parent.post({ kind: "error", message: (e as Error).message });
  }
});
