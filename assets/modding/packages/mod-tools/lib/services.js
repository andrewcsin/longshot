// The fake game's services: what each function of the schema does here, against the state a test scripted, what
// each event carries, and the value of each constant the host provides. lib/fake-game.js refuses to start when this
// does not match lib/schema.json exactly, so a function added to the schema needs its fake here in the same change
// (docs/modding/api-schema.md).
//
// Each service gets the FakeGame, then the arguments the prelude already checked against the schema. What it returns
// is checked against the schema's return type before the script sees it. Storage's are lib/storage.js's (game._storage):
// one fake a binding of the Store interface, each telling it which scope.
//
// An event's payload is built only when something listens; undefined means it did not happen in this frame.

import { valueProblem } from "./settings.js";
import { memoryRead, memoryWrite, romfsRead, romfsSize } from "./fake-unsafe.js";
import * as fakeFiles from "./fake-files.js";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

// ---- longshot/capture's fake (the caps of game/crates/api services/capture.rs) ----

export const THUMB_CAPS = Object.freeze({ held: 16, pending: 4, sideMin: 16, sideMax: 256, side: 128, saved: 64 });

function thumbs(game) {
  if (!game._thumbs)
    game._thumbs = new Map(), game._thumbNext = 0;
  return game._thumbs;
}
function thumbsSaved(game) {
  if (!game.thumbnailsSaved)
    game.thumbnailsSaved = new Map();
  return game.thumbnailsSaved;
}
function thumbName(name) {
  if (typeof name !== "string" || !/^[a-z0-9_-]{1,64}$/.test(name))
    throw new ApiError("ArgumentError", `"${String(name).slice(0, 40)}" is not a thumbnail's name: 1 to 64 of a-z, 0-9, '_' and '-'`);
  return name;
}
/** A thumbnail as it is at this frame: a pending one is taken the frame after it was asked */
function thumb(game, id, what) {
  const t = thumbs(game).get(id);
  if (!t)
    throw new ApiError("StaleHandleError", `Thumbnail.${what}(): the thumbnail was released`);
  if (t.state === "pending" && game.frame > t.askedAt) {
    if (game.captureFails)
      t.state = "failed", t.failure = "the renderer could not copy the picture";
    else
      t.state = "ready";
  }
  return t;
}
function thumbAdd(game, t) {
  const all = thumbs(game);
  if (all.size >= THUMB_CAPS.held)
    throw new ApiError("LimitError", `a mod holds at most ${THUMB_CAPS.held} thumbnails: release one first`);
  const id = ++game._thumbNext;
  all.set(id, { src: `capture:${id}`, failure: "", askedAt: game.frame, ...t });
  return id;
}
function thumbAsk(game, options) {
  const r = options.rect ?? {}, s = options.size ?? {};
  const x = r.x ?? 0, y = r.y ?? 0, w = r.width ?? 1 - x, h = r.height ?? 1 - y;
  const inside = (v) => Number.isFinite(v) && v >= 0 && v <= 1;
  if (![x, y, w, h].every(inside) || w < 0.01 || h < 0.01 || x + w > 1.0001 || y + h > 1.0001)
    throw new ApiError("ArgumentError", "a thumbnail's rect is a part of the picture: x, y, width and height from 0 to 1, "
      + "within it, at least 0.01 each way");
  const side = (v) => {
    const n = v ?? THUMB_CAPS.side;
    if (!Number.isInteger(n) || n < THUMB_CAPS.sideMin || n > THUMB_CAPS.sideMax)
      throw new ApiError("ArgumentError", `a thumbnail's size is ${THUMB_CAPS.sideMin} to ${THUMB_CAPS.sideMax} pixels each way, not ${n}`);
    return n;
  };
  const width = side(s.width), height = side(s.height);
  const pending = [...thumbs(game).values()].filter((t) => t.state === "pending").length;
  if (pending >= THUMB_CAPS.pending)
    throw new ApiError("LimitError", `a mod has at most ${THUMB_CAPS.pending} thumbnails waiting for the picture: wait for one to be taken`);
  return thumbAdd(game, { state: "pending", width, height });
}
function thumbLoad(game, name) {
  const kept = thumbsSaved(game).get(thumbName(name));
  if (!kept)
    throw new ApiError("NotFoundError", `the mod saved no thumbnail "${name}"`);
  return thumbAdd(game, { state: "ready", width: kept.width, height: kept.height });
}
function thumbSave(game, id, name) {
  const t = thumb(game, id, "save");
  thumbName(name);
  if (t.state !== "ready")
    throw new ApiError("ContextError", "the thumbnail is not taken: save it once its state() is ready");
  const saved = thumbsSaved(game);
  if (saved.size >= THUMB_CAPS.saved && !saved.has(name))
    throw new ApiError("LimitError", `a mod keeps at most ${THUMB_CAPS.saved} thumbnails: remove one first`);
  saved.set(name, { width: t.width, height: t.height });
}
/** A thumbnail's src as the mod's UI shows it (lib/fake-ui.js): ready with its size, loading or failed */
export function capturedImage(game, src) {
  const t = [...thumbs(game).entries()].find(([, x]) => x.src === src);
  if (!t)
    return { state: "failed", why: "the mod has no thumbnail of that src (released, or another mod's)" };
  const now = thumb(game, t[0], "src");
  if (now.state === "pending")
    return { state: "loading" };
  if (now.state === "failed")
    return { state: "failed", why: now.failure };
  return { state: "ready", width: now.width, height: now.height, bytes: now.width * now.height * 4 };
}

export class ApiError extends Error {
  /**
   * An error a script sees as the API's class of that name (one of the schema's errors), with its fields.
   * @param {string} name  the class: "UnknownNameError"
   * @param {string} message
   * @param {Record<string, string>} [fields]  the class's fields: { list, value }
   */
  constructor(name, message, fields = {}) {
    super(message);
    Object.defineProperty(this, "name", { value: name, writable: true, configurable: true });
    this.fields = fields;
  }
}

