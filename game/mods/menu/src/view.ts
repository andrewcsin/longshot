// What the menu shows, worked out from the renderer's declarations and rows (longshot/settings-host), apart from the
// drawing: the values of a row, a slider's unit, a row's help, a page's rows and sections, the questions asked first.
// Pure, so the drawing (main.tsx) and the tests read the same rules. The rules are the ones the Rust Settings mod had
// (game/mods/settings/src/view.rs), and the C++ menu's before it (docs/dev/reference/settings-declarations.md).

import type { SettingsHostDecl, SettingsHostRow } from "longshot/settings-host";

/** The Mods tab's id among the renderer's tabs: its body is a slot the Mods tab mod (system/mods-tab) fills. */
export const MODS_TAB = "mods";
/** That slot's name. */
export const MODS_SLOT = "mods";
/** The most options a Choice takes (the UI channel's cap). */
export const CHOICES = 64;

/** A binding's slots and values (MKWVK_BIND). */
export const BIND = { pad: [0, 1], keys: [2, 3], toggle: 4 } as const;
/** The value that binds code to slot (null clears it), as the renderer's texts name an input. */
export const bindValue = (slot: number, code: number | null): number => (slot << 16) | (code ?? 0xffff);

/** renderer_setting_text's values beside a row's own (vk_api.h MKWVK_TEXT_*; host_sys::renderer_settings::dialog):
 *  a question's title (a confirm's too), a confirm's yes, a binding's question's title and yes. */
export const DIALOG = { title: 0x7fff0001, yes: 0x7fff0002, swapTitle: 0x7fff0003, swapYes: 0x7fff0004 } as const;

/** What a question's yes does. */
export type Then =
  | { readonly kind: "press" }
  | { readonly kind: "set"; readonly value: number }
  | { readonly kind: "bind"; readonly slot: number; readonly input: number | string | null };

/** A row's question before it acts. */
export interface Asking {
  readonly key: string;
  readonly title: string;
  readonly question: string;
  /** The yes button's text: the row's verb, or its label. */
  readonly yes: string;
  /** Yes is the answer chosen first (a binding's Swap); else Cancel is. */
  readonly yesDefault: boolean;
  readonly then: Then;
}

/** What is shown: a tab of the strip, a page a link opened (from that tab), a question in the page's stead. */
export interface View {
  readonly tab: number;
  readonly page: { readonly id: string; readonly label: string } | null;
  readonly asking: Asking | null;
}

export const START: View = { tab: 0, page: null, asking: null };

/** The help shown while a row has the focus: its help, then the line about its value, then why it is locked. */
export function helpOf(d: SettingsHostDecl, s: SettingsHostRow): string {
  return [d.help, s.hint, s.locked].filter((t) => t !== "").join("\n\n");
}

/** A row's values from lo to hi in its steps, at most `most` (null past that). */
export function valuesOf(d: SettingsHostDecl, most: number): number[] | null {
  const step = Math.max(d.step, 1);
  const out: number[] = [];
  for (let v = d.lo; v <= d.hi; v += step) {
    if (out.length === most)
      return null;
    out.push(v);
  }
  return out;
}

/** A slider's unit when its texts are its numbers and that unit ("50%"), checked at its ends and its value now; null
 *  when they are texts of their own ("Native", "Auto"). `text` gives a value's text. */
export function unitOf(d: SettingsHostDecl, now: number, text: (v: number) => string): string | null {
  let unit: string | null = null;
  for (const v of [d.lo, d.hi, now]) {
    const t = text(v);
    const n = String(v);
    if (!t.startsWith(n))
      return null;
    const rest = t.slice(n.length);
    if (/^[0-9]/.test(rest) || (unit !== null && unit !== rest))
      return null;
    unit = rest;
  }
  return unit;
}

/** A row's question, its yes doing `then`. */
export function askingOf(d: SettingsHostDecl, then: Then): Asking {
  // (the old dialog's words when the renderer gives them: "Enable Debug Tools?", "Reset bindings?")
  return { key: d.key, title: d.confirmTitle || d.label, question: d.confirm, yes: d.confirmYes || d.verb || d.label,
    yesDefault: false, then };
}

/** A binding's question ("F7 is used by Jump."): Swap, chosen first, binds it anyway; Cancel changes nothing. */
export function swapOf(d: SettingsHostDecl, words: { swapTitle: string; swapYes: string }, question: string, slot: number,
  input: number | string | null): Asking {
  return { key: d.key, title: words.swapTitle || d.label, question, yes: words.swapYes || "Swap", yesDefault: true,
    then: { kind: "bind", slot, input } };
}

/** A row's state: the renderer's for a row it answers, and shown for one it has no state for (a button, a link, a
 *  line); null for a row with a value and no state. */
export function rowState(d: SettingsHostDecl, s: SettingsHostRow | null): SettingsHostRow | null {
  if (s)
    return s;
  if (d.kind === "button" || d.kind === "link" || d.kind === "line")
    return { value: 0, shown: true, fixed: false, text: "", hint: "", locked: "" };
  return null;
}

/** A page's lines in order: a section (its heading) once it has a row shown, then each row shown. */
export type Line = { readonly heading: SettingsHostDecl } | { readonly row: SettingsHostDecl; readonly state: SettingsHostRow };

export function pageLines(decls: readonly SettingsHostDecl[], page: string,
  stateOf: (key: string) => SettingsHostRow | null): Line[] {
  const out: Line[] = [];
  let pending: SettingsHostDecl | null = null;
  for (const d of decls) {
    if (d.page !== page)
      continue;
    if (d.kind === "heading") {
      pending = d;
      continue;
    }
    if (d.kind === "tab" || d.kind === "page")
      continue;
    const s = rowState(d, stateOf(d.key));
    if (!s || !s.shown)
      continue;
    if (pending) {
      out.push({ heading: pending });
      pending = null;
    }
    out.push({ row: d, state: s });
  }
  return out;
}

/** The keys of a page's rows (the ones the renderer answers a state for). */
export function pageKeys(decls: readonly SettingsHostDecl[], page: string): string[] {
  return decls.filter((d) => d.page === page && d.kind !== "heading" && d.kind !== "tab" && d.kind !== "page"
    && d.kind !== "question").map((d) => d.key);
}

/** The menu's own questions (not rows: Restart Needed, Keep changes?), read every frame while the menu is open. */
export function questionsOf(decls: readonly SettingsHostDecl[]): SettingsHostDecl[] {
  return decls.filter((d) => d.kind === "question");
}

/** The tabs, in order. */
export function tabsOf(decls: readonly SettingsHostDecl[]): SettingsHostDecl[] {
  return decls.filter((d) => d.kind === "tab");
}

/** The focus keys a row's inputs have, in order (a test's parity with the old menu). */
export function focusKeys(d: SettingsHostDecl, s: SettingsHostRow, padSlots: boolean, toggle: boolean): string[] {
  switch (d.kind) {
    case "toggle": case "slider": case "text": case "button": case "link":
      return [d.key];
    case "choice":
      return d.verb ? [d.key, `${d.key}:press`] : [d.key];
    case "binding":
      return [...(padSlots ? [`${d.key}:pad0`, `${d.key}:pad1`] : []), `${d.key}:key2`, `${d.key}:key3`,
        ...(toggle ? [`${d.key}:toggle`] : []), `${d.key}:reset`];
    default:
      void s;
      return [];
  }
}
