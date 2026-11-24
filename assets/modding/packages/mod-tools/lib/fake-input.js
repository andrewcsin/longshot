// The fake game's controller, camera, pause and claims: what host/modapi/input.c, camera.c and claims.c do in the game,
// against state a test scripts. FakeGame makes one of each (game.input, game.camera) and lib/services.js calls them.
//
// What a test does with them (docs/modding/input.md and camera.md show it in full):
//
//   game.input.setPad({ buttons: { a: true }, left: { x: 1, y: 0 } });   // what the player holds from now on
//   game.input.holdKey("F6"); game.input.releaseKey("F6");                 // a key, for the mod's actions only
//   game.input.movePointer(12, -3);                                         // the mouse, for a pointer capture
//   await game.frames(1);
//   game.input.gameReads    // what the game reads this frame: after the filters, consumed buttons and presses
//   game.input.presses      // every input.press: { frame, button, seconds }
//   game.input.rumbles      // every rumble played: { frame, strength, seconds }
//   game.camera.set({ position, target, fov }); game.camera.set(null);      // the game's camera, or none (a load)
//   game.camera.view        // the view the game would draw: the override's while one is on
//   game.claims             // { camera: "other/mod" }: what another mod holds (options.claims), and what this one took
//
// Nothing here comes from the game: the fake game has no game behind it.

import { ApiError } from "./services.js";

const BUTTONS = ["a", "b", "x", "y", "l", "r", "zl", "zr", "plus", "minus", "ls", "rs", "dpadLeft", "dpadUp",
  "dpadRight", "dpadDown"];
const DEVICES = ["nintendo", "xbox", "ps4", "ps5", "steamDeck", "keyboard"];
const PRESSES_A_FRAME = 64;
const RUMBLES_A_SECOND = 10;

const what = (name) => (name.includes(".") ? name : `longshot/input ${name}`);

function zeroPad() {
  return { buttons: Object.fromEntries(BUTTONS.map((b) => [b, false])), left: { x: 0, y: 0 }, right: { x: 0, y: 0 } };
}

function copyPad(p) {
  return { buttons: { ...p.buttons }, left: { ...p.left }, right: { ...p.right } };
}

export class FakeInput {
  constructor(game) {
    this._game = game;
    this._pad = zeroPad();
    this._connected = true;
    this._device = "keyboard";
    this._gyro = null;
    this._keys = new Set();
    this._pointer = { dx: 0, dy: 0 };
    this._actions = new Map();   // id -> { key, chord: [button], consume, held, live }
    this._captures = new Map();  // id -> { live }
    this._nextId = 1;
    this._pressUntil = new Map();   // button -> fake time it is held until
    this._counts = { frame: -1, presses: 0, second: -1, rumbles: 0 };
    /** What the game reads this frame (after the mod's filters, consumed buttons and presses). */
    this.gameReads = { connected: true, ...zeroPad() };
    /** Every input.press the mod made: { frame, button, seconds }. */
    this.presses = [];
    /** Every rumble played: { frame, strength, seconds } (one past ten in a second is dropped, as in the game). */
    this.rumbles = [];
  }

  // ---- what a test scripts ----

  /** What the player holds from now on: buttons by PadButton's names, sticks from -1 to 1, the kind of controller
   *  (a PadDevice: "keyboard" until set) and its motion ({ rate, accel }, each { x, y, z }; null: lying still, as
   *  until set). Left out: as it was. */
  setPad({ buttons, left, right, connected, device, gyro } = {}) {
    if (device !== undefined) {
      if (!DEVICES.includes(device))
        throw new Error(`setPad: "${device}" is not a PadDevice (${DEVICES.join(", ")})`);
      this._device = device;
    }
    if (gyro !== undefined)
      this._gyro = gyro === null ? null
        : { rate: { x: 0, y: 0, z: 0, ...gyro.rate }, accel: { x: 0, y: 0, z: -1, ...gyro.accel } };
    if (buttons)
      for (const [k, v] of Object.entries(buttons)) {
        if (!BUTTONS.includes(k))
          throw new Error(`setPad: "${k}" is not a PadButton (${BUTTONS.join(", ")})`);
        this._pad.buttons[k] = !!v;
      }
    if (left)
      this._pad.left = { x: left.x ?? this._pad.left.x, y: left.y ?? this._pad.left.y };
    if (right)
      this._pad.right = { x: right.x ?? this._pad.right.x, y: right.y ?? this._pad.right.y };
    if (connected !== undefined)
      this._connected = !!connected;
    return this._game;
  }

