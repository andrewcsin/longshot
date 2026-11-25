// The fake game (spec 13): the modding API with no game behind it. A mod's script runs in its own realm, where it can
// import the API's modules ("longshot", "longshot/game"...: lib/prelude.js builds them) and nothing else but its own
// files, against state a test scripts, and its events fire when the test steps frames. It follows lib/schema.json,
// generated from modapi/schema, and refuses to start when its services do not match it.
//
// Needs node:vm's SourceTextModule (lib/vm.js): in Node, run under `node --experimental-vm-modules` (bin/longshot-mod.js
// does that); under the game (`longshot mod test`) each realm is a context of the game's own QuickJS runtime, so a mod
// runs on the engine the game runs it on.
//
// node:vm is NOT a security boundary, and neither is a realm of the game's tool. The realm gives a mod the game's
// language and API, so a mod that passes here behaves the same in the game, but a hostile mod can still reach the host
// (Node, or the tool's natives) from it. Run the tests of mods you trust only.
//
// Nothing here comes from the game. Map and flag names in tests are whatever the test says.
//
// A TypeScript mod (src/**/*.ts, entry "src/main.ts") runs from its sources, as the game runs it: each module compiled
// as it is loaded, with oxc-transform and the game's options (lib/compile.js), in memory. Its stack frames name the
// source's lines through the compile's source map (lib/source-maps.js), as the game's do.
//
// Several mods (spec 9.8): the game a test made runs its mod, the mods the test adds (addMod) and stand-ins written as
// plain functions (fakeMod), in load order, sharing one game: one map, one Link, one set of flags. Each runs in a realm of
// its own; calls, events, registries, the network and workers between them are lib/together.js's.

import { checkComponents, readComponentTypes } from "./components.js";
import { checkTreeAdds, readTreeSchema } from "./ainb.js";
import fs from "node:fs";
import path from "node:path";
import vm, { disposeContext } from "./vm.js";   // (node:vm in Node, the game's realms under the game: lib/host.js)
import { randomUUID } from "node:crypto";
import { fileURLToPath, pathToFileURL } from "node:url";
import { checkValue, zeroOf } from "./values.js";
import { compileFile, helperSource, isModuleFile, isTypeScript, isTypeScriptMod, loadCompiler, resolveSourceImport } from "./compile.js";
import { FakeUi } from "./fake-ui.js";
import { ACTOR_WRITES_PER_MOD, ANSWER_ACTORS, ANSWER_HOOKS_PER_MOD, ATTACH_PER_MOD, SPAWN_PER_MOD, SPAWN_RATE, ApiError, REWARDS_PER_MOD, REWARD_HANDLES, RULES_PER_MOD, SKIPS_PER_MOD, SKIP_HANDLES, WRITES, applyRules, checkReward, placementId,
  PRICE_HANDLES, PRICES_PER_MOD, checkPrice, SCALE_HANDLES, SCALES_PER_MOD, BOTTLE_HANDLES, BOTTLES_PER_MOD,
  checkRule, capturedImage, constants as constantValues, events as eventPayloads, itemName, services } from "./services.js";
import { FakeStorage, readSaveFlags } from "./storage.js";
import { DEFAULT_ROMFS, FakeContentData, FakeContentStage, flagHash, wordOf } from "./fake-content.js";
import { canonical, readSettings, valueProblem } from "./settings.js";
import { ipcProblem } from "./fake-ipc.js";
import { FakeCamera, FakeInput } from "./fake-input.js";
import { FakeGfx } from "./fake-gfx.js";
import { FakeMemory, FakeRomfs, FakeSites, applyMemory } from "./fake-unsafe.js";
import { FakeAudio } from "./fake-audio.js";
import { importKind } from "./fake-files.js";
import { jsonModule } from "./json-module.js";
import { SourceMaps } from "./source-maps.js";
import { ID, SYSTEM_PERMISSIONS, isPermission, isSystemFolder, readManifest, schema, systemModFolder } from "./manifest.js";
import { FakeModStandIn, Together, WORKER_QUEUE_BYTES, dependencies, isOriginPermission, loadOrder, manifestProblems,
  netPermissions } from "./together.js";

const HERE = path.dirname(fileURLToPath(import.meta.url));
// (the manifest's reading and the schema are lib/manifest.js's, which needs no node:vm: exported here as before)
export { SYSTEM_PERMISSIONS, isSystemFolder, readManifest, schema, systemModFolder };
/** Pauses, and hides of the HUD, held at once by all mods together (host/modapi/camera.c HOLDS_MAX) */
const HOLDS_MAX = 32;

const PRELUDE = fs.readFileSync(path.join(HERE, "prelude.js"), "utf8").trim();
// longshot/ui's reconciler: the game's own source (modapi/ui/runtime.js), copied here by modapi/generate.py
const UI_RUNTIME = path.join(HERE, "ui-runtime.js");
// longshot/mods, longshot/net and longshot/worker: the game's own source (modapi/together/runtime.js), copied here
const TOGETHER_RUNTIME = path.join(HERE, "together-runtime.js");
// longshot/behaviour: the game's own source (modapi/behaviour/runtime.js), copied here
const BEHAVIOUR_RUNTIME = path.join(HERE, "behaviour-runtime.js");
// What a worker imports of the API (spec 7.4): no game API
const WORKER_MODULES = new Set(["longshot", "longshot/log", "longshot/worker", "longshot/files"]);
// The fields of the game all its mods share: the world. A mod addMod made reads and writes the first game's
const SHARED = ["frame", "time", "lastDt", "removed", "_state", "_player", "_flags", "_flagKinds", "_held", "_itemsNow",
  "_itemsQueued", "_version", "_t", "_gameTime", "claims", "_actorsPlaced", "memory", "romfs", "_mapNow", "_mapWas",
  "_savesNow", "_savesQueued", "_textsQueued", "texts", "_gamePaused", "_pausePoll", "_gameHudShown", "_grantsArriving"];

const FUNCTIONS = new Map([...schema.namespaces.flatMap((n) => n.functions.map((f) => [f.path, f])),
  ...schema.handles.flatMap((h) => h.functions.map((f) => [f.path, f]))]);
// A handle's events ("action.pressed"), and the handles by the lowerCamel name their paths start with
const HANDLE_EVENTS = new Map(schema.handles.flatMap((h) => h.events.map((e) => [e.path, e])));
const HANDLES = new Map(schema.handles.map((h) => [h.name[0].toLowerCase() + h.name.slice(1), h]));
const FILTERS = new Map(schema.namespaces.flatMap((n) => n.filters.map((x) => [x.path, x])));
const EVENTS = new Map(schema.namespaces.flatMap((n) => n.events.map((e) => [e.path, e])));
const CONSTANTS = new Map(schema.namespaces.flatMap((n) => n.constants.filter((c) => c.value === null)
  .map((c) => [c.path, c])));
const FEATURES = new Set(schema.features.map((f) => f.name));
const MODULES = new Map(schema.modules.map((m) => [m.name, m]));
const PERMISSIONS = new Set(schema.permissions.map((p) => p.name));
const RECORDS = new Map(schema.records.map((r) => [r.name, r]));
// The flags that are Link's fields (the write ranges' field and maxField): in the fake game they read and write
// setPlayer's values while no test set them with setFlag, as the game's player.state() reads those flags
const PLAYER_FLAGS = new Map(WRITES.ranges.flatMap((r) => [[r.flag, r.field], [r.maxFlag, r.maxField]])
  .filter(([flag, field]) => flag && field));
const FLAG_KINDS = ["bool", "int", "enum", "uint", "float", "text"];

// The fake must implement the schema exactly: a function or event added there and not here fails loudly.
(function matchSchema() {
  const problems = [];
  for (const p of FUNCTIONS.keys())
    if (!(p in services))
      problems.push(`${p} has no fake in lib/services.js`);
  for (const p of Object.keys(services))
    if (!FUNCTIONS.has(p))
      problems.push(`lib/services.js fakes ${p}, which the schema does not have`);
  for (const p of EVENTS.keys())
    if (!(p in eventPayloads))
      problems.push(`event ${p} has no payload in lib/services.js`);
  for (const p of Object.keys(eventPayloads))
    if (!EVENTS.has(p))
      problems.push(`lib/services.js has a payload for ${p}, which the schema does not have`);
  for (const p of CONSTANTS.keys())
    if (!(p in constantValues))
      problems.push(`constant ${p} has no value in lib/services.js`);
  for (const p of Object.keys(constantValues))
    if (!CONSTANTS.has(p))
      problems.push(`lib/services.js has a value for ${p}, which the schema does not have`);
  if (problems.length)
    throw new Error(`the fake game does not match API ${schema.version}:\n  ${problems.join("\n  ")}`);
})();

// The game's limits the fake game holds too (host/modapi/modrt_internal.h, timers.c, perms.c, dev.c)
const LOG_LINES = 100;
const SUBSCRIPTIONS = 1024;
const WATCHED_FLAGS = 256;   // (flags flagChanged watches at once, all mods together: host/game/watch.h GAME_WATCH_FLAGS_MAX)
const FLAG_NAME = 256;       // (a watched flag's name, at most: host/modapi/game_events.c)
// (events from this order on are the game's moments, which host/modapi/loader.c fires at the end of the frame, after
// the writes, the rules and dev.reloading: modrt_game_events_frame)
const LATE_ORDER = 19;
const TIMER_MAX_S = 31536000;
const PROMPTS = 4;   // (a mod's requests waiting at once: host/modapi/perms.c PROMPTS_PER_MOD; 32 for all mods together)
const KEEP_KEY_BYTES = 256;

/** A member as the messages name it: "longshot/game flags.get()" (the C bindings' words). */
// (the liftable states, docs/modding/actors.md#lifting-and-throwing)
const LIFT_STATES = ["free", "lifting", "carried", "thrown", "fell", "puttingDown", "putDown", "puttingAway", "putAway"];

// A rotation as the game keeps it and gives it back (host/game/actors.c game_rotation_from_angles, _to_angles): yaw and
// roll from -180 up to 180, pitch -90 to 90, through the 3x3 the game holds
function normalRotation({ yaw, pitch, roll }) {
  const d = Math.PI / 180, cy = Math.cos(yaw * d), sy = Math.sin(yaw * d), cp = Math.cos(pitch * d),
    sp = Math.sin(pitch * d), cr = Math.cos(roll * d), sr = Math.sin(roll * d);
  const m = [cy * cr - sy * sp * sr, -cy * sr - sy * sp * cr, sy * cp, cp * sr, cp * cr, sp,
    -sy * cr - cy * sp * sr, sy * sr - cy * sp * cr, cy * cp].map(Math.fround);
  const wrap = (x) => { const r = ((x + 180) % 360 + 360) % 360 - 180; return Object.is(r, -0) ? 0 : r; };
  const s = Math.max(-1, Math.min(1, m[5]));
  if (Math.abs(s) > 0.9999)
    return { yaw: wrap(Math.atan2(-m[6], m[0]) / d), pitch: Math.asin(s) / d, roll: 0 };
  return { yaw: wrap(Math.atan2(m[2], m[8]) / d), pitch: Math.asin(s) / d, roll: wrap(Math.atan2(m[3], m[4]) / d) };
}

function memberName(path, suffix) {
  const dot = path.lastIndexOf(".");
  if (HANDLES.has(path.slice(0, dot)))   // (a handle's method: "CameraOverride.setPosition()")
    return `${HANDLES.get(path.slice(0, dot)).name}.${path.slice(dot + 1)}${suffix}`;
  const ns = schema.namespaces.find((n) => n.name === (dot < 0 ? "longshot" : path.slice(0, dot)));
  return `${ns.module} ${ns.parent ? ns.member + "." : ""}${path.slice(dot + 1)}${suffix}`;
}

/** Link from zeros: where setPlayer starts when there was no Link. */
function zeroPlayer() {
  const p = zeroOf(schema, { kind: "record", name: "PlayerState" });
  delete p.frame;
  return p;
}

function inside(root, file) {
  const resolved = path.resolve(file);
  const rel = path.relative(root, resolved);
  if (rel.startsWith("..") || path.isAbsolute(rel))
    throw new Error(`${file}: outside the mod's folder`);
  if (!fs.existsSync(resolved) || !fs.statSync(resolved).isFile())
    throw new Error(`${resolved}: no such file (imports name the file exactly, with its extension)`);
  return resolved;
}

const tick = () => new Promise((resolve) => setImmediate(resolve));

function checkSlot(what, slot) {
  if (!Number.isSafeInteger(slot) || slot < 0 || slot > 99)
    throw new Error(`${what}: a slot is a number from 0 to 99, the game's slot_00 to slot_99`);
}

// How long the mod's entry or one round of listeners may run before it counts as a fault. Far above the game's
// 5 ms a callback (spec 7.5): this catches a loop that never ends, not a slow frame.
const RUN_LIMIT_MS = 2000;
const ANSWER_LIMIT_MS = RUN_LIMIT_MS;   // (an answer() hook's call: the game gives it 1 ms; the fake game times nothing, so it stops only a loop, as for any callback)

export class FakeGame {
  /**
   * @param {object} [options]
   * @param {string} [options.modDir]    the mod's folder (with mod.json); default the current folder
   * @param {object} [options.manifest]  use this instead of reading mod.json
   * @param {string[]} [options.grant]   the permissions granted; default the manifest's "permissions"
   * @param {boolean} [options.strict]   a callback that throws fails the frame (default); false: count faults the
   *                                     way the game does and stop the mod after 3 in a minute (spec 7.5)
   * @param {number} [options.dt]        seconds per game frame (default 1/60)
   * @param {boolean} [options.echo]     also print the mod's log lines
   * @param {object} [options.storage]  the mod's stored data as an earlier game left it (storageSnapshot()): a restart
   * @param {object} [options.claims]   claims another mod holds, as { camera: "other/mod" } (spec 9.8)
   * @param {boolean} [options.pausable] the game can be paused by a mod (game.pause): true, as the game build Longshot
   *                                     knows; false for a build without it (has("game.pause") false)
   * @param {boolean} [options.textShown] the game runs game.textShown's filters (showText); false as in the game today
   * @param {boolean} [options.hudHidable] the game's HUD can be hidden by a mod (longshot/ui hideGameHud): true, as that
   *                                     build; false for one without it (hideGameHud throws NotAvailableError)
   * @param {boolean} [options.dev]      dev mode (the game started by `longshot mod run`, or a test run): what
   *                                     dev.enabled() says (default false)
   * @param {object} [options.romfs]    the fake RomFS the content stage's outputs name and are checked against
   *                                     (lib/fake-content.js DEFAULT_ROMFS: { mals, tables, actors, maps })
   */
  constructor(options = {}) {
    /** (a mod addMod added: the game it runs in, whose world it shares) */
    this._world = options._world ?? null;
    this.modDir = path.resolve(options.modDir ?? ".");
    if (options.manifest) {
      this.manifest = options.manifest;
      this.warnings = [];
    } else {
      const { manifest, warnings } = readManifest(this.modDir);
      this.manifest = manifest;
      this.warnings = warnings;
    }
    /** One of Longshot's system mods (game/mods/<name>): it may hold mods.inspect and mods.control */
    this.system = isSystemFolder(this.modDir, this.manifest.id);
    this.granted = new Set();
    this.grant(...(options.grant ?? [...(this.manifest.permissions ?? []), ...netPermissions(this.manifest)]
      .filter((p) => FakeGame.isPermission(p))));
    this.strict = options.strict ?? true;
    this.dt = options.dt ?? 1 / 60;
    this.echo = options.echo ?? false;
    // (game.pause and hideGameHud: the game's pause manager and its 2D layer, docs/dev/reference/camera.md; a build
    // without them is a test's pausable: false, hudHidable: false)
    this.removed = new Set(options.pausable === false ? ["game.pause"] : []);
    // (world.ray: no game build answers it yet, docs/dev/reference/world.md: absent here too unless a test gives the world
    // to cast against, options.ray or allowRay)
    this._ray = options.ray ?? null;
    if (!this._ray) this.removed.add("world.ray");
    // (a camera rig's collide casts as world.ray does: absent with it)
    if (!this._ray) this.removed.add("camera.override.collide");
    // (content.flag's saved flags: built, Preview until a game run shows a save keeping them, as the host's has() says:
    // docs/dev/reference/content.md#new-flags-in-the-games-list)
    this.removed.add("content.flag.saved");
    // (game.textShown's place in the game is not found yet: absent here too unless a test says the game has it,
    // docs/dev/reference/game-events.md)
    if (!options.textShown)
      this.removed.add("game.textShown");
    this._hudHidable = options.hudHidable ?? true;
    /** Claims and their holders: another mod's (options.claims), and this mod's while it holds one. */
    this.claims = { ...(options.claims ?? {}) };
    /** Whether the mod holds the game still (game.pause), and the game's HUD hidden (longshot/ui hideGameHud). */
    this.paused = false;
    this.hudHidden = false;
    this._pauses = new Set();
    this._hudHides = 0;
    /** The controller and the camera (lib/fake-input.js): what the player holds, what the game reads, the view. */
    this.input = new FakeInput(this);
    this.camera = new FakeCamera(this);
    /** The mod's screen effects (lib/fake-gfx.js): what the renderer would draw, and report() to play the renderer. */
    this.gfx = new FakeGfx(this);
    /** longshot_options.ini's lines a system mod's settings were before they were its own ("legacyOption"): taken once,
     *  at start(), by each such setting with nothing stored (host/modapi/settings.c modrt_settings_migrate) */
    this.optionsFile = { ...(options.optionsFile ?? {}) };
    /** mods.json's switches (id -> on) the world's mods start by: a mod without an entry takes its default (a system
     *  mod: its legacySwitch line of optionsFile first, once). The game the test made holds them for every mod */
    this.switches = { ...(options.switches ?? {}) };
    /** longshot/time gameStarted(): when this game started, Unix seconds */
    this.gameStarted = options.gameStarted ?? 1700000000;
    /** The unsafe tier (lib/fake-unsafe.js): the game's memory and files (the world's), the mod's own sites. */
    this.memory = new FakeMemory();
    this.romfs = new FakeRomfs();
    this._memoryQueue = [];
    this.sites = new FakeSites(this);
    /** The mod's sounds (lib/fake-audio.js): every play recorded (game.audio.plays), the voices playing, its Sound volume. */
    this.audio = new FakeAudio(this);

    /** Game frames so far. */
    this.frame = 0;
    /** Seconds of fake time so far. */
    this.time = 0;
    this.lastDt = 0;
    /** Every line the mod logged: {level, text, frame}. */
    this.logs = [];
    /** Every fault: {frame, where, name, message, stack}. */
    this.faults = [];
    this.started = false;
    this.stopped = false;

    this._state = { mode: "title", map: null, age: null, timeOfDay: null };
    this._version = { api: schema.version, longshot: "0.0.0-fake", gameBuild: "0000000000000000000000000000000000000000" };
    /** Link, or null when there is none (the title screen, loading): what player.state() gives */
    this._player = null;
    this._flags = new Map();
    this._flagKinds = new Map();
    /** Every write the mod tried: {frame, call, flag, before, value, result} (result "ok" or the error's name). */
    this.writes = [];
    /** The writes taken in this frame, made after its update listeners (_applyWrites), as the game makes them */
    this._pendingWrites = [];
    /** player.setPosition's move of this frame, made with the writes after update: {x, y, z} or null */
    this._playerMove = null;
    // items (docs/dev/reference/items.md): what Link holds, the events waiting for the next frame, and the mod's grants
    this._held = new Map();
    // travel (host/modapi/travel.c over the host's map change): the destinations a test gives (setDestinations), the asks
    // waiting for Link's next update in play, and what was taken (travels)
    this._destinations = [];
    this._travels = [];
    this.travels = [];
    this._itemsQueued = { checked: [], granted: [] };
    this._itemsNow = { checked: [], granted: [] };
    this._grantsArriving = [];   // grant()'s Promises of the grants given since the last frame (told granted at the next)
    this._rays = [];   // world.ray's asks: { from, to, frame, promise }, cast at the next frame's start (the physics step)
    // the game's moments (host/game/watch.c's polls): this frame's map loads, as the state the test set changed, the
    // last poll's state, and the save requests (saveGame) since the last frame
    this._mapNow = { loading: [], loaded: [] };
    this._mapWas = null;
    this._savesNow = 0;
    this._savesQueued = 0;
    // the game's own pause (setGamePaused: its pause menu), and the paused event's last poll: { frame, game, mod, events }
    this._gamePaused = false;
    this._pausePoll = null;
    // whether the game shows its own HUD (setGameHudShown: false in a cutscene), which hideWithGame HUD roots follow
    this._gameHudShown = true;
    /** The flags this mod's flagChanged listeners name (name -> listeners), and each one's last read */
    this._flagWatch = new Map();
    this._flagLast = new Map();
    // textShown (showText): the texts waiting for the next frame, and every text shown: {frame, text, shown}
    this._textsQueued = [];
    /** Every text the game showed (showText), with what game.textShown's filters made of it: {frame, file, label, text, shown}. */
    this.texts = [];
    /** The mod's grants, as the game's queue keeps them: {item, count, key, state: "queued"|"given"|"saved"}. */
    this._grants = [];
    this._subscribers = new Map();
    this._logWindow = { second: -1, lines: 0, dropped: 0 };
    this._faultsReported = 0;

    /** The mod's UI as the game's host would hold it: its tree, surfaces and slots, and the player's side (press,
     *  change, close...: delivered at the next frame). See lib/fake-ui.js */
    this.ui = this._newUi();
    this._uiFlush = false;
    this._uiModules = null;
    this._behaviourModules = null;
    /** The mod's declared settings (mod.json "settings", read as the game reads them: lib/settings.js), their values in a
     *  store of their own beside its data (host/modapi/storage.c's "<id>+settings"), and this frame's changes (id -> by) */
    const declared = readSettings(this.manifest.settings);
    if (declared.problem)
      throw new Error(`mod.json: ${declared.problem}`);
    this._settingDecl = new Map(declared.settings.map((s) => [s.id, s]));
    this._settingsStore = new FakeStorage(this.manifest.version, options.storage?.settings);
    this._settingChanges = new Map();
    /** The API's Promises: settled since the last frame, delivered at the next (permissions.request's) */
    this._promiseSerial = 0;
    this._settled = [];
    /** Timers (time.after, time.every, game.after) and the callbacks the mod's subscriptions share a count with */
    this._timers = [];
    this._timerRound = 0;
    this._gameTime = 0;
    this._callbackCount = 0;
    /** The permission requests waiting for the player: {permission} each (answer() answers the first) */
    this.prompts = [];
    this._answers = [];
    this._declined = new Set();
    this._permChanges = [];
    /** Dev mode: what dev.enabled() says */
    this.devMode = options.dev ?? false;
    /** The content stage (spec 6.2; lib/fake-content.js): the fake RomFS, and what the mod's content module declared and
     *  the files made of it, after start(): { names, results, plan, outputs, problems, error } (null: no content module).
     *  The fake RomFS is the unsafe tier's too (game.romfs.add, made above): its file names for the content stage are set
     *  on it, not put in its place (a plain object here left longshot/romfs and game.romfs.add() without its files) */
    Object.assign(this.romfs, DEFAULT_ROMFS, options.romfs ?? {});
    this.content = null;
    this._kept = new Map();
    this.reloads = 0;
    /** Stopped by turnOff() (the Mods tab's switch while the game runs), not by its faults */
    this.turnedOff = false;
    /** Why the game's resolver keeps this mod off at start() ("dependency-disabled: <id>"), or null */
    this.notLoaded = null;
    this._storage = new FakeStorage(this.manifest.version, options.storage);
    /** mod.json's saveFlags (storage.save.flags), checked against as the game's storage.c checks them */
    this._storage.declareFlags(readSaveFlags(this.manifest.saveFlags, [...(this.manifest.permissions ?? []),
      ...(this.manifest.optionalPermissions ?? [])]).flags);
    /** storage.save's data became current (a slot loaded, the title screen): fires `loaded` at that next frame */
    this._loaded = null;
    // rules (host/modapi/rules.c): the mod's rules, and the table the game was last given (from the frame after a change)
    this._rules = [];          // {id, generation, side, rule}
    this._ruleUses = [];       // (each slot's generation)
    this._rulesTable = [];     // {side, rule}: what applyRules applies
    this._rulesDirty = false;
    this.rulesPublished = 0;   // how many times the game was given a table
    // actors (host/game/actors.c's poll): the actors a test placed, by its own key, and the list as the last poll made it
    this._actorsPlaced = new Map();   // key -> {type, life, maxLife, position}
    this._actorList = [];             // {key, id, generation, type, life, maxLife, position, dead}
    this._actorUses = [];
    this._actorEvents = { removed: [], spawned: [], died: [], lifted: [], thrown: [], dropped: [], damaged: [] };
    this._hitsQueued = [];            // damage()'s hits since the last poll: {key, amount, life, sourceKind}
    this._lightsMade = [];            // actors.light's: {key, frame}
    this.actorsWatched = false;       // whether the game's actor service would be on (a mod holds actors.read)
    this._actorWrites = [];           // this frame's setLife and setPosition: {handle, life?, position?}
    this._actorWritesMade = [];       // those the actors took: {key, life?, position?}
    // spawning (host/modapi/spawn.c over host/game/spawn.c): the mod's spawns, the frames of its last calls, and the
    // types the game does not make (refuseSpawn)
    this._spawns = [];                // {n, testKey, type, position, rotation, promise, key, state, frame}
    this._spawnAsked = [];
    this._spawnSerial = 0;
    this._spawnRefused = new Set();
    this._spawnsDone = [];
    this._despawns = [];              // (actors.despawn) asked this frame, made at Link's next update: {key, fade, respawn}
    this._despawnsMade = [];          // those made: {key, type, fade, respawn, frame}
    this.coopRoom = false;            // (setCoopRoom: this game in a co-op room, as host/modapi modrt_coop_room says)
    // attaching and answers (host/modapi/attach.c over host/game/attach.c and queries.c): the mod's attachments, those
    // that ended, the actors the game holds (holdActor), the answer hooks and each query's table as the game was last given it
    this._attachments = [];           // {child, parent: test keys, handle, bone, mode, offset, rotation, state: asked|made}
    this._attachDone = [];            // {child, parent, why}
    this._attachHeld = new Set();     // test keys of actors the game holds bound (carried, equipped)
    this._answerHooks = [];           // {query, filter, cb}
    this._answerTables = { isDead: new Map(), isThrown: new Map(), isPutAway: new Map() };   // test key -> answer
    // rewards (host/modapi/rules.c over host/game/rewards.c): the mod's rewards, and the table the game was last given
    this._rewards = [];               // {id, generation, place, item}
    this._rewardUses = [];
    this._rewardsTable = new Map();   // place id -> item
    this._rewardsDirty = false;
    // shop prices (host/modapi/rules.c over host/game/rewards.c): the mod's prices, and the table the game was last given
    // what bottles are filled with (host/modapi/rules.c over host/game/rewards.c): the mod's rules and the last table
    this._bottles = [];               // {id, generation, gives, item}
    this._bottleUses = [];
    this._bottlesTable = [];
    this._bottlesDirty = false;
    // the scale rules (host/modapi/rules.c over host/game/rules.c): heals, falls, rupees, one pool, a table a kind
    this._scales = [];                // {id, generation, kind, rule}
    this._scaleUses = [];
    this._scalesTable = { heals: [], falls: [], rupees: [] };
    this._scalesDirty = false;
    this._prices = [];                // {id, generation, where: {item, map, giver}, price}
    this._priceUses = [];
    this._pricesTable = [];
    this._pricesDirty = false;
    // skipped events (host/modapi/rules.c over host/game/skips.c): the mod's skips and the names the game was last given
    this._skips = [];                 // {id, generation, event}
    this._skipUses = [];
    this._skipsTable = new Set();
    this._skipsDirty = false;
    this.eventsSkipped = [];

    // mods together, the network and workers (lib/together.js): this mod's side
    this._listening = new Set();
    this._watching = new Set();
    this._workers = new Map();
    this._workerSeq = 0;
    this._promiseSeq = 0;
    this._netRate = { second: -1, bytes: 0 };
    this._fetching = 0;
    this._ownStarted = false;
    if (this._world) {   // (the world's fields are the first game's)
      for (const k of SHARED) {
        delete this[k];
        Object.defineProperty(this, k, { get: () => this._world[k], set: (v) => { this._world[k] = v; },
          enumerable: false, configurable: true });
      }
    } else {
      this._t = new Together(this, schema);
      this._t.makeWorker = (mod, record) => new FakeWorker(mod, record);
    }
  }

