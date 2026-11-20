// A mod's declared settings (mod.json "settings", Modding API spec 11.5) as the fake game reads them: the rules of the game's
// manifest reader (host/mod_manifest.c read_setting, mod_setting_value_ok), which the launcher keeps too
// (tests/mod_vectors/manifest.json), and the values each setting takes. docs/modding/settings.md says them for authors.
// tests/test_mod_examples.py holds this file and the C reader to the same vectors.

export const TYPES = ["toggle", "choice", "slider", "number", "text", "keybind", "color"];
export const SCOPES = ["global", "profile", "save"];
export const LIMITS = { settings: 64, id: 64, label: 128, help: 1024, options: 64, unit: 16, textMax: 4096,
  textDefault: 256, key: 32, steps: 10000 };

const NAMED_KEYS = new Set(["Backspace", "Tab", "Enter", "Shift", "Ctrl", "Alt", "Space", "PageUp", "PageDown", "End", "Home",
  "Left", "Up", "Right", "Down", "Delete", "Num*", "Num+", "Num-", "Num.", "Num/", "LShift", "RShift", "LCtrl", "RCtrl", "LAlt",
  "RAlt", ";", "=", ",", "-", ".", "/", "`", "[", "\\", "]", "'"]);
const PAD = new Set(["A", "B", "X", "Y", "L", "R", "ZL", "ZR", "Plus", "Minus", "Up", "Down", "Left", "Right", "LStick",
  "RStick"]);

const bytes = (s) => new TextEncoder().encode(s).length;
/** text_ok: 1 to max bytes, no control character */
const textOk = (s, max) => typeof s === "string" && s.length > 0 && bytes(s) <= max && !/[\u0000-\u001f\u007f]/.test(s);
const textOkEmpty = (s, max) => typeof s === "string" && bytes(s) <= max && !/[\u0000-\u001f\u007f]/.test(s);
const isNum = (v) => typeof v === "number" && Number.isFinite(v);
const whole = (v, lo, hi) => isNum(v) && Number.isInteger(v) && v >= lo && v <= hi;

/** A key's name as a keybind takes it: A-Z, 0-9, F1-F24, Num0-Num9 and the named ones (gpu/vk/vk_modui.cpp key_name) */
export function keyOk(k) {
  if (typeof k !== "string")
    return false;
  if (/^[A-Z0-9]$/.test(k) || /^Num[0-9]$/.test(k))
    return true;
  const f = /^F([1-9][0-9]?)$/.exec(k);
  if (f)
    return Number(f[1]) >= 1 && Number(f[1]) <= 24;
  return NAMED_KEYS.has(k);
}
export const padOk = (p) => typeof p === "string" && PAD.has(p);

function onStep(v, from, step) {
  const k = (v - from) / step;
  if (!(k < 1e15 && k > -1e15))
    return false;
  return Math.abs(k - Math.round(k)) < 1e-6;
}

/** null when value is one of setting s's values, else why not (mod_setting_value_ok's words) */
export function valueProblem(s, v) {
  switch (s.type) {
    case "toggle":
      return typeof v === "boolean" ? null : "a toggle is true or false";
    case "choice":
      return whole(v, 0, s.options.length - 1) ? null
        : `a choice is the index of one of its ${s.options.length} options, 0 to ${s.options.length - 1}`;
    case "slider":
      if (!isNum(v) || v < s.min || v > s.max)
        return `a number from ${s.min} to ${s.max}`;
      return onStep(v, s.min, s.step) ? null : `${v} is not on a step of ${s.step} from ${s.min}`;
    case "number":
      if (!isNum(v))
        return "a number";
      if ((s.min !== undefined && v < s.min) || (s.max !== undefined && v > s.max))
        return s.min !== undefined && s.max !== undefined ? `a number from ${s.min} to ${s.max}`
          : s.min !== undefined ? `a number of at least ${s.min}` : `a number of at most ${s.max}`;
      if (s.step > 0 && !onStep(v, s.min ?? 0, s.step))
        return `${v} is not on a step of ${s.step} from ${s.min ?? 0}`;
      return null;
    case "text":
      return typeof v === "string" && textOkEmpty(v, s.maxLength) ? null
        : `a text of at most ${s.maxLength} bytes, with no control character (no line break)`;
    case "keybind": {
      if (v === null || typeof v !== "object" || Array.isArray(v))
        return "a keybind is {\"key\": a key's name or null, \"pad\": a button's name or null}";
      for (const [k, x] of Object.entries(v)) {
        if (k !== "key" && k !== "pad")
          return `a keybind has "key" and "pad", not "${k}"`;
        if (x !== null && !(k === "key" ? keyOk(x) : padOk(x)))
          return k === "key" ? "\"key\" is a key's name, such as \"F6\", \"K\" or \"Space\", or null"
            : "\"pad\" is a button's name, such as \"L\", \"ZR\" or \"Minus\", or null";
      }
      return null;
    }
    case "color":
      return typeof v === "string" && /^#[0-9a-fA-F]{6}$/.test(v) ? null : "a color is \"#rrggbb\"";
    default:
      return "an unknown type of setting";
  }
}

