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

/** The menu's language as last read (trRefresh), and the texts translated in it: each looked up once, not once a read
 *  (a lookup and the language are a call each to the game, and a page's rows are hundreds of texts). */
let langAt: string | null = null;
const done = new Map<string, string>();
/** Texts kept at most: past it they are looked up again. */
const DONE_MAX = 8192;

/** The menu's language read again (once a read of the renderer's rows, not once a text): another clears the texts kept. */
export function trRefresh(): void {
  const l = lang();
  if (l !== langAt) {
    langAt = l;
    done.clear();
  }
}

/** `text` in the menu's language (itself in English, or when no table has it). */
export function tr(text: string): string {
  if (!text)
    return text;
  if (langAt === null)
    trRefresh();
  const kept = done.get(text);
  if (kept !== undefined)
    return kept;
  const l = langAt ?? "en";
  const out = l === "en" || l.startsWith("en-") ? text : lookUp(text);
  if (done.size >= DONE_MAX)
    done.clear();
  done.set(text, out);
  return out;
}

function lookUp(text: string): string {
  // (a text of paragraphs the renderer joined, a hint and its After restart tag: each looked up alone)
  if (text.includes("\n\n") && t(text) === text)
    return text.split("\n\n").map((p) => (p ? lookUp(p) : p)).join("\n\n");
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
