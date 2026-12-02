// What the window, the corner panel and the marks share: the catalogue, read once as the mod starts (the file off the
// game's frame, then its lines at most READ_MS a frame: the whole of it takes more than a callback's 5 ms of CPU), and a
// read of the game's values (two calls: flags.getMany, flags.placements).

import { flags, frame, state } from "longshot/game";
import files from "longshot/files";
import { areaOf, catalogueSteps, stateOf } from "./view";
import type { Catalogue, State, Values } from "./view";

/** The catalogue is read at most this many ms of a frame */
const READ_MS = 1;

let catalogue: Catalogue | null = null;
let broken = "";

/** The catalogue once read (null before, or when it cannot be: `brokenWhy` says why) */
export const loaded: Promise<Catalogue | null> = files.text("data/catalogue.tsv").then((tsv) => new Promise<Catalogue | null>((done) => {
  const steps = catalogueSteps(tsv, 4);
  const sub = frame.on(() => {
    const start = Date.now();
    try {
      for (;;) {
        const r = steps.next();
        if (r.done) {
          catalogue = r.value;
          break;
        }
        if (Date.now() - start >= READ_MS)
          return;
      }
    } catch (e) {
      broken = (e as Error).message;
    }
    sub.off();
    done(catalogue);
  });
})).catch((e: unknown) => {
  broken = (e as Error).message;
  return null;
});

export function catalogueNow(): Catalogue | null {
  return catalogue;
}

export function brokenWhy(): string {
  return broken;
}

/** What the game says now, or null with no save loaded */
export function readValues(c: Catalogue): Values | null {
  if (state().mode === "title")
    return null;
  const fv = flags.getMany(c.flags), iv = flags.placements(c.ids);
  return {
    flags: new Map(c.flags.map((f, i) => [f, fv[i]])),
    ids: new Map(c.ids.map((id, i) => [id, iv[i]])),
  };
}

/** The lines' states and the game's values they were worked out from, shared by the window and the companions */
let kept: { key: string; states: State[] } | null = null;

/** Every line's state now, or null with no save loaded: the same array as long as none of the game's values changed
 *  (the states are worked out again only then: about 0.6 ms) */
export function statesNow(c: Catalogue): State[] | null {
  const v = readValues(c);
  if (!v)
    return null;
  const key = [...v.flags.values(), ...v.ids.values()].join(",");
  if (kept?.key !== key)
    kept = { key, states: c.lines.map((l) => stateOf(l, v)) };
  return kept.states;
}

/** The area Link is in now */
export function hereNow(): string {
  const g = state();
  return areaOf(g.map ?? null, g.savedPlace ?? null);
}