// The write rules (game.flags.toml's [[writable]], [[deny]] and [[range]], schema.json's "writes"): the tables
// host/modapi/writes.c applies, in the same order, so a write refused in the game is refused here with the same error,
// and taken writes are made at the same moment: after the frame's update listeners (game._applyWrites).
export const WRITES = JSON.parse(fs.readFileSync(path.join(path.dirname(fileURLToPath(import.meta.url)), "schema.json"),
  "utf8")).writes;

/**
 * The checks of one write, as host/modapi/writes.c makes them at the call, in the same order: the deny list
 * (WriteRefusedError, reason "deny"), play only (not now: returns "later"), the flag's existence (UnknownNameError; for
 * player.set, "later"), its kind (WriteRefusedError, reason "kind"), its kind's values and its range (ArgumentError).
 * Returns the pending write, "later", or throws. Every attempt is kept in game.writes (the twin of the game's dev-mode
 * trace), with result "ok" (made after update), "later", or the error's name.
 * @param {string} call     "game.flags.set" or "player.set"
 * @param {boolean} player  player.set: a missing flag is "not now" there, not UnknownNameError
 */
// ---- storage.saves: the save profile, as game/crates/api's profiles choose it for this one mod (the fake game runs
// one): its own profile when it declares "saves": "separate" or asks for save.flags, named by game.saveProfileName
// (the name it chose for this start: null until a test sets it); profile(name) keeps the name for the next start in
// game.saveProfileNext. ----

function ownProfile(game) {
  const m = game.manifest ?? {};
  const asks = [...(m.permissions ?? []), ...(m.optionalPermissions ?? [])].includes("save.flags");
  return { own: m.saves === "separate" || asks, flags: asks };
}

function savesCurrent(game) {
  const { own, flags } = ownProfile(game);
  if (!own)
    return { id: "default", separate: false, vanillaCompatible: true, name: null };
  const name = game.saveProfileName ?? null;
  const id = String(game.manifest.id).replace(/[/\\:]/g, "~") + (name ? `@${name}` : "");
  return { id, separate: true, vanillaCompatible: !flags, name };
}

function savesProfile(game, name) {
  const where = "longshot/storage saves.profile()";
  if (!ownProfile(game).own)
    throw new ApiError("ContextError", `${where}: the mod plays in the player's own saves: declare "saves": "separate" in `
      + "mod.json for profiles of its own");
  if (name !== null) {
    if (name.length < 1 || name.length > 64)
      throw new ApiError("ArgumentError", `${where}: a profile's name is 1 to 64 characters`);
    if (!/^[A-Za-z0-9._-]+$/.test(name))
      throw new ApiError("ArgumentError", `${where}: a profile's name has only a-z, A-Z, 0-9, -, _ and .`);
    if (name.startsWith(".") || name.endsWith("."))
      throw new ApiError("ArgumentError", `${where}: a profile's name does not begin or end with .`);
  }
  game.saveProfileNext = name;
  return (game.saveProfileName ?? null) === name;
}

// (how the game's messages name the two calls: host/modapi/bindings.c member_what)
const WHAT = {"game.flags.set": "longshot/game flags.set()", "player.set": "longshot/player set()" };

function checkWrite(game, call, name, value, player) {
  const record = { frame: game.frame, call, flag: name, before: null, value, result: "ok" };
  game.writes.push(record);
  const refuse = (error, message, fields) => {
    record.result = error;
    throw new ApiError(error, `${WHAT[call]}: ${message}`, fields);
  };
  if (WRITES.deny.includes(name))
    refuse("WriteRefusedError", `${JSON.stringify(name)} is on the deny list (${name}): no mod writes it `
      + "(docs/modding/writes.md)", { flag: name, reason: "deny" });
  if (game._state.mode !== "play" || game.paused) {   // (a mod's pause reads paused, as the host's state does)
    record.result = "later";
    return "later";
  }
  if (!game._flagExists(name)) {
    if (player) {
      record.result = "later";
      return "later";
    }
    refuse("UnknownNameError", `no flag named ${JSON.stringify(name)} in this game build`, { list: "flags", value: name });
  }
  const kind = game._flagKind(name);
  const rule = WRITES.writable.find((k) => k.kind === kind);
  if (!rule)
    refuse("WriteRefusedError", `${JSON.stringify(name)} is a flag of a kind no mod writes (${kind}; only a switch or a `
      + "counter)", { flag: name, reason: "kind" });
  record.before = game._flagValue(name);
  if (value < rule.min || value > rule.max)
    refuse("ArgumentError", `${value} is outside the values of ${name}'s kind, ${kind}: ${rule.min} to ${rule.max}`);
  const range = WRITES.ranges.find((r) => r.flag === name);
  if (range) {
    let max = range.max;
    if (range.maxFlag) {
      if (!game._flagExists(range.maxFlag)) {
        record.result = "later";
        return "later";
      }
      max = Math.min(max, game._flagValue(range.maxFlag));
    }
    if (value < range.min || value > max)
      refuse("ArgumentError", `${value} is outside ${JSON.stringify(name)}'s range, ${range.min} to ${max}`
        + (range.maxFlag ? ` (${range.maxFlag} now)` : ""));
  }
  return { name, value, record };
}

/** game.flags.set: checked now, made after this frame's update (game._applyWrites); false when not in play. */
function setFlag(game, name, value) {
  const w = checkWrite(game, "game.flags.set", name, value, false);
  if (w === "later")
    return false;
  game._pendingWrites.push(w);
  return true;
}

/** The flag a field of player.set writes: the range whose field it is (the generator checks there is one). */
const playerFlag = (field) => WRITES.ranges.find((r) => r.field === field).flag;

