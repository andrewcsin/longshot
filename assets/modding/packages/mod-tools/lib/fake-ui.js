// The fake game's UI host: a mod's batches of ops (docs/modding/ui-channel.md) applied to a tree a test can read, with
// the rules and caps of the game's host (host/modapi/ui.c: its element list, props_table, ops and caps), so a batch
// the game would refuse is refused here too, whole, as a fault. And the player's side: a test presses buttons, changes
// values and closes windows, and the events reach the mod at its next frame, as the renderer's do. A window has the focus
// (the game's input: gpu/vk/vk_modui.cpp) only when its mod mounted it with focus: true or the test clicks it, as the player;
// a click outside every window gives the input back to the game. A debug page (DebugPage, surface "debug") starts closed
// and is opened by the player alone: from the Mods tab's Debug line (openDebugPage("mods"); its close comes back to the
// mod's page there) or by its key (setDebugKey, then game.input.holdKey, or openDebugPage("key"); its close is back to the
// game), as gpu/vk/vk_menu.cpp and vk_modui.cpp do.
//
// Nothing here comes from the game.

import fs from "node:fs";
import path from "node:path";

const TYPES = ["Row", "Column", "Stack", "Grid", "Scroll", "Spacer", "Divider", "Tabs", "Tab", "Section",
  "Text", "Image", "Icon", "Badge", "Progress", "ButtonPrompt", "Canvas",
  "Button", "Toggle", "Choice", "Slider", "TextInput", "Keybind", "List",
  "Hud", "Window", "SettingsPage", "World", "DebugPage"];

const set = (...names) => new Set(names);
const SURFACES = set("Hud", "Window", "SettingsPage", "World", "DebugPage");
const CONTAINERS = set("Row", "Column", "Stack", "Grid", "Scroll", "Section", "Tabs", "Tab", "List");
const INPUTS = set("Button", "Toggle", "Choice", "Slider", "TextInput", "Keybind", "List");
const ELEMENTS = new Set(TYPES.filter((t) => !SURFACES.has(t)));
const PARENTS = new Set([...CONTAINERS, ...SURFACES, "Button", "Badge"]);
const union = (...sets) => new Set(sets.flatMap((s) => [...s]));

// The caps (host/modapi/ui.h)
// (nodes: the spec's 12.6, 2,000 elements; ops: 4 a node and some, so a whole tree fits one batch)
export const CAPS = Object.freeze({ nodes: 2000, ops: 4 * 2000 + 192, textBytes: 4096, propsBytes: 8192, depth: 64, windows: 4,
  hudRoots: 8, slotFills: 16, slots: 64, batchBytes: 1 << 20, worldRoots: 64,
  // (a Canvas's draw list and a mod's canvases: host/modapi/ui.h; its images: host/modapi/ui_images.h)
  canvasCommands: 10000, drawCommands: 20000, pathPoints: 1024, canvasPoints: 40000, drawText: 1024, canvasText: 65536,
  clipDepth: 16, coord: 16384, images: 64, imageFileBytes: 4 << 20, imageSide: 2048, imageBytes: 4 << 20,
  imagesBytes: 16 << 20, imagePath: 256 });
// (a World root: its maxDistance when it gives none, and the share of it it fades out over; metres from the origin a
// point may be: host/modapi/ui.c's WORLD_DISTANCE, WORLD_FADE_SHARE, WORLD_FAR_ORIGIN, MODUI_WORLD_FAR)
const WORLD_DISTANCE = 30, WORLD_FADE_SHARE = 0.2, WORLD_FAR_ORIGIN = 1e6, WORLD_FAR = 1000;
const OPTIONS_MAX = 64, OPTION_BYTES = 128;
/** A fullscreen window's body on a 16:9 screen at the default menu size: 1080 less the title bar (54) and the status bar
 *  under it (86: the prompts and the help; gpu/vk/modui_layout.h kTitleBar, kStatusBar) */
export const FULLSCREEN_BODY = Object.freeze({ width: 1920, height: 1080 - 54 - 86 });

const ALIGN = ["start", "center", "end", "stretch"];
const JUSTIFY = ["start", "center", "end", "between", "around"];
const FOLLOW = ["none", "end"];   // (a Scroll's or a List's follow: "end" keeps it at its end while it is there)
const WEIGHT = ["regular", "bold"];
const ACTION = ["confirm", "back", "updown", "leftright", "tabs", "key"];
const REGION = ["top-left", "top", "top-right", "left", "center", "right", "bottom-left", "bottom", "bottom-right"];
const ANCHOR = ["start", "center", "end"];
const OCCLUDE = ["hide", "fade", "none", "depth"];   // (host/modapi/ui.c occlude_names; true is "hide", false "none")
/** A World's occlude as the host takes it: "hide", "fade", "none" or "depth" */
const occludeOf = (v) => (v === true || v === undefined || v === null ? "hide" : v === false ? "none" : v);
const COLORS = ["accent", "muted", "danger", "ink"];
const SIZES = ["small", "body", "large", "title"];
const FIT = ["contain", "cover", "fill", "none"];
/** The built-in icons (gpu/vk/modui_snapshot.h MKWVK_UI_ICON_NAMES, in its order: tests/test_modui.py compares them) */
export const ICONS = Object.freeze(["heart", "heart-empty", "rupee", "arrow-up", "arrow-down", "arrow-left", "arrow-right",
  "check", "cross", "plus", "minus", "gear", "star", "map-pin", "info", "warning", "clock", "eye", "lock", "bell", "home",
  "search", "person", "flag", "sword", "shield", "key", "dot", "circle", "square"]);

// props_table: name -> [kind, lo, hi or names, the elements that take it]
const P = {
  width: ["num", 0, 8192, union(ELEMENTS, set("Window"))],
  height: ["num", 0, 8192, union(ELEMENTS, set("Window"))],
  grow: ["grow", 0, 64, ELEMENTS],
  gap: ["num", 0, 512, union(CONTAINERS, SURFACES)],
  padding: ["pad", 0, 512, union(CONTAINERS, SURFACES, set("Button", "Badge"))],
  align: ["enum", 0, ALIGN, union(CONTAINERS, SURFACES)],
  justify: ["enum", 0, JUSTIFY, union(set("Row", "Column", "Stack", "Scroll", "Section", "Tab"), SURFACES)],
  wrap: ["bool", 0, 0, set("Row", "Column", "Text")],
  columns: ["int", 1, 32, set("Grid")],
  color: ["color", 0, 0, set("Text", "Badge", "Progress", "Divider", "Icon", "Section")],
  size: ["size", 0, 4096, set("Text", "Icon", "Spacer")],
  weight: ["enum", 0, WEIGHT, set("Text")],
  outline: ["bool", 0, 0, set("Text", "Badge", "Row", "Column", "Stack", "Grid", "Scroll", "Section", "Hud", "World")],
  title: ["str", 0, 256, set("Section", "Tab", "Window", "DebugPage", "Hud")],
  label: ["str", 0, 256, set("Toggle", "Choice", "Slider", "TextInput", "Keybind")],
  help: ["str", 0, 1024, INPUTS],
  placeholder: ["str", 0, 256, set("TextInput")],
  value: ["value", -1e9, 1e9, set("Toggle", "Choice", "Slider", "Progress", "TextInput", "Keybind")],
  min: ["num", -1e9, 1e9, set("Slider")],
  max: ["num", -1e9, 1e9, set("Slider", "Progress")],
  step: ["num", 0, 1e9, set("Slider")],
  unit: ["str", 0, 16, set("Slider")],
  options: ["options", 0, 0, set("Choice")],
  selected: ["int", 0, CAPS.nodes - 1, set("Tabs", "List")],
  maxLength: ["int", 1, CAPS.textBytes, set("TextInput")],
  disabled: ["bool", 0, 0, INPUTS],
  focusKey: ["str", 0, 64, INPUTS],
  autoFocus: ["bool", 0, 0, INPUTS],
  src: ["str", 1, 256, set("Image")],
  name: ["icon", 0, 64, set("Icon")],
  action: ["enum", 0, ACTION, set("ButtonPrompt")],
  key: ["str", 0, 32, set("ButtonPrompt")],
  region: ["enum", 0, REGION, set("Hud")],
  anchor: ["enum", 0, ANCHOR, set("Hud")],
  margin: ["num", 0, 512, set("Hud")],
  id: ["str", 1, 64, set("Window", "Hud")],
  at: ["at", 0, 0, set("World")],
  offset: ["vec", -100, 100, set("World")],
  maxDistance: ["num", 0.5, WORLD_FAR, set("World")],
  fade: ["num", 0, WORLD_FAR, set("World")],
  occlude: ["enum", 0, OCCLUDE, set("World")],
  billboard: ["bool", 0, 0, set("World")],
  metres: ["num", 0.05, 100, set("World")],
  fit: ["enum", 0, FIT, set("Image")],
  tint: ["color", 0, 0, set("Image")],
  onPress: ["event", 0, 0, set("Button", "List")],
  onChange: ["event", 0, 0, set("Toggle", "Choice", "Slider", "TextInput", "Keybind", "List", "Tabs")],
  onSubmit: ["event", 0, 0, set("TextInput")],
  onFocus: ["event", 0, 0, INPUTS],
  onBlur: ["event", 0, 0, INPUTS],
  onClose: ["event", 0, 0, set("Window", "DebugPage")],
  onOpen: ["event", 0, 0, set("DebugPage")],
  onLayout: ["event", 0, 0, union(ELEMENTS, SURFACES)],
  x: ["num", 0, 8192, set("Window")],
  y: ["num", 0, 8192, set("Window")],
  resizable: ["bool", 0, 0, set("Window")],
  fullscreen: ["bool", 0, 0, set("Window")],
  onMove: ["event", 0, 0, set("Window")],
  onResize: ["event", 0, 0, set("Window")],
  onPointer: ["event", 0, 0, set("Canvas")],
  textAlign: ["enum", 0, ANCHOR, set("Text")],
  follow: ["enum", 0, FOLLOW, set("Scroll", "List")],
  item: ["item", 1, 63, set("Icon")],
};

