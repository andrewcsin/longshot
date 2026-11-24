"""The modding API's generator: reads the schema in modapi/schema/ and writes everything made from it.

    python -I modapi/generate.py            write the generated files
    python -I modapi/generate.py --check    write nothing; exit 1 naming each generated file that differs

Generated (each names the schema's SHA-256 in its first lines, so a stale copy is visible and --check finds it):

    host/modapi/longshot_api.h                    the host's bindings: types, tables, argument checks, dispatch
    assets/modding/packages/api/longshot.d.ts             the TypeScript declarations (@longshot/api): one module each
    assets/modding/packages/mod-tools/lib/schema.json     the fake game's copy of the schema (@longshot/mod-tools)
    assets/modding/docs/reference.md                     the reference
    assets/modding/docs/permissions.md                   the permission table
    assets/modding/docs/scripting.md                     the blocks marked generated in the author's guide
    host/modapi/ui_js.h                           a module the host ships as JavaScript (longshot/ui's reconciler,
                                                  modapi/ui/runtime.js) as a C string; its sha256 is the source's
    assets/modding/packages/mod-tools/lib/ui-runtime.js   the same source, for the fake game
    host/modapi/together_js.h                     longshot/mods, longshot/net and longshot/worker's source
                                                  (modapi/together/runtime.js) as a C string
    assets/modding/packages/mod-tools/lib/together-runtime.js   the same source, for the fake game
    host/modapi/testing_js.h                      the game's mod test runner (modapi/testing/runner.js) as a C string
    assets/modding/packages/mod-tools/lib/testing-runtime.js   the same source, for the fake game's longshot-mod test
    host/modapi/behaviour_js.h                    longshot/behaviour's source (modapi/behaviour/runtime.js) as a C string
    assets/modding/packages/mod-tools/lib/behaviour-runtime.js  the same source, for the fake game
    host/modapi/system_mods.h                     the system mods the build ships (assets/modding/system/<name>/): each one's
                                                  name, the hash of its shipped files (nx2/system_mods.py tree_hash) and
                                                  its manifest's "system" defaults, compiled into the game, which trusts
                                                  an installed system mod only when its files hash to it

The format is described in assets/modding/docs/api-schema.md#the-schema. Standard library only (tomllib: Python 3.11 or later).
"""
import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

try:
    import tomllib
except ImportError:  # (Python 3.10 and older)
    sys.exit("modapi/generate.py needs Python 3.11 or later (tomllib)")

ROOT = Path(__file__).resolve().parents[1]
SCHEMA = ROOT / "modapi" / "schema"

OUT_HEADER = "host/modapi/longshot_api.h"
OUT_DTS = "assets/modding/packages/api/longshot.d.ts"
OUT_JSON = "assets/modding/packages/mod-tools/lib/schema.json"
OUT_REFERENCE = "assets/modding/docs/reference.md"
OUT_PERMISSIONS = "assets/modding/docs/permissions.md"
# A hand-written page with generated blocks: the text between <!-- generated:NAME --> and <!-- /generated:NAME -->
# is replaced, the rest is left alone.
GUIDE = "assets/modding/docs/scripting.md"
# The system mods' table (assets/modding/docs/system-mods.md): made from assets/modding/system/, not from the schema
OUT_SYSTEM = "host/modapi/system_mods.h"

# Modules implemented in JavaScript the host ships (a [[module]]'s `js`): no schema namespace, their exports made by the
# source when a mod first imports one. Each source is one function expression (modapi/ui/runtime.js says how it is
# called); it is made into a C string for the host and copied for the fake game. A [[module]]'s `types` names the
# hand-written declarations included in longshot.d.ts (one file may declare several modules), and its `guide` the page of
# assets/modding/docs/ that explains them. Such a module may also list the `features` has() answers for it and the
# `permissions` its members check (the C side checks them itself; listing them here puts them in the tables).
JS_SOURCES = {
    "modapi/ui/runtime.js": {"c": "host/modapi/ui_js.h", "symbol": "modui_js_source",
                             "lib": "assets/modding/packages/mod-tools/lib/ui-runtime.js"},
    "modapi/together/runtime.js": {"c": "host/modapi/together_js.h", "symbol": "modtogether_js_source",
                                   "lib": "assets/modding/packages/mod-tools/lib/together-runtime.js"},
    "modapi/behaviour/runtime.js": {"c": "host/modapi/behaviour_js.h", "symbol": "modbehaviour_js_source",
                                    "lib": "assets/modding/packages/mod-tools/lib/behaviour-runtime.js"},
}
JS_TYPES = {"modapi/ui/longshot-ui.d.ts", "modapi/together/longshot-together.d.ts", "modapi/behaviour/longshot-behaviour.d.ts"}
# JavaScript the host ships that is no module of the API: the test runner of the game's test mode (assets/modding/docs/testing.md;
# host/modapi/testing.c evaluates it for the runner's "longshot/testing" alone), made into a C string and copied for the
# fake game (lib/game-test.js takes its game-free parts) as JS_SOURCES are
HOST_JS = {
    "modapi/testing/runner.js": {"c": "host/modapi/testing_js.h", "symbol": "modtesting_js_source",
                                 "lib": "assets/modding/packages/mod-tools/lib/testing-runtime.js",
                                 "how": "The JavaScript host/modapi/testing.c evaluates in the test runner's context (the game's test mode,\n"
                                        "   assets/modding/docs/testing.md) when it imports \"longshot/testing\": one function expression."},
}

# The packages whose version follows the API's (spec 13: "@longshot/api": "~0.3" is a mod's "api": "0.3").
PACKAGES = ["assets/modding/packages/api/package.json", "assets/modding/packages/mod-tools/package.json"]

ROOT_NS = "longshot"        # the namespace of the module "longshot"
ROOT_MODULE = "longshot"
SUBSCRIBE_OPTIONS = "SubscribeOptions"   # the options record every event's on() takes
FILTER_OPTIONS = "FilterOptions"         # the options record every filter takes (its field `exclusive`)
# types.toml's [[handle]] types, by name (load() fills it before any type expression is read): a game object or a mod's
# resource a script holds by reference, never by value
HANDLES = {}
SCALARS = {"bool", "int", "number", "string", "bytes", "value", "feature"}
# A function of the mod the host calls later (a timer's, dev.keep's init): a parameter only. The adapter keeps it and hands
# the service an id (lsapi_callback); a function that returns `subscription` gives the script a Subscription that ends it
CALLBACK = "callback"
SUBSCRIPTION = "subscription"
# What an asynchronous function's Promise may settle with (returns.async = true): the service settles it later, from any
# thread, and the script's continuations run at the next acquire phase, under that callback's budget
# (bytes: a fresh copy the host settles with, made a frozen ArrayBuffer of the mod's at that frame, as a bytes result is)
ASYNC_RESULTS = {"bool", "int", "number", "string", "enum", "value", "bytes"}
# What a list result may hold, with its C list type (lsapi_<x>_list) and the scratch field it lands in
LIST_ITEMS = {"bool": "bool", "int": "int", "number": "number", "string": "str"}
# The most bytes a bytes argument or result holds (LSAPI_BYTES_MAX): a 4 MiB part of a RomFS file is the largest result
BYTES_MAX = 4 << 20
RISKS = ["low", "medium", "high", "unsafe"]
# The errors the bindings raise themselves (the base and these must exist)
NEEDED_ERRORS = {"stale": "StaleHandleError", "claim": "ClaimError", "argument": "ArgumentError",
                 "context": "ContextError", "permission": "PermissionError", "feature": "NotAvailableError",
                 "unknown": "UnknownNameError", "limit": "LimitError", "host": "HostError"}

# Names a member may not have, so the same names work in JavaScript, Lua and C (the spec keeps Lua possible, 7.1),
# and as C struct fields once made snake_case.
RESERVED = set("""
    and break do else elseif end false for function goto if in local nil not or repeat return then true until while
    await case catch class const continue debugger default delete enum export extends finally import instanceof let
    new null static super switch this throw try typeof var void with yield implements interface package private
    protected public arguments eval undefined
    auto char double extern float goto inline int long register restrict short signed sizeof struct typedef union
    unsigned volatile bool
    alignas alignof and_eq asm bitand bitor char8_t char16_t char32_t co_await co_return co_yield compl concept
    const_cast consteval constexpr constinit decltype dynamic_cast explicit friend mutable namespace noexcept not_eq
    nullptr operator or_eq reinterpret_cast requires static_assert static_cast template thread_local typeid typename
    using virtual wchar_t xor xor_eq
    constructor prototype toJSON toString valueOf hasOwnProperty isPrototypeOf propertyIsEnumerable toLocaleString
    then
    on off
""".split())
# (on and off are an event's and a subscription's; constructor and the other Object.prototype names, and then, would
#  shadow or confuse what every JavaScript object already has; default is a module's default export)
# (global is not here although Lua 5.5 reserves it: storage.global keeps the name, and the Lua adapter is to be built
#  with LUA_COMPAT_GLOBAL, where it is a keyword only at the start of a declaration; modapi/schema/storage.global.toml)

# Type names the outputs already use, or that would shadow a JavaScript global in the declarations
RESERVED_TYPES = set("""
    Feature Permission ErrorName Subscription Event Opt RequiredFeatures Module Value ModSettings SettingId SettingValue
    KeybindValue Draft DeepMutable Handle
    Object Function Array String Number Boolean Symbol BigInt Error Promise Map Set WeakMap WeakSet WeakRef RegExp
    Date JSON Math Reflect Proxy ArrayBuffer DataView Uint8Array Int8Array Uint16Array Int16Array Uint32Array
    Int32Array Float32Array Float64Array Iterator Record Partial Readonly ErrorOptions InternalError TypeError
    RangeError SyntaxError ReferenceError EvalError URIError AggregateError DisposableStack
""".split())