  /** A key down (by the names a Keybind gives: "F6", "A", "Num1", "Space"): only the mod's actions see it, while the
   *  game has the input. While one of the mod's windows has it, a key the mod binds (a keybind setting's, its debug
   *  page's) closes that window instead, as the key that opened it (gpu/vk/vk_modui.cpp modui_tick) */
  holdKey(name) {
    if (!this._keys.has(name)) {
      const ui = this._game.ui;
      if (ui?.hasFocusedWindow?.() && this._modKeys().includes(name))
        ui._closeFocused();
      else
        ui?._keyDown?.(name);   // (a mod's debug page key: lib/fake-ui.js, as gpu/vk/vk_menu.cpp mods_debug_keys)
    }
    this._keys.add(name);
    return this._game;
  }

  /** The keys the mod binds, as the player has them: its keybind settings' and its debug page's (vk_menu.cpp
   *  menu_mod_keys) */
  _modKeys() {
    const g = this._game, keys = [];
    for (const decl of g._settingDecl?.values?.() ?? [])
      if (decl.type === "keybind") {
        const v = g._settingValue(decl);
        if (v && typeof v.key === "string" && v.key)
          keys.push(v.key);
      }
    if (g.ui?._debugKey)
      keys.push(g.ui._debugKey);
    return keys;
  }

  releaseKey(name) {
    this._keys.delete(name);
    return this._game;
  }

  /** The mouse moves, before the next frame. */
  movePointer(dx, dy) {
    this._pointer.dx += dx;
    this._pointer.dy += dy;
    return this._game;
  }

  // ---- the services (lib/services.js) ----

  _padState() {
    const gyro = this._connected && this._gyro
      ? { rate: { ...this._gyro.rate }, accel: { ...this._gyro.accel } } : null;
    return { frame: this._game.frame, connected: this._connected, ...copyPad(this._connected ? this._pad : zeroPad()),
      device: this._device, gyro };
  }

  _action(setting, options) {
    // (the declared setting, read as the game reads it: lib/settings.js; its manifest row for the action's chord, "pad")
    const decl = this._game._settingDecl.get(setting);
    const row = decl ? { ...(this._game.manifest.settings ?? []).find((x) => x && x.id === setting), type: decl.type }
      : null;
    if (!row)
      throw new ApiError("UnknownNameError", `${what("action()")}: no setting "${setting}" in mod.json's "settings"`,
        { list: "settings", value: setting });
    if (row.type !== "keybind")
      throw new ApiError("ArgumentError", `${what("action()")}: the setting "${setting}" is not a keybind (its "type" is `
        + "not \"keybind\")");
    const chord = [];
    const value = this._game._settingValue(decl);   // ({ key, pad }: the player's, the mod's own, else the default)
    if (value.pad)   // (a button the player chose for it: the action's chord)
      row.pad = value.pad;
    if (typeof row.pad === "string" && row.pad) {
      // (PadButton's names in any case: "L+R" is "l+r", as the host reads them)
      const parts = row.pad.split("+").map((p) => BUTTONS.find((b) => b.toLowerCase() === p.toLowerCase()) ?? null);
      if (parts.some((p) => p === null))
        throw new ApiError("ArgumentError", `${what("action()")}: the setting "${setting}"'s "pad" is "${row.pad}": `
          + "PadButton names joined with +, such as \"l+r\"");
      chord.push(...parts);
    }
    const consume = options.consume === true;
    if (consume && !this._game.granted.has("input.write"))
      throw new ApiError("PermissionError", `${what("action()")}: consume needs the permission "input.write": the mod's `
        + "mod.json must ask for it in \"permissions\", and the player must grant it", { permission: "input.write" });
    if ([...this._actions.values()].filter((a) => a.live).length >= 16)
      throw new ApiError("LimitError", `${what("action()")}: a mod may have 16 actions at once`);
    const id = this._nextId++;
    const key = typeof value.key === "string" ? value.key : "";
    this._actions.set(id, { setting, key, chord, consume, held: false, byPad: false, live: true });
    return id;
  }

