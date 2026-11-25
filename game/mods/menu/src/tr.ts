// The menu's translations (longshot/i18n): the renderer gives every text in English, and each is looked up in the menu's
// language in strings/<lang>.json, keyed by its English text. A text the renderer made from a printf format ("3 of 9"
// from "%d of %d") is translated through the format's translation, its parts put back in their order; a %s part is looked
// up in turn. English, or a text no table has, is shown as it is.

import { lang, t } from "longshot/i18n";
import { FORMATS } from "./formats.js";

const CONVERSION = /%(?:\.\d+)?[dsucf]|%%/g;

/** A format as a pattern that matches the texts made from it, its conversions captured. */
function patternOf(format: string): RegExp {
  let out = "";
  let at = 0;
  for (const m of format.matchAll(CONVERSION)) {
    out += format.slice(at, m.index).replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
    const c = m[0];
    out += c === "%%" ? "%" : c.endsWith("s") || c.endsWith("c") ? "(.+?)" : "(-?[0-9]+(?:\\.[0-9]+)?)";
    at = (m.index ?? 0) + c.length;
  }
  return new RegExp(`^${out}${format.slice(at).replace(/[.*+?^${}()|[\]\\]/g, "\\$&")}$`, "s");
}

/** `format` with its conversions replaced by `parts`, in order. */
export function fillFormat(format: string, parts: readonly string[]): string {
  let i = 0;
  return format.replace(CONVERSION, (c) => (c === "%%" ? "%" : parts[i++] ?? ""));
}

let patterns: readonly [string, RegExp][] | null = null;

/** Whether the menu's language is English: nothing to look up. */
function english(): boolean {
  const l = lang();
  return l === "en" || l.startsWith("en-");
}

/** `text` in the menu's language (itself in English, or when no table has it). */
export function tr(text: string): string {
  if (!text || english())
    return text;
  // (a text of paragraphs the renderer joined, a hint and its After restart tag: each looked up alone)
  if (text.includes("\n\n") && t(text) === text)
    return text.split("\n\n").map(tr).join("\n\n");
  const own = t(text);
  if (own !== text)
    return own;
  patterns ??= FORMATS.map((f) => [f, patternOf(f)] as [string, RegExp]);
  for (const [format, re] of patterns) {
    const m = re.exec(text);
    if (!m)
      continue;
    const translated = t(format);
    if (translated === format)
      return text;
    const parts = m.slice(1).map((p) => (/^-?[0-9.]+$/.test(p) ? p : t(p)));
    return fillFormat(translated, parts);
  }
  return text;
}
