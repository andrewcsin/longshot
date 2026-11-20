// Built from src/mods.ts by longshot-mod build (typescript 6.0.3). Do not edit: change the source and build again.
// What other mods set in the Discord status (system/discord's exports, docs/modding/system-mods.md#other-mods-and-the-
// status): each calling mod has one slot, keyed by caller(); the slot of the highest priority shows, the latest set on a
// tie; with none, the status is the mod's own (the place and the hearts). Plain functions, no API: main.ts keeps the
// slots and asks these what a request is and which slot wins.
//
// A caller sets the two lines and the small picture with its text, and may set the time the status counts from (a
// timer's split). The large picture, its text and the application stay the player's (the mod's settings): they say
// which game and build this is, so another mod never passes for a different game or hides the version.
import { line, imageOk } from "./discord.js";
import { utf8 } from "./status.js";
/** A slot's priority when the call gives none */
export const PRIORITY_DEFAULT = 50;
/** Calls of setActivity and clearActivity one mod makes in a window, at most (the next is LimitError) */
export const CALLS_PER_WINDOW = 10;
/** The window those calls are counted in, seconds */
export const CALL_WINDOW_S = 10;
/** The fields a request may have */
export const FIELDS = ["details", "state", "smallImage", "smallText", "startTimestamp", "priority"];
/** A line as Discord takes it: cut to 128 bytes at a whole letter, "" when under 2 bytes (left out) */
const kept = (s) => {
    const cut = line(s);
    return utf8(cut).length >= 2 ? cut : "";
};
/**
 * A request as a slot, or the problem with it (ArgumentError's text): a plain object of FIELDS only; texts are strings
 * (cut to Discord's 128 bytes, a line under 2 bytes left out); smallImage an art asset's key or an https:// link;
 * startTimestamp whole Unix seconds (2001 to 2286); priority a whole number 0 to 100.
 */
export function slotOf(mod, req, seq) {
    if (req === null || typeof req !== "object" || Array.isArray(req))
        return "setActivity takes an object: { details, state, smallImage, smallText, startTimestamp, priority }";
    const r = req;
    for (const k of Object.keys(r))
        if (!FIELDS.includes(k))
            return `setActivity: "${k}" is not a field (${FIELDS.join(", ")})`;
    for (const k of ["details", "state", "smallImage", "smallText"])
        if (r[k] !== undefined && typeof r[k] !== "string")
            return `setActivity: ${k} is a string`;
    const smallImage = r.smallImage ?? "";
    if (smallImage !== "" && !imageOk(smallImage))
        return "setActivity: smallImage is an art asset's key of the Discord application (1 to 32 of letters, digits, _ and "
            + "-) or an https:// link to a picture (no space, quote or backslash, at most 256 bytes)";
    const start = r.startTimestamp;
    if (start !== undefined && !(typeof start === "number" && Number.isInteger(start) && start >= 1e9 && start < 1e10))
        return "setActivity: startTimestamp is whole Unix seconds (from 1000000000 to 9999999999)";
    const priority = r.priority ?? PRIORITY_DEFAULT;
    if (!(typeof priority === "number" && Number.isInteger(priority) && priority >= 0 && priority <= 100))
        return "setActivity: priority is a whole number from 0 to 100";
    return {
        mod, details: kept(r.details ?? ""), state: kept(r.state ?? ""),
        smallImage, smallText: smallImage ? kept(r.smallText ?? "") : "",
        startTimestamp: typeof start === "number" ? start : null, priority, seq,
    };
}
/** The slot that shows: the highest priority, the latest set on a tie; null with none */
export function winner(slots) {
    let best = null;
    for (const s of slots)
        if (!best || s.priority > best.priority || (s.priority === best.priority && s.seq > best.seq))
            best = s;
    return best;
}