const bytes = (s) => Buffer.byteLength(s, "utf8");
const isNum = (v) => typeof v === "number" && Number.isFinite(v);
const isInt = (v, lo, hi) => isNum(v) && Math.floor(v) === v && v >= lo && v <= hi;
const NAME = /^[A-Za-z0-9._:-]{1,64}$/;

class Refusal extends Error {}

/** {x, y, z}, each a number from lo to hi (host/modapi/ui.c vec_of) */
function isVec(v, lo, hi) {
  return v !== null && typeof v === "object" && !Array.isArray(v) && Object.keys(v).length === 3
    && ["x", "y", "z"].every((k) => isNum(v[k]) && v[k] >= lo && v[k] <= hi);
}
/** A World's at: {x, y, z} or {actor: {id, generation}} (host/modapi/ui.c at_of) */
function isAt(v) {
  if (v !== null && typeof v === "object" && !Array.isArray(v) && Object.keys(v).length === 1 && "actor" in v) {
    const h = v.actor;
    return h !== null && typeof h === "object" && !Array.isArray(h) && Object.keys(h).length === 2
      && isInt(h.id, 1, 4294967295) && isInt(h.generation, 0, 4294967295);
  }
  return isVec(v, -WORLD_FAR_ORIGIN, WORLD_FAR_ORIGIN);
}

function refuseIf(cond, message) {
  if (cond)
    throw new Refusal(message);
}

