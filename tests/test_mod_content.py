"""Game-free: the content stage's data (host/mod_content.c, host/mod_content_pack.c, host/mod_text.c, host/mod_patch.c's rows
and placements; Modding API spec 6.2, milestone M5 piece 6) and the fake game's twin of it (assets/modding/packages/mod-tools/lib/
fake-content.js). On made-up files only (no game data), checks:

- the vectors (tests/mod_vectors/content.json): each case's declarations give the same results (game names, placement ids,
  labels, or the same refusal) and the same output files in host/mod_content.c and in the fake game, and both are the
  vectors' own; a plan read back declares the same;
- mod-owned names: a mod's word is the FNV-1a 32 of its id, a placement's id the FNV-1a 64 of its parts (worked out here
  on their own), at most 63 bytes, refused past it;
- rows (mod_patch.h "rows"): a row copied from another under a new key at its sorted place, its ActorName renamed, "set"
  setting or adding paths; a whole row; set inside a row keeps the node's type; remove; a key there already, or a copy of
  a key not there, does not apply; two mods adding one key differently conflict, alike they do not;
- placements: an add with its Hash and Phive/Placement/ID as uint64, its Translate floats, its SRTHash a uint; set and
  remove by hash; a hash the file has does not apply;
- texts (host/mod_text.c): a message file read and written again is the same bytes (labels in their hash slots, 0xAB
  padding); set adds a label at the end or replaces one, remove takes one out; other members are kept; a file with a section
  this does not write, or no such member, fails with why;
- the pack builder: a new pack has the copied actor's members, a new ActorParam whose $parent is the copied one and whose
  Components name the new components, each the copied component (found through the $parent chain) with its changes and
  under the new name; a reference the actor has nowhere fails with why;
- content.read's reader (host/mod_read.c): a row by its key in a table whose rows are out of order, in either byte order,
  made JSON (64-bit past 2^53 as text, a hash map by its keys' text, binary null; nested past 64 refused); texts by label
  with the game's control tags left out and bytes that are not UTF-8 as U+FFFD; the languages' archive codes; the names a
  table or message file may have;
- the sources: the content module imports only longshot, longshot/log and longshot/content; host/mods.c runs the stage
  before it indexes a mod's files; the content context and content.add are in the schema.

python -I -B tests/test_mod_content.py [--cc gcc]
"""
import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import test_mod_patch as mp  # noqa: E402  (its made-up BYML, its reader, and its harness of host/mod_patch.c)
import test_mods_archives as arch  # noqa: E402  (its made-up SARC archives and their reader)

VECTORS = ROOT / "tests/mod_vectors/content.json"
WINDOWS = os.name == "nt"


def check(cond, what):
    if not cond:
        raise SystemExit("test_mod_content: FAIL: " + what)