  _actionHeld(id) {
    const a = this._actions.get(id);
    if (!a || !a.live)
      throw new ApiError("StaleHandleError", "Action.held(): the action was released");
    return a.held;
  }

  _actionRelease(id) {
    const a = this._actions.get(id);
    if (a)
      a.live = false;
  }

  _press(button, options) {
    const seconds = options.seconds ?? 0.1;
    if (!(seconds >= 0.01 && seconds <= 60))
      throw new ApiError("ArgumentError", `${what("press()")}: seconds is from 0.01 to 60, given ${seconds}`);
    if (this._counts.frame !== this._game.frame)
      this._counts.frame = this._game.frame, this._counts.presses = 0;
    if (++this._counts.presses > PRESSES_A_FRAME)
      throw new ApiError("LimitError", `${what("press()")}: a mod may press ${PRESSES_A_FRAME} times a frame`);
    const until = this._game.time + seconds;
    this._pressUntil.set(button, Math.max(this._pressUntil.get(button) ?? 0, until));
    this.presses.push({ frame: this._game.frame, button, seconds });
  }

  _rumble(options) {
    const strength = options.strength ?? 0.5, seconds = options.seconds ?? 0.2;
    if (!(strength >= 0 && strength <= 1))
      throw new ApiError("ArgumentError", `${what("rumble()")}: strength is from 0 to 1, given ${strength}`);
    if (!(seconds >= 0.01 && seconds <= 2))
      throw new ApiError("ArgumentError", `${what("rumble()")}: seconds is from 0.01 to 2, given ${seconds}`);
    const second = Math.floor(this._game.time);
    if (this._counts.second !== second)
      this._counts.second = second, this._counts.rumbles = 0;
    if (++this._counts.rumbles > RUMBLES_A_SECOND)
      return;   // (dropped, not refused)
    this.rumbles.push({ frame: this._game.frame, strength, seconds });
  }

  _capture() {
    if ([...this._captures.values()].some((c) => c.live))
      throw new ApiError("ContextError", "longshot/input pointer.capture(): the mod has a pointer capture already: "
        + "release it first");
    const id = this._nextId++;
    this._captures.set(id, { live: true });
    return id;
  }

  _captureRelease(id) {
    const c = this._captures.get(id);
    if (c)
      c.live = false;
  }

  // ---- the frame: after update, as host/modapi/input.c modrt_input_frame ----

  _frame() {
    const g = this._game;
    // (a mod's window with the focus has the player's input: no key reaches an action, the game reads nothing; as the
    // game's option 1, gpu/vk/vk_replay.cpp)
    const window = !!g.ui.hasFocusedWindow?.();
    const pad = window ? { connected: this._connected, ...zeroPad() } : this._padState();
    g.camera?._turn?.(g.lastDt ?? g.dt ?? 0);   // (a rig looking by the right stick: the player's, before any filter)
    // the actions: held by key or by chord; pressed and released fire on the change
    // (none held while the window has the input; a key or chord held through its close is no press until let go:
    // host/modapi/input.c wait_up)
    for (const [id, a] of this._actions) {
      if (!a.live || g.stopped)
        continue;
      const byKey = !window && a.key !== "" && this._keys.has(a.key);
      const byPad = !window && a.chord.length > 0 && a.chord.every((b) => pad.buttons[b]);
      if (window)
        a.waitUp = true;
      else if (a.waitUp && !byKey && !byPad)
        a.waitUp = false;
      a.byPad = byPad && !a.waitUp;
      const held = (byKey && !a.waitUp) || a.byPad;
      if (held === a.held)
        continue;
      a.held = held;
      g._fireHandle(held ? "action.pressed" : "action.released", id, { frame: g.frame });
    }
    // the pointer, for a mod with an open window or the camera
    for (const [id, c] of this._captures) {
      if (!c.live || g.stopped)
        continue;
      if (!g.ui.hasOpenWindow?.() && g.claims.camera !== g.manifest.id)
        continue;
      const { dx, dy } = this._pointer;
      this._pointer = { dx: 0, dy: 0 };
      if (dx || dy)
        g._fireHandle("pointerCapture.moved", id, { frame: g.frame, dx, dy });
      break;
    }
    // the filters, then the consumed buttons and the presses: what the game reads
    let reads = { connected: pad.connected, ...copyPad(pad) };
    if (g._hasFilters("input.pad.intercept") && !g.stopped) {
      const out = g._runFilter("input.pad.intercept", pad);
      reads = out ? { connected: pad.connected, buttons: out.buttons, left: out.left, right: out.right }
        : { connected: pad.connected, ...zeroPad() };
      for (const s of ["left", "right"])
        for (const k of ["x", "y"])
          reads[s][k] = Math.max(-1, Math.min(1, reads[s][k]));
    }
    for (const a of this._actions.values())
      if (a.live && a.consume && a.held && a.byPad)   // (by its chord: a key never was the game's)
        for (const b of a.chord)
          reads.buttons[b] = false;
    for (const [b, until] of this._pressUntil)
      if (g.time < until)
        reads.buttons[b] = true;
    this.gameReads = reads;
  }