/** A prop's value checked as host/modapi/ui.c apply_prop checks it: the message is the refusal's */
function checkProp(type, name, v) {
  const d = P[name];
  refuseIf(!d, `${type} has no prop "${name}" (docs/modding/ui-channel.md lists each element's)`);
  refuseIf(!d[3].has(type), `${type} takes no "${name}"`);
  if (v === null)
    return;
  const [kind, lo, hi] = d;
  switch (kind) {
    case "num":
      refuseIf(!isNum(v) || v < lo || v > hi, `${type}'s "${name}" is a number from ${lo} to ${hi}`);
      break;
    case "int":
      refuseIf(!isInt(v, lo, hi), `${type}'s "${name}" is a whole number from ${lo} to ${hi}`);
      break;
    case "bool":
    case "event":
      refuseIf(typeof v !== "boolean", `${type}'s "${name}" is true or false`
        + (kind === "event" ? " (the reconciler sends true for a handler it holds; never a function)" : ""));
      break;
    case "str":
      refuseIf(typeof v !== "string" || bytes(v) > hi || bytes(v) < lo,
        `${type}'s "${name}" is text of ${lo} to ${hi} bytes`);
      refuseIf(name === "id" && !NAME.test(v),   // (a window's id is its key: the names mount's opts.id takes)
        `${type}'s "id" is 1 to 64 of a-z, A-Z, 0-9, '.', '_', ':' and '-'`);
      break;
    case "enum":
      if (name === "occlude" && typeof v === "boolean")   // (occlude, occlude={false}: "hide" and "none")
        break;
      refuseIf(!hi.includes(v), `${type}'s "${name}" is one of ${hi.map((x) => JSON.stringify(x)).join(", ")}`);
      break;
    case "color":
      refuseIf(!COLORS.includes(v) && !(typeof v === "string" && /^#[0-9a-fA-F]{6}$/.test(v)),
        `${type}'s "${name}" is "accent", "muted", "danger", "ink" or "#rrggbb" (style is tokens, not CSS)`);
      break;
    case "icon":
      refuseIf(!ICONS.includes(v), `Icon's "name" is one of the built-in icons ("heart", "rupee", "star"...: `
        + `docs/modding/ui.md lists them), not "${typeof v === "string" ? v.slice(0, 40) : "?"}"`);
      break;
    case "item":   // (the game's icon of an item: shown by the game, never here)
      refuseIf(typeof v !== "string" || !/^[A-Za-z0-9_]{1,63}$/.test(v),
        `Icon's "item": "${typeof v === "string" ? v.slice(0, 40) : "?"}" is not an item's name (the game's, as `
        + `items.held() and content.read name it: "Item_Bomb")`);
      break;
    case "pad":
      refuseIf(!((isNum(v) && v >= lo && v <= hi) || (Array.isArray(v) && (v.length === 2 || v.length === 4)
        && v.every((x) => isNum(x) && x >= lo && x <= hi))),
        `${type}'s "padding" is a number, [vertical, horizontal] or [top, right, bottom, left], each 0 to 512`);
      break;
    case "grow":
      refuseIf(!(typeof v === "boolean" || (isNum(v) && v >= lo && v <= hi)),
        `${type}'s "grow" is true, false or a number from 0 to 64`);
      break;
    case "size":
      if (type === "Spacer")
        refuseIf(!isNum(v) || v < 0 || v > hi, `Spacer's "size" is a number from 0 to 4096 (its length)`);
      else
        refuseIf(!SIZES.includes(v) && !(isNum(v) && v >= 8 && v <= 96),
          `${type}'s "size" is "small", "body", "large", "title" or a number from 8 to 96`);
      break;
    case "at":
      refuseIf(!isAt(v), `World's "at" is a point {x, y, z} (metres, each within ${WORLD_FAR_ORIGIN} of the origin) or an `
        + "actor {actor: {id, generation}} (its handle's)");
      break;
    case "vec":
      refuseIf(!isVec(v, lo, hi), `World's "offset" is {x, y, z}, metres, each from ${lo} to ${hi}`);
      break;
    case "options":
      refuseIf(!Array.isArray(v) || v.length > OPTIONS_MAX, `Choice's "options" is an array of at most ${OPTIONS_MAX} texts`);
      refuseIf(v.some((o) => typeof o !== "string" || bytes(o) > OPTION_BYTES),
        `Choice's "options" are texts of at most ${OPTION_BYTES} bytes`);
      break;
    case "value":
      if (type === "Toggle")
        refuseIf(typeof v !== "boolean", `Toggle's "value" is true or false`);
      else if (type === "Choice")
        refuseIf(!isInt(v, 0, OPTIONS_MAX - 1), `Choice's "value" is an option's index, 0 to ${OPTIONS_MAX - 1}`);
      else if (type === "Slider" || type === "Progress")
        refuseIf(!isNum(v) || v < lo || v > hi, `${type}'s "value" is a number`);
      else {
        const most = type === "TextInput" ? CAPS.textBytes : 32;
        refuseIf(typeof v !== "string" || bytes(v) > most, `${type}'s "value" is text of at most ${most} bytes`);
      }
      break;
  }
}

function propsBytes(props) {
  let n = 0;
  for (const [k, v] of Object.entries(props)) {
    n += 16;
    if (typeof v === "string")
      n += bytes(v);
    if (k === "options")
      n += v.reduce((s, o) => s + bytes(o) + 1, 0);
  }
  return n;
}

// ---- images: a mod's own PNGs (host/modapi/ui_images.c) ----

/** Why path is no src an Image (or a Canvas's image) may have, or null (ui_images.c modui_image_path_ok) */
export function imagePathProblem(p) {
  if (typeof p === "string" && p.startsWith("capture:"))   // (a thumbnail's src: longshot/capture)
    return /^capture:[0-9]{1,20}$/.test(p) ? null : `"${p.slice(0, 40)}" is not a thumbnail's src`;
  const n = bytes(p);
  if (!n || n > CAPS.imagePath)
    return "an image's src is a path of 1 to 256 bytes in the mod's folder";
  const parts = p.split("/");
  for (let i = 0; i < parts.length; i++) {
    const part = parts[i];
    if (part === "" && i === parts.length - 1 && i > 0)
      return `"${p.slice(0, 80)}" names a folder, not a PNG file`;
    if (part === "" || part === "." || part === "..")
      return `"${p.slice(0, 80)}": an image's src is a path inside the mod's folder ("images/icon.png": no leading '/', `
        + `no empty, "." or ".." part)`;
    if (!/^[A-Za-z0-9._-]+$/.test(part))
      return `"${p.slice(0, 80)}": an image's src is made of a-z, A-Z, 0-9, '.', '_', '-' and '/'`;
  }
  if (n < 5 || !/\.png$/i.test(p))
    return `"${p.slice(0, 80)}": an image is a PNG file of the mod's (its name ends .png)`;
  return null;
}

/** An image read as the game's host reads it: its size from the PNG's header, or why it would not show */
function readImage(dir, src) {
  const file = path.join(dir, ...src.split("/"));
  let data;
  try {
    const st = fs.lstatSync(file);
    if (!st.isFile())
      return { state: "failed", why: `${src}: not a file (a folder or a link)` };
    if (st.size > CAPS.imageFileBytes)
      return { state: "failed", why: `${src}: larger than ${CAPS.imageFileBytes} bytes` };
    data = fs.readFileSync(file);
  } catch {
    return { state: "failed", why: `${src}: no such file in the mod's folder` };
  }
  const sig = [137, 80, 78, 71, 13, 10, 26, 10];
  if (data.length < 33 || sig.some((b, i) => data[i] !== b) || data.toString("latin1", 12, 16) !== "IHDR")
    return { state: "failed", why: "not a PNG file" };
  const width = data.readUInt32BE(16), height = data.readUInt32BE(20);
  if (!width || !height || width > CAPS.imageSide || height > CAPS.imageSide)
    return { state: "failed", why: `the image is ${width} x ${height}: a side is 1 to ${CAPS.imageSide} pixels` };
  if (data[28] !== 0)
    return { state: "failed", why: "an interlaced PNG (save it not interlaced)" };
  if (width * height * 4 > CAPS.imageBytes)
    return { state: "failed", why: `it is ${width} x ${height} pixels: an image may be at most ${CAPS.imageBytes} bytes `
      + "decoded (1024 x 1024, 2048 x 512)" };
  return { state: "ready", width, height, bytes: width * height * 4 };
}

// ---- a Canvas's draw list (host/modapi/ui.c draw_one) ----

const DRAW_PARTS = { rect: 9, line: 7, circle: 7, path: 6, text: 8, image: 8, clip: 5, unclip: 1 };
const DRAW_FORMS = {
  rect: `["rect", x, y, w, h, fill, stroke, lineWidth, radius]`, line: `["line", x1, y1, x2, y2, color, lineWidth]`,
  circle: `["circle", x, y, r, fill, stroke, lineWidth]`, path: `["path", [x0, y0, x1, y1, ...], fill, stroke, lineWidth, closed]`,
  text: `["text", x, y, text, color, size, align, bold]`, image: `["image", src, x, y, w, h, tint, fit]`,
  clip: `["clip", x, y, w, h]`, unclip: `["unclip"]` };
const DRAW_NAMES = "rect, line, circle, path, text, image, clip, unclip";
const drawColorOk = (v) => v === null || COLORS.includes(v) || (typeof v === "string" && /^#(?:[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$/.test(v));

/** A draw list's commands as objects, for a test to read */
function drawObject(c) {
  switch (c[0]) {
    case "rect": return { op: "rect", x: c[1], y: c[2], w: c[3], h: c[4], fill: c[5], stroke: c[6], lineWidth: c[7], radius: c[8] };
    case "line": return { op: "line", x1: c[1], y1: c[2], x2: c[3], y2: c[4], color: c[5], lineWidth: c[6] };
    case "circle": return { op: "circle", x: c[1], y: c[2], r: c[3], fill: c[4], stroke: c[5], lineWidth: c[6] };
    case "path": {
      const points = [];
      for (let i = 0; i < c[1].length; i += 2)
        points.push([c[1][i], c[1][i + 1]]);
      return { op: "path", points, fill: c[2], stroke: c[3], lineWidth: c[4], closed: c[5] };
    }
    case "text": return { op: "text", x: c[1], y: c[2], text: c[3], color: c[4], size: c[5], align: c[6], bold: c[7] };
    case "image": return { op: "image", src: c[1], x: c[2], y: c[3], w: c[4], h: c[5], tint: c[6], fit: c[7] };
    case "clip": return { op: "clip", x: c[1], y: c[2], w: c[3], h: c[4] };
    default: return { op: "unclip" };
  }
}

function fits(p, c) {
  if (!PARENTS.has(p))
    return "takes no children";
  if (SURFACES.has(c))
    return "cannot hold a surface (Hud, Window, SettingsPage, DebugPage and World are mounted, not inserted)";
  if (p === "Tabs" && c !== "Tab")
    return "holds only Tab";
  if (c === "Tab" && p !== "Tabs")
    return "cannot hold a Tab (a Tab goes in Tabs)";
  return null;
}

const HANDLER = { press: "onPress", change: "onChange", submit: "onSubmit", focus: "onFocus", blur: "onBlur",
  close: "onClose", layout: "onLayout", move: "onMove", resize: "onResize", pointer: "onPointer", open: "onOpen" };
const POINTER_KINDS = new Set(["move", "down", "up", "leave"]);

/**
 * A node of the mod's tree: {id, type, props, text, children, parent, slot}. Read only: what the host holds.
 * @typedef {{id: number, type: string, props: object, text: string, children: UiNode[], parent: UiNode | null,
 *   slot: string | null}} UiNode
 */

export class FakeUi {
  /**
   * @param {string} modId  the mod's own id (what its slots are filled by)
   * @param {(p: string) => boolean} [granted]  whether the mod holds a permission (a surface needs its own: ui.hud,
   *   ui.window, ui.settings; a slot any of them), as host/modapi/ui.c's mount checks; all granted when not given
   */
  constructor(modId, granted = () => true, { modDir = null } = {}) {
    this.modId = modId;
    this._granted = granted;
    /** the mod's folder, where its images are read from (null: none, so every image fails) */
    this._modDir = modDir;
    /** the images its tree shows, by src: {state, width, height, bytes, why} as the game's host would have them */
    this._images = new Map();
    /** @type {Map<number, any>} */
    this._nodes = new Map();
    /** mounts: {node, surface, opts, order, closed} */
    this._mounts = [];
    this._order = 0;
    /** the window with the focus: its root's node id (0 none); an open debug page's too */
    this._focused = 0;
    /** the debug page's key, the player's (the host's Open debug page row: none by default), and how it was opened last
     *  ("mods": its Debug line, so that its close comes back to the mod's page; "key"; null while closed) */
    this._debugKey = null;
    this._debugFrom = null;
    /** where the player is after the debug page closed: "mods" (the mod's page in the Mods tab, its Debug line selected)
     *  or "game"; null before */
    this.debugBackTo = null;
    /** batches applied and refused */
    this.commits = 0;
    this.refused = [];
    /** the last batch, as the reconciler sent it */
    this.lastBatch = null;
    this._events = [];
  }

  // ---- the host's side: a batch ----

  /** Applies a batch (its JSON text) whole, or refuses it whole: null, or why */
  apply(text) {
    if (bytes(text) > CAPS.batchBytes)
      return `the batch is ${bytes(text)} bytes of JSON, over the ${CAPS.batchBytes} a batch may be`;
    let batch;
    try {
      batch = JSON.parse(text);
    } catch (e) {
      return `the batch is not JSON the host takes: ${e.message}`;
    }
    if (!Array.isArray(batch))
      return "a batch is an array of ops";
    if (batch.length > CAPS.ops)
      return `a batch has at most ${CAPS.ops} ops`;
    const saved = this._save();
    let index = -1, name = "?";
    try {
      this._dead = new Set();
      this._drew = false;
      this._held = new Set(this._srcsUsed());   // (the images the tree holds: they stay held until the batch is kept)
      for (index = 0; index < batch.length; index++) {
        const op = batch[index];
        name = "?";
        refuseIf(!Array.isArray(op) || typeof op[0] !== "string", "an op is an array that starts with its name");
        refuseIf(op.length > 4, "too many parts");
        name = op[0];
        const fn = this["_op_" + name];
        refuseIf(typeof fn !== "function",
          `"${name}" is no op: create, set, text, insert, remove, reset, mount, unmount, slot, draw`);
        fn.call(this, op);
      }
      index = -1;
      this._depthOk();
      if (this._drew)
        this._drawsOk();
      for (const id of this._dead)
        this._nodes.delete(id);
      this._settleImages();
      this.commits++;
      this.lastBatch = batch;
      return null;
    } catch (e) {
      this._restore(saved);
      if (!(e instanceof Refusal))
        throw e;
      const why = index >= 0 ? `op ${index} (${name}): ${e.message}` : e.message;
      this.refused.push(why);
      return why;
    }
  }

  _save() {
    return {
      // (a draw list is never changed, only replaced: kept as it is)
      nodes: new Map([...this._nodes].map(([id, n]) => [id, { ...n, props: { ...n.props }, children: [...n.children] }])),
      mounts: this._mounts.map((m) => ({ ...m, opts: { ...m.opts } })),
      order: this._order,
      focused: this._focused,
    };
  }

  _restore(s) {
    this._nodes = s.nodes;
    this._mounts = s.mounts;
    this._order = s.order;
    this._focused = s.focused;
  }

  _id(v, what) {
    refuseIf(!isInt(v, 1, 2147483647), `${what} is a node id, a whole number from 1 to 2^31 - 1`);
    return v;
  }

  _node(v, what) {
    const id = this._id(v, what);
    const n = this._nodes.get(id);
    refuseIf(!n || this._dead.has(id), `${what} ${id} is no node of the mod's${n ? " (removed by this batch)" : ""}`);
    return n;
  }

  _live() {
    return this._nodes.size - this._dead.size;
  }

  _props(type, base, obj) {
    refuseIf(obj !== null && obj !== undefined && (typeof obj !== "object" || Array.isArray(obj)),
      "props are an object of plain values");
    const out = { ...base };
    for (const [k, v] of Object.entries(obj ?? {})) {
      checkProp(type, k, v);
      if (k === "src" && v !== null)
        this._holdImage(v, `Image's "src"`);
      if (v === null)
        delete out[k];
      else
        out[k] = v;
    }
    const b = propsBytes(out);
    refuseIf(b > CAPS.propsBytes, `its props come to ${b} bytes, over the ${CAPS.propsBytes} a node may have`);
    return out;
  }

  _op_create(a) {
    refuseIf(a.length !== 4, `["create", id, type, props]`);
    const id = this._id(a[1], "its id");
    const was = this._nodes.get(id);
    refuseIf(was, `node ${id} ${was && this._dead.has(id) ? "was removed by this batch: an id is used again only after "
      + "the commit that removed it" : "already exists"}`);
    refuseIf(typeof a[2] !== "string", "its type is an element's name");
    refuseIf(!TYPES.includes(a[2]), `"${String(a[2]).slice(0, 40)}" is not an element (docs/modding/ui-channel.md lists them)`);
    refuseIf(this._live() >= CAPS.nodes, `a mod may have ${CAPS.nodes} nodes`);
    const props = this._props(a[2], {}, a[3]);
    this._nodes.set(id, { id, type: a[2], props, text: "", children: [], parent: null, slot: null, draw: null });
  }

  _op_set(a) {
    refuseIf(a.length !== 3, `["set", id, props]`);
    const n = this._node(a[1], "its id");
    refuseIf(a[2] === null || typeof a[2] !== "object" || Array.isArray(a[2]), "props are an object of plain values");
    n.props = this._props(n.type, n.props, a[2]);
  }

  _op_text(a) {
    refuseIf(a.length !== 3, `["text", id, string]`);
    const n = this._node(a[1], "its id");
    refuseIf(n.type !== "Text", `node ${n.id} is a ${n.type}: only a Text has text`);
    refuseIf(typeof a[2] !== "string", "a Text's text is a string");
    refuseIf(bytes(a[2]) > CAPS.textBytes, `a Text's text is at most ${CAPS.textBytes} bytes (it has ${bytes(a[2])})`);
    n.text = a[2];
  }

  _op_insert(a) {
    refuseIf(a.length !== 4, `["insert", parentId, id, beforeId or 0]`);
    const parent = this._node(a[1], "its parent");
    const n = this._node(a[2], "its node");
    const before = a[3] === 0 ? null : this._node(a[3], "before");
    const no = fits(parent.type, n.type);
    refuseIf(no, `a ${parent.type} ${no}`);
    refuseIf(this._mountOf(n), `node ${n.id} is mounted: unmount it before it goes into a tree`);
    refuseIf(before && (before.parent !== parent.id || before === n), `node ${before?.id} is not a child of node ${parent.id}`);
    for (let p = parent; p; p = p.parent ? this._nodes.get(p.parent) : null)
      refuseIf(p === n, `node ${n.id} would be inside itself`);
    this._unlink(n);
    const at = before ? parent.children.indexOf(before.id) : parent.children.length;
    parent.children.splice(at, 0, n.id);
    n.parent = parent.id;
  }

  _unlink(n) {
    if (n.parent) {
      const p = this._nodes.get(n.parent);
      p.children.splice(p.children.indexOf(n.id), 1);
      n.parent = null;
    }
  }

  _op_remove(a) {
    refuseIf(a.length !== 2, `["remove", id]`);
    const n = this._node(a[1], "its id");
    if (this._mountOf(n))
      this._unmountNode(n);
    this._unlink(n);
    const mark = (x) => {
      this._dead.add(x.id);
      if (this._mountOf(x))
        this._unmountNode(x);
      for (const c of x.children)
        mark(this._nodes.get(c));
    };
    mark(n);
  }

  // ["reset"]: every node of the mod's removed, as "remove" of each root (host/modapi/ui.c op_reset)
  _op_reset(a) {
    refuseIf(a.length !== 1, `["reset"]`);
    for (const n of [...this._nodes.values()])
      if (n.parent === null && !this._dead.has(n.id))
        this._op_remove(["remove", n.id]);
  }

    _unmountNode(n) {
    this._mounts = this._mounts.filter((m) => m.node !== n.id);
  }

  /** The window that has the focus (the game's input), mounted and open: its id, or null */
  focused() {
    const m = this._mounts.find((x) => x.node === this._focused && x.surface === "window" && !x.closed);
    return m ? m.opts.id : null;
  }

  /** Whether one of the mod's windows has the focus (or its debug page is open, which has it): the game gets none of the
   *  player's input then (vk_replay.cpp option 1), its keys reach no action */
  hasFocusedWindow() {
    return this.focused() !== null || this._mounts.some((m) => m.surface === "debug" && !m.closed && this._focused === m.node);
  }

  /** Whether one of the mod's windows is mounted and open, or its debug page (a pointer capture applies then:
   *  host/modapi/ui.c) */
  hasOpenWindow() {
    return this._mounts.some((m) => (m.surface === "window" || m.surface === "debug") && !m.closed);
  }

  _mountOf(n) {
    return this._mounts.find((m) => m.node === n.id) ?? null;
  }

  _op_unmount(a) {
    refuseIf(a.length !== 2, `["unmount", id]`);
    const n = this._node(a[1], "its id");
    refuseIf(!this._mountOf(n), `node ${n.id} is not mounted`);
    this._unmountNode(n);
  }

  _op_mount(a) {
    refuseIf(a.length !== 3 && a.length !== 4, `["mount", id, surface, opts]`);
    const n = this._node(a[1], "its id");
    const sname = a[2];
    refuseIf(typeof sname !== "string", `the surface is "hud", "window", "settings", "debug", "world" or "slot"`);
    refuseIf(!["hud", "window", "settings", "debug", "world", "slot"].includes(sname),
      `"${sname.slice(0, 20)}" is no surface: "hud", "window", "settings", "debug", "world" or "slot"`);
    const opts = a.length === 4 ? a[3] : null;
    refuseIf(opts !== null && (typeof opts !== "object" || Array.isArray(opts)), "opts are an object");
    refuseIf(n.parent, `node ${n.id} is in a tree: a root is mounted, not a child`);
    const need = { hud: ["ui.hud"], window: ["ui.window"], settings: ["ui.settings"], debug: ["ui.settings"], world: ["gfx.world"],
      slot: ["ui.hud", "ui.window", "ui.settings"] }[sname];
    refuseIf(!need.some((p) => this._granted(p)), `mounting on "${sname}" needs the permission ${need.join(" or ")}`
      + " (mod.json's permissions)");
    const own = { hud: "Hud", window: "Window", settings: "SettingsPage", debug: "DebugPage", world: "World", slot: null }[sname];
    refuseIf(SURFACES.has(n.type) && n.type !== own, `a ${n.type} cannot be mounted on "${sname}"`);
    const want = { node: n.id, surface: sname, opts: {}, focus: false, closed: false };
    for (const [k, v] of Object.entries(opts ?? {})) {
      const ok = (sname === "hud" && ((k === "region" && REGION.includes(v)) || (k === "anchor" && ANCHOR.includes(v))
          || (k === "margin" && isNum(v) && v >= 0 && v <= 512) || (k === "hideWithGame" && typeof v === "boolean")))
        || (sname === "window" && ((k === "id" && typeof v === "string" && NAME.test(v))
          || (k === "title" && typeof v === "string" && bytes(v) <= 256) || (k === "focus" && typeof v === "boolean")))
        || (sname === "slot" && ((k === "mod" && typeof v === "string" && bytes(v) <= 256)
          || (k === "name" && typeof v === "string" && NAME.test(v))))
        || (sname === "world" && ((k === "at" && isAt(v)) || (k === "offset" && isVec(v, -100, 100))
          || (k === "maxDistance" && isNum(v) && v >= 0.5 && v <= WORLD_FAR) || (k === "fade" && isNum(v) && v >= 0
          && v <= WORLD_FAR) || (k === "occlude" && (typeof v === "boolean" || OCCLUDE.includes(v)))));
      refuseIf(!ok, `"${sname}"'s opts take no "${k.slice(0, 40)}" of that value (docs/modding/ui-channel.md, Surfaces)`);
      want.opts[k] = v;
    }
    if (sname === "window" && !want.opts.id) {
      refuseIf(!n.props.id, "a window needs an id (its opts' \"id\", or the Window's)");
      want.opts.id = n.props.id;
    }
    refuseIf(sname === "slot" && (!want.opts.mod || !want.opts.name), "a slot's opts are {mod: its owner's id, name}");
    refuseIf(sname === "world" && !want.opts.at && !(n.type === "World" && n.props.at),
      "a World root needs a place: its opts' \"at\", or the World's");
    if (this._mountOf(n)) {
      const m = this._mountOf(n);
      refuseIf(!(m.surface === "window" && sname === "window" && m.closed), `node ${n.id} is mounted already`);
    }
    const others = this._mounts.filter((m) => m.node !== n.id);
    refuseIf(sname === "settings" && others.some((m) => m.surface === "settings"), "the mod's settings page is mounted already");
    refuseIf(sname === "debug" && others.some((m) => m.surface === "debug"), "the mod's debug page is mounted already");
    refuseIf(sname === "window" && others.some((m) => m.surface === "window" && m.opts.id === want.opts.id),
      `the mod has a window "${want.opts.id}" already`);
    refuseIf(sname === "window" && others.filter((m) => m.surface === "window").length >= CAPS.windows,
      `a mod may have ${CAPS.windows} windows`);
    refuseIf(sname === "hud" && others.filter((m) => m.surface === "hud").length >= CAPS.hudRoots,
      `a mod may have ${CAPS.hudRoots} HUD roots`);
    refuseIf(sname === "slot" && others.filter((m) => m.surface === "slot").length >= CAPS.slotFills,
      `a mod may fill ${CAPS.slotFills} slots`);
    refuseIf(sname === "world" && others.filter((m) => m.surface === "world").length >= CAPS.worldRoots,
      `a mod may have ${CAPS.worldRoots} World roots`);
    want.order = ++this._order;
    want.focus = sname === "window" && want.opts.focus === true;
    want.closed = sname === "debug";   // (a debug page starts closed: the player opens it)
    this._mounts = [...others, want];
    if (want.focus)   // (it takes the focus as it opens: asked by its mod)
      this._focused = n.id;
  }

  _op_slot(a) {
    refuseIf(a.length !== 3, `["slot", id, name or null]`);
    const n = this._node(a[1], "its id");
    if (a[2] !== null) {
      refuseIf(typeof a[2] !== "string" || !NAME.test(a[2]),
        "a slot's name is 1 to 64 of a-z, A-Z, 0-9, '.', '_', ':' and '-'");
      refuseIf(!PARENTS.has(n.type) || SURFACES.has(n.type) || n.type === "Tabs",
        `a ${n.type} cannot be a slot (a slot holds other mods' roots: a container, a Button or a Badge)`);
      for (const o of this._nodes.values())
        refuseIf(o !== n && !this._dead.has(o.id) && o.slot === a[2], `the mod has a slot "${a[2]}" already (node ${o.id})`);
      const count = [...this._nodes.values()].filter((o) => o.slot && !this._dead.has(o.id)).length;
      refuseIf(!n.slot && count >= CAPS.slots, `a mod may declare ${CAPS.slots} slots`);
    }
    n.slot = a[2];
  }

  // ---- images and draw lists ----

  /** The srcs the live tree shows: its Images' and its canvases' image commands */
  _srcsUsed() {
    const out = new Set();
    for (const n of this._nodes.values()) {
      if (this._dead?.has(n.id))
        continue;
      if (n.type === "Image" && typeof n.props.src === "string")
        out.add(n.props.src);
      for (const c of n.draw ?? [])
        if (c[0] === "image")
          out.add(c[1]);
    }
    return out;
  }

  /** An image the batch shows: refused as the host refuses it (a src no file of the mod's may have, one more than 64) */
  _holdImage(src, what) {
    const why = imagePathProblem(src);
    refuseIf(why, `${what}: ${why}`);
    if (!this._held.has(src)) {
      refuseIf(this._held.size >= CAPS.images,
        `${what}: a mod may show ${CAPS.images} image files at once ("${src.slice(0, 80)}" would be one more)`);
      this._held.add(src);
    }
  }

  /** After a batch is kept: each image the tree shows read (once), counted against the mod's 16 MiB; the others let go */
  _settleImages() {
    const used = this._srcsUsed();
    for (const src of [...this._images.keys()])
      if (!used.has(src))
        this._images.delete(src);
    let total = 0;
    for (const im of this._images.values())
      total += im.state === "ready" ? im.bytes : 0;
    for (const src of used) {
      if (this._images.has(src))
        continue;
      // (a thumbnail: its pixels are the game's, given by the capture fake; the mod's PNGs from its folder)
      let im = src.startsWith("capture:") ? (this._captured?.(src) ?? { state: "failed", why: "no such thumbnail" })
        : this._modDir ? readImage(this._modDir, src) : { state: "failed", why: "the mod has no folder to read it from" };
      if (im.state === "ready" && total + im.bytes > CAPS.imagesBytes)
        im = { state: "failed", why: `the mod's images would come to ${total + im.bytes} bytes decoded, over the `
          + `${CAPS.imagesBytes} a mod's may (16 MiB)` };
      if (im.state === "ready")
        total += im.bytes;
      this._images.set(src, { src, ...im });
    }
  }

  _op_draw(a) {
    refuseIf(a.length !== 3, `["draw", id, commands]`);
    const n = this._node(a[1], "its id");
    refuseIf(n.type !== "Canvas", `node ${n.id} is a ${n.type}: only a Canvas draws`);
    refuseIf(!Array.isArray(a[2]), "a draw list is an array of commands");
    refuseIf(a[2].length > CAPS.canvasCommands, `a Canvas draws at most ${CAPS.canvasCommands} commands (it has ${a[2].length})`);
    let depth = 0, points = 0, text = 0;
    const C = CAPS.coord;
    a[2].forEach((c, k) => {
      refuseIf(!Array.isArray(c) || typeof c[0] !== "string",
        `command ${k}: a command is an array that starts with its name (${DRAW_NAMES})`);
      const op = c[0];
      refuseIf(!Object.hasOwn(DRAW_PARTS, op), `command ${k}: "${op.slice(0, 20)}" is no command (${DRAW_NAMES})`);
      refuseIf(c.length !== DRAW_PARTS[op], `command ${k} (${op}) is ${DRAW_FORMS[op]}`);
      const num = (i, lo, hi, what) => refuseIf(!(isNum(c[i]) && c[i] >= lo && c[i] <= hi),
        `command ${k} (${op}): ${what} is a number from ${lo} to ${hi}`);
      const color = (i, what) => refuseIf(!drawColorOk(c[i]),
        `command ${k} (${op}): ${what} is null, "accent", "muted", "danger", "ink", "#rrggbb" or "#rrggbbaa"`);
      switch (op) {
        case "rect":
          num(1, -C, C, "x"), num(2, -C, C, "y"), num(3, 0, C, "w"), num(4, 0, C, "h");
          color(5, "fill"), color(6, "stroke"), num(7, 0, 64, "lineWidth"), num(8, 0, C / 2, "radius");
          break;
        case "line":
          num(1, -C, C, "x1"), num(2, -C, C, "y1"), num(3, -C, C, "x2"), num(4, -C, C, "y2");
          color(5, "color"), num(6, 0, 64, "lineWidth");
          break;
        case "circle":
          num(1, -C, C, "x"), num(2, -C, C, "y"), num(3, 0, C / 2, "r");
          color(4, "fill"), color(5, "stroke"), num(6, 0, 64, "lineWidth");
          break;
        case "path": {
          const pts = c[1];
          refuseIf(!Array.isArray(pts) || pts.length % 2 || pts.length < 4 || pts.length > 2 * CAPS.pathPoints,
            `command ${k} (path): its points are [x0, y0, x1, y1, ...], 2 to ${CAPS.pathPoints} points`);
          refuseIf(points + pts.length / 2 > CAPS.canvasPoints,
            `command ${k} (path): a canvas's paths have at most ${CAPS.canvasPoints} points together`);
          refuseIf(!pts.every((v) => isNum(v) && v >= -C && v <= C),
            `command ${k} (path): a point's x and y are numbers from ${-C} to ${C}`);
          points += pts.length / 2;
          color(2, "fill"), color(3, "stroke"), num(4, 0, 64, "lineWidth");
          refuseIf(typeof c[5] !== "boolean", `command ${k} (path): closed is true or false`);
          break;
        }
        case "text":
          num(1, -C, C, "x"), num(2, -C, C, "y");
          refuseIf(typeof c[3] !== "string" || bytes(c[3]) > CAPS.drawText,
            `command ${k} (text): its text is a string of at most ${CAPS.drawText} bytes`);
          refuseIf(text + bytes(c[3]) > CAPS.canvasText,
            `command ${k} (text): a canvas's texts are at most ${CAPS.canvasText} bytes together`);
          text += bytes(c[3]);
          color(4, "color"), num(5, 8, 96, "size");
          refuseIf(!["start", "center", "end"].includes(c[6]), `command ${k} (text): align is "start", "center" or "end"`);
          refuseIf(typeof c[7] !== "boolean", `command ${k} (text): bold is true or false`);
          break;
        case "image":
          refuseIf(typeof c[1] !== "string", `command ${k} (image): its src is a path of the mod's folder`);
          num(2, -C, C, "x"), num(3, -C, C, "y"), num(4, 0, C, "w"), num(5, 0, C, "h");
          color(6, "tint");
          refuseIf(!FIT.includes(c[7]), `command ${k} (image): fit is "contain", "cover", "fill" or "none"`);
          this._holdImage(c[1], `command ${k} (image)`);
          break;
        case "clip":
          num(1, -C, C, "x"), num(2, -C, C, "y"), num(3, 0, C, "w"), num(4, 0, C, "h");
          refuseIf(++depth > CAPS.clipDepth, `command ${k} (clip): clips go ${CAPS.clipDepth} deep at most`);
          break;
        case "unclip":
          refuseIf(!depth, `command ${k} (unclip): no clip is open`);
          depth--;
          break;
      }
    });
    n.draw = a[2].length ? a[2] : null;
    this._drew = true;
  }

  _drawsOk() {
    let total = 0;
    for (const n of this._nodes.values())
      if (!this._dead.has(n.id) && n.draw)
        total += n.draw.length;
    refuseIf(total > CAPS.drawCommands,
      `the mod's canvases would draw ${total} commands together, over the ${CAPS.drawCommands} a mod's may`);
  }

  _depthOk() {
    const depth = (n) => 1 + Math.max(0, ...n.children.map((c) => depth(this._nodes.get(c))));
    for (const n of this._nodes.values())
      if (!n.parent && !this._dead.has(n.id))
        refuseIf(depth(n) > CAPS.depth, `node ${n.id}'s tree is deeper than ${CAPS.depth}`);
  }

  // ---- what a test reads ----

  /** A node as a test sees it: its fields, its children as nodes */
  node(id) {
    const n = this._nodes.get(id);
    if (!n)
      return null;
    return {
      id: n.id, type: n.type, props: { ...n.props }, text: n.text, slot: n.slot,
      parent: n.parent,
      get children() {
        return n.children.map((c) => this._ui.node(c));
      },
      _ui: this,
    };
  }

  /** The mounts, in the order they were made: {surface, root, id (a window's), opts, open, focused} */
  mounts() {
    const focused = this.focused();
    return this._mounts.slice().sort((a, b) => a.order - b.order)
      .map((m) => ({ surface: m.surface, root: this.node(m.node), id: m.opts.id ?? null, opts: { ...m.opts },
        open: !m.closed, focused: m.surface === "window" && focused !== null && m.opts.id === focused }));
  }

  /** The HUD's roots shown: while the game hides its own HUD (game.setGameHudShown(false)), only those mounted with
   *  hideWithGame false (host/modapi/ui.c surfaces_of) */
  hud() {
    const hidden = this._world?.gameHudShown?.() === false;
    return this.mounts().filter((m) => m.surface === "hud" && !(hidden && m.opts.hideWithGame !== false))
      .map((m) => m.root);
  }

  /** A window by its id (or null): {root, title, open} */
  window(id) {
    return this.mounts().find((m) => m.surface === "window" && m.id === id) ?? null;
  }

  /** A window's tree as it is now, as one batch of the channel's ops (create, text, insert, mount: no draw lists), the
   *  text of JSON the game's host takes: what tests/test_modui_layout.py lays out with the game's own host and layout */
  batch(id) {
    const m = this._mounts.find((x) => x.surface === "window" && x.opts.id === id);
    if (!m)
      throw new Error(`no window "${id}" is mounted`);
    const ops = [];
    const walk = (nid) => {
      const n = this._nodes.get(nid);
      ops.push(["create", n.id, n.type, n.props]);
      if (n.type === "Text")
        ops.push(["text", n.id, n.text]);
      for (const c of n.children) {
        walk(c);
        ops.push(["insert", n.id, c, 0]);
      }
    };
    walk(m.node);
    ops.push(["mount", m.node, "window", m.opts]);
    return JSON.stringify(ops);
  }

  /** The windows shown (mounted and not closed by the player) */
  windows() {
    return this.mounts().filter((m) => m.surface === "window" && m.open);
  }

  /**
   * The World roots, in the order mounted, each placed as the game's host places it this frame (host/modapi/ui.c
   * world_resolve): {root, at, offset, maxDistance, fade, occlude ("hide", "fade", "none", "depth"), occluded, visible,
   * billboard, metres, metresPx (its metres as virtual px at its point this frame, the height the renderer scales it to; 0
   * without metres), point (its at plus its offset, metres: where an occlude "depth" root stands in the scene; null while
   * hidden), x, y (the 1920x1080 virtual space), fx, fy (fractions
   * of the picture), depth, distance, alpha}. Hidden (visible false) behind the camera, off the picture, beyond
   * maxDistance, its actor gone, or with no camera. The fake game gives the camera and the actors (this._world).
   */
  worlds() {
    return this._mounts.filter((m) => m.surface === "world").sort((a, b) => a.order - b.order).map((m) => {
      const n = this._nodes.get(m.node);
      const el = n.type === "World" ? n.props : {};
      const at = m.opts.at ?? el.at ?? null, offset = m.opts.offset ?? el.offset ?? { x: 0, y: 0, z: 0 };
      const far = m.opts.maxDistance ?? el.maxDistance ?? WORLD_DISTANCE;
      const fade = m.opts.fade ?? el.fade ?? far * WORLD_FADE_SHARE;
      // (occlude: as the host sends it to the renderer. The fake game draws no scene, so nothing is behind one: occluded
      // stays false, as the game's own is until the renderer's first depth copy is read)
      const occlude = occludeOf(m.opts.occlude ?? el.occlude);
      const metres = el.metres ?? 0;
      const out = { root: this.node(m.node), at, offset, maxDistance: far, fade, occlude, occluded: false, visible: false,
        billboard: el.billboard === true, metres, metresPx: 0, point: null, x: 0, y: 0, fx: 0, fy: 0, depth: 0, distance: 0,
        alpha: 0 };
      const w = this._world;
      const base = !at || !w ? null : at.actor ? w.actorPosition(at.actor.id, at.actor.generation) : at;
      const point = base ? { x: base.x + offset.x, y: base.y + offset.y, z: base.z + offset.z } : null;
      const pr = point ? w.project(point) : null;
      if (pr && pr.inFront && pr.fx >= -0.1 && pr.fx <= 1.1 && pr.fy >= -0.1 && pr.fy <= 1.2 && pr.distance <= far) {
        const alpha = fade > 0 ? Math.min(1, (far - pr.distance) / fade) : 1;
        if (alpha > 0.004)
          Object.assign(out, { visible: true, point, x: pr.x, y: pr.y, fx: pr.fx, fy: pr.fy, depth: pr.depth,
            distance: pr.distance, alpha, metresPx: metres > 0 ? metres * pr.pxPerMetre : 0 });
      }
      return out;
    });
  }

  /** The settings page's root, or null */
  settingsPage() {
    return this.mounts().find((m) => m.surface === "settings")?.root ?? null;
  }

  /** The debug page, mounted: {root, title, open, from ("mods", "key" or null while closed)}; null when it has none (and
   *  the mod's page in the Mods tab shows no Debug line and no Open debug page key) */
  debugPage() {
    const m = this._mounts.find((x) => x.surface === "debug");
    if (!m)
      return null;
    const n = this._nodes.get(m.node);
    return { root: this.node(m.node), title: n.props.title ?? "", open: !m.closed, from: m.closed ? null : this._debugFrom };
  }

  /** The roots the mod put in slots: {mod, name, root}. Its own slots are filled in the tree too (text(), find()) */
  fills() {
    return this.mounts().filter((m) => m.surface === "slot").map((m) => ({ mod: m.opts.mod, name: m.opts.name,
      root: m.root }));
  }

  /** The roots shown, as the screen composes them: the HUD, the open windows, the settings page */
  _shown() {
    return this._mounts.filter((m) => m.surface !== "slot" && !m.closed).sort((a, b) => a.order - b.order)
      .map((m) => this._nodes.get(m.node));
  }

  // the children as composed: a slot's own, then the roots that fill it (this mod's: it is the only one here)
  _kids(n) {
    const kids = n.children.map((c) => this._nodes.get(c));
    if (n.slot)
      for (const m of this._mounts.slice().sort((a, b) => a.order - b.order))
        if (m.surface === "slot" && m.opts.mod === this.modId && m.opts.name === n.slot)
          kids.push(this._nodes.get(m.node));
    return kids;
  }

  /** All the text under a node (or the screen), joined by spaces: what a player reads */
  text(of) {
    const parts = [];
    const walk = (n) => {
      if (n.type === "Text" && n.text)
        parts.push(n.text);
      for (const c of this._kids(n))
        walk(c);
    };
    for (const n of of ? [this._raw(of)] : this._shown())
      walk(n);
    return parts.join(" ");
  }

  _raw(x) {
    const id = typeof x === "number" ? x : x?.id;
    const n = this._nodes.get(id);
    if (!n)
      throw new Error(`no node ${id} in the mod's UI`);
    return n;
  }

  /**
   * The nodes shown that match: a string is a node whose own text (a Text), or whose text inside (a Button, a Badge),
   * is exactly it; a RegExp tests that text; an object matches its fields: {type, text, label, title, id, props: {...}}.
   */
  findAll(query, { within } = {}) {
    const match = matcher(this, query);
    const out = [];
    const walk = (n) => {
      if (match(n))
        out.push(this.node(n.id));
      for (const c of this._kids(n))
        walk(c);
    };
    for (const n of within ? [this._raw(within)] : this._shown())
      walk(n);
    return out;
  }

  /** The one node shown that matches (findAll's query); throws, showing the screen, when none or several do */
  find(query, options) {
    const all = this.findAll(query, options);
    if (all.length !== 1)
      throw new Error(`${all.length ? all.length + " nodes match" : "no node matches"} ${describeQuery(query)} in the `
        + `mod's UI:\n${this.toString() || "(nothing shown)"}`);
    return all[0];
  }

  /** Like find, null when none matches */
  query(query, options) {
    const all = this.findAll(query, options);
    return all.length ? all[0] : null;
  }

  /** A Canvas's draw list as the game would draw it: its commands as objects ({op: "circle", x, y, r, fill, ...}), in
   *  order; [] when it draws nothing. target: the node, or a query (find's) */
  canvas(target) {
    const n = this._raw(typeof target === "object" && target !== null && "id" in target ? target : this.find(target ?? { type: "Canvas" }));
    if (n.type !== "Canvas")
      throw new Error(`node ${n.id} is a ${n.type}, not a Canvas`);
    return (n.draw ?? []).map(drawObject);
  }

  /** An image as the game would show it: {src, state: "ready" | "failed", width, height, bytes, why}. target: an Image
   *  node, a query (find's), or a src */
  image(target) {
    let src = target;
    if (typeof target !== "string" || !this._images.has(target)) {
      const n = this._raw(typeof target === "object" && target !== null && "id" in target ? target : this.find(target ?? { type: "Image" }));
      if (n.type !== "Image")
        throw new Error(`node ${n.id} is a ${n.type}, not an Image`);
      src = n.props.src;
    }
    const im = this._images.get(src);
    if (!im)
      throw new Error(`the mod's UI shows no image "${src}"`);
    return { ...im };
  }

  /** Every image the mod's tree shows, as image() gives each */
  images() {
    return [...this._images.values()].map((im) => ({ ...im }));
  }

  /** The screen as text, one node a line: `Button #7 {onPress} "OK"`, for messages and snapshot asserts */
  toString() {
    const lines = [];
    const walk = (n, indent) => {
      const props = Object.entries(n.props).map(([k, v]) => v === true ? k : `${k}=${JSON.stringify(v)}`).join(" ");
      lines.push(`${indent}${n.type}${props ? " {" + props + "}" : ""}${n.type === "Text" ? " " + JSON.stringify(n.text)
        : ""}${n.slot ? " [slot " + n.slot + "]" : ""}${n.type === "Canvas" ? ` [${(n.draw ?? []).length} commands]` : ""}`);
      for (const c of this._kids(n))
        walk(c, indent + "  ");
    };
    for (const m of this._mounts.slice().sort((a, b) => a.order - b.order)) {
      if (m.closed || (m.surface === "slot" && m.opts.mod === this.modId))
        continue;
      lines.push(`[${m.surface}${m.opts.id ? " " + m.opts.id : ""}${m.surface === "slot" ? " " + m.opts.mod + "#" + m.opts.name : ""}]`);
      walk(this._nodes.get(m.node), "  ");
    }
    return lines.join("\n");
  }

  // ---- the player's side: events for the mod's next frame ----

  _post(target, name, payload) {
    const n = typeof target === "object" && target !== null && !(target instanceof RegExp) && "id" in target
      && this._nodes.get(target.id)?.type === target.type ? this._raw(target) : this._raw(this.find(target));
    if (!n.props[HANDLER[name]])
      throw new Error(`the ${n.type} (node ${n.id}) takes no ${name} events: it has no ${HANDLER[name]}, so the game `
        + "would send it none");
    if (n.props.disabled && name !== "layout")
      throw new Error(`the ${n.type} (node ${n.id}) is disabled: the player cannot reach it`);
    let root = n;
    while (root.parent)
      root = this._nodes.get(root.parent);
    const m = this._mountOf(root);
    if (name !== "layout" && (!m || m.surface === "hud" || m.surface === "world" || m.closed))
      throw new Error(`the ${n.type} (node ${n.id}) is ${!m ? "not on the screen" : m.closed ? "in a closed window"
        : m.surface === "world" ? "on a World root, which never takes input" : "on the HUD, which never takes input"}: `
        + "the player cannot reach it");
    this._events.push([n.id, name, payload]);
    return n;
  }

  /** Presses a Button (or chooses a List's item: press(list, index)) */
  press(target, index) {
    const n = this._post(target, "press", null);
    if (n.type === "List") {
      if (!isInt(index, 0, n.children.length - 1))
        throw new Error(`press(list, index): an item's index, 0 to ${n.children.length - 1}`);
      this._events[this._events.length - 1][2] = index;
    }
    return this;
  }

  /** A new value from the player: a Toggle's bool, a Choice's index, a Slider's number, a TextInput's text, a
   *  Keybind's key, a List's selected index, a Tabs' tab */
  change(target, value) {
    this._post(target, "change", value);
    return this;
  }

  /** Text typed into a TextInput (a change), then Enter (a submit) */
  submit(target, text) {
    const n = this._raw(typeof target === "object" && "id" in target ? target : this.find(target));
    if (text !== undefined && n.props.onChange)
      this._events.push([n.id, "change", text]);
    this._post(n, "submit", text ?? n.props.value ?? "");
    return this;
  }

  focus(target) {
    this._post(target, "focus", null);
    return this;
  }

  blur(target) {
    this._post(target, "blur", null);
    return this;
  }

  /** The game lays a node out at size (the size its onLayout hears); a fullscreen Window's, left out, is the screen's: its
   *  body between the title bar and the status bar, 1920 x 940 (FULLSCREEN_BODY) */
  layout(target, size) {
    if (!size) {
      const n = typeof target === "object" && target !== null && !(target instanceof RegExp) && "id" in target
        && this._nodes.get(target.id)?.type === target.type ? this._raw(target) : this._raw(this.find(target));
      if (n.type !== "DebugPage" && (n.type !== "Window" || !n.props.fullscreen))
        throw new Error(`layout(): the ${n.type} (node ${n.id}) needs a size: only a fullscreen Window's (or a DebugPage's) `
          + "is the screen's");
      size = { ...FULLSCREEN_BODY };
    }
    this._post(target, "layout", { width: size.width, height: size.height });
    return this;
  }

  /** The player closes a window (its close box, Esc, the controller's back): hidden at once, whatever the mod does, the
   *  game has the input back, and the mod hears `close` next frame (a notice) */
  close(windowId) {
    const m = this._mounts.find((x) => x.surface === "window" && x.opts.id === windowId);
    if (!m)
      throw new Error(`no window "${windowId}" is mounted`);
    if (m.closed)
      throw new Error(`the window "${windowId}" is closed already`);
    m.closed = true;
    if (this._focused === m.node)
      this._focused = 0;
    this._events.push([m.node, "close", null]);
    return this;
  }

  /** The player drags a window by its title bar and drops it: at { x, y }, its frame's top-left as the game keeps it on
   *  the 1920x1080 screen (its own size inside), heard by its onMove next frame */
  move(windowId, at) {
    const m = this._openWindow(windowId);
    const n = this._nodes.get(m.node);
    if (n.props.fullscreen)
      throw new Error(`the window "${windowId}" is fullscreen: the player cannot drag it`);
    const w = n.props.width ?? 720, h = n.props.height ?? 400;
    const x = Math.max(0, Math.min(at.x, 1920 - w)), y = Math.max(0, Math.min(at.y, 1080 - (54 + h)));
    this._focused = m.node;   // (a drag starts with a click: it has the input)
    if (n.props.onMove)
      this._events.push([m.node, "move", { x, y }]);
    return this;
  }

  /** The player resizes a resizable window by its corner to { width, height } (its body's height), kept between 320 x 120
   *  and the screen's room, heard by its onResize next frame */
  resize(windowId, size) {
    const m = this._openWindow(windowId);
    const n = this._nodes.get(m.node);
    if (!n.props.resizable || n.props.fullscreen)
      throw new Error(`the window "${windowId}" is ${n.props.fullscreen ? "fullscreen" : "not resizable"}: the player cannot `
        + "resize it");
    const width = Math.max(320, Math.min(size.width, 1840)), height = Math.max(120, Math.min(size.height, 1000 - 54));
    this._focused = m.node;
    if (n.props.onResize)
      this._events.push([m.node, "resize", { width, height }]);
    return this;
  }

  /** The pointer over a Canvas in a window with the input: { x, y } in its own virtual px, kind "move" (the default),
   *  "down", "up" or "leave", heard by its onPointer next frame */
  pointer(target, at) {
    const kind = at.kind ?? "move";
    if (!POINTER_KINDS.has(kind))
      throw new Error(`pointer(): kind is "move", "down", "up" or "leave", not ${JSON.stringify(kind)}`);
    const n = this._raw(typeof target === "object" && target !== null && "id" in target ? target : this.find(target ?? { type: "Canvas" }));
    if (n.type !== "Canvas")
      throw new Error(`node ${n.id} is a ${n.type}, not a Canvas`);
    let root = n;
    while (root.parent)
      root = this._nodes.get(root.parent);
    if (this._focused !== root.id)
      throw new Error(`the Canvas (node ${n.id}) is not in the window with the input: the game sends a pointer only there `
        + "(game.ui.click(windowId) gives a window the input)");
    this._post(n, "pointer", { x: at.x, y: at.y, kind });
    return this;
  }

  _openWindow(windowId) {
    const m = this._mounts.find((x) => x.surface === "window" && x.opts.id === windowId);
    if (!m || m.closed)
      throw new Error(`no window "${windowId}" is open`);
    return m;
  }

  /** The player opens the debug page: from the Mods tab's Debug line ("mods", the default: the menu closes under it) or
   *  by its key ("key": one must be set, setDebugKey). Fullscreen, with the input; the mod hears `open` next frame */
  openDebugPage(from = "mods") {
    if (from !== "mods" && from !== "key")
      throw new Error(`openDebugPage(from): "mods" (its Debug line in the Mods tab) or "key", not ${JSON.stringify(from)}`);
    const m = this._mounts.find((x) => x.surface === "debug");
    if (!m)
      throw new Error("the mod has no debug page mounted: its page in the Mods tab has no Debug line");
    if (from === "key" && !this._debugKey)
      throw new Error("no key opens the debug page: its Open debug page key is unset until the player sets one "
        + "(game.ui.setDebugKey)");
    if (!m.closed)
      throw new Error("the debug page is open already");
    m.closed = false;
    this._debugFrom = from;
    this._focused = m.node;
    this._events.push([m.node, "open", null]);
    return this;
  }

  /** The player closes the debug page (Esc, B, a right click, its close box; or its key again): the mod hears `close` next
   *  frame. Opened from the Mods tab it comes back to the mod's page there, its Debug line selected; opened by its key,
   *  to the game. Returns where: "mods" or "game" (debugBackTo) */
  closeDebugPage() {
    const m = this._mounts.find((x) => x.surface === "debug");
    if (!m || m.closed)
      throw new Error("the debug page is not open");
    m.closed = true;
    if (this._focused === m.node)
      this._focused = 0;
    this.debugBackTo = this._debugFrom === "mods" ? "mods" : "game";
    this._debugFrom = null;
    this._events.push([m.node, "close", null]);
    return this.debugBackTo;
  }

  /** The player sets the debug page's key on the mod's page (the host's Open debug page row, kept with the mod's settings):
   *  a key's name ("F9"), or null for none, the default */
  setDebugKey(key) {
    if (key !== null && (typeof key !== "string" || !key))
      throw new Error("setDebugKey(key): a key's name, such as \"F9\", or null");
    this._debugKey = key;
    return this;
  }

  /** (FakeInput.holdKey) A key pressed in play: the debug page's key opens it, or closes it again */
  _keyDown(name) {
    const m = this._mounts.find((x) => x.surface === "debug");
    if (!m || !this._debugKey || name !== this._debugKey)
      return;
    if (m.closed)
      this.openDebugPage("key");
    else
      this.closeDebugPage();
  }

  /** The player's Back (Esc, the controller's B, a right click) on what has the input: the window with the focus closes,
   *  or the open debug page, as gpu/vk/vk_modui.cpp closes it (the mod cannot keep it open: onClose is a notice). Returns
   *  what closed: the window's id, "debug", or null when no window of the mod's has the input (Back is the game's then,
   *  or the menu's) */
  back() {
    return this._closeFocused();
  }

  /** (back, and FakeInput.holdKey of a key the mod binds) The window or debug page with the input closed */
  _closeFocused() {
    const id = this.focused();
    if (id !== null) {
      this.close(id);
      return id;
    }
    const d = this._mounts.find((m) => m.surface === "debug" && !m.closed && this._focused === m.node);
    if (d) {
      this.closeDebugPage();
      return "debug";
    }
    return null;
  }

  /** The player clicks a window (its body or title bar): it has the focus, the game's input, from now on */
  click(windowId) {
    const m = this._mounts.find((x) => x.surface === "window" && x.opts.id === windowId);
    if (!m || m.closed)
      throw new Error(`no window "${windowId}" is open`);
    this._focused = m.node;
    return this;
  }

  /** The player clicks outside every window: the game has its input back, the windows stay open */
  clickOutside() {
    this._focused = 0;
    return this;
  }

  /** The events waiting for the next frame, taken */
  _take() {
    const e = this._events;
    this._events = [];
    return e;
  }
}

function textInside(ui, n) {
  return n.type === "Text" ? n.text : ui.text(n.id);
}

function matcher(ui, q) {
  if (typeof q === "string")
    return (n) => (n.type === "Text" || n.type === "Button" || n.type === "Badge") && textInside(ui, n) === q
      && !(n.type === "Text" && ui._nodes.get(n.parent ?? 0)?.type in { Button: 1, Badge: 1 });
  if (q instanceof RegExp)
    return (n) => (n.type === "Text" || n.type === "Button" || n.type === "Badge") && q.test(textInside(ui, n))
      && !(n.type === "Text" && ui._nodes.get(n.parent ?? 0)?.type in { Button: 1, Badge: 1 });
  if (q && typeof q === "object") {
    return (n) => {
      if (q.type !== undefined && n.type !== q.type)
        return false;
      if (q.text !== undefined) {
        const t = textInside(ui, n);
        if (q.text instanceof RegExp ? !q.text.test(t) : t !== q.text)
          return false;
      }
      for (const k of ["label", "title", "id", "placeholder"])
        if (q[k] !== undefined && n.props[k] !== q[k])
          return false;
      for (const [k, v] of Object.entries(q.props ?? {}))
        if (JSON.stringify(n.props[k]) !== JSON.stringify(v))
          return false;
      return true;
    };
  }
  throw new Error("a query is a text, a RegExp or {type, text, label, title, id, props}");
}

function describeQuery(q) {
  return q instanceof RegExp ? String(q) : JSON.stringify(q);
}
