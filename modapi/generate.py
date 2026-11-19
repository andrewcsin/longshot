"""The modding API's generator: reads the schema in modapi/schema/ and writes everything made from it.

    python -I modapi/generate.py            write the generated files
    python -I modapi/generate.py --check    write nothing; exit 1 naming each generated file that differs

Generated (each names the schema's SHA-256 in its first lines, so a stale copy is visible and --check finds it):

    host/modapi/longshot_api.h                    the host's bindings: types, tables, argument checks, dispatch
    modapi/packages/api/longshot.d.ts             the TypeScript declarations (@longshot/api)
    modapi/packages/mod-tools/lib/schema.json     the fake game's copy of the schema (@longshot/mod-tools)
    docs/modding/reference.md                     the reference
    docs/modding/permissions.md                   the permission table
    docs/modding/scripting.md                     the blocks marked generated in the author's guide

The format is described in docs/modding/api-schema.md#the-schema. Standard library only (tomllib: Python 3.11 or later).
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
OUT_DTS = "modapi/packages/api/longshot.d.ts"
OUT_JSON = "modapi/packages/mod-tools/lib/schema.json"
OUT_REFERENCE = "docs/modding/reference.md"
OUT_PERMISSIONS = "docs/modding/permissions.md"
# A hand-written page with generated blocks: the text between <!-- generated:NAME --> and <!-- /generated:NAME -->
# is replaced, the rest is left alone.
GUIDE = "docs/modding/scripting.md"

# The packages whose version follows the API's (spec 13: "@longshot/api": "~0.3" is a mod's "api": "0.3").
PACKAGES = ["modapi/packages/api/package.json", "modapi/packages/mod-tools/package.json"]

ROOT_NS = "longshot"
SCALARS = {"bool", "int", "number", "string", "bytes", "value"}
RISKS = ["low", "medium", "high", "unsafe"]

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
# (on and off are kept for the event subscription every namespace with events has; constructor and the other
#  Object.prototype names, and then, would shadow or confuse what every JavaScript object already has)

# Type names the outputs already use, or that would shadow a JavaScript global inside `declare namespace longshot`
RESERVED_TYPES = set("""
    Feature Permission ErrorName Subscription
    Object Function Array String Number Boolean Symbol BigInt Error Promise Map Set WeakMap WeakSet WeakRef RegExp
    Date JSON Math Reflect Proxy ArrayBuffer DataView Uint8Array Int8Array Uint16Array Int16Array Uint32Array
    Int32Array Float32Array Float64Array Iterator Record Partial Readonly