HARNESS = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir_(p) _mkdir(p)
#else
#define mkdir_(p) mkdir(p, 0755)
#endif
#include "byml.h"
#include "mod_content.h"
#include "mod_patch.h"
#include "mod_text.h"
#include "mod_read.h"
static char *load(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long k = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = (char *)malloc((size_t)k + 1);
    *n = fread(b, 1, (size_t)k, f);
    b[*n] = 0;
    fclose(f);
    return b;
}
static void save(const char *path, const void *b, size_t n) {
    FILE *f = fopen(path, "wb");
    fwrite(b, 1, n, f);
    fclose(f);
}
static const char *outdir;
static int put(const char *rel, const uint8_t *data, size_t n, const char *from, void *ctx) {
    (void)ctx;
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", outdir, rel);
    for (char *q = p + strlen(outdir) + 1; *q; q++)
        if (*q == '/') *q = 0, mkdir_(p), *q = '/';
    if (!data) printf("asset %s %s\n", rel, from);
    else save(p, data, n);
    return 1;
}
static char *read_rel(const char *rel, size_t *n, void *ctx) {   /* ("pack:<actor>": <dir>/donor-<actor>.sarc) */
    char p[1024];
    if (!strncmp(rel, "pack:", 5)) snprintf(p, sizeof p, "%s/donor-%s.sarc", (const char *)ctx, rel + 5);
    else snprintf(p, sizeof p, "%s/%s", (const char *)ctx, rel);
    return load(p, n);
}
static void failed(int use, int op, const char *why, void *ctx) { (void)ctx; printf("failed %d %d %s\n", use, op, why); }
int main(int argc, char **argv) {
    if (argc < 3) return 2;
    if (!strcmp(argv[1], "content") && argc == 4) {   /* content <case> <outdir>: lines of the case, see the test */
        size_t n = 0;
        char *text = load(argv[2], &n), *line = text, mals[32][200], tables[3][200], mod[200] = "", lang[64] = "", flags[200] = "";
        const char *mp_[32];
        int nmals = 0;
        tables[0][0] = tables[1][0] = tables[2][0] = 0;
        ModContent *c = NULL;
        outdir = argv[3];
        while (line && *line) {
            char *end = strchr(line, '\n');
            if (end) *end = 0;
            if (!strncmp(line, "mod ", 4)) snprintf(mod, sizeof mod, "%s", line + 4);
            else if (!strncmp(line, "lang ", 5)) snprintf(lang, sizeof lang, "%s", line + 5);
            else if (!strncmp(line, "mals ", 5) && nmals < 32) snprintf(mals[nmals++], 200, "%s", line + 5);
            else if (!strncmp(line, "flags ", 6)) snprintf(flags, sizeof flags, "%s", line + 6);
            else if (!strncmp(line, "table ", 6)) {
                const int t = atoi(line + 6);
                if (t >= 0 && t < 3) snprintf(tables[t], 200, "%s", strchr(line + 6, ' ') + 1);
            } else if (!strncmp(line, "decl ", 5)) {
                if (!c) c = mod_content_new(mod, lang);
                char *tab = strchr(line + 5, '\t'), out[64], why[300];
                *tab = 0;
                if (mod_content_declare(c, line + 5, tab + 1, strlen(tab + 1), out, sizeof out, why, sizeof why)) printf("result %s\n", out);
                else printf("error %s\n", why);
            }
            line = end ? end + 1 : NULL;
        }
        if (!c) c = mod_content_new(mod, lang);
        for (int i = 0; i < nmals; i++) mp_[i] = mals[i];
        ModContentGame g = {mp_, nmals, tables[0][0] ? tables[0] : NULL, tables[1][0] ? tables[1] : NULL, tables[2][0] ? tables[2] : NULL,
                            flags[0] ? flags : NULL};
        char why[300];
        if (!mod_content_outputs(c, &g, put, NULL, why, sizeof why)) printf("outputs %s\n", why);
        size_t pn = 0;
        char *plan = mod_content_plan(c, &pn);
        ModContent *again = mod_content_from_plan(mod, lang, plan, pn, why, sizeof why);
        printf("plan %s %d\n", again ? "read" : why, mod_content_count(again));
        for (int i = 0; again && i < mod_content_count(again); i++) {
            const char *a, *b;
            mod_content_entry(again, i, NULL, NULL, &a), mod_content_entry(c, i, NULL, NULL, &b);
            if (strcmp(a, b)) printf("plan differs at %d\n", i);
        }
        mod_content_free(again), mod_content_free(c), free(plan), free(text);
        return 0;
    }
    if (!strcmp(argv[1], "texts") && argc >= 5) {   /* texts <sarc> <out> <patch>...: applied in their order (layers 0, 1...) */
        size_t n = 0;
        char *sarc = load(argv[2], &n);
        ModPatch p[8];
        ModPatchUse uses[8];
        int nuses = 0;
        for (int i = 4; i < argc && nuses < 8; i++) {
            size_t len = 0;
            char *t = load(argv[i], &len), why[256];
            if (!mod_patch_parse(t, len, &p[nuses], why, sizeof why)) return printf("refused %s\n", why), 0;
            uses[nuses] = (ModPatchUse){&p[nuses], nuses};
            nuses++;
            free(t);
        }
        printf("conflicts %d\n", mod_patch_conflicts(uses, nuses, NULL, NULL));
        int applied = 0;
        size_t out_n = 0;
        uint8_t *out = mod_text_apply((const uint8_t *)sarc, n, uses, nuses, failed, NULL, &applied, &out_n);
        printf("applied %d\n", applied);
        if (out) save(argv[3], out, out_n);
        return 0;
    }
    if (!strcmp(argv[1], "msbt") && argc == 4) {   /* msbt <in> <out>: read and written again */
        size_t n = 0;
        char *in = load(argv[2], &n);
        Msbt m;
        const char *why = NULL;
        if (!msbt_read((const uint8_t *)in, n, &m, &why)) return printf("refused %s\n", why), 0;
        size_t out_n = 0;
        uint8_t *out = msbt_write(&m, &out_n);
        printf("entries %d slots %u other %d\n", m.n, (unsigned)m.slots, m.other);
        if (out) save(argv[3], out, out_n);
        return 0;
    }
    if (!strcmp(argv[1], "pack") && argc == 6) {   /* pack <base> <spec> <dir> <out> */
        size_t bn = 0, sn = 0, on = 0;
        char *base = load(argv[2], &bn), *spec = load(argv[3], &sn), why[300];
        uint8_t *out = NULL;
        if (!mod_content_pack((const uint8_t *)base, bn, spec, sn, read_rel, argv[4], &out, &on, why, sizeof why))
            return printf("failed %s\n", why), 0;
        save(argv[5], out, on);
        printf("made %zu\n", on);
        return 0;
    }
    if (!strcmp(argv[1], "component") && argc == 5) {   /* component <pack> <actor> <ref>: content.read's component */
        size_t n = 0, jn = 0;
        char *pack = load(argv[2], &n), file[300], why[300], *json = NULL;
        const char *jwhy = NULL;
        Byml doc;
        if (!mod_content_component((const uint8_t *)pack, n, argv[3], argv[4], &doc, file, sizeof file, why, sizeof why))
            return printf("none %s\n", why), 0;
        size_t bn = 0;
        uint8_t *bytes = byml_write(&doc, &bn);
        if (!bytes || mod_read_doc_json(bytes, bn, &json, &jn, &jwhy) < 0) return printf("failed %s\n", jwhy ? jwhy : "write"), 0;
        printf("file %s\ncomponent %s\n", file, json);
        free(json), free(bytes), byml_free(&doc), free(pack);
        return 0;
    }
    if (!strcmp(argv[1], "uses") && argc == 4) {   /* uses <pack> <ref>: what a removal is refused by */
        size_t n = 0;
        char *pack = load(argv[2], &n), node[120], file[200];
        const int r = mod_content_tree_uses((const uint8_t *)pack, n, argv[3], node, sizeof node, file, sizeof file);
        printf(r ? "used %s %s\n" : "unused\n", node, file);
        return 0;
    }
    if (!strcmp(argv[1], "row") && argc == 4) {   /* row <table file> <key>: content.read's row (mod_read.h) */
        size_t n = 0;
        const char *why = NULL;
        uint8_t *d = (uint8_t *)load(argv[2], &n);
        ModReadTable *t = mod_read_table(d, n, &why);
        if (!t) return printf("refused %s\n", why), 0;
        char *json = NULL;
        size_t len = 0;
        const int r = mod_read_table_row(t, argv[3], strlen(argv[3]), &json, &len, &why);
        printf("rows %d\n", mod_read_table_rows(t));
        if (r > 0) printf("row %s\n", json);
        else printf(r ? "failed %s\n" : "none%s\n", r ? why : "");
        free(json), mod_read_table_free(t);
        return 0;
    }
    if (!strcmp(argv[1], "text") && argc >= 5) {   /* text <sarc> <file> <label>...: each label's plain text */
        size_t n = 0;
        const char *why = NULL;
        uint8_t *d = (uint8_t *)load(argv[2], &n);
        ModReadTexts *t = mod_read_texts(d, n, &why);
        if (!t) return printf("refused %s\n", why), 0;
        for (int i = 4; i < argc; i++) {
            char *out = NULL;
            size_t len = 0;
            const int r = mod_read_text(t, argv[3], argv[i], &out, &len, &why);
            if (r > 0) printf("text %s\n", out);
            else printf(r ? "failed %s\n" : "none%s\n", r ? why : "");
            free(out);
        }
        mod_read_texts_free(t);
        return 0;
    }
    if (!strcmp(argv[1], "placements") && argc >= 4) {   /* placements <map file> <layer> [param ("" none)] [actor]: content.read's placements */
        size_t n = 0, len = 0;
        const char *why = NULL;
        char *json = NULL;
        int count = 0;
        uint8_t *d = (uint8_t *)load(argv[2], &n);
        const int r = mod_read_placements_json(d, n, argv[3], NULL, argc > 4 && argv[4][0] ? argv[4] : NULL, argc > 5 ? argv[5] : NULL,
                                               &json, &len, &count, &why);
        if (r < 0) printf("refused %s\n", why);
        else printf("count %d\nplacements [%s]\n", count, json ? json : "");
        free(json), free(d);
        return 0;
    }
    if (!strcmp(argv[1], "code") && argc == 3) {   /* code <language>: its archive's code */
        const char *c = mod_read_archive_code(argv[2], strlen(argv[2]));
        printf("code %s\n", c ? c : "none");
        return 0;
    }
    if (!strcmp(argv[1], "nameok") && argc == 4) {   /* nameok <kind> <name> */
        printf("ok %d\n", mod_read_name_ok(argv[3], strlen(argv[3]), atoi(argv[2])));
        return 0;
    }
    return 2;
}
'''


class Harness:
    def __init__(self, cc, tmp):
        self.tmp = tmp
        (tmp / "content_harness.c").write_text(HARNESS, encoding="utf-8")
        self.exe = tmp / ("content_harness.exe" if WINDOWS else "content_harness")
        srcs = ["mod_content.c", "mod_content_pack.c", "mod_ainb.c", "mod_ainb_model.c", "mod_ainb_add.c", "mod_json.c", "mod_patch.c", "mod_text.c", "byml.c",
                "restbl.c", "mod_read.c"]
        subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(tmp / "content_harness.c")]
                       + [str(ROOT / "host" / f) for f in srcs] + ["-o", str(self.exe), "-lm"], check=True)
        self.n = 0

    def run(self, *args):
        r = subprocess.run([str(self.exe), *map(str, args)], capture_output=True, text=True, encoding="utf-8", timeout=60)
        check(r.returncode == 0, "the harness failed (exit %d) on %s\n%s%s" % (r.returncode, args[0], r.stdout, r.stderr))
        return r.stdout

    def fresh(self, name):
        self.n += 1
        d = self.tmp / ("%s%d" % (name, self.n))
        d.mkdir()
        return d


# ---- the vectors, in C and in the fake game
def read_outputs(d):
    out = {}
    for f in sorted(d.rglob("*")):
        if f.is_file():
            rel = f.relative_to(d).as_posix()
            out[rel] = f.read_text(encoding="utf-8") if rel.endswith(".txt") else json.loads(f.read_text(encoding="utf-8"))
    return out


def c_case(h, case):
    lines = ["mod " + case["mod"], "lang " + case.get("defaultLanguage", "")]
    lines += ["mals " + m for m in case["game"]["mals"]]
    if case["game"].get("flags"):
        lines.append("flags " + case["game"]["flags"])
    for i, t in enumerate(("ActorInfo", "GameActorInfo", "PouchActorInfo")):
        if case["game"]["tables"].get(t):
            lines.append("table %d %s" % (i, case["game"]["tables"][t]))
    lines += ["decl %s\t%s" % (d["kind"], json.dumps(d["def"], ensure_ascii=False)) for d in case["decls"]]
    d = h.fresh("case")
    (d / "case.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    out = d / "out"
    out.mkdir()
    text = h.run("content", d / "case.txt", out)
    results, assets, plan = [], {}, None
    for line in text.splitlines():
        w = line.split(" ", 1)
        if w[0] == "result":
            results.append({"result": w[1]})
        elif w[0] == "error":
            results.append({"error": w[1]})
        elif w[0] == "asset":
            rel, frm = w[1].split(" ", 1)
            assets[rel] = {"from": frm}
        elif w[0] == "plan":
            plan = w[1]
        elif w[0] == "outputs":
            check(False, "%s: the outputs failed: %s" % (case["name"], w[1]))
    outputs = read_outputs(out)
    outputs.update(assets)
    ok = sum(1 for r in results if "result" in r)
    check(plan == "read %d" % ok and "plan differs" not in text, "%s: the plan read back is not the declarations: %s" % (case["name"], plan))
    return results, outputs


def same_results(got, want):
    """a result the same; an error the same when the vector's text is in it"""
    if len(got) != len(want):
        return False
    for g, w in zip(got, want):
        if "result" in w and g.get("result") != w["result"]:
            return False
        if "error" in w and w["error"] not in g.get("error", "\0"):
            return False
    return True


def vector_checks(h):
    vectors = json.loads(VECTORS.read_text(encoding="utf-8"))
    check(vectors["cases"], "no cases in the vectors")
    for case in vectors["cases"]:
        results, outputs = c_case(h, case)
        check(same_results(results, case["results"]), "%s (C): the results are %s, not the vectors' %s" % (case["name"], results, case["results"]))
        check(outputs == case["outputs"], "%s (C): the outputs differ from the vectors':\n%s\n%s" % (
            case["name"], json.dumps(outputs, indent=1, sort_keys=True)[:3000], json.dumps(case["outputs"], indent=1, sort_keys=True)[:3000]))
    node = shutil.which("node")
    if not node:
        print("SKIP: no node on the PATH: the fake game's content stage was not compared with the vectors")
    else:
        r = subprocess.run([node, str(ROOT / "tests/mod_content_fake.mjs"), str(VECTORS)], capture_output=True, text=True,
                           encoding="utf-8", timeout=120)
        check(r.returncode == 0, "the fake game's content stage failed:\n%s%s" % (r.stdout, r.stderr))
        for case, got in zip(vectors["cases"], json.loads(r.stdout)):
            check(same_results(got["results"], case["results"]), "%s (fake game): the results are %s, not the vectors' %s" % (
                case["name"], got["results"], case["results"]))
            check(got["outputs"] == case["outputs"], "%s (fake game): the outputs differ from the vectors':\n%s" % (
                case["name"], json.dumps(got["outputs"], indent=1, sort_keys=True)[:3000]))
        print("ok: the fake game's content stage makes the vectors' results and files")
    print("ok: host/mod_content.c makes the vectors' results and files (%d cases), and reads its plans back" % len(vectors["cases"]))


def fnv32(s):
    h = 0x811c9dc5
    for b in s.encode():
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h


def fnv64(*parts):
    h = 0xcbf29ce484222325
    for p in parts:
        for b in p.encode() + b"\0":
            h = ((h ^ b) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


def name_checks(h):
    vectors = json.loads(VECTORS.read_text(encoding="utf-8"))
    for case in vectors["cases"]:
        word = "M%08x" % fnv32(case["mod"])
        for d, r in zip(case["decls"], case["results"]):
            if "result" not in r:
                continue
            if d["kind"] in ("item", "actor"):
                at = d["def"]["from"].find("_")
                cat = d["def"]["from"][:at] if at > 0 else "Mod"
                check(r["result"] == "%s_%s_%s" % (cat, word, d["def"]["id"]) and len(r["result"]) <= 63,
                      "%s: %s's game name is not <category>_<word>_<id>" % (case["name"], d["def"]["id"]))
            if d["kind"] == "place":
                m = d["def"]["map"]
                f = "Banc/%s/%s_%s_%s.bcett.byml.zs" % (m, m, "Adult" if d["def"].get("age") == "adult" else "Child",
                                                         "Static" if d["def"].get("layer") == "static" else "Dynamic")
                check(r["result"] == "0x%016x" % fnv64("longshot content place", case["mod"], f, d["def"]["id"]),
                      "%s: placement %s's id is not its FNV-1a 64" % (case["name"], d["def"]["id"]))
    print("ok: mod-owned names: the word, the game names and the placement ids are the rules' own")


# ---- rows and placements (host/mod_patch.c, through test_mod_patch's harness)
def rows_checks(ph):
    I, F = mp.I, mp.F
    table = [{"__RowId": "A_One", "ActorName": "A_One", "Radius": F(4.0), "Sub": {"X": I(1)}},
             {"__RowId": "B_Two", "Radius": F(2.0)}, {"__RowId": "D_Four", "Radius": F(1.0)}]
    doc = mp.byml(table)
    r = ph.run(doc, (0, {"target": "RSDB/T.Product.1.rstbl.byml.zs", "rows": [
        {"op": "add", "key": "C_New", "from": "A_One", "set": {"Radius": 9.5, "Sub/X": 7, "Extra": "e"}},
        {"op": "add", "key": "AA_Whole", "value": {"Radius": 1.5}},
        {"op": "set", "key": "B_Two", "path": "Radius", "value": 3},
        {"op": "remove", "key": "D_Four"},
        {"op": "add", "key": "B_Two", "from": "A_One"},
        {"op": "add", "key": "E_X", "from": "Z_None"},
        {"op": "set", "key": "Z_None", "path": "Radius", "value": 1}]}))
    rows = r["doc"]
    check([x["__RowId"] for x in rows] == ["AA_Whole", "A_One", "B_Two", "C_New"], "rows: not at their sorted places: %r" % rows)
    new = rows[3]
    check(new["ActorName"] == "C_New" and new["Radius"] == F(9.5) and new["Sub"] == {"X": I(7)} and new["Extra"] == "e",
          "rows: the copy, its ActorName or its set paths: %r" % new)
    check(rows[0] == {"__RowId": "AA_Whole", "Radius": F(1.5)}, "rows: a whole row: %r" % rows[0])
    check(rows[2]["Radius"] == F(3.0), "rows: set inside a row keeps the node's type: %r" % rows[2])
    check(r["applied"] == 4 and [f[1] for f in r["failed"]] == [4, 5, 6], "rows: what applied and what did not: %r" % r["failed"])
    check("already" in r["failed"][0][2] and "copies" in r["failed"][1][2], "rows: why an op does not apply: %r" % r["failed"])
    # (a copy with no "set": the row as it is under the new key. It crashed the game at its start: an actor({ from })
    #  with nothing changed, as tests/game-features/content's pot, made such an op)
    r = ph.run(doc, (0, {"target": "RSDB/T.Product.1.rstbl.byml.zs", "rows": [{"op": "add", "key": "F_Copy", "from": "A_One"}]}))
    check(r["applied"] == 1 and not r["failed"], "rows: a copy with no set: %r" % r["failed"])
    copy = [x for x in r["doc"] if x["__RowId"] == "F_Copy"]
    check(copy and copy[0]["ActorName"] == "F_Copy" and copy[0]["Radius"] == F(4.0), "rows: a copy with no set: %r" % copy)
    add = lambda v: {"target": "RSDB/T.Product.1.rstbl.byml.zs", "rows": [{"op": "add", "key": "C_New", "from": "A_One", "set": v}]}
    r = ph.run(doc, (0, add({"Radius": 1})), (1, add({"Radius": 2})))
    check(r["conflicts"] == [("C_New", 0, 1)], "rows: two mods adding one key differently do not conflict: %r" % r["conflicts"])
    r = ph.run(doc, (0, add({"Radius": 1})), (1, add({"Radius": 1})))
    check(r["conflicts"] == [], "rows: two mods adding one key alike conflict: %r" % r["conflicts"])
    print("ok: rows: copied, whole, set, removed at their sorted places; conflicts by key")


def placements_checks(ph):
    doc = mp.byml({"Actors": [{"Gyaml": "Obj_A", "Hash": mp.U64(5), "Translate": [mp.F(1.0), mp.F(2.0), mp.F(3.0)]},
                              {"Gyaml": "Obj_B", "Hash": mp.U64(6)}], "FilePath": "x"})
    r = ph.run(doc, (0, {"target": "Banc/M/M_Child_Dynamic.bcett.byml.zs", "placements": [
        {"op": "add", "hash": "0x8000000000000001", "value": {"Gyaml": "Obj_New", "Translate": [1, -2, 3.5], "SRTHash": 7,
                                                             "Dynamic": {"Drop__DropActor": "Obj_A"}}},
        {"op": "set", "hash": "0x5", "path": "Translate/1", "value": 9},
        {"op": "remove", "hash": "0x6"},
        {"op": "add", "hash": "0x5", "value": {"Gyaml": "Obj_C"}}]}))
    acts = r["doc"]["Actors"]
    check([a["Gyaml"] for a in acts] == ["Obj_A", "Obj_New"], "placements: %r" % acts)
    n = acts[1]
    check(n["Hash"] == mp.U64(0x8000000000000001) and n["Phive"] == {"Placement": {"ID": mp.U64(0x8000000000000001)}},
          "placements: an add's Hash and Phive/Placement/ID: %r" % n)
    check(n["Translate"] == [mp.F(1.0), mp.F(-2.0), mp.F(3.5)] and n["SRTHash"] == mp.U(7), "placements: floats and the SRTHash: %r" % n)
    check(acts[0]["Translate"][1] == mp.F(9.0), "placements: set keeps the float: %r" % acts[0])
    check(r["applied"] == 3 and [f[1] for f in r["failed"]] == [3], "placements: a hash the file has: %r" % r["failed"])
    print("ok: placements: added with their ids, set and removed by hash")


# ---- message files (host/mod_text.c)
def label_slot(label, slots):
    h = 0
    for b in label.encode():
        h = (h * 0x492 + b) & 0xFFFFFFFF
    return h % slots


def msbt(entries, slots=7, extra=None):
    """a message file of [(label or None, text)], UTF-8, little-endian, as the game's are laid out (labels in their hash
    slots, sections padded with 0xAB); extra: another section's (magic, bytes)"""
    texts = [(t if isinstance(t, bytes) else t.encode()) + b"\0" for _, t in entries]
    lbl_slots = [[] for _ in range(slots)]
    for i, (label, _) in enumerate(entries):
        if label is not None:
            lbl_slots[label_slot(label, slots)].append((label, i))
    lbl = struct.pack("<I", slots)
    body, at = b"", 4 + 8 * slots
    heads = b""
    for s in lbl_slots:
        heads += struct.pack("<II", len(s), at)
        for label, i in s:
            item = bytes([len(label.encode())]) + label.encode() + struct.pack("<I", i)
            body += item
            at += len(item)
    lbl += heads + body
    txt = struct.pack("<I", len(texts))
    at = 4 + 4 * len(texts)
    for t in texts:
        txt += struct.pack("<I", at)
        at += len(t)
    txt += b"".join(texts)
    sections = [(b"LBL1", lbl), (b"TXT2", txt)] + ([extra] if extra else [])
    out = b""
    for magic, data in sections:
        out += magic + struct.pack("<I", len(data)) + bytes(8) + data + b"\xab" * (-len(data) % 16)
    head = b"MsgStdBn" + b"\xff\xfe" + bytes(2) + bytes([0, 3]) + struct.pack("<H", len(sections)) + bytes(2) + \
        struct.pack("<I", 0x20 + len(out)) + bytes(10)
    return head + out


def read_msbt(m):
    """{label: text} of a message file, and its label slots checked against the hash"""
    at, secs = 0x20, {}
    while at + 16 <= len(m):
        size = struct.unpack_from("<I", m, at + 4)[0]
        secs[m[at:at + 4]] = (at + 16, size)
        at = (at + 16 + size + 15) & ~15
    lbl, _ = secs[b"LBL1"]
    txt, txt_n = secs[b"TXT2"]
    count = struct.unpack_from("<I", m, txt)[0]
    starts = list(struct.unpack_from("<%dI" % count, m, txt + 4)) + [txt_n]
    slots = struct.unpack_from("<I", m, lbl)[0]
    out = {}
    for s in range(slots):
        n, p = struct.unpack_from("<II", m, lbl + 4 + 8 * s)
        p += lbl
        for _ in range(n):
            ln = m[p]
            label = m[p + 1:p + 1 + ln].decode()
            check(label_slot(label, slots) == s, "texts: the label %s is not in its hash's slot" % label)
            i = struct.unpack_from("<I", m, p + 1 + ln)[0]
            out[label] = m[txt + starts[i]:txt + starts[i + 1]].rstrip(b"\0").decode()
            p += 5 + ln
    return out


def texts_checks(h):
    entries = [("Obj_A_Name", "A thing"), ("Obj_A_Caption", "Line one\nline two"), (None, "unnamed"), ("Obj_B_Name", "B")]
    m = msbt(entries)
    d = h.fresh("msbt")
    (d / "in.msbt").write_bytes(m)
    said = h.run("msbt", d / "in.msbt", d / "out.msbt")
    check(said.startswith("entries 4 slots 7 other 0") and (d / "out.msbt").read_bytes() == m,
          "texts: a message file read and written again is not the same bytes: %s" % said)
    other = msbt(entries, extra=(b"ATR1", struct.pack("<II", 4, 0) + bytes(16)))
    (d / "atr.msbt").write_bytes(other)
    check("other 1" in h.run("msbt", d / "atr.msbt", d / "atr_out.msbt") and not (d / "atr_out.msbt").exists(),
          "texts: a file with another section is written")
    archive = arch.sarc({"ActorMsg/PouchContent.msbt": m, "ActorMsg/Other.msbt": msbt([("X", "x")]), "Layout/A.bin": b"\1\2\3"})
    (d / "lang.sarc").write_bytes(archive)
    p1 = d / "p1.json"
    p1.write_text(json.dumps({"target": "Mals/USxx.Product.1.sarc.zs", "file": "ActorMsg/PouchContent.msbt", "texts": [
        {"op": "set", "label": "Obj_New_Name", "text": "Nouveau é"}, {"op": "set", "label": "Obj_A_Name", "text": "Changed"},
        {"op": "remove", "label": "Obj_B_Name"}, {"op": "remove", "label": "Obj_None"}]}), encoding="utf-8")
    p2 = d / "p2.json"
    p2.write_text(json.dumps({"target": "Mals/USxx.Product.1.sarc.zs", "file": "ActorMsg/PouchContent.msbt", "texts": [
        {"op": "set", "label": "Obj_New_Name", "text": "Other"}]}), encoding="utf-8")
    said = h.run("texts", d / "lang.sarc", d / "out.sarc", p1, p2)
    check("conflicts 1" in said and "applied 4" in said and "failed 0 3 the file has no such label" in said,
          "texts: what applied, failed and conflicted: %s" % said)
    members = {n: b for n, b, _, _ in arch.read_sarc((d / "out.sarc").read_bytes(), "texts")}
    got = read_msbt(members["ActorMsg/PouchContent.msbt"])
    check(got == {"Obj_A_Name": "Changed", "Obj_A_Caption": "Line one\nline two", "Obj_New_Name": "Other"},
          "texts: the labels after the patches: %r" % got)
    check(members["Layout/A.bin"] == b"\1\2\3" and read_msbt(members["ActorMsg/Other.msbt"]) == {"X": "x"},
          "texts: the archive's other members are not kept")
    p3 = d / "p3.json"
    p3.write_text(json.dumps({"target": "Mals/USxx.Product.1.sarc.zs", "file": "ActorMsg/Nowhere.msbt", "texts": [
        {"op": "set", "label": "L", "text": "t"}]}), encoding="utf-8")
    said = h.run("texts", d / "lang.sarc", d / "none.sarc", p3)
    check("failed 0 0 the archive has no such message file" in said and "applied 0" in said, "texts: no such file: %s" % said)
    print("ok: texts: message files read and written as they were; set, replaced and removed by label in their archive")


# ---- the pack builder (host/mod_content_pack.c)
def pack_checks(h):
    base_param = mp.byml({"Components": {"PouchContentRef": "?Component/Pouch/Base.game__component__Pouch.bgyml",
                                         "ModelInfoRef": "?Component/ModelInfo/Base.engine__component__ModelInfo.bgyml"}})
    src_param = mp.byml({"$parent": "Work/Actor/Obj_Base.engine__actor__ActorParam.gyml",
                         "Components": {"ModelInfoRef": "?Component/ModelInfo/Src.engine__component__ModelInfo.bgyml"}})
    pouch = mp.byml({"$parent": "Work/Component/Pouch/Default.game__component__Pouch.gyml", "Num": mp.I(5)})
    model = mp.byml({"FmdbName": "Thing", "Anims": [{"Frame": mp.F(1.0)}]})
    base = arch.sarc({"Actor/Obj_Src.engine__actor__ActorParam.bgyml": src_param,
                      "Actor/Obj_Base.engine__actor__ActorParam.bgyml": base_param,
                      "Component/Pouch/Base.game__component__Pouch.bgyml": pouch,
                      "Component/ModelInfo/Src.engine__component__ModelInfo.bgyml": model,
                      "Component/ModelInfo/Base.engine__component__ModelInfo.bgyml": model})
    d = h.fresh("pack")
    (d / "base.sarc").write_bytes(base)
    (d / "packs/Obj_M00000001_New").mkdir(parents=True)
    (d / "packs/Obj_M00000001_New/PouchContentRef.json").write_text(json.dumps(
        {"target": "component", "ops": [{"op": "set", "path": "Num", "value": 7}, {"op": "set", "path": "Inherited", "value": True}]}))
    (d / "packs/Obj_M00000001_New/ModelInfoRef.json").write_text(json.dumps(
        {"target": "component", "ops": [{"op": "set", "path": "Anims/0/Frame", "value": 3.0}]}))
    spec = ("longshot content pack 1\nname Obj_M00000001_New\nfrom Obj_Src\ncomponent PouchContentRef "
            "packs/Obj_M00000001_New/PouchContentRef.json\ncomponent ModelInfoRef packs/Obj_M00000001_New/ModelInfoRef.json\n")
    (d / "spec.txt").write_text(spec)
    said = h.run("pack", d / "base.sarc", d / "spec.txt", d, d / "out.sarc")
    check(said.startswith("made "), "pack: not made: %s" % said)
    members = {n: b for n, b, _, _ in arch.read_sarc((d / "out.sarc").read_bytes(), "pack")}
    for n, b, _, _ in arch.read_sarc(base, "base"):
        check(members.get(n) == b, "pack: the copied pack's member %s is not kept as it was" % n)
    param = mp.read_byml(members["Actor/Obj_M00000001_New.engine__actor__ActorParam.bgyml"])
    check(param == {"$parent": "Work/Actor/Obj_Src.engine__actor__ActorParam.gyml", "Components": {
        "PouchContentRef": "?Component/Pouch/Obj_M00000001_New.game__component__Pouch.bgyml",
        "ModelInfoRef": "?Component/ModelInfo/Obj_M00000001_New.engine__component__ModelInfo.bgyml"}},
          "pack: the new ActorParam: %r" % param)
    p = mp.read_byml(members["Component/Pouch/Obj_M00000001_New.game__component__Pouch.bgyml"])
    check(p == {"$parent": "Work/Component/Pouch/Default.game__component__Pouch.gyml", "Num": mp.I(7), "Inherited": True},
          "pack: the component found through $parent, changed (a key it lacks added): %r" % p)
    mi = mp.read_byml(members["Component/ModelInfo/Obj_M00000001_New.engine__component__ModelInfo.bgyml"])
    check(mi == {"FmdbName": "Thing", "Anims": [{"Frame": mp.F(3.0)}]}, "pack: the actor's own component, changed: %r" % mi)
    (d / "bad.txt").write_text(spec.replace("ModelInfoRef packs", "NoSuchRef packs"))
    said = h.run("pack", d / "base.sarc", d / "bad.txt", d, d / "bad.sarc")
    check(said.startswith("failed Obj_Src has no component NoSuchRef"), "pack: a reference it has nowhere: %s" % said)
    (d / "other.txt").write_text(spec.replace("from Obj_Src", "from Obj_Elsewhere"))
    said = h.run("pack", d / "base.sarc", d / "other.txt", d, d / "other.sarc")
    check(said.startswith("failed") and "Actor/Obj_Elsewhere" in said, "pack: an actor the pack has not: %s" % said)
    print("ok: the pack builder: the copy, its new ActorParam and its changed components under the new name")


def kit_checks(h):
    """the actor kit's pack lines (host/mod_content_pack.c): a component's change through a file it names (and one its parent
    names), relative changes, a component added from the pack and one copied from another actor's pack with the files it
    needs, a removal (and one refused: the actor's own tree has a node of its name), a tree; and content.read's component
    of the new pack, the files it names in their place"""
    import test_mod_ainb as ta
    tree, at = ta.made_up()
    name = "Obj_M00000001_New"
    src_param = mp.byml({"Components": {
        "LifeRef": "?Component/Life/Src.game__component__Life.bgyml",
        "TestThingRef": "?Component/TestThing/Src.game__component__TestThing.bgyml",
        "ModelInfoRef": "?Component/ModelInfo/Src.engine__component__ModelInfo.bgyml"}})
    base = arch.sarc({
        "Actor/Obj_Src.engine__actor__ActorParam.bgyml": src_param,
        "Component/Life/Src.game__component__Life.bgyml": mp.byml({
            "$parent": "Work/Component/Life/Default.game__component__Life.gyml",
            "LifeParameters": "Work/Life/LifeParameters/Src.game__life__LifeParameters.gyml"}),
        "Component/Life/Default.game__component__Life.bgyml": mp.byml({
            "Extra": mp.I(1), "DamageParameters": "Work/Life/Damage/Base.game__life__Damage.gyml"}),
        "Life/LifeParameters/Src.game__life__LifeParameters.bgyml": mp.byml({"MaxLife": mp.I(4), "Regen": mp.F(0.5)}),
        "Life/Damage/Base.game__life__Damage.bgyml": mp.byml({"Scale": mp.F(1.0)}),
        "Component/TestThing/Src.game__component__TestThing.bgyml": mp.byml({"On": True}),
        "Component/ModelInfo/Src.engine__component__ModelInfo.bgyml": mp.byml({"FmdbName": "Thing"}),
        "Component/Shape/Spare.game__component__Shape.bgyml": mp.byml({"Size": mp.F(2.0)}),
        "AI/Src.action.root.ainb": tree})
    donor = arch.sarc({
        "Actor/Obj_Donor.engine__actor__ActorParam.bgyml": mp.byml({"Components": {
            "LiftableRef": "?Component/Liftable/Donor.game__component__Liftable.bgyml"}}),
        "Component/Liftable/Donor.game__component__Liftable.bgyml": mp.byml({
            "$parent": "Work/Component/Liftable/Default.game__component__Liftable.gyml", "Weight": mp.F(2.0)}),
        "Component/Liftable/Default.game__component__Liftable.bgyml": mp.byml({"Sub": "Work/Liftable/Extra/X.game__x__X.gyml"}),
        "Liftable/Extra/X.game__x__X.bgyml": mp.byml({"A": mp.I(1)})})
    d = h.fresh("kit")
    (d / "base.sarc").write_bytes(base)
    (d / "donor-Obj_Donor.sarc").write_bytes(donor)
    (d / ("packs/" + name)).mkdir(parents=True)
    (d / "trees").mkdir()
    (d / ("packs/%s/Life.json" % name)).write_text(json.dumps({"target": "component", "ops": [
        {"op": "set", "path": "LifeParameters/MaxLife", "value": 12},
        {"op": "set", "path": "LifeParameters/Regen", "value": {"$mul": 2}},
        {"op": "set", "path": "DamageParameters/Scale", "value": {"$add": 0.5}},
        {"op": "set", "path": "Extra", "value": {"$add": 2}}]}))
    (d / "trees/M00000001_Flee.action.root.json").write_text(json.dumps({
        "tree": 1, "name": "M00000001_Flee.action.root", "from": "AI/Src.action.root.ainb",
        "patch": [{"op": "param", "node": 1, "name": "Speed", "value": 3}]}))
    spec = ("longshot content pack 1\nname %s\nfrom Obj_Src\ncomponent Life packs/%s/Life.json\n"
            "add-file ShapeRef Component/Shape/Spare.game__component__Shape.bgyml\nadd-from LiftableRef Obj_Donor\n"
            "remove ModelInfoRef\ntree Flee trees/M00000001_Flee.action.root.json AI/M00000001_Flee.action.root.ainb\n") % (name, name)
    (d / "spec.txt").write_text(spec)
    said = h.run("pack", d / "base.sarc", d / "spec.txt", d, d / "out.sarc")
    check(said.startswith("made "), "kit: not made: %s" % said)
    members = {n: b for n, b, _, _ in arch.read_sarc((d / "out.sarc").read_bytes(), "pack")}
    for n, b, _, _ in arch.read_sarc(base, "base"):
        check(members.get(n) == b, "kit: the copied pack's member %s is not kept as it was" % n)
    param = mp.read_byml(members["Actor/%s.engine__actor__ActorParam.bgyml" % name])
    check(param == {"$parent": "Work/Actor/Obj_Src.engine__actor__ActorParam.gyml", "Components": {
        "LifeRef": "?Component/Life/%s.game__component__Life.bgyml" % name,
        "ShapeRef": "?Component/Shape/Spare.game__component__Shape.bgyml",
        "LiftableRef": "?Component/Liftable/Donor.game__component__Liftable.bgyml",
        "ModelInfoRef": ""}}, "kit: the new ActorParam (changed, added, copied, removed): %r" % param)
    life = mp.read_byml(members["Component/Life/%s.game__component__Life.bgyml" % name])
    check(life == {"$parent": "Work/Component/Life/Default.game__component__Life.gyml",
                   "LifeParameters": "Work/Life/LifeParameters/%s.game__life__LifeParameters.gyml" % name,
                   "DamageParameters": "Work/Life/Damage/%s.game__life__Damage.gyml" % name, "Extra": mp.I(3)},
          "kit: the component's references name its copies (its parent's added), a relative change of its parent's value: %r" % life)
    check(mp.read_byml(members["Life/LifeParameters/%s.game__life__LifeParameters.bgyml" % name]) == {"MaxLife": mp.I(12), "Regen": mp.F(1.0)},
          "kit: the file the component names, copied and changed ($mul kept a float)")
    check(mp.read_byml(members["Life/Damage/%s.game__life__Damage.bgyml" % name]) == {"Scale": mp.F(1.5)},
          "kit: the file its parent names, copied and changed ($add)")
    for m in ("Component/Liftable/Donor.game__component__Liftable.bgyml", "Component/Liftable/Default.game__component__Liftable.bgyml",
              "Liftable/Extra/X.game__x__X.bgyml"):
        check(members.get(m) == dict((n, b) for n, b, _, _ in arch.read_sarc(donor, "donor"))[m],
              "kit: the copied component's file %s (it, its parent, the file it names) is not the donor's" % m)
    made = members.get("AI/M00000001_Flee.action.root.ainb")
    check(made is not None and struct.unpack_from("<f", made, at["imm"][(2, 0)] + 8)[0] == 3.0, "kit: the tree made into the pack")
    # content.read's component of the new pack: its files in their place
    (d / "out.sarc").replace(d / "made.sarc")
    out = h.run("component", d / "made.sarc", name, "Life")
    check(("file Component/Life/%s.game__component__Life.bgyml" % name) in out, "read: the component's file: %s" % out)
    got = json.loads(out.split("component ", 1)[1])
    check(got == {"LifeParameters": {"MaxLife": 12, "Regen": 1}, "DamageParameters": {"Scale": 1.5}, "Extra": 3},
          "read: the component with its parent's keys and the files it names in their place: %r" % got)
    check("takes its parent's ModelInfoRef away" in h.run("component", d / "made.sarc", name, "ModelInfoRef"), "read: a removed one")
    check(h.run("component", d / "made.sarc", name, "NoSuch").startswith("none"), "read: a component the actor lacks")
    # refused
    for line, want in (("remove TestThingRef", "has the node QueryTestThing"),
                       ("add-file ShapeRef Component/Shape/None.game__component__Shape.bgyml", "has no Component/Shape/None"),
                       ("add-from WeaponRef Obj_Donor", "Obj_Donor has no component WeaponRef"),
                       ("add-from LiftableRef Obj_Nobody", "Obj_Nobody (whose LiftableRef is copied) has no pack"),
                       ("remove NoSuchRef", "has no component NoSuchRef")):
        (d / "bad.txt").write_text("longshot content pack 1\nname %s\nfrom Obj_Src\n%s\n" % (name, line))
        said = h.run("pack", d / "base.sarc", d / "bad.txt", d, d / "bad.sarc")
        check(said.startswith("failed") and want in said, "kit: %r not refused as %r: %s" % (line, want, said))
    check(h.run("uses", d / "base.sarc", "TestThingRef").startswith("used QueryTestThing AI/Src.action.root.ainb") and
          h.run("uses", d / "base.sarc", "OtherRef").startswith("unused") and
          h.run("uses", d / "base.sarc", "ModelInfoRef").startswith("unused"), "kit: a tree's nodes' words")
    print("ok: the actor kit's packs: components through the files they name, relative changes, added, copied, removed "
          "(and refused), trees; content.read's component")


def read_checks(h):
    """content.read's reader (host/mod_read.c): a row by key from a table out of order, made JSON from the bytes; texts by
    label with the game's control tags left out; the language codes; the names a path may take"""
    d = h.fresh("read")
    rows = [
        {"__RowId": "Obj_B", "Life": mp.I(-3), "Radius": mp.F(1.5), "Big": mp.U64(2 ** 60), "Small": mp.I64(-7),
         "Tags": ["a", "b"], "Bits": mp.Hash32({5: mp.U(9)}), "Blob": mp.BIN(b"xyz"), "On": True, "None": None,
         "Quote": 'say "hi"\n', "Half": mp.DBL(0.5)},
        {"__RowId": "Obj_A", "Life": mp.I(4)},
        {"NoKey": mp.I(1)},
    ]
    for be in (False, True):
        (d / "t.byml").write_bytes(mp.byml(rows, be=be, unsorted=True))
        out = h.run("row", d / "t.byml", "Obj_B")
        check("rows 2" in out, "read: the rows with a __RowId are not indexed (%s)" % out)
        row = json.loads(out.split("row ", 1)[1])
        check(row == {"__RowId": "Obj_B", "Life": -3, "Radius": 1.5, "Big": str(2 ** 60), "Small": -7, "Tags": ["a", "b"],
                      "Bits": {"5": 9}, "Blob": None, "On": True, "None": None, "Quote": 'say "hi"\n', "Half": 0.5},
              "read: Obj_B's row as JSON (big-endian %s): %s" % (be, row))
        check(json.loads(h.run("row", d / "t.byml", "Obj_A").split("row ", 1)[1]) == {"__RowId": "Obj_A", "Life": 4},
              "read: Obj_A's row")
        check("none" in h.run("row", d / "t.byml", "Obj_C"), "read: a key no row has is not none")
    (d / "bad.byml").write_bytes(b"not a byml at all")
    check("refused" in h.run("row", d / "bad.byml", "x"), "read: a file that is no BYML is not refused")
    deep = {"__RowId": "Deep"}
    v = deep
    for _ in range(70):
        v["d"] = {}
        v = v["d"]
    (d / "deep.byml").write_bytes(mp.byml([deep]))
    check("failed" in h.run("row", d / "deep.byml", "Deep"), "read: a row nested past 64 is not refused")

    # a map's placements file: the actors with their ids, positions and parameters; a filter by a parameter's key
    actors = {"Actors": [
        {"Gyaml": "Obj_TreasureBox", "Hash": mp.U64(0x00a1b2c3d4e5f607), "Translate": [mp.F(1.5), mp.F(-2.0), mp.F(3.25)],
         "Dynamic": {"Drop__DropActor": "Item_Bomb", "Count": mp.I(2)}},
        {"Gyaml": "Enemy_Octorok", "Hash": mp.U64(2 ** 63 + 5), "Translate": [mp.F(0.0), mp.F(0.0), mp.F(0.0)]},
        {"Gyaml": "Obj_NoId", "Translate": [mp.F(0.0), mp.F(0.0), mp.F(0.0)]},
        {"Hash": mp.U64(7)},
    ]}
    for be in (False, True):
        (d / "map.byml").write_bytes(mp.byml(actors, be=be))
        out = h.run("placements", d / "map.byml", "dynamic")
        check("count 2" in out, "read: the placements with a Gyaml and a Hash are not two (%s)" % out)
        got = json.loads(out.split("placements ", 1)[1])
        check(got == [
            {"id": "00a1b2c3d4e5f607", "actor": "Obj_TreasureBox", "layer": "dynamic", "position": [1.5, -2.0, 3.25],
             "params": {"Drop__DropActor": "Item_Bomb", "Count": 2}},
            {"id": "8000000000000005", "actor": "Enemy_Octorok", "layer": "dynamic", "position": [0, 0, 0], "params": {}},
        ], "read: the placements as JSON (big-endian %s): %s" % (be, got))
        out = h.run("placements", d / "map.byml", "static", "Drop__DropActor")
        got = json.loads(out.split("placements ", 1)[1])
        check([p["actor"] for p in got] == ["Obj_TreasureBox"] and got[0]["layer"] == "static",
              "read: the filter by Drop__DropActor keeps the chest alone: %s" % got)
        out = h.run("placements", d / "map.byml", "dynamic", "", "Enemy_Octorok")
        got = json.loads(out.split("placements ", 1)[1])
        check([p["actor"] for p in got] == ["Enemy_Octorok"], "read: the filter by actor keeps the Octorok alone: %s" % got)
    # a position is three finite numbers or the placement is left out (none at all is [0, 0, 0]); a zero Hash is no id
    odd = {"Actors": [
        {"Gyaml": "Obj_Good", "Hash": mp.U64(11), "Translate": [mp.F(1.0), mp.F(2.0), mp.F(3.0)]},
        {"Gyaml": "Obj_Ints", "Hash": mp.U64(12), "Translate": [mp.I(1), mp.U(2), mp.DBL(-3.5)]},
        {"Gyaml": "Obj_NoPos", "Hash": mp.U64(13)},
        {"Gyaml": "Obj_Two", "Hash": mp.U64(14), "Translate": [mp.F(1.0), mp.F(2.0)]},
        {"Gyaml": "Obj_Four", "Hash": mp.U64(15), "Translate": [mp.F(1.0), mp.F(2.0), mp.F(3.0), mp.F(4.0)]},
        {"Gyaml": "Obj_NaN", "Hash": mp.U64(16), "Translate": [mp.F(float("nan")), mp.F(0.0), mp.F(0.0)]},
        {"Gyaml": "Obj_Inf", "Hash": mp.U64(17), "Translate": [mp.DBL(float("inf")), mp.F(0.0), mp.F(0.0)]},
        {"Gyaml": "Obj_Str", "Hash": mp.U64(18), "Translate": ["a", "b", "c"]},
        {"Gyaml": "Obj_Nest", "Hash": mp.U64(19), "Translate": [[mp.F(1.0)], mp.F(0.0), mp.F(0.0)]},
        {"Gyaml": "Obj_Dict", "Hash": mp.U64(20), "Translate": {"X": mp.F(1.0), "Y": mp.F(2.0), "Z": mp.F(3.0)}},
        {"Gyaml": "Obj_Num", "Hash": mp.U64(21), "Translate": mp.F(1.0)},
        {"Gyaml": "Obj_Zero", "Hash": mp.U64(0), "Translate": [mp.F(1.0), mp.F(2.0), mp.F(3.0)]},
        {"Gyaml": "Obj_Zero32", "Hash": mp.U(0)},
    ]}
    for be in (False, True):
        (d / "odd.byml").write_bytes(mp.byml(odd, be=be))
        out = h.run("placements", d / "odd.byml", "dynamic")
        check(out.startswith("count 3"), "read: only the three placements with a good position and an id count (%s)" % out)
        got = json.loads(out.split("placements ", 1)[1])
        check([(p["actor"], p["position"]) for p in got] == [("Obj_Good", [1, 2, 3]), ("Obj_Ints", [1, 2, -3.5]),
                                                             ("Obj_NoPos", [0, 0, 0])],
              "read: a position not three finite numbers, or a zero Hash, is left out (big-endian %s): %s" % (be, got))
    (d / "noactors.byml").write_bytes(mp.byml({"Other": mp.I(1)}))
    check("refused" in h.run("placements", d / "noactors.byml", "dynamic"), "read: a file without Actors is not refused")
    check("refused" in h.run("placements", d / "bad.byml", "dynamic"), "read: a file that is no BYML is not refused")

    tag = b"\x0e\xc9\x00\x0d\x00\x02\x00\xaa\xbb"   # (a tag: group 0xc9, type 0x0d, two bytes of parameters)
    m = msbt([("Enemy_X_Name", tag + b"Red " + b"\x0f\x01\x00\x02\x00" + b"Octorok"), ("Bad", b"a\xffb"),
              ("Plain", "Line one\nline two")])
    (d / "t.sarc").write_bytes(arch.sarc({"ActorMsg/Enemy.msbt": m}))
    out = h.run("text", d / "t.sarc", "ActorMsg/Enemy.msbt", "Enemy_X_Name", "Bad", "Plain", "Nope").splitlines()
    check(out == ["text Red Octorok", "text a\ufffdb", "text Line one", "line two", "none"],
          "read: the texts with their tags left out: %s" % out)
    check(h.run("text", d / "t.sarc", "ActorMsg/Npc.msbt", "Enemy_X_Name").strip() == "none",
          "read: a message file the archive lacks is not none")
    for lang, code in (("en-US", "USen"), ("en", "USen"), ("EN-gb", "EUen"), ("fr-CA", "USfr"), ("es-419", "USes"),
                       ("pt-BR", "USpt"), ("zh-Hant", "TWzh"), ("JPja", "JPja"), ("xx", "none"), ("usen", "none")):
        got = h.run("code", lang).split()[1]
        check(got == code, "read: the language %s is the archive %s, not %s" % (lang, code, got))
    for kind, name, ok in ((0, "ActorInfo", 1), (0, "Actor_Info", 0), (0, "../x", 0), (1, "ActorMsg/Enemy.msbt", 1),
                           (1, "../Enemy.msbt", 0), (1, "/ActorMsg/x", 0), (1, "a//b", 0), (1, "a/./b", 0),
                           (1, "a/b/", 0), (1, "a b", 0)):
        check(h.run("nameok", kind, name).split()[1] == str(ok), "read: the name %r (kind %d) is not %s" % (name, kind, ok))
    print("ok: content.read's reader: rows by key as JSON, a map's placements, texts without their tags, languages, names")


def source_checks():
    runtime = (ROOT / "host/modapi/runtime.c").read_text(encoding="utf-8")
    cut = runtime[runtime.index("static int content_module("):]
    cut = cut[:cut.index("}") + 1]
    check('"longshot"' in cut and '"longshot/log"' in cut and '"longshot/content"' in cut and '"longshot/settings"' in cut
          and cut.count("strcmp") == 4,
          "runtime.c: the content module imports more than longshot, longshot/log, longshot/content and longshot/settings")
    # (its settings, read only: settings.get alone has the content context, and the plan is kept by the values of the
    #  settings marked restart, so a change of one runs the module again at the next start)
    schema = (ROOT / "modapi/schema/settings.toml").read_text(encoding="utf-8")
    fns = schema.split("[[function]]")[1:]
    ctx = {f.split('name = "')[1].split('"')[0]: f.split("contexts = ")[1].split("\n")[0] for f in fns}
    check(ctx.get("get") == '["mod", "content"]' and all(v == '["mod"]' for k, v in ctx.items() if k != "get"),
          "settings.toml: the content module may read settings (get) and nothing else of settings: %r" % ctx)
    content = (ROOT / "host/modapi/content.c").read_text(encoding="utf-8")
    key = content[content.index("static uint64_t plan_key("):]
    key = key[:key.index("\n}\n")]
    check(".restart" in key and "modrt_setting_value(" in key,
          "content.c: the content plan's key does not hold the values of the settings marked restart")
    mods = (ROOT / "host/mods.c").read_text(encoding="utf-8")
    loop = mods[mods.index("static void index_layers(int again) {"):]
    loop = loop[loop.index("if (m->held) continue;"):]
    # (the start's stage, or dev mode's run of it again: either way before the mod's own files are indexed)
    check(loop.index("modrt_content_again : modrt_content)(") < loop.index("index_romfs(dir"),
          "mods.c: the content stage runs after the mod's files are indexed")
    api = (ROOT / "modapi/schema/api.toml").read_text(encoding="utf-8")
    check('name = "content"' in api and 'name = "content.add"' in api, "api.toml: no content context or content.add")
    print("ok: the sources: the content module's imports (its settings read only), the plan kept by the restart settings, "
          "the stage before the index, the schema's context")


def anims_pack_checks(h):
    """content.actor's "animations" in the pack (host/mod_content_pack.c): each file's project put in the copy's Animation
    component's AnimationResources, first ones before the game's in their order, last ones after, the list a parent gives
    copied into the file first"""
    name = "Animal_M00000001_Dancer"
    for inherited in (False, True):
        own = {"AnimationResources": [{"ModelProjectName": "Game_Anim"}]}
        files = {"Actor/Animal_Src.engine__actor__ActorParam.bgyml": mp.byml({"Components": {
                     "AnimationRef": "?Component/AnimationParam/Src.engine__component__AnimationParam.bgyml"}}),
                 "Component/AnimationParam/Src.engine__component__AnimationParam.bgyml": mp.byml(
                     {"$parent": "Work/Component/AnimationParam/Base.engine__component__AnimationParam.gyml"} if inherited else own),
                 "Component/AnimationParam/Base.engine__component__AnimationParam.bgyml": mp.byml(own)}
        d = h.fresh("anims")
        (d / "base.sarc").write_bytes(arch.sarc(files))
        (d / ("packs/" + name)).mkdir(parents=True)
        (d / ("packs/%s/AnimationRef.json" % name)).write_text(json.dumps({"target": "component", "ops": [
            {"op": "add", "path": "AnimationResources/0", "value": {"ModelProjectName": "M00000001_Dancer_A0"}},
            {"op": "add", "path": "AnimationResources/-", "value": {"ModelProjectName": "M00000001_Dancer_A1"}},
            {"op": "add", "path": "AnimationResources/1", "value": {"ModelProjectName": "M00000001_Dancer_A2"}}]}))
        (d / "spec.txt").write_text("longshot content pack 1\nname %s\nfrom Animal_Src\ncomponent AnimationRef packs/%s/AnimationRef.json\n"
                                    "anim Model/M00000001_Dancer_A0.anim.bfres.zs\n" % (name, name))
        said = h.run("pack", d / "base.sarc", d / "spec.txt", d, d / "out.sarc")
        check(said.startswith("made "), "animations (%s): not made: %s" % ("inherited" if inherited else "own", said))
        members = {n: b for n, b, _, _ in arch.read_sarc((d / "out.sarc").read_bytes(), "pack")}
        comp = mp.read_byml(members["Component/AnimationParam/%s.engine__component__AnimationParam.bgyml" % name])
        check([e["ModelProjectName"] for e in comp["AnimationResources"]] == [
            "M00000001_Dancer_A0", "M00000001_Dancer_A2", "Game_Anim", "M00000001_Dancer_A1"],
            "animations (%s list): AnimationResources is %r" % ("an inherited" if inherited else "its own", comp))
    print("ok: animations: the mod's put in the copy's AnimationResources, first and last, over a list of its own or its parent's")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory(prefix="mod-content-") as tmp:
        tmp = Path(tmp)
        h = Harness(a.cc, tmp)
        ph = mp.Harness(a.cc, tmp)
        name_checks(h)
        vector_checks(h)
        rows_checks(ph)
        placements_checks(ph)
        texts_checks(h)
        pack_checks(h)
        kit_checks(h)
        anims_pack_checks(h)
        read_checks(h)
    print("PASS: the content stage's names, outputs, rows, placements, texts and packs, and content.read's reader")


if __name__ == "__main__":
    main()
