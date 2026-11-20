"""Game-free: host/mod_ainb.c, the behaviour trees' (AINB 0x408) reader, its JSON and its changes made in place
(content.tree; docs/dev/reference/behaviour-trees.md), over a made-up AINB file this test writes by the format's rules.

    python -I tests/test_mod_ainb.py [--cc gcc]
    python -I tests/test_mod_ainb.py --files DIR     (this PC only: every .ainb under DIR read, shown and changed to the
                                                      values it has, which must give the same bytes; nothing is kept)

What it checks: a file read and written with no change is the same bytes; its JSON names its nodes, parameters, inputs,
links and blackboard with their values; each kind of change (a parameter, an input's value, a blackboard default, a
child link, a new string) writes exactly the bytes it should and nothing else; what is refused (a bound parameter, an
input fed by a node, a link past the node's children, a type's wrong value, an unknown node or name) is refused with
why; and a tree's spec applied to a member of a made-up pack (mod_ainb_tree) renames and changes it. Nothing here comes
from the game: the file is made of made-up names.
"""
import argparse
import json
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_mods_archives as arch  # noqa: E402  (its made-up SARC archives)

WINDOWS = os.name == "nt"


def check(cond, what):
    if not cond:
        raise SystemExit("test_mod_ainb: FAIL: " + what)