/** player.set: every field checked first, then all queued or none; false when not in play. */
function setPlayer(game, changes) {
  const fields = Object.keys(changes).filter((k) => changes[k] !== undefined);
  if (!fields.length)
    throw new ApiError("ArgumentError", `${WHAT["player.set"]}: player.set was given no field to change (PlayerChanges: `
      + "life, rupees)");
  const writes = [];
  for (const field of fields) {
    const w = checkWrite(game, "player.set", playerFlag(field), changes[field], true);
    if (w === "later")
      return false;
    writes.push(w);
  }
  game._pendingWrites.push(...writes);
  return true;
}

export const services = {
  "has": (game, feature) => game.hasFeature(feature),

  "log.debug": (game, ...parts) => game._log("debug", parts),
  "log.info": (game, ...parts) => game._log("info", parts),
  "log.warn": (game, ...parts) => game._log("warn", parts),
  "log.error": (game, ...parts) => game._log("error", parts),

  // (while a mod holds the game still, play reads paused: host/modapi/services_game.c)
  "game.state": (game) => {
    const s = structuredClone(game._state);
    if (game.paused && s.mode === "play")
      s.mode = "paused";
    return { ...s, frame: game.frame };
  },

  "game.flags.get": (game, given) => {
    const name = game._flagName(given) ?? given;
    if (game._flagName(given) === null || !game._flagExists(name))
      throw new ApiError("UnknownNameError", `no flag named ${JSON.stringify(given)} in this build's name list `
        + "(in the fake game, a flag exists once a test sets it with game.setFlag, or a content module declares it; "
        + "\":id\" names one of your mod's content flags)", { list: "flags", value: given });
    return game._flagValue(name);
  },
  "game.flags.has": (game, name) => game._flagName(name) !== null && game._flagExists(game._flagName(name)),
  "game.flags.set": (game, name, value) => {
    if (game._flagName(name) === null)
      throw new ApiError("UnknownNameError", `no flag named ${JSON.stringify(name)} in this build's name list (":id" `
        + "names one of your mod's content flags, \"<mod>:id\" another mod's)", { list: "flags", value: name });
    return setFlag(game, game._flagName(name), value);
  },

  "player.state": (game) => (game._player ? { ...structuredClone(game._player), frame: game.frame } : null),
  "player.set": (game, changes) => setPlayer(game, changes),
  "player.setPosition": (game, position) => game._movePlayer(position),

  "storage.global.get": (game, key) => game._storage.get("global", key),
  "storage.global.has": (game, key) => game._storage.has("global", key),
  "storage.global.set": (game, key, value) => game._storage.set("global", key, value),
  "storage.global.remove": (game, key) => game._storage.remove("global", key),
  "storage.global.keys": (game) => game._storage.keys("global"),
  "storage.global.usedBytes": (game) => game._storage.usedBytes("global"),
  "storage.global.dataVersion": (game) => game._storage.dataVersion("global"),
  "storage.global.setDataVersion": (game, version) => game._storage.setDataVersion("global", version),
  "storage.profile.get": (game, key) => game._storage.get("profile", key),
  "storage.profile.has": (game, key) => game._storage.has("profile", key),
  "storage.profile.set": (game, key, value) => game._storage.set("profile", key, value),
  "storage.profile.remove": (game, key) => game._storage.remove("profile", key),
  "storage.profile.keys": (game) => game._storage.keys("profile"),
  "storage.profile.usedBytes": (game) => game._storage.usedBytes("profile"),
  "storage.profile.dataVersion": (game) => game._storage.dataVersion("profile"),
  "storage.profile.setDataVersion": (game, version) => game._storage.setDataVersion("profile", version),
  "storage.save.get": (game, key) => game._storage.get("save", key),
  "storage.save.has": (game, key) => game._storage.has("save", key),
  "storage.save.set": (game, key, value) => game._storage.set("save", key, value),
  "storage.save.flags.get": (game, name) => game._storage.flagGet(name),
  "storage.save.flags.has": (game, name) => game._storage.flagDecl?.has(name) ?? false,
  "storage.save.flags.set": (game, name, value) => game._storage.flagSet(name, value),
  "storage.save.flags.names": (game) => game._storage.flagNames(),
  "storage.save.remove": (game, key) => game._storage.remove("save", key),
  "storage.save.keys": (game) => game._storage.keys("save"),
  "storage.save.usedBytes": (game) => game._storage.usedBytes("save"),
  "storage.save.dataVersion": (game) => game._storage.dataVersion("save"),
  "storage.save.setDataVersion": (game, version) => game._storage.setDataVersion("save", version),
  "storage.save.slot": (game) => game._storage.slot,
  "storage.saves.profile": (game, name) => savesProfile(game, name === "" ? null : name),
  "storage.saves.current": (game) => savesCurrent(game),

  // (longshot/settings: the mod's declared settings, kept per scope beside its data; lib/fake-game.js holds them)
  "settings.get": (game, id) => game._settingValue(game._settingDeclOf(id)),
  "settings.set": (game, id, value) => {
    const s = game._settingDeclOf(id);
    if (value !== null) {
      const p = valueProblem(s, value);
      if (p)
        throw new ApiError("ArgumentError", `longshot/settings set(): "${id}" (a ${s.type}): ${p}`);
    }
    game._putSetting(s, value, "mod");
  },

  // (longshot/permissions: what the player granted; a request waits for game.answer(), the next frame settles it)
  "permissions.has": (game, permission) => game.granted.has(permission),
  "permissions.request": (game, permission, promise) => game._request(permission, promise),

  // (longshot/dev and longshot/time; game.after counts game time: lib/fake-game.js _timer)
  "dev.enabled": (game) => game.devMode,
  "dev.keep": (game, key, cb) => game._keep(key, cb),
  "time.after": (game, seconds, cb) => game._timer(seconds, cb, { what: "longshot/time after()" }),
  "time.every": (game, seconds, cb) => game._timer(seconds, cb, { every: true, what: "longshot/time every()" }),
  "time.gameStarted": (game) => (game._world ?? game).gameStarted,
  "game.after": (game, seconds, cb) => game._timer(seconds, cb, { game: true, what: "longshot/game after()" }),

  // (the options record may be left out: then the Promise is the second argument)
  "items.grant": (game, item, options, promise) => typeof options?.resolve === "function"
    ? game._grantItem(item, {}, options) : game._grantItem(item, options ?? {}, promise),
  // (taken at the call, as host/modapi/items.c: in play only (the fake game's state), never below none; a song at most one)
  "items.remove": (game, item, options = {}) => {
    item = game._contentName(item);
    itemName(item);
    const count = options.count ?? 1;
    if (!Number.isInteger(count) || count < 1 || count > 999)
      throw new ApiError("ArgumentError", `longshot/items remove(): a remove's count is 1 to 999, not ${count}`);
    if (game._state.mode !== "play")
      return false;
    game._held.set(item, Math.max(0, (game._held.get(item) ?? 0) - count));
    (game.removals ??= []).push({ item, count });
    return true;
  },
  "items.pending": (game) => game._grants.filter((g) => g.state === "queued").length,
  "items.held": (game, item) => {
    item = game._contentName(item);
    itemName(item);
    return game._state.mode === "title" ? null : (game._held.get(item) ?? 0);
  },

  // input and camera (lib/fake-input.js, as host/modapi/input.c and camera.c); a handle crosses as its id, and its
  // methods get it first
  "game.pause": (game) => game._pause(),
  "input.action": (game, setting, options = {}) => game.input._action(setting, options),
  "input.press": (game, button, options = {}) => game.input._press(button, options),
  "input.rumble": (game, options = {}) => game.input._rumble(options),
  "input.pad.state": (game) => game.input._padState(),
  "input.pointer.capture": (game) => game.input._capture(),
  "camera.state": (game) => game.camera._state(),
  "camera.override": (game, rig = {}) => game.camera._overrideStart(rig),
  "camera.follow": (game, view, actor) => game.camera._follow(view, actor),
  "world.ray": (game, from, to, promise) => game._askRay(from, to, promise),
  // (the world's state by name: the game's flags by their hashes, host/modapi/worldstate.c's table, WORLD_STATES; a flag
  //  exists in the fake game once a test sets it, by its hash or by a name of that hash: game.setFlag(hash, v, { kind: "bool" }))
  "world.states": () => WORLD_STATES.map((s) => s.name),
  "world.state": (game, name) => {
    const s = worldState(name);
    if (s.flags.some(([h]) => !game._flagExists(game._flagOfHash(h))))
      return null;
    return s.flags.every(([h, on]) => game._flagValue(game._flagOfHash(h)) === on);
  },
  "world.setState": (game, name, value) => {
    const s = worldState(name);
    if (game._state.mode !== "play" || s.flags.some(([h]) => !game._flagExists(game._flagOfHash(h))))
      return false;
    for (const [h, on] of s.flags)
      game.setFlag(game._flagOfHash(h), value ? on : 1 - on, { kind: "bool" });
    return true;
  },
  "world.destinations": (game) => structuredClone(game._destinations),
  "world.travel": (game, map, promise) => game._travel(map, promise),
  "player.setAge": (game, age, promise) => game._setAge(age, promise),
  "action.held": (game, id) => game.input._actionHeld(id),
  "action.release": (game, id) => game.input._actionRelease(id),
  "pointerCapture.release": (game, id) => game.input._captureRelease(id),
  "cameraOverride.setPosition": (game, id, position) => game.camera._setPosition(id, position),
  "cameraOverride.setTarget": (game, id, target) => game.camera._setTarget(id, target),
  "cameraOverride.setFov": (game, id, fov) => game.camera._setFov(id, fov),
  "cameraOverride.setOffset": (game, id, offset) => game.camera._setOffset(id, offset),
  "cameraOverride.setAngles": (game, id, yaw, pitch) => game.camera._setAngles(id, yaw, pitch),
  "cameraOverride.angles": (game, id) => game.camera._angles(id),
  "cameraOverride.release": (game, id) => game.camera._release(id),
  "gamePause.release": (game, id) => game._unpause(id),

  // screen effects (lib/fake-gfx.js, as host/modapi/gfx.c): a handle crosses as its id
  "gfx.effect": (game, options) => game.gfx._effect(options),
  "effect.set": (game, id, params) => game.gfx._set(id, params),
  "effect.setEnabled": (game, id, enabled) => game.gfx._setEnabled(id, enabled),
  "effect.info": (game, id) => game.gfx._info(id),
  "effect.release": (game, id) => game.gfx._release(id),
  // the world layer (lib/fake-world.js, as host/modapi/gfx_world.c): a WorldShape crosses as its id, an Actor as {id, generation}
  "gfx.world.line": (game, from, to, style) => game.gfx.world._line(from, to, style),
  "gfx.world.box": (game, min, max, style) => game.gfx.world._box(min, max, style),
  "gfx.world.circle": (game, center, radius, style) => game.gfx.world._circle(center, radius, style),
  "gfx.world.billboard": (game, at, options) => game.gfx.world._billboard(at, options),
  "worldShape.moveTo": (game, id, at) => game.gfx.world._moveTo(id, at),
  "worldShape.setPoints": (game, id, a, b) => game.gfx.world._setPoints(id, a, b),
  "worldShape.setStyle": (game, id, style) => game.gfx.world._setStyle(id, style),
  "worldShape.setText": (game, id, text) => game.gfx.world._setText(id, text),
  "worldShape.follow": (game, id, actor) => game.gfx.world._follow(id, actor),
  "worldShape.unfollow": (game, id) => game.gfx.world._unfollow(id),
  "worldShape.setVisible": (game, id, visible) => game.gfx.world._setVisible(id, visible),
  "worldShape.release": (game, id) => game.gfx.world._release(id),
  "worldShape.setRotation": (game, id, rotation) => game.gfx.world._setRotation(id, rotation),
  "worldShape.setScale": (game, id, scale) => game.gfx.world._setScale(id, scale),
  // a mod's glTF models (lib/fake-world.js, as api::services::models): a Model crosses as {$handle, id, generation}
  "gfx.model": (game, p, promise) => game.gfx.world._model(p, promise),
  "gfx.world.model": (game, model, at, options) => game.gfx.world._modelShape(model, at, options),
  "model.info": (game, h) => game.gfx.world._modelInfo(h),
  "model.release": (game, h) => game.gfx.world._modelRelease(h),

  // rules (host/modapi/rules.c): checked as the host checks them, given to the game's table after update
  "rules.remove": (game, rule) => game._ruleRemove(rule),
  "rules.damageTaken.add": (game, rule) => game._ruleAdd("taken", rule),
  "rules.damageDealt.add": (game, rule) => game._ruleAdd("dealt", rule),
  "rules.rewards.add": (game, rule) => game._rewardAdd(rule),
  "rules.skips.add": (game, rule) => game._skipAdd(rule),
  "rules.prices.add": (game, rule) => game._priceAdd(rule),
  "rules.heals.add": (game, rule) => game._scaleAdd("heals", rule),
  "rules.falls.add": (game, rule) => game._scaleAdd("falls", rule),
  "rules.rupees.add": (game, rule) => game._scaleAdd("rupees", rule),
  "rules.bottles.add": (game, rule) => game._bottleAdd(rule),
  "rules.actorLife.add": (game, rule) => game._ruleAdd("spawn", rule),

  // audio (lib/fake-audio.js, as host/modapi/audio.c and audio_mix.c): a Sound's and a Voice's methods get its id first;
  // the module's methods (play, playAt, playOn) get the sound as { $handle, id }
  "audio.load": (game, p, options = {}) => game.audio._load(p, options),
  "audio.setGroupVolume": (game, group, gain, options = {}) => game.audio._setGroupVolume(group, gain, options),
  "audio.duck": (game, options = {}) => game.audio._duck(options),
  "duck.release": (game, id) => game.audio._unduck(id),
  "audio.play": (game, sound, options = {}) => game.audio._play(sound, options, null),
  "audio.playAt": (game, sound, position, options = {}) => game.audio._play(sound, options, { at: position }),
  "audio.playOn": (game, sound, actor, options = {}) => game.audio._play(sound, options, { at: null, actor }),
  "sound.state": (game, id) => game.audio._state(id),
  "sound.failure": (game, id) => game.audio._failure(id),
  "sound.duration": (game, id) => game.audio._duration(id),
  "sound.release": (game, id) => game.audio._release(id),
  "voice.playing": (game, id) => game.audio._playing(id),
  "voice.stop": (game, id) => game.audio._stop(id),
  "voice.setVolume": (game, id, volume) => game.audio._set(id, "volume", volume, 0, 2),
  "voice.setPan": (game, id, pan) => game.audio._set(id, "pan", pan, -1, 1),
  "voice.setPitch": (game, id, pitch) => game.audio._set(id, "pitch", pitch, 0.25, 4),
  "voice.moveTo": (game, id, position) => game.audio._moveTo(id, position),
  "voice.setEffects": (game, id, effects) => game.audio._setEffects(id, effects),

  // longshot/capture (as game/crates/api services/capture.rs): the fake game has no picture, so a thumbnail is taken at
  // the frame after it was asked as a grey picture of its size (game.captureFails = true: it fails instead); one saved is
  // kept in game.thumbnailsSaved (name -> {width, height}). No pixel ever reaches the mod, as in the game
  "capture.thumbnail": (game, options = {}) => thumbAsk(game, options),
  "capture.load": (game, name) => thumbLoad(game, name),
  "capture.saved": (game) => [...thumbsSaved(game).keys()].sort(),
  "capture.remove": (game, name) => thumbsSaved(game).delete(thumbName(name)),
  "thumbnail.src": (game, id) => thumb(game, id, "src").src,
  "thumbnail.state": (game, id) => thumb(game, id, "state").state,
  "thumbnail.failure": (game, id) => thumb(game, id, "failure").failure,
  "thumbnail.save": (game, id, name) => thumbSave(game, id, name),
  "thumbnail.release": (game, id) => { thumbs(game).delete(id); },

  // the mod's own files (lib/fake-files.js, as host/modapi/files.c): the reads of its script settle at the next frame; a
  // worker's and the content module's sync ones read at the call (game: the mod's FakeGame, or its worker)
  "files.text": (game, p, promise) => fakeFiles.readAsync(game, "text", p, promise),
  "files.bytes": (game, p, promise) => fakeFiles.readAsync(game, "bytes", p, promise),
  "files.json": (game, p, promise) => fakeFiles.readAsync(game, "json", p, promise),
  "files.textSync": (game, p) => fakeFiles.readSync(game, "text", p),
  "files.bytesSync": (game, p) => fakeFiles.readSync(game, "bytes", p),
  "files.list": (game, folder) => fakeFiles.list(game, folder),
  "files.exists": (game, p) => fakeFiles.exists(game, p),
  "files.size": (game, p) => fakeFiles.size(game, p),

  // actors (host/modapi/actors.c over the actors a test placed: game.setActor)
  // the unsafe tier (lib/fake-unsafe.js, as host/modapi/memory.c and hooks.c)
  "memory.read": (game, address, length) => memoryRead(game, address, length),
  "memory.write": (game, address, data) => memoryWrite(game, address, data),
  "memory.regions": (game) => game.memory._regions(),
  "romfs.read": (game, file, options = {}) => romfsRead(game, file, options),
  "romfs.size": (game, file) => romfsSize(game, file),
  "hooks.listen": (game, site, cb) => game.sites._listen(site, cb),
  "hooks.sites": (game) => game.sites._list(),
  "hooks.setValue": (game, site, value) => game.sites._setValue(site, value),

  "actors.list": (game, filter = {}) => game._actorInfos({ ...filter,
    ...(filter.type === undefined ? {} : { type: game._contentName(filter.type) }),
    ...(filter.file === undefined ? {} : { file: game._contentName(filter.file) }) }),
  "actors.info": (game, actor) => game._actorInfo(actor),
  "actors.alive": (game, actor) => game._actorInfo(actor) !== null,
  // (writes: checked as the host checks them, made after the frame's writes, at the actor's next update)
  "actors.setLife": (game, actor, life) => game._actorWrite(actor, "life", life),
  "actors.damage": (game, actor, amount) => game._actorWrite(actor, "damage", amount),
  "actors.setPosition": (game, actor, position) => game._actorWrite(actor, "position", position),
  "actors.light": (game, actor) => game._actorLight(actor),
  "actors.setRotation": (game, actor, rotation) => game._actorWrite(actor, "rotation", rotation),
  "actors.setVelocity": (game, actor, velocity) => game._actorWrite(actor, "velocity", velocity),
  "actors.setVisible": (game, actor, visible) => game._actorWrite(actor, "visible", visible),
  // (spawning: checked at the call, made at the next frame's poll, its Promise settled with the list's key: game._spawn)
  "actors.spawn": (game, actor, promise) => game._spawn(actor, promise),
  "actors.remove": (game, key) => game._spawnRemove(key),
  "actors.despawn": (game, actor, options) => game._despawn(actor, options ?? {}),
  // (attaching: checked at the call, made at the next frame, as host/modapi/attach.c over host/game/attach.c: game._attach)
  "actors.attach": (game, child, parent, options) => game._attach(child, parent, options),
  "actors.detach": (game, child) => game._detach(child),
  "actors.attached": (game, child) => game._attached(child),
  // (a behaviour-tree query answered: the hook kept, asked about the listed actors at each frame: game._answer)
  "actors.answer": (game, query, filter, cb) => game._answer(query, filter, cb),

  // the content stage (lib/fake-content.js): called only from the content module's realm, which declares into its plan;
  // the mod's own script is refused before it gets here (ContextError: contexts ["content"])
  "content.item": (game, def) => game._contentDeclare("item", def),
  "content.actor": (game, def) => game._contentDeclare("actor", def),
  "content.model": (game, def) => game._contentDeclare("model", def),
  "content.place": (game, def) => game._contentDeclare("place", def),
  "content.flag": (game, def) => game._contentDeclare("flag", def),
  "content.text": (game, def) => game._contentDeclare("text", def),
  "content.change": (game, def) => game._contentDeclare("change", def),
  "content.tree": (game, def) => game._contentDeclare("tree", def),
  "content.modelOf": (game, name) => game._contentDeclare("modelOf", name),
  "content.changeActor": (game, def) => game._contentDeclare("changeActor", def),
  "content.messages": (game, def) => game._contentDeclare("messages", def),
  "content.sound": (game, def) => game._contentDeclare("sound", def),
  "content.patch": (game, def) => { game._contentDeclare("patch", def); },
  // (longshot/content's read: checked at the call, settled at the next frame, as the reader thread's; lib/fake-content.js)
  "content.read.row": (game, ...a) => {
    const promise = a.pop();
    promise.resolve(game._contentRead().row("longshot/content read.row()", a[0], game._contentName(a[1]), game._contentOutputs()));
  },
  "content.read.text": (game, ...a) => {
    const promise = a.pop();
    promise.resolve(game._contentRead().text("longshot/content read.text()", a[0], a[1], a[2], game._contentOutputs()));
  },
  "content.read.component": (game, ...a) => {
    const promise = a.pop();
    promise.resolve(game._contentRead().component("longshot/content read.component()", game._contentName(a[0]), a[1],
      game._contentOutputs()));
  },
  "content.read.placements": (game, ...a) => {
    const promise = a.pop();
    promise.resolve(game._contentRead().placements("longshot/content read.placements()", a[0], a[1], game._contentOutputs()));
  },
  "content.read.mapName": (game, ...a) => {
    const promise = a.pop();
    promise.resolve(game._contentRead().mapName("longshot/content read.mapName()", a[0], a[1], game._contentOutputs()));
  },
  "content.read.actorName": (game, ...a) => {
    const promise = a.pop();
    promise.resolve(game._contentRead().actorName("longshot/content read.actorName()", game._contentName(a[0]), a[1],
      game._contentOutputs()));
  },
};

