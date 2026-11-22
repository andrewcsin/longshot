"""longshot/files and JSON modules in the real runtime, game-free: host/modapi/files.c (the path rules, the reader thread
whose reads settle text, bytes and json, the sync reads of the content module, list, exists, size) and host/modapi/runtime.c's
JSON modules (`import t from "./t.json" with { type: "json" }`), driven by tests/modrt_test.c as tests/test_modrt.py builds
it. What it checks:

  - the path rules: `..`, an absolute path, a drive letter or any ':', a backslash, a '.' name, node_modules, a link out
    of the folder (a folder and a file), a name whose case is not the disk's;
  - the reads: text, bytes and json settled at a later frame; a missing file and a folder NotFoundError; a file that is
    not UTF-8 or not JSON (a byte order mark, a comment, too deep) ArgumentError; one over 4 MB LimitError; more than
    16 MB waiting at once LimitError at the call; a file changed on disk read as it is now;
  - list, exists and size; textSync in the mod's script ContextError;
  - JSON modules: the value, the same one for two importers, one in TypeScript the game compiles (its attribute kept),
    and each refusal (no attribute, another type, not JSON, missing, over 4 MB, a '.' name);
  - the content module's context: its sync reads and a JSON import, text() refused there;
  - a packaged mod (.lsmod): its JSON module and its reads come from the package.

The fake game's half: assets/modding/packages/mod-tools/test/files.test.mjs.

    python -I tests/test_mod_files.py [--cc gcc]
"""
import argparse
import importlib.util
import json
import os
import re
from pathlib import Path
import shutil
import sys
import tempfile
import zipfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]

_spec = importlib.util.spec_from_file_location("test_modrt", ROOT / "tests" / "test_modrt.py")
modrt = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(modrt)

MB4 = 4 << 20

PRELUDE = r"""
import files from "longshot/files";
import log from "longshot/log";
const t = async (name, f) => {
  try { log.info(name + " = " + JSON.stringify(await f())); } catch (e) { log.info(name + " ! " + e.name); }
};
const s = (name, f) => {
  try { log.info(name + " = " + JSON.stringify(f())); } catch (e) { log.info(name + " ! " + e.name); }
};
"""

READS = PRELUDE + r"""
import table from "./data/table.json" with { type: "json" };
import again from "./data/again.js";
log.info("import = " + JSON.stringify(table) + " " + (again === table));
s("list", () => files.list(""));
s("listdata", () => files.list("data"));
s("listnone", () => files.list("nope"));
s("listfile", () => files.list("data/note.txt"));
s("exists", () => files.exists("data/table.json"));
s("existsno", () => files.exists("data/no.json"));
s("existsdir", () => files.exists("data"));
s("size", () => files.size("data/note.txt"));
s("sizeno", () => files.size("no.txt"));
s("sizedot", () => files.size(".env"));
s("textSync", () => files.textSync("data/note.txt"));
t("text", () => files.text("data/note.txt"));
t("bytes", async () => Array.from(new Uint8Array(await files.bytes("data/b.bin"))));
t("frozen", async () => Object.isFrozen(await files.bytes("data/b.bin")));
t("json", () => files.json("data/table.json"));
t("missing", () => files.text("data/none.txt"));
t("folder", () => files.text("data"));
t("badjson", () => files.json("data/bad.json"));
t("comment", () => files.json("data/comment.json"));
t("bom", () => files.json("data/bom.json"));
t("deep", () => files.json("data/deep.json"));
t("deep255", async () => typeof (await files.json("data/deep255.json")));
t("notutf8", () => files.text("data/latin1.txt"));
t("latinbytes", async () => (await files.bytes("data/latin1.txt")).byteLength);
t("big", () => files.text("big.txt"));
t("dotdot", () => files.text("../outside.txt"));
t("inner", () => files.text("data/../data/note.txt"));
t("abs", () => files.text("/etc/hostname"));
t("drive", () => files.text("C:/x.txt"));
t("colon", () => files.text("data/a:b"));
t("backslash", () => files.text("data\\note.txt"));
t("empty", () => files.text(""));
t("dot", () => files.text(".env"));
t("dotdir", () => files.text(".git/config"));
t("nodemod", () => files.text("node_modules/x/index.js"));
t("linkdir", () => files.text("out/secret.txt"));
t("linkfile", () => files.text("data/linked.txt"));
t("case", () => files.text("Data/note.txt"));
"""