  _gone() {
    for (const a of this._actions.values())
      a.live = false;
    for (const c of this._captures.values())
      c.live = false;
    this._pressUntil.clear();   // (a stopped mod's presses are taken back, as the host does)
    this.gameReads = { connected: this._connected, ...copyPad(this._connected ? this._pad : zeroPad()) };
  }
}

const FAR = 100000;   // (metres from the world's origin a view may be set, as host/modapi/camera.c)
/** An angle in degrees kept from -180 up to (not including) 180. */
const wrap180 = (d) => { const r = (d + 180) % 360; return (r < 0 ? r + 360 : r) - 180; };
const farOff = (v) => !(Math.abs(v.x) <= FAR && Math.abs(v.y) <= FAR && Math.abs(v.z) <= FAR);

export class FakeCamera {
  constructor(game) {
    this._game = game;
    this._view = { position: { x: 0, y: 1.6, z: 3 }, target: { x: 0, y: 1, z: 0 }, fov: 50 };
    /** The picture's width over its height (the game's cameras' ratio: 16:9, or a widescreen picture's) */
    this.aspect = 16 / 9;
    this._live = true;
    this._override = null;   // { id, position, target, fov } while one is on
    this._nextId = 1;
  }

  /** The game's camera from now on ({ position, target, fov, aspect }, each optional), or null: none (the title screen, a
   *  load). aspect is the picture's (16:9 until set), which World roots and ui.project place points with. */
  set(view) {
    if (view === null) {
      this._live = false;
      return this._game;
    }
    this._live = true;
    if (view.aspect !== undefined) {
      if (!(view.aspect > 0.1 && view.aspect < 10))
        throw new Error("camera.set: aspect is the picture's width over its height, such as 16 / 9 or 21 / 9");
      this.aspect = view.aspect;
    }
    this._view = { position: { ...(view.position ?? this._view.position) }, target: { ...(view.target ?? this._view.target) },
      fov: "fov" in view ? view.fov : this._view.fov };   // (null: none known yet, as the game's first frames)
    return this._game;
  }