/** The rules' limits, and the check of one rule, as host/modapi/rules.c makes them (the same messages). */
export const RULE_LIMIT = 1000;
export const RULES_PER_MOD = 64;
const TYPE_NAME = /^[A-Za-z0-9_]{1,63}$/;
export function checkRule(what, rule) {
  const bad = (message) => {
    throw new ApiError("ArgumentError", `${what}: ${message}`);
  };
  if (rule.scale !== undefined && !(rule.scale >= 0 && rule.scale <= RULE_LIMIT))
    bad(`a rule's scale is 0 to ${RULE_LIMIT}, not ${rule.scale}`);
  if (rule.add !== undefined && (rule.add < -RULE_LIMIT || rule.add > RULE_LIMIT))
    bad(`a rule's add is -${RULE_LIMIT} to ${RULE_LIMIT}, not ${rule.add}`);
  for (const k of ["min", "max"])
    if (rule[k] !== undefined && (rule[k] < 0 || rule[k] > RULE_LIMIT))
      bad(`a rule's ${k} is 0 to ${RULE_LIMIT}, not ${rule[k]}`);
  const where = rule.where ?? {};
  if (where.target !== undefined && !TYPE_NAME.test(where.target))
    bad("a rule's where.target is an actor's type, a word of up to 63 letters, digits and _ (as `Enemy_Octorok`)");
  const d = where.damage ?? {};
  if ((d.min !== undefined && (d.min < 0 || d.min > 2147483647)) || (d.max !== undefined && (d.max < 0 || d.max > 2147483647)))
    bad("a rule's where.damage is a range of hits from 0, in quarter hearts");
}