def write(folder, rel, data):
    p = folder / rel
    p.parent.mkdir(parents=True, exist_ok=True)
    (p.write_bytes if isinstance(data, bytes) else lambda d: p.write_text(d, encoding="utf-8"))(data)
    return p


def mod(tmp, name, main, files=None, manifest=None):
    root = tmp / name
    root.mkdir(parents=True)
    m = {"id": "local/" + name, "name": name, "version": "1.0.0", "api": "0.1", "runtime": "js", "entry": "main.js",
         "permissions": ["state.read"]}
    m.update(manifest or {})
    write(root, "mod.json", json.dumps(m))
    write(root, "main.js", main)
    for rel, data in (files or {}).items():
        write(root, rel, data)
    return root


def said(lines, mid):
    """What the mod logged by name: name = <JSON> as the JSON, name ! <error> as "! <error>" """
    out = {}
    for l in modrt.mod_lines(lines, mid):
        m = re.match(r"(\S+) (=|!) (.*)$", l)
        if m:
            out[m[1]] = m[3] if m[2] == "=" else "! " + m[3]
    return out


def deep(n):
    return "[" * n + "]" * n


def check_reads(exe, tmp, c):
    outside = tmp / "outside"
    write(outside, "secret.txt", "not the mod's")
    root = mod(tmp, "reads", READS, {
        "data/table.json": '\n  {"name": "table", "rows": [1, 2.5, "x", null, true], "nested": {"a": {}}}\n',
        "data/again.js": 'import t from "./table.json" with { type: "json" };\nexport default t;\n',
        "data/note.txt": "héllo\n",
        "data/b.bin": bytes([0, 1, 254, 255]),
        "data/bad.json": '{"a": 1,}',
        "data/comment.json": '{"a": 1} // no',
        "data/bom.json": b"\xef\xbb\xbf{}",
        "data/deep.json": deep(256),
        "data/deep255.json": deep(255),
        "data/latin1.txt": "café".encode("latin-1"),
        "big.txt": b"a" * (MB4 + 1),
        ".env": "TOKEN=secret",
        ".git/config": "x",
        "node_modules/x/index.js": "x",
    })
    os.symlink(outside, root / "out")
    os.symlink(outside / "secret.txt", root / "data" / "linked.txt")
    lines = modrt.drive(exe, ["grant state.read", "run local/reads %s main.js" % root, "fileswait", "frames 1",
                              "fileswait", "frames 1"])
    got = said(lines, "local/reads")
    c.true("files: the mod ran", "run ok" in lines, "\n".join(lines))
    want = {
        "import": '{"name":"table","rows":[1,2.5,"x",null,true],"nested":{"a":{}}} true',
        "list": json.dumps(["big.txt", "data/again.js", "data/b.bin", "data/bad.json", "data/bom.json", "data/comment.json",
                            "data/deep.json", "data/deep255.json", "data/latin1.txt", "data/note.txt", "data/table.json",
                            "main.js", "mod.json"], separators=(",", ":")),
        "listdata": json.dumps(["data/again.js", "data/b.bin", "data/bad.json", "data/bom.json", "data/comment.json",
                                "data/deep.json", "data/deep255.json", "data/latin1.txt", "data/note.txt",
                                "data/table.json"], separators=(",", ":")),
        "listnone": "! NotFoundError", "listfile": "! NotFoundError",
        "exists": "true", "existsno": "false", "existsdir": "false", "size": "7", "sizeno": "null",
        "sizedot": "! ArgumentError", "textSync": "! ContextError",
        "text": '"héllo\\n"', "bytes": "[0,1,254,255]", "frozen": "true",
        "json": '{"name":"table","rows":[1,2.5,"x",null,true],"nested":{"a":{}}}',
        "missing": "! NotFoundError", "folder": "! NotFoundError", "badjson": "! ArgumentError",
        "comment": "! ArgumentError", "bom": "! ArgumentError", "deep": "! ArgumentError", "deep255": '"object"',
        "notutf8": "! ArgumentError", "latinbytes": "4", "big": "! LimitError",
        "dotdot": "! ArgumentError", "inner": "! ArgumentError", "abs": "! ArgumentError", "drive": "! ArgumentError",
        "colon": "! ArgumentError", "backslash": "! ArgumentError", "empty": "! ArgumentError", "dot": "! ArgumentError",
        "dotdir": "! ArgumentError", "nodemod": "! ArgumentError", "linkdir": "! NotFoundError",
        "linkfile": "! NotFoundError", "case": "! NotFoundError",
    }
    for k, v in want.items():
        c.eq("files: " + k, got.get(k), v)
    c.true("files: the reader thread done", lines.count("filesidle 1") == 2, "\n".join(lines))


