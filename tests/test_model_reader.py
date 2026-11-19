"""The facts of a model file for the map editor (host/oot_model.c): names, shapes, materials, bones and bounds, read through the
host's file layer (mods first) and cut or damaged at every place without a read past the file.

No game file: a model file of version 10 is built here from invented names and values, with every structure the reader reads
(the FRES header, FMDL, FSKL and its bones and matrix palette, FVTX, FSHP with its meshes and bounds, FMAT with its shader
info, options, parameters and render info), once with its names in the file and once with its names as ids into a shared
string table (Shader/ExternalBinaryString.bfres.zs, made here too), in a zstd frame made with a dictionary of a
Pack/ZsDic.pack.zs of this test's making. The format has one byte order for these files (little-endian; the container's
byte-order mark says so): a file that says otherwise is refused, which is the only second case there is. The C harness prints
every field the reader gives; this file computes the same facts from the invented data (the bones' rest poses and the
bounds' transform with its own matrix code, the inverse matrices as inverses of those) and compares the two. Then the file is
cut at every length, each 8-byte word of it is overwritten with four values, and the string table is cut at every length:
each load is refused with a reason, or it gives the same facts as the whole file (a cut that took only what is not read),
with the sanitizer where the compiler has it.

How complete the invented file is against the real format: every field the reader reads is in it, at the offsets the real
files have them (docs/map-data.md, "The model file"). What it leaves out is what the reader does not read: the other fields of
each structure (name hashes and left and right links of the dictionaries, the attribute and sampler assignment arrays,
user data, the vertex attributes, sub-mesh index ranges, the GPU data), and all of the 23,418 real shapes' and 21,515
materials' variety beyond these. It cannot show that the real files read the way the document says: that is the throwaway
run over the game's own files that the document reports.

    python -I -B tests/test_model_reader.py [--cc gcc]
"""
import argparse
import difflib
import math
import os
import re
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

import zstandard

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_MODULES = ["zstandard"]

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"
ZSTD = ROOT / "third_party" / "zstd" / "lib"
ZSTD_FILES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c", "common/xxhash.c",
              "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c", "decompress/zstd_decompress.c",
              "decompress/zstd_decompress_block.c"]

PI = math.pi

# ---- the invented model

# the skeleton: name, parent, smooth matrix, rigid matrix (the palette: smooth ones 0 and 1, the rigid one is 2), flags, scale, rotation, translation
BONES = [
    ("Root", -1, -1, -1, 0, (1, 1, 1), (0, 0, 0, 0), (0, 0.5, 0)),
    ("Spine", 0, 0, -1, 1, (1, 2, 1), (0, 0, PI / 2, 0), (1, 0, 0)),
    ("Arm", 1, 1, -1, 2, (1, 1, 0.5), (PI / 2, 0, 0, 0), (0, 2, 0)),
    ("Hand", 2, -1, 2, 3, (2, 1, 1), (0, PI, 0, 0), (0.25, 0, -1)),
]
QUAT = [(0, 0, 0, 1), (0, 0, math.sin(PI / 4), math.cos(PI / 4)), (math.sin(PI / 4), 0, 0, math.cos(PI / 4)), (0, 1, 0, 0)]
PALETTE = [1, 2, 3]   # (the bone of each palette entry: smooth 0, smooth 1, rigid)
SMOOTH, RIGID = 2, 1
DICT = ["ns_enable_albedo", "ns_enable_emission", "ns_emission_select", "o_enable_glow_pulse", "ns_texture0_sampler", "ns_roughness_select",
        "ns_unused_a", "ns_unused_b"]

# a shape: name, flags, material, bone, vertex buffer, influences, skin list, meshes [(sub-meshes, indices)], boxes, sphere
BOX = lambda *v: tuple(v)
SHAPES = [
    ("ShapeA", 2, 0, 3, 0, 0, [], [(2, 300), (1, 150)],
     [BOX(0, 1, 2, 0.5, 0.25, 1), BOX(1, 1, 2, 0.5, 0.25, 1), BOX(0.5, 1, 2, 1, 0.25, 1), BOX(0, 1, 2, 0.5, 0.25, 1), BOX(0, 1, 2, 0.5, 0.25, 1)], (0, 1, 2, 3)),
    ("ShapeB_skin", 2, 1, 0, 1, 2, [1, 2], [(1, 36)], [BOX(3, 3, 3, 1, 1, 1), BOX(3, 3, 3, 1, 1, 1)], None),
    ("ShapeC_meshlet", 0x12, 2, 1, 2, 0, [], [], [BOX(-2, 0, 0, 2, 4, 1)], (-2, 0, 0, 5)),
    ("ShapeD_nobox", 2, 0, 0, 0, 1, [3], [(1, 6)], None, None),
]
VERTEX_COUNTS = [1000, 24, None]   # (None: an empty slot, as a meshlet model has)

# a material: name, samplers [(name, texture)], shader (None or a dict), render info [(name, type, values)]
MATERIALS = [
    {"name": "Mt_Emit", "samplers": [("_a0", "Tex_Alb"), ("_ec0", "Tex_Emi_C"), ("_e1", "Tex_Emi_B"), ("bake0", "Tex_Bake"), ("em0", "Tex_Em")],
     "archive": "Model", "model": "model",
     # options as the file lists them: the bits first, then the others, each with its place in the dictionary
     "bits": [(0, 1), (1, 1), (3, 0)], "choices": [(2, "1001"), (4, "2"), (5, "300"), (6, "")], "table": True,
     "params": [("p_x_other", 12, [9.0]), ("ns_emission_intensity", 12, [25.5]), ("p_bake_emission_single_color", 15, [1, 0.5, 0.25, 1]),
                ("p_flag_glow", 0, [1]), ("p_Emission_count", 5, [-3, 4]), ("p_glow_matrix", 27, [0]), ("p_other_u", 9, [7, 8])],
     "render": [("gsys_render_state_mode", 2, ["translucent"]), ("gsys_render_state_blend_mode", 2, ["color"]), ("gsys_alpha_test_enable", 2, ["false"]),
                ("gsys_alpha_test_value", 1, [0.5]), ("gsys_priority", 0, [-2]), ("gsys_color_blend_const_color", 1, [0, 0.25, 0.5, 1])]},
    {"name": "Mt_Plain", "samplers": [("_a0", "Tex_Alb2"), ("_n0", "Tex_Nrm")], "archive": "Model", "model": "model",
     "bits": [(0, 1)], "choices": [(1, "0"), (2, "5"), (3, "x")], "table": False,
     "params": [("ns_emission_intensity", 12, [1.0]), ("p_warp_emission_color0", 15, [1, 1, 1, 1])],
     "render": [("gsys_render_state_mode", 2, ["opaque"]), ("gsys_render_state_blend_mode", 2, ["none"]), ("gsys_alpha_test_enable", 2, ["true"])]},
    {"name": "Mt_NoShader", "samplers": [("_a0", "Tex_Only")], "archive": None},
]
MODEL_NAME, PROJECT = "ModelOne", "ProjOne"