/**
 * A placement's id as read.placements and items.checked give it (16 hex digits; a `0x` before them, or a `map/`, taken),
 * in lower case, as host/modapi/rules.c placement_id reads it; null when it is not one, or is all 0.
 */
export function placementId(s) {
  const m = /^(?:[A-Za-z0-9_]*\/|0[xX])?([0-9A-Fa-f]{16})$/.exec(String(s));
  return m && !/^0+$/.test(m[1]) ? m[1].toLowerCase() : null;
}

/** The rewards' limits and the check of one, as host/modapi/rules.c makes them (the same messages): the place's id. */
export const REWARDS_PER_MOD = 4096;
export const REWARD_HANDLES = 0x100000;   // (a reward's handle id is above it: rules.remove tells the two apart)
// The world's state by name: host/modapi/worldstate.c's table (tests/test_mod_world_state.py checks they agree):
// [name, [[the flag's hash (the game keys its flags so: no names here), its value when on], ...]]
// (the table: begin)
export const WORLD_STATES = [
  ["openForest", [[0xe5dc5674, 0], [0xf0fde374, 0]]],
  ["openDoorOfTime", [[0x727c2cbd, 1]]],
  ["kakarikoGate", [[0x19898d14, 1]]],
  ["gerudoCard", [[0x0e6264c7, 1]]],
  ["ganonCastleGate", [[0x8f895a5c, 1]]],
  ["trialForest", [[0x6c7286ee, 1]]],
  ["trialFire", [[0x5be5ac4d, 1]]],
  ["trialWater", [[0x0942ae9c, 1]]],
  ["trialShadow", [[0xba2e06e0, 1]]],
  ["trialSpirit", [[0xbe1ba489, 1]]],
  ["trialLight", [[0x444d4c74, 1]]],
  ["trialsCleared", [[0x36aadc2d, 1]]],
  ["ganonBossKey", [[0x2fd59293, 1]]],
].map(([name, flags]) => ({ name, flags }));
// (the table: end)
function worldState(name) {
  const s = WORLD_STATES.find((x) => x.name === name);
  if (!s)
    throw new ApiError("UnknownNameError", `"${String(name).slice(0, 60)}" is no part of the world's state the host knows `
      + "(world.states() lists them)", { list: "states", value: String(name) });
  return s;
}
export const PRICE_HANDLES = 0x300000;    // (a price's handle id is above it: host/modapi/rules.c PRICE_HANDLES_FIRST)
export const PRICES_PER_MOD = 4096;
/** A price checked as host/modapi/rules.c checks it (the same messages): its where, the giver's id in lower case. */
export function checkPrice(what, rule) {
  const bad = (message) => {
    throw new ApiError("ArgumentError", `${what}: ${message}`);
  };
  const w = rule.where;
  if (w === undefined || rule.price === undefined || (w.item === undefined && w.map === undefined && w.giver === undefined))
    bad("a price is { where: { item?, map?, giver? } (one of them at least), price }");
  if (!(Number.isInteger(rule.price) && rule.price >= 0 && rule.price <= 999))
    bad(`a price is 0 to 999 rupees, not ${rule.price}`);
  if (w.item !== undefined && !ITEM_NAME.test(w.item))
    bad("a price's where.item is an item by its actor's name (as Item_Shield_Deku)");
  if (w.map !== undefined && !/^[A-Za-z0-9_]{1,63}$/.test(w.map))
    bad("a price's where.map is a map's name (as state().map gives it)");
  const giver = w.giver === undefined ? null : placementId(w.giver);
  if (w.giver !== undefined && !giver)
    bad("a price's where.giver is a placement's id (16 hex digits, not all 0)");
  return { item: w.item ?? null, map: w.map ?? null, giver };
}
export const SCALE_HANDLES = 0x400000;    // (a heal, fall or rupee rule's handle id is above it: SCALE_HANDLES_FIRST)
export const SCALES_PER_MOD = 64;
export const BOTTLE_HANDLES = 0x500000;   // (a bottle rule's handle id is above it: BOTTLE_HANDLES_FIRST)
export const BOTTLES_PER_MOD = 64;
export const SKIP_HANDLES = 0x200000;     // (a skip's handle id is above it: host/modapi/rules.c SKIP_HANDLES_FIRST)
export const SKIPS_PER_MOD = 64;
export const ACTOR_WRITES_PER_MOD = 64;
export const SPAWN_PER_MOD = 16;   // (a mod's actors spawned or waiting at once: host/modapi/spawn.c)
export const ATTACH_PER_MOD = 16;  // (a mod's actors attached at once: host/modapi/attach.c)
export const ANSWER_HOOKS_PER_MOD = 8;   // (a mod's answer hooks at once)
export const ANSWER_ACTORS = 32;   // (actors a hook is asked about a frame)
export const SPAWN_RATE = 8;       // (spawn calls a mod makes in 60 frames)   // (actors written a frame by one mod: host/modapi/actors.c)
export function checkReward(what, rule) {
  const bad = (message) => {
    throw new ApiError("ArgumentError", `${what}: ${message}`);
  };
  const w = rule.where ?? {};
  const gift = w.gives !== undefined;
  if (rule.where === undefined || (w.location === undefined) === !gift || rule.give?.item === undefined
      || (!gift && (w.map !== undefined || w.giver !== undefined)))
    bad("a reward is { where: { location } or { gives, map?, giver? }, give: { item } }");
  if (rule.give.count !== undefined) {   // (an event's give has a count; a placement's drop is one of its item)
    if (!gift)
      bad("a reward's give.count is for an event's give (where.gives) only: a placement gives one of its item, so give a "
        + "bundle item for more");
    if (!(Number.isInteger(rule.give.count) && rule.give.count >= 1 && rule.give.count <= 999))
      bad(`a reward's give.count is 1 to 999, not ${rule.give.count}`);
  }
  if (!ITEM_NAME.test(rule.give.item))
    bad("a reward's give.item is an item by its actor's name (as Item_Bomb), up to 63 bytes");
  if (gift) {   // (an event's give: host/game/rewards.c hos_rewards_gift)
    if (!ITEM_NAME.test(w.gives))
      bad("a reward's where.gives is an item by its actor's name (as Item_Melody_SariaSong)");
    if (w.map !== undefined && !/^[A-Za-z0-9_]{1,63}$/.test(w.map))
      bad("a reward's where.map is a map's name (as state().map gives it)");
    const g = w.giver === undefined ? null : /^(?:[A-Za-z0-9_]*\/)?([0-9A-Fa-f]{16})$/.exec(w.giver);
    if (w.giver !== undefined && (!g || /^0+$/.test(g[1])))
      bad("a reward's where.giver is a placement's id (16 hex digits, not all 0)");
    return { gives: w.gives, map: w.map ?? null, giver: g ? g[1].toLowerCase() : null, count: rule.give.count ?? null };
  }
  const m = /^(?:([A-Za-z0-9_]*)\/)?([0-9A-Fa-f]{16})$/.exec(rule.where.location);
  if (!m || /^0+$/.test(m[2]))
    bad("a reward's where.location is a place as items.checked names it (map/id: the id 16 hex digits, not all 0), or "
      + "its id alone");
  if (!ITEM_NAME.test(rule.give.item))
    bad("a reward's give.item is an item by its actor's name (as Item_Bomb), up to 63 bytes");
  return m[2].toLowerCase();
}