PENDING = PRELUDE + r"""
import { update } from "longshot/game";
t("first", () => files.text("note.txt"));
const reads = [];
let limits = 0;
for (let i = 0; i < 8; i++) {
  try { reads.push(files.bytes("four.bin")); } catch (e) { if (e.name === "LimitError") limits++; }
}
log.info("calls " + reads.length + " " + limits);
Promise.all(reads).then((all) => log.info("read " + all.map((b) => b.byteLength).join(",")));
t("small", () => files.text("note.txt"));
update.on((e) => { if (e.frame === 3) t("again", () => files.text("note.txt")); });
"""


def check_pending_and_fresh(exe, tmp, c):
    """16 MB of reads waiting at once at most (four 4 MB files: the fifth refused at the call, LimitError), and nothing
    kept: a file changed on disk between two reads is read as it is now"""
    root = mod(tmp, "pending", PENDING, {"four.bin": b"\0" * MB4, "note.txt": "one\n"})
    lines = modrt.drive(exe, ["grant state.read", "run local/pending %s main.js" % root, "fileswait", "frames 1",
                              "append %s" % (root / "note.txt"), "frames 3", "fileswait", "frames 1"])
    got = modrt.mod_lines(lines, "local/pending")
    calls = next((l for l in got if l.startswith("calls ")), "")
    n = [int(x) for x in calls.split()[1:]] if calls else [0, 0]
    c.true("files: 16 MB waiting at once: four reads of 4 MB taken, then LimitError at the call",
           len(n) == 2 and n[0] >= 4 and n[1] >= 1 and n[0] + n[1] == 8, calls)
    c.true("files: the reads taken settle", any(l.startswith("read 4194304,4194304,4194304,4194304") for l in got),
           "\n".join(got))
    c.true("files: read as it was", 'first = "one\\n"' in got, "\n".join(got))
    c.true("files: past 16 MB waiting, a small read refused too (LimitError at the call)", "small ! LimitError" in got,
           "\n".join(got))
    c.true("files: changed on disk, read as it is now", 'again = "one\\n// changed\\n"' in got, "\n".join(got))


def check_json_imports(exe, tmp, c):
    cases = [
        ("noattr", 'import t from "./t.json";\n', {"t.json": "{}"}, "SyntaxError", 'with { type: "json" }'),
        ("othertype", 'import t from "./t.json" with { type: "css" };\n', {"t.json": "{}"}, "SyntaxError", "only"),
        ("jsonjs", 'import t from "./t.js" with { type: "json" };\n', {"t.js": "export default 1;"}, "SyntaxError",
         "a .json file"),
        ("notjson", 'import t from "./t.json" with { type: "json" };\n', {"t.json": "{a: 1}"}, "SyntaxError", "not JSON"),
        ("missing", 'import t from "./none.json" with { type: "json" };\n', {}, "ReferenceError", "no such file"),
        ("toobig", 'import t from "./t.json" with { type: "json" };\n', {"t.json": " " * MB4 + "{}"}, "ReferenceError",
         "more than"),
        ("dotname", 'import t from "./.t.json" with { type: "json" };\n', {".t.json": "{}"}, "ReferenceError", "never read"),
    ]
    for name, main, files, err, words in cases:
        root = mod(tmp, "imp" + name, main, files)
        lines = modrt.drive(exe, ["grant state.read", "run local/imp%s %s main.js" % (name, root)])
        failed = next((l for l in lines if l.startswith("run ")), "")
        c.true("json import %s: refused, %s" % (name, err), failed.startswith("run failed") and err in failed and
               words in failed, failed)


def check_typescript(exe, tmp, c):
    """A TypeScript module's JSON import, compiled by the game's compiler (host/modapi/ts.c, oxc): its attribute kept"""
    if not modrt.TS_LIB.is_file():
        print("no host/ts library (python -I scripts/longshot_ts.py build): the TypeScript JSON import is not checked")
        return
    root = mod(tmp, "tsjson", "", {"main.ts": 'import log from "longshot/log";\n'
                                              'import table from "./data/t.json" with { type: "json" };\n'
                                              'const n: number = table.rows.length;\nlog.info("ts = " + n);\n',
                                   "data/t.json": '{"rows": [1, 2, 3]}'}, {"entry": "main.ts"})
    lines = modrt.drive(exe, ["grant state.read", "run local/tsjson %s main.ts" % root])
    c.eq("json import: from TypeScript, compiled by the game", said(lines, "local/tsjson").get("ts"), "3")


