// longshot/settings-host with its texts in the menu's language: the renderer gives each as a key and its values
// (SettingsHostText, never finished words), and the menu shows it through longshot/i18n's t(key, vars) as any mod does
// (which keeps each lookup until the language changes), as it is read, so the drawing (main.tsx) and the rules (view.ts)
// see one language. Its values, keys, units and flags are the renderer's as they are; `raw` is the module itself, for
// what reads a text's key (the upscaler's vendor).

import { lang, t } from "longshot/i18n";
import * as raw from "longshot/settings-host";
import type { SettingsHostBinding, SettingsHostDecl, SettingsHostRow, SettingsHostText } from "longshot/settings-host";

export { raw };
export const { state, set, press, putText, bind, changed, status, answer } = raw;

/** A key in the menu's language; the key itself when the lookup throws (one bad text never stops the menu). */
function look(key: string, vars?: SettingsHostText["vars"]): string {
  try {
    return t(key, vars);
  } catch {
    return key;
  }
}

/** The literals (a text with no values) looked up in the language read last: each a call to the game once, not once a
 *  read (a generation's declarations are hundreds of texts, many the same: Off, On, Default). */
const said = new Map<string, string>();
let saidLang: string | null = null;

/** The language read again (once a frame of the open menu, never once a text): another clears the texts kept. */
export function langNow(): void {
  const l = lang();
  if (l !== saidLang) {
    saidLang = l;
    said.clear();
  }
}

/** A renderer's text in the menu's language (key `""`: nothing). */
export function say(text: SettingsHostText): string {
  if (text.key === "")
    return "";
  return tr(text.key, text.vars !== undefined && text.vars.length !== 0 ? text.vars : undefined);
}

/** A key (and its values) in the menu's language, kept until the language changes: the same text is a call to the game
 *  once, not once a draw (a page of rows looked up its texts in a hundred calls or more each time it was drawn) */
export function tr(key: string, vars?: Parameters<typeof t>[1]): string {
  const k = vars === undefined ? key : `${key}\u0000${JSON.stringify(vars)}`;
  let out = said.get(k);
  if (out === undefined) {
    out = look(key, vars as SettingsHostText["vars"]);
    if (said.size < 4096)
      said.set(k, out);
  }
  return out;
}

/** A declaration's fields `decls` leaves out at their defaults. */
type Defaulted = "section" | "lo" | "hi" | "step" | "default" | "choices" | "opens" | "unit" | "displayScale" | "help"
  | "verb" | "confirm" | "flags";
/** A declaration with every field (`filled`): what the menu's rules read. */
type Filled = Omit<SettingsHostDecl, Defaulted> & {
  readonly section: string; readonly lo: number; readonly hi: number; readonly step: number; readonly default: number;
  readonly choices: readonly SettingsHostText[]; readonly opens: string; readonly unit: string | null;
  readonly displayScale: number | null; readonly help: SettingsHostText; readonly verb: SettingsHostText;
  readonly confirm: SettingsHostText; readonly flags: Required<NonNullable<SettingsHostDecl["flags"]>>;
};
const NO_TEXT: SettingsHostText = { key: "" };
/** A declaration as `decls` gave it, each field it left out at its default. */
function filled(d: SettingsHostDecl): Filled {
  const f = d.flags ?? {};
  return { ...d, section: d.section ?? "", lo: d.lo ?? 0, hi: d.hi ?? 0, step: d.step ?? 1, default: d.default ?? 0,
    choices: d.choices ?? [], opens: d.opens ?? "", unit: d.unit ?? null, displayScale: d.displayScale ?? null,
    help: d.help ?? NO_TEXT, verb: d.verb ?? NO_TEXT, confirm: d.confirm ?? NO_TEXT,
    flags: { restart: f.restart ?? false, presetExempt: f.presetExempt ?? false, stopsAtEnds: f.stopsAtEnds ?? false,
      wraps: f.wraps ?? false, commitOnRelease: f.commitOnRelease ?? false, hints: f.hints ?? false, game: f.game ?? false,
      live: f.live ?? false } };
}

/** A declaration, its texts in the menu's language. */
export type Decl = Omit<Filled, "label" | "help" | "choices" | "verb" | "confirm">
  & {
    readonly label: string; readonly help: string; readonly choices: readonly string[]; readonly verb: string;
    readonly confirm: string;
  };
/** A row's state, its texts in the menu's language. */
export type Row = Omit<SettingsHostRow, "text" | "hint" | "locked">
  & { readonly text: string; readonly hint: string; readonly locked: string };
/** A binding, its inputs' names in the menu's language. */
export type Binding = Omit<SettingsHostBinding, "pad" | "keys" | "toggle" | "inputs"> & {
  readonly pad: readonly [string, string] | null; readonly keys: readonly [string, string]; readonly toggle: string | null;
  readonly inputs: readonly { readonly code: number; readonly name: string }[];
};

/** A declaration's fields that are texts: each looked up when first read, not when the declarations are read (the
 *  generation's read is the menu's heaviest frame, and most of a generation's rows are on pages not shown). */