/**
 * The rules' arithmetic for one hit, as host/game/rules.c game_rules_life_apply makes it: the life to write.
 * @param {object[]} table  the rules in the order they apply: {side, rule}
 * @param {{player: boolean, type: string, from: string|null, by?: string|null, owner?: string|null, old: number, next: number, hit: number, cap: number|null}} h
 */
export function applyRules(table, h) {
  if (h.next >= h.old)
    return h.next;   // (not a lowering: a heal, or the same life)
  const side = h.player ? "taken" : "dealt";
  let any = false, scaled = h.hit, add = 0, lo = null, hi = null;
  for (const { side: s, rule } of table) {
    const w = rule.where ?? {};
    if (s !== side)
      continue;
    if (w.target !== undefined && (!h.type || w.target !== h.type))
      continue;
    if (w.sourceKind !== undefined && (h.from === null || w.sourceKind !== h.from))
      continue;
    if (w.source?.type !== undefined && (!h.by || w.source.type !== h.by))
      continue;
    if (w.source?.owner !== undefined && (!h.owner || w.source.owner !== h.owner))
      continue;
    if (w.damage?.min !== undefined && h.hit < w.damage.min)
      continue;
    if (w.damage?.max !== undefined && h.hit > w.damage.max)
      continue;
    any = true;
    if (rule.scale !== undefined)
      scaled *= rule.scale;
    if (rule.add !== undefined)
      add += rule.add;
    if (rule.min !== undefined && (lo === null || rule.min > lo))
      lo = rule.min;
    if (rule.max !== undefined && (hi === null || rule.max < hi))
      hi = rule.max;
  }
  if (!any)
    return h.next;
  let q = Math.floor(Math.min(Math.max(scaled, 0), 2 ** 40) + 0.5) + add;
  if (lo !== null && q < lo)
    q = lo;
  if (hi !== null && q > hi)
    q = hi;
  if (q < 0)
    q = 0;
  let life = Math.max(h.old - q, 0);
  if (h.cap !== null && life > h.cap)
    life = h.cap;
  return life;
}

