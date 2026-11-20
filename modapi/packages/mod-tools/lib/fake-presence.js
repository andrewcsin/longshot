// The fake game's longshot/presence (system mods only: docs/modding/system-mods.md#the-discord-status), as
// host/modapi/presence.c and host/discord_activity.c make it: set() keeps the activity whole, as Discord would get it
// (each text cut to 128 bytes at a whole character and left out under 2; a picture that is no art asset's key nor an
// https:// link is Longshot's own, "longshot"), clear() keeps none, options() gives what a test set. The fake game sends
// nothing: game.presence holds what the host would send, and every call in order.

import { ApiError } from "./services.js";

const TEXT_MAX = 1024;   // (a text's bytes at most: presence.c's PRESENCE_TEXT_MAX)
const LINE_MAX = 128;    // (Discord's: discord_activity.c DISCORD_LINE_MAX)

const bytes = (s) => Buffer.from(s, "utf8");

/** A text cut to Discord's 128 bytes at a whole character; null when shorter than its 2 */
function line(s) {
  if (s === undefined) return null;
  let b = bytes(s);
  if (b.length > LINE_MAX) {
    let n = LINE_MAX;
    while (n && (b[n] & 0xc0) === 0x80) n--;
    b = b.subarray(0, n);
  }
  return b.length >= 2 ? b.toString("utf8") : null;
}

/** (an art asset's key, letters, digits, _ and -, at most 32; or an https:// link with no space, quote or backslash) */
function validImage(s) {
  if (typeof s !== "string" || !s.length || bytes(s).length > 256) return false;
  if (s.startsWith("https://")) return s.length > 8 && !/[\x00-\x20"\\]/.test(s);
  return bytes(s).length <= 32 && /^[A-Za-z0-9_-]+$/.test(s);
}

export class FakePresence {
  constructor() {
    /** What the host would send now: {details?, state?, largeImage, largeText?, startTimestamp?}, or null (cleared, none) */
    this.activity = null;
    /** Every call: {frame, op: "set" | "clear", activity?} */
    this.calls = [];
    /** Whether a Discord client is connected (what set() answers) */
    this.connected = true;
    this._options = { text: null, image: null, imageText: null, gameStarted: 1700000000 };
  }

  /** What presence.options() gives: the player's lines of longshot_options.ini (null each when not there), the start */
  setOptions(partial) {
    this._options = { ...this._options, ...partial };
  }

  _set(game, a) {
    for (const k of ["details", "state", "largeImage", "largeText"])
      if (a[k] !== undefined && bytes(a[k]).length > TEXT_MAX)
        throw new ApiError("LimitError", `longshot/presence set(): ${k} is ${bytes(a[k]).length} bytes, more than ${TEXT_MAX}`);
    const sent = {};
    const details = line(a.details), state = line(a.state), largeText = line(a.largeText);
    if (details !== null) sent.details = details;
    if (state !== null) sent.state = state;
    sent.largeImage = validImage(a.largeImage) ? a.largeImage : "longshot";
    if (largeText !== null) sent.largeText = largeText;
    if (a.startTimestamp !== undefined) sent.startTimestamp = a.startTimestamp;
    this.activity = sent;
    this.calls.push({ frame: game.frame, op: "set", activity: sent });
    return this.connected;
  }

  _clear(game) {
    this.activity = null;
    this.calls.push({ frame: game.frame, op: "clear" });
  }

  _get() {
    return { ...this._options };
  }
}