# ---- the file

class Img:
    """A model file under construction: names as offsets (inline), or as ids of the shared string table"""

    def __init__(self, ids, big_endian=False):
        self.b = bytearray(0x100)
        self.ids = ids
        self.table = {}   # name -> id
        self.be = big_endian

    def alloc(self, n, align=8):
        at = -len(self.b) % align
        self.b += bytes(at)
        off = len(self.b)
        self.b += bytes(n)
        return off

    def w(self, off, fmt, *v):
        struct.pack_into("<" + fmt, self.b, off, *v)

    def name_id(self, s):
        return self.table.setdefault(s, 0x00123456789ABC00 + 0x10001 * len(self.table) * 7 + sum(s.encode()))

    def name(self, off, s):
        if not s:
            self.w(off, "Q", 0)
        elif self.ids:
            self.w(off, "Q", self.name_id(s))
        else:
            at = self.alloc(2 + len(s.encode()) + 1, 2)
            self.w(at, "H", len(s.encode()))
            self.b[at + 2:at + 2 + len(s.encode())] = s.encode()
            self.w(off, "Q", at)

    def dict_of(self, names):
        at = self.alloc(8 + 16 * (len(names) + 1))
        self.w(at + 4, "i", len(names))
        for i, n in enumerate(names):
            self.name(at + 8 + 16 * (i + 1) + 8, n)
        return at


def material(img, spec):
    o = img.alloc(0xB0)
    img.b[o:o + 4] = b"FMAT"
    img.name(o + 8, spec["name"])
    sm = spec["samplers"]
    img.w(o + 0xA3, "B", len(sm))
    tex = img.alloc(8 * len(sm))
    for i, (_, t) in enumerate(sm):
        img.name(tex + 8 * i, t)
    img.w(o + 0x20, "Q", tex)
    img.w(o + 0x38, "Q", img.dict_of([n for n, _ in sm]))
    if spec["archive"] is None:
        return o
    si, sa = img.alloc(0x58), img.alloc(0x50)
    img.w(o + 0x10, "Q", si)
    img.w(si, "Q", sa)
    img.name(sa, spec["archive"])
    img.name(sa + 8, spec["model"])
    img.w(sa + 0x40, "Q", img.dict_of(DICT))
    # the options: the bits are a word, the others a list of names (strings of values), the table says where each is in the dictionary
    bits, choices = spec["bits"], spec["choices"]
    word = img.alloc(8)
    img.w(word, "Q", sum(v << i for i, (_, v) in enumerate(bits)))
    img.w(si + 0x28, "Q", word)
    cl = img.alloc(8 * len(choices))
    for i, (_, v) in enumerate(choices):
        img.name(cl + 8 * i, v)
    img.w(si + 0x30, "Q", cl)
    if spec["table"]:
        order = [d for d, _ in bits] + [d for d, _ in choices]
        tb = img.alloc(2 * len(order))
        for i, d in enumerate(order):
            img.w(tb + 2 * i, "H", d)
        img.w(si + 0x38, "Q", tb)
    img.w(si + 0x46, "H", len(bits))
    img.w(si + 0x48, "H", len(bits) + len(choices))
    # the parameters: values in the material, the list of names, types and offsets in the assignment
    params = spec["params"]
    pl, pv = img.alloc(24 * len(params)), img.alloc(64 * len(params))
    for i, (n, ty, vals) in enumerate(params):
        img.name(pl + 24 * i + 8, n)
        img.w(pl + 24 * i + 16, "H", 64 * i)
        img.w(pl + 24 * i + 18, "H", ty)
        for j, v in enumerate(vals):
            if 12 <= ty <= 15:
                img.w(pv + 64 * i + 4 * j, "f", v)
            elif ty in (4, 5, 6, 7):
                img.w(pv + 64 * i + 4 * j, "i", v)
            else:
                img.w(pv + 64 * i + 4 * j, "I", v)
    img.w(sa + 0x20, "Q", pl)
    img.w(sa + 0x4A, "H", len(params))
    img.w(o + 0x58, "Q", pv)
    # the render info: a list of (name, type), the counts, the offsets and the values
    ri = spec["render"]
    rl, rc, ro = img.alloc(16 * len(ri)), img.alloc(2 * len(ri), 2), img.alloc(2 * len(ri), 2)
    rd = img.alloc(sum(8 * len(v) for _, _, v in ri) + 8)
    at = 0
    for i, (n, ty, vals) in enumerate(ri):
        img.name(rl + 16 * i, n)
        img.w(rl + 16 * i + 8, "B", ty)
        img.w(rc + 2 * i, "H", len(vals))
        img.w(ro + 2 * i, "H", at)
        for j, v in enumerate(vals):
            if ty == 0:
                img.w(rd + at + 4 * j, "i", v)
            elif ty == 1:
                img.w(rd + at + 4 * j, "f", v)
            else:
                img.name(rd + at + 8 * j, v)
        at += (8 if ty == 2 else 4) * len(vals)
    img.w(sa + 0x10, "Q", rl)
    img.w(sa + 0x48, "H", len(ri))
    img.w(o + 0x40, "Q", rd)
    img.w(o + 0x48, "Q", rc)
    img.w(o + 0x50, "Q", ro)
    return o


