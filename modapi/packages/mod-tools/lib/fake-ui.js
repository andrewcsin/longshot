// The fake game's UI host: a mod's batches of ops (docs/modding/ui-channel.md) applied to a tree a test can read, with
// the rules and caps of the game's host (host/modapi/ui.c: its element list, props_table, ops and caps), so a batch
// the game would refuse is refused here too, whole, as a fault. And the player's side: a test presses buttons, changes
// values and closes windows, and the events reach the mod at its next frame, as the renderer's do. A window has the focus
// (the game's input: gpu/vk/vk_modui.cpp) only when its mod mounted it with focus: true or the test clicks it, as the player;
// a click outside every window gives the input back to the game.
//
// Nothing here comes from the game.

const TYPES = ["Row", "Column", "Stack", "Grid", "Scroll", "Spacer", "Divider", "Tabs", "Tab", "Section",
  "Text", "Image", "Icon", "Badge", "Progress", "ButtonPrompt", "Canvas",
  "Button", "Toggle", "Choice", "Slider", "TextInput", "Keybind", "List",
  "Hud", "Window", "SettingsPage", "World"];

const set = (...names) => new Set(names);
const SURFACES = set("Hud", "Window", "SettingsPage", "World");
const CONTAINERS = set("Row", "Column", "Stack", "Grid", "Scroll", "Section", "Tabs", "Tab", "List");
const INPUTS = set("Button", "Toggle", "Choice", "Slider", "TextInput", "Keybind", "List");
const ELEMENTS = new Set(TYPES.filter((t) => !SURFACES.has(t)));
const PARENTS = new Set([...CONTAINERS, ...SURFACES, "Button", "Badge"]);
const union = (...sets) => new Set(sets.flatMap((s) => [...s]));

// The caps (host/modapi/ui.h)
// (nodes: the spec's 12.6, 2,000 elements; ops: 4 a node and some, so a whole tree fits one batch)
export const CAPS = Object.freeze({ nodes: 2000, ops: 4 * 2000 + 192, textBytes: 4096, propsBytes: 8192, depth: 64, windows: 4,
  hudRoots: 8, slotFills: 16, slots: 64, batchBytes: 1 << 20, worldRoots: 64 });
// (a World root: its maxDistance when it gives none, and the share of it it fades out over; metres from the origin a
// point may be: host/modapi/ui.c's WORLD_DISTANCE, WORLD_FADE_SHARE, WORLD_FAR_ORIGIN, MODUI_WORLD_FAR)
const WORLD_DISTANCE = 30, WORLD_FADE_SHARE = 0.2, WORLD_FAR_ORIGIN = 1e6, WORLD_FAR = 1000;
const OPTIONS_MAX = 64, OPTION_BYTES = 128;

const ALIGN = ["start", "center", "end", "stretch"];
const JUSTIFY = ["start", "center", "end", "between", "around"];
const WEIGHT = ["regular", "bold"];
const ACTION = ["confirm", "back", "updown", "leftright", "tabs", "key"];
const REGION = ["top-left", "top", "top-right", "left", "center", "right", "bottom-left", "bottom", "bottom-right"];
const ANCHOR = ["start", "center", "end"];
const OCCLUDE = ["hide", "fade", "none"];   // (host/modapi/ui.c occlude_names; true is "hide", false "none")
/** A World's occlude as the host takes it: "hide", "fade" or "none" */
const occludeOf = (v) => (v === true || v === undefined || v === null ? "hide" : v === false ? "none" : v);
const COLORS = ["accent", "muted", "danger", "ink"];
const SIZES = ["small", "body", "large", "title"];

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
  title: ["str", 0, 256, set("Section", "Tab", "Window")],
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
  src: ["str", 0, 256, set("Image")],
  name: ["str", 0, 64, set("Icon")],
  action: ["enum", 0, ACTION, set("ButtonPrompt")],
  key: ["str", 0, 32, set("ButtonPrompt")],
  region: ["enum", 0, REGION, set("Hud")],
  anchor: ["enum", 0, ANCHOR, set("Hud")],
  margin: ["num", 0, 512, set("Hud")],
  id: ["str", 1, 64, set("Window")],
  at: ["at", 0, 0, set("World")],
  offset: ["vec", -100, 100, set("World")],
  maxDistance: ["num", 0.5, WORLD_FAR, set("World")],
  fade: ["num", 0, WORLD_FAR, set("World")],
  occlude: ["enum", 0, OCCLUDE, set("World")],
  onPress: ["event", 0, 0, set("Button", "List")],
  onChange: ["event", 0, 0, set("Toggle", "Choice", "Slider", "TextInput", "Keybind", "List", "Tabs")],
  onSubmit: ["event", 0, 0, set("TextInput")],
  onFocus: ["event", 0, 0, INPUTS],
  onBlur: ["event", 0, 0, INPUTS],
  onClose: ["event", 0, 0, set("Window")],
  onLayout: ["event", 0, 0, union(ELEMENTS, SURFACES)],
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
        `${type}'s "color" is "accent", "muted", "danger", "ink" or "#rrggbb" (style is tokens, not CSS)`);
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

function fits(p, c) {
  if (!PARENTS.has(p))
    return "takes no children";
  if (SURFACES.has(c))
    return "cannot hold a surface (Hud, Window, SettingsPage and World are mounted, not inserted)";
  if (p === "Tabs" && c !== "Tab")
    return "holds only Tab";
  if (c === "Tab" && p !== "Tabs")
    return "cannot hold a Tab (a Tab goes in Tabs)";
  return null;
}