CONTENT = PRELUDE + r"""
import table from "./data/table.json" with { type: "json" };
s("textSync", () => files.textSync("data/note.txt"));
s("bytesSync", () => Array.from(new Uint8Array(files.bytesSync("data/b.bin"))));
s("missing", () => files.textSync("data/none.txt"));
s("latin", () => files.textSync("data/latin1.txt"));
s("list", () => files.list("data"));
s("import", () => table.name);
s("async", () => files.text("data/note.txt"));
"""


def check_content_context(exe, tmp, c):
    root = mod(tmp, "content", CONTENT, {"data/table.json": '{"name": "c"}', "data/note.txt": "n", "data/b.bin": b"\x07",
                                         "data/latin1.txt": b"\xe9"})
    lines = modrt.drive(exe, ["runcontent local/content %s main.js" % root])
    got = said(lines, "local/content")
    c.true("content module: ran", "runcontent ok" in lines, "\n".join(lines))
    for k, v in {"textSync": '"n"', "bytesSync": "[7]", "missing": "! NotFoundError", "latin": "! ArgumentError",
                 "list": '["data/b.bin","data/latin1.txt","data/note.txt","data/table.json"]', "import": '"c"',
                 "async": "! ContextError"}.items():
        c.eq("content module: " + k, got.get(k), v)


def check_package(exe, tmp, c):
    mods, cache = tmp / "mods", tmp / "game" / "modcache"
    mods.mkdir()
    (tmp / "game").mkdir()
    pkg = mods / "a.data_1.0.0.lsmod"
    manifest = {"id": "a/data", "name": "Data", "version": "1.0.0", "api": "0.1", "runtime": "js", "entry": "main.js",
                "permissions": []}
    with zipfile.ZipFile(pkg, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("mod.json", json.dumps(manifest))
        z.writestr("main.js", PRELUDE + 'import data from "./data/t.json" with { type: "json" };\n'
                   'log.info("import = " + data.from);\nt("json", () => files.json("data/t.json"));\n'
                   's("list", () => files.list(""));\n')
        z.writestr("data/t.json", '{"from": "package"}')
    lines = modrt.drive(exe, ["found %s a.data_1.0.0.lsmod 1" % pkg, "listed a/data 1 - []", "resolve %s/" % cache,
                              "start", "frames 1", "fileswait", "frames 2"])
    got = said(lines, "a/data")
    c.eq("package: its JSON module, from the package", got.get("import"), "package")
    c.eq("package: its read, from the package", got.get("json"), '{"from":"package"}')
    c.eq("package: its files", got.get("list"), '["data/t.json","main.js","mod.json"]')


def source_checks(c):
    rt = (ROOT / "host/modapi/runtime.c").read_text(encoding="utf-8")
    c.true("runtime.c: the module loader takes the import attributes", "JS_SetModuleLoaderFunc2(m->rt, module_normalize, "
           "module_load, NULL, m);" in rt)
    c.true("runtime.c: a worker and the content module import longshot/files",
           rt.count('!strcmp(name, "longshot/files")') == 2)
    content = (ROOT / "host/modapi/content.c").read_text(encoding="utf-8")
    c.true("content.c: the plan's key counts the mod's other files (its data)",
           "h = mix(h, &names.others, sizeof names.others);" in content)
    files = (ROOT / "host/modapi/files.c").read_text(encoding="utf-8")
    c.true("files.c: the reads settle on the reader thread, not the call's",
           "static void run(const Job *j)" in files and "run(&j);" in files)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    c = modrt.Checks()
    source_checks(c)
    if os.name == "nt" or not shutil.which(a.cc):
        print("no %s (or Windows): only the source checks were run" % a.cc)
    else:
        with tempfile.TemporaryDirectory(prefix="longshot-modfiles-") as t:
            tmp = Path(t)
            exe = modrt.build(a.cc, tmp)
            for check in (check_reads, check_pending_and_fresh, check_json_imports, check_typescript, check_content_context,
                          check_package):
                sub = tmp / check.__name__
                sub.mkdir()
                try:
                    check(exe, sub, c)
                except Exception as e:
                    c.failures.append("%s: %r" % (check.__name__, e))
    for f in c.failures:
        print("FAIL:", f)
    if c.failures:
        return 1
    print("longshot/files and JSON modules: the path rules, the reads and their caps, list, exists, size, the imports, the "
          "content module's sync reads and a package's files pass")
    return 0


if __name__ == "__main__":
    sys.exit(main())