def shape(img, s, vbs):
    name, flags, mat, bone, vb, infl, skins, meshes, boxes, sphere = s
    o = img.alloc(0x60)
    img.b[o:o + 4] = b"FSHP"
    img.w(o + 4, "I", flags)
    img.name(o + 8, name)
    img.w(o + 0x52, "H", mat)
    img.w(o + 0x54, "H", bone)
    img.w(o + 0x56, "H", vb)
    img.w(o + 0x58, "H", len(skins))
    img.w(o + 0x5A, "B", infl)
    img.w(o + 0x5B, "B", len(meshes))
    if meshes:
        ma = img.alloc(0x38 * len(meshes))
        for i, (subs, idx) in enumerate(meshes):
            img.w(ma + 0x38 * i + 0x2C, "I", idx)
            img.w(ma + 0x38 * i + 0x34, "I", subs)
        img.w(o + 0x18, "Q", ma)
    else:
        img.w(o + 0x18, "Q", img.alloc(0x40))   # (a meshlet shape's own record)
    if skins:
        sl = img.alloc(2 * len(skins), 2)
        for i, b in enumerate(skins):
            img.w(sl + 2 * i, "H", b)
        img.w(o + 0x20, "Q", sl)
    if boxes:
        ba = img.alloc(24 * len(boxes))
        for i, bx in enumerate(boxes):
            for j, v in enumerate(bx):
                img.w(ba + 24 * i + 4 * j, "f", v)
        img.w(o + 0x38, "Q", ba)
    if sphere:
        sa = img.alloc(16)
        for j, v in enumerate(sphere):
            img.w(sa + 4 * j, "f", v)
        img.w(o + 0x40, "Q", sa)
    return o


def build(ids=False, euler=True, mutate=None):
    """The model file as bytes, and the shared string table's names when ids is set (the table is made from img.table)"""
    img = Img(ids)
    img.b[0:4] = b"FRES"
    img.b[8:12] = bytes([0, 4, 10, 0])
    img.b[0x0C:0x0E] = b"\xff\xfe"
    img.w(0xEE, "B", 2 if ids else 0)
    img.name(0x20, PROJECT + "." + MODEL_NAME)
    fm = img.alloc(0x78)
    img.b[fm:fm + 4] = b"FMDL"
    img.w(0x28, "Q", fm)
    img.w(0xDC, "H", 1)
    img.name(fm + 8, MODEL_NAME)
    # the skeleton
    sk = img.alloc(0x40)
    img.b[sk:sk + 4] = b"FSKL"
    img.w(sk + 4, "I", 0x1100 if euler else 0x0100)
    ba = img.alloc(0x58 * len(BONES))
    for i, (n, parent, sm, rg, fl, sc, rot, tr) in enumerate(BONES):
        o = ba + 0x58 * i
        img.name(o, n)
        img.w(o + 0x22, "h", parent)
        img.w(o + 0x24, "h", sm)
        img.w(o + 0x26, "h", rg)
        img.w(o + 0x2C, "I", fl)
        img.w(o + 0x30, "3f", *sc)
        img.w(o + 0x3C, "4f", *(rot if euler else QUAT[i]))
        img.w(o + 0x4C, "3f", *tr)
    img.w(sk + 0x10, "Q", ba)
    pl = img.alloc(2 * len(PALETTE), 2)
    for i, b in enumerate(PALETTE):
        img.w(pl + 2 * i, "H", b)
    img.w(sk + 0x18, "Q", pl)
    inv = img.alloc(48 * SMOOTH)
    worlds = expected_worlds(euler)
    for k in range(SMOOTH):
        img.w(inv + 48 * k, "12f", *invert34(worlds[PALETTE[k]]))
    img.w(sk + 0x20, "Q", inv)
    img.w(sk + 0x38, "H", len(BONES))
    img.w(sk + 0x3A, "H", SMOOTH)
    img.w(sk + 0x3C, "H", RIGID)
    img.w(fm + 0x18, "Q", sk)
    # the vertex buffers
    vbs = img.alloc(0x58 * len(VERTEX_COUNTS))
    for i, c in enumerate(VERTEX_COUNTS):
        if c is not None:
            img.b[vbs + 0x58 * i:vbs + 0x58 * i + 4] = b"FVTX"
            img.w(vbs + 0x58 * i + 0x50, "I", c)
    img.w(fm + 0x20, "Q", vbs)
    img.w(fm + 0x68, "H", len(VERTEX_COUNTS))
    # the shapes and the materials
    sh = [shape(img, s, vbs) for s in SHAPES]
    # (the shapes are one array in the file: copied side by side)
    arr = img.alloc(0x60 * len(sh))
    for i, o in enumerate(sh):
        img.b[arr + 0x60 * i:arr + 0x60 * (i + 1)] = img.b[o:o + 0x60]
    img.w(fm + 0x28, "Q", arr)
    img.w(fm + 0x6A, "H", len(SHAPES))
    ms = [material(img, m) for m in MATERIALS]
    marr = img.alloc(0xB0 * len(ms))
    for i, o in enumerate(ms):
        img.b[marr + 0xB0 * i:marr + 0xB0 * (i + 1)] = img.b[o:o + 0xB0]
    img.w(fm + 0x38, "Q", marr)
    img.w(fm + 0x6C, "H", len(MATERIALS))
    if mutate:
        mutate(img)
    return bytes(img.b), img.table


def external(table):
    """The shared string table: a container with its ids (sorted) at 0xB8 and a dictionary of strings at 0xC0"""
    ids = sorted(table.items(), key=lambda kv: kv[1])
    b = bytearray(0x100)
    b[0:4] = b"FRES"
    b += bytes(-len(b) % 8)
    ia = len(b)
    b += b"".join(struct.pack("<Q", i) for _, i in ids)
    da = len(b)
    b += bytes(8 + 16 * (len(ids) + 1))
    struct.pack_into("<i", b, da + 4, len(ids))
    for k, (n, _) in enumerate(ids):
        b += bytes(-len(b) % 2)
        at = len(b)
        b += struct.pack("<H", len(n.encode())) + n.encode() + b"\0"
        struct.pack_into("<Q", b, da + 8 + 16 * (k + 1) + 8, at)
    struct.pack_into("<QQ", b, 0xB8, ia, da)
    return bytes(b)


