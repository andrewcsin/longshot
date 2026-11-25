// The fake game's twins of two of the host's text rules, for the content stage (lib/fake-content.js):
// - a typed patch's checks (host/mod_patch.c mod_patch_parse): what a mod's patches/ file, or content.patch's argument, may
//   be, each refusal in the host's words. The host reads the file's JSON text; here it is a script's value, so what JSON
//   text alone can get wrong (a number with a leading 0, a key twice) cannot happen;
// - control tags in a text (host/mod_text.c, host/mod_text.h): {{ and }} are braces, {tag:<group>.<type>[:<hex>]} and
//   {/tag:<group>.<type>} a tag by its numbers, the named tags the host's table has written by name ({pause} and {name} refused: the game has none) (the host has
//   no table of the game's numbers for them yet), anything else between braces an unknown tag.
// tests/mod_vectors/content.json holds both to the host's (tests/test_mod_content.py).

const enc = new TextEncoder();
const bytes = (s) => enc.encode(s).length;
const isObject = (v) => v !== null && typeof v === "object" && !Array.isArray(v);
const allowed = (k, known) => k.startsWith("$") || k === "description" || known.includes(k);
const KEY_MAX = 256;
const OPS_MAX = 10000;
const PARTS_MAX = 64;
const TYPES = ["bool", "int", "uint", "float", "int64", "uint64", "double", "string", "null"];
const FLAG_KINDS = ["bool", "int", "float", "uint", "enum", "string", "bool64"];
const FLT_MAX = 3.4028234663852886e38;

// (mod_patch_name_ok: 1 to cap - 1 bytes of text, no control character)
const nameOk = (s, cap = KEY_MAX) => typeof s === "string" && s.length > 0 && bytes(s) < cap && !/[\u0000-\u001f\u007f]/.test(s);
// (target_ok: parts between '/', none empty, "." or "..", no '\\', ':' or control character; no leading '/')
const targetOk = (t) => typeof t === "string" && t.length > 0 && !t.startsWith("/")
  && t.split("/").every((p) => p && p !== "." && p !== ".." && !/[\u0000-\u001f\u007f\\:]/.test(p));

class Refused extends Error {}
const no = (msg) => { throw new Refused(msg); };

function splitPath(path) {
  const p = path.startsWith("/") ? path.slice(1) : path;
  if (!p)
    no("an op's path is empty (the document's root cannot be set, added or removed)");
  const parts = p.split("/");
  if (parts.length > 1 && parts.at(-1) === "")
    no(`the path "${path.slice(0, 80)}" ends with '/'`);
  if (parts.some((x) => !x))
    no(`the path "${path.slice(0, 80)}" has an empty part`);
  if (parts.length > PARTS_MAX)
    no(`the path "${path.slice(0, 80)}" has more than ${PARTS_MAX} parts`);
  if (parts.some((x) => /~(?![01])/.test(x)))
    no(`the path "${path.slice(0, 80)}" has a '~' that is not ~0 or ~1`);
}

function keysOnly(o, known, list) {
  if (!isObject(o))
    no("an op is not an object");
  for (const k of Object.keys(o))
    if (!allowed(k, known))
      no(`an op has the key "${k.slice(0, 60)}", which is not one of ${list}`);
}

function opName(o, withAdd, withSet) {
  const n = o.op;
  const list = withAdd ? "add, set or remove" : "set or remove";
  if (typeof n !== "string")
    no(`an op without "op" (${list})`);
  if ((withAdd && n === "add") || (withSet && n === "set") || n === "remove")
    return n;
  no(`the op "${n.slice(0, 40)}" is not ${list}`);
}

function opType(o, op) {
  if (o.type === undefined)
    return;
  if (typeof o.type !== "string")
    no("an op's type is not a string");
  if (!TYPES.includes(o.type))
    no(`the type "${o.type.slice(0, 40)}" is not one of bool, int, uint, float, int64, uint64, double, string, null`);
  if (op !== "set")
    no("only a set op has a type");
}