const TEXTS = ["label", "help", "choices", "verb", "confirm"] as const;
const TEXT_SET: ReadonlySet<string> = new Set(TEXTS);
const RAW = Symbol("raw");
const SHOWN = Symbol("shown");
type Lazy = Record<string, unknown> & { [RAW]: Filled; [SHOWN]: Record<string, unknown> };

/** The prototype of every declaration made here: a text field's getter looks it up once, then keeps it. */
const LAZY: object = (() => {
  const proto: PropertyDescriptorMap = {};
  for (const k of TEXTS) {
    proto[k] = {
      enumerable: true,
      get(this: Lazy): unknown {
        const kept = this[SHOWN];
        if (!(k in kept)) {
          const v = this[RAW][k];
          kept[k] = Array.isArray(v) ? (v as SettingsHostText[]).map(say) : say(v as SettingsHostText);
        }
        return kept[k];
      },
    };
  }
  return Object.create(Object.prototype, proto) as object;
})();

function decl(read: SettingsHostDecl): Decl {
  const d = filled(read);
  const o = Object.create(LAZY) as Lazy;
  for (const k of Object.keys(d))
    if (!TEXT_SET.has(k))
      o[k] = (d as unknown as Record<string, unknown>)[k];
  o[RAW] = d;
  o[SHOWN] = {};
  return o as unknown as Decl;
}

/** The text rows' keys, from the declarations read: their text is the player's, shown as it is. */
const typed = new Set<string>();

function row(key: string, s: SettingsHostRow | null): Row | null {
  if (!s)
    return null;
  // (a binding's inputs, tab-separated: each a key of its own)
  const text = typed.has(key) ? s.text.key
    : s.text.key.includes("\t") ? s.text.key.split("\t").map((p) => (p ? tr(p) : p)).join("\t") : say(s.text);
  return { ...s, text, hint: say(s.hint), locked: say(s.locked) };
}

/** The declarations as read (`decls`): those of the keys and pages asked for, null while `since` was the generation. */
export type ReadDecls = { readonly generation: number; readonly decls: readonly SettingsHostDecl[] | null };
/** The declarations of `keys` and of `pages`' rows, unless the generation is still `since` (-1: whatever it is). */
export function readDecls(keys: readonly string[], pages: readonly string[], since: number): ReadDecls {
  return raw.decls([...keys], [...pages], since);
}

/** Declarations read (`readDecls`) as the menu's: each field filled, its texts in the menu's language when first read. */
export function made(decls: readonly SettingsHostDecl[]): Decl[] {
  langNow();
  for (const x of decls)
    if (x.kind === "text")
      typed.add(x.key);
  return decls.map(decl);
}

/** Each key's row as last read, as the renderer gave it and as shown: a row read again with the same fields is the same
 *  object (no texts looked up again, and the menu's own test of it is one compare). Kept for one language: when
 *  longshot/i18n's language moves on, the shown rows are made again. */
const lastRows = new Map<string, { readonly raw: SettingsHostRow; readonly out: Row }>();
let lastLang: string | null = null;

/** Whether two of the renderer's texts are the same key with the same values. */
function sameText(a: SettingsHostText, b: SettingsHostText): boolean {
  if (a === b)
    return true;
  const av = a.vars ?? [], bv = b.vars ?? [];
  if (a.key !== b.key || av.length !== bv.length)
    return false;
  for (let i = 0; i < av.length; i++) {
    const x = av[i], y = bv[i];
    if (x === y)
      continue;
    if (typeof x !== "object" || typeof y !== "object" || x === undefined || y === undefined || !sameText(x, y))
      return false;
  }
  return true;
}

/** Whether two rows the renderer gave read the same, field by field, its texts by their keys and values. */
function sameRaw(a: SettingsHostRow, b: SettingsHostRow): boolean {
  return a.value === b.value && a.shown === b.shown && a.fixed === b.fixed && sameText(a.text, b.text)
    && sameText(a.hint, b.hint) && sameText(a.locked, b.locked);
}

export function rows(keys: readonly string[]): (Row | null)[] {
  langNow();
  if (saidLang !== lastLang) {
    lastLang = saidLang;
    lastRows.clear();
  }
  return raw.rows(keys).map((s, i) => {
    const key = keys[i] ?? "";
    if (s === null)
      return null;
    const was = lastRows.get(key);
    if (was !== undefined && sameRaw(was.raw, s))
      return was.out;
    const out = row(key, s) as Row;
    lastRows.set(key, { raw: s, out });
    return out;
  });
}

export function texts(...args: Parameters<typeof raw.texts>): string[] {
  return raw.texts(...args).map(say);
}

export function binding(...args: Parameters<typeof raw.binding>): Binding | null {
  const b = raw.binding(...args);
  if (b === null)
    return null;
  return { ...b, pad: b.pad && [say(b.pad[0]), say(b.pad[1])], keys: [say(b.keys[0]), say(b.keys[1])],
    toggle: b.toggle === null ? null : say(b.toggle),
    inputs: b.inputs.map((i) => ({ ...i, name: say(i.name) })) };
}

export function bindQuestion(...args: Parameters<typeof raw.bindQuestion>): string {
  return say(raw.bindQuestion(...args));
}