  /** The view the game would draw: the override's while one is on, else the game's (null when there is none). */
  get view() {
    if (!this._live)
      return null;
    const o = this._override;
    if (!o)
      return { ...structuredClone(this._view), overridden: false };
    // (a rig, as oot::camera's View::now works it out: an eye on Link from his feet and facing, a look by its angles;
    // Link not in play draws the game's view. No blend: the fake draws the rig's view at once)
    let position = { ...o.position }, pivot = o.target;
    if (o.rig.attach === "player") {
      // (the actor it follows in Link's place, while the list has it; gone: the game's view)
      const fw = o.rig.follow;
      const a = fw ? this._game._actorList.find((x) => x.id === fw.id && x.generation === fw.generation) : null;
      const p = fw ? (a ? { position: a.position, facing: a.rotation?.yaw ?? 0 } : null) : this._game._player;
      if (!p?.position)
        return { ...structuredClone(this._view), fov: o.fov ?? this._view.fov, overridden: true, near: o.rig.near,
          drivesPlayerFacing: o.rig.drivePlayerFacing };
      const f = ((p.facing ?? 0) * Math.PI) / 180, ahead = { x: Math.sin(f), z: Math.cos(f) };
      const { x, y, z } = o.rig.offset;
      position = { x: p.position.x - ahead.z * x + ahead.x * z, y: p.position.y + y, z: p.position.z + ahead.x * x + ahead.z * z };
      pivot = { x: p.position.x, y: p.position.y + y, z: p.position.z };
    }
    // (collide: the eye 0.2 m in front of the test's world's first hit from the pivot, at least 0.1 m from it; the fake
    // casts at once, where the game's answer comes a frame or two later)
    if (o.rig.collide && this._game._ray) {
      const len = Math.hypot(position.x - pivot.x, position.y - pivot.y, position.z - pivot.z);
      if (len > 1e-9) {
        const k = (len + 0.2) / len;
        const to = { x: pivot.x + (position.x - pivot.x) * k, y: pivot.y + (position.y - pivot.y) * k,
          z: pivot.z + (position.z - pivot.z) * k };
        const hit = this._game._ray(pivot, to);
        if (hit) {
          const d = hit.distance ?? Math.hypot(hit.position.x - pivot.x, hit.position.y - pivot.y, hit.position.z - pivot.z);
          const reach = Math.max(d - 0.2, 0.1);
          if (len > reach)
            position = { x: pivot.x + (position.x - pivot.x) * (reach / len), y: pivot.y + (position.y - pivot.y) * (reach / len),
              z: pivot.z + (position.z - pivot.z) * (reach / len) };
        }
      }
    }
    let target = { ...o.target };
    if (o.rig.look !== "target") {
      const y = (o.rig.yaw * Math.PI) / 180, pt = (o.rig.pitch * Math.PI) / 180;
      target = { x: position.x + Math.sin(y) * Math.cos(pt), y: position.y + Math.sin(pt), z: position.z + Math.cos(y) * Math.cos(pt) };
    }
    return { position, target, fov: o.fov ?? this._view.fov, overridden: true, near: o.rig.near,
      drivesPlayerFacing: o.rig.drivePlayerFacing };
  }

  /** A rig looking by the right stick turned for one frame of dt seconds by the player's pad (lib/fake-game.js's step) */
  _turn(dt) {
    const o = this._override, pad = this._game.input?._padState?.();
    if (!o || o.rig.look !== "input" || !pad?.connected)
      return;
    o.rig.yaw = wrap180(o.rig.yaw - pad.right.x * 120 * dt);
    o.rig.pitch = Math.max(o.rig.pitchLimits[0], Math.min(o.rig.pitchLimits[1], o.rig.pitch + pad.right.y * 90 * dt));
  }

  _state() {
    const v = this.view;
    return v ? { frame: this._game.frame, position: v.position, target: v.target, fov: v.fov ?? null,
      overridden: v.overridden } : null;
  }

  _overrideStart(rig) {
    const where = "longshot/camera override()";
    if (rig.fov !== undefined && !(rig.fov >= 5 && rig.fov <= 140))
      throw new ApiError("ArgumentError", `${where}: the rig's fov is from 5 to 140 degrees, given ${rig.fov}`);
    if (this._override)
      throw new ApiError("ContextError", `${where}: the mod overrides the camera already: release that override first`);
    if (!this._live)
      throw new ApiError("ContextError", `${where}: there is no gameplay camera now (the title screen, a map loading): `
        + "override it in play");
    const r = this._rig(rig, where);
    this._game._claim("camera", where);
    const id = this._nextId++;
    this._override = { id, position: { ...this._view.position }, target: { ...this._view.target }, fov: rig.fov ?? null,
      rig: r };
    return id;
  }