const HANDLER = { press: "onPress", change: "onChange", submit: "onSubmit", focus: "onFocus", blur: "onBlur",
  close: "onClose", layout: "onLayout" };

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
  constructor(modId, granted = () => true) {
    this.modId = modId;
    this._granted = granted;
    /** @type {Map<number, any>} */
    this._nodes = new Map();
    /** mounts: {node, surface, opts, order, closed} */
    this._mounts = [];
    this._order = 0;
    /** the window with the focus: its root's node id (0 none) */
    this._focused = 0;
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
      for (index = 0; index < batch.length; index++) {
        const op = batch[index];
        name = "?";
        refuseIf(!Array.isArray(op) || typeof op[0] !== "string", "an op is an array that starts with its name");
        refuseIf(op.length > 4, "too many parts");
        name = op[0];
        const fn = this["_op_" + name];
        refuseIf(typeof fn !== "function", `"${name}" is no op: create, set, text, insert, remove, reset, mount, unmount, slot`);
        fn.call(this, op);
      }
      index = -1;
      this._depthOk();
      for (const id of this._dead)
        this._nodes.delete(id);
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
    this._nodes.set(id, { id, type: a[2], props, text: "", children: [], parent: null, slot: null });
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

  /** Whether one of the mod's windows has the focus: the game gets none of the player's input then (vk_replay.cpp
   *  option 1), its keys reach no action */
  hasFocusedWindow() {
    return this.focused() !== null;
  }

  /** Whether one of the mod's windows is mounted and open (a pointer capture applies then: host/modapi/ui.c) */
  hasOpenWindow() {
    return this._mounts.some((m) => m.surface === "window" && !m.closed);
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
    refuseIf(typeof sname !== "string", `the surface is "hud", "window", "settings", "world" or "slot"`);
    refuseIf(!["hud", "window", "settings", "world", "slot"].includes(sname),
      `"${sname.slice(0, 20)}" is no surface: "hud", "window", "settings", "world" or "slot"`);
    const opts = a.length === 4 ? a[3] : null;
    refuseIf(opts !== null && (typeof opts !== "object" || Array.isArray(opts)), "opts are an object");
    refuseIf(n.parent, `node ${n.id} is in a tree: a root is mounted, not a child`);
    const need = { hud: ["ui.hud"], window: ["ui.window"], settings: ["ui.settings"], world: ["ui.hud"],
      slot: ["ui.hud", "ui.window", "ui.settings"] }[sname];
    refuseIf(!need.some((p) => this._granted(p)), `mounting on "${sname}" needs the permission ${need.join(" or ")}`
      + " (mod.json's permissions)");
    const own = { hud: "Hud", window: "Window", settings: "SettingsPage", world: "World", slot: null }[sname];
    refuseIf(SURFACES.has(n.type) && n.type !== own, `a ${n.type} cannot be mounted on "${sname}"`);
    const want = { node: n.id, surface: sname, opts: {}, focus: false, closed: false };
    for (const [k, v] of Object.entries(opts ?? {})) {
      const ok = (sname === "hud" && ((k === "region" && REGION.includes(v)) || (k === "anchor" && ANCHOR.includes(v))
          || (k === "margin" && isNum(v) && v >= 0 && v <= 512)))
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

  /** The HUD's roots */
  hud() {
    return this.mounts().filter((m) => m.surface === "hud").map((m) => m.root);
  }

  /** A window by its id (or null): {root, title, open} */
  window(id) {
    return this.mounts().find((m) => m.surface === "window" && m.id === id) ?? null;
  }

  /** The windows shown (mounted and not closed by the player) */
  windows() {
    return this.mounts().filter((m) => m.surface === "window" && m.open);
  }

  /**
   * The World roots, in the order mounted, each placed as the game's host places it this frame (host/modapi/ui.c
   * world_resolve): {root, at, offset, maxDistance, fade, occlude ("hide", "fade", "none"), occluded, visible, x, y (the 1920x1080 virtual space), fx, fy (fractions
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
      const out = { root: this.node(m.node), at, offset, maxDistance: far, fade, occlude, occluded: false, visible: false,
        x: 0, y: 0, fx: 0, fy: 0, depth: 0, distance: 0, alpha: 0 };
      const w = this._world;
      const base = !at || !w ? null : at.actor ? w.actorPosition(at.actor.id, at.actor.generation) : at;
      const pr = base ? w.project({ x: base.x + offset.x, y: base.y + offset.y, z: base.z + offset.z }) : null;
      if (pr && pr.inFront && pr.fx >= -0.1 && pr.fx <= 1.1 && pr.fy >= -0.1 && pr.fy <= 1.2 && pr.distance <= far) {
        const alpha = fade > 0 ? Math.min(1, (far - pr.distance) / fade) : 1;
        if (alpha > 0.004)
          Object.assign(out, { visible: true, x: pr.x, y: pr.y, fx: pr.fx, fy: pr.fy, depth: pr.depth,
            distance: pr.distance, alpha });
      }
      return out;
    });
  }

  /** The settings page's root, or null */
  settingsPage() {
    return this.mounts().find((m) => m.surface === "settings")?.root ?? null;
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

  /** The screen as text, one node a line: `Button #7 {onPress} "OK"`, for messages and snapshot asserts */
  toString() {
    const lines = [];
    const walk = (n, indent) => {
      const props = Object.entries(n.props).map(([k, v]) => v === true ? k : `${k}=${JSON.stringify(v)}`).join(" ");
      lines.push(`${indent}${n.type}${props ? " {" + props + "}" : ""}${n.type === "Text" ? " " + JSON.stringify(n.text)
        : ""}${n.slot ? " [slot " + n.slot + "]" : ""}`);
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

  layout(target, size) {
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