MEMBER = re.compile(r"[a-z][A-Za-z0-9]*\Z")
TYPENAME = re.compile(r"[A-Z][A-Za-z0-9]*\Z")
ERRNAME = re.compile(r"[A-Z][A-Za-z0-9]*Error\Z")
# (a permission with an argument is written as its pattern: "net:<origin>" for each origin, "net:*" for any)
PERMNAME = re.compile(r"[a-z][a-z0-9]*(\.[a-z][a-z0-9]*)*(:(<[a-z]+>|\*))?\Z")
FEATURE = re.compile(r"[a-z][A-Za-z0-9]*(\.[a-z][A-Za-z0-9]*)*\Z")
MODULE = re.compile(r"longshot(/[a-z][a-z0-9-]*)*\Z")
VERSION = re.compile(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\Z")


class SchemaError(Exception):
    pass


def fail(where, message):
    raise SchemaError("%s: %s" % (where, message))


def keys(where, table, required, optional=()):
    if not isinstance(table, dict):
        fail(where, "expected a table")
    for k in required:
        if k not in table:
            fail(where, "missing '%s'" % k)
    extra = set(table) - set(required) - set(optional)
    if extra:
        fail(where, "unknown key(s) %s (allowed: %s)" % (", ".join(sorted(extra)),
                                                        ", ".join(list(required) + list(optional))))


def text(where, value):
    if not isinstance(value, str) or not value.strip():
        fail(where, "expected a non-empty string")
    return value


# C names that a Windows header defines away as macros (minwindef.h's `#define near` and `far`): a field so named would
# vanish from a struct in a file that includes windows.h first, and the struct would not be the same in every file
C_MACROS = {"near", "far"}


def snake(name):
    c = re.sub(r"(?<=[a-z0-9])([A-Z])", r"_\1", name).lower()
    return c + "_" if c in C_MACROS else c


# ---- type expressions ----

def parse_type(where, expr, records, enums, units):
    """'int', 'string?', 'list<Vec3>', 'PlayerState', 'QuarterHearts' -> {"kind": ...}; optional only at the outside."""
    expr = expr.strip()
    if expr.endswith("?"):
        inner = parse_type(where, expr[:-1], records, enums, units)
        if inner["kind"] in ("optional", "value", "void", "feature", CALLBACK, SUBSCRIPTION, "handle"):
            fail(where, "'%s': %s cannot be optional" % (expr, inner["kind"]))
        return {"kind": "optional", "of": inner}
    m = re.fullmatch(r"list<(.+)>", expr)
    if m:
        inner = parse_type(where, m.group(1), records, enums, units)
        if inner["kind"] in ("optional", "void", "feature", CALLBACK, SUBSCRIPTION, "handle"):
            fail(where, "'%s': a list's items cannot be %s" % (expr, inner["kind"]))
        return {"kind": "list", "of": inner}
    if expr in SCALARS or expr in (CALLBACK, SUBSCRIPTION):
        return {"kind": expr}
    if expr in records:
        return {"kind": "record", "name": expr}
    if expr in enums:
        return {"kind": "enum", "name": expr}
    if expr in units:
        return {"kind": "unit", "name": expr, "of": {"kind": units[expr]["of"]}}
    if expr in HANDLES:
        return {"kind": "handle", "name": expr}
    fail(where, "unknown type '%s' (a scalar: %s; list<T>; T?; or a unit, record, enum or handle of types.toml)"
         % (expr, ", ".join(sorted(SCALARS))))


def type_text(t):
    k = t["kind"]
    if k == "optional":
        return type_text(t["of"]) + "?"
    if k == "list":
        return "list<%s>" % type_text(t["of"])
    if k in ("record", "enum", "unit", "handle"):
        return t["name"]
    return k


def base_type(t):
    """A unit as its number type; anything else as it is."""
    return t["of"] if t["kind"] == "unit" else t


def record_of(t):
    """The record a type names (T or T?), or None."""
    inner = t["of"] if t["kind"] == "optional" else t
    return inner["name"] if inner["kind"] == "record" else None


# ---- loading and checking ----

def check_since(where, since, api_version):
    text(where + ".since", since)
    if not VERSION.match(since):
        fail(where, "since '%s' is not major.minor" % since)
    if not since.startswith("0."):
        fail(where, "since '%s': the API is 0.x until real mods prove it (spec 14.1)" % since)
    if tuple(map(int, since.split("."))) > tuple(map(int, api_version.split("."))):
        fail(where, "since '%s' is newer than the API's version %s" % (since, api_version))


def member_name(where, name):
    text(where, name)
    if not MEMBER.match(name):
        fail(where, "'%s' is not lowerCamelCase ASCII" % name)
    if name in RESERVED:
        fail(where, "'%s' is reserved in JavaScript, Lua or C" % name)


def schema_files():
    return sorted(p for p in SCHEMA.iterdir() if p.suffix == ".toml")


def schema_hash(files):
    h = hashlib.sha256()
    for p in files:
        h.update(p.name.encode("utf-8") + b"\0")
        h.update(p.read_bytes().replace(b"\r\n", b"\n") + b"\0")
    return h.hexdigest()


def default_module(ns):
    return ROOT_MODULE if ns == ROOT_NS else ROOT_MODULE + "/" + ns.split(".")[0]


def load():
    files = schema_files()
    raw = {}
    for p in files:
        try:
            raw[p.name] = tomllib.loads(p.read_text(encoding="utf-8"))
        except tomllib.TOMLDecodeError as e:
            raise SchemaError("%s: %s" % (p.name, e))
    if "api.toml" not in raw or "types.toml" not in raw:
        raise SchemaError("modapi/schema needs api.toml and types.toml")

    api = raw["api.toml"]
    keys("api.toml", api, ["api"], ["module", "context", "thread", "phase", "error", "permission", "value"])
    keys("api.toml [api]", api["api"], ["version", "namespaces"])
    version = text("api.version", api["api"]["version"])
    if not VERSION.match(version) or not version.startswith("0."):
        fail("api.toml", "version '%s' must be 0.x as major.minor" % version)
    ns_names = api["api"]["namespaces"]
    if not ns_names or ns_names[0] != ROOT_NS:
        fail("api.toml", "namespaces must start with '%s'" % ROOT_NS)

    s = {"version": version, "hash": schema_hash(files)}

    def named(section, pattern, extra_required=(), extra_optional=(), doc=True):
        out, seen = [], set()
        for i, item in enumerate(api.get(section, [])):
            where = "api.toml [[%s]] #%d" % (section, i + 1)
            keys(where, item, ["name"] + (["doc"] if doc else []) + list(extra_required), extra_optional)
            name = text(where + ".name", item["name"])
            if not pattern.match(name):
                fail(where, "'%s' is not a valid %s name" % (name, section))
            if name in seen:
                fail(where, "'%s' declared twice" % name)
            seen.add(name)
            if doc:
                text(where + ".doc", item["doc"])
            out.append(item)
        return out

    s["modules"] = [{"name": m["name"], "doc": m["doc"], "reserved": bool(m.get("reserved", False)),
                     "js": m.get("js"), "types": m.get("types"), "guide": m.get("guide"),
                     "features": list(m.get("features", [])), "permissions": list(m.get("permissions", []))}
                    for m in named("module", MODULE, extra_optional=["reserved", "js", "types", "guide", "features",
                                                                     "permissions"])]
    for m in s["modules"]:
        where = "api.toml [[module]] " + m["name"]
        if (m["js"] is None) != (m["types"] is None) or (m["js"] is None) != (m["guide"] is None):
            fail(where, "a module the host ships as JavaScript has `js` (its source), `types` (its declarations) and "
                 "`guide` (its page), all three")
        if m["js"] is None and (m["features"] or m["permissions"]):
            fail(where, "only a module the host ships as JavaScript lists its features and permissions; a schema "
                 "namespace's come from its members")
        for f in m["features"]:
            if not isinstance(f, str) or not FEATURE.match(f):
                fail(where, "feature '%s' is not dotted lowerCamelCase" % f)
        if m["js"] is not None:
            if not (ROOT / "assets" / "modding" / "docs" / m["guide"]).is_file():
                fail(where, "guide assets/modding/docs/%s is missing" % m["guide"])
            if m["reserved"]:
                fail(where, "a module is reserved or implemented (`js`), not both")
            if m["js"] not in JS_SOURCES:
                fail(where, "js '%s' is not one of generate.py's JS_SOURCES (%s)" % (m["js"], ", ".join(JS_SOURCES)))
            if m["types"] not in JS_TYPES:
                fail(where, "types '%s' is not one of generate.py's JS_TYPES" % m["types"])
            for rel in (m["js"], m["types"]):
                if not (ROOT / rel).is_file():
                    fail(where, "%s is missing" % rel)
    if not s["modules"] or s["modules"][0]["name"] != ROOT_MODULE or s["modules"][0]["reserved"]:
        fail("api.toml", "the first [[module]] must be '%s'" % ROOT_MODULE)
    modules = {m["name"]: m for m in s["modules"]}
    s["contexts"] = named("context", MEMBER)
    s["threads"] = named("thread", MEMBER)
    s["phases"] = named("phase", MEMBER, ["thread"])
    for ph in s["phases"]:
        if ph["thread"] not in {t["name"] for t in s["threads"]}:
            fail("phase " + ph["name"], "unknown thread '%s'" % ph["thread"])

    # (errors: the base first, then the ones a call can throw, each with its fields)
    s["errors"] = []
    for e in named("error", ERRNAME, extra_optional=["base", "fields"]):
        fields, seen = [], set()
        for f in e.get("fields", []):
            where = "error %s field %s" % (e["name"], f.get("name"))
            keys(where, f, ["name", "type", "doc"])
            member_name(where, f["name"])
            if f["name"] in seen or f["name"] in ("name", "message", "stack", "cause"):
                fail(where, "declared twice, or one an Error already has")
            seen.add(f["name"])
            if f["type"] != "string":
                fail(where, "an error's fields are strings")
            fields.append({"name": f["name"], "type": {"kind": "string"}, "doc": text(where, f["doc"])})
        s["errors"].append({"name": e["name"], "doc": e["doc"], "base": bool(e.get("base", False)), "fields": fields})
    if not s["errors"] or not s["errors"][0]["base"] or any(e["base"] for e in s["errors"][1:]):
        fail("api.toml", "the first [[error]] is the base (base = true), and only it")
    s["error_base"] = s["errors"][0]["name"]
    s["thrown"] = s["errors"][1:]
    for needed in NEEDED_ERRORS.values():
        if needed not in {e["name"] for e in s["thrown"]}:
            fail("api.toml", "the bindings need the error %s" % needed)

    # (host: a permission the host checks outside the schema's members, saying where: ui.hud is longshot/ui's mount, in
    #  host/modapi/ui.c. Such a permission needs no member of its own)
    # (system: a permission only Longshot's own system mods may hold, never one a player installs: the loader refuses a
    #  mod outside the shipped system folder that lists it, assets/modding/docs/system-mods.md)
    s["permissions"] = named("permission", PERMNAME, ["risk", "told", "since"], ["host", "system"], doc=False)
    for p in s["permissions"]:
        if p["risk"] not in RISKS:
            fail("permission " + p["name"], "risk must be one of %s" % ", ".join(RISKS))
        if not isinstance(p.get("system", False), bool):
            fail("permission " + p["name"], "system is true or false")
        p["system"] = bool(p.get("system", False))
        check_since("permission " + p["name"], p["since"], version)
    # (a mod's grants are a 64-bit mask, lsapi_perm_bits (ModRt's granted), whose bit 0 is "none": 63 permissions at most)
    if len(s["permissions"]) > 63:
        fail("api.toml", "%d permissions: a mod's grants are 64 bits, bit 0 none, so 63 at most"
             % len(s["permissions"]))
    if not s["contexts"] or not s["phases"]:
        fail("api.toml", "needs at least one context and one phase")
    # the limits of a structured value (a `value` parameter or result that is not log's parts)
    s["value"] = None
    if "value" in api:
        v = api["value"]
        keys("api.toml [value]", v, ["depth", "bytes", "doc"])
        for k, lo, hi in (("depth", 1, 255), ("bytes", 64, 1 << 24)):
            if not isinstance(v[k], int) or isinstance(v[k], bool) or not lo <= v[k] <= hi:
                fail("api.toml [value]", "%s must be a whole number from %d to %d" % (k, lo, hi))
        s["value"] = {"depth": v["depth"], "bytes": v["bytes"], "doc": text("api.toml [value].doc", v["doc"])}

    # types
    types = raw["types.toml"]
    keys("types.toml", types, [], ["record", "enum", "unit", "interface", "handle"])
    records, enums, units = {}, {}, {}
    taken = set()
    # handles first: records and functions name them (their methods and events are read with the namespaces, below)
    HANDLES.clear()
    s["handles"] = []
    for i, item in enumerate(types.get("handle", [])):
        where = "types.toml [[handle]] #%d" % (i + 1)
        keys(where, item, ["name", "since", "doc"], ["release", "function", "event"])
        name = text(where + ".name", item["name"])
        if not TYPENAME.match(name) or name in taken:
            fail(where, "'%s' is not a new UpperCamelCase type name" % name)
        if name in RESERVED_TYPES or name in {e["name"] for e in s["errors"]}:
            fail(where, "'%s' is taken (by the outputs, an error class or a JavaScript global)" % name)
        taken.add(name)
        check_since(where, item["since"], version)
        h = {"name": name, "lower": name[0].lower() + name[1:], "since": item["since"],
             "doc": text(where + ".doc", item["doc"]), "release": item.get("release"), "functions": [], "events": [],
             "methods": [], "dispose": None, "raw": item}
        HANDLES[name] = h
        s["handles"].append(h)
    for kind, store in (("unit", units), ("enum", enums), ("record", records)):
        for i, item in enumerate(types.get(kind, [])):
            where = "types.toml [[%s]] #%d" % (kind, i + 1)
            body = {"enum": "values", "record": "fields", "unit": "of"}[kind]
            keys(where, item, ["name", "since", "doc", body], ["options"] if kind == "record" else [])
            name = text(where + ".name", item["name"])
            if not TYPENAME.match(name) or name in taken:
                fail(where, "'%s' is not a new UpperCamelCase type name" % name)
            if name in RESERVED_TYPES or name in {e["name"] for e in s["errors"]}:
                fail(where, "'%s' is taken (by the outputs, an error class or a JavaScript global)" % name)
            taken.add(name)
            check_since(where, item["since"], version)
            text(where + ".doc", item["doc"])
            if kind == "unit" and item["of"] not in ("int", "number"):
                fail(where, "a unit is an int or a number")
            store[name] = item
    s["units"] = [{"name": n, "of": u["of"], "since": u["since"], "doc": u["doc"]} for n, u in units.items()]
    for name, e in enums.items():
        seen = set()
        for v in e["values"]:
            keys("enum %s value" % name, v, ["name", "doc"])
            member_name("enum %s value" % name, v["name"])
            if v["name"] in seen:
                fail("enum " + name, "value '%s' twice" % v["name"])
            seen.add(v["name"])
    s["enums"] = [{"name": n, "since": e["since"], "doc": e["doc"], "values": e["values"]} for n, e in enums.items()]

    field_features = []
    s["records"] = []
    for name, r in records.items():
        fields, seen = [], set()
        options = bool(r.get("options", False))
        if not r["fields"] and not options:
            fail("record " + name, "has no fields (only an options record may have none yet)")
        for f in r["fields"]:
            where = "record %s field %s" % (name, f.get("name"))
            keys(where, f, ["name", "type", "doc"], ["feature", "since"])
            member_name(where, f["name"])
            if f["name"] in seen:
                fail(where, "declared twice")
            seen.add(f["name"])
            t = parse_type(where, f["type"], records, enums, units)
            if t["kind"] in ("value", "bytes", "list", "feature", CALLBACK, SUBSCRIPTION):
                fail(where, "a record field cannot be %s yet" % type_text(t))
            # (an options record's field may be another options record declared before it: `where` of a rule)
            if options and base_type(t)["kind"] not in ("bool", "int", "number", "string", "enum") and not (
                    t["kind"] == "record" and records.get(t["name"], {}).get("options")):
                fail(where, "an options record's field is a scalar, an enum, a unit or an options record (it may be left "
                     "out, never null)")
            field = {"name": f["name"], "type": t, "doc": text(where + ".doc", f["doc"]),
                     "since": f.get("since", r["since"]), "feature": f.get("feature")}
            check_since(where, field["since"], version)
            if field["feature"] is not None:
                if not FEATURE.match(field["feature"]):
                    fail(where, "feature '%s' is not dotted lowerCamelCase" % field["feature"])
                if options:
                    fail(where, "an options record's fields have no feature")
                field_features.append((field["feature"], name, f["name"], where))
            fields.append(field)
        s["records"].append({"name": name, "since": r["since"], "doc": r["doc"], "fields": fields,
                             "options": options})
    # (a record may only contain records declared before it, so the C structs come out in order)
    order = [r["name"] for r in s["records"]]
    for r in s["records"]:
        for f in r["fields"]:
            inner = record_of(f["type"])
            if inner and order.index(inner) >= order.index(r["name"]):
                fail("record %s field %s" % (r["name"], f["name"]), "record %s must be declared earlier" % inner)
            if inner and records[inner].get("options") and not r["options"]:
                fail("record %s field %s" % (r["name"], f["name"]), "an options record is only an argument")

    perms = {p["name"] for p in s["permissions"]}
    ctxs = {c["name"] for c in s["contexts"]}
    errs = {e["name"] for e in s["thrown"]}
    phases = {p["name"]: p for p in s["phases"]}

    def parse_function(where, f, ns):
        """A [[function]] table: its checks, its params, result and errors. ns is its namespace (None for an
        interface's: its path and feature are its binding's, made when a namespace implements it)."""
        keys(where, f, ["name", "since", "permission", "contexts", "doc"],
             ["params", "returns", "throws", "cache", "unknown_name", "ts", "method"])
        # (ts: the TypeScript signature, when the generated one cannot say it: generics, as settings.get's typed ids.
        #  Only the types; the bindings, the fake game and the reference keep the schema's)
        ts_sig = f.get("ts")
        if ts_sig is not None:
            text(where + ".ts", ts_sig)
            if not ts_sig.startswith(f["name"] + "(") and not ts_sig.startswith(f["name"] + "<"):
                fail(where, "ts is the function's TypeScript signature, starting with its name: '%s(...)'" % f["name"])
        member_name(where, f["name"])
        check_since(where, f["since"], version)
        if f["permission"] != "none" and f["permission"] not in perms:
            fail(where, "unknown permission '%s' (declare it in api.toml, or 'none')" % f["permission"])
        if not f["contexts"] or set(f["contexts"]) - ctxs:
            fail(where, "contexts must name some of %s" % ", ".join(sorted(ctxs)))
        if ns == "content" and f["contexts"] != ["content"]:   # (the content stage's own: no game, no frames)
            fail(where, "content's functions run in the content context only (spec 6.2)")
        # (an interface's too: its bindings are game data. settings.get alone also in the content module: the mod's own
        #  values, read only, which its plan is kept by; files' too: the mod's own files, read only, never the game's)
        if ns == "settings" and f["name"] == "get" and f["contexts"] == ["mod", "content"]:
            pass
        elif ns == "files":
            pass
        elif ns not in (ROOT_NS, "log", "content") and f["contexts"] != ["mod"]:
            fail(where, "only longshot, log and files are callable from a worker or the content module (spec 7.4, 6.2)")
        params, pseen = [], set()
        for j, p in enumerate(f.get("params", [])):
            pw = "%s param %s" % (where, p.get("name"))
            keys(pw, p, ["name", "type", "doc"], ["variadic", "optional", "ts"])
            member_name(pw, p["name"])
            if p["name"] in pseen:
                fail(pw, "declared twice")
            pseen.add(p["name"])
            t = parse_type(pw, p["type"], records, enums, units)
            if t["kind"] in ("list", SUBSCRIPTION) or (t["kind"] == "optional"):
                fail(pw, "%s parameters are not supported by the bindings yet" % type_text(t))
            if t["kind"] == "bytes" and (p.get("variadic") or p.get("optional")):
                fail(pw, "a bytes parameter is neither variadic nor optional")
            if "ts" in p and t["kind"] != CALLBACK:
                fail(pw, "ts (a callback's TypeScript type) is for a callback parameter")
            if t["kind"] == CALLBACK and (p.get("variadic") or p.get("optional")):
                fail(pw, "a callback is neither variadic nor optional")
            variadic = bool(p.get("variadic", False))
            # a record parameter is an options record with fields, every one of which may be left out (player.set's
            # changes): the adapter hands its fields over by name (LSAPI_V_FIELDS), the thunk checks each
            # ... or a plain record of scalars, every field given (a position: Vec3)
            plain = t["kind"] == "record" and not records[t["name"]].get("options") and all(
                parse_type(pw, x["type"], records, enums, units)["kind"] in ("bool", "int", "number", "string", "enum",
                                                                             "unit")
                for x in records[t["name"]]["fields"])
            if t["kind"] == "record" and not plain and (not records[t["name"]].get("options")
                                                        or not records[t["name"]]["fields"] or variadic):
                fail(pw, "a record parameter is an options record with fields (options = true in types.toml), or a "
                     "record of scalars whose every field is given")
            if variadic and j != len(f["params"]) - 1:
                fail(pw, "only the last parameter can be variadic")
            # a trailing options record may be left out (items.grant(item) as items.grant(item, {})): its fields are all
            # absent then. Only the last parameter, and only an options record: a function that grows takes one
            optional = bool(p.get("optional", False))
            if optional and (j != len(f["params"]) - 1 or t["kind"] != "record" or variadic):
                fail(pw, "only the last parameter, an options record, can be optional (optional = true)")
            if variadic and t["kind"] != "value":
                fail(pw, "only a 'value' parameter can be variadic (log's parts)")
            # a `value` that is not variadic is a structured value: data, crossing as JSON text (api.toml [value])
            structured = t["kind"] == "value" and not variadic
            if structured and s["value"] is None:
                fail(pw, "a structured 'value' parameter needs api.toml's [value] limits")
            params.append({"name": p["name"], "type": t, "doc": text(pw, p["doc"]), "variadic": variadic,
                           "structured": structured, "record": t["name"] if t["kind"] == "record" else None,
                           "optional": optional, "ts": p.get("ts", "() => void") if t["kind"] == CALLBACK else None})
        callbacks = [k for k, p in enumerate(params) if p["type"]["kind"] == CALLBACK]
        if len(callbacks) > 1:
            fail(where, "a function takes at most one callback")
        returns = None
        is_async = False
        if "returns" in f:
            keys(where + " returns", f["returns"], ["type", "doc"], ["async"])
            returns = {"type": parse_type(where + " returns", f["returns"]["type"], records, enums, units),
                       "doc": text(where + " returns", f["returns"]["doc"])}
            rt = returns["type"]
            is_async = bool(f["returns"].get("async", False))
            if rt["kind"] == CALLBACK:
                fail(where, "a callback is a parameter, not a result")
            if rt["kind"] == SUBSCRIPTION and (len(callbacks) != 1 or is_async):
                fail(where, "a function that returns a subscription takes one callback (the subscription ends it), "
                     "and is not async")
            if rt["kind"] == "bytes" and f.get("cache"):
                fail(where, "a bytes result is a fresh copy at each call: never cached")
            if is_async and base_type(rt)["kind"] not in ASYNC_RESULTS:
                fail(where, "an async function's Promise settles with one of %s" % ", ".join(sorted(ASYNC_RESULTS)))
            listed = rt["kind"] == "list" and (rt["of"]["kind"] in LIST_ITEMS or (
                rt["of"]["kind"] == "record" and not records[rt["of"]["name"]].get("options")))
            if rt["kind"] == "feature" or (rt["kind"] == "list" and not listed):
                fail(where, "%s returns are not supported by the bindings yet (a list result holds %s, or records)"
                     % (type_text(rt), ", ".join(sorted(LIST_ITEMS))))
            if rt["kind"] == "value" and s["value"] is None:
                fail(where, "a 'value' result needs api.toml's [value] limits")
            if rt["kind"] == "handle" and f["contexts"] != ["mod"]:
                fail(where, "a handle is the mod's own: a function that makes one runs in the mod's context only")
            rec = record_of(returns["type"])
            if rec and records[rec].get("options"):
                fail(where, "an options record is only an argument")
        cache = f.get("cache")
        if cache is not None and is_async:
            fail(where, "an async function is not cached")
        if cache is not None:
            if cache != "frame":
                fail(where, "cache is \"frame\" (the same frozen result within a game frame) or absent")
            if params or not returns or not record_of(returns["type"]):
                fail(where, "a function cached per frame takes nothing and returns a record (or nothing)")
            if "frame" not in {x["name"] for x in records[record_of(returns["type"])]["fields"]}:
                fail(where, "a record cached per frame carries its `frame`")
        throws = f.get("throws", [])
        for e in throws:
            if e not in errs:
                fail(where, "throws unknown error '%s'" % e)
        unknown = f.get("unknown_name")
        if (unknown is not None) != (NEEDED_ERRORS["unknown"] in throws):
            fail(where, "a function that throws %s says which list and which argument (unknown_name), and only it"
                 % NEEDED_ERRORS["unknown"])
        if unknown is not None:
            keys(where + " unknown_name", unknown, ["list", "param"])
            text(where + " unknown_name.list", unknown["list"])
            idx = [k for k, p in enumerate(params) if p["name"] == unknown["param"] and not p["variadic"]
                   and p["type"]["kind"] == "string"]
            if not idx:
                fail(where, "unknown_name.param names none of its string parameters")
            unknown = {"list": unknown["list"], "param": unknown["param"], "index": idx[0]}
        implied = [NEEDED_ERRORS["argument"], NEEDED_ERRORS["context"]] \
            + ([NEEDED_ERRORS["permission"]] if f["permission"] != "none" else []) \
            + ([NEEDED_ERRORS["feature"]] if ns != ROOT_NS else [])
        # a method: also a function of its first parameter's handle (actor.info() is actors.info(actor)). The one its
        # handle's `release` names is also that handle's [Symbol.dispose] (a Rule's remove), so `using` ends it: set
        # (dispose) when the namespace is read, below
        method = f.get("method", False)
        if not isinstance(method, bool):
            fail(where, "method is true or false")
        if method and (not params or params[0]["type"]["kind"] != "handle" or params[0]["variadic"] or ns is None):
            fail(where, "a method's first parameter is the handle it is a method of (and an interface has no methods)")
        path = f["name"] if ns in (ROOT_NS, None) else ns + "." + f["name"]
        return {
            "name": f["name"], "path": path, "since": f["since"], "permission": f["permission"],
            "contexts": f["contexts"], "doc": text(where, f["doc"]), "params": params, "returns": returns,
            "throws": sorted(set(throws) | set(implied), key=lambda e: [x["name"] for x in s["thrown"]].index(e)),
            "feature": None if ns in (ROOT_NS, None) else path, "cache": cache, "unknown_name": unknown,
            "interface": None, "binding": None, "ts": ts_sig, "async": is_async,
            "callback": callbacks[0] if callbacks else None,
            "subscribes": bool(returns and returns["type"]["kind"] == SUBSCRIPTION), "handle": None,
            "method": params[0]["type"]["name"] if method else None, "dispose": False}

    # interfaces (types.toml [[interface]]): functions defined once and bound by each namespace that `implements` one,
    # so its bindings are objects (Lua: tables) with the same members, each a plain function (no `this`, no `self`)
    s["interfaces"] = []
    for i, it in enumerate(types.get("interface", [])):
        where = "types.toml [[interface]] #%d" % (i + 1)
        keys(where, it, ["name", "since", "doc", "function"])
        name = text(where + ".name", it["name"])
        if not TYPENAME.match(name) or name in taken:
            fail(where, "'%s' is not a new UpperCamelCase type name" % name)
        if name in RESERVED_TYPES or name in {e["name"] for e in s["errors"]}:
            fail(where, "'%s' is taken (by the outputs, an error class or a JavaScript global)" % name)
        taken.add(name)
        check_since(where, it["since"], version)
        fns, fseen = [], set()
        for j, f in enumerate(it["function"]):
            fw = "%s [[interface.function]] #%d" % (where, j + 1)
            if not isinstance(f, dict) or f.get("name") in fseen:
                fail(fw, "declared twice, or not a table")
            fseen.add(f["name"])
            fn = parse_function(fw, f, None)
            if fn["cache"]:
                fail(fw, "an interface's function is not cached per frame")
            fns.append(fn)
        if not fns:
            fail(where, "an interface has functions")
        s["interfaces"].append({"name": name, "since": it["since"], "doc": text(where + ".doc", it["doc"]),
                                "functions": fns, "bindings": []})
    interfaces = {x["name"]: x for x in s["interfaces"]}

    # handles' own members (types.toml [[handle]], read with the types above): its [[handle.function]] methods and its
    # [[handle.event]] events. One with `release` is the mod's resource, made by a call and ended by that method (also its
    # [Symbol.dispose]): its other members throw StaleHandleError once it is released. The host knows each as an
    # lsapi_handle (id, generation, type)
    perms_ok = {p["name"] for p in s["permissions"]}
    for i, hd in enumerate(s["handles"]):
        h = hd["raw"]
        where = "types.toml [[handle]] #%d" % (i + 1)
        name, lower = hd["name"], hd["lower"]
        fns, fseen = [], set()
        for j, f in enumerate(h.get("function", [])):
            fw = "%s [[handle.function]] #%d" % (where, j + 1)
            if not isinstance(f, dict) or f.get("name") in fseen:
                fail(fw, "declared twice, or not a table")
            fseen.add(f["name"])
            fn = parse_function(fw, f, None)
            if fn["cache"] or fn["contexts"] != ["mod"]:
                fail(fw, "a handle's method is not cached, and runs in the mod's context only")
            if fn["returns"] and fn["returns"]["type"]["kind"] == "handle":
                fail(fw, "a handle's method does not make another handle yet")
            if fn["method"]:
                fail(fw, "a handle's own method is its method already (method = true is for a namespace's function)")
            throws = [e for e in fn["throws"] if e != NEEDED_ERRORS["feature"]]
            if hd["release"] and f["name"] != hd["release"]:
                throws.append(NEEDED_ERRORS["stale"])
            fn["throws"] = sorted(set(throws), key=lambda e: [x["name"] for x in s["thrown"]].index(e))
            fns.append(dict(fn, path=lower + "." + fn["name"], feature=None, handle=name))
        # (release names one of these, or a namespace's method of it: checked with the namespaces, below)
        rel = next((f for f in fns if f["name"] == hd["release"]), None)
        hd["own_release"] = rel is not None
        if rel is not None and (rel["params"] or rel["returns"] or rel["permission"] != "none"):
            fail(where, "release '%s' names one of its methods that takes nothing, returns nothing and needs no "
                 "permission" % hd["release"])
        evs, eseen = [], set(fseen)
        for j, e in enumerate(h.get("event", [])):
            ew = "%s [[handle.event]] #%d" % (where, j + 1)
            keys(ew, e, ["name", "since", "permission", "phase", "order", "payload", "doc"])
            member_name(ew, e["name"])
            if e["name"] in eseen:
                fail(ew, "'%s' is already a member of %s" % (e["name"], name))
            eseen.add(e["name"])
            check_since(ew, e["since"], version)
            if e["permission"] != "none" and e["permission"] not in perms_ok:
                fail(ew, "unknown permission '%s'" % e["permission"])
            if e["phase"] not in {p["name"] for p in s["phases"]}:
                fail(ew, "unknown phase '%s'" % e["phase"])
            if e["payload"] not in records or records[e["payload"]].get("options"):
                fail(ew, "the payload must be a record of types.toml")
            if not isinstance(e["order"], int) or e["order"] < 0:
                fail(ew, "order is a whole number from 0")
            evs.append({"name": e["name"], "path": lower + "." + e["name"], "since": e["since"],
                        "permission": e["permission"], "phase": e["phase"],
                        "thread": next(p["thread"] for p in s["phases"] if p["name"] == e["phase"]),
                        "order": e["order"], "payload": e["payload"], "doc": text(ew, e["doc"]), "feature": None,
                        "scope": "all", "handle": name, "filter": None, "filter_fields": [],
                        "filter_required": False})
        hd["functions"], hd["events"] = fns, evs
        del hd["raw"]

    # namespaces
    s["namespaces"] = []
    files_used = {"api.toml", "types.toml"}
    for ns in ns_names:
        fname = ns + ".toml"
        if fname not in raw:
            fail("api.toml", "namespace '%s' has no file %s" % (ns, fname))
        files_used.add(fname)
        d = raw[fname]
        keys(fname, d, ["namespace"], ["function", "event", "constant", "filter"]
             + (list(WRITE_TABLES) if ns == WRITES_NS else []))
        keys(fname + " [namespace]", d["namespace"], ["name", "since", "doc"], ["module", "implements", "ts_types"])
        if d["namespace"]["name"] != ns:
            fail(fname, "[namespace] name must be '%s'" % ns)
        for part in ns.split("."):
            member_name(fname, part)
        parent = ns.rsplit(".", 1)[0] if "." in ns else None
        if parent is not None and parent not in [n["name"] for n in s["namespaces"]]:
            fail(fname, "its parent namespace must come earlier in api.toml's list")
        module = d["namespace"].get("module", default_module(ns))
        if module not in modules:
            fail(fname, "module '%s' is not one of api.toml's [[module]]" % module)
        if modules[module]["reserved"]:
            fail(fname, "module '%s' is reserved: drop reserved = true from it first" % module)
        if modules[module]["js"]:
            fail(fname, "module '%s' is JavaScript the host ships (`js`): it has no schema namespace" % module)
        if parent is not None and module != next(n["module"] for n in s["namespaces"] if n["name"] == parent):
            fail(fname, "a nested namespace is in its parent's module")
        check_since(fname, d["namespace"]["since"], version)
        out = {"name": ns, "module": module, "parent": parent, "member": ns.split(".")[-1],
               "since": d["namespace"]["since"], "doc": text(fname + ".doc", d["namespace"]["doc"]),
               "functions": [], "events": [], "constants": [], "filters": [],
               "implements": d["namespace"].get("implements"),
               # (TypeScript the module declares beside its members, for the shapes its `value` arguments take: the
               #  bindings check those as JSON, assets/modding/docs/<guide> says them)
               "ts_types": text(fname + ".ts_types", d["namespace"]["ts_types"]) if "ts_types" in d["namespace"] else None}
        seen = set(n.split(".")[-1] for n in ns_names if "." in n and n.rsplit(".", 1)[0] == ns)
        if ns == ROOT_NS:
            seen |= {e["name"] for e in s["errors"]}
        # an interface's functions first, bound to this namespace: each its own path and feature ("storage.global.get"),
        # one service for every binding (lsapi_impl_<interface>_<name>, told which binding)
        if out["implements"] is not None:
            iface = interfaces.get(out["implements"])
            if iface is None:
                fail(fname, "implements '%s', which is no [[interface]] of types.toml" % out["implements"])
            if ns == ROOT_NS:
                fail(fname, "the module longshot's namespace implements nothing")
            for f in iface["functions"]:
                if f["name"] in seen:
                    fail(fname, "'%s' of %s is already a member of %s" % (f["name"], iface["name"], ns))
                seen.add(f["name"])
                out["functions"].append(dict(f, path=ns + "." + f["name"], feature=ns + "." + f["name"],
                                             interface=iface["name"], binding=len(iface["bindings"])))
            iface["bindings"].append(ns)

        for i, c in enumerate(d.get("constant", [])):
            where = "%s [[constant]] #%d" % (fname, i + 1)
            keys(where, c, ["name", "type", "since", "doc"], ["value"])
            member_name(where, c["name"])
            if c["name"] in seen:
                fail(where, "'%s' is already a member of %s" % (c["name"], ns))
            seen.add(c["name"])
            check_since(where, c["since"], version)
            t = parse_type(where, c["type"], records, enums, units)
            if t["kind"] == "string":
                if "value" not in c:
                    fail(where, "a string constant has its value here")
                value = c["value"].replace("{api.version}", version)
            elif t["kind"] == "record" and not records[t["name"]].get("options"):
                if "value" in c:
                    fail(where, "a record constant's value is the host's (no value here)")
                value = None
            else:
                fail(where, "a constant is a string or a record")
            out["constants"].append({"name": c["name"], "type": t, "value": value,
                                     "path": c["name"] if ns == ROOT_NS else ns + "." + c["name"],
                                     "since": c["since"], "doc": text(where, c["doc"])})

        for i, f in enumerate(d.get("function", [])):
            where = "%s [[function]] #%d" % (fname, i + 1)
            if f.get("name") in seen:
                fail(where, "'%s' is already a member of %s" % (f.get("name"), ns))
            seen.add(f.get("name"))
            fn = parse_function(where, f, ns)
            out["functions"].append(fn)
            if fn["method"]:
                h = HANDLES[fn["method"]]
                if fn["name"] in [x["name"] for x in h["methods"]]:
                    fail(where, "handle %s already has a method %s" % (h["name"], fn["name"]))
                h["methods"].append(fn)
                if h["release"] == fn["name"] and not h["own_release"]:   # (its release: also its [Symbol.dispose])
                    if len(fn["params"]) != 1:
                        fail(where, "handle %s's release %s takes only the handle" % (h["name"], fn["name"]))
                    if h["dispose"]:
                        fail(where, "handle %s's [Symbol.dispose] is already %s" % (h["name"], h["dispose"]))
                    fn["dispose"] = True
                    h["dispose"] = fn["path"]
                elif h["release"]:   # (a released handle's other members throw StaleHandleError)
                    fn["throws"] = sorted(set(fn["throws"]) | {NEEDED_ERRORS["stale"]},
                                          key=lambda e: [x["name"] for x in s["thrown"]].index(e))

        for i, e in enumerate(d.get("event", [])):
            where = "%s [[event]] #%d" % (fname, i + 1)
            # (scope "mod": fired for one mod at a time, its own (settings.changed: that mod's setting), with
            #  lsapi_fire_<event>(ctx, payload); "all", the default: for every mod that subscribed)
            keys(where, e, ["name", "since", "permission", "phase", "order", "payload", "doc"],
                 ["scope", "filter", "filter_required"])
            if e.get("scope", "all") not in ("all", "mod"):
                fail(where, "scope is \"all\" (every mod that subscribed) or \"mod\" (one mod's own)")
            member_name(where, e["name"])
            if e["name"] in seen:
                fail(where, "'%s' is already a member of %s" % (e["name"], ns))
            seen.add(e["name"])
            if ns == ROOT_NS:
                fail(where, "events belong to a namespace, not to the module longshot")
            check_since(where, e["since"], version)
            if e["permission"] != "none" and e["permission"] not in perms:
                fail(where, "unknown permission '%s'" % e["permission"])
            if e["phase"] not in phases:
                fail(where, "unknown phase '%s'" % e["phase"])
            if e["payload"] not in records or records[e["payload"]].get("options"):
                fail(where, "the payload must be a record of types.toml")
            if not isinstance(e["order"], int) or e["order"] < 0:
                fail(where, "order is a whole number from 0")
            if SUBSCRIBE_OPTIONS not in records or not records[SUBSCRIBE_OPTIONS].get("options"):
                fail(where, "an event's on() takes the options record %s: declare it in types.toml" % SUBSCRIBE_OPTIONS)
            # a filtered event: on(listener, filter?) takes an options record whose fields each name a field of the
            # payload, of the same type; a listener gets only the payloads equal to every field it gave
            filt = e.get("filter")
            fmap = []
            if filt is not None:
                if filt not in records or not records[filt].get("options") or not records[filt]["fields"]:
                    fail(where, "filter names an options record of types.toml with fields")
                pfields = {x["name"]: x for x in records[e["payload"]]["fields"]}
                for x in records[filt]["fields"]:
                    xt = base_type(parse_type(where, x["type"], records, enums, units))
                    pf = pfields.get(x["name"])
                    pt = parse_type(where, pf["type"], records, enums, units) if pf else None
                    if pt is not None and pt["kind"] == "optional":   # (a payload without it never matches)
                        pt = pt["of"]
                    pt = base_type(pt) if pt is not None else None
                    if xt["kind"] not in ("bool", "int", "string", "enum") or pt is None or pt != xt:
                        fail(where, "filter %s's field %s is a bool, an int, a string or an enum that the payload %s has "
                             "too, of the same type (or T?)" % (filt, x["name"], e["payload"]))
                    fmap.append(x["name"])
            # (filter_required: on() needs the filter, with at least one field given: an event that tells only what a
            #  listener names, so the game watches nothing nobody asked for: game.flagChanged)
            required = e.get("filter_required", False)
            if not isinstance(required, bool) or (required and filt is None):
                fail(where, "filter_required is true or false, and true only with a filter")
            path = ns + "." + e["name"]
            out["events"].append({"name": e["name"], "path": path, "since": e["since"],
                                  "permission": e["permission"], "phase": e["phase"],
                                  "thread": phases[e["phase"]]["thread"], "order": e["order"],
                                  "payload": e["payload"], "doc": text(where, e["doc"]), "feature": path,
                                  "scope": e.get("scope", "all"), "handle": None,
                                  "filter": filt, "filter_fields": fmap, "filter_required": required})

        # filters (spec 8.2): `name(filter, options?)` subscribes a function that changes a draft of a record at the
        # phase, chained in load order; an exclusive one takes the filter's claim and runs last
        for i, x in enumerate(d.get("filter", [])):
            where = "%s [[filter]] #%d" % (fname, i + 1)
            keys(where, x, ["name", "since", "permission", "phase", "order", "draft", "doc"], ["readonly", "claim"])
            member_name(where, x["name"])
            if x["name"] in seen:
                fail(where, "'%s' is already a member of %s" % (x["name"], ns))
            seen.add(x["name"])
            if ns == ROOT_NS:
                fail(where, "filters belong to a namespace, not to the module longshot")
            check_since(where, x["since"], version)
            if x["permission"] not in perms:
                fail(where, "a filter changes the game: it needs a permission of api.toml")
            if x["phase"] not in phases:
                fail(where, "unknown phase '%s'" % x["phase"])
            if x["draft"] not in records or records[x["draft"]].get("options"):
                fail(where, "the draft must be a record of types.toml")
            fields = [f["name"] for f in records[x["draft"]]["fields"]]
            if len(fields) > 32:
                fail(where, "a draft has at most 32 fields")
            for r in x.get("readonly", []):
                if r not in fields:
                    fail(where, "readonly '%s' is not a field of %s" % (r, x["draft"]))
            if not isinstance(x["order"], int) or x["order"] < 0:
                fail(where, "order is a whole number from 0")
            claim = x.get("claim")
            if claim is not None and not re.fullmatch(r"[a-z0-9][a-z0-9._:/-]{0,127}", claim):
                fail(where, "claim '%s' is not a claim's name (as a manifest's claims)" % claim)
            if FILTER_OPTIONS not in records or not records[FILTER_OPTIONS].get("options") \
                    or [f["name"] for f in records[FILTER_OPTIONS]["fields"]] != ["exclusive"]:
                fail(where, "a filter takes the options record %s with its one field `exclusive`: declare it in types.toml"
                     % FILTER_OPTIONS)
            path = ns + "." + x["name"]
            out["filters"].append({"name": x["name"], "path": path, "since": x["since"], "permission": x["permission"],
                                   "phase": x["phase"], "thread": phases[x["phase"]]["thread"], "order": x["order"],
                                   "draft": x["draft"], "readonly": list(x.get("readonly", [])), "claim": claim,
                                   "doc": text(where, x["doc"]), "feature": path})
        s["namespaces"].append(out)
    for h in s["handles"]:
        if h["release"] is not None and not h["own_release"] and not h["dispose"]:
            fail("types.toml [[handle]] %s" % h["name"], "release '%s' names none of its methods (its own, or a "
                 "namespace's function with method = true that takes only it)" % h["release"])
    for it in s["interfaces"]:
        if not it["bindings"]:
            fail("interface " + it["name"], "no namespace implements it; declare it with its first user")
    unused = set(raw) - files_used
    if unused:
        fail("modapi/schema", "file(s) not in api.toml's namespaces: %s" % ", ".join(sorted(unused)))

    # each module that is not reserved holds exactly one namespace at its top: the module's object
    for m in s["modules"]:
        tops = [n for n in s["namespaces"] if n["module"] == m["name"] and n["parent"] is None]
        if m["reserved"] or m["js"]:
            m["ns"] = None
            continue
        if len(tops) != 1:
            fail("module " + m["name"], "holds %d namespaces at its top; it needs exactly one" % len(tops))
        m["ns"] = tops[0]["name"]

    # one event order per phase
    for ph in s["phases"]:
        orders = [e["order"] for n in s["namespaces"] for e in n["events"] if e["phase"] == ph["name"]] \
            + [e["order"] for h in s["handles"] for e in h["events"] if e["phase"] == ph["name"]]
        if len(orders) != len(set(orders)):
            fail("phase " + ph["name"], "two events share an order")
        orders = [x["order"] for n in s["namespaces"] for x in n["filters"] if x["phase"] == ph["name"]]
        if len(orders) != len(set(orders)):
            fail("phase " + ph["name"], "two filters share an order")

    # features: every namespace below longshot's own, every function and event in them, and the fields' own, which are
    # named by the path of the function returning their record and the field's name ("player.state.life")
    features = {}
    for n in s["namespaces"]:
        if n["name"] != ROOT_NS:
            features[n["name"]] = "namespace"
        for f in n["functions"]:
            if f["feature"]:
                features[f["feature"]] = "function"
        for e in n["events"]:
            features[e["feature"]] = "event"
        for x in n["filters"]:
            features[x["feature"]] = "filter"
    for m in s["modules"]:   # (a module the host ships as JavaScript names its own: "net", "net.connect")
        for f in m["features"]:
            if f in features:
                fail("api.toml [[module]] " + m["name"], "feature '%s' is already a %s" % (f, features[f]))
            features[f] = "module" if "." not in f else "function"
    returning = {}
    for n in s["namespaces"]:
        for f in n["functions"]:
            rec = record_of(f["returns"]["type"]) if f["returns"] else None
            if rec and f["feature"]:
                returning.setdefault(rec, []).append(f["path"])
    for name, rec, field, where in field_features:
        if name not in [p + "." + field for p in returning.get(rec, [])]:
            fail(where, "feature '%s' is not the path of a function returning %s, then '.%s' (%s)"
                 % (name, rec, field, ", ".join(p + "." + field for p in returning.get(rec, [])) or "no function does"))
        if features.get(name, "field") != "field":
            fail(where, "feature '%s' is already a %s" % (name, features[name]))
        features[name] = "field"
    s["features"] = [{"name": k, "kind": v} for k, v in sorted(features.items())]

    s["writes"] = load_writes(raw.get(WRITES_NS + ".toml", {}) if WRITES_NS in ns_names else {}, s, version)

    check_c_names(s)

    used = {f["permission"] for n in s["namespaces"] for f in n["functions"] + n["events"] + n["filters"]} \
        | {f["permission"] for h in s["handles"] for f in h["functions"] + h["events"]}
    for m in s["modules"]:
        for p in m["permissions"]:
            if p not in {q["name"] for q in s["permissions"]}:
                fail("api.toml [[module]] " + m["name"], "permission '%s' is not declared" % p)
            used.add(p)
    for p in s["permissions"]:
        if p["name"] not in used and not p.get("host"):
            fail("permission " + p["name"], "nothing in the schema needs it; declare it with its first user (or say "
                 "which host code checks it: host)")
        if p["name"] in used and p.get("host"):
            fail("permission " + p["name"], "host is for a permission no member of the schema needs")
    units_used = set()

    def walk(t):
        if t["kind"] == "unit":
            units_used.add(t["name"])
        elif t["kind"] in ("optional", "list"):
            walk(t["of"])
    for r in s["records"]:
        for f in r["fields"]:
            walk(f["type"])
    for f in [f for n in s["namespaces"] for f in n["functions"]] + [f for h in s["handles"] for f in h["functions"]]:
        for p in f["params"]:
            walk(p["type"])
        if f["returns"]:
            walk(f["returns"]["type"])
    for u in s["units"]:
        if u["name"] not in units_used:
            fail("unit " + u["name"], "nothing in the schema uses it; declare it with its first user")
    return s


# ---- exports: what each module gives a script ----

def module_exports(s, m):
    """[(export name, kind, item)] of a module that is not reserved, in the order the outputs list them"""
    out = []
    if m["js"]:   # (its exports are its source's: modapi/ui/longshot-ui.d.ts declares them)
        return out
    if m["name"] == ROOT_MODULE:
        out += [(e["name"], "error", e) for e in s["errors"]]
    for n in s["namespaces"]:
        if n["module"] != m["name"]:
            continue
        if n["name"] == m["ns"]:
            out += [(c["name"], "constant", c) for c in n["constants"]]
            out += [(f["name"], "function", f) for f in n["functions"]]
            out += [(e["name"], "event", e) for e in n["events"]]
            out += [(x["name"], "filter", x) for x in n["filters"]]
        elif n["parent"] == m["ns"]:
            out.append((n["member"], "namespace", n))
    return out


# ---- the write rules (game.flags.toml's [[writable]], [[deny]] and [[range]]) ----

# The namespace whose file holds them, and the tables. Their one copy: the host's C, the fake game and the reference
# are made from them, so a flag refused in the game is refused in the fake game and listed in the docs.
WRITES_NS = "game.flags"
WRITE_TABLES = ("writable", "deny", "range")
# The flag kinds a write can name (host/game/flags.h's Bool and Int containers), and the most any range can span: a
# 32-bit signed value, which is what both containers hold
FLAG_KINDS = ("bool", "int")
INT32 = (-(1 << 31), (1 << 31) - 1)
# The record whose fields a range names (`field`, `maxField`), and the function that writes them: its one parameter is an
# options record whose fields are exactly the ranges' fields (player.set({ life, rupees }))
WRITES_RECORD = "PlayerState"
WRITES_SETTER = "player.set"


def load_writes(d, s, version):
    """The write rules, checked: kinds known and unique, a deny list of distinct flags, ranges inside their 32 bits,
    on flags not denied, naming PlayerState's int fields, and player.set's record holding exactly the ranges' fields."""
    out = {"writable": [], "deny": [], "ranges": []}

    def whole(where, v):
        if not isinstance(v, int) or isinstance(v, bool) or not INT32[0] <= v <= INT32[1]:
            fail(where, "expected a whole number within 32 bits (%d to %d)" % INT32)
        return v

    kinds = set()
    for i, w in enumerate(d.get("writable", [])):
        where = "%s.toml [[writable]] #%d" % (WRITES_NS, i + 1)
        keys(where, w, ["kind", "since", "min", "max", "doc"])
        if w["kind"] not in FLAG_KINDS or w["kind"] in kinds:
            fail(where, "kind must be one of %s, each once" % ", ".join(FLAG_KINDS))
        kinds.add(w["kind"])
        check_since(where, w["since"], version)
        lo, hi = whole(where + ".min", w["min"]), whole(where + ".max", w["max"])
        if lo > hi:
            fail(where, "min is above max")
        out["writable"].append({"kind": w["kind"], "since": w["since"], "min": lo, "max": hi,
                                "doc": text(where + ".doc", w["doc"])})
    denied = set()
    for i, e in enumerate(d.get("deny", [])):
        where = "%s.toml [[deny]] #%d" % (WRITES_NS, i + 1)
        keys(where, e, ["flag", "since", "doc"])
        flag = text(where + ".flag", e["flag"])
        if flag in denied or not flag.isascii() or any(c.isspace() for c in flag):
            fail(where, "'%s' is listed twice, or is not one ASCII word" % flag)
        denied.add(flag)
        check_since(where, e["since"], version)
        out["deny"].append({"flag": flag, "since": e["since"], "doc": text(where + ".doc", e["doc"])})
    record = next((r for r in s["records"] if r["name"] == WRITES_RECORD), None)
    int_fields = {f["name"] for f in record["fields"] if base_type(f["type"])["kind"] == "int"} if record else set()
    seen = set()
    for i, r in enumerate(d.get("range", [])):
        where = "%s.toml [[range]] #%d" % (WRITES_NS, i + 1)
        keys(where, r, ["flag", "since", "min", "max", "doc"], ["field", "maxFlag", "maxField"])
        flag = text(where + ".flag", r["flag"])
        if flag in seen or flag in denied:
            fail(where, "'%s' has a range twice, or is denied (a denied flag needs no range)" % flag)
        seen.add(flag)
        check_since(where, r["since"], version)
        lo, hi = whole(where + ".min", r["min"]), whole(where + ".max", r["max"])
        if lo > hi:
            fail(where, "min is above max")
        if ("maxFlag" in r) != ("maxField" in r):
            fail(where, "maxFlag and maxField go together (the flag, and the %s field it is)" % WRITES_RECORD)
        for k in ("field", "maxField"):
            if k in r and r[k] not in int_fields:
                fail(where, "%s '%s' is not an int field of %s" % (k, r[k], WRITES_RECORD))
        out["ranges"].append({"flag": flag, "field": r.get("field"), "since": r["since"], "min": lo, "max": hi,
                              "maxFlag": r.get("maxFlag"), "maxField": r.get("maxField"),
                              "doc": text(where + ".doc", r["doc"])})
    # player.set's record: one field for each range's field, and no other (each an int, or a unit of one)
    fields = {r["field"] for r in out["ranges"] if r["field"]}
    setter = next((f for n in s["namespaces"] for f in n["functions"] if f["path"] == WRITES_SETTER), None)
    if fields and setter is None:
        fail("%s.toml [[range]]" % WRITES_NS, "a range names a field, and there is no %s to write it" % WRITES_SETTER)
    if setter is not None:
        if [p["record"] is not None for p in setter["params"]] != [True] or not setter["returns"] \
                or setter["returns"]["type"]["kind"] != "bool":
            fail(WRITES_SETTER, "takes one options record (the changes) and returns a bool (false: not now)")
        rec = next(r for r in s["records"] if r["name"] == setter["params"][0]["record"])
        have = {f["name"] for f in rec["fields"]}
        if have != fields:
            fail(WRITES_SETTER, "its record %s has the fields %s; the ranges' fields are %s"
                 % (rec["name"], ", ".join(sorted(have)), ", ".join(sorted(fields))))
        for f in rec["fields"]:
            if base_type(f["type"])["kind"] != "int":
                fail(WRITES_SETTER, "%s.%s is an int (or a unit of one), as its flag is" % (rec["name"], f["name"]))
    return out
# ---- C ----

C_BUILTIN_TYPES = set("""str bytes handle value value_kind status context thread phase phase_info permission callback promise
    permission_info risk feature type_kind enum_desc field_desc record_desc scratch result ctx thunk function
    function_id event_id event_info constant const_thunk module namespace json bool_list int_list number_list
    str_list flag_kind flag_kind_info flag_range handle_type handle_type_info filter_id filter_info""".split())
C_SCRATCH = {"b", "i", "n", "s", "h"}


def check_c_names(s):
    """Two schema names that become one C name (fooBar and foo_bar, a type named like a built-in) are refused."""
    def unique(items, what):
        seen = {}
        for c_name, where in items:
            if c_name in seen:
                fail(where, "its C name '%s' clashes with %s" % (c_name, seen[c_name]))
            seen[c_name] = where
    types = [(c_ident(x["name"]), "type " + x["name"]) for x in s["enums"] + s["records"] + s["interfaces"]
             + s["handles"]] \
        + [(c_ident(x["name"]) + "_binding", "interface %s's bindings" % x["name"]) for x in s["interfaces"]] \
        + [(c_ident(x["name"]) + "_list", "list of %s" % x["name"]) for x in s["records"]]
    unique([(c_upper(h["name"]), "handle " + h["name"]) for h in s["handles"]], "handles")
    for c_name, where in types:
        if c_name in C_BUILTIN_TYPES or c_name in C_SCRATCH:
            fail(where, "its C name lsapi_%s is taken by the bindings" % c_name)
    unique(types, "types")
    unique([(c_ident(f["path"]), "function " + f["path"]) for n in s["namespaces"] for f in n["functions"]]
           + [(c_ident(it["name"]) + "_" + c_ident(f["name"]), "interface function %s.%s" % (it["name"], f["name"]))
              for it in s["interfaces"] for f in it["functions"]]
           + [(c_ident(f["path"]), "method " + f["path"]) for h in s["handles"] for f in h["functions"]], "functions")
    unique([(c_upper(e["path"]), "event " + e["path"]) for n in s["namespaces"] for e in n["events"]]
           + [(c_upper(e["path"]), "event " + e["path"]) for h in s["handles"] for e in h["events"]], "events")
    unique([(c_upper(x["path"]), "filter " + x["path"]) for n in s["namespaces"] for x in n["filters"]], "filters")
    unique([(c_upper(f["name"]), "feature " + f["name"]) for f in s["features"]], "features")
    unique([(c_perm(p["name"]), "permission " + p["name"]) for p in s["permissions"]], "permissions")
    unique([(c_upper(e["name"]), "error " + e["name"]) for e in s["errors"]], "errors")
    unique([(c_upper(m["name"]), "module " + m["name"]) for m in s["modules"]], "modules")
    for e in s["enums"]:
        unique([(c_upper(v["name"]), "enum %s value %s" % (e["name"], v["name"])) for v in e["values"]], e["name"])
    for r in s["records"]:
        members = []
        for f in r["fields"]:
            members.append((c_ident(f["name"]), "record %s field %s" % (r["name"], f["name"])))
            if f["type"]["kind"] == "optional":
                members.append(("has_" + c_ident(f["name"]), "record %s field %s's has_" % (r["name"], f["name"])))
        unique(members, r["name"])
    unique([(c_upper(c["path"]), "constant " + c["path"]) for n in s["namespaces"] for c in n["constants"]],
           "constants")


def c_ident(path_or_name):
    return re.sub(r"[^A-Za-z0-9]", "_", snake(path_or_name))


def c_upper(name):
    return c_ident(name).upper()


def c_str(s):
    out = s.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\r", "\\r") \
        .replace("\t", "\\t").replace("??", "?\\?")
    return '"' + "".join(c if ord(c) >= 0x20 else "\\%03o" % ord(c) for c in out) + '"'


def c_comment(doc, indent=""):
    words = " ".join(doc.split()).replace("*/", "* /")
    lines, line = [], ""
    for w in words.split(" "):
        if line and len(line) + 1 + len(w) > 112 - len(indent):
            lines.append(line)
            line = w
        else:
            line = (line + " " + w) if line else w
    lines.append(line)
    if len(lines) == 1:
        return "%s/* %s */\n" % (indent, lines[0])
    return "%s/* %s\n%s */\n" % (indent, ("\n" + indent + "   ").join(lines), indent)


def c_type(t):
    t = base_type(t)
    k = t["kind"]
    return {"bool": "bool", "int": "int64_t", "number": "double", "string": "lsapi_str", "bytes": "lsapi_bytes",
            "value": "lsapi_value", "feature": "lsapi_feature", CALLBACK: "lsapi_callback",
            "handle": "lsapi_handle"}.get(k) \
        or ("lsapi_" + c_ident(t["name"]) if k in ("record", "enum") else None)


def c_perm(p):
    # ("net:<origin>" is LSAPI_PERM_NET_ORIGIN, "net:*" LSAPI_PERM_NET_ANY)
    return "LSAPI_PERM_" + (c_upper(p.replace(":*", ".any").replace(":<", ".").replace(">", "")) if p != "none" else "NONE")


def c_result_type(t):
    """The C type a service writes a result of type t into"""
    if t["kind"] == "value":
        return "lsapi_json"
    if t["kind"] == "list":
        return "lsapi_%s_list" % list_item_c(t["of"])
    return c_type(t)


def list_item_c(t):
    """What lsapi_<x>_list a list of t is: a scalar's (bool, int, number, str) or a record's (its C name)"""
    return c_ident(t["name"]) if t["kind"] == "record" else LIST_ITEMS[t["kind"]]


# The scanner of a structured value's JSON text (longshot_api.h's lsapi_json_scan), in the header's implementation
C_JSON = r"""/* ---- structured values: their JSON text, checked (LSAPI_VALUE_DEPTH, LSAPI_VALUE_BYTES) ---- */

static inline size_t lsapi_json_ws(const char *p, size_t n, size_t i)
{
    while (i < n && (p[i] == ' ' || p[i] == '\t' || p[i] == '\n' || p[i] == '\r'))
        i++;
    return i;
}

/* A string at p (its opening quote), with both quotes: its bytes, or 0 */
static inline size_t lsapi_json_string(const char *p, size_t n)
{
    size_t i = 1;
    bool high = false;  /* an escaped high surrogate waits for its low one */
    while (i < n) {
        unsigned char c = (unsigned char)p[i];
        if (c == '"')
            return high ? 0 : i + 1;
        if (c < 0x20)
            return 0;
        if (c == '\\') {
            if (i + 1 >= n)
                return 0;
            c = (unsigned char)p[i + 1];
            if (c == 'u') {
                unsigned u = 0;
                if (i + 6 > n)
                    return 0;
                for (size_t k = 2; k < 6; k++) {
                    const unsigned char h = (unsigned char)p[i + k];
                    const unsigned d = h >= '0' && h <= '9' ? h - 0x30u : h >= 'a' && h <= 'f' ? h - 0x57u
                                     : h >= 'A' && h <= 'F' ? h - 0x37u : 16u;
                    if (d > 15)
                        return 0;
                    u = u * 16 + d;
                }
                if (u >= 0xDC00 && u <= 0xDFFF) {
                    if (!high)
                        return 0;
                    high = false;
                } else {
                    if (high)
                        return 0;
                    high = u >= 0xD800 && u <= 0xDBFF;
                }
                i += 6;
                continue;
            }
            if (high || !(c == '"' || c == '\\' || c == '/' || c == 'b' || c == 'f' || c == 'n' || c == 'r' || c == 't'))
                return 0;
            i += 2;
            continue;
        }
        if (high)
            return 0;
        const size_t m = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!m || i + m > n)
            return 0;
        const lsapi_str one = {p + i, m};
        if (!lsapi_utf8_ok(one))
            return 0;
        i += m;
    }
    return 0;
}

/* A number at p: its bytes, or 0 when it is not JSON's grammar or is beyond a double's range (an infinity) */
static inline size_t lsapi_json_number(const char *p, size_t n)
{
    static const char most[] = "17976931348623157";  /* the largest double's digits, x 10^308 */
    char digits[20];
    size_t i = 0, nd = 0, sig_int = 0, lead_zeros = 0;
    long e = 0;
    bool any = false, neg_e = false;
    if (i < n && p[i] == '-')
        i++;
    if (i >= n || p[i] < '0' || p[i] > '9')
        return 0;
    if (p[i] == '0') {
        i++;
    } else {
        for (; i < n && p[i] >= '0' && p[i] <= '9'; i++, sig_int++)
            if (nd < sizeof digits)
                digits[nd++] = p[i];
        any = true;
    }
    if (i < n && p[i] == '.') {
        i++;
        if (i >= n || p[i] < '0' || p[i] > '9')
            return 0;
        for (; i < n && p[i] >= '0' && p[i] <= '9'; i++) {
            if (!any && p[i] == '0') {
                lead_zeros++;
                continue;
            }
            any = true;
            if (nd < sizeof digits)
                digits[nd++] = p[i];
        }
    }
    if (i < n && (p[i] == 'e' || p[i] == 'E')) {
        i++;
        if (i < n && (p[i] == '+' || p[i] == '-'))
            neg_e = p[i++] == '-';
        if (i >= n || p[i] < '0' || p[i] > '9')
            return 0;
        for (; i < n && p[i] >= '0' && p[i] <= '9'; i++)
            if (e < 100000)
                e = e * 10 + (p[i] - '0');
    }
    if (!any)
        return i;  /* (a zero) */
    /* the power of ten of the first significant digit */
    const long e10 = (sig_int ? (long)sig_int - 1 : -(long)lead_zeros - 1) + (neg_e ? -e : e);
    if (e10 < 308)
        return i;
    if (e10 > 308)
        return 0;
    for (size_t k = 0; k < nd || k < sizeof most - 1; k++) {
        const char a = k < nd ? digits[k] : '0', b = k < sizeof most - 1 ? most[k] : '0';
        if (a != b)
            return a < b ? i : 0;
    }
    return i;
}

size_t lsapi_json_scan(const char *p, size_t n, unsigned max_depth)
{
    unsigned char open[255];  /* '[' or '{', each level open */
    unsigned depth = 0;
    size_t i = 0, k = 0;
    unsigned char c = 0;
    if (max_depth > sizeof open)
        max_depth = sizeof open;
    for (;;) {
        /* a value at i */
        if (i >= n)
            return 0;
        c = (unsigned char)p[i];
        if (c == '{' || c == '[') {
            if (depth >= max_depth)
                return 0;
            open[depth++] = c;
            i = lsapi_json_ws(p, n, i + 1);
            if (i < n && (unsigned char)p[i] == (c == '{' ? '}' : ']')) {
                depth--;
                i++;
            } else if (c == '{') {
                goto key;
            } else {
                continue;
            }
        } else if (c == '"') {
            if (!(k = lsapi_json_string(p + i, n - i)))
                return 0;
            i += k;
        } else if (c == '-' || (c >= '0' && c <= '9')) {
            if (!(k = lsapi_json_number(p + i, n - i)))
                return 0;
            i += k;
        } else {
            static const char *const words[3] = {"true", "false", "null"};
            size_t w = 0;
            for (; w < 3; w++) {
                for (k = 0; words[w][k] && i + k < n && p[i + k] == words[w][k]; k++) {}
                if (!words[w][k])
                    break;
            }
            if (w == 3)
                return 0;
            i += k;
        }
        /* after a value: the end, the next member, or the container's end */
        for (;;) {
            if (!depth)
                return i;
            i = lsapi_json_ws(p, n, i);
            if (i >= n)
                return 0;
            c = (unsigned char)p[i];
            if (c == (open[depth - 1] == '{' ? '}' : ']')) {
                depth--;
                i++;
                continue;
            }
            if (c != ',')
                return 0;
            i = lsapi_json_ws(p, n, i + 1);
            if (open[depth - 1] == '{')
                goto key;
            break;
        }
        continue;
    key:
        if (i >= n || p[i] != '"' || !(k = lsapi_json_string(p + i, n - i)))
            return 0;
        i = lsapi_json_ws(p, n, i + k);
        if (i >= n || p[i] != ':')
            return 0;
        i = lsapi_json_ws(p, n, i + 1);
    }
}

static inline bool lsapi_json_ok(lsapi_json s)
{
    return s.len && s.ptr && s.len <= LSAPI_VALUE_BYTES && lsapi_json_scan(s.ptr, s.len, LSAPI_VALUE_DEPTH) == s.len;
}

static inline bool lsapi_arg_json(const lsapi_value *v, lsapi_json *out)
{
    if (v->kind != LSAPI_V_JSON || !lsapi_json_ok(v->as.s))
        return false;
    *out = v->as.s;
    return true;
}

"""


def emit_header(s):
    o = []
    w = o.append
    version = s["version"]
    major, minor = version.split(".")
    w("/* Generated by modapi/generate.py from the modding API's schema, the .toml files in modapi/schema/\n")
    w("   schema sha256 %s\n" % s["hash"])
    w("   Do not edit: change the schema and run python -I modapi/generate.py (assets/modding/docs/api-schema.md).\n\n")
    w("   The host's half of the modding API, version %s, with no interpreter in it: the value model a runtime adapter\n" % version)
    w("   (QuickJS now, perhaps Lua after 1.0) converts its values to, the tables of modules, namespaces, permissions,\n")
    w("   features, functions, events and constants, the records' layouts, and one generated thunk per function that\n")
    w("   checks the context, the permission, the feature and every argument before it calls the service the host\n")
    w("   implements.\n\n")
    w("   One file in the runtime defines LSAPI_IMPLEMENTATION before including this, for the tables and thunks; every\n")
    w("   other file gets their declarations. The host provides lsapi_host_* and every lsapi_impl_*. */\n")
    w("#ifndef LONGSHOT_MODAPI_LONGSHOT_API_H\n#define LONGSHOT_MODAPI_LONGSHOT_API_H\n\n")
    w("#include <math.h>\n#include <stdbool.h>\n#include <stddef.h>\n#include <stdint.h>\n\n")
    w("#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n")
    w("#define LSAPI_VERSION %s\n#define LSAPI_VERSION_MAJOR %s\n#define LSAPI_VERSION_MINOR %s\n"
      % (c_str(version), major, minor))
    w("#define LSAPI_SCHEMA_SHA256 %s\n\n" % c_str(s["hash"]))

    w("/* ---- the value model (spec 7.1) ---- */\n\n")
    w("/* UTF-8 text, not NUL-terminated. A string the host returns stays valid until the next call on the same\n")
    w("   lsapi_ctx; the adapter copies it into the script's own string at once. */\n")
    w("typedef struct lsapi_str { const char *ptr; size_t len; } lsapi_str;\n")
    w("typedef struct lsapi_bytes { const uint8_t *ptr; size_t len; } lsapi_bytes;\n")
    w("/* A game object or a mod's resource: an id and a generation, never a pointer (spec 9.2); type is its\n"
      "   lsapi_handle_type, which the thunks check an argument's against and set on a result's. */\n")
    w("typedef struct lsapi_handle { uint32_t id; uint32_t generation; uint32_t type; } lsapi_handle;\n")
    w("struct lsapi_record_desc;\n\n")
    w("/* How an adapter reads a record result field by field, or a list result's items, without knowing the function. */\n")
    w("typedef enum lsapi_type_kind {\n    LSAPI_T_BOOL,\n    LSAPI_T_INT,\n    LSAPI_T_NUMBER,\n    LSAPI_T_STRING,\n"
      "    LSAPI_T_ENUM,\n    LSAPI_T_RECORD,\n    LSAPI_T_HANDLE\n} lsapi_type_kind;\n\n")
    w("typedef enum lsapi_value_kind {\n    LSAPI_V_NULL,\n    LSAPI_V_BOOL,\n    LSAPI_V_INT,\n    LSAPI_V_NUMBER,\n"
      "    LSAPI_V_STRING,\n    LSAPI_V_BYTES,\n    LSAPI_V_HANDLE,\n    LSAPI_V_RECORD,\n"
      "    LSAPI_V_TEXT,  /* any other script value, given as the text the runtime prints for it (log's parts) */\n"
      "    LSAPI_V_JSON,  /* a structured value (a `value` parameter or result) as JSON text: lsapi_json */\n"
      "    LSAPI_V_LIST,  /* a list result: count items of one scalar kind, or records of one desc, a C array */\n"
      "    LSAPI_V_FIELDS,  /* a record argument (an options record's): its fields by name, which the thunk checks */\n"
      "    LSAPI_V_CALLBACK /* a function of the script's, kept by the adapter: its id (a callback parameter) */\n"
      "} lsapi_value_kind;\n\n")
    w("/* A function of the mod's the adapter keeps for the host to call later (a timer's), or now (dev.keep's init): an id,\n"
      "   never a pointer. It ends with the mod, or when the script ends the Subscription a function returned for it. */\n")
    w("typedef uint32_t lsapi_callback;\n")
    w("/* An asynchronous call's Promise, as the host settles it (lsapi_host_settle): an id, 0 for none. */\n")
    w("typedef uint64_t lsapi_promise;\n\n")
    w("/* One value crossing between a script and the host. The adapter makes these from its arguments (LSAPI_V_INT\n")
    w("   only for a value its language knows is whole; a whole LSAPI_V_NUMBER is accepted for an int too), and turns\n")
    w("   the result back. A record result points at a C struct and the descriptor that says how to read it. */\n")
    w("typedef struct lsapi_value {\n    lsapi_value_kind kind;\n    union {\n        bool b;\n        int64_t i;\n"
      "        double n;\n        lsapi_str s;  /* LSAPI_V_STRING and LSAPI_V_TEXT */\n        lsapi_bytes bytes;\n"
      "        lsapi_handle handle;\n        struct { const struct lsapi_record_desc *desc; const void *data; } record;\n"
      "        struct { lsapi_type_kind item; const void *items; size_t count; const struct lsapi_record_desc *desc; } list;"
      "  /* LSAPI_V_LIST; desc for LSAPI_T_RECORD items */\n"
      "        struct { const lsapi_str *names; const struct lsapi_value *values; size_t count; } fields;  /* LSAPI_V_FIELDS */\n"
      "        uint32_t callback;  /* LSAPI_V_CALLBACK */\n"
      "    } as;\n} lsapi_value;\n\n")
    w("/* The largest whole number every language holds exactly (an int's range). */\n")
    w("#define LSAPI_INT_MAX 9007199254740991LL\n\n")
    w("/* A list result's items: a C array the service owns, valid until the next call on the same lsapi_ctx. */\n")
    for item, c in (("bool", "bool"), ("int", "int64_t"), ("number", "double"), ("str", "lsapi_str")):
        w("typedef struct lsapi_%s_list { const %s *ptr; size_t len; } lsapi_%s_list;\n" % (item, c, item))
    w("\n")
    if s["value"]:
        w(c_comment("A structured value: %s" % s["value"]["doc"]))
        w("typedef lsapi_str lsapi_json;\n")
        w("#define LSAPI_VALUE_DEPTH %d  /* arrays and objects inside each other, at most */\n" % s["value"]["depth"])
        w("#define LSAPI_VALUE_BYTES %d  /* its JSON text, at most */\n" % s["value"]["bytes"])
        w("/* The bytes of the one well-formed JSON value at p (RFC 8259; no white space before it, none after it counted), or\n"
          "   0: strings UTF-8 with no lone surrogate (escaped or not), numbers finite as doubles, arrays and objects at most\n"
          "   max_depth (up to 255) inside each other. The bindings' check of a structured value, and a reader's of stored ones. */\n")
        w("size_t lsapi_json_scan(const char *p, size_t n, unsigned max_depth);\n\n")

    def enum_block(tname, prefix, names, docs=None, count=True):
        w("typedef enum %s {\n" % tname)
        for i, n in enumerate(names):
            line = "    %s%s%s," % (prefix, n, " = 0" if i == 0 else "")
            if docs and docs[i]:
                line += "  /* %s */" % " ".join(docs[i].split()).replace("*/", "* /")
            w(line + "\n")
        if count:
            w("    %sCOUNT\n" % prefix)
        w("} %s;\n\n" % tname)

    w("/* ---- results: the errors a call can throw (the classes of the module longshot) ---- */\n\n")
    w("typedef enum lsapi_status {\n    LSAPI_OK = 0,\n")
    for e in s["thrown"]:
        w("    LSAPI_E_%s,  /* %s */\n" % (c_upper(e["name"])[:-len("_ERROR")] if c_upper(e["name"]).endswith("_ERROR")
                                         else c_upper(e["name"]), " ".join(e["doc"].split()).replace("*/", "* /")))
    w("    LSAPI_STATUS_COUNT,\n"
      "    LSAPI_THREW  /* not an error class: the script's own exception is pending (a callback the host called threw), and\n"
      "                    the adapter throws it on */\n} lsapi_status;\n\n")
    w("/* The error class's name a script sees (its `name`), by status; \"\" for LSAPI_OK. Every one extends the base. */\n")
    w("extern const char *const lsapi_status_names[LSAPI_STATUS_COUNT];\n")
    w("/* Its fields, in order, \",\" between them (\"list,value\"); \"\" for none. */\n")
    w("extern const char *const lsapi_status_fields[LSAPI_STATUS_COUNT];\n")
    w("#define LSAPI_ERROR_BASE %s\n\n" % c_str(s["error_base"]))

    w("/* ---- modules and namespaces: what a script imports ---- */\n\n")
    enum_block("lsapi_module_id", "LSAPI_MODULE_", [c_upper(m["name"]) for m in s["modules"]],
               [("reserved: " if m["reserved"] else "JavaScript the host ships: " if m["js"] else "") + m["name"]
                for m in s["modules"]])
    w("typedef struct lsapi_module {\n    const char *name;  /* the specifier: \"longshot/game\" */\n"
      "    int ns;  /* its namespace (lsapi_namespaces), whose object is the module's default export; -1 reserved */\n"
      "    bool reserved;  /* a name kept for a later version: importing it is refused with that reason */\n"
      "    bool js;  /* made by JavaScript the host ships (host/modapi/ui_js.h), evaluated at the first import; ns -1 */\n"
      "} lsapi_module;\n")
    w("extern const lsapi_module lsapi_modules[LSAPI_MODULE_COUNT];\n\n")
    nss = s["namespaces"]
    ns_index = {n["name"]: i for i, n in enumerate(nss)}
    w("#define LSAPI_NS_COUNT %d\n" % len(nss))
    w("typedef struct lsapi_namespace {\n    const char *name;  /* \"game.flags\" */\n"
      "    const char *member;  /* its name on its parent's object: \"flags\" */\n"
      "    int parent;  /* lsapi_namespaces index, or -1 for a module's own */\n    lsapi_module_id module;\n"
      "} lsapi_namespace;\n")
    w("extern const lsapi_namespace lsapi_namespaces[LSAPI_NS_COUNT];\n\n")

    w("/* ---- where script runs ---- */\n\n")
    enum_block("lsapi_context", "LSAPI_CONTEXT_", [c_upper(c["name"]) for c in s["contexts"]],
               [c["doc"] for c in s["contexts"]])
    w("#define LSAPI_IN(context) (1u << (context))\n\n")
    enum_block("lsapi_thread", "LSAPI_THREAD_", [c_upper(t["name"]) for t in s["threads"]],
               [t["doc"] for t in s["threads"]])
    enum_block("lsapi_phase", "LSAPI_PHASE_", [c_upper(p["name"]) for p in s["phases"]])
    w("typedef struct lsapi_phase_info { const char *name; lsapi_thread thread; } lsapi_phase_info;\n")
    w("extern const lsapi_phase_info lsapi_phases[LSAPI_PHASE_COUNT];\n\n")

    w("/* ---- permissions (assets/modding/docs/permissions.md) ---- */\n\n")
    enum_block("lsapi_permission", "LSAPI_PERM_", ["NONE"] + [c_perm(p["name"])[len("LSAPI_PERM_"):] for p in s["permissions"]],
               ["needs no grant"] + [p["told"] for p in s["permissions"]])
    enum_block("lsapi_risk", "LSAPI_RISK_", [r.upper() for r in RISKS], count=False)
    w("typedef struct lsapi_permission_info {\n    const char *name;  /* as a manifest writes it */\n"
      "    lsapi_risk risk;\n    const char *told;  /* what the player is told at the grant */\n"
      "    uint16_t since_major, since_minor;\n"
      "    uint8_t system;    /* only Longshot's own system mods may hold it (assets/modding/docs/system-mods.md) */\n"
      "} lsapi_permission_info;\n")
    w("extern const lsapi_permission_info lsapi_permissions[LSAPI_PERM_COUNT];\n")
    w("/* A mod's permissions as bits: LSAPI_PERM_BIT(p) for each lsapi_permission p (bit 0 is none) */\n"
      "typedef uint64_t lsapi_perm_bits;\n"
      "#define LSAPI_PERM_BIT(p) ((lsapi_perm_bits)1 << (p))\n")
    mask = " | ".join("LSAPI_PERM_BIT(%s)" % c_perm(p["name"]) for p in s["permissions"] if p["system"]) or "0u"
    w("/* The permissions only a system mod may hold, as bits. */\n")
    w("#define LSAPI_PERM_SYSTEM_MASK (%s)\n" % mask)
    names = ", ".join(c_str(p["name"]) for p in s["permissions"] if "<" not in p["name"])
    w("/* The names a manifest may ask for, every one of them a permission above (net:<origin> by its pattern instead):\n"
      "   host/mod_manifest.c takes these and no other, so a mod never asks for one the player is not told of. A list\n"
      "   for an initializer, no storage of its own. */\n")
    w("#define LSAPI_PERMISSION_NAMES %s\n\n" % names)

    w("/* ---- features: what has() and a manifest's requires name ---- */\n\n")
    enum_block("lsapi_feature", "LSAPI_FEATURE_", ["NONE"] + [c_upper(f["name"]) for f in s["features"]],
               ["always there"] + [f["kind"] for f in s["features"]])
    w("/* Names by lsapi_feature, sorted after the first (\"\"), for lsapi_feature_find. */\n")
    w("extern const char *const lsapi_feature_names[LSAPI_FEATURE_COUNT];\n")
    w("/* The feature of that name, or LSAPI_FEATURE_NONE when there is none. */\n")
    w("lsapi_feature lsapi_feature_find(lsapi_str name);\n\n")

    w("/* ---- handles (types.toml [[handle]]): each a kind of lsapi_handle (its type), an object of the script's whose\n"
      "   members are its own methods (lsapi_functions rows whose ns is -1 and handle its type; a thunk takes the handle as\n"
      "   its first argument, LSAPI_V_HANDLE) and events, and the namespace's functions that take it first (method). One\n"
      "   with a `release` method is the mod's resource: release ends it (also its [Symbol.dispose]), and its other\n"
      "   members then answer LSAPI_E_STALE_HANDLE. One without is a game object's: what the game no longer has answers\n"
      "   null or false (assets/modding/docs/api-schema.md#handles) ---- */\n\n")
    enum_block("lsapi_handle_type", "LSAPI_HANDLE_", [c_upper(h["name"]) for h in s["handles"]],
               [" ".join(h["doc"].split())[:100] for h in s["handles"]])
    w("typedef struct lsapi_handle_type_info {\n    const char *name;  /* \"%s\" */\n"
      "    int release;  /* lsapi_functions: the method that ends it; -1 for a game object's */\n} lsapi_handle_type_info;\n"
      % (s["handles"][0]["name"] if s["handles"] else "Actor"))
    w("extern const lsapi_handle_type_info lsapi_handle_types[LSAPI_HANDLE_COUNT + 1];\n\n")
    w("/* ---- types (modapi/schema/types.toml); a unit is its number type here ---- */\n\n")
    def returned_list(f):   # (a list result, `list<T>` or `list<T>?`: the list type either way)
        t = f["returns"]["type"] if f["returns"] else None
        t = t["of"] if t and t["kind"] == "optional" else t
        return t if t and t["kind"] == "list" else None
    listed_records = {returned_list(f)["of"]["name"] for n in nss for f in n["functions"]
                      if returned_list(f) and returned_list(f)["of"]["kind"] == "record"}
    for e in s["enums"]:
        w(c_comment(e["doc"] + " Since " + e["since"] + "."))
        enum_block("lsapi_" + c_ident(e["name"]), "LSAPI_%s_" % c_upper(e["name"]),
                   [c_upper(v["name"]) for v in e["values"]], [v["doc"] for v in e["values"]])
        w("extern const char *const lsapi_%s_names[LSAPI_%s_COUNT];\n\n" % (c_ident(e["name"]), c_upper(e["name"])))
    for r in s["records"]:
        if r["options"] and not r["fields"]:
            w(c_comment("%s (an options record: what a script passes is checked by the adapter; no field yet). Since %s."
                        % (r["name"], r["since"])))
            continue
        if r["options"]:   # (an argument: each field may be left out, has_<field> says whether it was given)
            w(c_comment(r["doc"] + " An options record: a field left out has has_<field> false. Since " + r["since"] + "."))
            w("typedef struct lsapi_%s {\n" % c_ident(r["name"]))
            for f in r["fields"]:
                t = f["type"]
                unit = " (%s)" % t["name"] if t["kind"] == "unit" else ""
                w("    bool has_%s;\n    %s %s;  /* %s%s */\n" % (c_ident(f["name"]), c_type(t), c_ident(f["name"]),
                                                            " ".join(f["doc"].split()).replace("*/", "* /"), unit))
            w("} lsapi_%s;\n\n" % c_ident(r["name"]))
            continue
        w(c_comment(r["doc"] + " Since " + r["since"] + "."))
        w("typedef struct lsapi_%s {\n" % c_ident(r["name"]))
        for f in r["fields"]:
            t = f["type"]
            if t["kind"] == "optional":
                w("    bool has_%s;\n" % c_ident(f["name"]))
                t = t["of"]
            unit = " (%s)" % t["name"] if t["kind"] == "unit" else ""
            w("    %s %s;  /* %s%s */\n" % (c_type(t), c_ident(f["name"]),
                                         " ".join(f["doc"].split()).replace("*/", "* /"), unit))
        w("} lsapi_%s;\n" % c_ident(r["name"]))
        if r["name"] in listed_records:
            w("/* A list of %s, as a result: a C array the service owns, valid until the next call on the same ctx. */\n"
              % r["name"])
            w("typedef struct lsapi_%s_list { const lsapi_%s *ptr; size_t len; } lsapi_%s_list;\n"
              % ((c_ident(r["name"]),) * 3))
        w("\n")
    records = [r for r in s["records"] if not r["options"]]

    w("typedef struct lsapi_enum_desc { const char *name; const char *const *values; size_t count; } lsapi_enum_desc;\n")
    w("typedef struct lsapi_field_desc {\n    const char *name;\n    lsapi_type_kind kind;\n"
      "    const lsapi_enum_desc *enum_desc;  /* LSAPI_T_ENUM; the C field is that enum */\n"
      "    const struct lsapi_record_desc *record_desc;  /* LSAPI_T_RECORD */\n    size_t offset;\n"
      "    size_t has_offset;  /* an optional field's bool, or LSAPI_NO_HAS */\n"
      "    lsapi_feature feature;  /* a build without it reads the field as null, never its zero */\n"
      "    int handle_type;  /* LSAPI_T_HANDLE: its lsapi_handle_type; -1 otherwise */\n} lsapi_field_desc;\n")
    w("#define LSAPI_NO_HAS ((size_t)-1)\n")
    w("typedef struct lsapi_record_desc {\n    const char *name;\n    size_t size;\n"
      "    const lsapi_field_desc *fields;\n    size_t field_count;\n} lsapi_record_desc;\n\n")
    for e in s["enums"]:
        w("extern const lsapi_enum_desc lsapi_%s_desc;\n" % c_ident(e["name"]))
    for r in records:
        w("extern const lsapi_record_desc lsapi_%s_desc;\n" % c_ident(r["name"]))
    w("\n")

    # scratch: storage for every kind of result
    w("/* Room for any function's (or constant's) result; the adapter keeps one per call, and a record result points\n"
      "   into it. */\n")
    w("typedef union lsapi_scratch {\n    bool b;\n    int64_t i;\n    double n;\n    lsapi_str s;  /* a string, or a JSON value's text */\n"
      "    lsapi_handle h;\n    lsapi_bytes bytes;  /* a bytes result: the service's own storage, valid until its next call */\n")
    for item in ("bool", "int", "number", "str"):
        w("    lsapi_%s_list %s_list;\n" % (item, item))
    for name in sorted(listed_records):
        w("    lsapi_%s_list %s_list;\n" % (c_ident(name), c_ident(name)))
    for e in s["enums"]:
        w("    lsapi_%s %s;\n" % (c_ident(e["name"]), c_ident(e["name"])))
    for r in records:
        w("    lsapi_%s %s;\n" % (c_ident(r["name"]), c_ident(r["name"])))
    w("} lsapi_scratch;\n\n")

    w("/* What a call gives back to the adapter: the value, and for an error what the error carries. */\n")
    w("typedef struct lsapi_result {\n    lsapi_value value;\n"
      "    int arg;  /* ArgumentError: which argument, from 0; -1 otherwise */\n"
      "    const char *why;  /* ArgumentError: what is wrong with it, when the thunk knows more than its type; or NULL */\n"
      "    lsapi_permission permission;  /* PermissionError: the one missing */\n"
      "    lsapi_feature feature;  /* NotAvailableError: the one missing */\n"
      "    const char *list;  /* UnknownNameError: the name list (\"flags\"); the name is argument name_arg */\n"
      "    int name_arg;\n} lsapi_result;\n\n")

    w("/* ---- what the host provides ---- */\n\n")
    w("/* One mod's runtime (or one of its workers), as the host knows it. Opaque here. */\n")
    w("typedef struct lsapi_ctx lsapi_ctx;\n\n")
    w("/* Where this ctx's script runs. */\nlsapi_context lsapi_host_context(const lsapi_ctx *ctx);\n")
    w("/* Whether the player granted this mod the permission. */\n"
      "bool lsapi_host_granted(const lsapi_ctx *ctx, lsapi_permission permission);\n")
    w("/* Whether this game build has the feature (its hook site resolved, its service exists). A member's feature is\n   false whenever its namespace's is. */\n"
      "bool lsapi_host_feature(lsapi_feature feature);\n")
    w("/* Calls every subscriber of the event at its phase, in mod order. Never from a worker thread. */\n")
    w("struct lsapi_event_info;\nvoid lsapi_host_fire(int event, const void *payload);\n")
    w("/* The same for one mod's own subscribers only (an event of scope \"mod\"). */\n")
    w("void lsapi_host_fire_to(lsapi_ctx *ctx, int event, const void *payload);\n")
    w("/* The same for a handle's event: only the subscribers of that one handle (of the mod that holds it). */\n")
    w("void lsapi_host_fire_handle(int event, lsapi_handle handle, const void *payload);\n")
    w("/* Runs every filter of a filter hook on the draft at its phase, in mod order (an exclusive one last); false when\n"
      "   one cancelled it. Never from a worker thread. */\n")
    w("bool lsapi_host_filter(int filter, void *draft);\n")
    w("/* A callback argument of the running call, called now with no argument, inside the call (dev.keep's init): LSAPI_OK\n"
      "   with its result as JSON text in *result (valid until the next call on ctx; a result that is not a structured value is\n"
      "   LSAPI_E_ARGUMENT, with a message), or LSAPI_THREW when it threw: the service returns that on, and the script gets\n"
      "   its own exception. */\n")
    w("lsapi_status lsapi_host_callback_call(lsapi_ctx *ctx, lsapi_callback cb, lsapi_str *result);\n")
    w("/* The Promise of the call being made (an async function's thunk asks for it before the service runs): the adapter\n"
      "   hands it to the script when the service returns LSAPI_OK, and drops it otherwise. 0 when none can be made. */\n")
    w("lsapi_promise lsapi_host_promise(lsapi_ctx *ctx);\n")
    w("/* Settles a Promise, once: LSAPI_OK with its value (copied now), or an error status with its message. Any thread; the\n"
      "   script sees it at the next acquire phase, its continuations under that callback's budget. A promise whose mod is\n"
      "   gone, or settled already, is left alone. The typed lsapi_resolve_<function> below are the way to resolve one. */\n")
    w("void lsapi_host_settle(lsapi_promise promise, int status, const struct lsapi_value *value, const char *message);\n\n")

    # functions
    fns = [f for n in nss for f in n["functions"]] + [f for h in s["handles"] for f in h["functions"]]
    pairs = [(n, f) for n in nss for f in n["functions"]] + [(None, f) for h in s["handles"] for f in h["functions"]]
    w("/* ---- functions ----\n   The services: lsapi_impl_* is what the host writes for each function. It is only called once the generated\n"
      "   thunk (lsapi_call_*) has checked where it runs, the permission, the feature and the arguments. A string\n"
      "   argument is only valid during the call. A function that returns T? sets *present. */\n\n")
    w("typedef enum lsapi_function_id {\n")
    for i, f in enumerate(fns):
        w("    LSAPI_FN_%s%s,\n" % (c_upper(f["path"]), " = 0" if i == 0 else ""))
    w("    LSAPI_FN_COUNT\n} lsapi_function_id;\n\n")
    def impl_args(f, first):
        args = ["lsapi_ctx *ctx"] + first
        for p in f["params"]:
            if p["variadic"]:
                args.append("const %s *%s, size_t %s_count" % (c_type(p["type"]), c_ident(p["name"]),
                                                                c_ident(p["name"])))
            elif p["structured"]:
                args.append("lsapi_json %s" % c_ident(p["name"]))
            elif p["record"]:
                args.append("const lsapi_%s *%s" % (c_ident(p["record"]), c_ident(p["name"])))
            else:
                args.append("%s %s" % (c_type(p["type"]), c_ident(p["name"])))
        if f["async"]:   # (no result now: the service settles the call's Promise later, lsapi_resolve_<function>)
            args.append("lsapi_promise promise")
        elif f["returns"] and not f["subscribes"]:   # (a subscription is the adapter's: of the callback argument)
            t = f["returns"]["type"]
            if t["kind"] == "optional":
                args.append("bool *present")
                t = t["of"]
            args.append("%s *out" % c_result_type(t))
        return ", ".join(args)

    for n in nss:
        for f in n["functions"]:
            if f["interface"]:
                continue
            w(c_comment("%s %s: %s Permission: %s. Since %s." % (n["module"], f["path"], " ".join(f["doc"].split()),
                                                                 f["permission"], f["since"])))
            w("lsapi_status lsapi_impl_%s(%s);\n" % (c_ident(f["path"]), impl_args(f, [])))
    for h in s["handles"]:
        for f in h["functions"]:
            w(c_comment("%s.%s (a method of the handle %s): %s Permission: %s. Since %s." % (
                h["name"], f["name"], h["name"], " ".join(f["doc"].split()), f["permission"], f["since"])))
            w("lsapi_status lsapi_impl_%s(%s);\n" % (c_ident(f["path"]), impl_args(f, ["lsapi_handle self"])))
    for it in s["interfaces"]:
        ii, iu = c_ident(it["name"]), c_upper(it["name"])
        w("\n" + c_comment("The interface %s: %s Its functions are written once, for every namespace that binds it (%s), "
                          "and told which binding was called. Since %s." % (it["name"], " ".join(it["doc"].split()),
                                                                           ", ".join(it["bindings"]), it["since"])))
        enum_block("lsapi_%s_binding" % ii, "LSAPI_%s_" % iu, [c_upper(b) for b in it["bindings"]], it["bindings"])
        w("/* Each binding's namespace (\"%s\"), by lsapi_%s_binding. */\n" % (it["bindings"][0], ii))
        w("extern const char *const lsapi_%s_bindings[LSAPI_%s_COUNT];\n" % (ii, iu))
        for f in it["functions"]:
            w(c_comment("%s.%s: %s Permission: %s." % (it["name"], f["name"], " ".join(f["doc"].split()),
                                                      f["permission"])))
            w("lsapi_status lsapi_impl_%s_%s(%s);\n" % (ii, c_ident(f["name"]),
                                                     impl_args(f, ["lsapi_%s_binding binding" % ii])))
    w("\n")
    w("typedef lsapi_status (*lsapi_thunk)(lsapi_ctx *ctx, const lsapi_value *args, size_t argc, lsapi_result *res,\n"
      "                                    lsapi_scratch *scratch);\n")
    w("typedef struct lsapi_function {\n    const char *path;  /* \"game.flags.get\"; \"has\" for the module longshot's */\n"
      "    int ns;  /* lsapi_namespaces */\n    const char *name;\n"
      "    lsapi_permission permission;\n    unsigned contexts;  /* LSAPI_IN(...) bits */\n"
      "    lsapi_feature feature;\n    uint16_t since_major, since_minor;\n"
      "    bool cache_frame;  /* the result is frozen and the same within a game frame (the adapter keeps it) */\n"
      "    lsapi_thunk call;\n"
      "    uint32_t json_args;  /* bit i: fixed argument i is a structured value, which the adapter gives as LSAPI_V_JSON */\n"
      "    uint32_t record_args;  /* bit i: fixed argument i is a record, which the adapter gives as LSAPI_V_FIELDS */\n"
      "    int callback_arg;  /* the argument that is a callback (the adapter keeps the function: LSAPI_V_CALLBACK), or -1 */\n"
      "    bool subscribes;  /* its result is a Subscription of that callback, made by the adapter; else the callback is let\n"
      "                         go when the call returns */\n"
      "    bool async;  /* it returns a Promise (lsapi_host_promise), which the service settles later */\n"
      "    int handle;  /* a method of this lsapi_handle_type (its handle goes first, before the script's arguments; ns\n"
      "                    is -1); -1 for a namespace's function */\n"
      "    int result_handle;  /* the lsapi_handle_type its result is, or -1 */\n"
      "    int method;  /* a method of this lsapi_handle_type's objects too (its handle the first argument); -1 none */\n"
      "    bool dispose;  /* the method is also that handle's [Symbol.dispose] */\n"
      "} lsapi_function;\n")
    w("extern const lsapi_function lsapi_functions[LSAPI_FN_COUNT];\n\n")
    for f in fns:
        w("lsapi_status lsapi_call_%s(lsapi_ctx *ctx, const lsapi_value *args, size_t argc, lsapi_result *res,\n"
          "    lsapi_scratch *scratch);\n" % c_ident(f["path"]))
    w("\n")

    # events
    evs = sorted([e for n in nss for e in n["events"]] + [e for h in s["handles"] for e in h["events"]],
                 key=lambda e: ([p["name"] for p in s["phases"]].index(e["phase"]), e["order"]))
    w("/* ---- events, in the order they fire within their phase: each an object with on(listener, options) ---- */\n\n")
    w("typedef enum lsapi_event_id {\n")
    for i, e in enumerate(evs):
        w("    LSAPI_EVENT_%s%s,\n" % (c_upper(e["path"]), " = 0" if i == 0 else ""))
    w("    LSAPI_EVENT_COUNT\n} lsapi_event_id;\n\n")
    w("/* A filtered event's filter (its [[event]] filter): an options record a listener gives on() instead of the options,\n"
      "   checked by parse into a struct of size bytes; each of its fields names a payload field of the same type, and a\n"
      "   listener is called only with the payloads equal to every field it gave. */\n")
    w("typedef bool (*lsapi_filter_parse)(const lsapi_value *v, void *out, const char **why);\n")
    w("typedef struct lsapi_filter_field {\n    const char *name;\n"
      "    lsapi_type_kind kind;  /* LSAPI_T_BOOL, _INT, _STRING or _ENUM (an int in C) */\n"
      "    size_t has_offset, offset;  /* in the filter's struct */\n    size_t payload_offset;  /* in the payload's */\n"
      "    size_t payload_has_offset;  /* an optional payload field's bool (absent: never a match), or LSAPI_NO_HAS */\n"
      "} lsapi_filter_field;\n")
    w("typedef struct lsapi_event_info {\n    const char *path;  /* \"game.frame\" */\n    int ns;  /* lsapi_namespaces */\n"
      "    const char *name;\n    lsapi_phase phase;\n    uint16_t order;  /* within the phase */\n"
      "    lsapi_thread thread;\n    lsapi_permission permission;  /* checked when a mod subscribes */\n"
      "    lsapi_feature feature;\n    const lsapi_record_desc *payload;\n    uint16_t since_major, since_minor;\n"
      "    bool to_mod;  /* scope \"mod\": fired for one mod at a time (lsapi_host_fire_to) */\n"
      "    int handle;  /* an event of each handle of this lsapi_handle_type (ns -1), or -1 */\n"
      "    const char *filter;  /* the filter record's name, or NULL: on() takes SubscribeOptions */\n"
      "    lsapi_filter_parse parse_filter;\n    size_t filter_size;\n"
      "    const lsapi_filter_field *filter_fields;\n    size_t filter_count;\n"
      "    bool filter_required;  /* on() needs the filter, a field of it given: it tells only what it is asked */\n"
      "} lsapi_event_info;\n")
    w("extern const lsapi_event_info lsapi_events[LSAPI_EVENT_COUNT];\n\n")
    w("/* What the game services call at the phase; typed, so a payload cannot be the wrong record. */\n")
    for e in evs:
        w(c_comment("%s.on, at %s on the %s thread%s: %s" % (e["path"], e["phase"], e["thread"],
                                                              ", for one mod" if e["scope"] == "mod" else "",
                                                              " ".join(e["doc"].split()))))
        if e["handle"]:
            w("static inline void lsapi_fire_%s(lsapi_handle h, const lsapi_%s *e) { lsapi_host_fire_handle(LSAPI_EVENT_%s, "
              "h, e); }\n" % (c_ident(e["path"]), c_ident(e["payload"]), c_upper(e["path"])))
        elif e["scope"] == "mod":
            w("static inline void lsapi_fire_%s(lsapi_ctx *ctx, const lsapi_%s *e) { lsapi_host_fire_to(ctx, LSAPI_EVENT_%s, e); }\n"
              % (c_ident(e["path"]), c_ident(e["payload"]), c_upper(e["path"])))
        else:
            w("static inline void lsapi_fire_%s(const lsapi_%s *e) { lsapi_host_fire(LSAPI_EVENT_%s, e); }\n"
              % (c_ident(e["path"]), c_ident(e["payload"]), c_upper(e["path"])))
    w("\n")

    # filters
    fls = sorted([x for n in nss for x in n["filters"]],
                 key=lambda x: ([p["name"] for p in s["phases"]].index(x["phase"]), x["order"]))
    w("/* ---- filters (spec 8.2): `name(filter, options?)` subscribes a function that changes a draft at the phase ---- */\n\n")
    w("typedef enum lsapi_filter_id {\n")
    for i, x in enumerate(fls):
        w("    LSAPI_FILTER_%s%s,\n" % (c_upper(x["path"]), " = 0" if i == 0 else ""))
    w("    LSAPI_FILTER_COUNT\n} lsapi_filter_id;\n\n")
    w("typedef struct lsapi_filter_info {\n    const char *path;  /* \"input.pad.intercept\" */\n    int ns;\n"
      "    const char *name;\n    lsapi_phase phase;\n    uint16_t order;\n    lsapi_permission permission;\n"
      "    lsapi_feature feature;\n    const lsapi_record_desc *draft;\n"
      "    uint32_t readonly;  /* bit i: the draft's field i cannot be changed */\n"
      "    const char *claim;  /* the exclusive claim `exclusive: true` takes, or NULL (none may be exclusive) */\n"
      "    uint16_t since_major, since_minor;\n} lsapi_filter_info;\n")
    w("extern const lsapi_filter_info lsapi_filters[LSAPI_FILTER_COUNT + 1];\n\n")
    for x in fls:
        w(c_comment("%s, at %s on the %s thread: %s" % (x["path"], x["phase"], x["thread"], " ".join(x["doc"].split()))))
        w("static inline bool lsapi_filter_%s(lsapi_%s *draft) { return lsapi_host_filter(LSAPI_FILTER_%s, draft); }\n"
          % (c_ident(x["path"]), c_ident(x["draft"]), c_upper(x["path"])))
    w("\n")
    # (an async function's typed settling: what the service calls when its answer is known, from any thread)
    asyncs = [f for n in nss for f in n["functions"] if f["async"]]
    if asyncs:
        w("/* ---- asynchronous functions: their Promises, settled by the host (lsapi_host_settle) ---- */\n\n")
    for f in asyncs:
        t = base_type(f["returns"]["type"])
        k = t["kind"]
        ctype = c_result_type(t)
        set_value = {"bool": "v.kind = LSAPI_V_BOOL;\n    v.as.b = value;",
                     "int": "v.kind = LSAPI_V_INT;\n    v.as.i = value;",
                     "number": "v.kind = LSAPI_V_NUMBER;\n    v.as.n = value;",
                     "string": "v.kind = LSAPI_V_STRING;\n    v.as.s = value;",
                     "value": "v.kind = LSAPI_V_JSON;\n    v.as.s = value;",
                     "bytes": "v.kind = LSAPI_V_BYTES;\n    v.as.bytes = value;"}.get(k)
        if k == "enum":
            set_value = ("v.kind = LSAPI_V_STRING;\n    v.as.s.ptr = lsapi_%s_names[value];\n"
                         "    v.as.s.len = strlen(v.as.s.ptr);" % c_ident(t["name"]))
        w(c_comment("%s's Promise resolved with its %s (%s)." % (f["path"], type_text(f["returns"]["type"]),
                                                                 " ".join(f["returns"]["doc"].split()))))
        w("static inline void lsapi_resolve_%s(lsapi_promise promise, %s value)\n{\n    lsapi_value v;\n    %s\n"
          "    lsapi_host_settle(promise, LSAPI_OK, &v, NULL);\n}\n" % (c_ident(f["path"]), ctype, set_value))
    if asyncs:
        w("\n")

    consts = [(n, c) for n in nss for c in n["constants"]]
    w("/* ---- constants: a string's value is here, a record's is the host's (lsapi_impl_const_*, read once a runtime) ---- */\n\n")
    for n, c in consts:
        if c["value"] is not None:
            w("#define LSAPI_CONST_%s %s\n" % (c_upper(c["path"]), c_str(c["value"])))
        else:
            w(c_comment("%s %s: %s Since %s." % (n["module"], c["path"], " ".join(c["doc"].split()), c["since"])))
            w("lsapi_status lsapi_impl_const_%s(lsapi_ctx *ctx, lsapi_%s *out);\n"
              % (c_ident(c["path"]), c_ident(c["type"]["name"])))
    w("typedef lsapi_status (*lsapi_const_thunk)(lsapi_ctx *ctx, lsapi_result *res, lsapi_scratch *scratch);\n")
    w("typedef struct lsapi_constant {\n    int ns;  /* lsapi_namespaces */\n    const char *name;\n"
      "    const char *value;  /* a string constant's; NULL for a record, which get reads */\n"
      "    lsapi_const_thunk get;  /* a record constant's (checked like a function's result); NULL for a string */\n"
      "} lsapi_constant;\n")
    w("#define LSAPI_CONSTANT_COUNT %d\n" % len(consts))
    w("extern const lsapi_constant lsapi_constants[LSAPI_CONSTANT_COUNT];\n\n")

    wr = s["writes"]
    w("/* ---- writes: the rules every flag write keeps (%s.toml's [[writable]], [[deny]] and [[range]]) ----\n"
      "   The host applies them (host/modapi/writes.c), as the fake game does from the same tables. Each list ends with\n"
      "   an empty entry, so a list with nothing in it still compiles. */\n\n" % WRITES_NS)
    enum_block("lsapi_flag_kind", "LSAPI_FLAG_KIND_", [c_upper(k["kind"]) for k in wr["writable"]],
               [k["doc"] for k in wr["writable"]])
    w("/* A kind of flag a mod may write, and the values it takes. */\n")
    w("typedef struct lsapi_flag_kind_info { const char *kind; int64_t min, max; } lsapi_flag_kind_info;\n")
    w("extern const lsapi_flag_kind_info lsapi_flag_kinds[LSAPI_FLAG_KIND_COUNT + 1];\n\n")
    w("/* The flags no mod writes, by the game's name (the host compares their hashes). */\n")
    w("#define LSAPI_FLAG_DENY_COUNT %d\n" % len(wr["deny"]))
    w("extern const char *const lsapi_flag_deny[LSAPI_FLAG_DENY_COUNT + 1];\n\n")
    w("/* A flag whose values are bounded more than its kind: min to max, and at most max_flag's value now when there\n"
      "   is one. field (and max_field): the Player field the flag is, which player.set<Field> writes. */\n")
    w("typedef struct lsapi_flag_range {\n    const char *flag;\n    const char *field;  /* NULL: none */\n"
      "    int64_t min, max;\n    const char *max_flag;  /* NULL: none */\n    const char *max_field;\n"
      "} lsapi_flag_range;\n")
    w("#define LSAPI_FLAG_RANGE_COUNT %d\n" % len(wr["ranges"]))
    w("extern const lsapi_flag_range lsapi_flag_ranges[LSAPI_FLAG_RANGE_COUNT + 1];\n\n")

    # ---- the implementation ----
    w("#ifdef LSAPI_IMPLEMENTATION\n\n")
    for it in s["interfaces"]:
        w("const char *const lsapi_%s_bindings[LSAPI_%s_COUNT] = { %s };\n\n"
          % (c_ident(it["name"]), c_upper(it["name"]), ", ".join(c_str(b) for b in it["bindings"])))
    w("const char *const lsapi_status_names[LSAPI_STATUS_COUNT] = {\n    \"\",\n")
    for e in s["thrown"]:
        w("    %s,\n" % c_str(e["name"]))
    w("};\n\n")
    w("const char *const lsapi_status_fields[LSAPI_STATUS_COUNT] = {\n    \"\",\n")
    for e in s["thrown"]:
        w("    %s,\n" % c_str(",".join(f["name"] for f in e["fields"])))
    w("};\n\n")
    w("const lsapi_module lsapi_modules[LSAPI_MODULE_COUNT] = {\n")
    for m in s["modules"]:
        w("    { %s, %d, %s, %s },\n" % (c_str(m["name"]), ns_index[m["ns"]] if m["ns"] else -1,
                                         "true" if m["reserved"] else "false", "true" if m["js"] else "false"))
    w("};\n\n")
    w("const lsapi_namespace lsapi_namespaces[LSAPI_NS_COUNT] = {\n")
    for n in nss:
        w("    { %s, %s, %d, LSAPI_MODULE_%s },\n" % (c_str(n["name"]), c_str(n["member"]),
                                                     ns_index[n["parent"]] if n["parent"] else -1,
                                                     c_upper(n["module"])))
    w("};\n\n")
    w("const lsapi_phase_info lsapi_phases[LSAPI_PHASE_COUNT] = {\n")
    for p in s["phases"]:
        w("    { %s, LSAPI_THREAD_%s },\n" % (c_str(p["name"]), c_upper(p["thread"])))
    w("};\n\n")
    w("const lsapi_permission_info lsapi_permissions[LSAPI_PERM_COUNT] = {\n    { \"none\", LSAPI_RISK_LOW, \"\", 0, 0, 0 },\n")
    for p in s["permissions"]:
        ma, mi = p["since"].split(".")
        w("    { %s, LSAPI_RISK_%s, %s, %s, %s, %d },\n" % (c_str(p["name"]), p["risk"].upper(), c_str(p["told"]), ma, mi,
                                                     int(p["system"])))
    w("};\n\n")
    w("const char *const lsapi_feature_names[LSAPI_FEATURE_COUNT] = {\n    \"\",\n")
    for f in s["features"]:
        w("    %s,\n" % c_str(f["name"]))
    w("};\n\n")
    w("lsapi_feature lsapi_feature_find(lsapi_str name)\n{\n"
      "    size_t lo = 1, hi = LSAPI_FEATURE_COUNT;\n"
      "    while (lo < hi) {\n        size_t mid = lo + (hi - lo) / 2;\n"
      "        const char *f = lsapi_feature_names[mid];\n        size_t i = 0;\n        int c = 0;\n"
      "        for (; i < name.len && f[i]; i++)\n"
      "            if ((unsigned char)name.ptr[i] != (unsigned char)f[i]) {\n"
      "                c = (unsigned char)name.ptr[i] < (unsigned char)f[i] ? -1 : 1;\n                break;\n            }\n"
      "        if (!c)\n            c = i < name.len ? 1 : (f[i] ? -1 : 0);\n"
      "        if (!c)\n            return (lsapi_feature)mid;\n"
      "        if (c < 0)\n            hi = mid;\n        else\n            lo = mid + 1;\n    }\n"
      "    return LSAPI_FEATURE_NONE;\n}\n\n")

    for e in s["enums"]:
        ci = c_ident(e["name"])
        w("const char *const lsapi_%s_names[LSAPI_%s_COUNT] = { %s };\n" % (
            ci, c_upper(e["name"]), ", ".join(c_str(v["name"]) for v in e["values"])))
        w("const lsapi_enum_desc lsapi_%s_desc = { %s, lsapi_%s_names, LSAPI_%s_COUNT };\n\n"
          % (ci, c_str(e["name"]), ci, c_upper(e["name"])))
    kinds = {"bool": "LSAPI_T_BOOL", "int": "LSAPI_T_INT", "number": "LSAPI_T_NUMBER", "string": "LSAPI_T_STRING",
             "enum": "LSAPI_T_ENUM", "record": "LSAPI_T_RECORD", "handle": "LSAPI_T_HANDLE"}
    for r in records:
        ci = c_ident(r["name"])
        w("static const lsapi_field_desc lsapi_%s_fields[] = {\n" % ci)
        for f in r["fields"]:
            t = f["type"]
            has = "LSAPI_NO_HAS"
            if t["kind"] == "optional":
                has = "offsetof(lsapi_%s, has_%s)" % (ci, c_ident(f["name"]))
                t = t["of"]
            t = base_type(t)
            ed = "&lsapi_%s_desc" % c_ident(t["name"]) if t["kind"] == "enum" else "NULL"
            rd = "&lsapi_%s_desc" % c_ident(t["name"]) if t["kind"] == "record" else "NULL"
            feat = "LSAPI_FEATURE_" + c_upper(f["feature"]) if f["feature"] else "LSAPI_FEATURE_NONE"
            ht = "LSAPI_HANDLE_" + c_upper(t["name"]) if t["kind"] == "handle" else "-1"
            w("    { %s, %s, %s, %s, offsetof(lsapi_%s, %s), %s, %s, %s },\n" % (
                c_str(f["name"]), kinds[t["kind"]], ed, rd, ci, c_ident(f["name"]), has, feat, ht))
        w("};\n")
        w("const lsapi_record_desc lsapi_%s_desc = { %s, sizeof(lsapi_%s), lsapi_%s_fields, %d };\n\n"
          % (ci, c_str(r["name"]), ci, ci, len(r["fields"])))

    def status(name):
        u = c_upper(name)
        return "LSAPI_E_" + (u[:-len("_ERROR")] if u.endswith("_ERROR") else u)
    E_ARG, E_CTX, E_PERM, E_FEAT, E_UNKNOWN, E_HOST = (status(NEEDED_ERRORS[k]) for k in (
        "argument", "context", "permission", "feature", "unknown", "host"))

    w("/* The checks every thunk makes, in one place. */\n")
    w("static inline lsapi_status lsapi_enter(lsapi_ctx *ctx, unsigned contexts, lsapi_permission permission,\n"
      "                                lsapi_feature feature, lsapi_result *res)\n{\n"
      "    res->arg = -1;\n    res->why = NULL;\n    res->permission = LSAPI_PERM_NONE;\n    res->feature = LSAPI_FEATURE_NONE;\n"
      "    res->list = NULL;\n    res->name_arg = -1;\n    res->value.kind = LSAPI_V_NULL;\n"
      "    if (!(contexts & LSAPI_IN(lsapi_host_context(ctx))))\n        return %s;\n"
      "    if (permission != LSAPI_PERM_NONE && !lsapi_host_granted(ctx, permission)) {\n"
      "        res->permission = permission;\n        return %s;\n    }\n"
      "    if (feature != LSAPI_FEATURE_NONE && !lsapi_host_feature(feature)) {\n"
      "        res->feature = feature;\n        return %s;\n    }\n"
      "    return LSAPI_OK;\n}\n\n" % (E_CTX, E_PERM, E_FEAT))
    w("static inline bool lsapi_utf8_ok(lsapi_str s)\n{\n"
      "    size_t i = 0;\n    while (i < s.len) {\n        unsigned char c = (unsigned char)s.ptr[i];\n"
      "        size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;\n"
      "        if (!n || i + n > s.len || (n == 2 && c < 0xC2) || (n == 4 && c > 0xF4))\n            return false;\n"
      "        for (size_t k = 1; k < n; k++)\n"
      "            if (((unsigned char)s.ptr[i + k] >> 6) != 2)\n                return false;\n"
      "        if (n == 3) {\n            unsigned char d = (unsigned char)s.ptr[i + 1];\n"
      "            if ((c == 0xE0 && d < 0xA0) || (c == 0xED && d >= 0xA0))  /* overlong, surrogate */\n"
      "                return false;\n        }\n"
      "        if (n == 4) {\n            unsigned char d = (unsigned char)s.ptr[i + 1];\n"
      "            if ((c == 0xF0 && d < 0x90) || (c == 0xF4 && d >= 0x90))\n                return false;\n        }\n"
      "        i += n;\n    }\n    return true;\n}\n\n")
    w("static inline bool lsapi_arg_string(const lsapi_value *v, lsapi_str *out)\n{\n"
      "    if (v->kind != LSAPI_V_STRING || (v->as.s.len && !v->as.s.ptr) || !lsapi_utf8_ok(v->as.s))\n"
      "        return false;\n    *out = v->as.s;\n    return true;\n}\n\n")
    w("/* Bytes (a Uint8Array or an ArrayBuffer, copied by the adapter), at most LSAPI_BYTES_MAX of them. */\n")
    w("#define LSAPI_BYTES_MAX ((size_t)%d)\n" % BYTES_MAX)
    w("static inline bool lsapi_arg_bytes(const lsapi_value *v, lsapi_bytes *out)\n{\n"
      "    if (v->kind != LSAPI_V_BYTES || (v->as.bytes.len && !v->as.bytes.ptr) || v->as.bytes.len > LSAPI_BYTES_MAX)\n"
      "        return false;\n    *out = v->as.bytes;\n    return true;\n}\n\n")
    w("/* A handle of one type (a handle of another type, or a forged one, is refused). */\n")
    w("static inline bool lsapi_arg_handle(const lsapi_value *v, uint32_t type, lsapi_handle *out)\n{\n"
      "    if (v->kind != LSAPI_V_HANDLE || v->as.handle.type != type || !v->as.handle.id)\n        return false;\n"
      "    *out = v->as.handle;\n    return true;\n}\n\n")
    w("static inline bool lsapi_arg_bool(const lsapi_value *v, bool *out)\n{\n"
      "    if (v->kind != LSAPI_V_BOOL)\n        return false;\n    *out = v->as.b;\n    return true;\n}\n\n")
    w("static inline bool lsapi_arg_number(const lsapi_value *v, double *out)\n{\n"
      "    if (v->kind == LSAPI_V_INT && v->as.i >= -LSAPI_INT_MAX && v->as.i <= LSAPI_INT_MAX) {\n"
      "        *out = (double)v->as.i;\n        return true;\n    }\n"
      "    if (v->kind != LSAPI_V_NUMBER || !isfinite(v->as.n))  /* NaN and the infinities are refused */\n"
      "        return false;\n"
      "    *out = v->as.n;\n    return true;\n}\n\n")
    w("static inline bool lsapi_arg_int(const lsapi_value *v, int64_t *out)\n{\n"
      "    if (v->kind == LSAPI_V_INT) {\n        if (v->as.i < -LSAPI_INT_MAX || v->as.i > LSAPI_INT_MAX)\n"
      "            return false;\n        *out = v->as.i;\n        return true;\n    }\n"
      "    if (v->kind != LSAPI_V_NUMBER || !(v->as.n >= -(double)LSAPI_INT_MAX && v->as.n <= (double)LSAPI_INT_MAX))\n"
      "        return false;\n    if ((double)(int64_t)v->as.n != v->as.n)\n        return false;\n"
      "    *out = (int64_t)v->as.n;\n    return true;\n}\n\n")
    w("static inline bool lsapi_arg_enum(const lsapi_value *v, const lsapi_enum_desc *desc, int *out)\n{\n"
      "    lsapi_str s;\n    if (!lsapi_arg_string(v, &s))\n        return false;\n"
      "    for (size_t i = 0; i < desc->count; i++) {\n        const char *n = desc->values[i];\n"
      "        size_t k = 0;\n        while (k < s.len && n[k] && n[k] == s.ptr[k])\n            k++;\n"
      "        if (k == s.len && !n[k]) {\n            *out = (int)i;\n            return true;\n        }\n    }\n"
      "    return false;\n}\n\n")
    w("/* A feature's name: well-formed text. One this API version does not have is LSAPI_FEATURE_NONE, which the service\n"
      "   answers false: a mod written for a newer API asks has() of an older game and is told no, not thrown at. (The\n"
      "   types keep the closed list: they name what this version has) */\n")
    w("static inline bool lsapi_arg_feature(const lsapi_value *v, lsapi_feature *out)\n{\n"
      "    lsapi_str s;\n    if (!lsapi_arg_string(v, &s))\n        return false;\n"
      "    *out = lsapi_feature_find(s);\n    return true;\n}\n\n")
    w("static inline bool lsapi_arg_value(const lsapi_value *v)\n{\n"
      "    switch (v->kind) {\n    case LSAPI_V_STRING:\n    case LSAPI_V_TEXT:\n"
      "        return (!v->as.s.len || v->as.s.ptr) && lsapi_utf8_ok(v->as.s);\n"
      "    case LSAPI_V_NUMBER:\n    case LSAPI_V_INT:\n    case LSAPI_V_BOOL:\n    case LSAPI_V_NULL:\n"
      "    case LSAPI_V_HANDLE:\n        return true;\n    default:\n        return false;  /* records and bytes are given as text */\n"
      "    }\n}\n\n")

    if s["value"]:
        w(C_JSON)
    w("/* A service's status, and what it returned, are checked too: a host bug is HostError, never a bad value\n"
      "   handed to a script. */\n")
    w("static inline lsapi_status lsapi_done(lsapi_status st)\n{\n"
      "    return (unsigned)st < (unsigned)LSAPI_STATUS_COUNT || st == LSAPI_THREW ? st : %s;\n}\n\n" % E_HOST)
    w("static inline bool lsapi_arg_callback(const lsapi_value *v, lsapi_callback *out)\n{\n"
      "    if (v->kind != LSAPI_V_CALLBACK || !v->as.callback)\n        return false;\n    *out = v->as.callback;\n"
      "    return true;\n}\n\n")
    w("static inline bool lsapi_int_ok(int64_t i)\n{\n    return i >= -LSAPI_INT_MAX && i <= LSAPI_INT_MAX;\n}\n\n")
    w("static inline bool lsapi_str_ok(lsapi_str s)\n{\n    return (!s.len || s.ptr) && lsapi_utf8_ok(s);\n}\n\n")
    for item, check in (("bool", None), ("int", "lsapi_int_ok(l->ptr[i])"), ("number", "isfinite(l->ptr[i])"),
                        ("str", "lsapi_str_ok(l->ptr[i])")):
        w("static inline bool lsapi_valid_%s_list(const lsapi_%s_list *l)\n{\n    if (l->len && !l->ptr)\n"
          "        return false;\n" % (item, item))
        if check:
            w("    for (size_t i = 0; i < l->len; i++)\n        if (!%s)\n            return false;\n" % check)
        w("    return true;\n}\n\n")

    def valid_expr(t, ref):
        t = base_type(t)
        k = t["kind"]
        if k == "bool":
            return None
        if k == "int":
            return "lsapi_int_ok(%s)" % ref
        if k == "number":
            return "isfinite(%s)" % ref
        if k == "string":
            return "lsapi_str_ok(%s)" % ref
        if k == "enum":
            return "(unsigned)%s < (unsigned)LSAPI_%s_COUNT" % (ref, c_upper(t["name"]))
        if k == "record":
            return "lsapi_valid_%s(&%s)" % (c_ident(t["name"]), ref)
        if k == "value":
            return "lsapi_json_ok(%s)" % ref
        if k == "bytes":
            return "(%s.ptr || !%s.len) && %s.len <= LSAPI_BYTES_MAX" % (ref, ref, ref)
        if k == "handle":
            return "%s.id != 0" % ref
        if k == "list":
            return "lsapi_valid_%s_list(&%s)" % (list_item_c(t["of"]), ref)
        if k == "handle":
            return "%s.id != 0" % ref
        raise AssertionError(k)

    for r in records:
        ci = c_ident(r["name"])
        checks = []
        for f in r["fields"]:
            ft = f["type"]
            if ft["kind"] == "optional":
                e = valid_expr(ft["of"], "r->" + c_ident(f["name"]))
                if e:
                    checks.append("(!r->has_%s || %s)" % (c_ident(f["name"]), e))
            else:
                e = valid_expr(ft, "r->" + c_ident(f["name"]))
                if e:
                    checks.append(e)
        w("static inline bool lsapi_valid_%s(const lsapi_%s *r)\n{\n" % (ci, ci))
        if checks:
            w("    return " + "\n        && ".join(checks) + ";\n}\n\n")
        else:
            w("    (void)r;\n    return true;\n}\n\n")
        if r["name"] in listed_records:
            w("static inline bool lsapi_valid_%s_list(const lsapi_%s_list *l)\n{\n    if (l->len && !l->ptr)\n"
              "        return false;\n    for (size_t i = 0; i < l->len; i++)\n        if (!lsapi_valid_%s(&l->ptr[i]))\n"
              "            return false;\n    return true;\n}\n\n" % (ci, ci, ci))

    # a record argument's fields, by name: each one known, given once, of its type (why says which, for the message).
    # The options records an argument or an event's filter names, and those inside them, inner first (declaration order)
    wanted = {p["record"] for f in fns for p in f["params"] if p["record"]} \
        | {e["filter"] for n in nss for e in n["events"] if e["filter"]}
    by_name = {r["name"]: r for r in s["records"]}
    todo = list(wanted)
    while todo:
        for f in by_name[todo.pop()]["fields"]:
            if f["type"]["kind"] == "record" and f["type"]["name"] not in wanted:
                wanted.add(f["type"]["name"])
                todo.append(f["type"]["name"])
    arg_records = [r["name"] for r in s["records"] if r["name"] in wanted]
    if arg_records:
        w("static inline bool lsapi_str_is(lsapi_str s, const char *c)\n{\n    size_t i = 0;\n"
          "    while (i < s.len && c[i] && c[i] == s.ptr[i])\n        i++;\n    return i == s.len && !c[i];\n}\n\n")
        w("/* An options record left out (a trailing parameter with optional = true): no field given. */\n"
          "static const lsapi_value lsapi_no_fields = {LSAPI_V_FIELDS, {0}};\n\n")
    for name in arg_records:
        r = next(x for x in s["records"] if x["name"] == name)
        ci = c_ident(name)
        plain = not r["options"]   # (a plain record: every field must be given; `has` is the thunk's own)
        w("static inline bool lsapi_arg_rec_%s(const lsapi_value *v, lsapi_%s *out, const char **why)\n{\n" % (ci, ci))
        if plain:
            w("    struct {\n%s    } has_, *h = &has_;\n" % "".join("        bool has_%s;\n" % c_ident(f["name"])
                                                             for f in r["fields"]))
        for f in r["fields"]:
            fc = c_ident(f["name"])
            t = base_type(f["type"])
            zero = {"bool": "false", "int": "0", "number": "0", "enum": "(lsapi_%s)0" % c_ident(t.get("name", ""))
                    }.get(t["kind"])
            w("    %s->has_%s = false;\n" % ("h" if plain else "out", fc))
            if zero:
                w("    out->%s = %s;\n" % (fc, zero))
            elif t["kind"] == "record":   # (an options record inside: its fields all absent)
                w("    memset(&out->%s, 0, sizeof out->%s);\n" % (fc, fc))
            else:   # (a string)
                w("    out->%s.ptr = NULL;\n    out->%s.len = 0;\n" % (fc, fc))
        w("    if (v->kind != LSAPI_V_FIELDS || (v->as.fields.count && (!v->as.fields.names || !v->as.fields.values))) {\n"
          "        *why = %s;\n        return false;\n    }\n" % c_str("is not a %s (an object of its fields)" % name))
        w("    for (size_t i = 0; i < v->as.fields.count; i++) {\n        const lsapi_str n = v->as.fields.names[i];\n"
          "        const lsapi_value *f = &v->as.fields.values[i];\n")
        for f in r["fields"]:
            fc = c_ident(f["name"])
            t = base_type(f["type"])
            w("        if (lsapi_str_is(n, %s)) {\n" % c_str(f["name"]))
            hv = "h" if plain else "out"
            if t["kind"] == "record":   # (its own fields checked by its own function, which says what is wrong)
                w("            if (%s->has_%s) {\n                *why = %s;\n                return false;\n            }\n"
                  % (hv, fc, c_str("has a field %s twice" % f["name"])))
                w("            if (!lsapi_arg_rec_%s(f, &out->%s, why))\n                return false;\n"
                  % (c_ident(t["name"]), fc))
                w("            %s->has_%s = true;\n            continue;\n        }\n" % (hv, fc))
                continue
            if t["kind"] == "enum":
                w("            int e;\n            if (%s->has_%s || !lsapi_arg_enum(f, &lsapi_%s_desc, &e)) {\n"
                  % (hv, fc, c_ident(t["name"])))
            else:
                w("            if (%s->has_%s || !lsapi_arg_%s(f, &out->%s)) {\n" % (hv, fc, t["kind"], fc))
            w("                *why = %s;\n                return false;\n            }\n"
              % c_str("has a field %s that is not %s, or has it twice" % (f["name"], {
                  "int": "a whole number within +-2^53", "number": "a finite number", "bool": "a boolean",
                  "string": "well-formed text", "enum": "one of %s's names" % t.get("name")}[t["kind"]])))
            if t["kind"] == "enum":
                w("            out->%s = (lsapi_%s)e;\n" % (fc, c_ident(t["name"])))
            w("            %s->has_%s = true;\n            continue;\n        }\n" % (hv, fc))
        w("        *why = %s;\n        return false;\n    }\n"
          % c_str("has a field %s does not have in API %s" % (name, s["version"])))
        if plain:
            w("    if (!(%s)) {\n        *why = %s;\n        return false;\n    }\n"
              % (" && ".join("h->has_%s" % c_ident(f["name"]) for f in r["fields"]),
                 c_str("needs every field of %s (%s)" % (name, ", ".join(f["name"] for f in r["fields"])))))
        w("    return true;\n}\n\n")

    def ret_stmt(t, var):
        t = base_type(t)
        k = t["kind"]
        if k == "bool":
            return "res->value.kind = LSAPI_V_BOOL;\n        res->value.as.b = %s;" % var
        if k == "int":
            return "res->value.kind = LSAPI_V_INT;\n        res->value.as.i = %s;" % var
        if k == "number":
            return "res->value.kind = LSAPI_V_NUMBER;\n        res->value.as.n = %s;" % var
        if k == "string":
            return "res->value.kind = LSAPI_V_STRING;\n        res->value.as.s = %s;" % var
        if k == "enum":
            return ("res->value.kind = LSAPI_V_STRING;\n        res->value.as.s.ptr = lsapi_%s_names[%s];\n"
                    "        res->value.as.s.len = strlen(res->value.as.s.ptr);" % (c_ident(t["name"]), var))
        if k == "record":
            return ("res->value.kind = LSAPI_V_RECORD;\n        res->value.as.record.desc = &lsapi_%s_desc;\n"
                    "        res->value.as.record.data = &%s;" % (c_ident(t["name"]), var))
        if k == "value":
            return "res->value.kind = LSAPI_V_JSON;\n        res->value.as.s = %s;" % var
        if k == "bytes":
            return "res->value.kind = LSAPI_V_BYTES;\n        res->value.as.bytes = %s;" % var
        if k == "handle":
            return "res->value.kind = LSAPI_V_HANDLE;\n        res->value.as.handle = %s;" % var
        if k == "list":
            desc = "&lsapi_%s_desc" % c_ident(t["of"]["name"]) if t["of"]["kind"] == "record" else "NULL"
            return ("res->value.kind = LSAPI_V_LIST;\n        res->value.as.list.item = %s;\n"
                    "        res->value.as.list.items = %s.ptr;\n        res->value.as.list.count = %s.len;\n"
                    "        res->value.as.list.desc = %s;" % (kinds[t["of"]["kind"]], var, var, desc))
        if k == "handle":
            return ("res->value.kind = LSAPI_V_HANDLE;\n        res->value.as.handle = %s;\n"
                    "        res->value.as.handle.type = LSAPI_HANDLE_%s;" % (var, c_upper(t["name"])))
        raise AssertionError(k)

    def scratch_field(t):
        t = base_type(t)
        return {"bool": "b", "int": "i", "number": "n", "string": "s", "value": "s", "handle": "h",
                "bytes": "bytes"}.get(t["kind"]) \
            or ("%s_list" % list_item_c(t["of"]) if t["kind"] == "list" else None) or c_ident(t["name"])

    for n, f in pairs:
        if True:
            ci = c_ident(f["path"])
            contexts = " | ".join("LSAPI_IN(LSAPI_CONTEXT_%s)" % c_upper(c) for c in f["contexts"])
            feat = "LSAPI_FEATURE_" + c_upper(f["feature"]) if f["feature"] else "LSAPI_FEATURE_NONE"
            w("lsapi_status lsapi_call_%s(lsapi_ctx *ctx, const lsapi_value *args, size_t argc, lsapi_result *res,\n"
              "    lsapi_scratch *scratch)\n{\n" % ci)
            w("    lsapi_status st = lsapi_enter(ctx, %s, %s, %s, res);\n" % (contexts, c_perm(f["permission"]), feat))
            w("    if (st != LSAPI_OK)\n        return st;\n")
            fixed = [p for p in f["params"] if not p["variadic"]]
            variadic = [p for p in f["params"] if p["variadic"]]
            if f["handle"]:   # (a method: the adapter puts its handle first; the script's arguments follow it)
                w("    lsapi_handle self;\n    if (argc < 1 || args[0].kind != LSAPI_V_HANDLE) {\n"
                  "        res->arg = -1;\n        return %s;\n    }\n    self = args[0].as.handle;\n"
                  "    args++;\n    argc--;\n" % E_HOST)
            if variadic and fixed:
                w("    if (argc < %d) {\n        res->arg = (int)argc;\n        return %s;\n    }\n" % (len(fixed), E_ARG))
            elif not variadic and not fixed:
                w("    (void)args;\n    if (argc != 0) {\n        res->arg = 0;\n        return %s;\n    }\n" % E_ARG)
            elif not variadic and fixed[-1]["optional"] and len(fixed) == 1:   # (its one parameter may be left out)
                w("    if (argc > 1) {\n        res->arg = 1;\n        return %s;\n    }\n" % E_ARG)
            elif not variadic and fixed[-1]["optional"]:   # (the trailing options record may be left out)
                w("    if (argc < %d || argc > %d) {\n        res->arg = argc < %d ? (int)argc : %d;\n"
                  "        return %s;\n    }\n" % (len(fixed) - 1, len(fixed), len(fixed) - 1, len(fixed), E_ARG))
            elif not variadic:
                w("    if (argc != %d) {\n        res->arg = argc < %d ? (int)argc : %d;\n"
                  "        return %s;\n    }\n" % (len(fixed), len(fixed), len(fixed), E_ARG))
            impl = ci
            call = ["ctx"] + (["self"] if f["handle"] else [])
            if f["interface"]:
                impl = c_ident(f["interface"]) + "_" + c_ident(f["name"])
                call.append("LSAPI_%s_%s" % (c_upper(f["interface"]), c_upper(n["name"])))
            for i, p in enumerate(fixed):
                t = base_type(p["type"])
                a = "a%d" % i
                k = t["kind"]
                if p["record"]:
                    w("    lsapi_%s %s;\n" % (c_ident(p["record"]), a))
                    arg = ("argc > %d ? &args[%d] : &lsapi_no_fields" % (i, i)) if p["optional"] else "&args[%d]" % i
                    w("    if (!lsapi_arg_rec_%s(%s, &%s, &res->why)) {\n" % (c_ident(p["record"]), arg, a))
                    w("        res->arg = %d;\n        return %s;\n    }\n" % (i, E_ARG))
                    call.append("&" + a)
                    continue
                if p["structured"]:
                    w("    lsapi_json %s;\n" % a)
                    w("    if (!lsapi_arg_json(&args[%d], &%s)) {\n" % (i, a))
                    w("        res->arg = %d;\n        return %s;\n    }\n" % (i, E_ARG))
                    call.append(a)
                    continue
                if k == "handle":
                    w("    lsapi_handle %s;\n" % a)
                    w("    if (!lsapi_arg_handle(&args[%d], LSAPI_HANDLE_%s, &%s)) {\n" % (i, c_upper(t["name"]), a))
                    w("        res->arg = %d;\n        res->why = %s;\n        return %s;\n    }\n"
                      % (i, c_str("is not a %s (a handle the API gave)" % t["name"]), E_ARG))
                    call.append(a)
                    continue
                if k == "enum":
                    w("    int %s_index;\n" % a)
                    w("    if (!lsapi_arg_enum(&args[%d], &lsapi_%s_desc, &%s_index)) {\n" % (i, c_ident(t["name"]), a))
                    w("        res->arg = %d;\n        return %s;\n    }\n" % (i, E_ARG))
                    call.append("(%s)%s_index" % (c_type(t), a))
                    continue
                w("    %s %s;\n" % (c_type(t), a))
                w("    if (!lsapi_arg_%s(&args[%d], &%s)) {\n" % (k, i, a))
                w("        res->arg = %d;\n" % i)
                w("        return %s;\n    }\n" % E_ARG)
                call.append(a)
            if variadic:
                w("    for (size_t i = %d; i < argc; i++)\n        if (!lsapi_arg_value(&args[i])) {\n"
                  "            res->arg = (int)i;\n            return %s;\n        }\n" % (len(fixed), E_ARG))
                call.append("args + %d, argc - %d" % (len(fixed), len(fixed)))
            unknown = f["unknown_name"]
            after = ""
            if unknown:
                after = ("    if (st == %s) {\n        res->list = %s;\n        res->name_arg = %d;\n    }\n"
                         % (E_UNKNOWN, c_str(unknown["list"]), unknown["index"]))
            if f["async"]:
                E_LIMIT = status(NEEDED_ERRORS["limit"])
                w("    (void)scratch;\n    const lsapi_promise promise = lsapi_host_promise(ctx);\n"
                  "    if (!promise)\n        return %s;\n" % E_LIMIT)
                call.append("promise")
                w("    st = lsapi_done(lsapi_impl_%s(%s));\n%s    return st;\n}\n\n" % (impl, ", ".join(call), after))
            elif f["subscribes"]:   # (the adapter makes the Subscription of the callback when the call is LSAPI_OK)
                w("    (void)scratch;\n    st = lsapi_done(lsapi_impl_%s(%s));\n%s    return st;\n}\n\n"
                  % (impl, ", ".join(call), after))
            elif f["returns"]:
                t = f["returns"]["type"]
                optional = t["kind"] == "optional"
                inner = t["of"] if optional else t
                var = "scratch->" + scratch_field(inner)
                if optional:
                    w("    bool present = false;\n")
                    call.append("&present")
                call.append("&" + var)
                w("    st = lsapi_done(lsapi_impl_%s(%s));\n" % (impl, ", ".join(call)))
                w(after)
                check = valid_expr(inner, var)
                if check:
                    w("    if (st == LSAPI_OK%s && !(%s))\n        st = %s;\n"
                      % (" && present" if optional else "", check, E_HOST))
                if optional:
                    w("    if (st == LSAPI_OK && present) {\n        %s\n    }\n" % ret_stmt(inner, var))
                else:
                    w("    if (st == LSAPI_OK) {\n        %s\n    }\n" % ret_stmt(inner, var))
                w("    return st;\n}\n\n")
            else:
                w("    (void)scratch;\n")
                if after:
                    w("    st = lsapi_done(lsapi_impl_%s(%s));\n%s    return st;\n}\n\n" % (impl, ", ".join(call), after))
                else:
                    w("    return lsapi_done(lsapi_impl_%s(%s));\n}\n\n" % (impl, ", ".join(call)))

    for n, c in consts:
        if c["value"] is not None:
            continue
        ci = c_ident(c["path"])
        var = "scratch->" + scratch_field(c["type"])
        w("static lsapi_status lsapi_const_%s(lsapi_ctx *ctx, lsapi_result *res, lsapi_scratch *scratch)\n{\n" % ci)
        w("    res->value.kind = LSAPI_V_NULL;\n")
        w("    lsapi_status st = lsapi_done(lsapi_impl_const_%s(ctx, &%s));\n" % (ci, var))
        w("    if (st == LSAPI_OK && !(%s))\n        st = %s;\n" % (valid_expr(c["type"], var), E_HOST))
        w("    if (st == LSAPI_OK) {\n        %s\n    }\n    return st;\n}\n\n" % ret_stmt(c["type"], var))

    w("const lsapi_function lsapi_functions[LSAPI_FN_COUNT] = {\n")
    hindex = {h["name"]: i for i, h in enumerate(s["handles"])}
    for n, f in pairs:
        if True:
            ma, mi = f["since"].split(".")
            contexts = " | ".join("LSAPI_IN(LSAPI_CONTEXT_%s)" % c_upper(c) for c in f["contexts"])
            feat = "LSAPI_FEATURE_" + c_upper(f["feature"]) if f["feature"] else "LSAPI_FEATURE_NONE"
            json_args = sum(1 << i for i, p in enumerate(f["params"]) if p["structured"])
            record_args = sum(1 << i for i, p in enumerate(f["params"]) if p["record"])
            rt = f["returns"]["type"] if f["returns"] else None
            w("    { %s, %d, %s, %s, %s, %s, %s, %s, %s, lsapi_call_%s, %#xu, %#xu, %d, %s, %s, %d, %d, %s, %s },\n" % (
                c_str(f["path"]), ns_index[n["name"]] if n else -1, c_str(f["name"]), c_perm(f["permission"]), contexts,
                feat, ma, mi, "true" if f["cache"] == "frame" else "false", c_ident(f["path"]), json_args, record_args,
                f["callback"] if f["callback"] is not None else -1, "true" if f["subscribes"] else "false",
                "true" if f["async"] else "false",
                hindex[f["handle"]] if f["handle"] else -1,
                hindex[rt["name"]] if rt and rt["kind"] == "handle" else -1,
                "LSAPI_HANDLE_" + c_upper(f["method"]) if f.get("method") else "-1",
                "true" if f.get("dispose") else "false"))
    w("};\n\n")
    for e in evs:   # (each filtered event's filter: its parse, and its fields beside the payload's)
        if not e["filter"]:
            continue
        fi, pi = c_ident(e["filter"]), c_ident(e["payload"])
        ft = {x["name"]: base_type(x["type"]) for x in by_name[e["filter"]]["fields"]}
        popt = {x["name"]: x["type"]["kind"] == "optional" for x in by_name[e["payload"]]["fields"]}
        w("static bool lsapi_filter_parse_%s(const lsapi_value *v, void *out, const char **why)\n{\n"
          "    return lsapi_arg_rec_%s(v, (lsapi_%s *)out, why);\n}\n" % (c_ident(e["path"]), fi, fi))
        w("static const lsapi_filter_field lsapi_filter_fields_%s[] = {\n" % c_ident(e["path"]))
        for name in e["filter_fields"]:
            phas = "offsetof(lsapi_%s, has_%s)" % (pi, c_ident(name)) if popt[name] else "LSAPI_NO_HAS"
            w("    { %s, %s, offsetof(lsapi_%s, has_%s), offsetof(lsapi_%s, %s), offsetof(lsapi_%s, %s), %s },\n" % (
                c_str(name), kinds[ft[name]["kind"]], fi, c_ident(name), fi, c_ident(name), pi, c_ident(name), phas))
        w("};\n\n")
    w("const lsapi_event_info lsapi_events[LSAPI_EVENT_COUNT] = {\n")
    hindex = {h["name"]: i for i, h in enumerate(s["handles"])}
    for e in evs:
        ma, mi = e["since"].split(".")
        if e.get("filter"):
            filt = "%s, lsapi_filter_parse_%s, sizeof(lsapi_%s), lsapi_filter_fields_%s, %d" % (
                c_str(e["filter"]), c_ident(e["path"]), c_ident(e["filter"]), c_ident(e["path"]), len(e["filter_fields"]))
        else:
            filt = "NULL, NULL, 0, NULL, 0"
        w("    { %s, %d, %s, LSAPI_PHASE_%s, %d, LSAPI_THREAD_%s, %s, LSAPI_FEATURE_%s, &lsapi_%s_desc, %s, %s, %s, %d, %s, %s },\n" % (
            c_str(e["path"]), -1 if e["handle"] else ns_index[e["path"].rsplit(".", 1)[0]], c_str(e["name"]),
            c_upper(e["phase"]), e["order"], c_upper(e["thread"]), c_perm(e["permission"]),
            c_upper(e["feature"]) if e["feature"] else "NONE", c_ident(e["payload"]), ma, mi,
            "true" if e["scope"] == "mod" else "false",
            hindex[e["handle"]] if e["handle"] else -1, filt, "true" if e["filter_required"] else "false"))
    w("};\n\n")
    w("const lsapi_handle_type_info lsapi_handle_types[LSAPI_HANDLE_COUNT + 1] = {\n")
    for h in s["handles"]:
        rel = (h["lower"] + "." + h["release"]) if h["own_release"] else h["dispose"]
        w("    { %s, %s },\n" % (c_str(h["name"]), "LSAPI_FN_" + c_upper(rel) if rel else "-1"))
    w("    { NULL, -1 }\n};\n\n")
    w("const lsapi_filter_info lsapi_filters[LSAPI_FILTER_COUNT + 1] = {\n")
    for x in fls:
        ma, mi = x["since"].split(".")
        rec = next(r for r in s["records"] if r["name"] == x["draft"])
        mask = sum(1 << i for i, f in enumerate(rec["fields"]) if f["name"] in x["readonly"])
        w("    { %s, %d, %s, LSAPI_PHASE_%s, %d, %s, LSAPI_FEATURE_%s, &lsapi_%s_desc, %#xu, %s, %s, %s },\n" % (
            c_str(x["path"]), ns_index[x["path"].rsplit(".", 1)[0]], c_str(x["name"]), c_upper(x["phase"]), x["order"],
            c_perm(x["permission"]), c_upper(x["feature"]), c_ident(x["draft"]), mask,
            c_str(x["claim"]) if x["claim"] else "NULL", ma, mi))
    w("    { NULL, -1, NULL, (lsapi_phase)0, 0, LSAPI_PERM_NONE, LSAPI_FEATURE_NONE, NULL, 0, NULL, 0, 0 }\n};\n\n")
    w("const lsapi_constant lsapi_constants[LSAPI_CONSTANT_COUNT] = {\n")
    for n, c in consts:
        if c["value"] is not None:
            w("    { %d, %s, %s, NULL },\n" % (ns_index[n["name"]], c_str(c["name"]), c_str(c["value"])))
        else:
            w("    { %d, %s, NULL, lsapi_const_%s },\n" % (ns_index[n["name"]], c_str(c["name"]), c_ident(c["path"])))
    w("};\n\n")

    def c_int(v):
        return "%dLL" % v if v >= 0 else "(-%dLL)" % -v
    w("const lsapi_flag_kind_info lsapi_flag_kinds[LSAPI_FLAG_KIND_COUNT + 1] = {\n")
    for k in wr["writable"]:
        w("    { %s, %s, %s },\n" % (c_str(k["kind"]), c_int(k["min"]), c_int(k["max"])))
    w("    { NULL, 0, 0 }\n};\n\n")
    w("const char *const lsapi_flag_deny[LSAPI_FLAG_DENY_COUNT + 1] = {\n")
    for e in wr["deny"]:
        w("    %s,\n" % c_str(e["flag"]))
    w("    NULL\n};\n\n")
    w("const lsapi_flag_range lsapi_flag_ranges[LSAPI_FLAG_RANGE_COUNT + 1] = {\n")
    for r in wr["ranges"]:
        opt = lambda v: c_str(v) if v else "NULL"
        w("    { %s, %s, %s, %s, %s, %s },\n" % (c_str(r["flag"]), opt(r["field"]), c_int(r["min"]), c_int(r["max"]),
                                                opt(r["maxFlag"]), opt(r["maxField"])))
    w("    { NULL, NULL, 0, 0, NULL, NULL }\n};\n\n")
    w("#endif  /* LSAPI_IMPLEMENTATION */\n\n")
    w("#ifdef __cplusplus\n}\n#endif\n\n#endif  /* LONGSHOT_MODAPI_LONGSHOT_API_H */\n")
    out = "".join(o)
    if "strlen(" in out or "memset(" in out:
        out = out.replace("#include <stdint.h>\n", "#include <stdint.h>\n#include <string.h>\n", 1)
    return out


# ---- TypeScript ----

def ts_type(t, feature=None):
    k = t["kind"]
    if k == "optional":
        inner = ts_type(t["of"]) + " | null"
    elif k == "list":
        inner = ts_type(t["of"])
        inner = "readonly (%s)[]" % inner if " " in inner else "readonly %s[]" % inner
    else:
        inner = {"bool": "boolean", "int": "number", "number": "number", "string": "string", "bytes": "ArrayBuffer",
                 "value": "Value", "feature": "Feature", CALLBACK: "() => void",
                 SUBSCRIPTION: "Subscription"}.get(k) or t["name"]
    return 'Opt<"%s", %s>' % (feature, inner) if feature else inner


def ts_doc(lines, indent):
    out = [indent + "/**"]
    for line in lines:
        out.append((indent + " * " + line.replace("*/", "*\\/")).rstrip())
    out.append(indent + " */")
    return "\n".join(out) + "\n"


def wrap(doc, width=108):
    words = " ".join(doc.split()).split(" ")
    lines, line = [], ""
    for wd in words:
        if line and len(line) + 1 + len(wd) > width:
            lines.append(line)
            line = wd
        else:
            line = (line + " " + wd) if line else wd
    lines.append(line)
    return lines


def ts_type_names(t, out):
    """The shared type names a type expression uses (for a module's import from "longshot")."""
    k = t["kind"]
    if k in ("optional", "list"):
        ts_type_names(t["of"], out)
    elif k in ("record", "enum", "unit", "handle"):
        out.add(t["name"])
    elif k == "feature":
        out.add("Feature")
    elif k == SUBSCRIPTION:
        out.add("Subscription")
    elif k == "value":
        out.add("Value")


def emit_dts(s):
    o = []
    w = o.append
    w("// Generated by modapi/generate.py from the modding API's schema, the .toml files in modapi/schema/\n")
    w("// schema sha256 %s\n" % s["hash"])
    w("// Do not edit: change the schema and run python -I modapi/generate.py (assets/modding/docs/api-schema.md).\n")
    w("//\n// The Longshot modding API, version %s, as modules: a mod reaches it only by import (there is no global).\n"
      % s["version"])
    w("// Each module has named exports and a default export, its namespace object:\n//\n")
    w('//     import { update } from "longshot/game";\n//     import log from "longshot/log";\n//\n')
    w("// Each member says the permission it needs (`@permission`, granted through the manifest's `permissions`), where\n"
      "// it may be called (`@context`), the version it arrived in (`@since`), its feature (`@feature`, for has() and a\n"
      "// manifest's `requires`) and the error classes it throws. While the API is 0.x, a minor version may break.\n\n")
    w('/// <reference lib="es2023" />\n/// <reference lib="esnext.disposable" />\n\n')
    ind = "  "

    def doc_lines(item, extra):
        return wrap(item["doc"]) + [""] + extra + ["@since %s" % item["since"]]

    def fn_sig(f):
        if f["ts"]:   # (the schema's own TypeScript signature: generics the schema's types cannot say)
            return f["ts"]
        params = ", ".join(("...%s: %s[]" % (p["name"], "unknown" if p["type"]["kind"] == "value"
                                               else ts_type(p["type"]))) if p["variadic"]
                           else "%s%s: %s" % (p["name"], "?" if p["optional"] else "",
                                              p["ts"] if p["ts"] else "Uint8Array | ArrayBuffer"
                                              if p["type"]["kind"] == "bytes" else ts_type(p["type"]))
                           for p in f["params"])
        ret = ts_type(f["returns"]["type"]) if f["returns"] else "void"
        if f["async"]:
            ret = "Promise<%s>" % ret
        return "%s(%s): %s" % (f["name"], params, ret)

    def fn_extra(f):
        extra = ["@permission %s" % f["permission"], "@context %s" % ", ".join(f["contexts"])]
        if f["feature"]:
            extra.append("@feature %s" % f["feature"])
        for p in f["params"]:
            extra.append("@param %s %s" % (p["name"], " ".join(p["doc"].split())))
        if f["returns"]:
            extra.append("@returns %s" % " ".join(f["returns"]["doc"].split()))
        for e in f["throws"]:
            extra.append("@throws {%s}" % e)
        return extra

    def ev_type(e):
        if e["filter"]:
            return "%s<%s, %s>" % ("WatchedEvent" if e["filter_required"] else "FilteredEvent", e["payload"], e["filter"])
        return "Event<%s>" % e["payload"]

    def ev_extra(e):
        return ["Fires at the `%s` phase on the %s thread, #%d in its order. Subscribe with `%s.on(listener)`."
                % (e["phase"], e["thread"], e["order"], e["name"]),
                "", "@permission %s" % e["permission"], "@feature %s" % e["feature"]] \
            + (["@throws {PermissionError} from on()"] if e["permission"] != "none" else []) \
            + ["@throws {NotAvailableError} from on()"]

    # ---- the module longshot ----
    w(ts_doc(wrap(next(n for n in s["namespaces"] if n["name"] == ROOT_NS)["doc"]), ""))
    w('declare module "longshot" {\n')
    for c in next(n for n in s["namespaces"] if n["name"] == ROOT_NS)["constants"]:
        w(ts_doc(doc_lines(c, []), ind))
        w("%sexport const %s: %s;\n\n" % (ind, c["name"], json.dumps(c["value"]) if c["value"] is not None
                                          else "Readonly<%s>" % ts_type(c["type"])))
    for f in next(n for n in s["namespaces"] if n["name"] == ROOT_NS)["functions"]:
        w(ts_doc(doc_lines(f, fn_extra(f)), ind))
        w("%sexport function %s;\n\n" % (ind, fn_sig(f)))
    w(ts_doc(["A feature's name, for {@link has} and a manifest's `requires`: the closed list of API %s." % s["version"]],
             ind))
    w(ind + "export type Feature =\n" + "".join("%s  | %s\n" % (ind, json.dumps(f["name"])) for f in s["features"])
      .rstrip("\n") + ";\n\n")
    w(ts_doc(["The features the mod names in its manifest's `requires`: a mod's `longshot-env.d.ts` (written by",
              "`longshot-mod types` from mod.json) adds them, and {@link Opt} then drops their `null`. Empty here."], ind))
    w(ind + "export interface RequiredFeatures {}\n\n")
    w(ts_doc(["A value whose feature a game build can lack: `T` when the mod `requires` feature `F` (so it never runs",
              "without it), `T | null` otherwise."], ind))
    w(ind + "export type Opt<F extends Feature, T> = F extends keyof RequiredFeatures ? T : T | null;\n\n")
    w(ts_doc(["A permission a manifest can ask for."], ind))
    # ("net:<origin>" is a template type: `net:${string}`)
    w(ind + "export type Permission = %s;\n\n" % " | ".join(
        "`%s${string}`" % p["name"].split("<")[0] if "<" in p["name"] else json.dumps(p["name"]) for p in s["permissions"]))
    w(ts_doc(["The `name` of an error the API throws: one of its classes below (never the base)."], ind))
    w(ind + "export type ErrorName = %s;\n\n" % " | ".join(json.dumps(e["name"]) for e in s["thrown"]))
    if s["value"]:
        w(ts_doc(wrap("A structured value: " + s["value"]["doc"]) + ["", "Limits: at most %d arrays and objects inside "
                 "each other, and %d bytes as JSON text." % (s["value"]["depth"], s["value"]["bytes"]),
                 "Give it a `type` alias rather than an `interface` for your own shapes: TypeScript lets a type alias, not "
                 "an interface, stand for an object of string keys."], ind))
        w(ind + "export type Value = null | boolean | number | string | readonly Value[] | { readonly [key: string]: Value };\n\n")
        w(ts_doc(["The mod's declared settings by id, each with its value's type: empty here. A mod's `longshot-env.d.ts`",
                  "(written by `longshot-mod types` from mod.json's `settings`) adds them, and `settings.get`, `settings.set`",
                  "and `useSetting` are typed from it."], ind))
        w(ind + "export interface ModSettings {}\n\n")
        w(ts_doc(["A declared setting's id: one of {@link ModSettings}' keys, or any string while the mod has none."], ind))
        w(ind + "export type SettingId = [keyof ModSettings] extends [never] ? string : Extract<keyof ModSettings, string>;\n\n")
        w(ts_doc(["A declared setting's value: its type in {@link ModSettings}, or a {@link Value}."], ind))
        w(ind + "export type SettingValue<K> = K extends keyof ModSettings ? ModSettings[K] : Value;\n\n")
        w(ts_doc(["A keybind setting's value: a key's name (`\"F6\"`) and a controller button's (`\"ZL\"`), each null when",
                  "not bound."], ind))
        w(ind + "export type KeybindValue = { readonly key: string | null; readonly pad: string | null };\n\n")
        w(ts_doc(["A screen effect's params (`gfx.effect`, `Effect.set`): each a member of the shader's params block by name,",
                  "a number for a `float` and a list of 2 to 4 numbers for a `vec2` to `vec4`."], ind))
        w(ind + "export type EffectParams = { readonly [name: string]: number | readonly number[] };\n\n")
        w(ts_doc(["What `gfx.effect` takes: the GLSL file in the mod's folder (compiled beside it by `longshot-mod shaders`),",
                  "where it runs (`afterUpscale` when left out), and its params' first values (0 when left out)."], ind))
        w(ind + "export type EffectOptions = { readonly shader: string; readonly at?: EffectPoint; readonly params?: "
                "EffectParams };\n\n")
    w(ts_doc(["What an event's `on()` returns. `off()` ends it, and so does leaving a `using` block (the same",
              "function as `[Symbol.dispose]`); calling it twice does nothing. Stopping a mod ends them all (spec 7.6)."],
             ind))
    w(ind + "export interface Subscription {\n" + ind + "  off(): void;\n" + ind + "  [Symbol.dispose](): void;\n"
      + ind + "}\n\n")
    w(ts_doc(["An event of the game, such as `frame` and `update` of \"longshot/game\". Listeners are called in the",
              "mods' load order, then the order they subscribed in, each with its own copy of the payload."], ind))
    w(ind + "export interface Event<T> {\n")
    w(ts_doc(["Calls `listener` each time the event fires, from the next time on.", "",
              "@param listener Called with the event's payload.",
              "@param options None yet: a field this version does not have is an {@link ArgumentError}.",
              "@throws {PermissionError} {NotAvailableError} {ArgumentError} {LimitError}"], ind + "  "))
    w(ind + "  on(listener: (e: T) => void, options?: %s): Subscription;\n" % SUBSCRIBE_OPTIONS)
    w(ind + "}\n\n")
    w(ts_doc(["What a filter's function is given (spec 8.2): the record it filters, its fields writable but `Fixed`,",
              "and `cancel()`, which gives the game nothing this time and runs no later filter. Nested records are",
              "drafts too (`draft.left.x = 0`); a field cannot be added, removed or given a value of another type."], ind))
    w(ind + "export type DeepMutable<T> = T extends object ? { -readonly [K in keyof T]: DeepMutable<T[K]> } : T;\n")
    w(ind + "export type Draft<T, Fixed extends keyof T = never> = { readonly [K in Fixed]: T[K] } & "
      "DeepMutable<Omit<T, Fixed>> & {\n" + ind + "  cancel(): void;\n" + ind + "};\n\n")
    w(ts_doc(["What every handle has: `release()` ends it, and so does leaving a `using` block (the same function as",
              "`[Symbol.dispose]`); releasing twice does nothing, and anything else a released handle is asked throws",
              "{@link StaleHandleError}. Stopping a mod releases all of its own."], ind))
    w(ind + "export interface Handle {\n" + ind + "  release(): void;\n" + ind + "  [Symbol.dispose](): void;\n"
      + ind + "}\n\n")
    w(ts_doc(["An event whose `on()` takes a filter: the listener is called only with the payloads whose fields equal",
              "every field the filter gives (`spawned.on(fn, { type: \"Enemy_Octorok\" })`). Without one, with all."], ind))
    w(ind + "export interface FilteredEvent<T, F> {\n")
    w(ts_doc(["Calls `listener` each time the event fires with a payload the filter takes, from the next time on.", "",
              "@param listener Called with the event's payload.",
              "@param filter The payload's fields to match; left out, every payload.",
              "@throws {PermissionError} {NotAvailableError} {ArgumentError} {LimitError}"], ind + "  "))
    w(ind + "  on(listener: (e: T) => void, filter?: F): Subscription;\n")
    w(ind + "}\n\n")
    w(ts_doc(["An event that tells a listener only what its filter names, and nothing without one: the game watches only",
              "what some listener asked for (`flagChanged.on(fn, { flag: \"PlayerStatus.Life\" })`)."], ind))
    w(ind + "export interface WatchedEvent<T, F> {\n")
    w(ts_doc(["Calls `listener` each time the event fires with a payload the filter takes, from the next time on.", "",
              "@param listener Called with the event's payload.",
              "@param filter What to be told of: at least one of its fields given.",
              "@throws {PermissionError} {NotAvailableError} {ArgumentError} {LimitError}"], ind + "  "))
    w(ind + "  on(listener: (e: T) => void, filter: F): Subscription;\n")
    w(ind + "}\n\n")
    # handles: opaque objects whose only members are their methods
    if s["handles"]:
        w(ts_doc(["What tells one kind of handle from another in the types (it is not a property at run time)."], ind))
        w(ind + "const handleKind: unique symbol;\n\n")
    # error classes
    for e in s["errors"]:
        w(ts_doc(wrap(e["doc"]), ind))
        if e["base"]:
            w("%sexport class %s extends Error {\n%s  constructor(message?: string, options?: ErrorOptions);\n%s}\n\n"
              % (ind, e["name"], ind, ind))
            continue
        fields = "".join("%s  readonly %s: %s;\n" % (ind, f["name"],
                                                     "Permission" if f["name"] == "permission" else
                                                     "Feature" if f["name"] == "feature" else "string")
                         for f in e["fields"])
        opts = "ErrorOptions" + ("" if not e["fields"] else " & { %s }" % "; ".join(
            "readonly %s?: %s" % (f["name"], "Permission" if f["name"] == "permission" else
                                  "Feature" if f["name"] == "feature" else "string") for f in e["fields"]))
        w("%sexport class %s extends %s {\n%s  readonly name: %s;\n%s%s  constructor(message?: string, options?: %s);\n%s}\n\n"
          % (ind, e["name"], s["error_base"], ind, json.dumps(e["name"]), fields, ind, opts, ind))
    # interfaces: written once, each binding a const of its type in its module
    for it in s["interfaces"]:
        w(ts_doc(wrap(it["doc"]) + ["", "Bound as %s: each is an object with these functions (no `this`: they may be "
                                    "taken off it)." % ", ".join("`%s`" % b for b in it["bindings"]),
                                    "", "@since %s" % it["since"]], ind))
        w(ind + "export interface %s {\n" % it["name"])
        for f in it["functions"]:
            extra = [x for x in fn_extra(f)] + ["@feature `<binding>.%s` (`%s.%s`...)" % (f["name"], it["bindings"][0],
                                                                                       f["name"])]
            w(ts_doc(doc_lines(f, extra), ind + "  "))
            w("%s  %s;\n" % (ind, fn_sig(f)))
        w(ind + "}\n\n")
    # units, enums, records
    # handles: opaque objects whose only members are their methods and events (a mod's resource also has Handle's)
    for h in s["handles"]:
        what = (["", "A handle of the game's: an object with no data of its own, only these members (a method of its "
                 "module is the same as that function with the handle first). It is not data: it cannot be stored or "
                 "sent as a `value`."] if not h["release"] else [])
        w(ts_doc(wrap(h["doc"]) + what + ["", "@since %s" % h["since"]], ind))
        w(ind + "export interface %s%s {\n" % (h["name"], " extends Handle" if h["own_release"] else ""))
        w(ind + "  readonly [handleKind]: %s;\n" % json.dumps(h["name"]))
        for f in h["functions"]:
            if f["name"] == h["release"]:
                continue
            w(ts_doc(doc_lines(f, fn_extra(f)), ind + "  "))
            w("%s  %s;\n" % (ind, fn_sig(f)))
        for f in h["methods"]:
            g = dict(f, params=f["params"][1:])
            w(ts_doc(doc_lines(f, ["The same as `%s(%s, ...)` of `%s`." % (f["path"], f["params"][0]["name"],
                                                                         f["path"].rsplit(".", 1)[0])]
                               + fn_extra(g)), ind + "  "))
            w("%s  %s;\n" % (ind, fn_sig(g)))
        if h["dispose"]:
            w(ts_doc(["The same as `%s()`: `using` ends it at the end of its block." % h["dispose"].rsplit(".", 1)[-1]],
                     ind + "  "))
            w(ind + "  [Symbol.dispose](): void;\n")
        for e in h["events"]:
            w(ts_doc(doc_lines(e, ["Fires at the `%s` phase on the %s thread, #%d in its order." % (
                e["phase"], e["thread"], e["order"])]), ind + "  "))
            w("%s  readonly %s: Event<%s>;\n" % (ind, e["name"], e["payload"]))
        w(ind + "}\n\n")
    for u in s["units"]:
        w(ts_doc(wrap(u["doc"]) + ["", "@since %s" % u["since"]], ind))
        w("%sexport type %s = number;\n\n" % (ind, u["name"]))
    for e in s["enums"]:
        lines = wrap(e["doc"]) + [""] + ["- `%s`: %s" % (v["name"], " ".join(v["doc"].split())) for v in e["values"]] \
            + ["", "@since %s" % e["since"]]
        w(ts_doc(lines, ind))
        w(ind + "export type %s = %s;\n\n" % (e["name"], " | ".join(json.dumps(v["name"]) for v in e["values"])))
    for r in s["records"]:
        w(ts_doc(wrap(r["doc"]) + ["", "@since %s" % r["since"]], ind))
        if not r["fields"]:
            w(ind + "export interface %s {}\n\n" % r["name"])
            continue
        w(ind + "export interface %s {\n" % r["name"])
        for f in r["fields"]:
            extra = ["Feature: `%s` (null on a build without it)." % f["feature"]] if f["feature"] else []
            w(ts_doc(wrap(f["doc"]) + extra + (["@since %s" % f["since"]] if f["since"] != r["since"] else []),
                     ind + "  "))
            w("%s  readonly %s%s: %s;\n" % (ind, f["name"], "?" if r["options"] else "",
                                            ts_type(f["type"], f["feature"])))
        w(ind + "}\n\n")
    w("}\n\n")

    # ---- the other modules ----
    for m in s["modules"][1:]:
        if m["reserved"] or m["js"]:
            continue
        ns = next(n for n in s["namespaces"] if n["name"] == m["ns"])
        names = set()

        root_types = {"Value", "Subscription", "ModSettings", "SettingId", "SettingValue", "KeybindValue", "Feature",
                      "EffectOptions", "EffectParams"} \
            | {x["name"] for x in s["records"] + s["enums"] + s["units"]} | {h["name"] for h in s["handles"]}

        def collect(n):
            if n["implements"]:
                names.add(n["implements"])
            for f in n["functions"]:
                if f["interface"]:
                    continue
                if f["ts"]:   # (a signature of the schema's own: the shared types it names)
                    names.update(w_ for w_ in re.findall(r"[A-Za-z_][A-Za-z0-9_]*", f["ts"]) if w_ in root_types)
                    continue
                for p in f["params"]:
                    if p["ts"]:
                        names.update(w_ for w_ in re.findall(r"[A-Za-z_][A-Za-z0-9_]*", p["ts"]) if w_ in root_types)
                for p in f["params"]:
                    ts_type_names(p["type"], names)
                if f["returns"]:
                    ts_type_names(f["returns"]["type"], names)
            for e in n["events"]:
                names.update(("WatchedEvent" if e["filter_required"] else "FilteredEvent", e["payload"], e["filter"])
                             if e["filter"] else ("Event", e["payload"]))
            for x in n["filters"]:
                names.update(("Draft", "Subscription", FILTER_OPTIONS, x["draft"]))
            for c in n["constants"]:
                ts_type_names(c["type"], names)
        collect(ns)
        if ns.get("ts_types"):   # (the shared types its own declarations name)
            code = re.sub(r"/\*.*?\*/", "", ns["ts_types"], flags=re.S)
            names.update(w_ for w_ in re.findall(r"[A-Za-z_][A-Za-z0-9_]*", code) if w_ in root_types)
        children = [n for n in s["namespaces"] if n["parent"] == ns["name"]]
        # (a namespace nested in a child, storage.save.flags: a member of its parent's type, bound() below)
        grandchildren = {c["name"]: [n for n in s["namespaces"] if n["parent"] == c["name"]] for c in children}
        for c in children:
            collect(c)
            for g in grandchildren[c["name"]]:
                collect(g)
        w(ts_doc(wrap(ns["doc"]) + ["", "@feature %s" % ns["name"], "@since %s" % ns["since"]], ""))
        w('declare module %s {\n' % json.dumps(m["name"]))
        if names:
            w('%simport type { %s } from "longshot";\n\n' % (ind, ", ".join(sorted(names))))
        if ns.get("ts_types"):
            w("".join(ind + line + "\n" if line else "\n" for line in ns["ts_types"].strip("\n").split("\n")) + "\n")

        def members(n, indent):
            for c in n["constants"]:
                w(ts_doc(doc_lines(c, []), indent))
                w("%sexport const %s: %s;\n\n" % (indent, c["name"], json.dumps(c["value"]) if c["value"] is not None
                                                  else "Readonly<%s>" % ts_type(c["type"])))
            for f in n["functions"]:
                w(ts_doc(doc_lines(f, fn_extra(f)), indent))
                w("%sexport function %s;\n\n" % (indent, fn_sig(f)))
            for e in n["events"]:
                w(ts_doc(doc_lines(e, ev_extra(e)), indent))
                w("%sexport const %s: %s;\n\n" % (indent, e["name"], ev_type(e)))
            for x in n["filters"]:
                fixed = " | ".join(json.dumps(r) for r in x["readonly"]) or "never"
                w(ts_doc(doc_lines(x, ["A filter: `filter` is called with a draft of {@link %s} at the `%s` phase, #%d in "
                                       "its order." % (x["draft"], x["phase"], x["order"]),
                                       "@permission %s" % x["permission"], "@feature %s" % x["feature"],
                                       "@param filter Changes the draft; returns nothing.",
                                       "@param options `exclusive`: take the claim `%s` and run last." % x["claim"]
                                       if x["claim"] else "@param options Nothing may be exclusive here.",
                                       "@throws {PermissionError} {NotAvailableError} {ArgumentError} {LimitError}"
                                       + (" {ClaimError}" if x["claim"] else "")]), indent))
                w("%sexport function %s(filter: (draft: Draft<%s, %s>) => void, options?: %s): Subscription;\n\n"
                  % (indent, x["name"], x["draft"], fixed, FILTER_OPTIONS))
        def bound(n, indent):
            """A namespace that implements an interface: a const of that type, with its own members beside"""
            own = [f for f in n["functions"] if not f["interface"]]
            nested = grandchildren.get(n["name"], [])
            if not own and not n["events"] and not n["constants"] and not nested:
                w("%sexport const %s: %s;\n\n" % (indent, n["member"], n["implements"]))
                return
            w("%sexport const %s: %s & {\n" % (indent, n["member"], n["implements"]))
            for c in n["constants"]:
                w(ts_doc(doc_lines(c, []), indent + "  "))
                w("%s  readonly %s: %s;\n" % (indent, c["name"], json.dumps(c["value"]) if c["value"] is not None
                                               else "Readonly<%s>" % ts_type(c["type"])))
            for f in own:
                w(ts_doc(doc_lines(f, fn_extra(f)), indent + "  "))
                w("%s  %s;\n" % (indent, fn_sig(f)))
            for e in n["events"]:
                w(ts_doc(doc_lines(e, ev_extra(e)), indent + "  "))
                w("%s  readonly %s: %s;\n" % (indent, e["name"], ev_type(e)))
            for g in nested:   # (its own nested namespaces: an object type of their functions)
                if g["events"] or g["constants"] or g["filters"] or g["implements"]:
                    raise SystemExit("modapi schema: %s: a namespace nested twice has functions only" % g["name"])
                w(ts_doc(wrap(g["doc"]) + ["", "@feature %s" % g["name"], "@since %s" % g["since"]], indent + "  "))
                w("%s  readonly %s: {\n" % (indent, g["member"]))
                for f in g["functions"]:
                    w(ts_doc(doc_lines(f, fn_extra(f)), indent + "    "))
                    w("%s    %s;\n" % (indent, fn_sig(f)))
                w("%s  };\n" % indent)
            w("%s};\n\n" % indent)

        members(ns, ind)
        for c in children:
            w(ts_doc(wrap(c["doc"]) + ["", "@feature %s" % c["name"], "@since %s" % c["since"]], ind))
            if c["implements"]:
                bound(c, ind)
                continue
            w("%sexport namespace %s {\n" % (ind, c["member"]))
            members(c, ind + "  ")
            w("%s}\n\n" % ind)
        w(ts_doc(["The module's namespace object, frozen: `import %s from %s`." % (ns["member"], json.dumps(m["name"]))],
                 ind))
        own = [c["name"] for c in ns["constants"]] + [f["name"] for f in ns["functions"]] \
            + [e["name"] for e in ns["events"]] + [x["name"] for x in ns["filters"]] + [c["member"] for c in children]
        w("%sconst namespace: {\n%s%s};\n%sexport default namespace;\n"
          % (ind, "".join("%s  readonly %s: typeof %s;\n" % (ind, x, x) for x in own), ind, ind))
        w("}\n\n")
    # ---- the modules the host ships as JavaScript: their hand-written declarations ----
    for rel in sorted({m["types"] for m in s["modules"] if m["types"]}):
        w("// ---- %s (hand-written, included by modapi/generate.py) ----\n\n" % rel)
        w((ROOT / rel).read_text(encoding="utf-8").replace("\r\n", "\n").rstrip("\n") + "\n\n")
    # ---- the system mods' exports (assets/modding/docs/mods-together.md#system-mods-as-libraries): each library system mod's
    # published declarations, its mod.d.ts as longshot-mod types wrote it, so a mod that depends on "system/<name>"
    # has its types from @longshot/api, with no portal and no path to a checkout or a game folder ----
    for d in sorted((ROOT / "assets" / "modding" / "system").glob("*/mod.d.ts")):
        rel = d.relative_to(ROOT).as_posix()
        w("// ---- %s (system/%s's exports, written by longshot-mod types; included by modapi/generate.py) ----\n\n"
          % (rel, d.parent.name))
        w(d.read_text(encoding="utf-8").replace("\r\n", "\n").rstrip("\n") + "\n\n")
    # (no blank line before a closing brace)
    return re.sub(r"\n\n+( *\})", r"\n\1", "".join(o)).rstrip("\n") + "\n"


# ---- JSON for the fake game ----

def json_fn(f):
    return {"name": f["name"], "path": f["path"], "permission": f["permission"],
            "contexts": f["contexts"], "feature": f["feature"],
            "params": [{"name": p["name"], "type": p["type"], "variadic": p["variadic"],
                        "structured": p["structured"], "record": p["record"],
                        "optional": p["optional"]} for p in f["params"]],
            "returns": f["returns"]["type"] if f["returns"] else None,
            "async": f["async"], "callback": f["callback"], "subscribes": f["subscribes"],
            "cache": f["cache"],
            "unknownName": ({"list": f["unknown_name"]["list"], "param": f["unknown_name"]["index"]}
                            if f["unknown_name"] else None),
            "throws": f["throws"], "interface": f["interface"], "handle": f["handle"], "method": f["method"],
            "dispose": f["dispose"]}


def emit_json(s):
    data = {
        "generated": "modapi/generate.py from modapi/schema/*.toml; do not edit",
        "schemaSha256": s["hash"],
        "version": s["version"],
        "modules": [{"name": m["name"], "namespace": m["ns"], "reserved": m["reserved"], "js": bool(m["js"]),
                     "source": m["js"]} for m in s["modules"]],
        "contexts": [c["name"] for c in s["contexts"]],
        "threads": [t["name"] for t in s["threads"]],
        "phases": [{"name": p["name"], "thread": p["thread"]} for p in s["phases"]],
        "errors": [{"name": e["name"], "base": e["base"], "fields": [f["name"] for f in e["fields"]]}
                   for e in s["errors"]],
        "value": {"depth": s["value"]["depth"], "bytes": s["value"]["bytes"]} if s["value"] else None,
        "permissions": [{"name": p["name"], "risk": p["risk"], "told": p["told"], "since": p["since"],
                         "host": p.get("host"), "system": p["system"]} for p in s["permissions"]],
        "features": s["features"],
        "units": [{"name": u["name"], "of": u["of"]} for u in s["units"]],
        "enums": [{"name": e["name"], "values": [v["name"] for v in e["values"]]} for e in s["enums"]],
        "interfaces": [{"name": it["name"], "functions": [f["name"] for f in it["functions"]],
                        "bindings": it["bindings"]} for it in s["interfaces"]],
        "handles": [{"name": h["name"], "release": h["release"],
                     "functions": [json_fn(f) for f in h["functions"]],
                     "events": [{"name": e["name"], "path": e["path"], "permission": e["permission"],
                                 "phase": e["phase"], "order": e["order"], "payload": e["payload"]}
                                for e in h["events"]],
                     "methods": [{"name": f["name"], "path": f["path"]} for f in h["methods"]],
                     "dispose": h["dispose"]} for h in s["handles"]],
        "records": [{"name": r["name"], "options": r["options"],
                     "fields": [{"name": f["name"], "type": f["type"], "feature": f["feature"]} for f in r["fields"]]}
                    for r in s["records"]],
        "namespaces": [{
            "name": n["name"],
            "module": n["module"],
            "parent": n["parent"],
            "member": n["member"],
            "implements": n["implements"],
            "constants": [{"name": c["name"], "path": c["path"], "type": c["type"], "value": c["value"]}
                          for c in n["constants"]],
            "functions": [json_fn(f) for f in n["functions"]],
            "filters": [{"name": x["name"], "path": x["path"], "permission": x["permission"], "phase": x["phase"],
                         "order": x["order"], "draft": x["draft"], "readonly": x["readonly"], "claim": x["claim"],
                         "feature": x["feature"]} for x in n["filters"]],
            "events": [{"name": e["name"], "path": e["path"], "permission": e["permission"], "phase": e["phase"],
                        "order": e["order"], "payload": e["payload"], "feature": e["feature"], "scope": e["scope"],
                        "filter": e["filter"], "filterRequired": e["filter_required"]} for e in n["events"]],
        } for n in s["namespaces"]],
        # (the write rules, as host/modapi/writes.c applies them: lib/services.js applies these)
        "writes": {
            "writable": [{"kind": k["kind"], "min": k["min"], "max": k["max"]} for k in s["writes"]["writable"]],
            "deny": [e["flag"] for e in s["writes"]["deny"]],
            "ranges": [{"flag": r["flag"], "field": r["field"], "min": r["min"], "max": r["max"],
                        "maxFlag": r["maxFlag"], "maxField": r["maxField"]} for r in s["writes"]["ranges"]],
        },
    }
    return json.dumps(data, indent=1, ensure_ascii=False) + "\n"


# ---- Markdown ----

def md_header(s, title):
    return ("<!-- Generated by modapi/generate.py from the modding API's schema, the .toml files in modapi/schema/\n"
            "     schema sha256 %s\n"
            "     Do not edit: change the schema and run python -I modapi/generate.py (assets/modding/docs/api-schema.md). -->\n\n"
            "# %s\n\n" % (s["hash"], title))


def md_anchor(text_):
    return re.sub(r"[^a-z0-9 -]", "", text_.lower()).replace(" ", "-")


def local_name(n, member):
    """A member's name as its module's code writes it: `state`, `flags.get`"""
    return member if n["parent"] is None else n["member"] + "." + member


def md_sig(n, f):
    params = ", ".join(("...%s: %s" % (p["name"], type_text(p["type"]))) if p["variadic"]
                       else "%s%s: %s" % (p["name"], "?" if p["optional"] else "", type_text(p["type"]))
                       for p in f["params"])
    ret = type_text(f["returns"]["type"]) if f["returns"] else "void"
    if f["async"]:
        ret = "Promise<%s>" % ret
    return "%s(%s) -> %s" % (local_name(n, f["name"]), params, ret)


def md_type_link(t):
    k = t["kind"]
    if k == "optional":
        return md_type_link(t["of"]) + "?"
    if k == "list":
        return "list<%s>" % md_type_link(t["of"])
    if k in ("record", "enum", "unit", "handle"):
        return "[%s](#%s)" % (t["name"], md_anchor("%s (%s)" % (t["name"], k)))
    if k == "feature":
        return "[`feature`](#features)"
    if k == "value":
        return "[`value`](#values)"
    if k == SUBSCRIPTION:
        return "[`Subscription`](#subscription)"
    if k == CALLBACK:
        return "[`callback`](#callbacks)"
    return "`%s`" % k


def emit_reference(s):
    o = [md_header(s, "Modding API reference, version %s" % s["version"])]
    w = o.append
    w("Everything a mod's script can import, made from the schema; [the author's guide](scripting.md) explains how\n"
      "to write a mod and the [permission table](permissions.md) what each permission tells the player. While the API is 0.x,\n"
      "a minor version may break (the spec's 14.1). Types are written in the schema's neutral notation: `int` is a\n"
      "whole number within ±2^53, `T?` is \"T or nothing\" (`null` in JavaScript), `...name: value` is any number of\n"
      "values.\n\n")
    w("The API is reached only by import: there is no global. Each module has named exports and a default export, its\n"
      "frozen namespace object, so `import { info } from \"longshot/log\"` and `import log from \"longshot/log\"` both work.\n"
      "A module's exports are the same on every game build: a member whose feature a build lacks is there, and throws\n"
      "`NotAvailableError` when called. (Lua, after 1.0, gets the same tables: `require(\"longshot.game\")`.)\n\n")
    w("Every function also throws `ContextError` when called where it may not be, and `ArgumentError` for a wrong\n"
      "argument; one with a permission throws `PermissionError`, and one outside the module `longshot` `NotAvailableError`\n"
      "on a build without its feature. Any call can throw `HostError`, which is a bug in Longshot. A `number` is always\n"
      "finite: NaN and the infinities are refused as arguments and never returned (and `-0` may come back as `0`).\n\n")
    w("## Contents\n\n")
    for m in s["modules"]:
        if not m["reserved"]:
            w("- [%s](#%s)\n" % (m["name"], md_anchor(m["name"])))
    w("- [Writes](#writes)\n- [Types](#types)\n%s- [Errors](#errors)\n- [Phases](#phases)\n- [Features](#features)\n"
      "- [Reserved modules](#reserved-modules)\n\n" % ("- [Values](#values)\n" if s["value"] else ""))
    for m in s["modules"]:
        if m["reserved"]:
            continue
        if m["js"]:
            w("## %s\n\n" % m["name"])
            w(" ".join(m["doc"].split()) + "\n\n")
            w("JavaScript Longshot ships (`%s`), not schema functions: its exports and their rules are in\n[%s](%s), and "
              "their types in `%s`, included in `@longshot/api`.\n\n" % (m["js"], m["guide"], m["guide"], m["types"]))
            if m["permissions"]:
                w("Permissions its members check: %s.\n\n" % ", ".join("`%s`" % p for p in m["permissions"]))
            if m["features"]:
                w("Features (`has()`): %s.\n\n" % ", ".join("`%s`" % f for f in m["features"]))
            continue
        ns_list = [n for n in s["namespaces"] if n["module"] == m["name"]]
        top = ns_list[0]
        w("## %s\n\n" % m["name"])
        w("```js\nimport %s from %s;\n```\n\n" % (top["member"] if m["name"] != ROOT_MODULE else "* as longshot",
                                                 json.dumps(m["name"])))
        w(" ".join(top["doc"].split()) + " Since %s.\n\n" % top["since"])
        exports = [name for name, _, _ in module_exports(s, m)]
        w("Exports: %s, and `default`.\n\n" % ", ".join("`%s`" % x for x in exports))
        for n in ns_list:
            if n is not top:
                w("### %s\n\n" % n["member"])
                w("A namespace: `%s` and its members. %s Since %s. Feature `%s`.\n\n"
                  % (n["member"], " ".join(n["doc"].split()), n["since"], n["name"]))
                if n["implements"]:
                    it = next(x for x in s["interfaces"] if x["name"] == n["implements"])
                    w("A [%s](#%s): %s, each with its own feature (`%s.%s`...).\n\n"
                      % (it["name"], md_anchor(it["name"] + " (interface)"),
                         ", ".join("`%s.%s()`" % (n["member"], f["name"]) for f in it["functions"]),
                         n["name"], it["functions"][0]["name"]))
            for c in n["constants"]:
                w("### %s\n\n" % local_name(n, c["name"]))
                if c["value"] is not None:
                    w("`%s` = `%s`. %s Since %s.\n\n" % (type_text(c["type"]), c["value"], " ".join(c["doc"].split()),
                                                         c["since"]))
                else:
                    w("A constant %s, frozen. %s Since %s.\n\n" % (md_type_link(c["type"]), " ".join(c["doc"].split()),
                                                                   c["since"]))
            for f in n["functions"]:
                if f["interface"]:
                    continue
                w("### %s()\n\n" % local_name(n, f["name"]))
                w("```\n%s\n```\n\n" % md_sig(n, f))
                w(" ".join(f["doc"].split()) + "\n\n")
                rows = [("Permission", "`%s`" % f["permission"]),
                        ("Context", ", ".join("`%s`" % c for c in f["contexts"])), ("Since", f["since"])]
                if f["feature"]:
                    rows.append(("Feature", "`%s`" % f["feature"]))
                for p in f["params"]:
                    rows.append(("`%s%s`" % ("..." if p["variadic"] else "", p["name"]),
                                 "%s: %s" % ("`value`" if p["variadic"] else md_type_link(p["type"]),
                                             " ".join(p["doc"].split()))))
                if f["returns"]:
                    rows.append(("Returns", "%s%s: %s" % ("a Promise of " if f["async"] else "",
                                                          md_type_link(f["returns"]["type"]),
                                                          " ".join(f["returns"]["doc"].split()))))
                if f["async"]:
                    rows.append(("Settles", "at the next [`acquire`](#phases) phase after the answer is known, its "
                                 "continuations under that callback's budget ([async functions](#async-functions))"))
                if f["cache"]:
                    rows.append(("Result", "frozen; the same object for every call within one game frame"))
                rows.append(("Throws", ", ".join("`%s`" % e for e in f["throws"])))
                w("| | |\n|---|---|\n" + "".join("| %s | %s |\n" % r for r in rows) + "\n")
            for e in n["events"]:
                w("### %s\n\n" % local_name(n, e["name"]))
                if e["filter"] and e["filter_required"]:
                    w("```\n%s.on(listener: (e: %s) => void, filter: %s) -> Subscription\n```\n\n"
                      % (local_name(n, e["name"]), e["payload"], e["filter"]))
                    w("A [watched event](#watchedevent)%s: the listener gets only the payloads equal to each field of its "
                      "%s, which it must give. " % (", fired for each mod on its own" if e["scope"] == "mod" else "",
                                                     md_type_link({"kind": "record", "name": e["filter"]}))
                      + " ".join(e["doc"].split()) + "\n\n")
                elif e["filter"]:
                    w("```\n%s.on(listener: (e: %s) => void, filter?: %s) -> Subscription\n```\n\n"
                      % (local_name(n, e["name"]), e["payload"], e["filter"]))
                    w("A [filtered event](#filteredevent)%s: the listener gets only the payloads equal to each field of its "
                      "%s. " % (", fired for each mod on its own" if e["scope"] == "mod" else "",
                                md_type_link({"kind": "record", "name": e["filter"]})) + " ".join(e["doc"].split()) + "\n\n")
                else:
                    w("```\n%s.on(listener: (e: %s) => void, options?: %s) -> Subscription\n```\n\n"
                      % (local_name(n, e["name"]), e["payload"], SUBSCRIBE_OPTIONS))
                    w("An [event](#event)%s. " % (", fired for each mod on its own" if e["scope"] == "mod" else "")
                      + " ".join(e["doc"].split()) + "\n\n")
                rows = [("Phase", "[`%s`](#phases), the %s thread, #%d in its order" % (e["phase"], e["thread"], e["order"])),
                        ("Permission", "`%s`" % e["permission"]), ("Feature", "`%s`" % e["feature"]),
                        ("Payload", md_type_link({"kind": "record", "name": e["payload"]})), ("Since", e["since"]),
                        ("on() throws", ", ".join("`%s`" % x for x in (["PermissionError"] if e["permission"] != "none"
                                                                        else []) + ["NotAvailableError", "ArgumentError",
                                                                                    "LimitError"]))]
                w("| | |\n|---|---|\n" + "".join("| %s | %s |\n" % r for r in rows) + "\n")
            for x in n["filters"]:
                w("### %s()\n\n" % local_name(n, x["name"]))
                fixed = ", ".join("`%s`" % r for r in x["readonly"])
                w("```\n%s(filter: (draft: Draft<%s>) => void, options?: %s) -> Subscription\n```\n\n"
                  % (local_name(n, x["name"]), x["draft"], FILTER_OPTIONS))
                w("A [filter](#filter). " + " ".join(x["doc"].split()) + "\n\n")
                rows = [("Phase", "[`%s`](#phases), the %s thread, #%d among its filters" % (x["phase"], x["thread"],
                                                                                         x["order"])),
                        ("Permission", "`%s`" % x["permission"]), ("Feature", "`%s`" % x["feature"]),
                        ("Draft", md_type_link({"kind": "record", "name": x["draft"]}) +
                         (" (fixed: %s)" % fixed if fixed else "")),
                        ("Exclusive", "takes the claim `%s`" % x["claim"] if x["claim"] else "no"),
                        ("Since", x["since"]),
                        ("Throws", ", ".join("`%s`" % e for e in ["PermissionError", "NotAvailableError", "ArgumentError",
                                                                  "LimitError"] + (["ClaimError"] if x["claim"] else [])))]
                w("| | |\n|---|---|\n" + "".join("| %s | %s |\n" % r for r in rows) + "\n")
    wr = s["writes"]
    writers = ["`%s()` (`%s`)" % (local_name(n, f["name"]), n["module"]) for n in s["namespaces"] for f in n["functions"]
               if f["path"] in (WRITES_NS + ".set", WRITES_SETTER)]
    w("## Writes\n\nThe rules every write keeps (%s), checked at the call in this order: a flag on the deny list is\n"
      "refused (`WriteRefusedError`, reason `deny`); outside play the call returns `false` and writes nothing; a name\n"
      "this build lacks is `UnknownNameError` (for `player.set`, `false`); a flag of a kind not listed below is refused\n"
      "(`WriteRefusedError`, reason `kind`); and a value outside its kind's values or its range is `ArgumentError`, never\n"
      "clamped. `player.set` checks every field first and writes all of them or none.\n\n"
      "**When a write lands.** A write that passed is made after the frame's `update` listeners have run, at the same\n"
      "acquire phase, in the order the calls were made (a later write of the same flag wins). So every read within a\n"
      "frame sees that frame's state (`state()` records are the frame's snapshot, and `flags.get` the value before the\n"
      "writes), and a write takes effect by the next frame. [Writes](writes.md) explains the rules and what a write\n"
      "means for a save.\n\n" % ", ".join(writers))
    w("### Kinds a mod may write\n\n| Kind | Values | Since | How |\n|---|---|---|---|\n")
    for k in wr["writable"]:
        w("| `%s` | %d to %d | %s | %s |\n" % (k["kind"], k["min"], k["max"], k["since"], " ".join(k["doc"].split())))
    w("\n### Flags no mod writes\n\n| Flag | Since | Why |\n|---|---|---|\n")
    for e in wr["deny"]:
        w("| `%s` | %s | %s |\n" % (e["flag"], e["since"], " ".join(e["doc"].split())))
    w("\n### Ranges\n\n| Flag | Player field | Values | Since | Why |\n|---|---|---|---|---|\n")
    for r in wr["ranges"]:
        bound = "%d to %d" % (r["min"], r["max"])
        if r["maxFlag"]:
            bound = "%d to `%s` (`%s`) now, at most %d" % (r["min"], r["maxFlag"], r["maxField"], r["max"])
        w("| `%s` | %s | %s | %s | %s |\n" % (r["flag"], "`%s`" % r["field"] if r["field"] else "", bound, r["since"],
                                             " ".join(r["doc"].split())))
    w("\n")
    w("## Types\n\nExported by the module `longshot` as TypeScript types.\n\n")
    w("### Event\n\nAn event's object: `on(listener, options?)` calls `listener` with the payload each time the event fires,\n"
      "from the next time on, and returns a [Subscription](#subscription). Listeners run in the mods' load order, then in\n"
      "the order they subscribed, each with its own copy of the payload. `options` is a [%s](#%s).\n\n"
      % (SUBSCRIBE_OPTIONS, md_anchor(SUBSCRIBE_OPTIONS + " (record)")))
    w("### FilteredEvent\n\nAn event whose `on(listener, filter?)` takes a filter record in place of the options: the "
      "listener is\ncalled only with the payloads whose fields equal every field the filter gives (a field left out "
      "matches any\nvalue). The filter is checked at `on()`, as an options record is.\n\n")
    w("### WatchedEvent\n\nA filtered event whose filter is not optional: `on(listener, filter)` without one, or with "
      "none of its\nfields given, is an ArgumentError. The game watches only what some listener named, so such an "
      "event costs\nnothing for what nobody asked about.\n\n")
    w("### Subscription\n\nWhat `on()` returns, and a function that takes a callback (a timer): `off()` ends the\n"
      "subscription, and so does leaving a `using` block (its `[Symbol.dispose]` is the same function). Ending it twice does\n"
      "nothing; stopping a mod ends all of its own.\n\n")
    w("### Callbacks\n\nA `callback` parameter is a function of the mod's that Longshot calls later (a timer's) or at once\n"
      "(`dev.keep`'s `init`), with no argument, one callback at a time and under the callback budget, as a listener is. A\n"
      "function that returns a [Subscription](#subscription) keeps its callback until the subscription ends; any other lets\n"
      "it go when it returns. Callbacks count among the mod's subscriptions (at most 1,024 at once).\n\n")
    w("### Async functions\n\nA function whose result is a `Promise<T>` answers later: its checks (where it runs, the\n"
      "permission, the feature, the arguments) are made at the call and throw there, then the Promise settles at the next\n"
      "[`acquire`](#phases) phase after the answer is known (a player's answer, a file), and what the mod does with it\n"
      "(`await`, `then`) runs then, under that callback's budget of 5 ms. Nothing blocks: the game's frame never waits\n"
      "for one. A Promise of a mod that stops is never settled. (Lua, after 1.0: such a call yields the calling\n"
      "coroutine until it settles.)\n\n")
    w("### Filter\n\nA filter's function gets a *draft*: the record it filters as a plain object whose fields it may change\n"
      "(not its fixed ones, and never by adding, removing or retyping a field: a value of the wrong type, or a throw,\n"
      "skips that filter for the frame and counts as a fault), with `cancel()`. Filters chain in the mods' load order,\n"
      "each getting what the one before left; an exclusive one (its claim) runs last. `options` is a [%s](#%s).\n\n"
      % (FILTER_OPTIONS, md_anchor(FILTER_OPTIONS + " (record)")))
    for h in s["handles"]:
        w("### %s (handle)\n\n" % h["name"])
        if h["release"]:
            w("A handle: an object a call gives the mod, live until `%s()` (also its `[Symbol.dispose]`, so `using` works) or "
              "the mod's stop. A released handle's other members throw `StaleHandleError`. %s Since %s.\n\n"
              % (h["release"], " ".join(h["doc"].split()), h["since"]))
        else:
            w("A handle: an object a script holds, with no data of its own (it cannot be stored, compared by value or sent "
              "as a `value`), whose methods are its module's functions with the handle first. %s Since %s.\n\n"
              % (" ".join(h["doc"].split()), h["since"]))
        if h["methods"]:
            w("| Method | Same as |\n|---|---|\n")
            for f in h["methods"]:
                w("| `%s(%s)` | `%s()` |\n" % (f["name"], ", ".join(p["name"] for p in f["params"][1:]), f["path"]))
            if h["dispose"]:
                w("| `[Symbol.dispose]()` | `%s()`: `using` ends it |\n" % h["dispose"])
            w("\n")
        for f in h["functions"]:
            params = ", ".join("%s: %s" % (p["name"], type_text(p["type"])) for p in f["params"])
            w("#### %s.%s()\n\n```\n%s(%s) -> %s\n```\n\n" % (h["name"], f["name"], f["name"], params,
                                                               type_text(f["returns"]["type"]) if f["returns"] else "void"))
            w(" ".join(f["doc"].split()) + "\n\n")
            rows = [("Permission", "`%s`" % f["permission"]), ("Since", f["since"])]
            for p in f["params"]:
                rows.append(("`%s`" % p["name"], "%s: %s" % (md_type_link(p["type"]), " ".join(p["doc"].split()))))
            if f["returns"]:
                rows.append(("Returns", "%s: %s" % (md_type_link(f["returns"]["type"]),
                                                    " ".join(f["returns"]["doc"].split()))))
            rows.append(("Throws", ", ".join("`%s`" % e for e in f["throws"])))
            w("| | |\n|---|---|\n" + "".join("| %s | %s |\n" % r for r in rows) + "\n")
        for e in h["events"]:
            w("#### %s.%s\n\n```\n%s.on(listener: (e: %s) => void) -> Subscription\n```\n\n"
              % (h["name"], e["name"], e["name"], e["payload"]))
            w("An [event](#event) of this handle. %s Phase [`%s`](#phases), #%d in its order; payload %s. Since %s.\n\n"
              % (" ".join(e["doc"].split()), e["phase"], e["order"],
                 md_type_link({"kind": "record", "name": e["payload"]}), e["since"]))
    for it in s["interfaces"]:
        w("### %s (interface)\n\n" % it["name"])
        w("An interface: functions written once and bound by %s, each binding an object with the same members (in Lua, "
          "a table: `%s.%s(...)`, no `self`). %s Since %s.\n\n"
          % (", ".join("`%s`" % b for b in it["bindings"]), it["bindings"][0], it["functions"][0]["name"],
             " ".join(it["doc"].split()), it["since"]))
        for f in it["functions"]:
            params = ", ".join("%s: %s" % (p["name"], type_text(p["type"])) for p in f["params"])
            w("#### %s.%s()\n\n```\n%s(%s) -> %s\n```\n\n" % (it["name"], f["name"], f["name"], params,
                                                               type_text(f["returns"]["type"]) if f["returns"] else "void"))
            w(" ".join(f["doc"].split()) + "\n\n")
            rows = [("Permission", "`%s`" % f["permission"]),
                    ("Context", ", ".join("`%s`" % c for c in f["contexts"])), ("Since", f["since"]),
                    ("Feature", ", ".join("`%s.%s`" % (b, f["name"]) for b in it["bindings"]))]
            for p in f["params"]:
                rows.append(("`%s`" % p["name"], "%s: %s" % (md_type_link(p["type"]), " ".join(p["doc"].split()))))
            if f["returns"]:
                rows.append(("Returns", "%s: %s" % (md_type_link(f["returns"]["type"]),
                                                    " ".join(f["returns"]["doc"].split()))))
            rows.append(("Throws", ", ".join("`%s`" % e for e in f["throws"])))
            w("| | |\n|---|---|\n" + "".join("| %s | %s |\n" % r for r in rows) + "\n")
    for u in s["units"]:
        w("### %s (unit)\n\n" % u["name"])
        w("A unit: %s `%s`. %s Since %s.\n\n" % ("an" if u["of"] == "int" else "a", u["of"], " ".join(u["doc"].split()),
                                                  u["since"]))
    for e in s["enums"]:
        w("### %s (enum)\n\n" % e["name"])
        w("An enum: one of these strings. %s Since %s.\n\n" % (" ".join(e["doc"].split()), e["since"]))
        w("| Value | Meaning |\n|---|---|\n" + "".join("| `%s` | %s |\n" % (v["name"], " ".join(v["doc"].split()))
                                                    for v in e["values"]) + "\n")
    for r in s["records"]:
        w("### %s (record)\n\n" % r["name"])
        w("%s %s Since %s.\n\n" % ("An options record: every field may be left out." if r["options"] else "A record.",
                                   " ".join(r["doc"].split()), r["since"]))
        if not r["fields"]:
            continue
        w("| Field | Type | Meaning | Feature |\n|---|---|---|---|\n")
        for f in r["fields"]:
            w("| `%s` | %s | %s | %s |\n" % (f["name"], md_type_link(f["type"]), " ".join(f["doc"].split()),
                                           "`%s` (null without it)" % f["feature"] if f["feature"] else ""))
        w("\n")
    if s["value"]:
        w("## Values\n\nA `value` parameter or result (other than log's parts, which take anything and print it) is "
          "structured data. %s\n\n| Limit | |\n|---|---|\n| Depth | at most %d arrays and objects inside each other |\n"
          "| Size | at most %d bytes as JSON text (UTF-8) |\n\n" % (" ".join(s["value"]["doc"].split()),
                                                                 s["value"]["depth"], s["value"]["bytes"]))
    w("## Errors\n\nClasses of the module `longshot`, each made in the mod's own interpreter, so `instanceof` works within a\n"
      "mod; an error's `name` is its class's. Every one extends `%s`, which extends `Error`.\n\n" % s["error_base"])
    w("| Error | When | Fields |\n|---|---|---|\n")
    for e in s["errors"]:
        w("| `%s` | %s | %s |\n" % (e["name"], " ".join(e["doc"].split()),
                                   "; ".join("`%s`: %s" % (f["name"], " ".join(f["doc"].split())) for f in e["fields"])))
    w("\n## Phases\n\nWhere in the frame script runs (the spec's 7.4). Within a phase, events fire in their order, each "
      "to every\nsubscribed mod in load order, one callback at a time.\n\n| Phase | Thread | Events | Where |\n|---|---|---|---|\n")
    for p in s["phases"]:
        evs = sorted([e for n in s["namespaces"] for e in n["events"] if e["phase"] == p["name"]]
                     + [e for h in s["handles"] for e in h["events"] if e["phase"] == p["name"]],
                     key=lambda e: e["order"])
        w("| `%s` | %s | %s | %s |\n" % (p["name"], p["thread"], ", ".join("`%s`" % e["path"] for e in evs),
                                       " ".join(p["doc"].split())))
    w("\n## Features\n\nWhat `has()` and a manifest's `requires` name: a closed list, so `has()` refuses any other name with\n"
      "`ArgumentError`. A build lacking one says false; the module `longshot`'s own members always exist and have none.\n"
      "A field's feature is the path of the function returning its record, then the field's name.\n\n"
      "| Feature | Kind |\n|---|---|\n")
    for f in s["features"]:
        w("| `%s` | %s |\n" % (f["name"], f["kind"]))
    w("\n## Reserved modules\n\nNames kept for later versions: importing one is refused with that reason, and nothing "
      "else under\n`longshot` resolves.\n\n| Module | For |\n|---|---|\n")
    for m in s["modules"]:
        if m["reserved"]:
            w("| `%s` | %s |\n" % (m["name"], " ".join(m["doc"].split())))
    return "".join(o)


def emit_permissions(s):
    o = [md_header(s, "Modding API permissions, version %s" % s["version"])]
    w = o.append
    w("Each permission a manifest can ask for, what the player is told at the grant, its risk, and what in the API\n"
      "needs it ([the reference](reference.md)). This table grows with the modules: the spec's full list (12.4)\n"
      "arrives one permission at a time, with its first user. Members marked `none` need no grant.\n\n")
    w("| Permission | The player is told | Risk | Since | Needed by |\n|---|---|---|---|---|\n")

    def where(n, member, suffix):
        return "`%s%s` (`%s`)" % (local_name(n, member), suffix, n["module"])
    for p in s["permissions"]:
        users = [where(n, f["name"], "()") for n in s["namespaces"] for f in n["functions"]
                 if f["permission"] == p["name"] and not f["interface"]]
        users += ["[`%s`](reference.md#%s)'s functions (%s)" % (
            it["name"], md_anchor(it["name"] + " (interface)"),
            ", ".join("`%s` (`%s`)" % (n["member"], n["module"]) for b in it["bindings"]
                      for n in s["namespaces"] if n["name"] == b))
            for it in s["interfaces"] if any(f["permission"] == p["name"] for f in it["functions"])]
        users += [where(n, e["name"], ".on()") for n in s["namespaces"] for e in n["events"]
                  if e["permission"] == p["name"]]
        users += [where(n, x["name"], "()") for n in s["namespaces"] for x in n["filters"]
                  if x["permission"] == p["name"]]
        users += ["[`%s`](reference.md#%s)`.%s()`" % (h["name"], md_anchor(h["name"] + " (handle)"), f["name"])
                  for h in s["handles"] for f in h["functions"] if f["permission"] == p["name"]]
        users += ["`%s` ([%s](%s))" % (m["name"], m["guide"], m["guide"]) for m in s["modules"]
                  if p["name"] in m["permissions"]]
        risk = p["risk"] + (", [system mods only](system-mods.md#system-only-permissions)" if p["system"] else "")
        w("| `%s` | %s | %s | %s | %s |\n" % (p["name"], p["told"], risk, p["since"], ", ".join(users)))
    none = [where(n, f["name"], "()") for n in s["namespaces"] for f in n["functions"]
            if f["permission"] == "none" and not f["interface"]]
    none += [where(n, e["name"], ".on()") for n in s["namespaces"] for e in n["events"] if e["permission"] == "none"]
    none += ["every handle's `release()` and events"]
    w("\nNeeding no permission: %s.\n" % ", ".join(none))
    return "".join(o)


# ---- main ----

def guide_blocks(s):
    """The generated blocks of the author's guide, by name."""
    mods = ["| Module | What it is | Exports | Permission | Reference |", "|---|---|---|---|---|"]
    for m in s["modules"]:
        if m["reserved"]:
            continue
        nss = [n for n in s["namespaces"] if n["module"] == m["name"]]
        perms = sorted({x["permission"] for n in nss for x in n["functions"] + n["events"] + n["filters"]})
        first = re.split(r"(?<!\.)\. ", " ".join(m["doc"].split()))[0].rstrip(".") + "."
        if m["js"]:
            mods.append("| `%s` | %s | [%s](%s) | %s | [%s](reference.md#%s) |" % (
                m["name"], first, m["guide"], m["guide"],
                ", ".join("`%s`" % p for p in m["permissions"]) or "(none)", m["name"], md_anchor(m["name"])))
            continue
        mods.append("| `%s` | %s | %s | %s | [%s](reference.md#%s) |" % (
            m["name"], first, ", ".join("`%s`" % x for x, _, _ in module_exports(s, m)),
            ", ".join("`%s`" % p for p in perms), m["name"], md_anchor(m["name"])))
    reserved = ", ".join("`%s`" % m["name"] for m in s["modules"] if m["reserved"])
    if reserved:
        mods.append("")
        mods.append("Reserved for later versions (importing one is refused, naming why): %s." % reserved)
    ev = ["| Event | Module | Fires | Thread | Order | Permission | Carries |", "|---|---|---|---|---|---|---|"]
    phases = [p["name"] for p in s["phases"]]
    evs = sorted([(n, e) for n in s["namespaces"] for e in n["events"]],
                 key=lambda ne: (phases.index(ne[1]["phase"]), ne[1]["order"]))
    for n, e in evs:
        ev.append("| `%s.on(listener)` | `%s` | at the `%s` phase | %s | %d | `%s` | [%s](reference.md#%s) |" % (
            local_name(n, e["name"]), n["module"], e["phase"], e["thread"], e["order"], e["permission"],
            e["payload"], md_anchor(e["payload"] + " (record)")))
    ph = ["| Phase | Thread | Where |", "|---|---|---|"]
    for p in s["phases"]:
        ph.append("| `%s` | %s | %s |" % (p["name"], p["thread"], " ".join(p["doc"].split())))
    perm = ["| Permission | The player is told | Risk |", "|---|---|---|"]
    for p in s["permissions"]:
        perm.append("| `%s` | %s | %s |" % (p["name"], p["told"], p["risk"] + (
            ", [system mods only](system-mods.md#system-only-permissions)" if p["system"] else "")))
    feat = ", ".join("`%s`" % f["name"] for f in s["features"])
    errors = ["| Error | When | Fields |", "|---|---|---|"]
    for e in s["errors"]:
        errors.append("| `%s` | %s | %s |" % (e["name"], " ".join(e["doc"].split()),
                                             ", ".join("`%s`" % f["name"] for f in e["fields"])))
    return {"version": "This guide describes API **%s** (schema sha256 `%s`)." % (s["version"], s["hash"][:16]),
            "modules": "\n".join(mods), "events": "\n".join(ev), "phases": "\n".join(ph),
            "permissions": "\n".join(perm), "features": feat, "errors": "\n".join(errors)}


def fill_blocks(rel, current, blocks):
    out = current
    for name, body in blocks.items():
        start, end = "<!-- generated:%s -->" % name, "<!-- /generated:%s -->" % name
        if out.count(start) != 1 or out.count(end) != 1:
            raise SchemaError("%s: needs exactly one %s ... %s" % (rel, start, end))
        a = out.index(start) + len(start)
        b = out.index(end)
        if b < a:
            raise SchemaError("%s: %s comes before %s" % (rel, end, start))
        out = out[:a] + "\n" + body + "\n" + out[b:]
    return out


def outputs(s):
    out = {OUT_HEADER: emit_header(s), OUT_DTS: emit_dts(s), OUT_JSON: emit_json(s),
           OUT_REFERENCE: emit_reference(s), OUT_PERMISSIONS: emit_permissions(s)}
    guide = ROOT / GUIDE
    if not guide.exists():
        raise SchemaError("%s is missing (the author's guide, with its generated blocks)" % GUIDE)
    out[GUIDE] = fill_blocks(GUIDE, guide.read_text(encoding="utf-8").replace("\r\n", "\n"), guide_blocks(s))
    for rel in sorted({m["js"] for m in s["modules"] if m["js"]}):
        out.update(emit_js(rel))
    for rel in sorted(HOST_JS):
        out.update(emit_js(rel))
    out[OUT_SYSTEM] = emit_system_mods(s)
    return out


def system_mods_module():
    """nx2/system_mods.py, the one definition of a system mod's shipped files and their hash (the build installs by it)"""
    import importlib.util
    spec = importlib.util.spec_from_file_location("system_mods", ROOT / "nx2" / "system_mods.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


# A system mod's manifest's "system" object (assets/modding/docs/system-mods.md): when it is on, and whether the player may switch
# it off. Its bits in the table: MODRT_SYSTEM_ON (on unless the player switched it off), MODRT_SYSTEM_ALWAYS (and with no
# mod of the player's: loads in a game with no mods), MODRT_SYSTEM_REQUIRED (no switch). The bit 8 is reserved, never
# reused: it was "with-presence" (2026-11-20, mods/ipc: the status that used it is an "always" system mod now)
SYSTEM_ENABLED = {"off": 0, "with-mods": 1, "always": 1 | 2}


def emit_system_mods(s):
    sm = system_mods_module()
    rows = []
    ipc_all = []   # (every system mod's "ipc" patterns: the only endpoints the engine opens, host/broker_net.c)
    switches = []   # (each "offSwitch" and "settingSwitches" entry: (name, setting id or None, switch))
    for name, folder in sm.system_mods(ROOT):
        where = "assets/modding/system/%s/mod.json" % name
        try:
            man = json.loads((Path(folder) / "mod.json").read_text(encoding="utf-8"))
        except (OSError, ValueError) as e:
            raise SchemaError("%s: %s" % (where, e))
        if man.get("id") != "system/" + name:
            raise SchemaError("%s: its id is \"system/%s\" (a system mod's folder is its id's name)" % (where, name))
        sysd = man.get("system", {})
        if not isinstance(sysd, dict) or set(sysd) - {"enabled", "required", "legacySwitch", "offSwitch", "settingSwitches"}:
            raise SchemaError("%s: \"system\" is an object of \"enabled\", \"required\", \"legacySwitch\", \"offSwitch\" and "
                              "\"settingSwitches\"" % where)
        # ("offSwitch": a switch of gpu/vk/switches.def, from before the mod was one, whose 0 (or false) leaves the mod
        #  unread and unstarted this run, as HOS_SYSTEM_MODS_OFF naming it does; "settingSwitches": {setting id: switch},
        #  each switch, set, that setting's value this run (host/modapi/system.c, settings.c))
        off = sysd.get("offSwitch")
        if off is not None and (not isinstance(off, str) or not re.fullmatch(r"HOS_[A-Z0-9_]{1,60}", off)):
            raise SchemaError("%s: \"system\".\"offSwitch\" is a switch's name (HOS_ and A-Z, 0-9, _)" % where)
        if off:
            switches.append((name, None, off))
        sset = sysd.get("settingSwitches", {})
        declared = {x.get("id"): x.get("type") for x in man.get("settings", []) if isinstance(x, dict)}
        if not isinstance(sset, dict):
            raise SchemaError("%s: \"system\".\"settingSwitches\" is an object of setting ids and switches" % where)
        for sid, env in sset.items():
            if declared.get(sid) not in ("text", "number", "toggle"):
                raise SchemaError("%s: \"system\".\"settingSwitches\": \"%s\" is not a text, number or toggle setting of "
                                  "the mod" % (where, sid))
            if not isinstance(env, str) or not re.fullmatch(r"HOS_[A-Z0-9_]{1,60}", env):
                raise SchemaError("%s: \"system\".\"settingSwitches\".\"%s\" is a switch's name (HOS_ and A-Z, 0-9, _)"
                                  % (where, sid))
            switches.append((name, sid, env))
        # ("legacySwitch": the longshot_options.ini key whose 0/1 line was this mod's switch before it was a mod: the
        #  engine takes it as the switch while mods.json has no entry for the mod, host/mods.c put_systems)
        legacy = sysd.get("legacySwitch")
        if legacy is not None and (not isinstance(legacy, str) or not re.fullmatch(r"[a-z0-9_]{1,64}", legacy)):
            raise SchemaError("%s: \"system\".\"legacySwitch\" is an options file key (a-z, 0-9 and _, at most 64)" % where)
        enabled = sysd.get("enabled", "with-mods")
        if enabled not in SYSTEM_ENABLED:
            raise SchemaError("%s: \"system\".\"enabled\" is one of %s" % (where, ", ".join(SYSTEM_ENABLED)))
        required = sysd.get("required", False)
        if not isinstance(required, bool) or (required and enabled == "off"):
            raise SchemaError("%s: \"system\".\"required\" is true or false, and a required one is not \"off\"" % where)
        for perm in man.get("permissions", []) + man.get("optionalPermissions", []):
            if perm not in {p["name"] for p in s["permissions"]} and not perm.startswith("net:"):
                raise SchemaError("%s: \"%s\" is not a permission of API %s" % (where, perm, s["version"]))
        try:
            digest = sm.tree_hash(folder)
        except (OSError, ValueError) as e:
            raise SchemaError("%s" % e)
        bits = SYSTEM_ENABLED[enabled] | (4 if required else 0)
        rows.append((name, digest, bits, enabled, required, legacy))
        ipc = man.get("ipc", [])
        if not isinstance(ipc, list) or not all(isinstance(x, str) for x in ipc):
            raise SchemaError("%s: \"ipc\" is a list of endpoint patterns (assets/modding/docs/ipc.md)" % where)
        for pat in ipc:
            if pat not in ipc_all:
                ipc_all.append(pat)
    o = ["/* Generated by modapi/generate.py from assets/modding/system/ (the system mods the build ships, nx2/system_mods.py).",
         "   Do not edit: change a system mod and run python -I modapi/generate.py (assets/modding/docs/system-mods.md).",
         "",
         "   Each system mod: its folder's name (its id is \"system/<name>\"), the sha256 of its shipped files as",
         "   nx2/system_mods.py tree_hash makes it, and its manifest's \"system\" defaults. host/modapi/system.c trusts the",
         "   folder <game>/system_mods/<name>/ only when its files hash to this: a mod copied in by hand, or changed, never",
         "   is one. */",
         "#pragma once", "",
         "#include <string.h>", "",
         "#define MODRT_SYSTEM_ON 1u        /* on unless the player switched it off */",
         "#define MODRT_SYSTEM_ALWAYS 2u    /* loads with no mod of the player's too (else: only beside one) */",
         "#define MODRT_SYSTEM_REQUIRED 4u  /* the player cannot switch it off */",
         "/* (8: reserved, never reused: it was \"with-presence\", gone 2026-11-20) */", "",
         "typedef struct ModRtSystemMod {",
         "    const char *name;     /* assets/modding/system/<name>, installed as <game>/system_mods/<name> */",
         "    const char *sha256;   /* its shipped files' tree hash */",
         "    unsigned flags;       /* MODRT_SYSTEM_* */",
         "    const char *legacy_switch;   /* \"system\".\"legacySwitch\": the longshot_options.ini key that was its switch, or 0 */",
         "} ModRtSystemMod;", "",
         "#define MODRT_SYSTEM_MODS %d" % len(rows), "",
         "static const ModRtSystemMod modrt_system_mods[MODRT_SYSTEM_MODS ? MODRT_SYSTEM_MODS : 1] = {"]
    for name, digest, bits, enabled, required, legacy in rows:
        o.append("    {%s, \"%s\", %du, %s},   /* \"enabled\": \"%s\"%s */" % (c_str(name), digest, bits,
                                                                      c_str(legacy) if legacy else "0", enabled,
                                                                      ", required" if required else ""))
    if not rows:
        o.append("    {0, 0, 0u, 0},")
    o += ["};", "",
          "/* The local endpoints (longshot/ipc, assets/modding/docs/ipc.md) the system mods declare in their \"ipc\": the only ones",
          "   the engine of mods' network opens (host/broker_net.c), whoever asks, the sandbox's broker included. NULL-ended. */",
          "static const char *const modrt_system_ipc[] = {"]
    for pat in ipc_all:
        o.append("    %s," % c_str(pat))
    o += ["    0,", "};", ""]
    o += ["/* The switches (gpu/vk/switches.def) a system mod's \"system\" names, from before it was a mod: with setting 0,",
          "   its \"offSwitch\" (0 or false: the mod is not looked at this run, as HOS_SYSTEM_MODS_OFF naming it); else the",
          "   switch of that setting in its \"settingSwitches\" (set: the setting's value this run). 0: none. A function, so a",
          "   file that includes this header and never asks has no table it does not use. */",
          "static inline const char *modrt_system_switch_of(const char *name, const char *setting) {",
          "    static const struct { const char *name, *setting, *env; } t[] = {"]
    for name, sid, env in switches:
        o.append("        {%s, %s, %s}," % (c_str(name), c_str(sid) if sid else "0", c_str(env)))
    o += ["        {0, 0, 0},",
          "    };",
          "    for (int i = 0; t[i].name; i++)",
          "        if (!strcmp(t[i].name, name) && (setting ? t[i].setting && !strcmp(t[i].setting, setting) : !t[i].setting))",
          "            return t[i].env;",
          "    return 0;",
          "}", ""]
    return "\n".join(o)


def c_string_lines(text_):
    """A text as C string literals, one a line: quotes, backslashes and question marks (trigraphs) escaped, any byte
    outside printable ASCII as three octal digits."""
    lines = []
    for line in text_.split("\n"):
        out = []
        for b in (line + "\n").encode("utf-8"):
            ch = chr(b)
            if ch in "\\\"?":
                out.append("\\" + ch)
            elif ch == "\n":
                out.append("\\n")
            elif 32 <= b < 127:
                out.append(ch)
            else:
                out.append("\\%03o" % b)
        lines.append('    "%s"' % "".join(out))
    return lines


def emit_js(rel):
    """A module's JavaScript, for the host (a C string) and for the fake game (a copy)"""
    src = (ROOT / rel).read_bytes().replace(b"\r\n", b"\n").decode("utf-8").rstrip("\n") + "\n"
    sha = hashlib.sha256(src.encode("utf-8")).hexdigest()
    spec = JS_SOURCES.get(rel) or HOST_JS[rel]
    head = ("Generated by modapi/generate.py from %s (source sha256 %s).\n"
            "Do not edit: change the source and run python -I modapi/generate.py (assets/modding/docs/api-schema.md)." % (rel, sha))
    how = spec.get("how", "The JavaScript the host evaluates in a mod's context at its first import of the modules it "
                           "implements\n   (host/modapi/ui_module.c): one function expression.")
    c = ["/* " + head.replace("\n", "\n   ") + "",
         "   " + how + " */",
         "#pragma once", "",
         "static const char %s[] =" % spec["symbol"]]
    c += c_string_lines(src.rstrip("\n"))
    c[-1] += ";"
    c += ["#define %s_SHA256 \"%s\"" % (spec["symbol"].upper(), sha), ""]
    lib = "// " + head.replace("\n", "\n// ") + "\n" + src
    return {spec["c"]: "\n".join(c), spec["lib"]: lib}


def check_packages(s):
    bad = []
    for rel in PACKAGES:
        path = ROOT / rel
        if not path.exists():
            bad.append("%s is missing" % rel)
            continue
        pkg = json.loads(path.read_text(encoding="utf-8"))
        if ".".join(pkg.get("version", "").split(".")[:2]) != s["version"]:
            bad.append("%s: version %s is not the API's %s.x" % (rel, pkg.get("version"), s["version"]))
    return bad


SERVICES = "assets/modding/packages/mod-tools/lib/services.js"


def check_fakes(s):
    """Every function has its fake in the fake game, every event its payload and every record constant its value, and
    nothing else (read as text)."""
    path = ROOT / SERVICES
    if not path.exists():
        return ["%s is missing" % SERVICES]
    src = path.read_text(encoding="utf-8")
    bad = []
    for table, want in (("services", [f["path"] for n in s["namespaces"] for f in n["functions"]]
                         + [f["path"] for h in s["handles"] for f in h["functions"]]),
                        ("events", [e["path"] for n in s["namespaces"] for e in n["events"]]),
                        ("constants", [c["path"] for n in s["namespaces"] for c in n["constants"]
                                       if c["value"] is None])):
        m = re.search(r"^export const %s = \{\n(.*?)^\};" % table, src, re.S | re.M)
        if not m:
            bad.append("%s: no 'export const %s = {' ... '};' block" % (SERVICES, table))
            continue
        have = re.findall(r'^  "([^"]+)":', m.group(1), re.M)
        for p in sorted(set(want) - set(have)):
            bad.append("%s: %s has no fake in '%s' (a schema member needs its fake)" % (SERVICES, p, table))
        for p in sorted(set(have) - set(want)):
            bad.append("%s: '%s' fakes %s, which the schema does not have" % (SERVICES, table, p))
    return bad


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true", help="write nothing; exit 1 when a generated file is stale")
    args = ap.parse_args(argv)
    try:
        s = load()
    except SchemaError as e:
        print("modapi schema: %s" % e, file=sys.stderr)
        return 2
    stale = check_packages(s) + check_fakes(s)
    try:
        made = outputs(s)
    except SchemaError as e:
        print("modapi: %s" % e, file=sys.stderr)
        return 2
    for rel, content in made.items():
        path = ROOT / rel
        current = path.read_text(encoding="utf-8").replace("\r\n", "\n") if path.exists() else None
        if current == content:
            continue
        if args.check:
            stale.append("%s is %s: run python -I modapi/generate.py" % (rel, "missing" if current is None else "stale"))
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            with open(path, "w", encoding="utf-8", newline="\n") as fh:
                fh.write(content)
            print("wrote %s" % rel)
    if stale:
        for line in stale:
            print("modapi: %s" % line, file=sys.stderr)
        return 1
    if args.check:
        print("modapi: the generated files match schema sha256 %s" % s["hash"])
    return 0


if __name__ == "__main__":
    sys.exit(main())
