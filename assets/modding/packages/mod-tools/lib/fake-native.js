// The fake game's native source mods (longshot/native; docs/modding/native.md): the functions a native mod's C exports,
// stood in for by JavaScript a test registers, so a mod's script is tested without its library or the game. The checks and
// messages are host/modapi/native.c's and native_core.c's where a test reads them.
//
//   game.native.register(name, fn)       the mod's own native function name (its C's export_fn), or "<owner>/<name>:<fn>"
//                                        for a dependency's: fn gets the arguments as plain values and returns one
//   game.native.calls                    every call made: { mod, name, args, result } (result undefined when it failed)
//   game.native.off(mod)                 that native mod turned off in the game: its functions are not called

import { ApiError } from "./services.js";

export const ARGS_MAX = 16;
export const DEPTH = 8;
export const STRING_MAX = 1 << 20;
export const RESULT_MAX = 256 << 10;

/** The reason a value cannot cross between a script and native code, or "" */
export function nativeValueProblem(v, depth = 0) {
  if (v === null || typeof v === "boolean" || typeof v === "string")
    return typeof v === "string" && Buffer.byteLength(v, "utf8") > STRING_MAX ? "a string over 1 MB" : "";
  if (typeof v === "number") return Number.isFinite(v) ? "" : "a number that is not finite (JSON has none)";
  if (Array.isArray(v)) {
    if (depth >= DEPTH) return `arrays more than ${DEPTH} deep`;
    for (const x of v) {
      const p = nativeValueProblem(x, depth + 1);
      if (p) return p;
    }
    return "";
  }
  return typeof v === "object" ? "an object (native functions take null, booleans, numbers, strings and arrays)"
    : `a ${typeof v}`;
}

export class FakeNative {
  constructor(game) {
    this._game = game;
    this._fns = new Map();   // "<mod>:<name>" -> fn
    this._off = new Set();
    /** Every call made, in order */
    this.calls = [];
  }

  register(name, fn) {
    if (typeof fn !== "function") throw new Error("native.register: a function stands in for the native one");
    const [mod, fnName] = this._split(name, this._game.manifest.id);
    if (!/^[A-Za-z0-9_.]{1,63}$/.test(fnName))
      throw new Error(`native.register: "${fnName}" is not a name export_fn takes (1 to 63 of A-Z, a-z, 0-9, _ and .)`);
    this._fns.set(`${mod}:${fnName}`, fn);
    return this;
  }

  off(mod = this._game.manifest.id) {
    this._off.add(mod);
    return this;
  }

  _split(name, own) {
    const at = name.lastIndexOf(":");
    return at < 0 ? [own, name] : [name.slice(0, at), name.slice(at + 1)];
  }

  _call(name, args) {
    const manifest = this._game.manifest;
    const [mod, fnName] = this._split(name, manifest.id);
    const fail = (reason, message) => { throw new ApiError("ModCallError", `longshot/native call(): ${message}`, { mod, reason }); };
    if (mod !== manifest.id) {
      const deps = (manifest.dependencies ?? []).map((d) => d.trim().replace(/^(\(\?\)|\?|~)\s*/, "").split(/\s+/)[0]);
      if (!deps.includes(mod)) fail("refused", `${mod} is not in this mod's dependencies`);
      // (host/modapi/native.c: another mod's native code runs as the player, so the caller holds native itself)
      if (!this._game.granted.has("native"))
        throw new ApiError("PermissionError", `longshot/native call(): calling ${mod}'s native code needs the permission `
          + `native (it runs as you, with full access to your PC): ${manifest.id} is not granted it`, { permission: "native" });
    }
    if (!Array.isArray(args) || args.length > ARGS_MAX)
      throw new ApiError("ArgumentError", `longshot/native call(): the arguments are an array of at most ${ARGS_MAX} values`);
    const problem = nativeValueProblem(args);
    if (problem) fail("value", `an argument cannot cross: ${problem}`);
    const fn = this._fns.get(`${mod}:${fnName}`);
    if (this._off.has(mod)) fail("not-running", `the native mod ${mod} is turned off`);
    if (!fn) fail("no-export", `${mod} exports no native function "${fnName}"`);
    const record = { mod, name: fnName, args: JSON.parse(JSON.stringify(args)), result: undefined };
    this.calls.push(record);
    let result;
    try {
      result = fn(...JSON.parse(JSON.stringify(args)));
    } catch (e) {
      fail("threw", `${mod}'s ${fnName} failed: ${e?.message ?? e}`);
    }
    if (result === undefined) result = null;
    const bad = nativeValueProblem(result);
    if (bad) fail("value", `${mod}'s ${fnName} returned what is not a value: ${bad}`);
    if (Buffer.byteLength(JSON.stringify(result), "utf8") > RESULT_MAX)
      throw new ApiError("LimitError", `longshot/native call(): ${mod}'s ${fnName} returned what is not a value: its result is over ${RESULT_MAX} bytes as JSON`);
    record.result = result;
    return JSON.parse(JSON.stringify(result));
  }
}