function keyOp(o) {
  keysOnly(o, ["op", "path", "value", "type"], "op, path, value, type");
  if (typeof o.op !== "string")
    no("an op without \"op\" (set, add or remove)");
  if (!["set", "add", "remove"].includes(o.op))
    no(`the op "${o.op.slice(0, 40)}" is not set, add or remove`);
  if (typeof o.path !== "string")
    no("an op without \"path\" (a string)");
  splitPath(o.path);
  if (o.op === "remove" ? o.value !== undefined : o.value === undefined)
    no(o.op === "remove" ? "a remove op with a value" : `a ${o.op} op without a value`);
  if (o.type !== undefined) {
    if (typeof o.type !== "string")
      no("an op's type is not a string");
    if (!TYPES.includes(o.type))
      no(`the type "${o.type.slice(0, 40)}" is not one of bool, int, uint, float, int64, uint64, double, string, null`);
    if (o.op === "remove")
      no("a remove op with a type");
  }
}

function rowOp(o) {
  keysOnly(o, ["op", "key", "path", "value", "from", "set", "type"], "op, key, path, value, from, set, type");
  const op = opName(o, true, true);
  if (!nameOk(o.key))
    no(`an op without "key" (the row's key: 1 to ${KEY_MAX - 1} bytes of text)`);
  const has = (k) => o[k] !== undefined;
  if (op === "add") {
    if (has("path"))
      no("an add op puts a whole row: no path");
    if (has("value") === has("from"))
      no("an add op has \"value\" (the row) or \"from\" (the key of the row it copies), one of them");
    if (has("value") && !isObject(o.value))
      no("an add op's value is the row, an object");
    if (has("set") && !has("from"))
      no("\"set\" goes with \"from\"");
    if (has("from") && !nameOk(o.from))
      no("\"from\" is the key of a row (text)");
    if (has("set") && !isObject(o.set))
      no("\"set\" is an object of paths inside the row and their values");
    for (const k of Object.keys(o.set ?? {}))
      splitPath(k);
  } else if (op === "set") {
    if (typeof o.path !== "string" || !has("value"))
      no("a set op has \"path\" inside the row and \"value\"");
    if (has("from") || has("set"))
      no("only an add op copies a row");
    splitPath(o.path);
  } else if (has("path") || has("value") || has("from") || has("set")) {
    no("a remove op has only its key");
  }
  opType(o, op);
}

function placeOp(o) {
  keysOnly(o, ["op", "hash", "path", "value", "type"], "op, hash, path, value, type");
  const op = opName(o, true, true);
  if (typeof o.hash !== "string" || !/^0[xX][0-9a-fA-F]{1,16}$/.test(o.hash))
    no("an op without \"hash\" (the placement's: \"0x\" and up to 16 hex digits)");
  if (op === "add") {
    if (o.path !== undefined || !isObject(o.value))
      no("an add op has \"value\", the placement (an object), and no path");
  } else if (op === "set") {
    if (typeof o.path !== "string" || o.value === undefined)
      no("a set op has \"path\" inside the placement and \"value\"");
    splitPath(o.path);
  } else if (o.path !== undefined || o.value !== undefined) {
    no("a remove op has only its hash");
  }
  opType(o, op);
}

function textOp(o) {
  keysOnly(o, ["op", "label", "text"], "op, label, text");
  const op = opName(o, false, true);
  if (!nameOk(o.label) || bytes(o.label) > 255)
    no("an op without \"label\" (1 to 255 bytes of text)");
  if (op === "set") {
    if (typeof o.text !== "string")
      no("a set op has \"text\", a string");
    if (bytes(o.text) > 16384)
      no("a text is at most 16384 bytes");
    if (/[\u0000-\u0009\u000b-\u001f\u007f]/.test(o.text))
      no("a text holds a control character (only line breaks)");
  } else if (o.text !== undefined) {
    no("a remove op has only its label");
  }
}