HARNESS = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mod_ainb.h"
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
int main(int argc, char **argv) {
    char why[300];
    if (argc >= 4 && !strcmp(argv[1], "change")) {   /* change <in> <out> <op.json>...: each change in turn */
        size_t n = 0;
        char *in = load(argv[2], &n);
        ModAinb *a = mod_ainb_read((const unsigned char *)in, n, why, sizeof why);
        if (!a) return printf("refused %s\n", why), 0;
        for (int i = 4; i < argc; i++) {
            size_t ln = 0;
            char *op = load(argv[i], &ln);
            if (!mod_ainb_change(a, op, ln, why, sizeof why)) printf("change %d refused %s\n", i - 3, why);
            else printf("change %d made\n", i - 3);
            free(op);
        }
        size_t on = 0;
        const unsigned char *o = mod_ainb_bytes(a, &on);
        save(argv[3], o, on);
        mod_ainb_free(a), free(in);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "json")) {   /* json <in> <out.json> */
        size_t n = 0, jn = 0;
        char *in = load(argv[2], &n);
        ModAinb *a = mod_ainb_read((const unsigned char *)in, n, why, sizeof why);
        if (!a) return printf("refused %s\n", why), 0;
        char *j = mod_ainb_json(a, &jn);
        save(argv[3], j, jn);
        printf("nodes %d\n", mod_ainb_node_count(a));
        free(j), mod_ainb_free(a), free(in);
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "tree")) {   /* tree <pack> <spec> <out> */
        size_t pn = 0, sn = 0, on = 0;
        char *pack = load(argv[2], &pn), *spec = load(argv[3], &sn);
        unsigned char *out = NULL;
        if (!mod_ainb_tree((const unsigned char *)pack, pn, spec, sn, &out, &on, why, sizeof why)) return printf("failed %s\n", why), 0;
        save(argv[4], out, on);
        printf("made %zu\n", on);
        free(out), free(pack), free(spec);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "files")) {   /* files <list>: each file read, shown and changed to its own values */
        size_t ln = 0;
        char *list = load(argv[2], &ln), *line = list;
        int files = 0, same = 0, bad = 0;
        while (line && *line) {
            char *end = strchr(line, '\n');
            if (end) *end = 0;
            char path[2048];
            snprintf(path, sizeof path, "%s", line);
            char *tab = strchr(path, '\t');
            if (tab) *tab = 0;
            size_t n = 0;
            char *in = load(path, &n);
            ModAinb *a = in ? mod_ainb_read((const unsigned char *)in, n, why, sizeof why) : NULL;
            files++;
            if (!a) {
                if (bad++ < 5) printf("refused %s: %s\n", path, in ? why : "cannot be read");
            } else {
                size_t jn = 0;
                char *j = mod_ainb_json(a, &jn);
                int ok = j != NULL;
                for (char *c = tab ? tab + 1 : NULL; ok && c && *c;) {   /* (the changes, separated by \x01) */
                    char *e = strchr(c, 1);
                    const size_t cl = e ? (size_t)(e - c) : strlen(c);
                    if (!mod_ainb_change(a, c, cl, why, sizeof why)) {
                        ok = 0;
                        if (bad < 5) printf("change refused %s: %.*s: %s\n", path, (int)cl, c, why);
                    }
                    c = e ? e + 1 : NULL;
                }
                size_t on = 0;
                const unsigned char *o = mod_ainb_bytes(a, &on);
                if (ok && on == n && !memcmp(o, in, n)) same++;
                else if (bad++ < 5) printf("differs %s\n", path);
                free(j);
            }
            mod_ainb_free(a);
            free(in);
            line = end ? end + 1 : NULL;
        }
        printf("files %d same %d bad %d\n", files, same, bad);
        return 0;
    }
    return 2;
}
'''


def murmur3(s):
    d = s.encode()
    h, c1, c2, M = 0, 0xcc9e2d51, 0x1b873593, 0xFFFFFFFF
    n = len(d) & ~3
    for i in range(0, n, 4):
        k = (int.from_bytes(d[i:i + 4], "little") * c1) & M
        k = ((k << 15) | (k >> 17)) & M
        h ^= (k * c2) & M
        h = ((((h << 13) | (h >> 19)) & M) * 5 + 0xe6546b64) & M
    k = 0
    for i, b in enumerate(d[n:]):
        k |= b << (8 * i)
    if k or len(d) & 3:
        k = (k * c1) & M
        k = ((k << 15) | (k >> 17)) & M
        h ^= (k * c2) & M
    h ^= len(d)
    h ^= h >> 16
    h = (h * 0x85ebca6b) & M
    h ^= h >> 13
    h = (h * 0xc2b2ae35) & M
    return h ^ (h >> 16)


class Pool:
    def __init__(self):
        self.b, self.at = bytearray(), {}

    def __call__(self, s):
        if s not in self.at:
            self.at[s] = len(self.b)
            self.b += s.encode() + b"\0"
        return self.at[s]


def made_up():
    """A made-up AINB 0x408 file: a sequence (node 0) of a query node (1) and an action node (2), a float, an int bound to
    the blackboard and a string parameter, an input of its own value and one fed by node 2, a blackboard of an int and a
    float. Its layout is the format's: header, commands, nodes, blackboard, bodies, immediate, io, string pool. Returns
    (bytes, offsets of what the checks look at)"""
    S = Pool()
    S("TestTree.action.root")
    cat = S("AI")
    root = S("Root")
    names = [S(""), S("QueryTestThing"), S("OneShotTestDo")]
    bb_names = [S("Mode"), S("Fear")]
    notes = S("")
    n_nodes, n_cmd = 3, 1
    nodes_at = 0x74 + 0x18 * n_cmd
    bb_at = nodes_at + 0x3C * n_nodes
    bb_size = 0x38 + 8 * 2 + 8
    bodies = []

    def body(imm, io, children):
        """imm: 6 (first, count); io: 12 (first, count); children: [(node, label)]"""
        return imm, io, children
    bodies.append(body([(0, 0)] * 6, [(0, 0)] * 12, [(1, ""), (2, "")]))
    bodies.append(body([(0, 1), (0, 0), (0, 1), (0, 1), (0, 0), (0, 0)],
                       [(0, 1), (0, 0), (0, 0), (0, 0), (0, 1), (0, 0), (0, 0), (0, 0), (0, 0), (0, 0), (0, 0), (0, 0)], []))
    bodies.append(body([(1, 0), (0, 0), (1, 0), (1, 0), (0, 1), (0, 0)],
                       [(1, 0), (0, 1), (0, 0), (0, 0), (1, 0), (0, 0), (0, 0), (0, 0), (0, 0), (0, 0), (0, 0), (0, 0)], []))
    body_at, at = [], bb_at + bb_size
    for imm, io, ch in bodies:
        body_at.append(at)
        at += 0xA4 + 4 * len(ch) + 8 * len(ch)
    imm_at = at
    imm_arrays = {0: [(S("Count"), 0x80000000 | 0, struct.pack("<i", 0))],           # int, bound to the blackboard
                  2: [(S("Speed"), 0, struct.pack("<f", 1.5))],
                  3: [(S("Label"), 0, struct.pack("<I", S("a")))],
                  4: [(S("Offset"), 0, struct.pack("<3f", 1, 2, 3))]}
    sizes = [12, 12, 12, 12, 20, 12]
    at = imm_at + 24
    imm_off = []
    for t in range(6):
        imm_off.append(at)
        at += sizes[t] * len(imm_arrays.get(t, []))
    io_at = at
    # (inputs: node 1's int "Fed" from node 2's int output 0, its float "In" its own 2.0; outputs: node 2's int "Value")
    in_int = [(S("Fed"), 2, 0, 0, struct.pack("<i", 0))]
    in_float = [(S("In"), -1, 0, 0x00800000, struct.pack("<f", 2.0))]
    out_int = [S("Value")]
    in_sizes, out_sizes = [16, 16, 16, 16, 24, 20], [4, 4, 4, 4, 4, 8]
    arrays = {0: in_int, 1: out_int, 4: in_float}
    at = io_at + 48
    io_off = []
    for j in range(12):
        io_off.append(at)
        at += (out_sizes if j & 1 else in_sizes)[j // 2] * len(arrays.get(j, []))
    pool_at = at
    out = bytearray()
    hdr = bytearray(0x74)
    struct.pack_into("<4sII", hdr, 0, b"AIB ", 0x408, 0)
    struct.pack_into("<IIIII", hdr, 0x0C, n_cmd, n_nodes, 1, 0, 0)
    struct.pack_into("<II", hdr, 0x20, bb_at, pool_at)
    struct.pack_into("<IIII", hdr, 0x28, pool_at, imm_at, io_at, io_at)
    struct.pack_into("<I", hdr, 0x34, io_at)
    struct.pack_into("<I", hdr, 0x60, cat)
    out += hdr
    out += struct.pack("<I16sHH", root, b"\x11" * 16, 0, 0)
    for i in range(n_nodes):
        typ = 2 if i == 0 else 0
        nm = names[i]
        h = 0 if i == 0 else murmur3(["", "QueryTestThing", "OneShotTestDo"][i])
        out += struct.pack("<HHHBBIIII", typ, i, 0, 1 if i == 1 else 0, 0, nm, h, 0, body_at[i]) + bytes(0x14) + bytes([i]) * 16
    # blackboard: slots string, int, -, float, bool, vec3, pointer: (count, first, value offset, 0)
    slots = [(0, 0, 0), (1, 0, 0), (0, 1, 4), (1, 1, 4), (0, 2, 8), (0, 2, 8), (0, 2, 8)]
    for c, f, v in slots:
        out += struct.pack("<HHHH", c, f, v, 0)
    out += struct.pack("<II", bb_names[0] | (2 << 22), notes) + struct.pack("<II", bb_names[1] | (2 << 22), notes)
    bb_values = len(out)
    out += struct.pack("<i", 3) + struct.pack("<f", 0.5)
    check(len(out) == bb_at + bb_size, "the made-up blackboard's size")
    link_entries = {}
    for i, (imm, io, ch) in enumerate(bodies):
        check(len(out) == body_at[i], "the made-up bodies' place")
        b = bytearray()
        for f, c in imm:
            b += struct.pack("<II", f, c)
        for f, c in io:
            b += struct.pack("<II", f, c)
        groups = bytearray(20)
        if ch:
            groups[4], groups[5] = len(ch), 0
        b += groups
        entries_at = body_at[i] + 0xA4 + 4 * len(ch)
        for k in range(len(ch)):
            b += struct.pack("<I", entries_at + 8 * k)
        for k, (node, label) in enumerate(ch):
            link_entries[(i, k)] = entries_at + 8 * k
            b += struct.pack("<II", node, S(label))
        out += b
    imm_entry = {}
    out += b"".join(struct.pack("<I", o) for o in imm_off)
    for t in range(6):
        for k, (nm, flags, val) in enumerate(imm_arrays.get(t, [])):
            imm_entry[(t, k)] = len(out)
            out += struct.pack("<II", nm, flags) + val
    check(len(out) == io_at, "the made-up immediate section's size")
    out += b"".join(struct.pack("<I", o) for o in io_off)
    io_entry = {}
    for j in range(12):
        for k, e in enumerate(arrays.get(j, [])):
            io_entry[(j, k)] = len(out)
            if j & 1:
                out += struct.pack("<I", e)
            else:
                nm, src, srcp, flags, val = e
                out += struct.pack("<IhhI", nm, src, srcp, flags) + val
    check(len(out) == pool_at, "the made-up io section's size")
    out += S.b
    return bytes(out), {"bb_values": bb_values, "links": link_entries, "imm": imm_entry, "io": io_entry, "pool": pool_at}


class Harness:
    def __init__(self, cc, tmp):
        self.tmp = tmp
        (tmp / "ainb_harness.c").write_text(HARNESS, encoding="utf-8")
        self.exe = tmp / ("ainb_harness.exe" if WINDOWS else "ainb_harness")
        subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-variable", "-I", str(ROOT / "host"),
                        str(tmp / "ainb_harness.c"), str(ROOT / "host/mod_ainb.c"), str(ROOT / "host/mod_json.c"),
                        str(ROOT / "host/restbl.c"), "-o", str(self.exe), "-lm"], check=True)
        self.n = 0

    def run(self, *args):
        r = subprocess.run([str(self.exe), *map(str, args)], capture_output=True, text=True, encoding="utf-8", timeout=600)
        check(r.returncode == 0, "the harness failed (exit %d) on %s\n%s%s" % (r.returncode, args[0], r.stdout, r.stderr))
        return r.stdout

    def change(self, data, *ops):
        self.n += 1
        d = self.tmp / ("c%d" % self.n)
        d.mkdir()
        (d / "in.ainb").write_bytes(data)
        files = []
        for i, op in enumerate(ops):
            (d / ("op%d.json" % i)).write_text(json.dumps(op), encoding="utf-8")
            files.append(d / ("op%d.json" % i))
        said = self.run("change", d / "in.ainb", d / "out.ainb", *files)
        return said, (d / "out.ainb").read_bytes()


def differs_only(a, b, spans):
    """1 when b is a with only the bytes of spans [(at, len)] changed (b may be longer: strings appended)"""
    a2 = bytearray(b[:len(a)])
    for at, n in spans:
        a2[at:at + n] = a[at:at + n]
    return bytes(a2) == a


def made_up_checks(h):
    data, at = made_up()
    said, same = h.change(data)
    check(same == data, "a file read and written with no change is not the same bytes")
    d = h.tmp / "j"
    d.mkdir()
    (d / "t.ainb").write_bytes(data)
    check("nodes 3" in h.run("json", d / "t.ainb", d / "t.json"), "the reader's node count")
    j = json.loads((d / "t.json").read_text(encoding="utf-8"))
    check(j["name"] == "TestTree.action.root" and j["category"] == "AI" and j["commands"] == [{"name": "Root", "root": 0}],
          "the JSON's name, category and commands: %r" % {k: j[k] for k in ("name", "category", "commands")})
    n1 = j["nodes"][1]
    check([n["name"] for n in j["nodes"]] == ["", "QueryTestThing", "OneShotTestDo"] and j["nodes"][0]["type"] == 2,
          "the JSON's nodes: %r" % [(n["type"], n["name"]) for n in j["nodes"]])
    check(n1["params"] == [{"type": "int", "name": "Count", "flags": 0x80000000, "value": 0},
                           {"type": "float", "name": "Speed", "flags": 0, "value": 1.5},
                           {"type": "string", "name": "Label", "flags": 0, "value": "a"}], "the JSON's parameters: %r" % n1["params"])
    check(n1["inputs"] == [{"type": "int", "name": "Fed", "from": 2, "output": 0, "flags": 0, "value": 0},
                           {"type": "float", "name": "In", "from": -1, "output": 0, "flags": 0x00800000, "value": 2}],
          "the JSON's inputs: %r" % n1["inputs"])
    check(j["nodes"][2]["outputs"] == [{"type": "int", "name": "Value"}] and
          j["nodes"][2]["params"] == [{"type": "vec3", "name": "Offset", "flags": 0, "value": [1, 2, 3]}],
          "the JSON's outputs and a vec3: %r" % j["nodes"][2])
    check(j["nodes"][0]["links"] == [{"type": 2, "to": 1, "name": ""}, {"type": 2, "to": 2, "name": ""}], "the JSON's links")
    check(j["blackboard"] == [{"type": "int", "name": "Mode", "value": 3}, {"type": "float", "name": "Fear", "value": 0.5}],
          "the JSON's blackboard: %r" % j["blackboard"])
    # each change: its bytes only
    said, out = h.change(data, {"op": "param", "node": "QueryTestThing", "name": "Speed", "value": 4.25})
    e = at["imm"][(2, 0)]
    check("change 1 made" in said and differs_only(data, out, [(e + 8, 4)]) and struct.unpack_from("<f", out, e + 8)[0] == 4.25
          and len(out) == len(data), "a float parameter changed: %s" % said)
    said, out = h.change(data, {"op": "param", "node": 2, "name": "Offset", "value": [4, 5, 6]})
    e = at["imm"][(4, 0)]
    check("made" in said and differs_only(data, out, [(e + 8, 12)]) and struct.unpack_from("<3f", out, e + 8) == (4, 5, 6),
          "a vec3 parameter changed: %s" % said)
    said, out = h.change(data, {"op": "param", "node": 1, "name": "Label", "value": "flee now"})
    e = at["imm"][(3, 0)]
    off = struct.unpack_from("<I", out, e + 8)[0]
    check("made" in said and out[at["pool"] + off:].split(b"\0")[0] == b"flee now" and len(out) == len(data) + 9
          and differs_only(data, out, [(e + 8, 4)]), "a string parameter: its new string appended to the pool: %s" % said)
    said, out = h.change(data, {"op": "param", "node": 1, "name": "Label", "value": "Speed"})
    check(len(out) == len(data) and struct.unpack_from("<I", out, at["imm"][(3, 0)] + 8)[0] ==
          data[at["pool"]:].index(b"\0Speed\0") + 1, "a string the pool has already is not appended again")
    said, out = h.change(data, {"op": "input", "node": 1, "name": "In", "value": 9.5})
    e = at["io"][(4, 0)]
    check("made" in said and differs_only(data, out, [(e + 12, 4)]) and struct.unpack_from("<f", out, e + 12)[0] == 9.5,
          "an input's own value changed: %s" % said)
    said, out = h.change(data, {"op": "blackboard", "name": "Fear", "value": 0.25})
    check("made" in said and differs_only(data, out, [(at["bb_values"] + 4, 4)]) and
          struct.unpack_from("<f", out, at["bb_values"] + 4)[0] == 0.25, "a blackboard default changed: %s" % said)
    said, out = h.change(data, {"op": "link", "node": 0, "link": 1, "to": 1})
    e = at["links"][(0, 1)]
    check("made" in said and differs_only(data, out, [(e, 4)]) and struct.unpack_from("<I", out, e)[0] == 1,
          "a child link led to another node: %s" % said)
    # refused, with why; the file unchanged
    for op, want in (
            ({"op": "param", "node": 1, "name": "Count", "value": 2}, "bound to the blackboard"),
            ({"op": "input", "node": 1, "name": "Fed", "value": 2}, "fed by another node"),
            ({"op": "param", "node": 1, "name": "Speed", "value": "fast"}, "is a float"),
            ({"op": "param", "node": 1, "name": "Speed", "value": True}, "is a float"),
            ({"op": "param", "node": 2, "name": "Offset", "value": [1, 2]}, "is a vec3"),
            ({"op": "blackboard", "name": "Mode", "value": 1.5}, "is an int"),
            ({"op": "param", "node": 7, "name": "Speed", "value": 1}, "no node 7"),
            ({"op": "param", "node": "NoSuchNode", "name": "Speed", "value": 1}, "no node NoSuchNode"),
            ({"op": "param", "node": 1, "name": "Nope", "value": 1}, "has no parameter Nope"),
            ({"op": "blackboard", "name": "Nope", "value": 1}, "no entry Nope"),
            ({"op": "link", "node": 0, "link": 2, "to": 1}, "has 2 children"),
            ({"op": "link", "node": 1, "link": 0, "to": 2}, "has 0 children"),
            ({"op": "link", "node": 0, "link": 0, "to": 0}, "lead to itself"),
            ({"op": "grow", "node": 0}, "param, input, blackboard or link")):
        said, out = h.change(data, op)
        check("refused" in said and want in said and out == data, "%r: not refused as %r: %s" % (op, want, said))
    print("ok: a made-up AINB read, shown as JSON, and changed in place (a parameter, an input, a blackboard default, a "
          "link, a new string); refusals")
    # a content stage's tree from a pack: renamed, changed
    pack = arch.sarc({"AI/TestTree.action.root.ainb": data, "Actor/Obj_X.engine__actor__ActorParam.bgyml": b"YB"})
    d = h.tmp / "tree"
    d.mkdir()
    (d / "p.sarc").write_bytes(pack)
    spec = {"tree": 1, "name": "M00000001_Flee.action.root", "from": "AI/TestTree.action.root.ainb",
            "patch": [{"op": "param", "node": 1, "name": "Speed", "value": 8}]}
    (d / "spec.json").write_text(json.dumps(spec), encoding="utf-8")
    said = h.run("tree", d / "p.sarc", d / "spec.json", d / "out.ainb")
    out = (d / "out.ainb").read_bytes()
    name_at = struct.unpack_from("<I", out, 8)[0]
    check(said.startswith("made") and out[at["pool"] + name_at:].split(b"\0")[0] == b"M00000001_Flee.action.root"
          and struct.unpack_from("<f", out, at["imm"][(2, 0)] + 8)[0] == 8, "a tree made from a pack's member: %s" % said)
    spec["from"] = "AI/Other.action.root.ainb"
    (d / "spec.json").write_text(json.dumps(spec), encoding="utf-8")
    check("has no AI/Other" in h.run("tree", d / "p.sarc", d / "spec.json", d / "x.ainb"), "a tree from a member the pack lacks")
    spec["from"], spec["patch"] = "AI/TestTree.action.root.ainb", [{"op": "link", "node": 0, "link": 5, "to": 1}]
    (d / "spec.json").write_text(json.dumps(spec), encoding="utf-8")
    said = h.run("tree", d / "p.sarc", d / "spec.json", d / "x.ainb")
    check(said.startswith("failed change 1:") and "children" in said, "a tree's refused change: %s" % said)
    print("ok: a content stage's tree: copied from the pack, renamed and changed")


def files_check(h, folder):
    """every .ainb under folder (this PC's own copies): read, shown, and changed to the values the file has (its first
    constant float, int or bool parameter, its first child link, its first int or float blackboard entry), which must give
    the same bytes. Prints the counts; keeps nothing"""
    lines = []
    for p in sorted(Path(folder).rglob("*")):
        if not p.is_file() or p.read_bytes()[:4] != b"AIB ":
            continue
        j = h.tmp / "one.json"
        out = h.run("json", p, j)
        ops = []
        if out.startswith("nodes"):
            m = json.loads(j.read_text(encoding="utf-8"))
            for n in m["nodes"]:
                ps = [x for x in n["params"] if x["type"] in ("int", "float", "bool") and not x["flags"] & 0x80000000
                      and x["value"] is not None
                      and sum(1 for y in n["params"] if y["name"] == x["name"]) == 1]
                named = sum(1 for y in m["nodes"] if y["name"] == n["name"])
                if ps and n["name"] and named == 1:
                    ops.append({"op": "param", "node": n["name"], "name": ps[0]["name"], "value": ps[0]["value"]})
                    break
            for n in m["nodes"]:
                kids = [x for x in n["links"] if x["type"] == 2]
                if kids and kids[0]["to"] != n["index"]:
                    ops.append({"op": "link", "node": n["index"], "link": 0, "to": kids[0]["to"]})
                    break
            for e in m["blackboard"]:
                if e["type"] in ("int", "float") and e.get("value") is not None and sum(1 for y in m["blackboard"] if y["name"] == e["name"]) == 1:
                    ops.append({"op": "blackboard", "name": e["name"], "value": e["value"]})
                    break
        # (a float shown with 9 digits is the same float again)
        lines.append(str(p) + "\t" + "\x01".join(json.dumps(o) for o in ops))
    (h.tmp / "list.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")
    said = h.run("files", h.tmp / "list.txt")
    print(said.strip())
    last = said.strip().splitlines()[-1].split()
    check(last[0] == "files" and last[1] == last[3] and last[5] == "0", "not every file read back the same: %s" % said)
    print("ok: %s files read, shown and changed to their own values: the same bytes" % last[1])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--files", help="(this PC only) a folder of the game's own .ainb files")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="mod-ainb-") as tmp:
        h = Harness(a.cc, Path(tmp))
        if a.files:
            files_check(h, a.files)
            return
        made_up_checks(h)
    print("PASS: AINB read, shown and changed in place (host/mod_ainb.c)")


if __name__ == "__main__":
    main()
