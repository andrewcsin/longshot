// Skip title screen's fixed parts: its settings' keys, its sites, the capture rules over them and the opening's
// events (main.ts uses them; the tests check them without the game).

/** The setting's key: the Gameplay tab's row, as longshot_options.ini holds it. */
export const KEY = "skip_title_screen";
/** Skip opening's key (the Insert menu's row; HOS_OPT_SKIP_OPENING was its number). */
export const OPENING_KEY = "skip_opening";
/** The sites whose waits the skip hears. */
export const SITES = ["menu.buttonWait", "menu.buttonWaitNoDecideAnim"] as const;
/** The opening's two events, skipped with Skip opening on. */
export const OPENING_EVENTS = ["Opening_Introduction", "Opening_LoadingKokiriForest"] as const;
/** How long a press holds its button (the C's "0:A/200"). */
export const PRESS_SECONDS = 0.2;

/** Each site's capture, by its name, in SITES' order: a lower-case letter then letters and digits, and each one
 *  rule's (longshot/hooks refuses a name given twice). */
export const CAPTURES = ["screenA", "screenB"] as const;
/** The capture rules: each wait's screen name, as the game reads it next ([[node + 0xe8] & ~3], at most 47 bytes). */
export const RULES = `format = 1
${SITES.map((site, i) => `[[rule]]
site    = "${site}"
capture = { name = "${CAPTURES[i]}", kind = "ring", text = { at = "[wait+0xe8]&~3:ptr", max = 47 } }
`).join("")}`;