# ---- what the facts should be, from the invented data

def rot_matrix(euler, rot):
    if euler:
        x, y, z = rot[:3]
        cx, sx, cy, sy, cz, sz = math.cos(x), math.sin(x), math.cos(y), math.sin(y), math.cos(z), math.sin(z)
        return [[cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx], [sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx], [-sy, cy * sx, cy * cx]]
    x, y, z, w = rot
    n = math.sqrt(x * x + y * y + z * z + w * w)
    x, y, z, w = x / n, y / n, z / n, w / n
    return [[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)], [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
            [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]]


def mul34(a, b):
    out = []
    for i in range(3):
        row = [sum(a[i * 4 + k] * b[k * 4 + j] for k in range(3)) for j in range(4)]
        row[3] += a[i * 4 + 3]
        out += row
    return out


def invert34(m):
    a = [[m[0], m[1], m[2]], [m[4], m[5], m[6]], [m[8], m[9], m[10]]]
    det = (a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]))
    inv = [[(a[(j + 1) % 3][(i + 1) % 3] * a[(j + 2) % 3][(i + 2) % 3] - a[(j + 1) % 3][(i + 2) % 3] * a[(j + 2) % 3][(i + 1) % 3]) / det for j in range(3)] for i in range(3)]
    t = [m[3], m[7], m[11]]
    return [inv[0][0], inv[0][1], inv[0][2], -sum(inv[0][k] * t[k] for k in range(3)),
            inv[1][0], inv[1][1], inv[1][2], -sum(inv[1][k] * t[k] for k in range(3)),
            inv[2][0], inv[2][1], inv[2][2], -sum(inv[2][k] * t[k] for k in range(3))]


def expected_worlds(euler):
    worlds = []
    for i, (_, parent, _, _, _, sc, rot, tr) in enumerate(BONES):
        r = rot_matrix(euler, rot if euler else QUAT[i])
        local = []
        for a in range(3):
            local += [r[a][b] * sc[b] for b in range(3)] + [tr[a]]
        worlds.append(mul34(worlds[parent], local) if parent >= 0 else local)
    return worlds


def num(v):
    v = round(v, 3)
    return "%.3f" % (0.0 if v == 0 else v)


def nums(vs):
    return " ".join(num(v) for v in vs)


def is_emission_name(n):
    return "emission" in n.lower() or "glow" in n.lower()


def expected(euler):
    out = ["model %s file %s.%s euler %d" % (MODEL_NAME, PROJECT, MODEL_NAME, int(euler))]
    worlds = expected_worlds(euler)
    lo, hi, used = None, None, 0
    for s in SHAPES:
        _, _, _, bone, _, infl, _, meshes, boxes, _ = s
        if not boxes:
            continue
        whole = boxes[meshes[0][0]] if meshes else boxes[0]
        c, e = whole[:3], whole[3:]
        w = worlds[bone] if infl == 0 else [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0]
        cc = [sum(w[k * 4 + j] * c[j] for j in range(3)) + w[k * 4 + 3] for k in range(3)]
        ee = [sum(abs(w[k * 4 + j]) * e[j] for j in range(3)) for k in range(3)]
        lo = [min(x, y) for x, y in zip(lo, [a - b for a, b in zip(cc, ee)])] if lo else [a - b for a, b in zip(cc, ee)]
        hi = [max(x, y) for x, y in zip(hi, [a + b for a, b in zip(cc, ee)])] if hi else [a + b for a, b in zip(cc, ee)]
        used += 1
    out.append("bounds %d min %s max %s shapes %d" % (1, nums(lo), nums(hi), used))
    for i, (n, parent, sm, rg, fl, sc, rot, tr) in enumerate(BONES):
        out.append("bone %d %s parent %d smooth %d rigid %d flags %d scale %s rotate %s translate %s world %s" % (
            i, n, parent, sm, rg, fl, nums(sc), nums(rot if euler else QUAT[i]), nums(tr), nums(worlds[i])))
    out.append("palette %d smooth %d bones %s" % (len(PALETTE), SMOOTH, " ".join(map(str, PALETTE))))
    for k in range(SMOOTH):
        out.append("inverse %d %s" % (k, nums(invert34(worlds[PALETTE[k]]))))
    for i, (n, flags, mat, bone, vb, infl, skins, meshes, boxes, sphere) in enumerate(SHAPES):
        meshlet = bool(flags & 0x10)
        out.append("shape %d %s meshlets %d material %d bone %d influences %d vertices %d indices %d lods %d counts %s skins %s" % (
            i, n, int(meshlet), mat, bone, infl, VERTEX_COUNTS[vb] or 0, 0 if meshlet or not meshes else meshes[0][1], 0 if meshlet else len(meshes),
            ",".join(str(m[1]) for m in meshes) or "-", ",".join(map(str, skins)) or "-"))
        if boxes:
            cursor, lod_boxes = 0, []
            for subs, _ in (meshes if not meshlet else [(0, 0)]):
                lod_boxes.append(boxes[cursor + subs])
                cursor += subs + 1
            out.append(" box %s lodboxes %s" % (nums(lod_boxes[0]), " | ".join(nums(b) for b in lod_boxes)))
        else:
            out.append(" nobox")
        out.append(" sphere %s" % (nums(sphere) if sphere else "none"))
    for i, m in enumerate(MATERIALS):
        sm = [(n, t, int(bool(re.fullmatch(r"_?e[cm]?\d+", n)))) for n, t in m["samplers"]]
        if m["archive"] is None:
            out.append("material %d %s archive - - blend 0 emsamplers %d emoption -1" % (i, m["name"], sum(e for _, _, e in sm)))
        else:
            options = []
            for d, v in m["bits"]:
                options.append((DICT[d], str(v)))
            for d, v in m["choices"]:
                options.append((DICT[d], v))
            if not m["table"]:
                options = [(DICT[k], v) for k, (_, v) in enumerate(m["bits"] + m["choices"])]
            render = {n: " ".join(("%g" % float(x) if ty == 1 else str(x)) for x in v) for n, ty, v in m["render"]}
            mode, blend, test = render.get("gsys_render_state_mode"), render.get("gsys_render_state_blend_mode"), render.get("gsys_alpha_test_enable")
            cls = 2 if blend == "color" or mode == "translucent" else 1 if test == "true" or mode == "mask" else 0
            em = [v for n, v in options if n == "ns_enable_emission"]
            out.append("material %d %s archive %s %s blend %d emsamplers %d emoption %s" % (
                i, m["name"], m["archive"], m["model"], cls, sum(e for _, _, e in sm), em[0] if em else -1))
        for n, t, e in sm:
            out.append(" sampler %s tex %s emission %d" % (n, t, e))
        if m["archive"] is None:
            continue
        for n, ty, vals in m["params"]:
            if not is_emission_name(n):
                continue
            kind = 1 if ty <= 3 else 2 if ty <= 7 else 3 if ty <= 11 else 4 if ty <= 15 else 5
            count = ty + 1 if ty <= 3 else ty - 3 if ty <= 7 else ty - 7 if ty <= 11 else ty - 11 if ty <= 15 else 0
            body = "".join(" " + (num(v) if kind == 4 else str(v)) for v in vals[:count])
            out.append(" param %s kind %d count %d%s" % (n, kind, count, body))
        for n, v in options:
            out.append(" option %s = %s emission %d" % (n, v, int(is_emission_name(n))))
        for n, ty, vals in m["render"]:
            out.append(" render %s = %s" % (n, render[n]))
    return "\n".join(out)


