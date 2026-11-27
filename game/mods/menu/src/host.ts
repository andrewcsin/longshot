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

/** The language read again (once a read of the renderer's, never once a text): another clears the literals kept. */
function langNow(): void {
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
  if (text.vars.length !== 0)
    return look(text.key, text.vars);
  let out = said.get(text.key);
  if (out === undefined) {
    out = look(text.key);
    said.set(text.key, out);
  }
  return out;
}

/** A declaration, its texts in the menu's language. */
export type Decl = Omit<SettingsHostDecl, "label" | "help" | "choices" | "verb" | "confirm">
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
type Lazy = Record<string, unknown> & { [RAW]: SettingsHostDecl; [SHOWN]: Record<string, unknown> };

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

function decl(d: SettingsHostDecl): Decl {
  const o = Object.create(LAZY) as Lazy;
  for (const k of Object.keys(d))
    if (!TEXT_SET.has(k))
      o[k] = (d as unknown as Record<string, unknown>)[k];
  o[RAW] = d;
  o[SHOWN] = {};
  return o as unknown as Decl;
}

/** The text rows' keys, from the declarations read last: their text is the player's, shown as it is. */
let typed: ReadonlySet<string> = new Set();

function row(key: string, s: SettingsHostRow | null): Row | null {
  if (!s)
    return null;
  // (a binding's inputs, tab-separated: each a key of its own)
  const text = typed.has(key) ? s.text.key
    : s.text.key.includes("\t") ? s.text.key.split("\t").map((p) => (p ? look(p) : p)).join("\t") : say(s.text);
  return { ...s, text, hint: say(s.hint), locked: say(s.locked) };
}

/** The declarations as read: the read alone, the generation's heaviest call (`made` turns them into the menu's). */
export type ReadDecls = { readonly generation: number; readonly decls: readonly SettingsHostDecl[] };
export function readDecls(): ReadDecls {
  return raw.decls();
}

/** Declarations read (`readDecls`) as the menu's, translated: a frame's work of its own after the read's. */
export function made(d: ReadDecls): { generation: number; decls: Decl[] } {
  langNow();
  typed = new Set(d.decls.filter((x) => x.kind === "text").map((x) => x.key));
  return { generation: d.generation, decls: d.decls.map(decl) };
}

/** The declarations, translated (the read itself as the module's, and its generation). */
export function decls(): { generation: number; decls: Decl[] } {
  return made(readDecls());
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
  if (a.key !== b.key || a.vars.length !== b.vars.length)
    return false;
  for (let i = 0; i < a.vars.length; i++) {
    const x = a.vars[i], y = b.vars[i];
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
