// The tab's own words in the menu's language (longshot/i18n's t), each looked up once a language: a lookup is a call to
// the game, which asks the renderer the menu's language, and the list's drawing is many of them. langNow reads the
// language once a drawing of the tab; another clears the words kept.

import { lang, t as lookUp } from "longshot/i18n";

/** Words kept at most: past it they are looked up again. */
const KEPT_MAX = 4096;

let at: string | null = null;
const kept = new Map<string, string>();

/** The menu's language, read again: the words kept are cleared when it changed. */
export function langNow(): string {
  const l = lang();
  if (l !== at) {
    at = l;
    kept.clear();
  }
  return l;
}

/** `key` in the menu's language, its `{name}` parts filled in from `vars` (longshot/i18n's t, kept). */
export function t(...args: Parameters<typeof lookUp>): string {
  if (at === null)
    langNow();
  const [key, vars] = args;
  const k = vars === undefined ? key : `${key}\u0000${JSON.stringify(vars)}`;
  let text = kept.get(k);
  if (text === undefined) {
    text = lookUp(...args);
    if (kept.size >= KEPT_MAX)
      kept.clear();
    kept.set(k, text);
  }
  return text;
}