function flagOp(o, flagHash) {
  keysOnly(o, ["op", "name", "kind", "default", "values", "reset", "saved"], "op, name, kind, default, values, reset, saved");
  if (o.op !== "add")
    no("a flag is only added (\"op\": \"add\"; the game's own are not changed or removed)");
  if (!nameOk(o.name))
    no(`an op without "name" (the flag's name: 1 to ${KEY_MAX - 1} bytes of text)`);
  if (typeof o.kind !== "string" || !FLAG_KINDS.includes(o.kind))
    no("an op without \"kind\" (bool, int, float, uint, enum, string or bool64)");
  if (o.saved !== undefined && o.saved !== true)
    no("\"saved\" is true, or left out (a flag of the session)");
  if (o.kind === "bool64") {   // (a placement's done flag: the one kind saved yet, host/mod_patch.c read_flag_op)
    if (o.saved === undefined)
      no("a bool64 flag is kept in the save, as the game's own are: it says \"saved\": true");
    if (o.default !== undefined || o.values !== undefined)
      no("a bool64 flag has no \"default\" or \"values\" (it starts not set)");
    if (!/^0[xX][0-9a-fA-F]{16}$/.test(o.name))
      no("a bool64 flag's \"name\" is its 64-bit key: \"0x\" and 16 hex digits (a placement's id)");
    if (o.reset !== undefined && !(Number.isInteger(o.reset) && o.reset >= 0 && o.reset <= 2147483647))
      no("\"reset\" is the game's ResetTypeValue bits, a whole number from 0 to 2147483647");
    return;
  }
  if (o.saved !== undefined)
    no("only a bool64 flag is saved yet: a saved flag of another kind would move the offsets of the save "
      + "(docs/dev/reference/content.md#new-flags-in-the-games-list)");
  if (o.kind === "enum") {
    if (!Array.isArray(o.values) || !o.values.length || o.values.length > 512)
      no("an enum flag has \"values\", a list of 1 to 512 names");
    o.values.forEach((v, i) => {
      if (!nameOk(v))
        no(`an enum flag's values are names of 1 to ${KEY_MAX - 1} bytes of text`);
      if (o.values.slice(0, i).some((w) => flagHash(w) === flagHash(v)))
        no(`an enum flag's values are named twice ("${v.slice(0, 60)}")`);
    });
  } else if (o.values !== undefined) {
    no("only an enum flag has \"values\"");
  }
  const d = o.default;
  const whole = (x) => typeof x === "number" && Number.isInteger(x);
  if (d !== undefined) {
    if (o.kind === "bool" && typeof d !== "boolean")
      no("a bool flag's default is true or false");
    if (o.kind === "int" && !(whole(d) && d >= -2147483648 && d <= 2147483647))
      no("an int flag's default is a whole number of 32 bits (-2147483648 to 2147483647)");
    if (o.kind === "uint" && !(whole(d) && d >= 0 && d <= 4294967295))
      no("a uint flag's default is a whole number from 0 to 4294967295");
    if (o.kind === "float" && !(typeof d === "number" && Math.abs(d) <= FLT_MAX))
      no("a float flag's default is a number a float holds");
    if (o.kind === "string") {
      if (typeof d !== "string" || bytes(d) >= 64)
        no("a string flag's default is text of at most 63 bytes");
      if (/[\u0000-\u001f\u007f]/.test(d))
        no("a string flag's default holds a control character");
    }
    if (o.kind === "enum" && !(typeof d === "string" && o.values.includes(d)))
      no("an enum flag's default is one of its \"values\"");
  }
  if (o.reset !== undefined && !(whole(o.reset) && o.reset >= 0 && o.reset <= 2147483647))
    no("\"reset\" is the game's ResetTypeValue bits, a whole number from 0 to 2147483647");
}

// (a flow op: game/crates/content/src/patch/parse.rs read_flow_op; what the flow has is checked as it is applied)
const ID = /^[A-Za-z][A-Za-z0-9]{0,23}$/;
const flowName = (o, k) => nameOk(o[k]);
function flowOp(o) {
  keysOnly(o, ["op", "id", "actor", "action", "params", "next", "before", "flag", "then"],
    "op, id, actor, action, params, next, before, flag, then");
  if (o.op !== "action" && o.op !== "branch")
    no("a flow op is \"action\" (a new action event) or \"branch\" (a flag checked before an event)");
  const action = o.op === "action";
  if (typeof o.id !== "string" || !ID.test(o.id))
    no("a flow op's \"id\" is the mod's own name for its event: a letter, then letters and digits, at most 24");
  const [others, kind] = action ? [["before", "flag", "then"], "n action"] : [["actor", "action", "params", "next"], " branch"];
  const other = others.find((k) => o[k] !== undefined);
  if (other)
    no(`a${kind} op has no "${other}"`);
  if (!action) {
    if (!flowName(o, "before") || !flowName(o, "then") || !flowName(o, "flag"))
      no("a branch op names \"before\" and \"then\" (events' names or ids) and its \"flag\" (a bool flag's name)");
    return;
  }
  if (!flowName(o, "actor") || !flowName(o, "action"))
    no("an action op names its \"actor\" and its \"action\", as the flow names them (text)");
  if (o.next !== undefined && !flowName(o, "next"))
    no("an action op's \"next\" is an event's name or an id (text)");
  if (o.params !== undefined) {
    if (!isObject(o.params) || Object.keys(o.params).length > 32)
      no("an action op's \"params\" is an object of at most 32 values");
    for (const [k, v] of Object.entries(o.params)) {
      const fits = typeof v === "boolean" || typeof v === "string"
        || (typeof v === "number" && (!Number.isInteger(v) || (v >= -2147483648 && v <= 2147483647)));
      if (!nameOk(k) || !fits)
        no(`an action op's params are named, each a bool, a number (a whole one fits 32 bits) or text: "${k.slice(0, 60)}" is not`);
    }
  }
}