  /** Whether a name is a permission a mod can hold here: one of the API's, or "net:<origin>" for one origin. */
  static isPermission(p) {
    return isPermission(p);
  }

  // ---- other mods (spec 9.8) ----

  /**
   * Runs another mod in this game, from its folder (relative to this mod's): a library this mod imports, a mod that
   * hears its events. Before the first frame. Mods run in load order: each after the mods it depends on. Returns that
   * mod's game, whose logs, faults, grants and storage are its own; the game itself (map, Link, flags) is this one's.
   */
  addMod(dir, options = {}) {
    if (this._world)
      throw new Error("addMod: add mods to the game the test made");
    if (this.started)
      throw new Error("addMod: before the first frame (start), as the game starts its mods");
    const { off, ...rest } = options;
    const mod = new FakeGame({ ...rest, modDir: path.resolve(this.modDir, dir), _world: this, strict: options.strict
      ?? this.strict, echo: options.echo ?? this.echo });
    if (this._t.byId(mod.manifest.id))
      throw new Error(`addMod: ${mod.manifest.id} runs here already`);
    if (off)   // (switched off by the player: there, never started; a mod that needs it does not load)
      this.switches[mod.manifest.id] = false;
    this._t.mods.push(mod);
    return mod;
  }

  /**
   * One of Longshot's system mods in this game, from the checkout these tools are in (game/mods/<name>), as the game
   * runs the one its build ships: "discord" or "system/discord". A mod that names one in its dependencies gets it at
   * start() without this; call it to reach its game (its logs, its settings), or with { off: true } for the player
   * having switched it off. Before the first frame.
   */
  systemMod(name, options = {}) {
    const short = String(name).replace(/^system\//, "");
    const there = this._t.byId(`system/${short}`);
    if (there && !options.off)
      return there;
    const dir = systemModFolder(short);
    if (!dir)
      throw new Error(`systemMod: no system mod "${short}" in this checkout (game/mods/${short}/mod.json)`);
    return this.addMod(dir, { optionsFile: this.optionsFile, ...options });
  }

  /**
   * A mod stood in by plain functions, for a test without its folder: `exports` (each called with the arguments copied,
   * `this.caller` the calling mod; what it returns or resolves to is copied back), `permissions`, `claims`. Returns it:
   * emit(name, data), on(fullName, fn), addEntry(registry, entry), stop(), and the calls it got.
   */
  fakeMod(id, spec = {}) {
    if (this._world)
      throw new Error("fakeMod: add mods to the game the test made");
    if (this.started)
      throw new Error("fakeMod: before the first frame (start)");
    if (!ID.test(id))
      throw new Error(`fakeMod: "${id}" is not a mod's id (owner/name)`);
    if (this._t.byId(id))
      throw new Error(`fakeMod: ${id} runs here already`);
    const mod = new FakeModStandIn(this._t, id, spec);
    this._t.mods.push(mod);
    return mod;
  }

  /** The fake network (lib/together.js): game.net.server(origin) is a server a test scripts. */
  get net() {
    return this._t.net;
  }

  /** The fake programs at local endpoints (lib/fake-ipc.js): game.ipc.listen(endpoint, onConnect), for longshot/ipc. */
  get ipc() {
    return this._t.ipc;
  }

  /** A mod of this game by its id: this one, one addMod added, or a stand-in; null when none. */
  mod(id) {
    return this._t.byId(id);
  }

  // ---- what a test scripts ----

  /**
   * (a system mod's inspect(), docs/modding/system-mods.md) The numbers inspect() gives for a mod of this game, over what
   * the fake game knows itself (its state, faults, log): { frameMs, averageMs, maxMs, history, warnings, heapBytes, gcMs,
   * gcRuns, subscriptions, ui: { nodes, ops }, claims, lastBreakdown, lastSlow, native }; and for a stand-in (fakeMod) the
   * lines logs() gives, logs: [{ frame, level, text }]. The fake game times nothing: these are 0 until set.
   */
  modStats(id, stats) {
    const t = this._world ? this._world._t : this._t;
    t.fakeStats.set(id, { ...(t.fakeStats.get(id) ?? {}), ...stats });
    return this;
  }

  /** What a system mod's mods.control calls asked: { op: "restart" | "setEnabled" | "reload", id, on? }, in order. */
  get controls() {
    return (this._world ? this._world._t : this._t).controls;
  }

  /** Grants permissions (names from the API's permission table). Once the mod runs, as the player does in the Mods tab:
   *  permissions.changed tells it at the next frame. */
  grant(...permissions) {
    for (const p of permissions) {
      if (!FakeGame.isPermission(p))
        throw new Error(`grant: "${p}" is not a permission of API ${schema.version} (one origin's is "net:<origin>", `
          + "such as net:wss://echo.example.org)");
      if (SYSTEM_PERMISSIONS.has(p) && !this.system)
        throw new Error(`grant: ${p} is held only by Longshot's built-in mods (game/mods/<name>), never this one`);
      if (this.started && !this.granted.has(p))
        this._permChanges.push({ permission: p, granted: true });
      this.granted.add(p);
    }
    return this;
  }

  /**
   * game.pause and longshot/ui's hideGameHud, which the game build Longshot knows has (and this fake game by default):
   * for a fake made without them (pausable: false, hudHidable: false). Call before the first frames().
   */
  allowPause(on = true) {
    if (on)
      this.removed.delete("game.pause");
    else
      this.removed.add("game.pause");
    return this;
  }

  allowHideHud(on = true) {
    this._hudHidable = on;
    return this;
  }

  /**
   * world.ray as a later game would answer it: cast(from, to) gives the first hit as { position, normal, distance? }, null
   * for none (the miss then reads as the game's: the ray's end, no normal, the whole length), or undefined for no world to
   * ask. It is asked at the next frame's start, as the game's physics step casts a ray after the frame that asked it,
   * and ray()'s Promise settles then, before that frame's listeners. Without it world.ray is absent, as in every game
   * build today (has("world.ray") false: docs/dev/reference/world.md). Call before the first frames().
   */
  allowRay(cast) {
    this._ray = cast;
    this.removed.delete("world.ray");
    this.removed.delete("camera.override.collide");
    return this;
  }

  // (world.ray's fake: asked at the call, at most 64 a frame, as host/modapi/world.c asks; cast against the test's
  // world at the next frame's start, as the game's physics step casts them between frames, and settled then, before
  // the frame's listeners: a frame late)
  _askRay(from, to, promise) {
    if (this._rays.filter((r) => r.frame === this.frame).length >= 64)
      throw new ApiError("LimitError", "longshot/world ray(): 64 rays in one frame already: at most 64 a frame a mod");
    this._rays.push({ from: { ...from }, to: { ...to }, frame: this.frame, promise });
  }

  _castRays() {
    for (const r of this._rays.splice(0))
      r.promise.resolve(this._castRay(r.from, r.to));
  }

  _castRay(from, to) {
    const len = Math.hypot(to.x - from.x, to.y - from.y, to.z - from.z);
    const h = this._ray ? this._ray(from, to) : undefined;
    if (h === undefined) return null;
    if (!h) return { hit: false, position: { x: to.x, y: to.y, z: to.z }, normal: null, distance: len };
    const p = h.position;
    return { hit: true, position: { x: p.x, y: p.y, z: p.z },
      normal: h.normal ? { x: h.normal.x, y: h.normal.y, z: h.normal.z } : null,
      distance: h.distance ?? Math.hypot(p.x - from.x, p.y - from.y, p.z - from.z) };
  }

  /** Another mod holds a claim (spec 9.8): this mod's call that needs it is refused with ClaimError naming it. */
  claimHeldBy(claim, modId) {
    if (modId === null)
      delete this.claims[claim];
    else
      this.claims[claim] = modId;
    return this;
  }

  /** Takes permissions back, as the player can in the Mods tab (permissions.changed at the next frame, once it runs). */
  revoke(...permissions) {
    for (const p of permissions) {
      if (this.started && this.granted.has(p))
        this._permChanges.push({ permission: p, granted: false });
      this.granted.delete(p);
    }
    return this;
  }

  /**
   * The player answers the first permission request waiting (game.prompts[0]), as in the game's own prompt: applied at the
   * next frame, before its events, where the mod's request() settles with the answer.
   */
  answer(allow) {
    const pr = this.prompts.shift();
    if (!pr)
      throw new Error("answer: no permission request waits (the mod calls permissions.request first)");
    this._answers.push({ pr, allow: Boolean(allow) });
    return this;
  }

  /** Makes this fake build lack features, as a game build whose hook site is not mapped yet does. */
  removeFeature(...features) {
    for (const f of features) {
      if (!FEATURES.has(f))
        throw new Error(`removeFeature: "${f}" is not a feature of API ${schema.version}`);
      this.removed.add(f);
    }
    return this;
  }

  /** Changes the game's state: {mode, map, age, timeOfDay} (its `frame` is the game's). */
  setState(partial) {
    const next = { ...this._state, ...partial };
    delete next.frame;
    const err = checkValue(schema, { kind: "record", name: "GameState" }, { ...next, frame: 0 }, "setState");
    if (err)
      throw new Error(err);
    const closed = next.map !== this._state.map || ["title", "loading"].includes(next.mode);
    this._state = next;
    if (closed && this._spawns)
      this._spawnsClosed();   // (the game removes what was spawned with the map, host/game/spawn.c's gate)
    if (closed && this._despawns)
      this._despawns = [];    // (a despawn waiting: its actor went with the map)
    return this;
  }

  /**
   * Changes Link: {position, velocity, life, maxLife, rupees, maxRupees}; position and velocity may be partial. Link is
   * there from then on (player.state() is not null), from zeros when he was not; setPlayer(null) takes him away.
   */
  setPlayer(partial) {
    if (partial === null) {
      this._player = null;
      return this;
    }
    const base = this._player ?? zeroPlayer();
    const next = { ...base, ...partial };
    delete next.frame;
    for (const k of ["position", "velocity"])
      if (partial[k])
        next[k] = { ...base[k], ...partial[k] };
    const err = checkValue(schema, { kind: "record", name: "PlayerState" }, { ...next, frame: 0 }, "setPlayer");
    if (err)
      throw new Error(err);
    this._player = next;
    return this;
  }

  // ---- actors and rules (docs/modding/actors.md, rules.md) ----

  /**
   * Places an actor, or changes one: `key` is the test's own name for it (the game's actor). The next frame's poll
   * sees it, as the game's does: spawned the first frame, died when its life goes from above 0 to 0. `movable: false`
   * is an actor without a character controller (setPosition, setRotation and setVelocity answer false for it unless it
   * has `body: true`, a physics object's rigid body). The other fields are what `info()` reads (null: not read, as the
   * game's): rotation {yaw, pitch, roll}, scale and velocity {x, y, z}, onGround and visible (null: no model:
   * setVisible answers false), lift (a LiftState, or null when it cannot be lifted; a change fires lifted, thrown or
   * dropped at the next poll, as the game's state does), thrownVelocity (what `thrown` carries) and lifter (the key of
   * the actor its liftable's link names, as `lifted`, `thrown` and `dropped` carry it: null for none), target (the key
   * of the actor it has in its sights, `info().target`: null for none) and behaviour (the name of what its behaviour
   * does, `info().behaviour`: a test's own word, null for none). `type` is its life
   * parameters' name ("Pot", "NpcCommon") and `file` its actor file's ("Obj_Pot_A_01"): an actor with no type has its
   * file's name as its type, as the game's without a life component.
   * @param {string} key
   * @param {{type?: string, file?: string, life?: number|null, maxLife?: number|null, position?: {x, y, z}|null, movable?: boolean,
   *   body?: boolean, rotation?: {yaw, pitch, roll}|null, scale?: {x, y, z}|null, velocity?: {x, y, z}|null,
   *   onGround?: boolean|null, visible?: boolean|null, lift?: string|null, thrownVelocity?: {x, y, z}|null,
   *   lifter?: string|null, target?: string|null, behaviour?: string|null}} actor
   */
  setActor(key, actor = {}) {
    const was = this._actorsPlaced.get(key)
      ?? { type: "", file: "", life: null, maxLife: null, position: { x: 0, y: 0, z: 0 }, movable: true, body: false,
        rotation: { yaw: 0, pitch: 0, roll: 0 }, scale: { x: 1, y: 1, z: 1 }, velocity: null, onGround: null,
        visible: true, lift: null, thrownVelocity: null, lifter: null, target: null, behaviour: null };
    const next = { ...was, ...actor };
    if (next.lifter !== null && typeof next.lifter !== "string")
      throw new Error("setActor: lifter is the key of the actor that lifted it (setActor's), or null");
    if (next.target !== null && typeof next.target !== "string")
      throw new Error("setActor: target is the key of the actor it has in its sights (setActor's), or null");
    if (next.behaviour !== null && !(typeof next.behaviour === "string" && next.behaviour.length > 0))
      throw new Error("setActor: behaviour is the name of what its behaviour does (a test's own word), or null");
    if (typeof next.type !== "string")
      throw new Error("setActor: type is the actor's type name, a string");
    if (typeof next.file !== "string")
      throw new Error("setActor: file is the actor's file name, a string");
    for (const k of ["life", "maxLife"])
      if (next[k] !== null && !(Number.isSafeInteger(next[k]) && next[k] >= 0))
        throw new Error(`setActor: ${k} is a whole number of quarter hearts from 0, or null`);
    if (next.lift !== null && !LIFT_STATES.includes(next.lift))
      throw new Error(`setActor: lift is one of ${LIFT_STATES.join(", ")}, or null`);
    if (next.rotation !== null)
      next.rotation = normalRotation(next.rotation);
    this._actorsPlaced.set(key, next);
    return this;
  }

  /** The actor is gone from the game: the next frame's poll reports it removed. */
  removeActor(key) {
    this._actorsPlaced.delete(key);
    return this;
  }

  /**
   * A hit, as the game deals it where it writes a life (host/game/rules.c): the rules the game was last given are
   * applied (rules a mod added apply from the frame after), and the life written. `target` is "Player" for Link (his
   * life, setPlayer's), or an actor's key. `source` is the key of the actor that hit (a projectile, or the attacker)
   * and `owner` who threw or shot it (left out: the source itself, a blow), as the game links them. Returns the life
   * written and the hit it was.
   * @param {{target?: string, hit: number, sourceKind?: "player"|"other"|null, source?: string|null, owner?: string|null}} h
   */
  damage({ target = "Player", hit, sourceKind = null, source = null, owner = undefined }) {
    if (!Number.isSafeInteger(hit) || hit < 0)
      throw new Error("damage: hit is a whole number of quarter hearts from 0");
    const player = target === "Player";
    const placed = player ? null : this._actorsPlaced.get(target);
    if (!player && !placed)
      throw new Error(`damage: no actor ${JSON.stringify(target)} (setActor first)`);
    if (player && !this._player)
      throw new Error("damage: there is no Link (enterMap or setPlayer first)");
    const old = player ? this._player.life : placed.life;
    if (old === null)
      throw new Error(`damage: ${target} has no life`);
    const cap = player ? this._player.maxLife : placed.maxLife;
    const next = Math.min(Math.max(old - hit, 0), cap ?? Infinity);
    if (owner === undefined)
      owner = source;
    const typeOf = (key) => {
      if (key === null || key === undefined)
        return null;
      if (key === "Player")
        return "Player";
      const a = this._actorsPlaced.get(key);
      if (!a)
        throw new Error(`damage: no actor ${JSON.stringify(key)} for the hit's source (setActor first)`);
      return a.type;
    };
    const by = typeOf(source), ownerType = typeOf(owner);
    const life = applyRules(this._rulesTable, { player, type: player ? "Player" : placed.type, from: sourceKind,
      by, owner: ownerType, old, next, hit, cap: cap ?? null });
    if (player)
      this._player = { ...this._player, life };
    else
      placed.life = life;
    // (actors.damaged: the hit after the rules, whole even past the life left, told at the next poll for a listed actor)
    if (next < old && hit > 0) {
      const big = 2 ** 52;
      const amount = big - applyRules(this._rulesTable, { player, type: player ? "Player" : placed.type, from: sourceKind,
        by, owner: ownerType, old: big, next: big - hit, hit, cap: null });
      this._hitsQueued.push({ key: target, amount, life, sourceKind, source, owner });
    }
    return { life, hit: old - life };
  }

  /**
   * Lights an actor as the game's tree is told it is lit (actors.light); a test says which can be (setActor's
   * `shootable: true`, as a bomb). The lights taken, in order: {key, frame}.
   */
  get lights() {
    return structuredClone(this._lightsMade);
  }

  /**
   * The maximum life an actor of `type` gets when the game sets it up, from its data's `maxLife`, with the actor-life
   * rules the game was last given (rules.actorLife: host/game/rules.c game_rules_spawn_max). Link's is never changed.
   * `map` is the map the host has as the actor is set up (state().map's name) and `placement` the actor's placement id
   * (16 hex digits), each null when unknown: a rule naming one never matches then.
   */
  spawnMaxLife(type, maxLife, { map = null, placement = null } = {}) {
    if (type === "Player" || !(maxLife >= 1))
      return maxLife;
    const place = placement === null ? null : placementId(String(placement));
    let any = false, scaled = maxLife, add = 0, lo = null, hi = null;
    for (const { side, rule } of this._rulesTable) {
      const w = rule.where ?? {};
      if (side !== "spawn" || (w.target !== undefined && w.target !== type))
        continue;
      if (w.map !== undefined && w.map !== map)
        continue;
      if (w.placement !== undefined && (!place || placementId(w.placement) !== place))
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
      return maxLife;
    let q = Math.floor(Math.min(Math.max(scaled, 0), 2 ** 40) + 0.5) + add;
    if (lo !== null && q < lo)
      q = lo;
    if (hi !== null && q > hi)
      q = hi;
    return Math.max(q, 1);
  }

  /** The rules the game applies now (those of the last frame's table), in the order they apply: {side, rule}. */
  get rules() {
    return structuredClone(this._rulesTable);
  }

  /**
   * What a placement drops when the game sets it up (as its actor is created: its map loaded), as host/game/rewards.c
   * makes it: the item of the reward the game was last given for the location's id (rewards a mod added apply from the
   * frame after), else the placement's own `item`. `location` is `map/id` as items.checked names it, or the id.
   * @param {string} location
   * @param {string} item  the placement's own drop
   */
  /**
   * What an event's give of `item` gives now, in `map` from the giver whose placement id is `giver` (both optional),
   * by the gifts of the last frame's table (rules.rewards' where.gives): the best match, as host/game/rewards.c's (a
   * giver over a map over neither, the later among equals), else `item`.
   */
  giftFor(item, { map = null, giver = null } = {}) {
    const best = this._bestGift(item, map, giver);
    return best ? best.item : item;
  }

  /**
   * How many an event's give of `item` (the event's own `count`) gives now, by the same best gift as giftFor's: the
   * gift's `give.count` when it has one (host/game/rewards.c hos_rewards_gift_count, at the action's add), else `count`.
   * A remove (a count below 1) is the event's own.
   */
  giftCountFor(item, { map = null, giver = null } = {}, count = 1) {
    const best = count >= 1 ? this._bestGift(item, map, giver) : null;
    return best && best.count ? best.count : count;
  }

  _bestGift(item, map, giver) {
    let best = null, rank = -1;
    for (const m of this._t.mods) {
      if (!(m instanceof FakeGame) || m.stopped)
        continue;
      for (const g of m._giftsTable ?? []) {
        if (g.gives !== item || (g.giver && g.giver !== String(giver ?? "").toLowerCase()) || (g.map && g.map !== map))
          continue;
        const r = (g.giver ? 2 : 0) + (g.map ? 1 : 0);
        if (r >= rank)
          best = g, rank = r;
      }
    }
    return best;
  }

  /**
   * What a shop's offer of `item` asks now, in `map` from the shopkeeper whose placement id is `giver` (both optional),
   * by the prices of the last frame's table (rules.prices): the best match, as host/game/rewards.c's (a giver over an
   * item over a map, the later among equals), else the offer's own `price`.
   */
  priceFor(item, { map = null, giver = null } = {}, price = 0) {
    let best = null, rank = -1;
    const g = giver === null ? null : placementId(String(giver));
    for (const m of this._t.mods) {
      if (!(m instanceof FakeGame) || m.stopped)
        continue;
      for (const p of m._pricesTable ?? []) {
        if ((p.item && p.item !== item) || (p.map && p.map !== map) || (p.giver && p.giver !== g))
          continue;
        const r = (p.giver ? 4 : 0) + (p.item ? 2 : 0) + (p.map ? 1 : 0);
        if (r >= rank)
          best = p, rank = r;
      }
    }
    return best ? best.price : price;
  }

  /**
   * The amount the scale rules the game was last given make of `value` (host/game/rules.c game_rules_scale): `kind` is
   * "heals" (a pickup's heal), "falls" (a fall's damage) or "rupees" (a rupee gain, of `reason`, an ItemReason). Every
   * matching rule's scale, rounded to the nearest whole one; 0 and a negative amount are the game's.
   */
  scaleFor(kind, value, { reason = null } = {}) {
    if (!["heals", "falls", "rupees"].includes(kind))
      throw new Error('scaleFor: kind is "heals", "falls" or "rupees"');
    if (!(value > 0))
      return value;
    let any = false, h = value;
    for (const m of this._t.mods) {
      if (!(m instanceof FakeGame) || m.stopped)
        continue;
      for (const r of m._scalesTable?.[kind] ?? []) {
        if (r.where?.reason !== undefined && r.where.reason !== reason)
          continue;
        any = true;
        h *= r.scale;
      }
    }
    return any ? Math.floor(Math.min(Math.max(h, 0), 2147483647) + 0.5) : value;
  }

  /**
   * What an empty bottle the game would fill with `content` is filled with now, by the bottle rules of the last frame's
   * tables (rules.bottles: the later rule for a content wins, across the mods in load order), else `content`. The fake
   * game knows every name; the game leaves out a rule whose names its pouch does not know.
   */
  bottleFor(content) {
    let out = content;
    for (const m of this._t.mods) {
      if (!(m instanceof FakeGame) || m.stopped)
        continue;
      for (const b of m._bottlesTable ?? [])
        if (b.gives === content)
          out = b.item;
    }
    return out;
  }

  dropFor(location, item) {
    const id = String(location).split("/").pop().toLowerCase();
    if (!/^[0-9a-f]{16}$/.test(id))
      throw new Error("dropFor: location is map/id (16 hex digits), or the id");
    for (const m of this._t.mods)
      if (m instanceof FakeGame && !m.stopped && m._rewardsTable.has(id))
        return m._rewardsTable.get(id);
    return item;
  }

  /** The rewards the game applies now (those of the last frame's table): {id: item}, by placement id. */
  get rewards() {
    return Object.fromEntries(this._rewardsTable);
  }

  /** The save slot the playthrough is in (what storage.save.slot() answers a script), or null on the title screen. */
  get saveSlot() {
    return this._storage.slot;
  }

  /** The mod's grants (items.grant) as the game's queue keeps them: {item, count, key, state: "queued"|"given"|"saved"}. */
  get grants() {
    return structuredClone(this._grants);
  }

  /** The writes to actors made so far (setLife, setPosition at the actor's next update): {key, life?, position?}. */
  get actorWrites() {
    return structuredClone(this._actorWritesMade);
  }

  /**
   * The destinations world.destinations() gives and world.travel takes: [{ child, adult }, ...], each a map's name or
   * null (the game's are the host's table: the Debug tab's Teleport). None until a test gives them.
   */
  setDestinations(list) {
    this._destinations = list.map((d) => ({ child: d.child ?? null, adult: d.adult ?? null }));
    return this;
  }

  // (world.travel and player.setAge: one ask at a time, a later one replacing one not taken; taken at the next frame in
  //  play, as Link's update takes the host's; 1800 frames not taken: done false, as host/modapi/travel.c)
  _travelAsk(t, promise) {
    for (const old of this._travels)
      old.promise.resolve({ done: false, map: null, why: "replaced by a later travel (a mod's, the Debug tab's or the control bridge's)" });
    this._travels = [{ ...t, promise, frames: 0 }];
  }

  _travel(map, promise) {
    const d = this._destinations.find((x) => x.child === map || x.adult === map);
    if (!d)
      throw new ApiError("UnknownNameError", `longshot/world travel(): "${map}" is no destination's map (world.destinations() `
        + "lists them)", { list: "maps", value: String(map) });
    this._travelAsk({ kind: "map", d }, promise);
  }

  _setAge(age, promise) {
    if (age !== "child" && age !== "adult")
      throw new ApiError("ArgumentError", `longshot/player setAge(): an age is "child" or "adult", not ${JSON.stringify(age)}`);
    this._travelAsk({ kind: "age", age }, promise);
  }

  _travelOne() {
    const t = this._travels[0];
    if (!t)
      return;
    if (this._state.mode !== "play") {
      if (++t.frames >= 1800) {
        this._travels = [];
        t.promise.resolve({ done: false, map: null, why: "not taken: Link was not in play (a menu, an event, a load) for 30 s" });
      }
      return;
    }
    this._travels = [];
    const age = this._state.age ?? "child";
    if (t.kind === "age") {
      if (t.age === age)
        return t.promise.resolve({ done: true, map: null, why: null });
      this.setState({ age: t.age });
      this.travels.push({ age: t.age, map: this._state.map });
      return t.promise.resolve({ done: true, map: this._state.map, why: null });
    }
    const to = t.d[age];
    if (!to)
      return t.promise.resolve({ done: false, map: null, why: `this destination has no map for the ${age}` });
    this.enterMap(to, { age, timeOfDay: this._state.timeOfDay ?? 12 });
    this.travels.push({ age, map: to });
    t.promise.resolve({ done: true, map: to, why: null });
  }

  /** Puts Link in a map: mode "play", the map, his age, and Link there. */
  enterMap(map, { age = "child", timeOfDay = 12 } = {}) {
    this.setState({ mode: "play", map, age, timeOfDay });
    return this.setPlayer({});
  }

  /**
   * The game shows a text in a message box (dialogue, a sign, Navi), from a message file and label (the draft's `file`
   * and `label`; "" when left out), its control codes written as tags as content.text takes them: at the next frame,
   * game.textShown's filters (allowTextShown first, as the game cannot yet) get it, in load order, and what they leave
   * is what is shown, kept in `texts` as {frame, file, label, text, shown} (shown "" when a filter cancelled).
   */
  showText(text, { file = "", label = "" } = {}) {
    if (typeof text !== "string" || typeof file !== "string" || typeof label !== "string")
      throw new Error("showText(text, { file, label }): the text, and its file and label, strings");
    this._textsQueued.push({ text, file, label });
    return this;
  }

  /**
   * The game's data longshot/content's read answers from (content.read), as the game has it after every mod's changes:
   * { tables: { ActorInfo: [{ __RowId: "Enemy_Octorok", ... }] }, texts: { USen: { "ActorMsg/Enemy.msbt": { label: text } } },
   * language: the game's own ("en-US" until set), components: { actor: { reference: values } }, placements: { map: [{ id,
   * actor, layer, position, params }] } (read.placements: the test's own, the mods' content.place placements not added) }.
   * Each given part replaces what was given before; one for every mod of this game.
   */
  contentData(data) {
    this._contentRead().set(data);
    return this;
  }

  // (the game's data, every mod of this game's: lib/fake-content.js FakeContentData)
  _contentRead() {
    const w = this._world ?? this;
    if (!w._readData)
      w._readData = new FakeContentData();
    return w._readData;
  }

  // (every content stage's outputs of this game, in load order: what the RomFS layers serve over the game's data)
  _contentOutputs() {
    const w = this._world ?? this;
    return (w._t.order ?? []).filter((m) => m instanceof FakeGame && m.content).map((m) => m.content.outputs);
  }

  /** What the game cannot do for a mod yet, done here as a later game would: game.textShown's filters (showText). */
  allowTextShown() {
    this.removed.delete("game.textShown");
    return this;
  }

  /**
   * The game's own pause, as its pause menu (or its game over screen) holds it through the pause manager: game.paused
   * tells it at the next frame's end ({ game: true }). It does not change state().mode: set that with setState as the
   * game's state reads it (paused while Link's update is stopped).
   */
  setGamePaused(on = true) {
    this._gamePaused = !!on;
    return this;
  }

  /**
   * The game shows or hides its own HUD, as in a cutscene or a movie (host/modapi/services_input.c modrt_game_hud_shown):
   * while hidden, the mods' HUD roots mounted with hideWithGame (the default) are not shown (ui.hud() leaves them out).
   */
  setGameHudShown(on = true) {
    this._gameHudShown = !!on;
    return this;
  }

  /** Back to the title screen: no map, no Link, and no playthrough's data in storage.save. */
  toTitle() {
    const was = this._state.mode === "title";
    this._state = { mode: "title", map: null, age: null, timeOfDay: null };
    this._player = null;
    for (const m of this._gameMods()) {
      m._storage.title();
      m._settingsStore.title();
      if (!was)
        m._dataLoaded(null);
    }
    return this;
  }

  // This game's mods with a realm (not the stand-ins): this one and the ones addMod added
  _gameMods() {
    return this._world ? [this] : this._t.mods.filter((m) => m instanceof FakeGame);
  }

  // ---- the save slots and storage (docs/modding/storage.md) ----

  /** storage.save's data is a slot's now (or none): `storage.save.loaded` fires at the next frame, as in the game, and the
   *  settings of scope "save" took the slot's values (settings.changed, by "save") */
  _dataLoaded(slot) {
    this._loaded = { frame: this.frame + 1, slot };
    for (const s of this._settingDecl.values())
      if (s.scope === "save")
        this._settingChanges.set(s.id, "save");
  }

  /**
   * The game saves into a slot (default: the playthrough's own, else 0): storage.save's data as it is now is
   * committed to it, as the game commits it with its own save.
   */
  saveGame(slot = this._storage.slot ?? 0) {
    checkSlot("saveGame", slot);
    this._savesQueued += 1;   // (game.saveWriting at the next frame: the request, seen at the next serial point)
    for (const m of this._gameMods()) {
      m._storage.save(slot);
      m._settingsStore.save(slot);
      m._grantsSaved();
    }
    return this;
  }

  /** The game loads a slot from the file select: storage.save holds that slot's committed data. */
  loadSlot(slot) {
    checkSlot("loadSlot", slot);
    for (const m of this._gameMods()) {
      m._storage.load(slot);
      m._settingsStore.load(slot);
      m._dataLoaded(slot);
      m._grantsReloaded();
    }
    return this;
  }

  /** The game goes back to the last save (it reads the slot's save again): changes since then are dropped. */
  reload() {
    if (this._storage.slot === null)
      throw new Error("reload: no slot is loaded (loadSlot or saveGame first)");
    const slot = this._storage.slot;
    for (const m of this._gameMods()) {
      m._settingsStore.load(slot);
      m._storage.load(slot);
      m._dataLoaded(slot);
      m._grantsReloaded();
    }
    return this;
  }

  /** A slot copied, as the launcher or the game's file select does: its mod data goes with it. */
  copySlot(from, to) {
    checkSlot("copySlot", from);
    checkSlot("copySlot", to);
    for (const m of this._gameMods()) {
      m._storage.copySlot(from, to);
      m._settingsStore.copySlot(from, to);
    }
    return this;
  }

  /** A slot deleted: its mod data goes with it. */
  deleteSlot(slot) {
    checkSlot("deleteSlot", slot);
    for (const m of this._gameMods()) {
      m._storage.deleteSlot(slot);
      m._settingsStore.deleteSlot(slot);
    }
    return this;
  }

  /**
   * The mod's stored data as plain values: "global", "profile", or "save" (the playthrough's, uncommitted changes
   * included; with a slot, that slot's committed data, or null when it has none).
   */
  storedData(scope, slot) {
    return this._storage.read(scope, slot);
  }

  /**
   * The mod's save flags (storage.save.flags) as stored: the playthrough's, or with a slot that slot's committed ones;
   * {} when none was set (a flag never set reads its default and is not stored).
   */
  storedFlags(slot) {
    return this._storage.readFlags(slot);
  }

  /**
   * Puts data in storage as an earlier run left it, for a migration's test: { dataVersion, modVersion } say which
   * shape and which version of the mod wrote it (a newer modVersion than the manifest's is refused: NewerDataError), and
   * { slot } which slot's for "save".
   */
  seedStorage(scope, data, options = {}) {
    this._storage.seed(scope, data, options);
    return this;
  }

  /** What the disk holds (global, profile, every slot's committed data): a later game's `storage` option. */
  storageSnapshot() {
    return { ...this._storage.snapshot(), settings: this._settingsStore.snapshot() };
  }

  /**
   * Sets a flag; a flag exists in the fake game's name list once set. name: its name, or the hash of its name (a whole
   * number, as the game keys its flags: world.state's flags are known by their hashes only). kind: the game's container
   * it is in, which decides whether a mod may write it (lib/schema.json's writes): "bool" (a switch), "int" (a counter,
   * the default), or "enum", "uint", "float", "text", which no mod writes.
   */
  setFlag(name, value, { kind = "int" } = {}) {
    if (Number.isInteger(name) && name >= 0 && name <= 0xffffffff)
      name = this._flagOfHash(name);
    if (typeof name !== "string" || !Number.isSafeInteger(value))
      throw new Error("setFlag(name, value): a name (or its hash) and a whole number (a switch is 0 or 1)");
    if (!FLAG_KINDS.includes(kind))
      throw new Error(`setFlag: kind must be one of ${FLAG_KINDS.join(", ")}`);
    if (this._flagName(name) === null)
      throw new Error(`setFlag: "${name}" names no flag (":id" is one of the mod's content flags, "<mod>:id" another mod's)`);
    name = this._flagName(name);   // (":Sung": the mod's content flag, by its game name, as game.flags takes it)
    this._flags.set(name, value);
    this._flagKinds.set(name, kind);
    return this;
  }

  /**
   * Changes one of the mod's declared settings as the player does in its page of the Mods tab (null: its default):
   * settings.changed (by "player") and the mod's useSetting hooks see it at the next frame. A value that is not one of
   * the setting's fails the test at once.
   */
  setSetting(id, value) {
    const s = this._settingDecl.get(id);
    if (!s)
      throw new Error(`setSetting: mod.json declares no setting "${id}"`);
    const p = value === null ? null : valueProblem(s, value);
    if (p)
      throw new Error(`setSetting: "${id}" (a ${s.type}): ${p}`);
    this._putSetting(s, value, "player");
    return this;
  }

  /** A declared setting's value now: what settings.get gives the mod. */
  setting(id) {
    const s = this._settingDecl.get(id);
    if (!s)
      throw new Error(`setting: mod.json declares no setting "${id}"`);
    return this._settingValue(s);
  }

  // (a system mod's settings that were lines of longshot_options.ini: each one with nothing stored takes its line once,
  //  as host/modapi/settings.c modrt_settings_migrate does at the mod's start)
  _migrateSettings() {
    if (!this.system)
      return;
    for (const s of this._settingDecl.values()) {
      if (!s.legacyOption || !Object.prototype.hasOwnProperty.call(this.optionsFile, s.legacyOption))
        continue;
      let stored = null;
      try {
        stored = this._settingsStore.get(s.scope, s.id);
      } catch {
        continue;   // (a newer one's file: the store wins)
      }
      if (stored !== null)
        continue;
      const text = String(this.optionsFile[s.legacyOption]);
      let v;
      if (s.type === "toggle")
        v = text === "0" || text === "false" ? false : text === "1" || text === "true" ? true : undefined;
      else if (s.type === "number")
        v = text.trim() !== "" && Number.isFinite(Number(text)) ? Number(text) : undefined;
      else
        v = text;
      if (v !== undefined && !valueProblem(s, v))
        this._settingsStore.set(s.scope, s.id, canonical(s, v));
    }
  }

  // A setting's value: what is stored while it is one of its values, else its default (a newer one's file: the default)
  _settingValue(s) {
    let v = null;
    try {
      v = this._settingsStore.get(s.scope, s.id);
    } catch {
      v = null;
    }
    return v !== null && !valueProblem(s, v) ? v : structuredClone(s.default);
  }

  // Kept, and queued for settings.changed when it changed (null: the default again)
  _putSetting(s, value, by) {
    const before = JSON.stringify(this._settingValue(s));
    try {
      this._settingsStore.set(s.scope, s.id, value === null ? null : canonical(s, value));
    } catch (err) {
      if (err instanceof ApiError && err.name === "NewerDataError")
        throw new ApiError("NewerDataError", `longshot/settings set(): the ${s.scope} settings of this mod were written by a `
          + "newer version (of the mod or of Longshot): they are kept as they are and not changed", err.fields);
      throw err;
    }
    if (JSON.stringify(this._settingValue(s)) !== before)
      this._settingChanges.set(s.id, by);
  }

  _settingDeclOf(id) {
    const s = this._settingDecl.get(id);
    if (!s)
      throw new ApiError("UnknownNameError", `mod.json declares no setting "${id}"`, { list: "settings", value: id });
    return s;
  }

  /** A flag's value as the game holds it now (after the mod's writes), or undefined when there is no such flag. */
  flag(name) {
    if (Number.isInteger(name) && name >= 0 && name <= 0xffffffff)
      name = this._flagOfHash(name);
    else
      name = this._flagName(name);   // (":Sung": the mod's content flag, by its game name, as game.flags takes it)
    return name !== null && this._flagExists(name) ? this._flagValue(name) : undefined;
  }

  // ---- items: what the game does, scripted (each reported to the mod at the next frame, as the game's are) ----

  /**
   * Link checks a place: a chest opened, a heart taken. `id` is its placement id, 16 hex digits; the map is the current
   * one unless given. `resets`: the game sets it back by itself later (a pot, an enemy).
   */
  checkPlace(id, { map = this._state.map ?? "", resets = false } = {}) {
    if (typeof id !== "string" || !/^[0-9a-f]{16}$/.test(id))
      throw new Error("checkPlace(id): the placement id as 16 lower-case hex digits");
    this._itemsQueued.checked.push({ location: `${map}/${id}`, map, id, resets: Boolean(resets) });
    return this;
  }

  /** An item reaches Link's inventory by the game's doing: a chest's, a drop, a shop (reason "bought")... */
  takeItem(item, count = 1, reason = "pickedUp") {
    itemName(item);
    if (!Number.isSafeInteger(count) || count < 1)
      throw new Error("takeItem(item, count): count is a whole number of 1 or more");
    this._held.set(item, (this._held.get(item) ?? 0) + count);
    this._itemsQueued.granted.push({ item, count, reason, mod: null, key: null });
    return this;
  }

  /** How many of an item Link holds, set without any event (a save's inventory). */
  setHeld(item, count) {
    itemName(item);
    this._held.set(item, count);
    return this;
  }

  /** The Longshot release and the game build `version` reports: {longshot, gameBuild}. Before start(): it is fixed
   *  for the session once the mod runs. */
  setVersion(partial) {
    if (this.started)
      throw new Error("setVersion: before start(), as `version` is the same for the whole session");
    this._version = { ...this._version, ...partial, api: schema.version };
    const err = checkValue(schema, { kind: "record", name: "Version" }, this._version, "setVersion");
    if (err)
      throw new Error(err);
    return this;
  }

  /** Whether a feature exists here: it and every namespace above it. */
  hasFeature(name) {
    if (!FEATURES.has(name))
      return false;
    const parts = name.split(".");
    for (let i = 1; i <= parts.length; i++) {
      const prefix = parts.slice(0, i).join(".");
      if (this.removed.has(prefix))
        return false;
    }
    return true;
  }

  // ---- running the mod ----

  /**
   * Loads the mods: each in load order gets its realm, the prelude, then its entry module. Done by the first frames()
   * when not called.
   */
  async start() {
    if (this._world)
      return this._world.start().then(() => this);
    if (this.started)
      return this;
    // (a mod's dependency on a system mod: the one this checkout has runs beside it, as the game's build ships it)
    for (const m of [...this._t.mods])
      for (const d of dependencies(m.manifest))
        if (d.id.startsWith("system/") && d.kind !== "incompatible" && !this._t.byId(d.id)
            && systemModFolder(d.id.slice(7)))
          this._t.mods.push(new FakeGame({ modDir: systemModFolder(d.id.slice(7)), _world: this, strict: this.strict,
            echo: this.echo, optionsFile: this.optionsFile }));
    this.started = true;
    this._t.order = loadOrder(this._t.mods);
    // (the switches, as the game's are at its start: mods.json's, else a system mod's legacySwitch line once, else the
    //  default; then what does not load for a required mod that is off, host/mod_resolve.c's dependency-disabled)
    for (const m of this._t.mods)
      if (m instanceof FakeGame && !(m.manifest.id in this.switches)) {
        const sys = m.system && m.manifest.system && typeof m.manifest.system === "object" ? m.manifest.system : {};
        const def = sys.enabled !== "off";
        const line = sys.legacySwitch ? this.optionsFile[sys.legacySwitch] ?? m.optionsFile[sys.legacySwitch] : undefined;
        const was = line === "0" || line === "false" ? false : line === "1" || line === "true" ? true : null;
        if (was !== null && was !== def)
          this.switches[m.manifest.id] = was;   // (carried over once: mods.json's entry from now on)
        else if (!def)
          m._defaultOff = true;
      }
    const off = (m) => this.switches[m.manifest.id] === false || m._defaultOff === true;
    const notLoaded = new Map();
    for (let again = true; again;) {
      again = false;
      for (const m of this._t.order) {
        if (off(m) || notLoaded.has(m))
          continue;
        for (const d of dependencies(m.manifest)) {
          const t = (d.kind === "required" || d.kind === "unordered") ? this._t.byId(d.id) : null;
          if (t && (off(t) || notLoaded.has(t))) {
            notLoaded.set(m, `${off(t) ? "dependency-disabled" : "dependency-failed"}: ${d.id}`);
            again = true;
            break;
          }
        }
      }
    }
    if (notLoaded.has(this))
      throw new Error(`${this.manifest.id} does not load: a mod it needs is off (${notLoaded.get(this)}); the game's `
        + "resolver keeps a mod off without a required dependency (docs/modding/manifest.md)");
    for (const m of this._t.order) {
      if (off(m) || notLoaded.has(m)) {   // (there, and never started: off, as the Mods tab shows it)
        m.started = true;
        m.stopped = true;
        if (m instanceof FakeGame)
          m.turnedOff = off(m);
        m.notLoaded = notLoaded.get(m) ?? null;
      } else if (m instanceof FakeGame)
        await m._startOwn();
      else
        m.started = true;
    }
    return this;
  }

  // This mod's realm and entry module
  async _startOwn() {
    if (this._ownStarted)
      return this;
    this._ownStarted = true;
    this.started = true;
    this._migrateSettings();
    const { context, dispatchName, realm } = makeRealm(`mod ${this.manifest.id}`, (op, a, b) => this._bridge(op, a, b));
    this._context = context;
    this._dispatchName = dispatchName;
    this._realm = realm;
    if (typeof vm.SourceTextModule !== "function")
      throw new Error("the fake game needs node --experimental-vm-modules (longshot-mod test passes it), or the game's longshot mod test");
    const modules = new Map();
    // The API's modules: one SyntheticModule per specifier, its exports the frozen object's members and `default`
    const apiModules = new Map();
    const apiModule = (specifier) => {
      const m = MODULES.get(specifier);
      if (!m)
        throw new Error(`import "${specifier}": API ${schema.version} has no such module (it has `
          + `${schema.modules.filter((x) => !x.reserved).map((x) => JSON.stringify(x.name)).join(", ")})`);
      if (m.reserved)
        throw new Error(`import "${specifier}": reserved for a later API version; API ${schema.version} does not have it`);
      if (!apiModules.has(specifier)) {
        const obj = m.js ? this._jsModules(specifier)[specifier] : this._realm.modules[specifier];
        const names = Object.keys(obj);
        apiModules.set(specifier, new vm.SyntheticModule([...names, "default"], function init() {
          for (const name of names)
            this.setExport(name, obj[name]);
          this.setExport("default", obj);
        }, { context, identifier: `longshot:${specifier}` }));
      }
      return apiModules.get(specifier);
    };
    if (isTypeScriptMod(this.modDir) || isTypeScript(this.manifest.entry ?? "") || isTypeScript(this.manifest.content ?? ""))
      await loadCompiler(this.modDir);   // (NoCompilerError: oxc-transform is not installed)
    const load = (file) => {
      if (!modules.has(file)) {
        let source;
        try {
          source = isTypeScript(file) ? compileFile(file, this.modDir) : fs.readFileSync(file, "utf8");
        } catch (err) {
          throw this._hostError(err, "while compiling the mod");
        }
        modules.set(file, new vm.SourceTextModule(source, { context, identifier: pathToFileURL(file).href }));
      }
      return modules.get(file);
    };
    const loadJson = (file) => {   // (one module a file: every importer gets the same value, as in the game)
      if (!modules.has("json:" + file))
        modules.set("json:" + file, jsonModule(this.modDir, file, context));
      return modules.get("json:" + file);
    };
    const linker = async (specifier, referencing, extra) => {
      const json = importKind(specifier, extra?.attributes);   // (a JSON module: { type: "json" }, lib/fake-files.js)
      const helper = helperSource(specifier);   // (a runtime helper a compiled module imports: `using`'s, as the game's)
      if (helper !== null)
        return new vm.SourceTextModule(helper, { context, identifier: specifier });
      if (specifier === "longshot" || specifier.startsWith("longshot/"))
        return apiModule(specifier);
      if (specifier.startsWith("mod:"))
        return this._modImport(specifier, context);
      if (!specifier.startsWith("./") && !specifier.startsWith("../"))
        throw new Error(`import "${specifier}" in ${referencing.identifier}: a mod imports the API's modules `
          + `("longshot/game"), its own files by relative path ("./x.js"), and nothing else (spec 7.2). Bundle npm `
          + "packages first");
      const from = path.dirname(fileURLToPath(referencing.identifier));
      const target = path.join(from, specifier);
      if (json)
        return loadJson(path.resolve(target));
      return load(inside(this.modDir, resolveSourceImport(target) ?? target));   // (./x.js: x.js, else x.ts, else x.tsx)
    };
    if (this.manifest.content !== undefined) {   // (the content stage: once, before the entry, as the game runs it: a
      if (this.content === null)                  //  reload runs the entry again, not the content module)
        await this._runContent();
      if (this.manifest.entry === undefined)
        return this;
    }
    const entryFile = path.join(this.modDir, this.manifest.entry);
    if (!fs.existsSync(entryFile))
      throw new Error(`mod.json's "entry" is "${this.manifest.entry}", and the mod has no such file (a TypeScript mod's `
        + "entry is its source: \"src/main.ts\")");
    const entry = load(inside(this.modDir, entryFile));
    try {
      await entry.link(linker);
      // (an entry module that awaits at its top level, another mod's answer above all, finishes later: at a serial
      //  phase, as in the game. Its own code before the await has run; a later rejection is a fault)
      let finished = false;
      const evaluation = entry.evaluate({ timeout: RUN_LIMIT_MS }).then(() => { finished = true; });
      // (its exports once its evaluation began, which both hosts' namespace needs: a call to it waits for the next step
      //  anyway)
      this._realm.setExports(entry.namespace);
      await Promise.race([evaluation, tick()]);
      if (!finished)
        evaluation.catch((err) => this._fault("the entry module", JSON.parse(this._realm.describe(err))));
    } catch (err) {
      throw this._hostError(err, "while loading the mod");
    }
    await tick();
    this._throwNewFaults();
    return this;
  }

  // import ... from "mod:owner/name": a dependency's exports (its mod.json's "exports"), each an async function that
  // calls it through the host. Only a required or "~" dependency: an optional one may not be there, so it is load()ed
  _modImport(specifier, context) {
    const id = specifier.slice(4);
    const dep = dependencies(this.manifest).find((d) => d.id === id);
    if (!dep || dep.kind === "incompatible")
      throw new Error(`import "${specifier}": ${id} is not one of this mod's dependencies (a mod imports only the mods its `
        + "mod.json names in \"dependencies\")");
    const target = this._t.byId(id);
    // (an optional dependency on a system mod is imported: always there, its exports known while it is off too, and a
    //  call refused, not-running, then)
    if ((dep.kind === "optional" || dep.kind === "hidden") && !(target && target.system === true))
      throw new Error(`import "${specifier}": ${id} is an optional dependency, which may not be running: get its exports `
        + `with load("${id}") from "longshot/mods" (null when it is not there)`);
    if (!target)
      throw new Error(`import "${specifier}": ${id} is not in this fake game, and the game's resolver keeps a mod off `
        + `without its dependency: add it with game.addMod(folder) or game.fakeMod("${id}", { exports })`);
    const names = [...(target.manifest.exports ?? [])];
    const obj = this._realm.modImports(id, JSON.stringify(names));
    return new vm.SyntheticModule(names, function init() {
      for (const name of names)
        this.setExport(name, obj[name]);
    }, { context, identifier: specifier });
  }

  /**
   * Steps game frames. Each fires the phases' events in their order (for API 0.1: `frame`, `storage.save.loaded` when
   * a slot's data became current, then `update`, at the main thread's window acquire), lets the mod's promises settle,
   * then makes the frame's writes (game.flags.set, player.set), as the game makes them after update.
   */
  async frames(count = 1, { dt } = {}) {
    if (this._world)
      throw new Error("frames(): step the game the test made (it steps every mod addMod added)");
    await this.start();
    const order = schema.phases.flatMap((phase) => [...EVENTS.values()]
      .filter((e) => e.phase === phase.name).sort((a, b) => a.order - b.order));
    // (the game goes on while the test's mod is switched off, turnOff or its switch at the start: the other mods run)
    for (let i = 0; i < count && (!this.stopped || this.turnedOff); i++) {
      this.frame += 1;
      this.lastDt = dt ?? this.dt;
      this.time += this.lastDt;
      if (this._state.mode === "play" && !this.paused && this.lastDt > 0 && this.lastDt < 10)   // (a mod's pause: not game time)
        this._gameTime += this.lastDt;   // (game time: in play, as host/modapi/timers.c counts it)
      const mods = this._t.order.filter((m) => m instanceof FakeGame && !m.stopped);
      for (const m of mods)
        m._frameStart();
      await tick();
      // (grant()'s Promises: settled given as their granted is told, delivered at the next frame's serial point, as the
      // game's are)
      for (const p of this._grantsArriving)
        p.resolve("given");
      this._grantsArriving = [];
      this._itemsNow = this._itemsQueued;  // (what the game did since the last frame's serial point)
      this._itemsQueued = { checked: [], granted: [] };
      this._mapPoll();   // (the map loads since the last frame, and the save requests: host/game/watch.c's polls)
      this._savesNow = this._savesQueued;
      this._savesQueued = 0;
      // (each event to every mod, in load order, before the next event: as lsapi_host_fire calls them. The timers after
      // frame and storage.save.loaded, before update; the actors' poll after update and the items', before the actors'
      // events: host/modapi/loader.c's order)
      let timers = false;
      let polled = false;
      let sites = false;
      for (const e of order) {
        if (!sites && polled && !e.path.startsWith("actors.")) {   // (the worker sites' visits: after the actors' events)
          sites = true;
          for (const m of mods)
            if (!m.stopped)
              m.sites._frame();
        }
        if (!timers && e.order >= 2) {
          timers = true;
          for (const m of mods)
            if (!m.stopped)
              m._fireTimers();
        }
        if (!polled && e.path.startsWith("actors.")) {
          polled = true;
          for (const m of mods)
            m._actorsPoll();
        }
        if (e.order >= LATE_ORDER)
          continue;
        for (const m of mods)
          m._fire(e);
      }
      for (const m of mods) {
        if (!timers && !m.stopped)
          m._fireTimers();
        if (!polled)
          m._actorsPoll();
        if (!sites && !m.stopped)
          m.sites._frame();
        m._settingChanges.clear();   // (no listener this frame: the changes are not kept for a later one, as in the game)
        m._permChanges = [];
        // (the actions', the pointer's events and the pad's filters: after the settings' and permissions' events,
        // host/modapi/input.c)
        if (!m.stopped)
          m.input._frame();
      }
      this._showTexts(mods);
      for (const m of mods)
        m._giveOne();
      for (const m of mods)
        m._travelOne();
      await tick();
      await this._t.step();   // (calls, events, registries, the network and workers: after input, as in the game)
      // (the reconciler's batch: once, at the end of the update round, when it asked for one)
      for (const m of mods)
        if (m._uiFlush && !m.stopped) {
          m._uiFlush = false;
          m._realmCall("ui:flush", null, "longshot/ui flush");
        }
      await tick();
      for (const m of mods)
        m._applyWrites();   // (after every listener and its promise jobs, as the game makes them after update)
      for (const m of mods)
        m._applyActorWrites();   // (then the writes to actors: made at each actor's next update, seen the next frame)
      for (const m of mods)
        m._attachFrame();   // (then the hooks' answers and the attachments: host/modapi/attach.c)
      for (const m of mods)
        applyMemory(m);     // (the memory writes after the flags', host/modapi/memory.c)
      for (const m of mods)
        if (!m.stopped)
          m.audio._frame();   // (the voices' time and places, and the files decoded: after the writes, host/modapi/audio.c)
      for (const m of mods) {
        m._publishRules();  // (the rules added or removed this frame, to the game's table: from the next frame on)
        m._publishRewards();
        m._publishPrices();
        m._publishScales();
        m._publishBottles();
        m._publishSkips();
      }
      for (const e of order)   // (the game's moments last: what their listeners write is made at the next frame's)
        if (e.order >= LATE_ORDER)
          for (const m of mods)
            m._fire(e);
      for (const m of mods)
        m._throwNewFaults();
    }
    return this;
  }

  // The frame's start for this mod: its log's second, the player's answers to permission requests (host/modapi/perms.c
  // modrt_perms_frame), the UI's events of the last frame, and the API's Promises settled since, their continuations run
  // (before the frame event, as in the game)
  _frameStart() {
    this._logTick();
    this._applyAnswers();
    this._castRays();
    const uiEvents = this.ui._take();
    if (uiEvents.length)
      this._realmCall("ui:events", uiEvents, "longshot/ui events");
    for (const s of this._settled.splice(0))   // (a files.bytes read's bytes: a list for the realm, here, lib/fake-files.js)
      this._realmCall("promise:settle", s.bytes instanceof Uint8Array ? { ...s, bytes: Array.from(s.bytes) } : s,
        "a Promise's continuation");
  }

  // One of the schema's events to this mod's listeners
  _fire(e) {
    if (this.stopped || !this._subscribers.get(e.path))
      return;  // (an event builds no payload when nothing listens)
    if ((e.permission !== "none" && !this.granted.has(e.permission)) || !this.hasFeature(e.feature))
      return;  // (revoked, or the build lacks it: nothing more is delivered)
    const made = eventPayloads[e.path](this);
    if (made === undefined)
      return;  // (it did not happen in this frame: storage.save.loaded)
    for (const whole of Array.isArray(made) ? made : [made]) {  // (items' events: one each, in turn)
      if (this.stopped)
        break;
      // (a field whose feature the build lacks reads null, as a result's: actors.lifted.lifter)
      const payload = this._withoutMissing({ kind: "record", name: e.payload }, whole);
      const err = checkValue(schema, { kind: "record", name: e.payload }, payload, `${e.path}'s payload`);
      if (err)
        throw new Error(`fake game: ${err}`);
      let faults;
      try {
        faults = JSON.parse(new vm.Script(
          `globalThis[${JSON.stringify(this._dispatchName)}](${JSON.stringify(e.path)}, ${JSON.stringify(JSON.stringify(payload))})`,
        ).runInContext(this._context, { timeout: RUN_LIMIT_MS }));
      } catch (err) {
        faults = [{ name: "Timeout", message: `${e.path}'s listeners ran over ${RUN_LIMIT_MS} ms (${err.message})`,
          stack: "" }];
      }
      for (const fault of faults)
        this._fault(e.path, fault);
    }
  }

  /**
   * Stops the mod: every subscription it made ends (spec 7.6), its timers and callbacks too, calls to it are refused, its
   * registry entries, sockets and workers go. On the game the test made, every mod stops (the end of a test).
   */
  stop() {
    if (!this._world)
      for (const m of this._t.mods)
        if (m !== this)
          m.stop();
    return this._stopMod();
  }

  // This mod alone stopped (its faults, or a test)
  _stopMod() {
    for (const sp of [...(this._spawns ?? [])])   // (everything it spawned or asked for removed: host/modapi/spawn.c)
      this._spawnEnd(sp, "stopped");
    for (const a of [...(this._attachments ?? [])])   // (its attachments undone, its hooks gone: host/modapi/attach.c)
      this._attachEnd(a, "stopped");
    this._answerHooks = [];
    if (this._answerTables)
      for (const t of Object.values(this._answerTables))
        t.clear();
    this.input._gone();
    this.camera._gone();
    this.gfx._gone();
    this.sites._gone();
    this._memoryQueue = [];
    this.audio._gone();
    for (const [claim, holder] of Object.entries(this.claims))
      if (holder === this.manifest.id)
        delete this.claims[claim];
    this._pauses.clear();
    this.paused = false;
    this.hudHidden = false;
    if (this._realm)
      this._realm.dispose();
    this._subscribers.clear();
    this._flagWatch.clear();
    this._timers = [];
    this._callbackCount = 0;
    if (!this.stopped) {
      this.stopped = true;
      this._t.gone(this);
    }
    // (its rules go with it, and the game's actor service is off: from now on, as the game reaps a stopped mod)
    this._rules = [];
    this._rulesTable = [];
    this._rewards = [];
    this._rewardsTable = new Map();
    this._prices = [];
    this._pricesTable = [];
    this._scales = [];
    this._scalesTable = { heals: [], falls: [], rupees: [] };
    this._bottles = [];
    this._bottlesTable = [];
    this._skips = [];
    this._skipsTable = new Set();
    this.actorsWatched = false;
    this._actorList = [];
    this._actorWrites = [];
    return this;
  }

  /**
   * A hot reload, as the game makes one when the mod's files change (spec 7.6; host/modapi/watch.c): dev.reloading fires,
   * dev.keep's values are taken (as JSON), everything the instance made ends (subscriptions, timers, callbacks, its UI,
   * its Promises and its permission requests), and its entry module runs again in a new realm, from its files as they
   * are now. The game's state, storage and settings stay. reason: "request" (the default) or "files".
   */
  async hotReload({ reason = "request" } = {}) {
    await this.start();
    if (this.stopped)
      throw new Error("hotReload: the mod is stopped");
    if (reason !== "request" && reason !== "files")
      throw new Error('hotReload: reason is "request" or "files"');
    if (this._subscribers.get("dev.reloading"))
      for (const fault of this._dispatch("dev.reloading", { reason }))
        this._fault("dev.reloading", fault);
    if (this.stopped)
      return this;   // (it faulted its way out: it stays stopped, as in the game)
    for (const [key, r] of Object.entries(JSON.parse(this._realm.takeKept()))) {
      if (r.problem)
        this._pushLog("warn", `dev.keep("${key}") is not kept across the reload (${r.problem}): the next instance gets `
          + "its last copy, or init's");
      else
        this._kept.set(key, r.value);
    }
    this._realm.dispose();
    for (const sp of [...this._spawns])   // (a reload is a stop: what it spawned goes)
      this._spawnEnd(sp, "stopped");
    this._subscribers.clear();
    this._flagWatch.clear();
    this._timers = [];
    this._callbackCount = 0;
    this._settled = [];
    this.prompts = [];
    this._uiFlush = false;
    this._uiModules = null;
    this._behaviourModules = null;
    this.ui = this._newUi();
    this.reloads += 1;
    disposeContext(this._context);   // (the old instance's realm: the new one gets a realm of its own)
    this._context = null;
    this._ownStarted = false;   // (this mod's entry again, in a new realm: the other mods of the game keep running)
    await this._startOwn();
    return this;
  }

  /**
   * The player turns the mod off in the Mods tab while the game runs (spec 7.6; host/modapi/loader.c, "switched while the
   * game runs"): lifecycle.stopping fires ({ reason, mod }), then the mod stops as at any stop: everything it made ends,
   * calls to it are refused, and the writes its listener asked for are not made. Storage and settings stay. reason
   * "disabled" (the default: this mod's own switch) or "dependency" (mod: the id of a mod it needs that was turned off).
   * turnOn() starts it again.
   */
  async turnOff({ reason = "disabled", mod } = {}) {
    await this.start();
    if (this.stopped)
      throw new Error("turnOff: the mod is stopped");
    if (reason !== "disabled" && reason !== "dependency")
      throw new Error('turnOff: reason is "disabled" or "dependency"');
    if (reason === "dependency" && typeof mod !== "string")
      throw new Error('turnOff: reason "dependency" names the mod it needs that was turned off (mod: its id)');
    const payload = { reason, mod: reason === "disabled" ? this.manifest.id : mod };
    if (this._subscribers.get("lifecycle.stopping"))
      for (const fault of this._dispatch("lifecycle.stopping", payload))
        this._fault("lifecycle.stopping", fault);
    this._pendingWrites = [];   // (what the listener asked to write goes with it, as in the game)
    this._playerMove = null;
    this._stopMod();
    this.turnedOff = true;
    if (reason === "disabled")
      (this._world ?? this).switches[this.manifest.id] = false;   // (the Mods tab's switch: mods.json's entry)
    return this;
  }

  /**
   * The player turns the mod on again: its entry module runs afresh in a new realm, as at the start. The game's state,
   * storage, settings and grants stay.
   */
  async turnOn() {
    await this.start();
    if (!this.stopped)
      throw new Error("turnOn: the mod runs");
    this.stopped = false;
    this.turnedOff = false;
    this.notLoaded = null;
    (this._world ?? this).switches[this.manifest.id] = true;   // (the Mods tab's switch: mods.json's entry)
    this._subscribers.clear();
    this._timers = [];
    this._callbackCount = 0;
    this._settled = [];
    this.prompts = [];
    this._uiFlush = false;
    this._uiModules = null;
    this._togetherModules = null;
    this._behaviourModules = null;
    this.ui = this._newUi();
    this._ownStarted = false;
    await this._startOwn();
    return this;
  }

  // ---- the host's side of lib/together-runtime.js ----

  // A promise the realm keeps (by this number) until _settle
  _promise() {
    return ++this._promiseSeq;
  }

  _settle(id, ok, valueOrError, kind) {
    if (this.stopped)
      return;
    this._realmCall("together:settle", ok ? { id, ok, value: valueOrError, kind } : { id, ok, error: valueOrError },
      "a promise of longshot/mods, net or worker");
  }

  // Something for the runtime's onDeliver: [kind, a, b, c, d]
  _deliver(args, where) {
    if (!this.stopped)
      this._realmCall("together:deliver", args, where);
  }

  // ---- inside ----

  // longshot/ui and its jsx-runtime: the reconciler evaluated in the mod's realm, once, as the game does at the first import
  _jsModules(specifier) {
    if (MODULES.get(specifier).source === "modapi/behaviour/runtime.js") {
      if (!this._behaviourModules) {
        const factory = new vm.Script(fs.readFileSync(BEHAVIOUR_RUNTIME, "utf8"), { filename: BEHAVIOUR_RUNTIME })
          .runInContext(this._context);
        this._behaviourModules = this._realm.behaviourModules(factory);
      }
      return this._behaviourModules;
    }
    if (MODULES.get(specifier).source === "modapi/together/runtime.js") {
      if (!this._togetherModules) {
        const factory = new vm.Script(fs.readFileSync(TOGETHER_RUNTIME, "utf8"), { filename: TOGETHER_RUNTIME })
          .runInContext(this._context);
        this._togetherModules = this._realm.togetherModules(factory);
      }
      return this._togetherModules;
    }
    if (!this._uiModules) {
      const factory = new vm.Script(fs.readFileSync(UI_RUNTIME, "utf8"), { filename: UI_RUNTIME })
        .runInContext(this._context);
      this._uiModules = this._realm.uiModules(factory);
    }
    return this._uiModules;
  }

  // An event's listeners called in the realm, under the time limit: the faults
  _dispatch(path, payload) {
    try {
      return JSON.parse(new vm.Script(
        `globalThis[${JSON.stringify(this._dispatchName)}](${JSON.stringify(path)}, ${JSON.stringify(JSON.stringify(payload))})`,
      ).runInContext(this._context, { timeout: RUN_LIMIT_MS }));
    } catch (err) {
      return [{ name: "Timeout", message: `${path}'s listeners ran over ${RUN_LIMIT_MS} ms (${err.message})`, stack: "" }];
    }
  }

  // The player's answers since the last frame, applied (permissions.changed, and the requests' Promises settled)
  _applyAnswers() {
    for (const { pr, allow } of this._answers.splice(0)) {
      if (allow && !this.granted.has(pr.permission)) {
        this.granted.add(pr.permission);
        this._permChanges.push({ permission: pr.permission, granted: true });
      }
      if (!allow)
        this._declined.add(pr.permission);
      for (const id of pr._promises)
        this._settled.push({ id, value: allow });
    }
  }

  // The timers that are due, in the order they were made (a timer made while they are called waits for the next frame)
  _fireTimers() {
    const round = ++this._timerRound;
    for (const t of [...this._timers]) {
      if (this.stopped)
        break;
      if (!t.live || t.round === round || t.due > (t.game ? this._gameTime : this.time))
        continue;
      if (t.period > 0) {
        let next = t.due + t.period;
        if (next <= this.time)
          next = this.time + t.period;
        t.due = next;
        this._realmCall("callback:fire", { id: t.cb, once: false }, "longshot/time every() callback");
      } else {
        t.live = false;
        this._callbackCount -= 1;
        this._realmCall("callback:fire", { id: t.cb, once: true },
          t.game ? "longshot/game after() callback" : "longshot/time after() callback");
      }
    }
    this._timers = this._timers.filter((t) => t.live);
  }

  // time.after, time.every, game.after (host/modapi/timers.c): its checks, then kept until it is due or cancelled
  _timer(seconds, cb, { game = false, every = false, what }) {
    if (!(seconds >= 0 && seconds <= TIMER_MAX_S) || (every && seconds <= 0))
      throw new ApiError("ArgumentError", `${what}: ` + (every ? `seconds is more than 0, up to ${TIMER_MAX_S} (a year), not `
        + seconds : `seconds is 0 to ${TIMER_MAX_S} (a year), not ${seconds}`));
    this._timers.push({ cb, game, due: (game ? this._gameTime : this.time) + seconds, period: every ? seconds : 0,
      round: this._timerRound, live: true });
  }

  // permissions.request (host/modapi/perms.c): one of the manifest's; settled at once (next frame) when the answer is known
  _request(permission, promise) {
    const listed = [...(this.manifest.optionalPermissions ?? []), ...(this.manifest.permissions ?? [])];
    if (!listed.includes(permission))
      throw new ApiError("ArgumentError", `longshot/permissions request(): "${permission}" is not one of mod.json's `
        + "optionalPermissions: a mod asks only for what its manifest names");
    if (!PERMISSIONS.has(permission))
      return promise.resolve(false);
    if (this.granted.has(permission))
      return promise.resolve(true);
    if (this._declined.has(permission))
      return promise.resolve(false);
    const waiting = this.prompts.find((p) => p.permission === permission);
    if (waiting) {
      waiting._promises.push(promise.id);
      return undefined;
    }
    if (this.prompts.length >= PROMPTS)
      throw new ApiError("LimitError", `longshot/permissions request(): too many permission requests wait for the player `
        + `(${PROMPTS} at most for a mod, 32 for all of them)`);
    const pr = { permission };
    Object.defineProperty(pr, "_promises", { value: [promise.id], enumerable: false });
    this.prompts.push(pr);
    return undefined;
  }

  // dev.keep (host/modapi/dev.c): the value the last instance held, else init()'s, checked as a value
  _keep(key, cb) {
    const n = new TextEncoder().encode(key).length;
    if (n < 1 || n > KEEP_KEY_BYTES || key.includes("\0"))
      throw new ApiError("ArgumentError", `longshot/dev keep(): a key is 1 to ${KEEP_KEY_BYTES} bytes of text (this one is ${n})`);
    if (this._kept.has(key))
      return structuredClone(this._kept.get(key));
    const r = JSON.parse(this._realm.callNow(cb));
    if (r.threw)
      throw new ApiError("__rethrow", "");
    if (r.problem)
      throw new ApiError("ArgumentError", `longshot/dev keep(): the callback's result is not a value (reference.md#values): `
        + r.problem);
    return r.value;
  }

  // Calls one of longshot/ui's functions in the realm (as the host does, under a time limit); a throw is a fault
  _realmCall(path, payload, where) {
    let faults;
    try {
      faults = JSON.parse(new vm.Script(
        `globalThis[${JSON.stringify(this._dispatchName)}](${JSON.stringify(path)}, ${JSON.stringify(JSON.stringify(payload))})`,
      ).runInContext(this._context, { timeout: RUN_LIMIT_MS }));
    } catch (err) {
      faults = [{ name: "Timeout", message: `${where} ran over ${RUN_LIMIT_MS} ms (${err.message})`, stack: "" }];
    }
    for (const fault of faults)
      this._fault(where, fault);
  }

  // A listener of one of the mod's sites called now (lib/fake-unsafe.js): {faults, args, answer, gone}; its faults counted
  _realmSite(payload) {
    let r;
    try {
      r = JSON.parse(new vm.Script(
        `globalThis[${JSON.stringify(this._dispatchName)}]("callback:site", ${JSON.stringify(JSON.stringify(payload))})`,
      ).runInContext(this._context, { timeout: RUN_LIMIT_MS }));
    } catch (err) {
      r = { faults: [{ name: "Timeout", message: `${payload.where} ran over ${RUN_LIMIT_MS} ms (${err.message})`, stack: "" }] };
    }
    for (const fault of r.faults ?? [])
      this._fault(payload.where, fault);
    return r;
  }

  // Whether a callback of the mod's is still kept (no off() yet)
  _callbackLive(id) {
    if (!this._context || this.stopped)
      return false;
    return JSON.parse(new vm.Script(
      `globalThis[${JSON.stringify(this._dispatchName)}]("callback:live", ${JSON.stringify(JSON.stringify({ id }))})`,
    ).runInContext(this._context, { timeout: RUN_LIMIT_MS })).live === true;
  }

  // A call into this mod's exports served (lib/together.js): null, or what happened when it ran over its time, which
  // the host charges to the caller (its fault there, not this mod's)
  _realmServe(payload) {
    try {
      new vm.Script(
        `globalThis[${JSON.stringify(this._dispatchName)}]("together:serve", ${JSON.stringify(JSON.stringify(payload))})`,
      ).runInContext(this._context, { timeout: RUN_LIMIT_MS });
      return null;
    } catch (err) {
      return `${RUN_LIMIT_MS} ms: ${err.message}`;
    }
  }

  // A flag by its name's hash: the name of a set flag of that hash, else "#" and the hash's 8 hex digits (a flag set by
  // its hash alone)
  _flagOfHash(hash) {
    for (const name of this._flags.keys())
      if (!name.startsWith("#") && flagHash(name) === hash)
        return name;
    return "#" + hash.toString(16).padStart(8, "0");
  }

  // A flag exists once set, and Link's flags (PLAYER_FLAGS) while he is there, as the game's are in a map
  _flagExists(name) {
    return this._flags.has(name) || (PLAYER_FLAGS.has(name) && this._player !== null);
  }

  _flagValue(name) {
    return this._flags.has(name) ? this._flags.get(name) : this._player[PLAYER_FLAGS.get(name)];
  }

  _flagKind(name) {
    return this._flagKinds.get(name) ?? "int";
  }

  // The frame's taken writes, in the order they were asked for (a later one of the same flag wins), then Link's move
  _applyWrites() {
    const writes = this._pendingWrites;
    this._pendingWrites = [];
    for (const w of writes)
      this._writeFlag(w.name, w.value);
    const to = this._playerMove;
    this._playerMove = null;
    if (to && this._player !== null)
      this._player = { ...this._player, position: to };
  }

  // player.setPosition: checked at the call, made after the frame's update (his controller's step), as in the game; a
  // later call in the frame wins. False outside play or with no Link
  _movePlayer(p) {
    if (!["x", "y", "z"].every((k) => Number.isFinite(p[k]) && Math.abs(p[k]) <= 1e6))
      throw new ApiError("ArgumentError", "longshot/player setPosition(): a position is finite and within 1000000 m of "
        + "the origin on each axis");
    if (this._state.mode !== "play" || this._player === null)
      return false;
    this._playerMove = { x: p.x, y: p.y, z: p.z };
    return true;
  }

  // (a write that passed the checks: the flag, and Link's field when it is one)
  _writeFlag(name, value) {
    if (this._flags.has(name))
      this._flags.set(name, value);
    if (PLAYER_FLAGS.has(name) && this._player !== null)
      this._player = { ...this._player, [PLAYER_FLAGS.get(name)]: value };
  }

  _bridge(op, a, b) {
    try {
      if (op === "call")
        return JSON.stringify({ value: this._call(a, JSON.parse(b)) ?? null });
      if (op === "frame")
        return JSON.stringify({ value: this.frame });
      if (op === "constant") {
        const value = constantValues[a](this);
        const c = CONSTANTS.get(a);
        const err = checkValue(schema, c.type, value, `the constant ${a}`);
        if (err)
          throw new Error(`fake game: ${err}`);
        return JSON.stringify({ value });
      }
      if (op === "enter") {
        const f = FUNCTIONS.get(a);
        this._enter(memberName(a, "()"), f.permission, f.feature, f.contexts);
        return "null";
      }
      if (op === "enterEvent") {
        const e = EVENTS.get(a);
        this._enter(memberName(a, ".on()"), e.permission, e.feature, ["mod"]);
        return "null";
      }
      if (op === "hudHidable")
        return JSON.stringify({ value: this._hudHidable });
      if (op === "behaviourAttached") {   // (the content declarations' scripts: [new actor's game name, component])
        const pairs = [];
        for (const d of this.content?.plan?.decls ?? [])
          if ((d.kind === "item" || d.kind === "actor") && Array.isArray(d.def.scripts)) {
            const name = this.content.names[d.def.id];
            for (const s of d.def.scripts)
              pairs.push([name, s]);
          }
        return JSON.stringify({ value: pairs });
      }
      if (op === "hideHud") {
        this._enter("longshot/ui hideGameHud()", "camera.write", null, ["mod"]);
        if (this._hudHides >= HOLDS_MAX)
          throw new ApiError("LimitError", `longshot/ui hideGameHud(): ${HOLDS_MAX} hides are held at once, all mods `
            + "together: release one first");
        this._hudHides++;
        this.hudHidden = true;
        return "null";
      }
      if (op === "showHud") {
        this._hudHides = Math.max(0, this._hudHides - 1);
        this.hudHidden = this._hudHides > 0;
        return "null";
      }
      if (op === "enterHandleEvent") {
        if (this.stopped)
          throw new ApiError("ContextError", `${memberName(a, ".on()")}: the mod is stopped`);
        return "null";
      }
      if (op === "enterFilter") {
        const x = FILTERS.get(a);
        this._enter(memberName(a, "()"), x.permission, x.feature, ["mod"]);
        return "null";
      }
      if (op === "claim") {
        this._claim(a, b);
        return "null";
      }
      if (op === "unclaim") {
        this._unclaim(a);
        return "null";
      }
      if (op === "subscribe") {
        const live = [...this._subscribers.values()].reduce((sum, n) => sum + n, 0);
        if (live >= SUBSCRIPTIONS)
          throw new ApiError("LimitError", `${memberName(a, ".on()")}: a mod may have ${SUBSCRIPTIONS} subscriptions at once`);
        let kept = null;
        if (a === "game.flagChanged") {   // (a flag named ":id" kept as its game name: host/modapi/game_events.c)
          kept = { ...JSON.parse(b) };
          kept.flag = this._watchFlag(kept.flag);
        }
        this._subscribers.set(a, (this._subscribers.get(a) ?? 0) + 1);
        return JSON.stringify({ value: kept });
      }
      if (op === "unsubscribe") {
        this._subscribers.set(a, Math.max(0, (this._subscribers.get(a) ?? 0) - 1));
        if (a === "game.flagChanged")
          this._unwatchFlag(JSON.parse(b).flag);
        return "null";
      }
      if (op === "uiCommit") {
        if (this.stopped)
          return JSON.stringify({ value: false });
        const why = this.ui.apply(a);
        if (why)   // (refused whole: a fault, as in the game; the reconciler is told false and sends its trees again)
          this._fault("longshot/ui commit", { name: "Refused", message: why, stack: "" });
        return JSON.stringify({ value: !why });
      }
      if (op === "uiProject") {   // (longshot/ui project(): host/modapi/ui.c js_project, null without state.read)
        const p = JSON.parse(a);
        const r = this.granted.has("state.read") && !this.stopped ? this.camera.project(p) : null;
        return JSON.stringify({ value: r ? { x: r.x, y: r.y, visible: r.onScreen, behind: !r.inFront, depth: r.depth } : null });
      }
      if (op === "uiSettingSpec") {   // (<SettingRow>'s: the game's script::natives setting_spec_json, as JSON text)
        const s = this._settingDecl.get(a);
        const spec = s ? { id: s.id, type: s.type, label: s.label, help: s.help ?? null, options: s.options ?? null,
          min: s.min ?? null, max: s.max ?? null, step: s.type === "slider" || s.type === "number" ? s.step : null,
          unit: s.unit ?? null, maxLength: s.maxLength ?? null, secret: s.secret === true, restart: s.restart === true } : null;
        return JSON.stringify({ value: JSON.stringify(spec) });
      }
      if (op === "uiRequestFlush") {
        this._uiFlush = true;
        return "null";
      }
      if (op === "callbackAdd") {   // (a callback argument kept: it counts among the mod's subscriptions, as in the game)
        const live = [...this._subscribers.values()].reduce((sum, n) => sum + n, 0) + this._callbackCount;
        if (live >= SUBSCRIPTIONS)
          throw new ApiError("LimitError", `a mod may have ${SUBSCRIPTIONS} subscriptions and callbacks at once`);
        this._callbackCount += 1;
        return "null";
      }
      if (op === "callbackOff") {   // (its Subscription's off(), or the call is over: a timer of it never fires)
        const id = Number(a);
        for (const t of this._timers)
          if (t.cb === id && t.live)
            t.live = false;
        this._callbackCount = Math.max(0, this._callbackCount - 1);
        return "null";
      }
      if (op === "fault") {
        this._fault(a, JSON.parse(b));
        return "null";
      }
      if (this.stopped && op !== "modsReturn")
        throw new ApiError("ContextError", `${op}: the mod is stopped`);
      return JSON.stringify({ value: this._t.bridge(this, op, a, b) ?? null });
    } catch (err) {
      if (err instanceof ApiError)
        return JSON.stringify({ error: { name: err.name, message: err.message, fields: err.fields } });
      // (the fake's own checks of what it returns: in the game this is HostError, a Longshot bug)
      return JSON.stringify({ error: { name: "HostError", message: `fake game: ${err.stack}` } });
    }
  }

  // ---- the game's moments (host/game/watch.c, host/modapi/game_events.c) ----

  // The frame's map loads, from the state the test set, as the game's poll sees the load flag and the map: a load
  // begins (mode "loading"), it ends (the mode is no longer "loading"), or the map changed with no load seen (both)
  _mapPoll() {
    const s = this._state;
    const now = { loading: s.mode === "loading", map: s.map, from: null };
    const was = this._mapWas;
    const out = { loading: [], loaded: [] };
    if (was) {
      const left = was.loading ? was.from : (was.title ? null : was.map);
      if (now.loading && !was.loading) {
        now.from = left;
        out.loading.push({ frame: this.frame, from: left });
      } else if (now.loading) {
        now.from = was.from;
      } else if (was.loading) {
        if (now.map !== null)
          out.loaded.push({ frame: this.frame, map: now.map, from: was.from });
      } else if (now.map !== null && now.map !== was.map) {
        out.loading.push({ frame: this.frame, from: left });
        out.loaded.push({ frame: this.frame, map: now.map, from: left });
      }
    }
    now.title = s.mode === "title";
    this._mapWas = now;
    this._mapNow = out;
  }

  // A flag a flagChanged listener names: checked as the host checks it at on() (its name's length, the flag in the
  // build's list, the watched flags of all mods together), and watched from the next frame
  _watchFlag(given) {
    const what = memberName("game.flagChanged", ".on()");
    if (given.length < 1 || Buffer.byteLength(given) > FLAG_NAME)
      throw new ApiError("ArgumentError", `${what}: a flag's name is 1 to ${FLAG_NAME} bytes`);
    const name = this._flagName(given);
    if (name === null)
      throw new ApiError("UnknownNameError", `${what}: no flag named ${JSON.stringify(given)} (":id" names one of your `
        + "mod's content flags, \"<mod>:id\" another mod's)", { list: "flags", value: given });
    if (!this._flags.has(name))
      throw new ApiError("UnknownNameError", `${what}: no flag named ${JSON.stringify(name)} in this game build`,
        { list: "flags", value: name });
    const all = new Set((this._world ?? this)._gameMods().flatMap((m) => [...m._flagWatch.keys()]));
    if (!all.has(name) && all.size >= WATCHED_FLAGS)
      throw new ApiError("LimitError", `${what}: ${WATCHED_FLAGS} flags are watched already, all mods together`);
    this._flagWatch.set(name, (this._flagWatch.get(name) ?? 0) + 1);
    return name;
  }

  _unwatchFlag(name) {
    const n = (this._flagWatch.get(name) ?? 0) - 1;
    if (n > 0)
      this._flagWatch.set(name, n);
    else
      this._flagWatch.delete(name);
  }

  // The watched flags that changed since their last read (the first read of one tells nothing), one payload each
  // game.paused's events this frame (host/modapi/game_events.c pause_poll): the game's pause and every mod's, compared with
  // the last frame's poll; a frame with no poll before it (nothing listened) is a baseline, telling nothing. Polled once a
  // frame for every mod, at the end of the frame (order 23: a pause taken in update is seen in the same frame)
  _pausedEvents() {
    const p = this._pausePoll;
    if (p && p.frame === this.frame)
      return p.events;
    const now = { frame: this.frame, game: this._gamePaused, mod: this._gameMods().some((m) => m.paused && !m.stopped),
      events: [] };
    if (p && p.frame === this.frame - 1 && (p.game !== now.game || p.mod !== now.mod))
      now.events.push({ frame: this.frame, paused: now.game || now.mod, game: now.game, mod: now.mod });
    this._pausePoll = now;
    return now.events;
  }

  _flagChanges() {
    const out = [];
    for (const name of [...this._flagLast.keys()])
      if (!this._flagWatch.has(name))
        this._flagLast.delete(name);   // (no longer watched: named again, it starts from its next read)
    for (const name of this._flagWatch.keys()) {
      if (!this._flags.has(name))
        continue;
      const value = this._flags.get(name);
      if (this._flagLast.has(name) && this._flagLast.get(name) !== value)
        out.push({ frame: this.frame, flag: name, value, previous: this._flagLast.get(name) });
      this._flagLast.set(name, value);
    }
    return out;
  }

  // The texts the game shows this frame through game.textShown's filters: each mod's in load order, the draft as the
  // one before left it; a cancel shows nothing and runs no later mod's
  _showTexts(mods) {
    for (const { text, file, label } of this._textsQueued.splice(0)) {
      let draft = { frame: this.frame, file, label, text };
      let cancelled = false;
      for (const m of mods) {
        if (cancelled || m.stopped || !m._hasFilters("game.textShown"))
          continue;
        const out = m._runFilter("game.textShown", draft);
        if (out === null)
          cancelled = true;
        else
          draft = { frame: this.frame, file, label, text: out.text };
      }
      this.texts.push({ frame: this.frame, file, label, text, shown: cancelled ? "" : draft.text });
    }
  }

  // ---- claims, pause, and what lib/fake-input.js asks of the realm ----

  // A claim taken for this mod (another's: ClaimError naming it); taken twice by this mod, counted
  _claim(claim, where) {
    const holder = this.claims[claim];
    if (holder && holder !== this.manifest.id)
      throw new ApiError("ClaimError", `${where}: the claim "${claim}" is ${holder}'s`, { claim, holder });
    this._claimCounts = this._claimCounts ?? new Map();
    this._claimCounts.set(claim, (this._claimCounts.get(claim) ?? 0) + 1);
    this.claims[claim] = this.manifest.id;
  }

  _unclaim(claim) {
    const n = (this._claimCounts?.get(claim) ?? 0) - 1;
    this._claimCounts?.set(claim, Math.max(0, n));
    if (n <= 0 && this.claims[claim] === this.manifest.id)
      delete this.claims[claim];
  }

  _pause() {
    // (as host/modapi/camera.c: in play or paused, and at most HOLDS_MAX at once)
    const mode = this._state.mode;
    if (mode !== "play" && mode !== "paused")
      throw new ApiError("ContextError", `longshot/game pause(): the game is held still in play (or while paused), not ${
        mode === "loading" ? "while a map loads" : mode === "movie" ? "in a movie" : "on the title screen"}`);
    if (this._pauses.size >= HOLDS_MAX)
      throw new ApiError("LimitError", `longshot/game pause(): ${HOLDS_MAX} pauses are held at once, all mods together: `
        + "release one first");
    const id = (this._nextPause = (this._nextPause ?? 0) + 1);
    this._pauses.add(id);
    this.paused = true;
    return id;
  }

  _unpause(id) {
    this._pauses.delete(id);
    this.paused = this._pauses.size > 0;
  }

  // A handle's event to its listeners in the realm (host/modapi/bindings.c lsapi_host_fire_handle)
  _fireHandle(path, id, payload) {
    const e = HANDLE_EVENTS.get(path);
    const err = checkValue(schema, { kind: "record", name: e.payload }, payload, `${path}'s payload`);
    if (err)
      throw new Error(`fake game: ${err}`);
    this._realmCall(`${path}#${id}`, payload, `${HANDLES.get(path.split(".")[0]).name}.${e.name} listener`);
  }

  _hasFilters(path) {
    return (this._subscribers.get(path) ?? 0) > 0 && this.granted.has(FILTERS.get(path).permission)
      && this.hasFeature(path);
  }

  // A filter's chain on a draft: what the last filter left, or null when one cancelled
  _runFilter(path, draft) {
    const x = FILTERS.get(path);
    let out;
    try {
      out = JSON.parse(new vm.Script(
        `globalThis[${JSON.stringify(this._dispatchName)}](${JSON.stringify("filter:" + path)}, ${JSON.stringify(
          JSON.stringify({ draft, readonly: x.readonly, record: x.draft }))})`,
      ).runInContext(this._context, { timeout: RUN_LIMIT_MS }));
    } catch (err) {
      out = { faults: [{ name: "Timeout", message: `${path}'s filters ran over ${RUN_LIMIT_MS} ms (${err.message})`,
        stack: "" }], draft, cancelled: false };
    }
    for (const fault of out.faults)
      this._fault(`${memberName(path, "")} filter`, fault);
    return out.cancelled ? null : out.draft;
  }

  _enter(what, permission, feature, contexts) {
    if (this.stopped)
      throw new ApiError("ContextError", `${what}: the mod is stopped`);
    if (!contexts.includes("mod"))
      throw new ApiError("ContextError", `${what} cannot be called from the mod's own script`);
    if (permission !== "none" && !this.granted.has(permission))
      throw new ApiError("PermissionError",
        `${what} needs the permission "${permission}": add it to mod.json's "permissions"`, { permission });
    if (feature && !this.hasFeature(feature))
      throw new ApiError("NotAvailableError", `${what}: this game build has no "${feature}" (has() says false)`,
        { feature });
  }

  _call(fnPath, args) {
    const f = FUNCTIONS.get(fnPath);
    this._enter(memberName(fnPath, "()"), f.permission, f.feature, f.contexts);
    if (f.async) {   // (the service settles its Promise later: lib/prelude.js makes it, the next frame delivers it)
      const id = ++this._promiseSerial;
      const promise = {
        id,
        resolve: (v) => {
          const err = checkValue(schema, f.returns, v, `${memberName(fnPath, "()")}'s result`);
          if (err)
            throw new Error(`fake game: ${err}`);
          this._settled.push({ id, value: v });
        },
        reject: (name, message, fields = {}) => this._settled.push({ id, error: { name, message, fields } }),
      };
      services[fnPath](this, ...args, promise);
      return id;
    }
    // (a bytes argument crosses as { $bytes: [...] }: lib/prelude.js; the fake gets a Uint8Array)
    args = args.map((a, i) => f.params[i] && f.params[i].type.kind === "bytes" && a && Array.isArray(a.$bytes)
      ? Uint8Array.from(a.$bytes) : a);
    let value = services[fnPath](this, ...args);
    if (f.subscribes)
      return undefined;
    if (!f.returns)   // (no result: null, as the game's adapter gives it, host/modapi/bindings.c from_value)
      return null;
    value = this._withoutMissing(f.returns, value);
    const err = checkValue(schema, f.returns, value, `${memberName(fnPath, "()")}'s result`);
    if (err)
      throw new Error(`fake game: ${err}`);
    if (f.returns.kind === "bytes")   // (a fresh copy, which the prelude makes a frozen ArrayBuffer of the mod's)
      return { $bytes: Array.from(value) };
    return value;
  }

  // A field whose feature this build lacks reads null, never a made-up 0 (types.toml's records).
  _withoutMissing(type, value) {
    const t = type.kind === "optional" ? type.of : type;
    if (t.kind !== "record" || value === null || value === undefined)
      return value;
    const out = { ...value };
    for (const f of RECORDS.get(t.name).fields) {
      if (f.feature && !this.hasFeature(f.feature))
        out[f.name] = null;
      else
        out[f.name] = this._withoutMissing(f.type, out[f.name]);
    }
    return out;
  }

  // ---- rules (host/modapi/rules.c) ----

  _ruleAdd(side, rule) {
    const what = memberName({ taken: "rules.damageTaken.add", dealt: "rules.damageDealt.add",
      spawn: "rules.actorLife.add" }[side], "()");
    checkRule(what, rule);
    if (side === "spawn") {
      for (const k of ["min", "max"])
        if (rule[k] !== undefined && rule[k] < 1)
          throw new ApiError("ArgumentError", `${what}: an actor-life rule's ${k} is 1 to 1000, not ${rule[k]}`);
      const w = rule.where ?? {};
      if (w.map !== undefined && !/^[A-Za-z0-9_]{1,63}$/.test(w.map))
        throw new ApiError("ArgumentError", `${what}: an actor-life rule's where.map is a map's name (as state().map gives it)`);
      if (w.placement !== undefined && !placementId(String(w.placement)))
        throw new ApiError("ArgumentError",
          `${what}: an actor-life rule's where.placement is a placement's id (16 hex digits, not all 0)`);
    }
    if (this._rules.length >= RULES_PER_MOD)
      throw new ApiError("LimitError", `${what}: a mod may have ${RULES_PER_MOD} rules at once (remove one first)`);
    let slot = 0;
    while (this._rules.some((r) => r.id === slot + 1))
      slot++;
    this._ruleUses[slot] = (this._ruleUses[slot] ?? 0) + 1;
    const r = { id: slot + 1, generation: this._ruleUses[slot], side, rule: structuredClone(rule) };
    this._rules.push(r);
    this._rulesDirty = true;
    return { $handle: "Rule", id: r.id, generation: r.generation };
  }

  _ruleRemove(handle) {
    if (handle.id > BOTTLE_HANDLES)
      return this._bottleRemove(handle);
    if (handle.id > SCALE_HANDLES)
      return this._scaleRemove(handle);
    if (handle.id > PRICE_HANDLES)
      return this._priceRemove(handle);
    if (handle.id > SKIP_HANDLES)
      return this._skipRemove(handle);
    if (handle.id > REWARD_HANDLES)
      return this._rewardRemove(handle);
    const i = this._rules.findIndex((r) => r.id === handle.id && r.generation === handle.generation);
    if (i < 0)
      return false;
    this._rules.splice(i, 1);
    this._rulesDirty = true;
    return true;
  }

  // (once a frame, after update and the writes, when something changed: the table in the order the rules were added)
  _publishRules() {
    if (!this._rulesDirty)
      return;
    this._rulesDirty = false;
    this._rulesTable = this.stopped ? [] : this._rules.map((r) => ({ side: r.side, rule: structuredClone(r.rule) }));
    this.rulesPublished++;
  }

  // The mod's UI host (lib/fake-ui.js), its World roots placed through the camera (lib/fake-input.js FakeCamera.project)
  // and the actors' list, as host/modapi/ui.c world_resolve places them
  _newUi() {
    const ui = new FakeUi(this.manifest.id, (p) => this.granted.has(p), { modDir: this.modDir });
    ui._captured = (src) => capturedImage(this, src);
    ui._world = {
      project: (p) => this.camera.project(p),
      gameHudShown: () => this._gameHudShown,
      actorPosition: (id, generation) => {
        const a = this._actorList.find((x) => x.id === id && x.generation === generation);
        return a && a.position ? { ...a.position } : null;
      },
    };
    return ui;
  }

  // ---- rewards (host/modapi/rules.c over host/game/rewards.c) ----

  _rewardAdd(rule) {
    const what = memberName("rules.rewards.add", "()");
    const id = checkReward(what, rule);
    if (this._rewards.length >= REWARDS_PER_MOD)
      throw new ApiError("LimitError", `${what}: a mod may have ${REWARDS_PER_MOD} rewards at once (remove one first)`);
    if (!this._rewards.length)
      this._claim("items.rewards", what);
    let slot = 0;
    while (this._rewards.some((r) => r.id === REWARD_HANDLES + slot + 1))
      slot++;
    this._rewardUses[slot] = (this._rewardUses[slot] ?? 0) + 1;
    const r = { id: REWARD_HANDLES + slot + 1, generation: this._rewardUses[slot], place: id, item: rule.give.item };
    this._rewards.push(r);
    this._rewardsDirty = true;
    return { $handle: "Rule", id: r.id, generation: r.generation };
  }

  _rewardRemove(handle) {
    const i = this._rewards.findIndex((r) => r.id === handle.id && r.generation === handle.generation);
    if (i < 0)
      return false;
    this._rewards.splice(i, 1);
    this._rewardsDirty = true;
    if (!this._rewards.length)
      this._unclaim("items.rewards");
    return true;
  }

  // (once a frame, after update and the writes, when something changed: a later reward for the same place wins)
  _publishRewards() {
    if (!this._rewardsDirty)
      return;
    this._rewardsDirty = false;
    this._rewardsTable = new Map(this.stopped ? [] : this._rewards.filter((r) => typeof r.place === "string")
      .map((r) => [r.place, r.item]));
    this._giftsTable = this.stopped ? [] : this._rewards.filter((r) => typeof r.place !== "string")
      .map((r) => ({ ...r.place, item: r.item }));
  }

  // ---- what bottles are filled with (host/modapi/rules.c over host/game/rewards.c) ----

  _bottleAdd(rule) {
    const what = memberName("rules.bottles.add", "()");
    const name = /^[A-Za-z0-9_]{1,63}$/;
    if (rule?.where?.gives === undefined || rule?.give?.item === undefined)
      throw new ApiError("ArgumentError", `${what}: a bottle rule is { where: { gives }, give: { item } }`);
    if (!name.test(rule.where.gives) || !name.test(rule.give.item))
      throw new ApiError("ArgumentError",
        `${what}: a bottle rule's where.gives and give.item are contents by their names (as Item_Bottle_Milk)`);
    if (this._bottles.length >= BOTTLES_PER_MOD)
      throw new ApiError("LimitError", `${what}: a mod may have ${BOTTLES_PER_MOD} bottle rules at once (remove one first)`);
    let slot = 0;
    while (this._bottles.some((r) => r.id === BOTTLE_HANDLES + slot + 1))
      slot++;
    this._bottleUses[slot] = (this._bottleUses[slot] ?? 0) + 1;
    const r = { id: BOTTLE_HANDLES + slot + 1, generation: this._bottleUses[slot], gives: rule.where.gives, item: rule.give.item };
    this._bottles.push(r);
    this._bottlesDirty = true;
    return { $handle: "Rule", id: r.id, generation: r.generation };
  }

  _bottleRemove(handle) {
    const i = this._bottles.findIndex((r) => r.id === handle.id && r.generation === handle.generation);
    if (i < 0)
      return false;
    this._bottles.splice(i, 1);
    this._bottlesDirty = true;
    return true;
  }

  _publishBottles() {
    if (!this._bottlesDirty)
      return;
    this._bottlesDirty = false;
    this._bottlesTable = this.stopped ? [] : this._bottles.map((r) => ({ gives: r.gives, item: r.item }));
  }

  // ---- the scale rules (host/modapi/rules.c over host/game/rules.c) ----

  _scaleAdd(kind, rule) {
    const what = memberName(`rules.${kind}.add`, "()");
    const bad = (message) => {
      throw new ApiError("ArgumentError", `${what}: ${message}`);
    };
    if (rule?.scale === undefined)
      bad(kind === "rupees" ? "a rupee rule is { scale, where?: { reason? } }" : `a ${kind.slice(0, -1)} rule is { scale }`);
    const limit = kind === "rupees" ? 10 : 100;
    if (!(rule.scale >= 0 && rule.scale <= limit))
      bad(`a rule's scale is 0 to ${limit}, not ${rule.scale}`);
    const reason = rule.where?.reason;
    if (reason === "learned" || reason === "unknown")
      bad("a rupee rule's where.reason is a reason the pouch's add gives (not learned or unknown)");
    if (this._scales.length >= SCALES_PER_MOD)
      throw new ApiError("LimitError", `${what}: a mod may have ${SCALES_PER_MOD} heal, fall and rupee rules at once (remove one first)`);
    let slot = 0;
    while (this._scales.some((r) => r.id === SCALE_HANDLES + slot + 1))
      slot++;
    this._scaleUses[slot] = (this._scaleUses[slot] ?? 0) + 1;
    const r = { id: SCALE_HANDLES + slot + 1, generation: this._scaleUses[slot], kind, rule: structuredClone(rule) };
    this._scales.push(r);
    this._scalesDirty = true;
    return { $handle: "Rule", id: r.id, generation: r.generation };
  }

  _scaleRemove(handle) {
    const i = this._scales.findIndex((r) => r.id === handle.id && r.generation === handle.generation);
    if (i < 0)
      return false;
    this._scales.splice(i, 1);
    this._scalesDirty = true;
    return true;
  }

  _publishScales() {
    if (!this._scalesDirty)
      return;
    this._scalesDirty = false;
    this._scalesTable = { heals: [], falls: [], rupees: [] };
    if (!this.stopped)
      for (const r of this._scales)
        this._scalesTable[r.kind].push(structuredClone(r.rule));
  }

  // ---- prices (host/modapi/rules.c over host/game/rewards.c) ----

  _priceAdd(rule) {
    const what = memberName("rules.prices.add", "()");
    const where = checkPrice(what, rule);
    if (this._prices.length >= PRICES_PER_MOD)
      throw new ApiError("LimitError", `${what}: a mod may have ${PRICES_PER_MOD} prices at once (remove one first)`);
    if (!this._prices.length)
      this._claim("items.prices", what);
    let slot = 0;
    while (this._prices.some((r) => r.id === PRICE_HANDLES + slot + 1))
      slot++;
    this._priceUses[slot] = (this._priceUses[slot] ?? 0) + 1;
    const r = { id: PRICE_HANDLES + slot + 1, generation: this._priceUses[slot], where, price: rule.price };
    this._prices.push(r);
    this._pricesDirty = true;
    return { $handle: "Rule", id: r.id, generation: r.generation };
  }

  _priceRemove(handle) {
    const i = this._prices.findIndex((r) => r.id === handle.id && r.generation === handle.generation);
    if (i < 0)
      return false;
    this._prices.splice(i, 1);
    this._pricesDirty = true;
    if (!this._prices.length)
      this._unclaim("items.prices");
    return true;
  }

  _publishPrices() {
    if (!this._pricesDirty)
      return;
    this._pricesDirty = false;
    this._pricesTable = this.stopped ? [] : this._prices.map((r) => ({ ...r.where, price: r.price }));
  }

  _skipAdd(rule) {
    const what = memberName("rules.skips.add", "()");
    const e = rule?.event;
    if (typeof e !== "string" || !/^[A-Za-z0-9_]{1,79}$/.test(e))
      throw new ApiError("ArgumentError", `${what}: a skip is { event }: the event's name, 1 to 79 letters, digits and _`);
    if (this._skips.length >= SKIPS_PER_MOD)
      throw new ApiError("LimitError", `${what}: a mod may skip ${SKIPS_PER_MOD} events at once (remove one first)`);
    let slot = 0;
    while (this._skips.some((r) => r.id === SKIP_HANDLES + slot + 1))
      slot++;
    this._skipUses[slot] = (this._skipUses[slot] ?? 0) + 1;
    const r = { id: SKIP_HANDLES + slot + 1, generation: this._skipUses[slot], event: e };
    this._skips.push(r);
    this._skipsDirty = true;
    return { $handle: "Rule", id: r.id, generation: r.generation };
  }

  _skipRemove(handle) {
    const i = this._skips.findIndex((r) => r.id === handle.id && r.generation === handle.generation);
    if (i < 0)
      return false;
    this._skips.splice(i, 1);
    this._skipsDirty = true;
    return true;
  }

  _publishSkips() {
    if (!this._skipsDirty)
      return;
    this._skipsDirty = false;
    this._skipsTable = new Set(this.stopped ? [] : this._skips.map((r) => r.event));
  }

  /** The events skipped now (the names the game was last given), sorted. */
  get skips() {
    return [...this._skipsTable].sort();
  }

  /**
   * A sequence asks for a one-shot event: "skipped" when a skip the game was given names it (its timelines left
   * unstarted, its script told it was skipped: host/game/skips.c), else "played". Kept in eventsSkipped.
   */
  requestEvent(name) {
    const skipped = this._skipsTable.has(name);
    if (skipped)
      this.eventsSkipped.push(name);
    return skipped ? "skipped" : "played";
  }

  // ---- writes to actors (host/modapi/actors.c over host/game/actors.c: made at the actor's next update) ----

  _actorWrite(handle, field, value) {
    const what = memberName({ life: "actors.setLife", position: "actors.setPosition", rotation: "actors.setRotation",
      velocity: "actors.setVelocity", visible: "actors.setVisible", damage: "actors.damage" }[field], "()");
    const a = this._actorList.find((x) => x.id === handle.id && x.generation === handle.generation);
    const axes = (v, limit) => ["x", "y", "z"].every((k) => Number.isFinite(v[k]) && Math.abs(v[k]) <= limit);
    if (field === "damage" && (!Number.isSafeInteger(value) || value < 1 || value > 65535))
      throw new ApiError("ArgumentError", `${what}: damage is 1 to 65535 quarter hearts`);
    if (field === "life") {
      if (a && a.maxLife !== null && (!Number.isSafeInteger(value) || value < 1 || value > a.maxLife))
        throw new ApiError("ArgumentError", `${what}: an actor's life is 1 to its maxLife (${a.maxLife}), not ${value} `
          + "(0 is not set: a defeat is the game's)");
    } else if (field === "position" && !axes(value, 1e6))
      throw new ApiError("ArgumentError", `${what}: a position is finite and within 1000000 m of the origin on each axis`);
    else if (field === "velocity" && !axes(value, 100))
      throw new ApiError("ArgumentError", `${what}: a velocity is finite and within 100 m/s on each axis`);
    else if (field === "rotation" && !["yaw", "pitch", "roll"].every((k) => Number.isFinite(value[k])
      && Math.abs(value[k]) <= 3600))
      throw new ApiError("ArgumentError", `${what}: a rotation's angles are finite and within 3600 degrees`);
    if (!a || this._state.mode !== "play")
      return false;
    const placed = this._actorsPlaced.get(a.key);
    if (!placed)
      return false;
    if ((field === "life" || field === "damage") && (a.life === null || a.maxLife === null || a.maxLife < 1 || a.life < 1
      || !this.hasFeature("actors.died") || a.type === "Player"))
      return false;
    // (a controller, or a physics object's rigid body: its transform is set whole, with what this poll read)
    const body = placed.body === true && placed.movable === false;
    const whole = placed.position !== null && placed.rotation !== null;
    if ((field === "position" || field === "rotation") && placed.movable === false && !(body && whole))
      return false;
    if (field === "velocity" && placed.movable === false && !body)
      return false;
    if (field === "visible" && (placed.visible === null || placed.visible === undefined))
      return false;
    let w = field === "damage" ? null : this._actorWrites.find((x) => x.key === a.key && x.damage === undefined);
    if (!w) {
      if (this._actorWrites.length >= ACTOR_WRITES_PER_MOD)
        throw new ApiError("LimitError", `${what}: a mod may write to ${ACTOR_WRITES_PER_MOD} actors a frame, and the mods `
          + "together to 128");
      w = { key: a.key };
      this._actorWrites.push(w);
    }
    w[field] = field === "position" || field === "velocity" ? { x: value.x, y: value.y, z: value.z }
      : field === "rotation" ? normalRotation(value) : value;
    return true;
  }

  // (after the frame's writes: each actor still there takes its write at its next update, seen by the next frame's poll)
  _applyActorWrites() {
    const writes = this._actorWrites;
    this._actorWrites = [];
    if (this.stopped || !this.granted.has("actors.write"))
      return;
    for (const w of writes) {
      const placed = this._actorsPlaced.get(w.key);
      if (!placed)
        continue;   // (gone before its update: dropped)
      if (w.damage !== undefined) {
        if (placed.life === null || placed.life <= 0) continue;
        this.damage({ target: w.key, hit: w.damage, sourceKind: "player" });
      }
      if (w.life !== undefined && placed.maxLife !== null)
        placed.life = Math.min(w.life, placed.maxLife);
      if (w.position !== undefined)
        placed.position = { ...w.position };
      if (w.rotation !== undefined)
        placed.rotation = { ...w.rotation };
      if (w.velocity !== undefined)
        placed.velocity = { ...w.velocity };
      if (w.visible !== undefined)
        placed.visible = w.visible;
      this._actorWritesMade.push(structuredClone(w));
    }
  }

  // ---- actors (host/modapi/actors.c over host/game/actors.c's poll) ----

  _actorsPoll() {
    this._actorEvents = { removed: [], spawned: [], died: [], lifted: [], thrown: [], dropped: [], damaged: [] };
    const hits = this._hitsQueued;
    this._hitsQueued = [];
    this._spawnsMade();   // (what the game made since the last frame, put in the map before the poll: host/game/spawn.c)
    const watch = (this.granted.has("actors.read") || this._spawns.some((x) => x.state === "made" && x.key === null))
      && this.hasFeature("actors") && !this.stopped;
    if (watch !== this.actorsWatched) {
      this.actorsWatched = watch;
      if (!watch)
        this._actorList = [];   // (off: the list emptied; on again, every actor there spawns again)
    }
    if (!watch)
      return;
    const ev = (a) => ({ actor: { $handle: "Actor", id: a.id, generation: a.generation }, key: `${a.id}.${a.generation}`,
      type: a.type, file: a.file, frame: this.frame });
    // (as host/game/actors.c reads it: an actor with no life parameters' name has its file's as its type)
    const typed = (a) => {
      a.file = a.file ?? "";
      if (!a.type)
        a.type = a.file;
      return a;
    };
    for (const a of [...this._actorList])
      if (!this._actorsPlaced.has(a.key)) {
        this._actorList.splice(this._actorList.indexOf(a), 1);
        this._actorEvents.removed.push(ev(a));
      }
    for (const [key, placed] of this._actorsPlaced) {
      if (this._actorList.some((a) => a.key === key))
        continue;
      let slot = 0;
      while (this._actorList.some((a) => a.id === slot + 1))
        slot++;
      this._actorUses[slot] = (this._actorUses[slot] ?? 0) + 1;
      const a = typed({ key, id: slot + 1, generation: this._actorUses[slot], ...structuredClone(placed) });
      a.dead = a.life === 0;
      this._actorList.push(a);
      this._actorEvents.spawned.push(ev(a));
    }
    const life = this.hasFeature("actors.died");
    for (const a of this._actorList) {
      const from = a.lift;
      typed(Object.assign(a, structuredClone(this._actorsPlaced.get(a.key))));
      // (the liftable's change since the last poll, as host/game/actors.c's note_lift: lifted, thrown, dropped)
      if (from !== null && from !== undefined && a.lift !== null) {
        const bound = (x) => ["lifting", "carried", "puttingDown", "puttingAway"].includes(x);
        // (its lifter: the actor its liftable's link names, as the list has it; null for one the list lacks)
        const lev = (extra) => ({ ...ev(a), lift: a.lift, velocity: null, how: null,
          lifter: this._actorHandleOf(a.lifter), position: a.position ? { ...a.position } : null, ...extra });
        if (!bound(from) && bound(a.lift))
          this._actorEvents.lifted.push(lev({}));
        else if (a.lift === "thrown" && from !== "thrown")
          this._actorEvents.thrown.push(lev({ velocity: a.thrownVelocity ? { ...a.thrownVelocity } : null }));
        else if (bound(from) && !bound(a.lift))
          this._actorEvents.dropped.push(lev({ how: a.lift === "fell" ? "fell" : "put" }));
      }
      if (!life || a.life === null)
        continue;
      if (a.life > 0)
        a.dead = false;
      else if (!a.dead) {
        a.dead = true;
        this._actorEvents.died.push(ev(a));
      }
    }
    if (life)
      for (const h of hits) {
        const a = this._actorList.find((x) => x.key === h.key);
        if (!a)
          continue;
        // (who hit and who threw it: named as the list has them, null each where it lacks the actor)
        const src = h.source === null ? null : this._actorList.find((x) => x.key === h.source) ?? null;
        const own = h.owner === null ? null : this._actorList.find((x) => x.key === h.owner) ?? null;
        this._actorEvents.damaged.push({ ...ev(a), amount: h.amount, life: h.life, sourceKind: h.sourceKind,
          sourceKey: src ? ev(src).key : null, sourceType: src ? src.type : null,
          ownerKey: own ? ev(own).key : null, ownerType: own ? own.type : null });
      }
    this._spawnsListed();
    this._attachPolled();
  }

  // ---- spawning (host/modapi/spawn.c over host/game/spawn.c: asked at the call, made and taken at Link's update) ----

  _spawn(a, promise) {
    const what = "longshot/actors spawn()";
    const p = a.position;
    if (a.type === undefined || p === undefined || p.x === undefined || p.y === undefined || p.z === undefined)
      throw new ApiError("ArgumentError", `${what}: an actor to spawn is { type, position: { x, y, z }, rotation? }: type and `
        + "position given");
    const type = this._contentName(a.type);
    if (typeof type !== "string" || !/^[A-Za-z0-9_]{1,63}$/.test(type))
      throw new ApiError("ArgumentError", `${what}: an actor's type is 1 to 63 letters, digits and _ (the game's own name `
        + "of its actor file, as Obj_Pot_Middle), or :id for the mod's own");
    if (!["x", "y", "z"].every((k) => Number.isFinite(p[k]) && Math.abs(p[k]) <= 1e6))
      throw new ApiError("ArgumentError", `${what}: a position is finite and within 1000000 m of the origin on each axis`);
    const r = { yaw: a.rotation?.yaw ?? 0, pitch: a.rotation?.pitch ?? 0, roll: a.rotation?.roll ?? 0 };
    if (!["yaw", "pitch", "roll"].every((k) => Number.isFinite(r[k]) && Math.abs(r[k]) <= 3600))
      throw new ApiError("ArgumentError", `${what}: a rotation's angles are finite and within 3600 degrees`);
    if (this._spawns.length >= SPAWN_PER_MOD)
      throw new ApiError("LimitError", `${what}: a mod has at most ${SPAWN_PER_MOD} actors spawned or waiting at once `
        + "(remove one first)");
    const recent = this._spawnAsked.filter((f) => this.frame - f < 60);
    if (recent.length >= SPAWN_RATE)
      throw new ApiError("LimitError", `${what}: a mod asks for at most ${SPAWN_RATE} actors in 60 frames`);
    if (this.coopRoom)   // (spawn_route: the one place co-op's shared world hooks in, #68)
      throw new ApiError("NotAvailableError", `${what}: in a co-op room, spawning becomes a shared-world event when co-op `
        + "lands (#68): not available yet", { feature: "actors.spawn" });
    this._spawnAsked = [...recent, this.frame];
    if (!["play", "paused", "movie"].includes(this._state.mode))
      return promise.resolve(null);   // (outside play: nothing asked)
    this._spawns.push({ n: ++this._spawnSerial, testKey: `spawn:${this._spawnSerial}`, type,
      position: { x: p.x, y: p.y, z: p.z }, rotation: normalRotation(r), promise, key: null, state: "asked",
      frame: this.frame });
    return undefined;
  }

  _spawnRemove(key) {
    const s = this._spawns.find((x) => x.key === key && x.state === "made");
    if (!s)
      return false;
    s.state = "removing";
    return true;
  }

  // actors.despawn (host/modapi/spawn.c, actors.remove): checked at the call (Link ArgumentError; in play, listed, not held
  // by the game), made at Link's next update in play: the actor taken out of the map, the list's removed at the poll
  _despawn(handle, o = {}) {
    const what = "longshot/actors despawn()";
    const a = this._actorList.find((x) => x.id === handle.id && x.generation === handle.generation);
    if (a && a.type === "Player")
      throw new ApiError("ArgumentError", `${what}: Link is never despawned: he is the game's`);
    if (this.coopRoom)
      throw new ApiError("NotAvailableError", `${what}: in a co-op room, taking an actor away becomes a shared-world event `
        + "when co-op lands (#68): not available yet", { feature: "actors.despawn" });
    if (!a || this._state.mode !== "play" || !this._actorsPlaced.has(a.key))
      return false;
    const placed = this._actorsPlaced.get(a.key);
    if (this._attachHeld.has(a.key) || ["lifting", "carried", "puttingDown", "puttingAway"].includes(placed.lift))
      return false;
    if (this._despawns.some((d) => d.key === a.key))
      return true;   // (asked already: the first ask's fade and respawn stand)
    if (this._despawns.length >= 32)
      return false;
    this._despawns.push({ key: a.key, type: a.type, fade: o.fade === true, respawn: o.respawn ?? null });
    return true;
  }

  /**
   * The game's actors despawn took away, in order: {key (the test's), type, fade, respawn (true, false, or null for the
   * placement's own rule), frame}. Each is made at the frame after the call (Link's next update in play), and the list
   * removes it at that frame's poll.
   */
  get despawned() {
    return structuredClone(this._despawnsMade);
  }

  // (Link's update since the last frame: an asked spawn made and taken into the map, or refused; a removal made)
  _spawnsMade() {
    const play = this._state.mode === "play";
    for (const d of play ? this._despawns.splice(0) : []) {
      if (!this._actorsPlaced.has(d.key))
        continue;   // (gone already)
      this._actorsPlaced.delete(d.key);
      this._despawnsMade.push({ ...d, frame: this.frame });
    }
    for (const s of [...this._spawns]) {
      if (s.state === "made" && !this._actorsPlaced.has(s.testKey))   // (the game removed it: killed, gone with its map)
        this._spawnEnd(s, "gone");
      if (!play)
        continue;   // (held: a menu, a pause or an event; nothing asked, taken or removed)
      if (s.state === "removing")
        this._spawnEnd(s, "removed");
      else if (s.state === "asked" && this._spawnRefused.has(s.type))
        this._spawnEnd(s, "refused");
      else if (s.state === "asked") {
        s.state = "made";
        this._actorsPlaced.set(s.testKey, { type: s.type, file: s.type, life: null, maxLife: null, position: { ...s.position },
          movable: true, body: false, rotation: { ...s.rotation }, scale: { x: 1, y: 1, z: 1 }, velocity: null,
          onGround: null, visible: true, lift: null, thrownVelocity: null });
      }
    }
  }

  // (after the poll: a made spawn's key is the list's; its Promise settles with it)
  _spawnsListed() {
    for (const s of this._spawns) {
      if (s.state !== "made" || s.key !== null)
        continue;
      const a = this._actorList.find((x) => x.key === s.testKey);
      if (a) {
        s.key = `${a.id}.${a.generation}`;
        s.promise.resolve(s.key);
      }
    }
  }

  _spawnEnd(s, why) {
    if (s.key === null && s.promise)
      s.promise.resolve(null);
    this._actorsPlaced.delete(s.testKey);
    this._spawnsDone.push({ key: s.key, testKey: s.testKey, type: s.type, why });
    this._spawns.splice(this._spawns.indexOf(s), 1);
  }

  // (a map change, a load, the title screen: what was asked is cancelled and what exists removed, at once)
  _spawnsClosed() {
    for (const s of [...this._spawns])
      this._spawnEnd(s, "closed");
  }

  /**
   * The mod's spawns as the game has them: {testKey, key, type, position, rotation, state} each (state "asked": not made
   * yet, "made": in the map, "removing": remove() asked), then those that ended, {testKey, key, type, why} (why
   * "removed", "refused", "gone", "closed", "stopped"). `testKey` is the actor's key for setActor and removeActor (the
   * game killing it, say); `key` is the list's, what spawn's Promise settled with.
   */
  get spawned() {
    return {
      live: this._spawns.map((s) => ({ testKey: s.testKey, key: s.key, type: s.type, position: { ...s.position },
        rotation: { ...s.rotation }, state: s.state })),
      ended: structuredClone(this._spawnsDone),
    };
  }

  // ---- attaching (host/modapi/attach.c over host/game/attach.c: checked at the call, made at the child's next update) ----

  _attach(child, parent, o) {
    const what = "longshot/actors attach()";
    const bone = o.bone;
    if (typeof bone !== "string" || bone.length < 1 || new TextEncoder().encode(bone).length >= 64)
      throw new ApiError("ArgumentError", `${what}: options.bone is the bone's name, 1 to 63 bytes: it must be given`);
    if (!/^[\x21-\x7e]+$/.test(bone))
      throw new ApiError("ArgumentError", `${what}: options.bone is printable ASCII with no space, as the game's models name `
        + "their bones");
    const p = o.offset;
    if (p !== undefined && !["x", "y", "z"].every((k) => Number.isFinite(p[k]) && Math.abs(p[k]) <= 1000))
      throw new ApiError("ArgumentError", `${what}: options.offset is { x, y, z }, each finite and within 1000 m`);
    const r = { yaw: o.rotation?.yaw ?? 0, pitch: o.rotation?.pitch ?? 0, roll: o.rotation?.roll ?? 0 };
    if (!["yaw", "pitch", "roll"].every((k) => Number.isFinite(r[k]) && Math.abs(r[k]) <= 3600))
      throw new ApiError("ArgumentError", `${what}: options.rotation's angles are finite and within 3600 degrees`);
    if (child.id === parent.id && child.generation === parent.generation)
      throw new ApiError("ArgumentError", `${what}: an actor is not attached to itself`);
    const c = this._actorList.find((x) => x.id === child.id && x.generation === child.generation);
    const pa = this._actorList.find((x) => x.id === parent.id && x.generation === parent.generation);
    if (c && c.type === "Player")
      throw new ApiError("ArgumentError", `${what}: Link is never attached: his place is the game's and player.setPosition's `
        + "(he can be a parent)");
    if (this.coopRoom)
      throw new ApiError("NotAvailableError", `${what}: in a co-op room, an attachment becomes a shared-world event when `
        + "co-op lands (#68): not available yet", { feature: "actors.attach" });
    if (!c || !pa || this._state.mode !== "play")
      return false;
    const again = this._attachments.find((a) => a.child === c.key);
    const held = this._attachHeld.has(c.key) || ["lifting", "carried", "puttingDown", "puttingAway"].includes(c.lift);
    if (!again && held)
      return false;
    if (!again && this._attachments.length >= ATTACH_PER_MOD)
      throw new ApiError("LimitError", `${what}: a mod has at most ${ATTACH_PER_MOD} actors attached at once (detach one first)`);
    if (again)
      this._attachEnd(again, "detached");
    this._attachments.push({ child: c.key, parent: pa.key, handle: { id: c.id, generation: c.generation }, bone,
      mode: o.mode ?? "follow", offset: p ? { x: p.x, y: p.y, z: p.z } : { x: 0, y: 0, z: 0 }, rotation: normalRotation(r),
      state: "asked", frame: this.frame });
    return true;
  }

  _detach(child) {
    const a = this._attachments.find((x) => x.handle.id === child.id && x.handle.generation === child.generation);
    if (!a)
      return false;
    this._attachEnd(a, "detached");
    return true;
  }

  _attached(child) {
    return this._attachments.some((x) => x.handle.id === child.id && x.handle.generation === child.generation);
  }

  _attachEnd(a, why) {
    const i = this._attachments.indexOf(a);
    if (i < 0)
      return;
    this._attachments.splice(i, 1);
    this._attachDone.push({ child: a.child, parent: a.parent, bone: a.bone, why });
  }

  // (the poll's removed and died: a child gone has nothing to undo; a child or a parent dead, or a parent gone: undone)
  _attachPolled() {
    const gone = new Set(this._actorEvents.removed.map((e) => `${e.actor.id}.${e.actor.generation}`));
    const died = new Set(this._actorEvents.died.map((e) => `${e.actor.id}.${e.actor.generation}`));
    const keyOf = (testKey) => {
      const a = this._actorList.find((x) => x.key === testKey);
      return a ? `${a.id}.${a.generation}` : null;
    };
    for (const a of [...this._attachments]) {
      const ck = `${a.handle.id}.${a.handle.generation}`;
      if (gone.has(ck))
        this._attachEnd(a, "gone");
      else if (died.has(ck))
        this._attachEnd(a, "died");
      else if (!keyOf(a.parent) || died.has(keyOf(a.parent)))
        this._attachEnd(a, "parent");
    }
  }

  // (once a frame after the writes to actors: the hooks asked about the listed actors, then the asked binds made)
  _attachFrame() {
    if (this.stopped)
      return;
    for (const q of Object.keys(this._answerTables)) {
      const table = new Map();
      for (const h of this._answerHooks) {
        if (h.query !== q || !this._callbackLive(h.cb))
          continue;
        let asked = 0;
        for (const a of this._actorList) {
          if (asked >= ANSWER_ACTORS)
            break;
          if ((h.filter.type !== undefined && a.type !== h.filter.type)
            || (h.filter.typePrefix !== undefined && !a.type.startsWith(h.filter.typePrefix))
            || (h.filter.file !== undefined && a.file !== h.filter.file)
            || (h.filter.key !== undefined && `${a.id}.${a.generation}` !== h.filter.key) || table.has(a.key))
            continue;
          asked++;
          const r = this._realmAnswer({ id: h.cb, actor: this._actorSnapshot(a) },
            `longshot/actors answer() hook (${q})`);
          if (r === true || r === false)
            table.set(a.key, r);
        }
      }
      this._answerTables[q] = table;
    }
    this._answerHooks = this._answerHooks.filter((h) => this._callbackLive(h.cb));
    for (const a of [...this._attachments]) {
      if (a.state !== "asked" || a.frame === this.frame)
        continue;   // (asked this frame: made at the child's next update, the next frame)
      if (this._attachHeld.has(a.child))
        this._attachEnd(a, "busy");
      else
        a.state = "made";
    }
  }

  // A hook of answer() asked about one actor now: true, false or null; its faults counted
  _realmAnswer(payload, where) {
    let r;
    try {
      r = JSON.parse(new vm.Script(
        `globalThis[${JSON.stringify(this._dispatchName)}]("callback:answer", ${JSON.stringify(JSON.stringify(payload))})`,
      ).runInContext(this._context, { timeout: ANSWER_LIMIT_MS }));
    } catch (err) {
      r = { faults: [{ name: "Timeout", message: `${where} ran over its ${ANSWER_LIMIT_MS} ms (${err.message})`, stack: "" }],
        answer: null };
    }
    for (const fault of r.faults ?? [])
      this._fault(where, fault);
    return r.answer ?? null;
  }

  // ---- answers (host/modapi/attach.c over host/game/queries.c: a hook asked once a frame about the listed actors) ----

  _answer(query, filter, cb) {
    const what = "longshot/actors answer()";
    if (filter.type === undefined && filter.typePrefix === undefined && filter.file === undefined && filter.key === undefined)
      throw new ApiError("ArgumentError", `${what}: the filter names a type, a typePrefix, a file or a key: a hook is called `
        + "only for the actors it is about");
    const f = { ...filter };
    if (f.type !== undefined) {
      const named = f.type.includes(":") ? this._contentName(f.type) : f.type;
      if (typeof named !== "string" || named.length < 1 || named.length > 63)
        throw new ApiError("ArgumentError", `${what}: filter.type is an actor's type of 1 to 63 bytes, or :id for one of the `
          + "mod's own");
      f.type = named;
    }
    if (f.file !== undefined) {
      const named = f.file.includes(":") ? this._contentName(f.file) : f.file;
      if (typeof named !== "string" || named.length < 1 || named.length > 63)
        throw new ApiError("ArgumentError", `${what}: filter.file is an actor file's name of 1 to 63 bytes, or :id for one `
          + "of the mod's own");
      f.file = named;
    }
    if (f.typePrefix !== undefined && (f.typePrefix.length < 1 || f.typePrefix.length > 63))
      throw new ApiError("ArgumentError", `${what}: filter.typePrefix is 1 to 63 bytes`);
    if (f.key !== undefined && (f.key.length < 1 || f.key.length > 63))
      throw new ApiError("ArgumentError", `${what}: filter.key is an actor's key (ActorInfo.key)`);
    if (this._answerHooks.filter((h) => this._callbackLive(h.cb)).length >= ANSWER_HOOKS_PER_MOD)
      throw new ApiError("LimitError", `${what}: a mod has at most ${ANSWER_HOOKS_PER_MOD} answer hooks at once, the mods `
        + "together 64 (stop one first)");
    this._answerHooks.push({ query, filter: f, cb });
  }

  /**
   * The mod's attachments: those asked or made ({child, parent: the test's keys, bone, mode, offset, rotation, state}),
   * and those that ended ({child, parent, bone, why}: detached, gone, died, parent, busy, stopped).
   */
  get attached() {
    return { live: structuredClone(this._attachments.map(({ handle, frame, ...a }) => a)),
      ended: structuredClone(this._attachDone) };
  }

  /** The game holds this actor bound itself (carried, equipped): attach() of it returns false, an asked one ends busy. */
  holdActor(key) {
    this._attachHeld.add(key);
    return this;
  }

  /** What the game's query (isDead, isThrown, isPutAway) answers from the next frame, by the test's actor keys: the mods' */
  answers(query) {
    return Object.fromEntries(this._answerTables[query] ?? []);
  }

  /** The game does not make actors of this type (no such actor file): a spawn of it settles with null. */
  refuseSpawn(type) {
    this._spawnRefused.add(type);
    return this;
  }

  /** This game is in a co-op room, or not: actors.spawn is NotAvailableError in one (until co-op lands, #68). */
  setCoopRoom(on) {
    this.coopRoom = Boolean(on);
    return this;
  }

  // actors.light: in play, a listed actor that can be lit; a second light of it in the frame is the same light
  _actorLight(handle) {
    const a = this._actorList.find((x) => x.id === handle.id && x.generation === handle.generation);
    const placed = a ? this._actorsPlaced.get(a.key) : null;
    if (!a || !placed || placed.shootable !== true || this._state.mode !== "play")
      return false;
    if (!this._lightsMade.some((l) => l.key === a.key && l.frame === this.frame))
      this._lightsMade.push({ key: a.key, frame: this.frame });
    return true;
  }

  _actorSnapshot(a) {
    const life = this.hasFeature("actors.died");   // (no life component in the build: no life, as the game's)
    return { actor: { $handle: "Actor", id: a.id, generation: a.generation }, key: `${a.id}.${a.generation}`, type: a.type,
      file: a.file ?? "", position: a.position ? { ...a.position } : null, life: life ? a.life : null, maxLife: life ? a.maxLife : null,
      rotation: a.rotation ? { ...a.rotation } : null, scale: a.scale ? { ...a.scale } : null,
      velocity: a.velocity ? { ...a.velocity } : null,
      speed: a.velocity ? Math.hypot(a.velocity.x, a.velocity.y, a.velocity.z) : null,
      onGround: a.onGround ?? null, visible: a.visible ?? null, lift: a.lift ?? null,
      target: this.hasFeature("actors.info.target") ? this._actorHandleOf(a.target) : null,
      behaviour: this.hasFeature("actors.info.behaviour") ? a.behaviour ?? null : null, frame: this.frame };
  }

  // (an actor named by the test's key, as the list has it: its handle, or null for none or one the list lacks)
  _actorHandleOf(key) {
    const t = key === null || key === undefined ? null : this._actorList.find((x) => x.key === key);
    return t ? { $handle: "Actor", id: t.id, generation: t.generation } : null;
  }

  // list(filter): host/modapi/actors.c's query, its checks and its order (the same messages)
  _actorInfos(q) {
    const what = "longshot/actors list()";
    const near = q.near;
    if (near !== undefined) {
      const p = near.position;
      if (p === undefined || p.x === undefined || p.y === undefined || p.z === undefined || near.within === undefined)
        throw new ApiError("ArgumentError", `${what}: near is { position: { x, y, z }, within }, every field given`);
      if (!(near.within >= 0 && near.within <= 100000))
        throw new ApiError("ArgumentError", `${what}: near.within is 0 to 100,000 metres, not ${near.within}`);
    }
    if (q.nearest === true && near === undefined)
      throw new ApiError("ArgumentError", `${what}: nearest needs near: the point to be nearest to`);
    if (q.limit !== undefined && (q.limit < 1 || q.limit > 1024))
      throw new ApiError("ArgumentError", `${what}: limit is 1 to 1024, not ${q.limit}`);
    const d2 = (a) => (a.position.x - near.position.x) ** 2 + (a.position.y - near.position.y) ** 2
      + (a.position.z - near.position.z) ** 2;
    let found = this._actorList.map((a) => this._actorSnapshot(a)).filter((a) => (q.type === undefined || a.type === q.type)
      && (q.typePrefix === undefined || a.type.startsWith(q.typePrefix))
      && (q.file === undefined || a.file === q.file)
      && (q.key === undefined || a.key === q.key)
      && (near === undefined || (a.position !== null && d2(a) <= near.within * near.within)));
    if (q.nearest === true)
      found = found.map((a, i) => ({ a, i, d: d2(a) })).sort((x, y) => x.d - y.d || x.i - y.i).map((x) => x.a);
    return found.slice(0, q.limit ?? 1024);
  }

  _actorInfo(handle) {
    const a = this._actorList.find((x) => x.id === handle.id && x.generation === handle.generation);
    return a ? this._actorSnapshot(a) : null;
  }

  // The content stage (lib/fake-content.js): the mod's content module run in its own realm, its declarations named and
  // made into files. Granted neither content.add nor content.patch: the game does not run it (the mod waits for the grant;
  // each declaration checks its own permission)
  async _runContent() {
    if (!this.granted.has("content.add") && !this.granted.has("content.patch")) {
      this.content = { names: {}, results: [], plan: null, outputs: {}, problems: [], error: "content.add is not granted" };
      return;
    }
    const stage = new FakeContentStage(this, makeRealm, schema, memberName, FUNCTIONS);
    try {
      const plan = await stage.run(inside, RUN_LIMIT_MS);
      this.content = {
        names: Object.fromEntries(plan.decls.filter((d) => d.kind === "item" || d.kind === "actor").map((d) => [d.id, d.name])),
        results: plan.decls.map((d) => ({ kind: d.kind, id: d.id, name: d.name })),
        plan: plan.plan(), outputs: plan.outputs(this.romfs), problems: plan.problems(this.romfs), error: null };
      // (the components against the player's own game's types, when longshot-mod types --game wrote them: lib/components.js)
      const types = readComponentTypes(this.modDir);
      if (types)
        for (const d of plan.decls.filter((x) => x.kind === "item" || x.kind === "actor"))
          this.content.problems.push(...checkComponents(types, d));
      // (a tree's new nodes against the player's own game's tree schema, when longshot-mod types --game wrote it: lib/ainb.js)
      const trees = plan.decls.some((x) => x.kind === "tree" && x.def.add?.length) ? readTreeSchema(this.modDir) : null;
      if (trees)
        for (const d of plan.decls.filter((x) => x.kind === "tree"))
          this.content.problems.push(...checkTreeAdds(trees, d));
      // its flags in the game's list from the start, as the game's own (host/mod_patch.c "flags"): game.flags reads a bool,
      // an int, a uint and an enum (its value's hash), as the host's reader does; a float or string flag it does not
      for (const d of this.romfs.flags ? plan.decls.filter((x) => x.kind === "flag") : []) {
        const k = d.def.kind;
        if (!["bool", "int", "uint", "enum"].includes(k) || this._flags.has(d.name))
          continue;
        const v = d.def.default;
        this._flags.set(d.name, k === "bool" ? (v ? 1 : 0) : k === "enum" ? flagHash(v ?? d.def.values[0]) : v ?? 0);
        this._flagKinds.set(d.name, k);
      }
    } catch (err) {
      this.content = { names: {}, results: [], plan: null, outputs: {}, problems: [], error: err.message };
      this._fault("the content module", { name: "Error", message: err.message, stack: "" });
      this._throwNewFaults();
    }
  }

  // content.*() from the mod's own script never reaches here (its context is "content"); the stage declares directly
  _contentDeclare(kind) {
    throw new ApiError("ContextError", `longshot/content ${kind}(): only the mod's content module declares content`);
  }

  // A flag's name as a mod gives it to game.flags and flagChanged (host/modapi/services_game.c modrt_flag_name): a game
  // name as it is, or a content flag by its id, ":id" this mod's own and "owner/name:id" another's, as its game name (the
  // mod's word, a dot, the id: host/mod_content.c mod_content_flag_ref); null when a name with a ":" names none
  _flagName(name) {
    const at = typeof name === "string" ? name.indexOf(":") : -1;
    if (at < 0)
      return name;
    const mod = at === 0 ? this.manifest.id : name.slice(0, at);
    const id = name.slice(at + 1);
    if (!mod || Buffer.byteLength(mod) >= 160 || !/^[A-Za-z][A-Za-z0-9]{0,23}$/.test(id))
      return null;
    return wordOf(mod) + "." + id;
  }

  // A mod's content by its id, "owner/name:id" (":id": this mod's own), as its game name; any other text as it is
  _contentName(item) {
    const at = typeof item === "string" ? item.indexOf(":") : -1;
    if (at < 0)
      return item;
    const mod = at === 0 ? this.manifest.id : item.slice(0, at);
    const games = [this, ...(this._world ?? this)._t.mods];
    const owner = games.find((g) => g instanceof FakeGame && g.manifest?.id === mod);
    return owner?.content?.names?.[item.slice(at + 1)] ?? item;
  }

  // items.grant(item, { count, key }) (host/modapi/items.c): its Promise settles given once the item arrived (the frame
  // after its granted), or known at once when a grant with the key was made before
  _grantItem(item, { count = 1, key } = {}, promise = null) {
    item = this._contentName(item);
    itemName(item);
    if (count < 1 || count > 999)
      throw new ApiError("ArgumentError", `count: 1 to 999, not ${count}`);
    if (key !== undefined && (key === "" || new TextEncoder().encode(key).length > 200 || key.includes("\0")))
      throw new ApiError("ArgumentError", "key: 1 to 200 bytes, without a NUL (leave it out for none)");
    if (key !== undefined && this._grants.some((g) => g.key === key)) {
      promise?.resolve("known");
      return;
    }
    const g = { item, count, key: key ?? null, state: "queued" };
    Object.defineProperty(g, "promise", { value: promise, enumerable: false, writable: true });   // (not in game.grants)
    this._grants.push(g);
  }

  // The game saved (saveGame): the grants given so far are in the save; one with a key is kept, so its key stays known
  _grantsSaved() {
    this._grants = this._grants.filter((g) => g.state !== "given" || g.key !== null);
    for (const g of this._grants)
      if (g.state === "given")
        g.state = "saved";
  }

  // A save was loaded (loadSlot, reload): the grants given since the last save are not in it, so they wait again
  _grantsReloaded() {
    for (const g of this._grants)
      if (g.state === "given") {
        g.state = "queued";
        this._held.set(g.item, Math.max(0, (this._held.get(g.item) ?? 0) - g.count));
      }
  }

  // One queued grant given a frame, after the frame's events, while Link is in play and the mod holds items.grant; the
  // add is reported at the next frame, as the game's own adds are
  _giveOne() {
    if (this.stopped || this._state.mode !== "play" || !this.granted.has("items.grant") || !this.hasFeature("items.grant"))
      return;
    const g = this._grants.find((x) => x.state === "queued");
    if (!g)
      return;
    g.state = "given";
    if (g.promise)
      this._grantsArriving.push(g.promise), g.promise = null;
    this._held.set(g.item, (this._held.get(g.item) ?? 0) + g.count);
    this._itemsQueued.granted.push({ item: g.item, count: g.count, reason: g.item.startsWith("Item_Melody_") ? "learned"
      : "script", mod: this.manifest.id, key: g.key });
  }

  // The log's second (of fake time): when it has passed, the lines dropped in it are told, once.
  _logTick() {
    const second = Math.floor(this.time);
    if (this._logWindow.second === second)
      return;
    if (this._logWindow.dropped)
      this._pushLog("warn", `${this._logWindow.dropped} log lines dropped (more than ${LOG_LINES} in a second)`);
    this._logWindow = { second, lines: 0, dropped: 0 };
  }

  // Never throws: past 100 lines a second they are dropped and counted (spec 12.6), as in the game.
  _log(level, parts, worker) {
    this._logTick();
    if (++this._logWindow.lines > LOG_LINES) {
      this._logWindow.dropped++;
      return;
    }
    this._pushLog(level, parts.join(" "), worker);
  }

  // (worker: the number of the worker that logged it; its lines count against its mod's 100 a second)
  _pushLog(level, text, worker) {
    if ((level === "warn" || level === "error") && typeof text === "string" && text.includes("file://"))
      text = this._sourceMaps().text(text);   // (a stack's frames named by the mod's source maps, as host/modapi/services.c)
    const line = worker === undefined ? { level, text, frame: this.frame } : { level, text, frame: this.frame, worker };
    this.logs.push(line);
    if (this.echo)
      console.log(`  [${this.manifest.id} ${level}] ${line.text}`);
  }

  // The mod's source maps (lib/source-maps.js), made at the first stack that needs them
  _sourceMaps() {
    this._srcmaps ??= new SourceMaps(this.modDir, (line) => this._pushLog("warn", line));
    return this._srcmaps;
  }

  _fault(where, fault) {
    if (fault && typeof fault.stack === "string" && fault.stack.includes("file://"))
      fault = { ...fault, stack: this._sourceMaps().text(fault.stack) };   // (host/modapi/runtime.c modrt_describe's)
    this.faults.push({ frame: this.frame, time: this.time, where, ...fault });
    if (this.strict)
      return;
    const recent = this.faults.filter((f) => this.time - f.time < 60);
    if (recent.length >= 3) {
      this.logs.push({ level: "error", text: `stopped after ${recent.length} faults in a minute`, frame: this.frame });
      this._stopMod();
    }
  }

  _throwNewFaults() {
    if (!this.strict || this._faultsReported === this.faults.length)
      return;
    const f = this.faults[this._faultsReported];
    this._faultsReported = this.faults.length;
    const err = new Error(`the mod threw in ${f.where} at frame ${f.frame}: ${f.name}: ${f.message}`);
    err.stack = `${err.message}\n${f.stack}`;
    throw err;
  }

  _hostError(err, when) {
    if (err instanceof Error) {  // (the host's own, from the linker: the mod's realm has its own Error)
      err.message = `${err.message} (${when})`;
      return err;
    }
    let d;
    try {
      d = JSON.parse(this._realm.describe(err));
    } catch {
      d = { name: "Error", message: String(err), stack: "" };
    }
    const out = new Error(`${d.name}: ${d.message} (${when})`);
    out.stack = `${out.message}\n${d.stack}`;
    out.apiName = d.name;
    return out;
  }
}

/**
 * A realm for a mod's or a worker's script: a context of its own, whose global is not an object of the host's realm (a
 * contextified {} would let globalThis.constructor reach the host's Function; DONT_CONTEXTIFY where Node has it, a
 * null-prototype object before that), with the prelude run in it.
 */
function makeRealm(name, bridge) {
  const contextOptions = { name, codeGeneration: { strings: false, wasm: false } };
  const context = vm.constants?.DONT_CONTEXTIFY
    ? vm.createContext(vm.constants.DONT_CONTEXTIFY, contextOptions)
    : vm.createContext(Object.create(null), contextOptions);
  const dispatchName = `__longshot_dispatch_${randomUUID().replace(/-/g, "")}`;
  const wrapper = new vm.Script(
    `(function () { "use strict"; const checkValue = ${checkValue.toString()};\nreturn (\n${PRELUDE}\n); })()`,
    { filename: path.join(HERE, "prelude.js") });
  const prelude = wrapper.runInContext(context);
  const realm = prelude(JSON.stringify(schema), bridge, dispatchName);
  return { context, dispatchName, realm };
}

/**
 * A worker's host (spec 7.4): its own realm with the same prelude, context "worker", where only "longshot",
 * "longshot/log" and "longshot/worker" resolve (and its mod's own files): has() and log work, a game call throws
 * ContextError. Its turns run synchronously between the frame's rounds (lib/together.js), not on a thread: the fake game
 * keeps a test the same every run.
 */
class FakeWorker {
  constructor(owner, record) {
    this.owner = owner;
    this.record = record;
    this.isWorker = true;
    this.manifest = owner.manifest;
    this.modDir = owner.modDir;
    this.granted = new Set();   // (a worker holds no permission: its calls need none)
    this._faults = [];
    this._realm = null;
  }

  get frame() { return this.owner.frame; }
  get _version() { return this.owner._version; }
  hasFeature(name) { return this.owner.hasFeature(name); }
  _log(level, parts) { this.owner._log(level, parts, this.record.id); }

  async start() {
    const { context, dispatchName, realm } = makeRealm(`worker ${this.record.id} of ${this.manifest.id}`,
      (op, a, b) => this._bridge(op, a, b));
    this._context = context;
    this._dispatchName = dispatchName;
    this._realm = realm;
    if (isTypeScriptMod(this.modDir) || isTypeScript(this.record.path))
      await loadCompiler(this.modDir);
    const modules = new Map();
    let together = null;
    const load = (file) => {
      if (!modules.has(file)) {
        const source = isTypeScript(file) ? compileFile(file, this.modDir) : fs.readFileSync(file, "utf8");
        modules.set(file, new vm.SourceTextModule(source, { context, identifier: pathToFileURL(file).href }));
      }
      return modules.get(file);
    };
    const loadJson = (file) => {
      if (!modules.has("json:" + file))
        modules.set("json:" + file, jsonModule(this.modDir, file, context));
      return modules.get("json:" + file);
    };
    const linker = async (specifier, referencing, extra) => {
      const json = importKind(specifier, extra?.attributes);
      const helper = helperSource(specifier);   // (a runtime helper a compiled module imports: `using`'s, as the game's)
      if (helper !== null)
        return new vm.SourceTextModule(helper, { context, identifier: specifier });
      if (specifier === "longshot" || specifier.startsWith("longshot/")) {
        if (!WORKER_MODULES.has(specifier))
          throw new Error(`import "${specifier}" in a worker: a worker imports only "longshot", "longshot/log", `
            + "\"longshot/worker\" and \"longshot/files\" (it has no game API; spec 7.4)");
        let obj = realm.modules[specifier];
        if (specifier === "longshot/worker") {
          if (!together) {
            const factory = new vm.Script(fs.readFileSync(TOGETHER_RUNTIME, "utf8"), { filename: TOGETHER_RUNTIME })
              .runInContext(context);
            together = realm.togetherModules(factory);
          }
          obj = together[specifier];
        }
        const names = Object.keys(obj);
        return new vm.SyntheticModule([...names, "default"], function init() {
          for (const name of names)
            this.setExport(name, obj[name]);
          this.setExport("default", obj);
        }, { context, identifier: `longshot:${specifier}` });
      }
      if (!specifier.startsWith("./") && !specifier.startsWith("../"))
        throw new Error(`import "${specifier}" in a worker: a worker imports the API's four modules and its mod's own files`);
      const target = path.join(path.dirname(fileURLToPath(referencing.identifier)), specifier);
      if (json)
        return loadJson(path.resolve(target));
      return load(inside(this.modDir, resolveSourceImport(target) ?? target));
    };
    const file = path.join(this.modDir, this.record.path);
    const entry = load(inside(this.modDir, file));
    try {
      await entry.link(linker);
      await entry.evaluate({ timeout: RUN_LIMIT_MS });
    } catch (err) {
      let d;
      try {
        d = err instanceof Error ? { name: err.name, message: err.message } : JSON.parse(realm.describe(err));
      } catch {
        d = { name: "Error", message: String(err) };
      }
      throw new Error(`${d.name}: ${d.message}`);
    }
    await tick();
  }

  /** One delivery into the worker's realm: the faults it made. */
  deliver(args) {
    let faults;
    try {
      faults = JSON.parse(new vm.Script(
        `globalThis[${JSON.stringify(this._dispatchName)}]("together:deliver", ${JSON.stringify(JSON.stringify(args))})`,
      ).runInContext(this._context, { timeout: RUN_LIMIT_MS }));
    } catch (err) {
      faults = [{ name: "Timeout", message: `a message's handling ran over ${RUN_LIMIT_MS} ms (${err.message})`, stack: "" }];
    }
    return faults;
  }

  /** Faults of its promises (a listener that returned a rejected promise), since the last look. */
  takeFaults() {
    return this._faults.splice(0);
  }

  // parent.post(): to its mod, at the next round
  _post(text) {
    if (this.record.outbox.length >= 64)
      throw new ApiError("LimitError", "longshot/worker parent.post(): 64 messages wait for the mod already");
    const waiting = this.record.outbox.reduce((n, t) => n + Buffer.byteLength(t, "utf8"), 0);
    if (waiting + Buffer.byteLength(text, "utf8") > WORKER_QUEUE_BYTES)
      throw new ApiError("LimitError", `longshot/worker parent.post(): the messages waiting for the mod would pass `
        + `${WORKER_QUEUE_BYTES} bytes`);
    this.record.outbox.push(text);
    return null;
  }

  dispose() {
    if (this._realm)
      this._realm.dispose();
    this._realm = null;
    disposeContext(this._context);   // (the worker is gone: nothing runs in its realm again)
    this._context = null;
  }

  _bridge(op, a, b) {
    try {
      let value = null;
      if (op === "enter" || op === "call") {
        const f = FUNCTIONS.get(a);
        const what = memberName(a, "()");
        if (!f.contexts.includes("worker"))
          throw new ApiError("ContextError", `${what} cannot be called from a worker (a worker has no game API; spec 7.4)`);
        if (f.permission !== "none")
          throw new ApiError("PermissionError", `${what} needs "${f.permission}", which a worker never holds`,
            { permission: f.permission });
        if (f.feature && !this.hasFeature(f.feature))
          throw new ApiError("NotAvailableError", `${what}: this game build has no "${f.feature}"`, { feature: f.feature });
        if (op === "call") {
          value = services[a](this, ...JSON.parse(b)) ?? null;
          if (f.returns?.kind === "bytes")   // (a fresh copy, which the prelude makes a frozen ArrayBuffer of the worker's)
            value = { $bytes: Array.from(value) };
        }
      } else if (op === "enterEvent") {
        throw new ApiError("ContextError", `${memberName(a, ".on()")} cannot be called from a worker (it has no game events)`);
      } else if (op === "frame") {
        value = this.frame;
      } else if (op === "constant") {
        value = constantValues[a](this);
      } else if (op === "fault") {
        this._faults.push(JSON.parse(b));
      } else {
        value = this.owner._t.bridge(this, op, a, b);
      }
      return JSON.stringify({ value: value ?? null });
    } catch (err) {
      if (err instanceof ApiError)
        return JSON.stringify({ error: { name: err.name, message: err.message, fields: err.fields } });
      return JSON.stringify({ error: { name: "HostError", message: `fake game: ${err.stack}` } });
    }
  }
}