/** A value as the game keeps it: a keybind with both its fields, a color in lower case, -0 as 0 */
export function canonical(s, v) {
  if (s.type === "keybind")
    return { key: v.key ?? null, pad: v.pad ?? null };
  if (s.type === "color")
    return v.toLowerCase();
  if (typeof v === "number" && Object.is(v, -0))
    return 0;
  return v;
}

/**
 * The declared settings of a manifest, read as the game reads them: { settings: [...], problem: null } or
 * { settings: [], problem: "why" } (the message names the setting, as host/mod_manifest.c's do).
 */
export function readSettings(list) {
  if (list === undefined)
    return { settings: [], problem: null };
  if (!Array.isArray(list))
    return { settings: [], problem: "settings: not an array" };
  if (list.length > LIMITS.settings)
    return { settings: [], problem: `settings: more than ${LIMITS.settings} settings` };
  const out = [];
  const ids = new Set();
  for (const x of list) {
    const r = readSetting(x);
    if (typeof r === "string")
      return { settings: [], problem: "settings: " + r };
    if (ids.has(r.id))
      return { settings: [], problem: `settings: the id "${r.id}" twice` };
    ids.add(r.id);
    out.push(r);
  }
  return { settings: out, problem: null };
}

function readSetting(x) {
  if (x === null || typeof x !== "object" || Array.isArray(x))
    return "an entry that is not an object";
  if (typeof x.id !== "string")
    return "a setting without an \"id\" (a string)";
  if (!/^[a-z][A-Za-z0-9_]*$/.test(x.id) || x.id.length > LIMITS.id)
    return `"${x.id}" is not a setting's id (a lower-case letter, then letters, digits and _, at most ${LIMITS.id})`;
  const what = `"${x.id}"`;
  if (!TYPES.includes(x.type))
    return `${what}: "type" is one of ${TYPES.join(", ")}`;
  if (!textOk(x.label, LIMITS.label))
    return `${what}: "label" is text of 1 to ${LIMITS.label} bytes, with no control character`;
  if (x.help !== undefined && !textOk(x.help, LIMITS.help))
    return `${what}: "help" is text of 1 to ${LIMITS.help} bytes, with no control character`;
  if (x.scope !== undefined && !SCOPES.includes(x.scope))
    return `${what}: "scope" is "global", "profile" or "save"`;
  if (x.restart !== undefined && typeof x.restart !== "boolean")
    return `${what}: "restart" is true or false`;
  if (x.secret !== undefined && typeof x.secret !== "boolean")
    return `${what}: "secret" is true or false`;
  if (x.secret !== undefined && x.type !== "text")
    return `${what}: "secret" is for a text`;
  const own = { options: ["choice"], min: ["slider", "number"], max: ["slider", "number"], step: ["slider", "number"],
    unit: ["slider", "number"], maxLength: ["text"] };
  for (const [field, types] of Object.entries(own))
    if (x[field] !== undefined && !types.includes(x.type))
      return `${what}: "${field}" is not a field of a ${x.type}`;
  if (x.unit !== undefined && !textOk(x.unit, LIMITS.unit))
    return `${what}: "unit" is text of 1 to ${LIMITS.unit} bytes`;
  // (a system mod's setting that was a line of longshot_options.ini: host/mod_manifest.c's legacyOption; fake-game.js
  //  refuses it in a mod that is not one of Longshot's own)
  if (x.legacyOption !== undefined && (typeof x.legacyOption !== "string" || !/^[a-z0-9_]{1,64}$/.test(x.legacyOption)))
    return `${what}: "legacyOption" is an options file key (a-z, 0-9 and _, at most 64)`;
  if (x.legacyOption !== undefined && !["toggle", "text", "number"].includes(x.type))
    return `${what}: "legacyOption" is for a toggle, a text or a number`;
  const s = { id: x.id, type: x.type, label: x.label, help: x.help ?? null, scope: x.scope ?? "profile",
    restart: x.restart === true, secret: x.secret === true, unit: x.unit ?? null, legacyOption: x.legacyOption ?? null };
  const def = x.default;
  switch (x.type) {
    case "toggle":
      if (def !== undefined && typeof def !== "boolean")
        return `${what}: its default is true or false`;
      s.default = def ?? false;
      break;
    case "choice": {
      const o = x.options;
      if (!Array.isArray(o) || o.length < 1 || o.length > LIMITS.options)
        return `${what}: "options" is a list of 1 to ${LIMITS.options} labels`;
      for (const label of o)
        if (!textOk(label, LIMITS.label))
          return `${what}: an option is text of 1 to ${LIMITS.label} bytes, with no control character`;
      if (new Set(o).size !== o.length)
        return `${what}: an option twice`;
      if (def !== undefined && !whole(def, 0, o.length - 1))
        return `${what}: its default is an option's index, 0 to ${o.length - 1}`;
      s.options = [...o];
      s.default = def ?? 0;
      break;
    }
    case "slider":
    case "number": {
      for (const f of ["min", "max", "step"])
        if (x[f] !== undefined && !isNum(x[f]))
          return `${what}: "min", "max" and "step" are numbers`;
      if (x.type === "slider" && (x.min === undefined || x.max === undefined))
        return `${what}: a slider has "min" and "max"`;
      if (x.min !== undefined && x.max !== undefined && !(x.min < x.max || (x.type === "number" && x.min === x.max)))
        return `${what}: "min" is less than "max"`;
      if (x.step !== undefined && !(x.step > 0))
        return `${what}: "step" is more than 0`;
      if (x.min !== undefined)
        s.min = x.min;
      if (x.max !== undefined)
        s.max = x.max;
      s.step = x.step ?? (x.type === "slider" ? 1 : 0);
      if (x.type === "slider" && (s.max - s.min) / s.step > LIMITS.steps)
        return `${what}: more than ${LIMITS.steps} steps from "min" to "max"`;
      if (def !== undefined && !isNum(def))
        return `${what}: its default is a number`;
      s.default = def ?? s.min ?? 0;
      const p = valueProblem(s, s.default);
      if (p)
        return `${what}: its default${def === undefined ? " (none given: min, or 0)" : ""} is not one of its values: ${p}`;
      break;
    }
    case "text":
      s.maxLength = LIMITS.textDefault;
      if (x.maxLength !== undefined) {
        if (!whole(x.maxLength, 1, LIMITS.textMax))
          return `${what}: "maxLength" is 1 to ${LIMITS.textMax} (bytes)`;
        s.maxLength = x.maxLength;
      }
      if (def !== undefined && !textOkEmpty(def, s.maxLength))
        return `${what}: its default is text of at most ${s.maxLength} bytes, with no control character`;
      s.default = def ?? "";
      break;
    case "keybind":
      if (typeof def === "string") {
        if (!keyOk(def))
          return `${what}: its default "${def}" is not a key's name`;
        s.default = { key: def, pad: null };
      } else if (def !== undefined) {
        const p = valueProblem({ type: "keybind" }, def);
        if (p)
          return `${what}: its default: ${p}`;
        s.default = canonical(s, def);
      } else {
        s.default = { key: null, pad: null };
      }
      break;
    case "color":
      if (def !== undefined && (typeof def !== "string" || !/^#[0-9a-fA-F]{6}$/.test(def)))
        return `${what}: its default is "#rrggbb"`;
      s.default = (def ?? "#ffffff").toLowerCase();
      break;
  }
  return s;
}

/** The TypeScript type of a setting's value, for a mod's longshot-env.d.ts (ModSettings) */
export function tsType(s) {
  switch (s.type) {
    case "toggle":
      return "boolean";
    case "choice":
      return s.options.map((_, i) => String(i)).join(" | ");
    case "slider":
    case "number":
      return "number";
    case "keybind":
      return "import(\"longshot\").KeybindValue";
    default:
      return "string";
  }
}