const KINDS = ["ops", "rows", "placements", "texts", "flags", "flow"];

/** Why a typed patch (a patches/ file's JSON, as a value) is refused, in the host's words ("op 2: ..."), or null. */
export function patchProblem(p, flagHash) {
  let at = 0;
  try {
    if (!isObject(p))
      no("the file is not one JSON object");
    for (const k of Object.keys(p))
      if (!allowed(k, ["target", ...KINDS, "column", "file", "create"]))
        no(`the key "${k.slice(0, 60)}" is not target, ops, rows, placements, texts, flags, flow, column, file or create`);
    const kinds = KINDS.filter((k) => p[k] !== undefined);
    if (kinds.length > 1)
      no("one kind of ops a file: ops, rows, placements, texts, flags or flow");
    const kind = kinds[0] ?? "ops";
    if (p.column !== undefined && (kind !== "rows" || !nameOk(p.column)))
      no("\"column\" is the key column of \"rows\" (text)");
    if (kind === "texts" ? !targetOk(p.file) : p.file !== undefined)
      no("\"file\" names the message file inside the text archive of \"texts\" (and only of texts)");
    if (p.create !== undefined && (kind !== "texts" || typeof p.create !== "boolean"))
      no("\"create\" (true or false) goes with \"texts\": the message file made when the archive lacks it");
    if (typeof p.target !== "string" || !p.target)
      no("no \"target\" (the file's path, a string)");
    if (!targetOk(p.target))
      no(`the target "${p.target.slice(0, 80)}" is not a path inside the RomFS (no leading '/', '\\', ':', empty, "." or ".." part)`);
    const ops = p[kind];
    if (!Array.isArray(ops) || !ops.length)
      no(`no "${kind}" (an array of one op or more)`);
    if (ops.length > OPS_MAX)
      no(`more than ${OPS_MAX} ops`);
    for (const o of ops) {
      at++;
      if (kind === "rows") rowOp(o);
      else if (kind === "placements") placeOp(o);
      else if (kind === "texts") textOp(o);
      else if (kind === "flags") flagOp(o, flagHash);
      else if (kind === "flow") flowOp(o);
      else keyOp(o);
    }
    return null;
  } catch (err) {
    if (!(err instanceof Refused))
      throw err;
    return (at ? `op ${at}: ` : "line 1: ") + err.message;
  }
}

// ---- control tags (host/mod_text.c)
const NAMED = { color: "word", "/color": "none", icon: "word", pause: "number", name: "none", page: "none" };
const NAMED_LIST = "color, /color, icon, pause, name, page, or tag:<group>.<type>";
// the named tags the supported build has (host/mod_text.c game_tags): their names and arguments only
const GAME_TAGS = { page: [], color: ["highlight"], "/color": [], icon: ["A", "B", "ZL", "Plus"] };
const MAX_PARAMS = 255;
const num = (s, max) => /^[0-9]{1,6}$/.test(s) && Number(s) <= max;

