// longshot/settings-host with its texts in the menu's language: the renderer gives them in English and the menu translates
// them (tr.ts) as they are read, so the drawing (main.tsx) and the rules (view.ts) see one language. Its values, keys and
// flags are the renderer's as they are; `raw` is the module itself, for what reads a text's numbers (a slider's unit).

import * as raw from "longshot/settings-host";
import type { SettingsHostBinding, SettingsHostDecl, SettingsHostRow } from "longshot/settings-host";
import { tr } from "./tr.ts";

export { raw };
export const { state, set, press, putText, bind, changed } = raw;

function decl(d: SettingsHostDecl): SettingsHostDecl {
  return { ...d, label: tr(d.label), help: tr(d.help), choices: d.choices.map(tr), verb: tr(d.verb), confirm: tr(d.confirm),
    confirmTitle: tr(d.confirmTitle), confirmYes: tr(d.confirmYes) };
}

function row(s: SettingsHostRow | null): SettingsHostRow | null {
  return s && { ...s, text: s.text.includes("\t") ? s.text.split("\t").map(tr).join("\t") : tr(s.text), hint: tr(s.hint),
    locked: tr(s.locked) };
}

/** The declarations, translated (the read itself as the module's: ready or not, and its generation). */
export function decls(): ReturnType<typeof raw.decls> {
  const d = raw.decls();
  return d.ready ? { ...d, decls: d.decls.map(decl) } : d;
}

export function rows(...args: Parameters<typeof raw.rows>): (SettingsHostRow | null)[] {
  return raw.rows(...args).map(row);
}

export function texts(...args: Parameters<typeof raw.texts>): string[] {
  return raw.texts(...args).map(tr);
}

export function binding(...args: Parameters<typeof raw.binding>): SettingsHostBinding | null {
  const b = raw.binding(...args);
  if (b === null)
    return null;
  return { ...b, pad: b.pad && [tr(b.pad[0]), tr(b.pad[1])], keys: [tr(b.keys[0]), tr(b.keys[1])],
    toggle: b.toggle === null ? null : tr(b.toggle), swapTitle: tr(b.swapTitle), swapYes: tr(b.swapYes),
    inputs: b.inputs.map((i) => ({ ...i, name: tr(i.name) })) };
}

export function bindQuestion(...args: Parameters<typeof raw.bindQuestion>): string {
  return tr(raw.bindQuestion(...args));
}