  /** A rig's options checked as api's camera service checks them (rig_of), starting where the game's camera looks */
  _rig(rig, where) {
    const attach = rig.attach ?? "world";
    const look = rig.look ?? (attach === "player" ? "input" : "target");
    const offset = rig.offset ? { x: rig.offset.x ?? 0, y: rig.offset.y ?? 0, z: rig.offset.z ?? 0 } : { x: 0, y: 1.5, z: 0 };
    if (![offset.x, offset.y, offset.z].every((v) => Math.abs(v) <= 100))
      throw new ApiError("ArgumentError", `${where}: an offset from Link is at most 100 m each way`);
    const limits = [rig.pitchMin ?? -80, rig.pitchMax ?? 80];
    const inRange = (v) => v >= -89 && v <= 89;
    if (!inRange(limits[0]) || !inRange(limits[1]) || limits[0] > limits[1])
      throw new ApiError("ArgumentError", `${where}: pitchMin and pitchMax are from -89 to 89, the first not above the `
        + `second; given ${limits[0]} and ${limits[1]}`);
    const blend = rig.blendSeconds ?? 0;
    if (!(blend >= 0 && blend <= 5))
      throw new ApiError("ArgumentError", `${where}: blendSeconds is from 0 to 5, given ${blend}`);
    this._rigFeatures(rig, where);
    const collide = rig.collide === true;
    if (collide && attach === "world" && look !== "target")
      throw new ApiError("ArgumentError", `${where}: collide keeps the eye out of the walls between it and Link (attach `
        + `"player") or its target (look "target"): this rig has neither`);
    const near = rig.near ?? null;
    if (near !== null && !(near >= 0.01 && near <= 10))
      throw new ApiError("ArgumentError", `${where}: near is from 0.01 to 10 metres, given ${near}`);
    const e = this._view.position, t = this._view.target;
    const dx = t.x - e.x, dy = t.y - e.y, dz = t.z - e.z;
    const yaw = wrap180((Math.atan2(dx, dz) * 180) / Math.PI);
    const pitch = Math.max(limits[0], Math.min(limits[1], (Math.atan2(dy, Math.hypot(dx, dz)) * 180) / Math.PI));
    return { attach, look, offset, pitchLimits: [limits[0], limits[1]], yaw, pitch, blendSeconds: blend, near,
      drivePlayerFacing: rig.drivePlayerFacing === true, collide };
  }

  /** A rig's options the game build does not have refused, as api's camera service does (rig_features) */
  _rigFeatures(rig, where) {
    for (const [field, feature] of [["near", "camera.override.near"], ["drivePlayerFacing", "camera.override.drivePlayerFacing"],
      ["collide", "camera.override.collide"]])
      if (rig[field] !== undefined && this._game.removed.has(feature))
        throw new ApiError("NotAvailableError", `${where}: ${feature} is not available in this game build`);
  }

  _setOffset(id, offset) {
    const o = this._live_(id, "setOffset");
    if (o.rig.attach !== "player")
      throw new ApiError("ContextError", "CameraOverride.setOffset(): the view's eye is not on Link (attach \"world\"): "
        + "setPosition moves it");
    if (![offset.x, offset.y, offset.z].every((v) => Math.abs(v) <= 100))
      throw new ApiError("ArgumentError", "CameraOverride.setOffset(): an offset from Link is at most 100 m each way");
    o.rig.offset = { x: offset.x, y: offset.y, z: offset.z };
  }

  _setAngles(id, yaw, pitch) {
    const o = this._live_(id, "setAngles");
    if (o.rig.look === "target")
      throw new ApiError("ContextError", "CameraOverride.setAngles(): the view looks at a point (look \"target\"): "
        + "setTarget turns it");
    if (!Number.isFinite(yaw) || !Number.isFinite(pitch))
      throw new ApiError("ArgumentError", "CameraOverride.setAngles(): the yaw and the pitch are numbers of degrees");
    o.rig.yaw = wrap180(yaw);
    o.rig.pitch = Math.max(o.rig.pitchLimits[0], Math.min(o.rig.pitchLimits[1], pitch));
  }

  _angles(id) {
    const o = this._live_(id, "angles");
    if (o.rig.look !== "target")
      return { yaw: o.rig.yaw, pitch: o.rig.pitch };
    const e = this.view.position, t = o.target;
    const dx = t.x - e.x, dy = t.y - e.y, dz = t.z - e.z;
    return { yaw: wrap180((Math.atan2(dx, dz) * 180) / Math.PI), pitch: (Math.atan2(dy, Math.hypot(dx, dz)) * 180) / Math.PI };
  }

  /** camera.follow: the override's eye on a listed actor in Link's place, as api's camera service makes it */
  _follow(view, actor) {
    const o = this._live_(typeof view === "object" && view !== null ? view.id : view, "follow");
    const a = this._game._actorList.find((x) => x.id === actor.id && x.generation === actor.generation);
    if (!a)
      return false;
    o.rig.attach = "player";
    o.rig.follow = { id: a.id, generation: a.generation };
    return true;
  }

  _live_(id, method) {
    if (!this._override || this._override.id !== id)
      throw new ApiError("StaleHandleError", `CameraOverride.${method}(): the override was released`);
    return this._override;
  }