# ---- the container files

def sarc(files):
    names = b""
    off = {}
    for n in files:
        off[n] = len(names)
        names += n.encode() + b"\0"
        names += bytes(-len(names) % 4)
    sfat = b"SFAT" + struct.pack("<HHI", 12, len(files), 0x65)
    data, nodes = b"", b""
    for n, body in files.items():
        start = len(data)
        data += body + bytes(-len(body) % 4)
        nodes += struct.pack("<IIII", 0, 0x01000000 | (off[n] // 4), start, start + len(body))
    sfnt = b"SFNT" + struct.pack("<HH", 8, 0) + names
    data_at = 0x14 + len(sfat) + len(nodes) + len(sfnt)
    data_at += -data_at % 8
    head = b"SARC" + struct.pack("<H", 0x14) + b"\xff\xfe" + struct.pack("<IIHH", data_at + len(data), data_at, 0x100, 0)
    out = head + sfat + nodes + sfnt
    return out + b"\0" * (data_at - len(out)) + data


def frame(data, dictionary=None):
    d = zstandard.ZstdCompressionDict(dictionary, dict_type=zstandard.DICT_TYPE_RAWCONTENT) if dictionary else None
    return zstandard.ZstdCompressor(level=3, dict_data=d, write_checksum=True).compress(data)


class Rom:
    """A RomFS folder with the invented model (names inline: ProjOne.ModelOne; as ids: ProjOne.ModelIds, which needs the shared
    table), a mod's model (ProjOne.ModelMod, only the mods' index has it, and ProjOne.ModelOne there too: it is the one read)"""

    def __init__(self, base):
        self.dir = base / "rom"
        self.mod = base / "mod" / "ProjOne.ModelOne.bfres.zs"
        self.dict_zs = (b"the zs dictionary of this test " + bytes(range(200))) * 4
        plain, _ = build(ids=False)
        ids, table = build(ids=True)
        self.plain, self.ids, self.ext = plain, ids, external(table)
        zsdic = sarc({"zs.zsdic": self.dict_zs, "bkprb.zsdic": b"x" * 40, "bcett.byml.zsdic": b"y" * 40, "pack.zsdic": b"z" * 40})
        self.files = {
            "Pack/ZsDic.pack.zs": frame(zsdic),
            "Shader/ExternalBinaryString.bfres.zs": frame(self.ext, self.dict_zs),
            "Model/ProjOne.ModelOne.bfres.zs": frame(plain, self.dict_zs),
            "Model/ProjOne.ModelIds.bfres.zs": frame(ids, self.dict_zs),
            "Model/ProjOne.ModelBad.bfres.zs": b"not a frame",
            "Model/ProjOne.ModelBig.bfres.zs": frame(build(ids=False, mutate=lambda i: i.b.__setitem__(slice(0x0C, 0x0E), b"\xfe\xff"))[0], self.dict_zs),
        }
        for rel, data in self.files.items():
            p = self.dir / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
        # the mods' index: the same name, another model (its names say so)
        mod_img, _ = build(ids=False, mutate=lambda i: i.name(0x20, "Mod.File"))
        self.mod.parent.mkdir(parents=True, exist_ok=True)
        self.mod.write_bytes(frame(mod_img, self.dict_zs))


HARNESS = r"""
#include "oot_model.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "oot_romfs.h"
const char *hos_romfs_dir;
static const char *mod_file;
int hos_mods_romfs(const char *rel, char *out, size_t cap) {
    if (strcmp(rel, "Model/ProjOne.ModelOne.bfres.zs")) return 0;
    FILE *f = fopen(mod_file, "rb");   /* (the mods' index has it while the file is there) */
    if (!f) return 0;
    fclose(f);
    snprintf(out, cap, "%s", mod_file);
    return 1;
}
void hos_log(const char *fmt, ...) { (void)fmt; }

static int echo;
static unsigned long long hash;
static void P(const char *fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (echo) fputs(buf, stdout);
    for (const char *c = buf; *c; c++) hash = (hash ^ (unsigned char)*c) * 1099511628211ull;
}

static double n3(double v) {
    v = floor(v * 1000 + 0.5) / 1000;
    return v == 0 ? 0 : v;
}
static void nums(const float *v, int n) {
    for (int i = 0; i < n; i++) P("%s%.3f", i ? " " : "", n3(v[i]));
}
static void list(const uint16_t *v, int n) {
    if (!n) { P("-"); return; }
    for (int i = 0; i < n; i++) P("%s%u", i ? "," : "", v[i]);
}

/* every fact the reader gives, one line each (and the strings touched: an unreadable one would crash here) */
static void dump(const ModelFile *m) {
    P("model %s file %s euler %d\n", model_name(m), model_file_name(m), model_euler(m));
    const ModelBounds b = model_bounds(m);
    P("bounds %d min ", b.found), nums(b.min, 3), P(" max "), nums(b.max, 3), P(" shapes %d\n", b.shapes);
    for (int i = 0; i < model_bone_count(m); i++) {
        const ModelBone *k = model_bone(m, i);
        P("bone %d %s parent %d smooth %d rigid %d flags %u scale ", i, k->name, k->parent, k->smooth_index, k->rigid_index, k->flags);
        nums(k->scale, 3), P(" rotate "), nums(k->rotate, 4), P(" translate "), nums(k->translate, 3), P(" world "), nums(k->world, 12), P("\n");
    }
    P("palette %d smooth %d bones", model_palette_count(m), model_palette_smooth(m));
    for (int k = 0; k < model_palette_count(m); k++) P(" %d", model_palette_bone(m, k));
    P("\n");
    for (int k = 0; model_inverse_bind(m, k); k++) P("inverse %d ", k), nums(model_inverse_bind(m, k), 12), P("\n");
    for (int i = 0; i < model_shape_count(m); i++) {
        const ModelShape *s = model_shape(m, i);
        P("shape %d %s meshlets %d material %d bone %d influences %d vertices %u indices %u lods %d counts ", i, s->name, (s->flags & MODEL_SHAPE_MESHLETS) != 0,
               s->material, s->bone, s->influences, s->vertex_count, s->index_count, s->lod_count);
        if (!s->lod_count) P("-");
        for (int l = 0; l < s->lod_count; l++) P("%s%u", l ? "," : "", s->lod_index_counts[l]);
        P(" skins ");
        list(s->skin_bones, s->skin_count);
        P("\n");
        if (s->has_box) {
            P(" box "), nums(&s->box.center[0], 3), P(" "), nums(&s->box.extent[0], 3), P(" lodboxes ");
            for (int l = 0; l < (s->lod_count ? s->lod_count : 1); l++) {
                if (l) P(" | ");
                nums(s->lod_boxes[l].center, 3), P(" "), nums(s->lod_boxes[l].extent, 3);
            }
            P("\n");
        } else P(" nobox\n");
        if (s->has_sphere) P(" sphere "), nums(s->sphere, 4), P("\n");
        else P(" sphere none\n");
    }
    for (int i = 0; i < model_material_count(m); i++) {
        const ModelMaterial *t = model_material(m, i);
        P("material %d %s archive %s %s blend %d emsamplers %d emoption %d\n", i, t->name, t->archive[0] ? t->archive : "-", t->shading_model[0] ? t->shading_model : "-",
               t->blend, t->emission_samplers, t->emission_option);
        for (int k = 0; k < t->sampler_count; k++) P(" sampler %s tex %s emission %d\n", t->samplers[k].name, t->samplers[k].texture, t->samplers[k].emission);
        for (int k = 0; k < t->param_count; k++) {
            const ModelParam *p = &t->params[k];
            P(" param %s kind %d count %d", p->name, p->kind, p->count);
            for (int j = 0; j < p->count; j++) {
                if (p->kind == MODEL_PARAM_FLOAT) P(" %.3f", n3(p->f[j]));
                else P(" %d", p->i[j]);
            }
            P("\n");
        }
        for (int k = 0; k < t->option_count; k++) P(" option %s = %s emission %d\n", t->options[k].name, t->options[k].value, t->options[k].emission);
        for (int k = 0; k < t->render_count; k++) P(" render %s = %s\n", t->render[k].name, t->render[k].value);
    }
}

static int failed;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); failed = 1; } } while (0)

static uint8_t *slurp(const char *path, size_t *n) { return romfs_read_path(path, n); }

/* the invariants of a model that loaded: indices in range, every string readable, the inverse matrices the inverses of the poses */
static void sane(const ModelFile *m) {
    for (int i = 0; i < model_shape_count(m); i++) {
        const ModelShape *s = model_shape(m, i);
        CHECK(s && s->name && s->material >= 0 && s->material < model_material_count(m) && s->bone >= 0 && s->bone < model_bone_count(m));
        for (int k = 0; k < s->skin_count; k++) CHECK(s->skin_bones[k] < model_bone_count(m));
        CHECK(!s->has_box || (s->lod_boxes && (s->lod_count ? s->lod_count : 1) > 0));
    }
    for (int i = 0; i < model_bone_count(m); i++) {
        const ModelBone *b = model_bone(m, i);
        CHECK(b && b->name && b->parent >= -1 && b->parent < model_bone_count(m));
    }
    for (int k = 0; k < model_palette_count(m); k++) CHECK(model_palette_bone(m, k) >= 0 && model_palette_bone(m, k) < model_bone_count(m));
    for (int i = 0; i < model_material_count(m); i++) {
        const ModelMaterial *t = model_material(m, i);
        CHECK(t && t->name && t->archive && t->shading_model && t->blend >= MODEL_OPAQUE && t->blend <= MODEL_BLENDED);
        for (int k = 0; k < t->sampler_count; k++) CHECK(strlen(t->samplers[k].name) + strlen(t->samplers[k].texture) < 70000);
        for (int k = 0; k < t->option_count; k++) CHECK(strlen(t->options[k].name) + strlen(t->options[k].value) < 70000);
        for (int k = 0; k < t->render_count; k++) CHECK(strlen(t->render[k].name) + strlen(t->render[k].value) < 70000);
    }
}

static void full(const char *project, const char *model) {
    char why[200] = "";
    ModelFile *m = model_load(project, model, why, sizeof why);
    if (!m) { printf("FAIL %s\n", why); return; }
    sane(m);
    echo = 1;
    dump(m);
    echo = 0;
    /* (the inverse of a smooth matrix times the bone's pose is the identity) */
    for (int k = 0; model_inverse_bind(m, k); k++) {
        const float *iv = model_inverse_bind(m, k), *w = model_bone(m, model_palette_bone(m, k))->world;
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 4; c++) {
                float v = iv[r * 4] * w[c] + iv[r * 4 + 1] * w[4 + c] + iv[r * 4 + 2] * w[8 + c] + (c == 3 ? iv[r * 4 + 3] : 0);
                CHECK(fabsf(v - (r == c ? 1.0f : 0.0f)) < 1e-4f);
            }
    }
    CHECK(!model_shape(m, model_shape_count(m)) && !model_shape(m, -1) && !model_bone(m, model_bone_count(m)) && !model_material(m, model_material_count(m)));
    CHECK(model_palette_bone(m, model_palette_count(m)) == -1 && !model_inverse_bind(m, model_palette_smooth(m)));
    const ModelMaterial *e = model_material(m, 0);
    if (e && e->option_count) {
        CHECK(model_material_option(e, "ns_enable_emission") && !model_material_option(e, "nope"));
        CHECK(model_material_param(e, "ns_emission_intensity") && !model_material_param(e, "p_x_other"));
        CHECK(model_material_render(e, "gsys_render_state_mode") && !model_material_render(e, "nope"));
    }
    model_free(m);
    model_free(NULL);
    CHECK(!model_name(NULL)[0] && model_shape_count(NULL) == 0 && !model_shape(NULL, 0) && !model_bounds(NULL).found);
}

/* the whole file in each of the cut files 0 ... count - 1 in dir: refused, or the same facts as the whole one */
static void cuts(const char *dir, int count, const char *whole_path, int same) {
    size_t wn;
    uint8_t *whole = slurp(whole_path, &wn);
    CHECK(whole);
    char why[200];
    ModelFile *w = model_load_bytes(whole, wn, why, sizeof why);
    CHECK(w);
    hash = 14695981039346656037ull;
    dump(w);
    const unsigned long long want = hash;
    int loaded = 0, refused = 0;
    for (int k = 0; k < count; k++) {
        char path[1024];
        snprintf(path, sizeof path, "%s/%d", dir, k);
        size_t n;
        uint8_t *d = slurp(path, &n);
        ModelFile *m = model_load_bytes(d ? d : (const uint8_t *)"", d ? n : 0, why, sizeof why);
        if (m) {
            loaded++;
            sane(m);
            hash = 14695981039346656037ull;
            dump(m);
            if (same) CHECK(hash == want);
            model_free(m);
        } else { refused++; CHECK(why[0]); }
        free(d);
    }
    printf("cut %s: %d loaded, %d refused\n", dir, loaded, refused);
    model_free(w);
    free(whole);
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    hos_romfs_dir = argv[1], mod_file = argv[2];
    if (!strcmp(argv[3], "full")) full(argv[4], argv[5]);
    else if (!strcmp(argv[3], "names")) {
        char why[200];
        CHECK(!model_load("../x", "y", why, sizeof why) && why[0]);
        CHECK(!model_load("a", "b/c", why, sizeof why) && why[0]);
        CHECK(!model_load("", "y", why, sizeof why) && !model_load("a", NULL, why, sizeof why));
        CHECK(!model_load("ProjOne", "NoSuchModel", why, sizeof why) && strstr(why, "not there"));
        CHECK(!model_load("ProjOne", "ModelBad", why, sizeof why) && why[0]);
        CHECK(!model_load("ProjOne", "ModelBig", why, sizeof why) && strstr(why, "little-endian"));
        CHECK(!model_load_bytes((const uint8_t *)"FRES", 4, why, sizeof why) && why[0]);
        CHECK(!model_load_bytes(NULL, 0, NULL, 0));
    } else if (!strcmp(argv[3], "cuts")) cuts(argv[4], atoi(argv[5]), argv[6], atoi(argv[7]));
    else if (!strcmp(argv[3], "dump")) {   /* (a file as it is: refused, or its facts) */
        char why[200];
        size_t n;
        uint8_t *d = slurp(argv[4], &n);
        ModelFile *m = model_load_bytes(d, n, why, sizeof why);
        if (m) echo = 1, dump(m), echo = 0, model_free(m);
        else printf("FAIL %s\n", why);
        free(d);
    } else if (!strcmp(argv[3], "extcuts")) {   /* (the shared table cut at every length, the model with ids loaded against each) */
        char why[200], path[1024];
        snprintf(path, sizeof path, "%s/Shader/ExternalBinaryString.bfres.zs", argv[1]);
        size_t wn;
        uint8_t *whole = slurp(argv[6], &wn);
        int loaded = 0, refused = 0;
        for (int k = 0; k < atoi(argv[5]); k++) {
            char src[1024];
            snprintf(src, sizeof src, "%s/%d", argv[4], k);
            size_t n;
            uint8_t *d = slurp(src, &n);
            FILE *f = fopen(path, "wb");
            if (d) fwrite(d, 1, n, f);
            fclose(f);
            free(d);
            model_cache_free();
            ModelFile *m = model_load_bytes(whole, wn, why, sizeof why);
            if (m) { loaded++; sane(m); model_free(m); } else { refused++; CHECK(why[0]); }
        }
        printf("cut ext: %d loaded, %d refused\n", loaded, refused);
        free(whole);
    }
    model_cache_free();
    if (!failed) puts("ok");
    return failed;
}
"""


def c_compile(cc, tmp, src, exe):
    sources = [str(HOST / "oot_model.c"), str(HOST / "oot_romfs.c"), str(HOST / "oot_heart_containers.c")]
    base = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-DHEART_CONTAINERS_NO_GAME", "-I", str(HOST), "-I", str(ZSTD), str(src)] + sources
    extra = {"creationflags": subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS} if os.name == "nt" else {}
    objs = []
    for z in ZSTD_FILES:
        o = tmp / (Path(z).stem + ".o")
        r = subprocess.run([cc, "-c", "-O1", "-w", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-I", str(ZSTD), str(ZSTD / z), "-o", str(o)], **extra)
        if r.returncode:
            raise SystemExit("zstd did not compile")
        objs.append(str(o))
    build_ = subprocess.run(base[:1] + ["-fsanitize=address", "-g"] + base[1:] + objs + ["-lm", "-o", str(exe)], capture_output=True, **extra)
    if build_.returncode:   # (no sanitizer on this compiler: the plain build)
        build_ = subprocess.run(base + objs + ["-lm", "-o", str(exe)], capture_output=True, text=True, **extra)
        if build_.returncode:
            print(build_.stderr)
            raise SystemExit("the host did not compile: see the compiler's output above")
    return extra


def check_source():
    for f in ("oot_model.h", "oot_model.c", "oot_romfs.c", "oot_romfs.h"):
        if not (HOST / f).is_file():
            raise SystemExit("host/%s is gone" % f)
    text = (HOST / "oot_model.c").read_text(encoding="utf-8")
    if "#include \"zstd.h\"" in text:
        raise SystemExit("host/oot_model.c includes zstd.h: it would need an entry in nx2/build.py's ZSTD_HOST; it uses oot_romfs.h only")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    a = p.parse_args()
    check_source()
    # (the check is only as good as its expected facts: they come from this file's own matrix code, and the file must differ from them if a
    # field is changed)
    for euler in (True, False):
        data, _ = build(ids=False, euler=euler)
        assert expected(euler) != expected(not euler)
        assert len(data) > 4000
    with tempfile.TemporaryDirectory(prefix="model-reader-") as tmp:
        base = Path(tmp).resolve()
        src, exe = base / "model_test.c", base / ("model_test.exe" if os.name == "nt" else "model_test")
        src.write_text(HARNESS, encoding="utf-8")
        extra = c_compile(a.cc, base, src, exe)
        rom = Rom(base)

        def run(*args):
            r = subprocess.run([str(exe), str(rom.dir), str(rom.mod)] + [str(x) for x in args], capture_output=True, text=True, **extra)
            print(r.stderr, end="")
            if r.returncode:
                raise SystemExit("the model reader check failed (%s)" % " ".join(str(x) for x in args))
            return r.stdout
        # every field, with the names in the file and as ids; the mod's model is the one that is read
        got = run("full", "ProjOne", "ModelOne").replace("\r\n", "\n").rstrip("\n")
        if not got.endswith("\nok"):
            raise SystemExit("the model reader's own checks failed:\n" + got)
        got = got[:-3]
        want = expected(True).replace("file ProjOne.ModelOne", "file Mod.File")   # (the mod's file has another name)
        if got != want:
            raise SystemExit("the reader's facts differ from the invented model's:\n" + "\n".join(difflib.unified_diff(want.split("\n"), got.split("\n"), "expected", "read", lineterm="")))
        # (the mod's file is in the index and the RomFS has the same name: take the mod away and the RomFS's is read, with its own name)
        (rom.mod).unlink()
        got = run("full", "ProjOne", "ModelOne").replace("\r\n", "\n").rstrip("\n")[:-3]
        if got != expected(True):
            raise SystemExit("the model from the RomFS differs from the invented one")
        got = run("full", "ProjOne", "ModelIds").replace("\r\n", "\n").rstrip("\n")[:-3]
        if got != expected(True).replace("file ProjOne.ModelOne", "file ProjOne.ModelOne"):
            raise SystemExit("the model whose names are ids differs from the invented one")
        quat = base / "quat.bin"
        quat.write_bytes(build(ids=False, euler=False)[0])
        got = run("dump", quat).replace("\r\n", "\n").rstrip("\n")[:-3]
        if got != expected(False):
            raise SystemExit("the model with quaternion rotations differs from the invented one:\n" + "\n".join(difflib.unified_diff(expected(False).split("\n"), got.split("\n"), "expected", "read", lineterm="")))
        run("names")
        # every cut of the file and every damaged word
        plain = base / "plain.bin"
        ids_path = base / "ids.bin"
        plain.write_bytes(rom.plain)
        ids_path.write_bytes(rom.ids)
        total = 0
        for label, data, path in (("plain", rom.plain, plain), ("ids", rom.ids, ids_path)):
            out = base / ("cuts_" + label)
            out.mkdir()
            n = 0
            for k in range(len(data)):
                (out / str(n)).write_bytes(data[:k])
                n += 1
            text = run("cuts", out, n, path, 1)
            loaded = int(text.split(": ")[1].split(" loaded")[0])
            refused = int(text.split("loaded, ")[1].split(" refused")[0])
            if refused < 0.9 * n or loaded + refused != n:
                raise SystemExit("%s cut at every length: %d loaded, %d refused of %d" % (label, loaded, refused, n))
            total += n
            shutil.rmtree(out)
            out.mkdir()
            n = 0
            for off in range(0, len(data) - 7, 8):
                for v in (0xFFFFFFFFFFFFFFFF, len(data), len(data) - 1, 0x7FFFFFFF):
                    mutated = bytearray(data)
                    struct.pack_into("<Q", mutated, off, v)
                    (out / str(n)).write_bytes(bytes(mutated))
                    n += 1
            text = run("cuts", out, n, path, 0)
            if int(text.split("loaded, ")[1].split(" refused")[0]) == 0:
                raise SystemExit("no damaged word was refused")
            total += n
            shutil.rmtree(out)
        # the shared table, cut at every length (the model with ids is loaded against each)
        out = base / "cuts_ext"
        out.mkdir()
        n = 0
        for k in range(len(rom.ext)):
            if k < 400 or k % 3 == 0:
                (out / str(n)).write_bytes(frame(rom.ext[:k], rom.dict_zs) if k else b"")
                n += 1
        text = run("extcuts", out, n, ids_path)
        refused = int(text.split("loaded, ")[1].split(" refused")[0])
        if refused < 0.8 * n:
            raise SystemExit("the shared table cut at every length: only %d of %d refused" % (refused, n))
        total += n
    print("PASS: a model's shapes, materials (samplers, emission entries, options, render settings), skeleton (rest poses, matrix palette, inverse "
          "matrices) and bounds are read as the invented file says, with names inline or as ids and a mod's file first; the file cut at every length, "
          "%d damaged or cut inputs in all, is refused cleanly or gives the same facts" % total)


if __name__ == "__main__":
    main()