""".split())

MEMBER = re.compile(r"[a-z][A-Za-z0-9]*\Z")
TYPENAME = re.compile(r"[A-Z][A-Za-z0-9]*\Z")
ERRNAME = TYPENAME
PERMNAME = re.compile(r"[a-z][a-z0-9]*(\.[a-z][a-z0-9]*)*\Z")
FEATURE = re.compile(r"[a-z][A-Za-z0-9]*(\.[a-z][A-Za-z0-9]*)*\Z")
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


def snake(name):
    return re.sub(r"(?<=[a-z0-9])([A-Z])", r"_\1", name).lower()


# ---- type expressions ----

def parse_type(where, expr, records, enums):
    """'int', 'string?', 'list<Vec3>', 'Player' -> {"kind": ...}; optional only at the outside."""
    expr = expr.strip()
    if expr.endswith("?"):
        inner = parse_type(where, expr[:-1], records, enums)
        if inner["kind"] in ("optional", "value", "void"):
            fail(where, "'%s': %s cannot be optional" % (expr, inner["kind"]))
        return {"kind": "optional", "of": inner}
    m = re.fullmatch(r"list<(.+)>", expr)
    if m:
        inner = parse_type(where, m.group(1), records, enums)
        if inner["kind"] in ("optional", "void"):
            fail(where, "'%s': a list's items cannot be %s" % (expr, inner["kind"]))
        return {"kind": "list", "of": inner}
    if expr in SCALARS:
        return {"kind": expr}
    if expr in records:
        return {"kind": "record", "name": expr}
    if expr in enums:
        return {"kind": "enum", "name": expr}
    fail(where, "unknown type '%s' (a scalar: %s; list<T>; T?; or a record or enum of types.toml)"
         % (expr, ", ".join(sorted(SCALARS))))


def type_text(t):
    k = t["kind"]
    if k == "optional":
        return type_text(t["of"]) + "?"
    if k == "list":
        return "list<%s>" % type_text(t["of"])
    if k in ("record", "enum"):
        return t["name"]
    return k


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
    keys("api.toml", api, ["api"], ["context", "thread", "phase", "error", "permission"])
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

    s["contexts"] = named("context", MEMBER)
    s["threads"] = named("thread", MEMBER)
    s["phases"] = named("phase", MEMBER, ["thread"])
    for ph in s["phases"]:
        if ph["thread"] not in {t["name"] for t in s["threads"]}:
            fail("phase " + ph["name"], "unknown thread '%s'" % ph["thread"])
    s["errors"] = named("error", ERRNAME)
    for needed in ("PermissionDenied", "NotAvailable", "WrongContext", "BadArgument", "InternalError"):
        if needed not in {e["name"] for e in s["errors"]}:
            fail("api.toml", "the bindings need the error %s" % needed)
    s["permissions"] = named("permission", PERMNAME, ["risk", "told", "since"], doc=False)
    for p in s["permissions"]:
        if p["risk"] not in RISKS:
            fail("permission " + p["name"], "risk must be one of %s" % ", ".join(RISKS))
        check_since("permission " + p["name"], p["since"], version)
    if not s["contexts"] or not s["phases"]:
        fail("api.toml", "needs at least one context and one phase")

    # types
    types = raw["types.toml"]
    keys("types.toml", types, [], ["record", "enum"])
    records, enums = {}, {}
    for kind, store in (("enum", enums), ("record", records)):
        for i, item in enumerate(types.get(kind, [])):
            where = "types.toml [[%s]] #%d" % (kind, i + 1)
            keys(where, item, ["name", "since", "doc", "values" if kind == "enum" else "fields"])
            name = text(where + ".name", item["name"])
            if not TYPENAME.match(name) or name in records or name in enums:
                fail(where, "'%s' is not a new UpperCamelCase type name" % name)
            if name in RESERVED_TYPES:
                fail(where, "'%s' is taken (by the outputs or a JavaScript global)" % name)
            check_since(where, item["since"], version)
            text(where + ".doc", item["doc"])
            store[name] = item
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
        if not r["fields"]:
            fail("record " + name, "has no fields")
        for f in r["fields"]:
            where = "record %s field %s" % (name, f.get("name"))
            keys(where, f, ["name", "type", "doc"], ["feature", "since"])
            member_name(where, f["name"])
            if f["name"] in seen:
                fail(where, "declared twice")
            seen.add(f["name"])
            t = parse_type(where, f["type"], records, enums)
            if t["kind"] in ("value", "bytes") or (t["kind"] == "list"):
                fail(where, "a record field cannot be %s yet" % type_text(t))
            field = {"name": f["name"], "type": t, "doc": text(where + ".doc", f["doc"]),
                     "since": f.get("since", r["since"]), "feature": f.get("feature")}
            check_since(where, field["since"], version)
            if field["feature"] is not None:
                if not FEATURE.match(field["feature"]):
                    fail(where, "feature '%s' is not dotted lowerCamelCase" % field["feature"])
                field_features.append((field["feature"], where))
            fields.append(field)
        s["records"].append({"name": name, "since": r["since"], "doc": r["doc"], "fields": fields})
    # (a record may only contain records declared before it, so the C structs come out in order)
    order = [r["name"] for r in s["records"]]
    for r in s["records"]:
        for f in r["fields"]:
            inner = f["type"]["of"] if f["type"]["kind"] == "optional" else f["type"]
            if inner["kind"] == "record" and order.index(inner["name"]) >= order.index(r["name"]):
                fail("record %s field %s" % (r["name"], f["name"]), "record %s must be declared earlier" % inner["name"])

    perms = {p["name"] for p in s["permissions"]}
    ctxs = {c["name"] for c in s["contexts"]}
    errs = {e["name"] for e in s["errors"]}
    phases = {p["name"]: p for p in s["phases"]}

    # namespaces
    s["namespaces"] = []
    files_used = {"api.toml", "types.toml"}
    for ns in ns_names:
        fname = ns + ".toml"
        if fname not in raw:
            fail("api.toml", "namespace '%s' has no file %s" % (ns, fname))
        files_used.add(fname)
        d = raw[fname]
        keys(fname, d, ["namespace"], ["function", "event", "constant"])
        keys(fname + " [namespace]", d["namespace"], ["name", "since", "doc"])
        if d["namespace"]["name"] != ns:
            fail(fname, "[namespace] name must be '%s'" % ns)
        for part in ns.split("."):
            member_name(fname, part)
        if ns != ROOT_NS and "." in ns and ns.rsplit(".", 1)[0] not in [n["name"] for n in s["namespaces"]]:
            fail(fname, "its parent namespace must come earlier in api.toml's list")
        check_since(fname, d["namespace"]["since"], version)
        out = {"name": ns, "since": d["namespace"]["since"], "doc": text(fname + ".doc", d["namespace"]["doc"]),
               "functions": [], "events": [], "constants": []}
        seen = set(n.split(".")[-1] for n in ns_names if n.rsplit(".", 1)[0] == ns and "." in n)
        if ns == ROOT_NS:
            seen = {n for n in ns_names if "." not in n and n != ROOT_NS}

        for i, c in enumerate(d.get("constant", [])):
            where = "%s [[constant]] #%d" % (fname, i + 1)
            keys(where, c, ["name", "type", "value", "since", "doc"])
            member_name(where, c["name"])
            if c["name"] in seen:
                fail(where, "'%s' is already a member of %s" % (c["name"], ns))
            seen.add(c["name"])
            if c["type"] != "string":
                fail(where, "constants are strings for now")
            check_since(where, c["since"], version)
            out["constants"].append({"name": c["name"], "type": {"kind": "string"},
                                     "value": c["value"].replace("{api.version}", version),
                                     "since": c["since"], "doc": text(where, c["doc"])})

        for i, f in enumerate(d.get("function", [])):
            where = "%s [[function]] #%d" % (fname, i + 1)
            keys(where, f, ["name", "since", "permission", "contexts", "doc"], ["params", "returns", "throws"])
            member_name(where, f["name"])
            if f["name"] in seen:
                fail(where, "'%s' is already a member of %s" % (f["name"], ns))
            seen.add(f["name"])
            check_since(where, f["since"], version)
            if f["permission"] != "none" and f["permission"] not in perms:
                fail(where, "unknown permission '%s' (declare it in api.toml, or 'none')" % f["permission"])
            if not f["contexts"] or set(f["contexts"]) - ctxs:
                fail(where, "contexts must name some of %s" % ", ".join(sorted(ctxs)))
            if ns not in (ROOT_NS, "log") and f["contexts"] != ["mod"]:
                fail(where, "only longshot and log are callable from a worker (spec 7.4)")
            params, pseen = [], set()
            for j, p in enumerate(f.get("params", [])):
                pw = "%s param %s" % (where, p.get("name"))
                keys(pw, p, ["name", "type", "doc"], ["variadic"])
                member_name(pw, p["name"])
                if p["name"] in pseen:
                    fail(pw, "declared twice")
                pseen.add(p["name"])
                t = parse_type(pw, p["type"], records, enums)
                if t["kind"] in ("record", "list", "bytes") or (t["kind"] == "optional"):
                    fail(pw, "%s parameters are not supported by the bindings yet" % type_text(t))
                variadic = bool(p.get("variadic", False))
                if variadic and j != len(f["params"]) - 1:
                    fail(pw, "only the last parameter can be variadic")
                if t["kind"] == "value" and not variadic:
                    fail(pw, "a 'value' parameter must be variadic (it is for log's parts)")
                params.append({"name": p["name"], "type": t, "doc": text(pw, p["doc"]), "variadic": variadic})
            returns = None
            if "returns" in f:
                keys(where + " returns", f["returns"], ["type", "doc"])
                returns = {"type": parse_type(where + " returns", f["returns"]["type"], records, enums),
                           "doc": text(where + " returns", f["returns"]["doc"])}
                if returns["type"]["kind"] in ("value", "list", "bytes"):
                    fail(where, "%s returns are not supported by the bindings yet" % type_text(returns["type"]))
            throws = f.get("throws", [])
            for e in throws:
                if e not in errs:
                    fail(where, "throws unknown error '%s'" % e)
            implied = ["BadArgument", "WrongContext"] + (["PermissionDenied"] if f["permission"] != "none" else []) \
                + (["NotAvailable"] if ns != ROOT_NS else [])
            path = f["name"] if ns == ROOT_NS else ns + "." + f["name"]
            out["functions"].append({
                "name": f["name"], "path": path, "since": f["since"], "permission": f["permission"],
                "contexts": f["contexts"], "doc": text(where, f["doc"]), "params": params, "returns": returns,
                "throws": sorted(set(throws) | set(implied), key=lambda e: [x["name"] for x in s["errors"]].index(e)),
                "feature": None if ns == ROOT_NS else path})

        for i, e in enumerate(d.get("event", [])):
            where = "%s [[event]] #%d" % (fname, i + 1)
            keys(where, e, ["name", "since", "permission", "phase", "order", "payload", "doc"])
            member_name(where, e["name"])
            if e["name"] in seen:
                fail(where, "'%s' is already a member of %s" % (e["name"], ns))
            seen.add(e["name"])
            if ns == ROOT_NS:
                fail(where, "events belong to a namespace, not to the global")
            check_since(where, e["since"], version)
            if e["permission"] != "none" and e["permission"] not in perms:
                fail(where, "unknown permission '%s'" % e["permission"])
            if e["phase"] not in phases:
                fail(where, "unknown phase '%s'" % e["phase"])
            if e["payload"] not in records:
                fail(where, "the payload must be a record of types.toml")
            if not isinstance(e["order"], int) or e["order"] < 0:
                fail(where, "order is a whole number from 0")
            path = ns + "." + e["name"]
            out["events"].append({"name": e["name"], "path": path, "since": e["since"],
                                  "permission": e["permission"], "phase": e["phase"],
                                  "thread": phases[e["phase"]]["thread"], "order": e["order"],
                                  "payload": e["payload"], "doc": text(where, e["doc"]), "feature": path})
        s["namespaces"].append(out)
    unused = set(raw) - files_used
    if unused:
        fail("modapi/schema", "file(s) not in api.toml's namespaces: %s" % ", ".join(sorted(unused)))

    # one event order per phase
    for ph in s["phases"]:
        orders = [e["order"] for n in s["namespaces"] for e in n["events"] if e["phase"] == ph["name"]]
        if len(orders) != len(set(orders)):
            fail("phase " + ph["name"], "two events share an order")

    # features: every namespace below the global, every function and event in them, and the fields' own
    features = {}
    for n in s["namespaces"]:
        if n["name"] != ROOT_NS:
            features[n["name"]] = "namespace"
        for f in n["functions"]:
            if f["feature"]:
                features[f["feature"]] = "function"
        for e in n["events"]:
            features[e["feature"]] = "event"
    for name, where in field_features:
        if features.get(name, "field") != "field":
            fail(where, "feature '%s' is already a %s" % (name, features[name]))
        features[name] = "field"
    s["features"] = [{"name": k, "kind": v} for k, v in sorted(features.items())]

    check_c_names(s)

    used = {f["permission"] for n in s["namespaces"] for f in n["functions"] + n["events"]}
    for p in s["permissions"]:
        if p["name"] not in used:
            fail("permission " + p["name"], "nothing in the schema needs it; declare it with its first user")
    return s


# ---- C ----

C_BUILTIN_TYPES = set("""str bytes handle value value_kind status context thread phase phase_info permission
    permission_info risk feature type_kind enum_desc field_desc record_desc scratch result ctx thunk function
    function_id event_id event_info constant""".split())
C_SCRATCH = {"b", "i", "n", "s"}


def check_c_names(s):
    """Two schema names that become one C name (fooBar and foo_bar, a type named like a built-in) are refused."""
    def unique(items, what):
        seen = {}
        for c_name, where in items:
            if c_name in seen:
                fail(where, "its C name '%s' clashes with %s" % (c_name, seen[c_name]))
            seen[c_name] = where
    types = [(c_ident(x["name"]), "type " + x["name"]) for x in s["enums"] + s["records"]]
    for c_name, where in types:
        if c_name in C_BUILTIN_TYPES or c_name in C_SCRATCH:
            fail(where, "its C name lsapi_%s is taken by the bindings" % c_name)
    unique(types, "types")
    unique([(c_ident(f["path"]), "function " + f["path"]) for n in s["namespaces"] for f in n["functions"]],
           "functions")
    unique([(c_upper(e["path"]), "event " + e["path"]) for n in s["namespaces"] for e in n["events"]], "events")
    unique([(c_upper(f["name"]), "feature " + f["name"]) for f in s["features"]], "features")
    unique([(c_upper(p["name"]), "permission " + p["name"]) for p in s["permissions"]], "permissions")
    unique([(c_upper(e["name"]), "error " + e["name"]) for e in s["errors"]], "errors")
    for e in s["enums"]:
        unique([(c_upper(v["name"]), "enum %s value %s" % (e["name"], v["name"])) for v in e["values"]], e["name"])
    for r in s["records"]:
        members = []
        for f in r["fields"]:
            members.append((c_ident(f["name"]), "record %s field %s" % (r["name"], f["name"])))
            if f["type"]["kind"] == "optional":
                members.append(("has_" + c_ident(f["name"]), "record %s field %s's has_" % (r["name"], f["name"])))
        unique(members, r["name"])
    unique([(c_upper(c_ns(n["name"])) + c_upper(c["name"]), "constant " + c["name"])
            for n in s["namespaces"] for c in n["constants"]], "constants")

def c_ns(ns):
    return "" if ns == ROOT_NS else ns.replace(".", "_") + "_"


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
    k = t["kind"]
    return {"bool": "bool", "int": "int64_t", "number": "double", "string": "lsapi_str", "bytes": "lsapi_bytes",
            "value": "lsapi_value"}.get(k) or ("lsapi_" + c_ident(t["name"]) if k in ("record", "enum") else None)


def type_key(t):
    return type_text(t).replace("<", "_of_").replace(">", "").replace("?", "_opt").lower()


def emit_header(s):
    o = []
    w = o.append
    version = s["version"]
    major, minor = version.split(".")
    w("/* Generated by modapi/generate.py from the modding API's schema, the .toml files in modapi/schema/\n")
    w("   schema sha256 %s\n" % s["hash"])
    w("   Do not edit: change the schema and run python -I modapi/generate.py (docs/modding/api-schema.md).\n\n")
    w("   The host's half of the modding API, version %s, with no interpreter in it: the value model a runtime adapter\n" % version)
    w("   (QuickJS now, perhaps Lua after 1.0) converts its values to, the tables of permissions, features, functions\n")
    w("   and events, the records' layouts, and one generated thunk per function that checks the context, the\n")
    w("   permission, the feature and every argument before it calls the service the host implements.\n\n")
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
    w("/* A game object or a mod's resource: an id and a generation, never a pointer (spec 9.2). */\n")
    w("typedef struct lsapi_handle { uint32_t id; uint32_t generation; } lsapi_handle;\n")
    w("struct lsapi_record_desc;\n\n")
    w("typedef enum lsapi_value_kind {\n    LSAPI_V_NULL,\n    LSAPI_V_BOOL,\n    LSAPI_V_INT,\n    LSAPI_V_NUMBER,\n"
      "    LSAPI_V_STRING,\n    LSAPI_V_BYTES,\n    LSAPI_V_HANDLE,\n    LSAPI_V_RECORD,\n"
      "    LSAPI_V_TEXT  /* any other script value, given as the text the runtime prints for it (log's parts) */\n"
      "} lsapi_value_kind;\n\n")
    w("/* One value crossing between a script and the host. The adapter makes these from its arguments (LSAPI_V_INT\n")
    w("   only for a value its language knows is whole; a whole LSAPI_V_NUMBER is accepted for an int too), and turns\n")
    w("   the result back. A record result points at a C struct and the descriptor that says how to read it. */\n")
    w("typedef struct lsapi_value {\n    lsapi_value_kind kind;\n    union {\n        bool b;\n        int64_t i;\n"
      "        double n;\n        lsapi_str s;  /* LSAPI_V_STRING and LSAPI_V_TEXT */\n        lsapi_bytes bytes;\n"
      "        lsapi_handle handle;\n        struct { const struct lsapi_record_desc *desc; const void *data; } record;\n"
      "    } as;\n} lsapi_value;\n\n")
    w("/* The largest whole number every language holds exactly (an int's range). */\n")
    w("#define LSAPI_INT_MAX 9007199254740991LL\n\n")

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

    w("/* ---- results ---- */\n\n")
    errs = s["errors"]
    w("typedef enum lsapi_status {\n    LSAPI_OK = 0,\n")
    for e in errs:
        w("    LSAPI_E_%s,  /* %s */\n" % (c_upper(e["name"]), " ".join(e["doc"].split()).replace("*/", "* /")))
    w("    LSAPI_STATUS_COUNT\n} lsapi_status;\n\n")
    w("/* The error's name a script sees (an exception's name), by status; \"\" for LSAPI_OK. */\n")
    w("extern const char *const lsapi_status_names[LSAPI_STATUS_COUNT];\n\n")

    w("/* ---- where script runs ---- */\n\n")
    enum_block("lsapi_context", "LSAPI_CONTEXT_", [c_upper(c["name"]) for c in s["contexts"]],
               [c["doc"] for c in s["contexts"]])
    w("#define LSAPI_IN(context) (1u << (context))\n\n")
    enum_block("lsapi_thread", "LSAPI_THREAD_", [c_upper(t["name"]) for t in s["threads"]],
               [t["doc"] for t in s["threads"]])
    enum_block("lsapi_phase", "LSAPI_PHASE_", [c_upper(p["name"]) for p in s["phases"]])
    w("typedef struct lsapi_phase_info { const char *name; lsapi_thread thread; } lsapi_phase_info;\n")
    w("extern const lsapi_phase_info lsapi_phases[LSAPI_PHASE_COUNT];\n\n")

    w("/* ---- permissions (docs/modding/permissions.md) ---- */\n\n")
    enum_block("lsapi_permission", "LSAPI_PERM_", ["NONE"] + [c_upper(p["name"]) for p in s["permissions"]],
               ["needs no grant"] + [p["told"] for p in s["permissions"]])
    enum_block("lsapi_risk", "LSAPI_RISK_", [r.upper() for r in RISKS], count=False)
    w("typedef struct lsapi_permission_info {\n    const char *name;  /* as a manifest writes it */\n"
      "    lsapi_risk risk;\n    const char *told;  /* what the player is told at the grant */\n"
      "    uint16_t since_major, since_minor;\n} lsapi_permission_info;\n")
    w("extern const lsapi_permission_info lsapi_permissions[LSAPI_PERM_COUNT];\n\n")

    w("/* ---- features: what longshot.has() and a manifest's requires name ---- */\n\n")
    enum_block("lsapi_feature", "LSAPI_FEATURE_", ["NONE"] + [c_upper(f["name"]) for f in s["features"]],
               ["always there"] + [f["kind"] for f in s["features"]])
    w("/* Names by lsapi_feature, sorted after the first (\"\"), for lsapi_feature_find. */\n")
    w("extern const char *const lsapi_feature_names[LSAPI_FEATURE_COUNT];\n")
    w("/* The feature of that name, or LSAPI_FEATURE_NONE when there is none. */\n")
    w("lsapi_feature lsapi_feature_find(lsapi_str name);\n\n")

    w("/* ---- types (modapi/schema/types.toml) ---- */\n\n")
    for e in s["enums"]:
        w(c_comment(e["doc"] + " Since " + e["since"] + "."))
        enum_block("lsapi_" + c_ident(e["name"]), "LSAPI_%s_" % c_upper(e["name"]),
                   [c_upper(v["name"]) for v in e["values"]], [v["doc"] for v in e["values"]])
        w("extern const char *const lsapi_%s_names[LSAPI_%s_COUNT];\n\n" % (c_ident(e["name"]), c_upper(e["name"])))
    for r in s["records"]:
        w(c_comment(r["doc"] + " Since " + r["since"] + "."))
        w("typedef struct lsapi_%s {\n" % c_ident(r["name"]))
        for f in r["fields"]:
            t = f["type"]
            if t["kind"] == "optional":
                w("    bool has_%s;\n" % c_ident(f["name"]))
                t = t["of"]
            w("    %s %s;  /* %s */\n" % (c_type(t), c_ident(f["name"]),
                                       " ".join(f["doc"].split()).replace("*/", "* /")))
        w("} lsapi_%s;\n\n" % c_ident(r["name"]))

    w("/* How an adapter reads a record result, field by field, without knowing the record. */\n")
    w("typedef enum lsapi_type_kind {\n    LSAPI_T_BOOL,\n    LSAPI_T_INT,\n    LSAPI_T_NUMBER,\n    LSAPI_T_STRING,\n"
      "    LSAPI_T_ENUM,\n    LSAPI_T_RECORD\n} lsapi_type_kind;\n")
    w("typedef struct lsapi_enum_desc { const char *name; const char *const *values; size_t count; } lsapi_enum_desc;\n")
    w("typedef struct lsapi_field_desc {\n    const char *name;\n    lsapi_type_kind kind;\n"
      "    const lsapi_enum_desc *enum_desc;  /* LSAPI_T_ENUM; the C field is that enum */\n"
      "    const struct lsapi_record_desc *record_desc;  /* LSAPI_T_RECORD */\n    size_t offset;\n"
      "    size_t has_offset;  /* an optional field's bool, or LSAPI_NO_HAS */\n"
      "    lsapi_feature feature;  /* a build without it reads the field's zero */\n} lsapi_field_desc;\n")
    w("#define LSAPI_NO_HAS ((size_t)-1)\n")
    w("typedef struct lsapi_record_desc {\n    const char *name;\n    size_t size;\n"
      "    const lsapi_field_desc *fields;\n    size_t field_count;\n} lsapi_record_desc;\n\n")
    for e in s["enums"]:
        w("extern const lsapi_enum_desc lsapi_%s_desc;\n" % c_ident(e["name"]))
    for r in s["records"]:
        w("extern const lsapi_record_desc lsapi_%s_desc;\n" % c_ident(r["name"]))
    w("\n")

    # scratch: storage for every kind of result
    w("/* Room for any function's result; the adapter keeps one per call, and a record result points into it. */\n")
    w("typedef union lsapi_scratch {\n    bool b;\n    int64_t i;\n    double n;\n    lsapi_str s;\n")
    for e in s["enums"]:
        w("    lsapi_%s %s;\n" % (c_ident(e["name"]), c_ident(e["name"])))
    for r in s["records"]:
        w("    lsapi_%s %s;\n" % (c_ident(r["name"]), c_ident(r["name"])))
    w("} lsapi_scratch;\n\n")

    w("/* What a call gives back to the adapter: the value, and for an error what to name in its message. */\n")
    w("typedef struct lsapi_result {\n    lsapi_value value;\n"
      "    int arg;  /* BadArgument: which argument, from 0; -1 otherwise */\n"
      "    lsapi_permission permission;  /* PermissionDenied: the one missing */\n"
      "    lsapi_feature feature;  /* NotAvailable: the one missing */\n} lsapi_result;\n\n")

    w("/* ---- what the host provides ---- */\n\n")
    w("/* One mod's runtime (or one of its workers), as the host knows it. Opaque here. */\n")
    w("typedef struct lsapi_ctx lsapi_ctx;\n\n")
    w("/* Where this ctx's script runs. */\nlsapi_context lsapi_host_context(const lsapi_ctx *ctx);\n")
    w("/* Whether the player granted this mod the permission. */\n"
      "bool lsapi_host_granted(const lsapi_ctx *ctx, lsapi_permission permission);\n")
    w("/* Whether this game build has the feature (its hook site resolved, its service exists). A member's feature is\n   false whenever its namespace's is. */\n"
      "bool lsapi_host_feature(lsapi_feature feature);\n")
    w("/* Calls every subscriber of the event at its phase, in mod order. Never from a worker thread. */\n")
    w("struct lsapi_event_info;\nvoid lsapi_host_fire(int event, const void *payload);\n\n")

    # functions
    fns = [f for n in s["namespaces"] for f in n["functions"]]
    w("/* ---- functions ----\n   The services: lsapi_impl_* is what the host writes for each function. It is only called once the generated\n"
      "   thunk (lsapi_call_*) has checked where it runs, the permission, the feature and the arguments. A string\n"
      "   argument is only valid during the call. */\n\n")
    w("typedef enum lsapi_function_id {\n")
    for i, f in enumerate(fns):
        w("    LSAPI_FN_%s%s,\n" % (c_upper(f["path"]), " = 0" if i == 0 else ""))
    w("    LSAPI_FN_COUNT\n} lsapi_function_id;\n\n")
    for n in s["namespaces"]:
        for f in n["functions"]:
            w(c_comment("longshot.%s: %s Permission: %s. Since %s." % (f["path"], " ".join(f["doc"].split()),
                                                                        f["permission"], f["since"])))
            args = ["lsapi_ctx *ctx"]
            for p in f["params"]:
                if p["variadic"]:
                    args.append("const %s *%s, size_t %s_count" % (c_type(p["type"]), c_ident(p["name"]),
                                                                    c_ident(p["name"])))
                else:
                    args.append("%s %s" % (c_type(p["type"]), c_ident(p["name"])))
            if f["returns"]:
                t = f["returns"]["type"]
                if t["kind"] == "optional":
                    args.append("bool *present")
                    t = t["of"]
                args.append("%s *out" % c_type(t))
            w("lsapi_status lsapi_impl_%s(%s);\n" % (c_ident(f["path"]), ", ".join(args)))
    w("\n")
    w("typedef lsapi_status (*lsapi_thunk)(lsapi_ctx *ctx, const lsapi_value *args, size_t argc, lsapi_result *res,\n"
      "                                    lsapi_scratch *scratch);\n")
    w("typedef struct lsapi_function {\n    const char *path;  /* below longshot: \"game.flags.get\" */\n"
      "    const char *ns;  /* \"game.flags\"; \"longshot\" for the global */\n    const char *name;\n"
      "    lsapi_permission permission;\n    unsigned contexts;  /* LSAPI_IN(...) bits */\n"
      "    lsapi_feature feature;\n    uint16_t since_major, since_minor;\n    lsapi_thunk call;\n} lsapi_function;\n")
    w("extern const lsapi_function lsapi_functions[LSAPI_FN_COUNT];\n\n")
    for f in fns:
        w("lsapi_status lsapi_call_%s(lsapi_ctx *ctx, const lsapi_value *args, size_t argc, lsapi_result *res,\n"
          "    lsapi_scratch *scratch);\n" % c_ident(f["path"]))
    w("\n")

    # events
    evs = sorted([e for n in s["namespaces"] for e in n["events"]],
                 key=lambda e: ([p["name"] for p in s["phases"]].index(e["phase"]), e["order"]))
    w("/* ---- events, in the order they fire within their phase ---- */\n\n")
    w("typedef enum lsapi_event_id {\n")
    for i, e in enumerate(evs):
        w("    LSAPI_EVENT_%s%s,\n" % (c_upper(e["path"]), " = 0" if i == 0 else ""))
    w("    LSAPI_EVENT_COUNT\n} lsapi_event_id;\n\n")
    w("typedef struct lsapi_event_info {\n    const char *path;  /* \"game.frame\" */\n    const char *ns;\n"
      "    const char *name;\n    lsapi_phase phase;\n    uint16_t order;  /* within the phase */\n"
      "    lsapi_thread thread;\n    lsapi_permission permission;  /* checked when a mod subscribes */\n"
      "    lsapi_feature feature;\n    const lsapi_record_desc *payload;\n    uint16_t since_major, since_minor;\n"
      "} lsapi_event_info;\n")
    w("extern const lsapi_event_info lsapi_events[LSAPI_EVENT_COUNT];\n\n")
    w("/* What the game services call at the phase; typed, so a payload cannot be the wrong record. */\n")
    for e in evs:
        w(c_comment("longshot.%s, at %s on the %s thread: %s" % (e["path"], e["phase"], e["thread"],
                                                                " ".join(e["doc"].split()))))
        w("static inline void lsapi_fire_%s(const lsapi_%s *e) { lsapi_host_fire(LSAPI_EVENT_%s, e); }\n"
          % (c_ident(e["path"]), c_ident(e["payload"]), c_upper(e["path"])))
    w("\n")

    consts = [(n["name"], c) for n in s["namespaces"] for c in n["constants"]]
    w("/* ---- constants ---- */\n\n")
    for ns, c in consts:
        w("#define LSAPI_CONST_%s%s %s\n" % (c_upper(c_ns(ns)), c_upper(c["name"]), c_str(c["value"])))
    w("typedef struct lsapi_constant { const char *ns; const char *name; const char *value; } lsapi_constant;\n")
    w("#define LSAPI_CONSTANT_COUNT %d\n" % len(consts))
    w("extern const lsapi_constant lsapi_constants[LSAPI_CONSTANT_COUNT];\n\n")

    # ---- the implementation ----
    w("#ifdef LSAPI_IMPLEMENTATION\n\n")
    w("const char *const lsapi_status_names[LSAPI_STATUS_COUNT] = {\n    \"\",\n")
    for e in errs:
        w("    %s,\n" % c_str(e["name"]))
    w("};\n\n")
    w("const lsapi_phase_info lsapi_phases[LSAPI_PHASE_COUNT] = {\n")
    for p in s["phases"]:
        w("    { %s, LSAPI_THREAD_%s },\n" % (c_str(p["name"]), c_upper(p["thread"])))
    w("};\n\n")
    w("const lsapi_permission_info lsapi_permissions[LSAPI_PERM_COUNT] = {\n    { \"none\", LSAPI_RISK_LOW, \"\", 0, 0 },\n")
    for p in s["permissions"]:
        ma, mi = p["since"].split(".")
        w("    { %s, LSAPI_RISK_%s, %s, %s, %s },\n" % (c_str(p["name"]), p["risk"].upper(), c_str(p["told"]), ma, mi))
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
             "enum": "LSAPI_T_ENUM", "record": "LSAPI_T_RECORD"}
    for r in s["records"]:
        ci = c_ident(r["name"])
        w("static const lsapi_field_desc lsapi_%s_fields[] = {\n" % ci)
        for f in r["fields"]:
            t = f["type"]
            has = "LSAPI_NO_HAS"
            if t["kind"] == "optional":
                has = "offsetof(lsapi_%s, has_%s)" % (ci, c_ident(f["name"]))
                t = t["of"]
            ed = "&lsapi_%s_desc" % c_ident(t["name"]) if t["kind"] == "enum" else "NULL"
            rd = "&lsapi_%s_desc" % c_ident(t["name"]) if t["kind"] == "record" else "NULL"
            feat = "LSAPI_FEATURE_" + c_upper(f["feature"]) if f["feature"] else "LSAPI_FEATURE_NONE"
            w("    { %s, %s, %s, %s, offsetof(lsapi_%s, %s), %s, %s },\n" % (
                c_str(f["name"]), kinds[t["kind"]], ed, rd, ci, c_ident(f["name"]), has, feat))
        w("};\n")
        w("const lsapi_record_desc lsapi_%s_desc = { %s, sizeof(lsapi_%s), lsapi_%s_fields, %d };\n\n"
          % (ci, c_str(r["name"]), ci, ci, len(r["fields"])))

    w("/* The checks every thunk makes, in one place. */\n")
    w("static inline lsapi_status lsapi_enter(lsapi_ctx *ctx, unsigned contexts, lsapi_permission permission,\n"
      "                                lsapi_feature feature, lsapi_result *res)\n{\n"
      "    res->arg = -1;\n    res->permission = LSAPI_PERM_NONE;\n    res->feature = LSAPI_FEATURE_NONE;\n"
      "    res->value.kind = LSAPI_V_NULL;\n"
      "    if (!(contexts & LSAPI_IN(lsapi_host_context(ctx))))\n        return LSAPI_E_WRONG_CONTEXT;\n"
      "    if (permission != LSAPI_PERM_NONE && !lsapi_host_granted(ctx, permission)) {\n"
      "        res->permission = permission;\n        return LSAPI_E_PERMISSION_DENIED;\n    }\n"
      "    if (feature != LSAPI_FEATURE_NONE && !lsapi_host_feature(feature)) {\n"
      "        res->feature = feature;\n        return LSAPI_E_NOT_AVAILABLE;\n    }\n"
      "    return LSAPI_OK;\n}\n\n")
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
    w("static inline bool lsapi_arg_value(const lsapi_value *v)\n{\n"
      "    switch (v->kind) {\n    case LSAPI_V_STRING:\n    case LSAPI_V_TEXT:\n"
      "        return (!v->as.s.len || v->as.s.ptr) && lsapi_utf8_ok(v->as.s);\n"
      "    case LSAPI_V_NUMBER:\n    case LSAPI_V_INT:\n    case LSAPI_V_BOOL:\n    case LSAPI_V_NULL:\n"
      "    case LSAPI_V_HANDLE:\n        return true;\n    default:\n        return false;  /* records and bytes are given as text */\n"
      "    }\n}\n\n")

    w("/* A service's status, and what it returned, are checked too: a host bug is InternalError, never a bad value\n"
      "   handed to a script. */\n")
    w("static inline lsapi_status lsapi_done(lsapi_status st)\n{\n"
      "    return (unsigned)st < (unsigned)LSAPI_STATUS_COUNT ? st : LSAPI_E_INTERNAL_ERROR;\n}\n\n")
    w("static inline bool lsapi_int_ok(int64_t i)\n{\n    return i >= -LSAPI_INT_MAX && i <= LSAPI_INT_MAX;\n}\n\n")
    w("static inline bool lsapi_str_ok(lsapi_str s)\n{\n    return (!s.len || s.ptr) && lsapi_utf8_ok(s);\n}\n\n")

    def valid_expr(t, ref):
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
        raise AssertionError(k)

    for r in s["records"]:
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

    def ret_stmt(t, var):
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
        raise AssertionError(k)

    for n in s["namespaces"]:
        for f in n["functions"]:
            ci = c_ident(f["path"])
            contexts = " | ".join("LSAPI_IN(LSAPI_CONTEXT_%s)" % c_upper(c) for c in f["contexts"])
            perm = "LSAPI_PERM_" + (c_upper(f["permission"]) if f["permission"] != "none" else "NONE")
            feat = "LSAPI_FEATURE_" + c_upper(f["feature"]) if f["feature"] else "LSAPI_FEATURE_NONE"
            w("lsapi_status lsapi_call_%s(lsapi_ctx *ctx, const lsapi_value *args, size_t argc, lsapi_result *res,\n"
              "    lsapi_scratch *scratch)\n{\n" % ci)
            w("    lsapi_status st = lsapi_enter(ctx, %s, %s, %s, res);\n" % (contexts, perm, feat))
            w("    if (st != LSAPI_OK)\n        return st;\n")
            fixed = [p for p in f["params"] if not p["variadic"]]
            variadic = [p for p in f["params"] if p["variadic"]]
            if variadic and fixed:
                w("    if (argc < %d) {\n        res->arg = (int)argc;\n        return LSAPI_E_BAD_ARGUMENT;\n    }\n"
                  % len(fixed))
            elif not variadic and not fixed:
                w("    (void)args;\n    if (argc != 0) {\n        res->arg = 0;\n        return LSAPI_E_BAD_ARGUMENT;\n    }\n")
            elif not variadic:
                w("    if (argc != %d) {\n        res->arg = argc < %d ? (int)argc : %d;\n"
                  "        return LSAPI_E_BAD_ARGUMENT;\n    }\n" % (len(fixed), len(fixed), len(fixed)))
            call = ["ctx"]
            for i, p in enumerate(fixed):
                t = p["type"]
                a = "a%d" % i
                k = t["kind"]
                if k == "enum":
                    w("    int %s_index;\n" % a)
                    w("    if (!lsapi_arg_enum(&args[%d], &lsapi_%s_desc, &%s_index)) {\n" % (i, c_ident(t["name"]), a))
                    w("        res->arg = %d;\n        return LSAPI_E_BAD_ARGUMENT;\n    }\n" % i)
                    call.append("(%s)%s_index" % (c_type(t), a))
                    continue
                w("    %s %s;\n" % (c_type(t), a))
                w("    if (!lsapi_arg_%s(&args[%d], &%s)) {\n" % (k, i, a))
                w("        res->arg = %d;\n        return LSAPI_E_BAD_ARGUMENT;\n    }\n" % i)
                call.append(a)
            if variadic:
                w("    for (size_t i = %d; i < argc; i++)\n        if (!lsapi_arg_value(&args[i])) {\n"
                  "            res->arg = (int)i;\n            return LSAPI_E_BAD_ARGUMENT;\n        }\n" % len(fixed))
                call.append("args + %d, argc - %d" % (len(fixed), len(fixed)))
            if f["returns"]:
                t = f["returns"]["type"]
                optional = t["kind"] == "optional"
                inner = t["of"] if optional else t
                field = {"bool": "b", "int": "i", "number": "n", "string": "s"}.get(inner["kind"]) \
                    or c_ident(inner["name"])
                var = "scratch->" + field
                if optional:
                    w("    bool present = false;\n")
                    call.append("&present")
                call.append("&" + var)
                w("    st = lsapi_done(lsapi_impl_%s(%s));\n" % (ci, ", ".join(call)))
                check = valid_expr(inner, var)
                if check:
                    w("    if (st == LSAPI_OK%s && !(%s))\n        st = LSAPI_E_INTERNAL_ERROR;\n"
                      % (" && present" if optional else "", check))
                if optional:
                    w("    if (st == LSAPI_OK && present) {\n        %s\n    }\n" % ret_stmt(inner, var))
                else:
                    w("    if (st == LSAPI_OK) {\n        %s\n    }\n" % ret_stmt(inner, var))
                w("    return st;\n}\n\n")
            else:
                w("    (void)scratch;\n")
                w("    return lsapi_done(lsapi_impl_%s(%s));\n}\n\n" % (ci, ", ".join(call)))

    w("const lsapi_function lsapi_functions[LSAPI_FN_COUNT] = {\n")
    for n in s["namespaces"]:
        for f in n["functions"]:
            ma, mi = f["since"].split(".")
            contexts = " | ".join("LSAPI_IN(LSAPI_CONTEXT_%s)" % c_upper(c) for c in f["contexts"])
            perm = "LSAPI_PERM_" + (c_upper(f["permission"]) if f["permission"] != "none" else "NONE")
            feat = "LSAPI_FEATURE_" + c_upper(f["feature"]) if f["feature"] else "LSAPI_FEATURE_NONE"
            w("    { %s, %s, %s, %s, %s, %s, %s, %s, lsapi_call_%s },\n" % (
                c_str(f["path"]), c_str(n["name"]), c_str(f["name"]), perm, contexts, feat, ma, mi,
                c_ident(f["path"])))
    w("};\n\n")
    w("const lsapi_event_info lsapi_events[LSAPI_EVENT_COUNT] = {\n")
    for e in evs:
        ma, mi = e["since"].split(".")
        perm = "LSAPI_PERM_" + (c_upper(e["permission"]) if e["permission"] != "none" else "NONE")
        w("    { %s, %s, %s, LSAPI_PHASE_%s, %d, LSAPI_THREAD_%s, %s, LSAPI_FEATURE_%s, &lsapi_%s_desc, %s, %s },\n" % (
            c_str(e["path"]), c_str(e["path"].rsplit(".", 1)[0]), c_str(e["name"]), c_upper(e["phase"]), e["order"],
            c_upper(e["thread"]), perm, c_upper(e["feature"]), c_ident(e["payload"]), ma, mi))
    w("};\n\n")
    w("const lsapi_constant lsapi_constants[LSAPI_CONSTANT_COUNT] = {\n")
    for ns, c in consts:
        w("    { %s, %s, %s },\n" % (c_str(ns), c_str(c["name"]), c_str(c["value"])))
    w("};\n\n")
    w("#endif  /* LSAPI_IMPLEMENTATION */\n\n")
    w("#ifdef __cplusplus\n}\n#endif\n\n#endif  /* LONGSHOT_MODAPI_LONGSHOT_API_H */\n")
    out = "".join(o)
    if "strlen(" in out:
        out = out.replace("#include <stdint.h>\n", "#include <stdint.h>\n#include <string.h>\n", 1)
    return out


# ---- TypeScript ----

def ts_type(t):
    k = t["kind"]
    if k == "optional":
        return ts_type(t["of"]) + " | null"
    if k == "list":
        inner = ts_type(t["of"])
        return "readonly (%s)[]" % inner if " " in inner else "readonly %s[]" % inner
    return {"bool": "boolean", "int": "number", "number": "number", "string": "string", "bytes": "Uint8Array",
            "value": "unknown"}.get(k) or t["name"]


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


def emit_dts(s):
    o = []
    w = o.append
    w("// Generated by modapi/generate.py from the modding API's schema, the .toml files in modapi/schema/\n")
    w("// schema sha256 %s\n" % s["hash"])
    w("// Do not edit: change the schema and run python -I modapi/generate.py (docs/modding/api-schema.md).\n\n")
    w("/**\n * The Longshot modding API, version %s: the `longshot` global every mod's script sees.\n" % s["version"])
    w(" *\n * Each member says the permission it needs (`@permission`, granted through the manifest's `permissions`),\n")
    w(" * where it may be called (`@context`), the version it arrived in (`@since`) and the errors it throws (an\n")
    w(" * `Error` whose `name` is one of {@link longshot.ErrorName}). While the API is 0.x, a minor version may break.\n */\n")
    w("declare namespace longshot {\n")
    ind = "  "

    def member_doc(item, extra):
        lines = wrap(item["doc"]) + [""] + extra + ["@since %s" % item["since"]]
        return ts_doc(lines, ind_now[0])

    ind_now = [ind]
    # shared names
    w(ts_doc(["A feature name for {@link has} and a manifest's `requires`."], ind))
    w(ind + "type Feature =\n" + "".join("%s  | %s\n" % (ind, json.dumps(f["name"])) for f in s["features"])
      + ind + "  | (string & {});\n\n")
    w(ts_doc(["A permission a manifest can ask for."], ind))
    w(ind + "type Permission = %s;\n\n" % " | ".join(json.dumps(p["name"]) for p in s["permissions"]))
    w(ts_doc(["The `name` of an `Error` the API throws."], ind))
    w(ind + "type ErrorName = %s;\n\n" % " | ".join(json.dumps(e["name"]) for e in s["errors"]))
    w(ts_doc(["What subscribing to an event returns: `off()` ends it. Stopping a mod ends them all (spec 7.6)."], ind))
    w(ind + "interface Subscription {\n" + ind + "  off(): void;\n" + ind + "}\n\n")
    for e in s["enums"]:
        lines = wrap(e["doc"]) + [""] + ["- `%s`: %s" % (v["name"], " ".join(v["doc"].split())) for v in e["values"]] \
            + ["", "@since %s" % e["since"]]
        w(ts_doc(lines, ind))
        w(ind + "type %s = %s;\n\n" % (e["name"], " | ".join(json.dumps(v["name"]) for v in e["values"])))
    for r in s["records"]:
        w(ts_doc(wrap(r["doc"]) + ["", "@since %s" % r["since"]], ind))
        w(ind + "interface %s {\n" % r["name"])
        for f in r["fields"]:
            extra = ["Feature: `%s`." % f["feature"]] if f["feature"] else []
            w(ts_doc(wrap(f["doc"]) + extra + (["@since %s" % f["since"]] if f["since"] != r["since"] else []),
                     ind + "  "))
            w("%s  readonly %s: %s;\n" % (ind, f["name"], ts_type(f["type"])))
        w(ind + "}\n\n")

    def emit_members(n, indent):
        ind_now[0] = indent
        for c in n["constants"]:
            w(member_doc(c, []))
            w("%sconst %s: %s;\n\n" % (indent, c["name"], json.dumps(c["value"])))
        for f in n["functions"]:
            extra = ["@permission %s" % f["permission"], "@context %s" % ", ".join(f["contexts"])]
            if f["feature"]:
                extra.append("@feature %s" % f["feature"])
            for p in f["params"]:
                extra.append("@param %s %s" % (p["name"], " ".join(p["doc"].split())))
            if f["returns"]:
                extra.append("@returns %s" % " ".join(f["returns"]["doc"].split()))
            for e in f["throws"]:
                extra.append("@throws {%s}" % e)
            w(member_doc(f, extra))
            params = ", ".join(("...%s: %s[]" % (p["name"], ts_type(p["type"]))) if p["variadic"]
                               else "%s: %s" % (p["name"], ts_type(p["type"])) for p in f["params"])
            ret = ts_type(f["returns"]["type"]) if f["returns"] else "void"
            w("%sfunction %s(%s): %s;\n\n" % (indent, f["name"], params, ret))
        for e in n["events"]:
            extra = ["Fires at the `%s` phase on the %s thread, #%d in its order." % (e["phase"], e["thread"], e["order"]),
                     "@permission %s" % e["permission"], "@feature %s" % e["feature"],
                     "@throws {PermissionDenied}", "@throws {NotAvailable}"]
            w(member_doc(e, ["Event `%s`." % e["name"], ""] + extra))
            w('%sfunction on(event: %s, listener: (e: %s) => void): Subscription;\n\n'
              % (indent, json.dumps(e["name"]), e["payload"]))

    root = s["namespaces"][0]
    emit_members(root, ind)
    children = {}
    for n in s["namespaces"][1:]:
        children.setdefault(n["name"].rsplit(".", 1)[0] if "." in n["name"] else ROOT_NS, []).append(n)

    def emit_ns(n, indent):
        ind_now[0] = indent
        w(ts_doc(wrap(n["doc"]) + ["", "@feature %s" % n["name"], "@since %s" % n["since"]], indent))
        w("%snamespace %s {\n" % (indent, n["name"].split(".")[-1]))
        emit_members(n, indent + "  ")
        for c in children.get(n["name"], []):
            emit_ns(c, indent + "  ")
        w("%s}\n\n" % indent)

    for n in children.get(ROOT_NS, []):
        emit_ns(n, ind)
    w("}\n")
    # (no blank line before a closing brace)
    return re.sub(r"\n\n+( *\})", r"\n\1", "".join(o))


# ---- JSON for the fake game ----

def emit_json(s):
    data = {
        "generated": "modapi/generate.py from modapi/schema/*.toml; do not edit",
        "schemaSha256": s["hash"],
        "version": s["version"],
        "contexts": [c["name"] for c in s["contexts"]],
        "threads": [t["name"] for t in s["threads"]],
        "phases": [{"name": p["name"], "thread": p["thread"]} for p in s["phases"]],
        "errors": [e["name"] for e in s["errors"]],
        "permissions": [{"name": p["name"], "risk": p["risk"], "told": p["told"], "since": p["since"]}
                        for p in s["permissions"]],
        "features": s["features"],
        "enums": [{"name": e["name"], "values": [v["name"] for v in e["values"]]} for e in s["enums"]],
        "records": [{"name": r["name"], "fields": [{"name": f["name"], "type": f["type"], "feature": f["feature"]}
                                                    for f in r["fields"]]} for r in s["records"]],
        "namespaces": [{
            "name": n["name"],
            "constants": [{"name": c["name"], "value": c["value"]} for c in n["constants"]],
            "functions": [{"name": f["name"], "path": f["path"], "permission": f["permission"],
                           "contexts": f["contexts"], "feature": f["feature"],
                           "params": [{"name": p["name"], "type": p["type"], "variadic": p["variadic"]}
                                      for p in f["params"]],
                           "returns": f["returns"]["type"] if f["returns"] else None,
                           "throws": f["throws"]} for f in n["functions"]],
            "events": [{"name": e["name"], "path": e["path"], "permission": e["permission"], "phase": e["phase"],
                        "order": e["order"], "payload": e["payload"], "feature": e["feature"]} for e in n["events"]],
        } for n in s["namespaces"]],
    }
    return json.dumps(data, indent=1, ensure_ascii=False) + "\n"


# ---- Markdown ----

def md_header(s, title):
    return ("<!-- Generated by modapi/generate.py from the modding API's schema, the .toml files in modapi/schema/\n"
            "     schema sha256 %s\n"
            "     Do not edit: change the schema and run python -I modapi/generate.py (docs/modding/api-schema.md). -->\n\n"
            "# %s\n\n" % (s["hash"], title))


def md_anchor(text_):
    return re.sub(r"[^a-z0-9 -]", "", text_.lower()).replace(" ", "-")


def md_sig(f):
    params = ", ".join(("...%s: %s" % (p["name"], type_text(p["type"]))) if p["variadic"]
                       else "%s: %s" % (p["name"], type_text(p["type"])) for p in f["params"])
    ret = type_text(f["returns"]["type"]) if f["returns"] else "void"
    return "longshot.%s(%s) -> %s" % (f["path"], params, ret)


def md_type_link(t):
    k = t["kind"]
    if k == "optional":
        return md_type_link(t["of"]) + "?"
    if k == "list":
        return "list<%s>" % md_type_link(t["of"])
    if k in ("record", "enum"):
        return "[%s](#%s)" % (t["name"], md_anchor(t["name"]))
    return "`%s`" % k


def emit_reference(s):
    o = [md_header(s, "Modding API reference, version %s" % s["version"])]
    w = o.append
    w("Everything a mod's script can reach, made from the schema; [the author's guide](scripting.md) explains how\n"
      "to write a mod and the [permission table](permissions.md) what each permission tells the player. While the API is 0.x,\n"
      "a minor version may break (the spec's 14.1). Types are written in the schema's neutral notation: `int` is a\n"
      "whole number within ±2^53, `T?` is \"T or nothing\" (`null` in JavaScript), `...name: value` is any number of\n"
      "values.\n\n")
    w("Every function also throws `WrongContext` when called where it may not be, and `BadArgument` for a wrong\n"
      "argument; one with a permission throws `PermissionDenied`, and one below the global `NotAvailable` on a build\n"
      "without its feature. Any call can throw `InternalError`, which is a bug in Longshot. A `number` is always finite:\n"
      "NaN and the infinities are refused as arguments and never returned (and `-0` may come back as `0`).\n\n")
    w("## Contents\n\n")
    for n in s["namespaces"]:
        w("- [%s](#%s)\n" % (n["name"], md_anchor(n["name"])))
    w("- [Types](#types)\n- [Errors](#errors)\n- [Phases](#phases)\n- [Features](#features)\n\n")
    for n in s["namespaces"]:
        w("## %s\n\n" % n["name"])
        w(" ".join(n["doc"].split()) + " Since %s.\n\n" % n["since"])
        for c in n["constants"]:
            path = c["name"] if n["name"] == ROOT_NS else n["name"] + "." + c["name"]
            w("### longshot.%s\n\n" % path)
            w("`%s` = `%s`. %s Since %s.\n\n" % (type_text(c["type"]), c["value"], " ".join(c["doc"].split()),
                                                 c["since"]))
        for f in n["functions"]:
            w("### longshot.%s\n\n" % f["path"])
            w("```\n%s\n```\n\n" % md_sig(f))
            w(" ".join(f["doc"].split()) + "\n\n")
            rows = [("Permission", "`%s`" % f["permission"]), ("Context", ", ".join("`%s`" % c for c in f["contexts"])),
                    ("Since", f["since"])]
            if f["feature"]:
                rows.append(("Feature", "`%s`" % f["feature"]))
            for p in f["params"]:
                rows.append(("`%s%s`" % ("..." if p["variadic"] else "", p["name"]),
                             "%s: %s" % (md_type_link(p["type"]), " ".join(p["doc"].split()))))
            if f["returns"]:
                rows.append(("Returns", "%s: %s" % (md_type_link(f["returns"]["type"]),
                                                    " ".join(f["returns"]["doc"].split()))))
            rows.append(("Throws", ", ".join("`%s`" % e for e in f["throws"])))
            w("| | |\n|---|---|\n" + "".join("| %s | %s |\n" % r for r in rows) + "\n")
        for e in n["events"]:
            w("### longshot.%s.on(\"%s\")\n\n" % (n["name"], e["name"]))
            w("```\nlongshot.%s.on(\"%s\", (e: %s) => void) -> Subscription\n```\n\n" % (n["name"], e["name"], e["payload"]))
            w(" ".join(e["doc"].split()) + "\n\n")
            rows = [("Phase", "[`%s`](#phases), the %s thread, #%d in its order" % (e["phase"], e["thread"], e["order"])),
                    ("Permission", "`%s`" % e["permission"]), ("Feature", "`%s`" % e["feature"]),
                    ("Payload", md_type_link({"kind": "record", "name": e["payload"]})), ("Since", e["since"])]
            w("| | |\n|---|---|\n" + "".join("| %s | %s |\n" % r for r in rows) + "\n")
    w("## Types\n\n")
    for e in s["enums"]:
        w("### %s\n\n" % e["name"])
        w("An enum: one of these strings. %s Since %s.\n\n" % (" ".join(e["doc"].split()), e["since"]))
        w("| Value | Meaning |\n|---|---|\n" + "".join("| `%s` | %s |\n" % (v["name"], " ".join(v["doc"].split()))
                                                    for v in e["values"]) + "\n")
    for r in s["records"]:
        w("### %s\n\n" % r["name"])
        w("A record. %s Since %s.\n\n" % (" ".join(r["doc"].split()), r["since"]))
        w("| Field | Type | Meaning | Feature |\n|---|---|---|---|\n")
        for f in r["fields"]:
            w("| `%s` | %s | %s | %s |\n" % (f["name"], md_type_link(f["type"]), " ".join(f["doc"].split()),
                                           "`%s`" % f["feature"] if f["feature"] else ""))
        w("\n")
    w("### Subscription\n\nWhat `on()` returns: `off()` ends the subscription. Stopping a mod ends all of its own.\n\n")
    w("## Errors\n\nThrown as an exception whose name is the error's.\n\n| Error | When |\n|---|---|\n")
    for e in s["errors"]:
        w("| `%s` | %s |\n" % (e["name"], " ".join(e["doc"].split())))
    w("\n## Phases\n\nWhere in the frame script runs (the spec's 7.4). Within a phase, events fire in their order, each "
      "to every\nsubscribed mod in load order, one callback at a time.\n\n| Phase | Thread | Events | Where |\n|---|---|---|---|\n")
    for p in s["phases"]:
        evs = sorted([e for n in s["namespaces"] for e in n["events"] if e["phase"] == p["name"]],
                     key=lambda e: e["order"])
        w("| `%s` | %s | %s | %s |\n" % (p["name"], p["thread"], ", ".join("`%s`" % e["path"] for e in evs),
                                       " ".join(p["doc"].split())))
    w("\n## Features\n\nWhat `longshot.has()` and a manifest's `requires` name. A build lacking one says false; "
      "the global's own\nmembers always exist and have none.\n\n| Feature | Kind |\n|---|---|\n")
    for f in s["features"]:
        w("| `%s` | %s |\n" % (f["name"], f["kind"]))
    return "".join(o)


def emit_permissions(s):
    o = [md_header(s, "Modding API permissions, version %s" % s["version"])]
    w = o.append
    w("Each permission a manifest can ask for, what the player is told at the grant, its risk, and what in the API\n"
      "needs it ([the reference](reference.md)). This table grows with the namespaces: the spec's full list (12.4)\n"
      "arrives one permission at a time, with its first user. Members marked `none` need no grant.\n\n")
    w("| Permission | The player is told | Risk | Since | Needed by |\n|---|---|---|---|---|\n")
    for p in s["permissions"]:
        users = ["`longshot.%s`" % f["path"] for n in s["namespaces"] for f in n["functions"] if f["permission"] == p["name"]]
        users += ["`%s` event" % e["path"] for n in s["namespaces"] for e in n["events"] if e["permission"] == p["name"]]
        w("| `%s` | %s | %s | %s | %s |\n" % (p["name"], p["told"], p["risk"], p["since"], ", ".join(users)))
    none = ["`longshot.%s`" % f["path"] for n in s["namespaces"] for f in n["functions"] if f["permission"] == "none"]
    w("\nNeeding no permission: %s.\n" % ", ".join(none))
    return "".join(o)


# ---- main ----

def guide_blocks(s):
    """The generated blocks of the author's guide, by name."""
    ns = ["| Namespace | What it is | Permission | Reference |", "|---|---|---|---|"]
    for n in s["namespaces"]:
        perms = sorted({f["permission"] for f in n["functions"] + n["events"]})
        first = " ".join(n["doc"].split()).split(". ")[0].rstrip(".") + "."
        ns.append("| `%s` | %s | %s | [%s](reference.md#%s) |" % (
            "longshot" if n["name"] == ROOT_NS else "longshot." + n["name"], first,
            ", ".join("`%s`" % p for p in perms), n["name"], md_anchor(n["name"])))
    ev = ["| Event | Fires | Thread | Order | Permission | Carries |", "|---|---|---|---|---|---|"]
    phases = [p["name"] for p in s["phases"]]
    for e in sorted([e for n in s["namespaces"] for e in n["events"]], key=lambda e: (phases.index(e["phase"]), e["order"])):
        ev.append("| `longshot.%s.on(\"%s\")` | at the `%s` phase | %s | %d | `%s` | [%s](reference.md#%s) |" % (
            e["path"].rsplit(".", 1)[0], e["name"], e["phase"], e["thread"], e["order"], e["permission"],
            e["payload"], md_anchor(e["payload"])))
    ph = ["| Phase | Thread | Where |", "|---|---|---|"]
    for p in s["phases"]:
        ph.append("| `%s` | %s | %s |" % (p["name"], p["thread"], " ".join(p["doc"].split())))
    perm = ["| Permission | The player is told | Risk |", "|---|---|---|"]
    for p in s["permissions"]:
        perm.append("| `%s` | %s | %s |" % (p["name"], p["told"], p["risk"]))
    feat = ", ".join("`%s`" % f["name"] for f in s["features"])
    return {"version": "This guide describes API **%s** (schema sha256 `%s`)." % (s["version"], s["hash"][:16]),
            "namespaces": "\n".join(ns), "events": "\n".join(ev), "phases": "\n".join(ph),
            "permissions": "\n".join(perm), "features": feat}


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
    return out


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


SERVICES = "modapi/packages/mod-tools/lib/services.js"


def check_fakes(s):
    """Every function has its fake in the fake game, and every event its payload, and nothing else (read as text)."""
    path = ROOT / SERVICES
    if not path.exists():
        return ["%s is missing" % SERVICES]
    src = path.read_text(encoding="utf-8")
    bad = []
    for table, want in (("services", [f["path"] for n in s["namespaces"] for f in n["functions"]]),
                        ("events", [e["path"] for n in s["namespaces"] for e in n["events"]])):
        m = re.search(r"^export const %s = \{\n(.*?)^\};" % table, src, re.S | re.M)
        if not m:
            bad.append("%s: no 'export const %s = {' ... '};' block" % (SERVICES, table))
            continue
        have = re.findall(r'^  "([^"]+)":', m.group(1), re.M)
        for p in sorted(set(want) - set(have)):
            bad.append("%s: %s has no fake in '%s' (a schema function or event needs its fake)" % (SERVICES, p, table))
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