  _setPosition(id, p) {
    const o = this._live_(id, "setPosition");
    if (o.rig.attach === "player")
      throw new ApiError("ContextError", "CameraOverride.setPosition(): the view's eye is on Link (attach \"player\"): "
        + "setOffset moves it");
    if (farOff(p))
      throw new ApiError("ArgumentError", `CameraOverride.setPosition(): the position is more than ${FAR} m from the world's origin`);
    if (!(Math.hypot(p.x - o.target.x, p.y - o.target.y, p.z - o.target.z) >= 0.01))
      throw new ApiError("ArgumentError", "CameraOverride.setPosition(): the position is on the target (less than 0.01 m "
        + "from it): move the target first");
    o.position = { x: p.x, y: p.y, z: p.z };
  }

  _setTarget(id, t) {
    const o = this._live_(id, "setTarget");
    if (o.rig.look !== "target")
      throw new ApiError("ContextError", "CameraOverride.setTarget(): the view looks by its angles (look \"input\" or "
        + "\"fixed\"): setAngles turns it");
    if (farOff(t))
      throw new ApiError("ArgumentError", `CameraOverride.setTarget(): the target is more than ${FAR} m from the world's origin`);
    const d = Math.hypot(t.x - o.position.x, t.y - o.position.y, t.z - o.position.z);
    if (!(d >= 0.01))
      throw new ApiError("ArgumentError", `CameraOverride.setTarget(): the target is ${d} m from the eye: at least 0.01 m`);
    o.target = { x: t.x, y: t.y, z: t.z };
  }

  _setFov(id, fov) {
    const o = this._live_(id, "setFov");
    if (!(fov >= 5 && fov <= 140))
      throw new ApiError("ArgumentError", `CameraOverride.setFov(): fov is from 5 to 140 degrees, given ${fov}`);
    o.fov = fov;
  }

  _release(id) {
    if (this._override && this._override.id === id) {
      this._override = null;
      this._game._unclaim("camera");
    }
  }

  _gone() {
    if (this._override)
      this._release(this._override.id);
  }

  /**
   * Where a point of the world is on the screen of the view the game would draw, as host/modapi/camera.c
   * modrt_camera_project places it: through a view from position to target with the world's up, the field of view
   * vertical (degrees; 50 when none is known), the picture's ratio `aspect` (16:9 unless set with set({ aspect }) or the
   * constructor's). {fx, fy (fractions of the picture), x, y (the 1920x1080 virtual space), depth, distance, inFront,
   * onScreen}, or null with no camera.
   */
  project(p) {
    const v = this.view;
    if (!v)
      return null;
    const e = v.position, t = v.target;
    const bx = e.x - t.x, by = e.y - t.y, bz = e.z - t.z;
    if (!(Math.hypot(bx, bz) > 1e-6))
      return null;
    const yaw = Math.atan2(bx, bz), pitch = Math.atan2(by, Math.hypot(bx, bz));
    const sy = Math.sin(yaw), cy = Math.cos(yaw), sp = Math.sin(pitch), cp = Math.cos(pitch);
    const rows = [[cy, 0, -sy], [-sp * sy, cp, -sp * cy], [cp * sy, sp, cp * cy]];
    const rel = [p.x - e.x, p.y - e.y, p.z - e.z];
    const [vx, vy, vz] = rows.map((r) => r[0] * rel[0] + r[1] * rel[1] + r[2] * rel[2]);
    const depth = -vz, distance = Math.hypot(vx, vy, vz), inFront = depth > 0.05;
    const tanHalf = Math.tan(((v.fov ?? 50) * Math.PI / 180) / 2), aspect = this.aspect;
    const d = inFront ? depth : 0.05;
    const fx = 0.5 + vx / (d * tanHalf) / (2 * aspect), fy = 0.5 - vy / (d * tanHalf) / 2;
    const vh = aspect >= 16 / 9 ? 1080 : 1920 / aspect, vw = vh * aspect;
    return { fx, fy, x: fx * vw, y: fy * vh, depth, distance, inFront,
      onScreen: inFront && fx >= 0 && fx <= 1 && fy >= 0 && fy <= 1, pxPerMetre: vh / (2 * d * tanHalf) };
  }
}