const ITEM_NAME = /^[A-Za-z0-9_]{1,63}$/;

/** Throws UnknownNameError for a string that is not an item's name as the game names its actors (as the host does). */
export function itemName(item) {
  if (!ITEM_NAME.test(item))
    throw new ApiError("UnknownNameError", `${JSON.stringify(item)} is not an item's name (the game's actor names: `
      + "letters, digits and _, as Item_Bomb)", { list: "items", value: item });
  return item;
}

// An event's payload, or a list of payloads for an event that can fire several times in a frame (each delivered in
// turn, as the game does; an empty list delivers nothing).
function takeChanges(game) {
  const out = [...game._settingChanges].map(([id, by]) => ({ id, by }));
  game._settingChanges.clear();
  return out;
}

export const events = {
  "game.frame": (game) => ({ frame: game.frame, dt: game.lastDt }),
  "game.update": (game) => ({ frame: game.frame, dt: game.lastDt }),
  // (undefined: it did not happen in this frame, so it does not fire)
  "storage.save.loaded": (game) => (game._loaded && game._loaded.frame === game.frame
    ? { slot: game._loaded.slot } : undefined),
  "items.checked": (game) => game._itemsNow.checked,
  // (the mod's own events: what changed since the last frame, one payload each; dev.reloading only from hotReload(),
  // lifecycle.stopping only from turnOff())
  "settings.changed": (game) => takeChanges(game),
  "permissions.changed": (game) => game._permChanges.splice(0),
  "dev.reloading": () => undefined,
  "lifecycle.stopping": () => undefined,
  "items.granted": (game) => game._itemsNow.granted,
  // (the frame's poll of the actors a test placed, as host/game/actors.c reports it: game._actorsPoll)
  "actors.removed": (game) => game._actorEvents.removed,
  "actors.spawned": (game) => game._actorEvents.spawned,
  "actors.died": (game) => game._actorEvents.died,
  "actors.lifted": (game) => game._actorEvents.lifted,
  "actors.thrown": (game) => game._actorEvents.thrown,
  "actors.dropped": (game) => game._actorEvents.dropped,
  "actors.damaged": (game) => game._actorEvents.damaged,
  // (the game's moments, as the frame's polls saw them: game._mapPoll from the state the test set, saveGame's requests,
  // and the flags this mod's flagChanged listeners name, each against its last read: game._flagChanges)
  "game.mapLoading": (game) => game._mapNow.loading,
  "game.mapLoaded": (game) => game._mapNow.loaded,
  "game.saveWriting": (game) => Array.from({ length: game._savesNow }, () => ({ frame: game.frame })),
  "game.flagChanged": (game) => game._flagChanges(),
  "game.paused": (game) => game._pausedEvents(),
};

export const constants = {
  "version": (game) => ({ ...game._version }),
};
