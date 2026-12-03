// What the window, the corner panel and the marks share: the catalogue, read once as the mod starts (the file off the
// game's frame, then its lines at most READ_MS a frame: the whole of it takes more than a callback's 5 ms of CPU), and a
// read of the game's values (two calls: flags.getMany, flags.placements).

import { ArgumentError, has } from "longshot";
import { flags, frame, state } from "longshot/game";
import files from "longshot/files";
import { checked } from "longshot/items";
import { read } from "longshot/content";
import { lang } from "longshot/i18n";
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

// ---- a place checked: read again at once ----

const onCheckFns = new Set<() => void>();

/** `fn` runs as soon as the player opens a chest or takes a Piece of Heart, a Gold Skulltula's token or anything whose
 *  done state the save keeps (items.checked), so the window and the companions show it then, not at their next read */
export function onCheck(fn: () => void): { off(): void } {
  onCheckFns.add(fn);
  return { off: () => void onCheckFns.delete(fn) };
}

void loaded.then((c) => {
  if (!c || !has("items.checked"))
    return;
  checked.on((e) => {
    // (a pot, grass or an enemy the game sets back by itself is no line of the catalogue's)
    if (e.resets)
      return;
    for (const fn of onCheckFns)
      fn();
  });
});

// ---- the areas' names, the game's own ----

/** The areas' names as the game names them on its map screen, in the menu's language (content.read): read once a
 *  language, the catalogue's own until each arrives or when the game has none */
let names = new Map<string, string>();
let namesLang = "";

function readName(key: string, language: string): Promise<string | null> {
  // (an area is a map's name to its first "_", which mapName takes; Lake Hylia and Lon Lon Ranch are no maps of their
  // own, inside Hyrule Field: their label in the place names' file, as the save's caption names them)
  // (a call refuses at once what it cannot take, a language the game has no archive of among them: no name then)
  const safely = (f: () => Promise<string | null>): Promise<string | null> => {
    try {
      return f();
    } catch (e) {
      return e instanceof ArgumentError ? Promise.resolve(null) : Promise.reject(e);
    }
  };
  const label = (): Promise<string | null> => safely(() => read.text("LocationMsg/Location.msbt", key, { language }));
  return safely(() => read.mapName(key, { language })).then((n) => n ?? label(), () => label());
}

/** The game's name of area `key` in the menu's language, or undefined while it is read or when the game has none */
export function gameName(c: Catalogue, key: string): string | undefined {
  const language = lang();
  if (language !== namesLang) {
    namesLang = language;
    names = new Map();
    const got = names;
    for (const k of c.places.keys())
      readName(k, language).then((n) => {
        if (n)
          got.set(k, n);
      }, () => {});
  }
  return names.get(key);
}