// one tag (its text between the braces): its canonical text ({tag:G.T:hex} as host/mod_text.c's reader gives it)
function tag(t) {
  const shown = [...t].length > 60 ? t.slice(0, 60) : t;
  const colon = t.indexOf(":");
  const name = colon < 0 ? t : t.slice(0, colon), arg = colon < 0 ? null : t.slice(colon + 1);
  if (name === "tag" || name === "/tag") {
    const end = name === "/tag";
    const m = arg === null ? null : /^([^.]*)\.([^:]*)(?::(.*))?$/s.exec(arg);
    if (!m || !num(m[1], 65535) || !num(m[2], 65535))
      throw new Error(`the tag {${shown}} names its numbers: {${end ? "/tag" : "tag"}:<group>.<type>}${end ? "" : " or {tag:<group>.<type>:<hex>}"} (0 to 65535 each)`);
    const g = Number(m[1]), ty = Number(m[2]);
    if (m[3] === undefined)
      return `{${name}:${g}.${ty}}`;
    if (end)
      throw new Error(`the tag {${shown}}: a tag's end has no parameters`);
    if (!m[3] || m[3].length % 2 || m[3].length / 2 > MAX_PARAMS)
      throw new Error(`the tag {${shown}}: its parameters are 1 to ${MAX_PARAMS} bytes, two hex digits each`);
    if (!/^[0-9a-fA-F]*$/.test(m[3]))
      throw new Error(`the tag {${shown}}: its parameters are hex digits`);
    return `{tag:${g}.${ty}:${m[3].toLowerCase()}}`;
  }
  const kind = Object.hasOwn(NAMED, name) ? NAMED[name] : null;
  if (!kind)
    throw new Error(`the tag {${shown}} is not one Longshot knows (${NAMED_LIST}; {{ and }} for braces)`);
  if (kind === "none" && arg !== null)
    throw new Error(`the tag {${shown}}: {${name}} takes nothing after it`);
  if (kind === "number" && (arg === null || !num(arg, 65535)))
    throw new Error(`the tag {${shown}}: {${name}:<n>} takes a number from 0 to 65535`);
  if (kind === "word" && (arg === null || !/^[A-Za-z0-9_]{1,24}$/.test(arg)))
    throw new Error(`the tag {${shown}}: {${name}:<name>} takes a name, 1 to 24 letters, digits and _`);
  // (the host's own table, host/mod_text.c game_tags, by name only: the fake writes the named form, not the game's bytes)
  const known = GAME_TAGS[name];
  if (!known)
    throw new Error(`the tag {${shown}} is not in this build: this game has no such tag `
      + "(read.text with { tags: true } gives a text's tags as {tag:<group>.<type>:<hex>}, which a text may hold)");
  if (kind === "word" && !known.includes(arg))
    throw new Error(`the tag {${shown}}: the game has no ${name} of that name`);
  return arg === null ? `{${name}}` : `{${name}:${arg}}`;
}

// a text with tags as its pieces: [{ text } | { tag: canonical }], or throws why
function pieces(s) {
  const out = [];
  let text = "";
  for (let i = 0; i < s.length;) {
    const c = s[i];
    if ((c === "{" || c === "}") && s[i + 1] === c) {
      text += c, i += 2;
      continue;
    }
    if (c === "}")
      throw new Error("a '}' that ends no tag (}} is a '}')");
    if (c === "{") {
      let e = i + 1;
      while (e < s.length && s[e] !== "}" && s[e] !== "{")
        e++;
      if (e >= s.length || s[e] !== "}" || e === i + 1)
        throw new Error("a '{' that starts no tag ({{ is a '{'; a tag is {<name>})");
      if (text)
        out.push({ text }), text = "";
      out.push({ tag: tag(s.slice(i + 1, e)) });
      i = e + 1;
      continue;
    }
    if (c === "\0")
      throw new Error("a text holds a NUL");
    text += c, i++;
  }
  if (text)
    out.push({ text });
  return out;
}

/** Why a text with tags is refused, or null. */
export function tagsProblem(s) {
  try {
    pieces(s);
    return null;
  } catch (err) {
    return err.message;
  }
}

/** A text with tags as read.text gives it: plain (its tags left out), or with them (tags: true), canonical. A text that
 *  is not one (a test's own game text with a lone brace) is given as it is. */
export function tagsRead(s, withTags) {
  let p;
  try {
    p = pieces(s);
  } catch {
    return s;
  }
  return p.map((x) => (x.tag !== undefined ? (withTags ? x.tag : "") : withTags ? x.text.replace(/[{}]/g, "$&$&") : x.text)).join("");
}
