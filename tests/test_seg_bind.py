"""SegBind's descriptor core (gpu/vk/vk_draw.cpp; reports/2026-11-14-seg-consumer-plan.md 4.3 item 1): no game, no GPU.

tests/seg_bind_test.cpp is compiled with the source's own cuts (the segmented variant's layout helpers and ensure_layout, the zero
buffers, miss_binding, uniform_range with SegBuild, storage_binding, the descriptor counts, build_descriptors up to its texel views,
seg_sig_of) over a made-up device and an injected segmented domain (SegProbe's geometry: [D, D + 256 KiB) cut at 64, 128 and 192
KiB; span_segments::pieces gives the pieces). Every `#if defined(__APPLE__)` of the cuts is built both ways (FIXTURE_APPLE 1 and 0).

  - Apple: a single across one cut (2 infos, piece 0 at the aligned base, piece 1 at 0, ranges summing to n); SB1's 4-piece single;
    a table of 4 with P 3 (entry k's piece j at k*P + j, 3/2/1/0 pieces, every other slot {null_storage, 0, 1}); a table refused with
    no hook (a log line, no write, no VK_NULL_HANDLE); the prefix rule; bare, wide and shrink across a cut (the written head, protect,
    note and stamp per piece, no shrink try); an unbound single and a failed miss log ({null_storage, 0, 1}; VK_NULL_HANDLE with
    nullDescriptor); a uniform buffer across a cut (a gather queued per piece, the overlay as before, failures {zero_buffer, 0,
    65536}); ensure_layout's counts from Program::seg and its push range 88 + 4W; the counts kept with the pieces and the reserve.
  - The common path (no domain): every write, count, push range and uses_push equal to B2's cut (--base, a git archive of 08cccafb),
    all of it on the other systems' build, the bound part on Apple; gpu_span_pieces / gpu_span_layout / gpu_span_bind never called.
  - --modules <SegShader fixture modules>: each segmented module's array length at each binding equals ensure_layout's count.
  - --json <file>: seg-bind-layout.json, every VkDescriptorBufferInfo of the segmented cases (segment, offset, range), for the probe.

    python -I -B tests/test_seg_bind.py --headers <Vulkan-Headers/include> [--cxx clang++] [--arch x86_64] [--source <tree>]
                                        [--base <B2 tree>] [--modules <dir>] [--json <file>]
"""
import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def between(text, start, end):
    a = text.index(start)
    return text[a:text.index(end, a)]


FALLBACKS = {   # (what B2's cuts lack: the fixture still builds there, and its SegBind checks fail on behaviour)
    "struct SegBuild {": """struct SegGather { SpanRef src; SegArenaRef dst; };
struct SegBuild { std::vector<SegGather> pending; bool gathered = false, pieces = false, lost = false; uint64_t stamp = 0;
                  void reset() { pending.clear(), gathered = pieces = lost = false, stamp = 0; } };
TLS_OBJECT(seg_build, SegBuild)
""",
    "SegSig seg_sig_of(": "SegSig seg_sig_of(const NvnState&, const Program&, bool* refused) { *refused = false; return {}; }\n",
}


def fixture(tree, apple):
    vk = tree / "gpu/vk"
    draw = (vk / "vk_draw.cpp").read_text(encoding="utf-8")
    internal = (vk / "vk_internal.h").read_text(encoding="utf-8")
    shader_h = (vk / "vk_shader.h").read_text(encoding="utf-8")
    shader = (vk / "vk_shader.cpp").read_text(encoding="utf-8")
    runtime = (vk / "eden/shader_recompiler/runtime_info.h").read_text(encoding="utf-8")
    helper = "// ---- (longshot, SegBind) a segmented variant's piece arrays"
    layout_start = draw.index(helper) if helper in draw else draw.index("constexpr uint32_t kPushSize = ")
    layout = draw[layout_start:draw.index("void ensure_layout(Program& p) {")] + block(draw, "void ensure_layout(Program& p) {")
    miss = draw[draw.index("const uint32_t kMissSlice = "):draw.index("VkDescriptorBufferInfo miss_binding(uint64_t prog) {")]
    miss += block(draw, "VkDescriptorBufferInfo miss_binding(uint64_t prog) {")
    uniform = draw[draw.index("struct BankCache {"):draw.index("VkDescriptorBufferInfo uniform_range(")]
    uniform += block(draw, "VkDescriptorBufferInfo uniform_range(")
    build = between(draw, "void build_descriptors(const NvnState& s, const Program& p) {", "        auto texel_views = ") + "    }\n}\n"
    sig_start = "/// (SegBind) Whether a draw or dispatch asks for its segmented variant"
    signature = between(draw, sig_start, "/// (SegBind) A draw or dispatch whose segmented variant did not translate") if sig_start in draw else ""
    parts = {
        "@SEG_ENTRY@": block(runtime, "struct SegEntry {"),
        "@BUFFERREF@": block(internal, "struct BufferRef {"),
        "@SPANPIECE@": block(internal, "struct SpanPiece {"),
        "@SPANREF@": block(internal, "struct SpanRef {"),
        "@SPANLAYOUT@": block(internal, "struct SpanLayout {"),
        "@SEGARENAREF@": block(internal, "struct SegArenaRef {"),
        "@SEGSIG@": block(shader_h, "struct SegSig {"),
        "@SEG_SIG@": block(shader, "SegSig seg_sig(std::vector<SegSig::Entry> entries) {"),
        "@ZERO@": between(draw, "VkBuffer zero_buffer = VK_NULL_HANDLE;", "// ---- NVN state to Vulkan ----"),
        "@MISS@": miss,
        "@LAYOUT@": layout,
        "@UNIFORM@": uniform,
        "@STORAGE_BINDING@": block(draw, "struct StorageBinding {") + ";\n" + block(draw, "StorageBinding storage_binding("),
        "@COUNTS@": block(draw, "uint64_t desc_counts_pack(") + "\n" + block(draw, "void desc_counts_unpack("),
        "@DESC_WRITER@": block(draw, "struct DescWriter {") + ";\nTLS_OBJECT(dw, DescWriter)\n",
        "@TABLE_TRACK@": block(draw, "bool table_track_open("),
        "@BUILD@": build,
        "@SIGNATURE@": signature,
        "@FALLBACKS@": "".join(v for k, v in FALLBACKS.items() if k not in draw),
    }
    text = (ROOT / "tests/seg_bind_test.cpp").read_text(encoding="utf-8")
    for key, value in parts.items():
        text = text.replace(key, value.replace("#if defined(__APPLE__)", "#if FIXTURE_APPLE"))
    have = "VkBuffer null_storage = VK_NULL_HANDLE;" in draw
    # (main's #231: a recording's c1 uploads are a FlatMap keyed by the stage's address; flat_map.h comes with -include)
    flat_c1 = "FlatMap<uintptr_t, std::pair<VkBuffer, uint64_t>> c1_at;" in draw
    return "#define FIXTURE_APPLE %d\n#define HAVE_NULL_STORAGE %d\n#define HAVE_FLAT_C1 %d\n" % (
        int(apple), int(have), int(flat_c1)) + text


def build(tree, apple, out, a):
    cpp = out.with_suffix(".cpp")
    cpp.write_text(fixture(tree, apple), encoding="utf-8")
    cmd = [a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
           "-Wno-unused-parameter", "-Wno-missing-field-initializers", "-Wno-unused-but-set-variable", "-I", str(a.headers),
           "-I", str(tree / "gpu/vk"), str(cpp), "-o", str(out)]
    if a.arch:
        cmd[1:1] = ["-arch", a.arch]
    if (tree / "gpu/vk/flat_map.h").exists():
        cmd[1:1] = ["-include", str(tree / "gpu/vk/flat_map.h")]
    subprocess.run(cmd, check=True, timeout=300)
    return out


def run(exe, a, mode, env=None, stdin=None):
    cmd = ([ "arch", "-" + a.arch] if a.arch else []) + [str(exe), mode]
    e = dict(os.environ)
    e.pop("RX_VK_SSBO_WIDE", None)
    e.update(env or {})
    return subprocess.run(cmd, capture_output=True, text=True, env=e, input=stdin, timeout=60)


def spirv_bindings(path):
    """{binding: (kind, array length)} of a module: storage buffer, uniform buffer, texel buffer (uniform/storage), image"""
    w = struct.unpack("<%dI" % (path.stat().st_size // 4), path.read_bytes())
    at, binding, types, consts, vars_ = 5, {}, {}, {}, []
    while at < len(w):
        op, n = w[at] & 0xFFFF, w[at] >> 16
        o = w[at + 1:at + n]
        if op == 71 and o[1] == 33:
            binding[o[0]] = o[2]
        elif op in (19, 20, 21, 22, 25, 26, 27, 28, 29, 30, 32):
            types[o[0]] = (op, o[1:])
        elif op == 43:
            consts[o[1]] = o[2]
        elif op == 59:
            vars_.append((o[0], o[1], o[2]))
        at += n
    out = {}
    for ptr, var, cls in vars_:
        if var not in binding:
            continue
        t = types[ptr][1][1]
        length = 1
        if types[t][0] == 28:
            length, t = consts[types[t][1][1]], types[t][1][0]
        op, rest = types[t]
        if cls == 12:
            kind = "ssbo"
        elif cls == 2:
            kind = "ubo"
        elif op == 25:
            kind = ("texbuf" if rest[5] == 1 else "imgbuf") if rest[1] == 5 else ("tex" if rest[5] == 1 else "img")   # (Dim, Sampled)
        elif op == 27:
            kind = "tex"
        else:
            continue
        b = binding[var]
        old = out.get(b)
        out[b] = (kind, max(length, old[1] if old else 0))
    return out


# (tests/seg_shader_ir.cpp: each segmented module and the descriptors it binds as pieces, by kind and index)
MODULE_ENTRIES = {
    "storage": [("storage", 0, 3)], "storage-native-fadd": [("storage", 0, 3)], "storage-narrow": [("storage", 0, 3)],
    "fragment": [("storage", 0, 2)], "global": [("storage", 0, 3), ("table", 1, 2)], "global-native": [("storage", 0, 3), ("table", 1, 2)],
    "global-loop": [("storage", 0, 3), ("table", 1, 2)], "global-native-loop": [("storage", 0, 3), ("table", 1, 2)],
    "global-aligned64": [("storage", 0, 3), ("table", 1, 2)], "texel-texbuf": [("texbuf", 0, 3)], "texel-texbuf-bounds": [("texbuf", 0, 3)],
    "texel-imgbuf": [("imgbuf", 0, 2)], "texel-imgbuf-bounds": [("imgbuf", 0, 2)], "arm-e": [("storage", 0, 4)],
    "codec": [("texbuf", 0, 3), ("imgbuf", 0, 2), ("imgbuf", 1, 4)],
}


def cross_check(exe, a, modules, failures):
    done = 0
    for name, entries in MODULE_ENTRIES.items():
        plain, seg = modules / ("plain-%s.spv" % name), modules / ("seg-%s.spv" % name)
        if not plain.exists() or not seg.exists():
            failures.append("modules: %s missing" % name)
            continue
        pb, sb = spirv_bindings(plain), spirv_bindings(seg)
        order = ["ubo", "ssbo", "texbuf", "imgbuf", "tex", "img"]
        bindings = sorted(pb, key=lambda b: b)
        spec = "".join("%s %d\n" % (pb[b][0], pb[b][1]) for b in sorted(bindings, key=lambda b: (order.index(pb[b][0]), b)))
        spec += "".join("seg %s %d %d\n" % e for e in entries)
        r = run(exe, a, "layout", stdin=spec)
        counts = {int(l.split()[1]): int(l.split()[2]) for l in r.stdout.splitlines() if l.startswith("BINDING")}
        for b, (kind, length) in sb.items():
            if counts.get(b) != length:
                failures.append("modules: %s binding %d (%s): the module declares %d, ensure_layout counts %s" % (name, b, kind, length, counts.get(b)))
        done += 1
    print("cross-check: %d segmented modules, every binding's array length equal to ensure_layout's count" % done)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default="g++")
    ap.add_argument("--headers", type=Path, required=True)
    ap.add_argument("--arch", default=None)
    ap.add_argument("--source", type=Path, default=ROOT)
    ap.add_argument("--base", type=Path, default=None, help="B2's tree (git archive of 08cccafb) for the common path's comparison")
    ap.add_argument("--modules", type=Path, default=None)
    ap.add_argument("--json", type=Path, default=None)
    a = ap.parse_args()
    failures = []
    with tempfile.TemporaryDirectory(prefix="seg-bind-") as tmp:
        t = Path(tmp)
        mac = build(a.source.resolve(), True, t / "apple", a)
        other = build(a.source.resolve(), False, t / "other", a)
        cases = run(mac, a, "cases")
        wide = run(mac, a, "wide", {"RX_VK_SSBO_WIDE": "1"})
        for r in (cases, wide):
            print("\n".join(l for l in r.stdout.splitlines() if not l.startswith("JSON")))
            if r.returncode != 0 or "failures=0" not in r.stdout:
                failures.append("cases: " + (r.stdout.splitlines()[-1] if r.stdout else r.stderr[-400:]))
        dumps = {"apple": run(mac, a, "dump").stdout, "other": run(other, a, "dump").stdout}
        if "DUMP span_calls pieces=0 layout=0 bind=0" not in dumps["apple"] or "DUMP span_calls pieces=0 layout=0 bind=0" not in dumps["other"]:
            failures.append("common path: SegMem's span functions were asked with no domain")
        if a.base:
            base = {"apple": run(build(a.base.resolve(), True, t / "base-apple", a), a, "dump").stdout,
                    "other": run(build(a.base.resolve(), False, t / "base-other", a), a, "dump").stdout}
            def common(text, apple):   # (B2 has no presence words: the program reading two is SegBind's own case, checked above)
                want = ("DUMP bound", "DUMP presence0", "DUMP span_calls") if apple else ("DUMP",)
                return [line for line in text.splitlines() if line.startswith(want) and not line.startswith("DUMP presence2")]
            same_other = common(dumps["other"], False) == common(base["other"], False) and common(base["other"], False)
            same_apple = common(dumps["apple"], True) == common(base["apple"], True) and common(base["apple"], True)
            if not same_other:
                failures.append("common path, other systems: not byte-identical to B2's cut")
            if not same_apple:
                failures.append("common path, Apple: the bound writes, layouts and push ranges differ from B2's cut")
            if "DUMP presence2 push_size=96 uses_push=1" not in dumps["other"]:
                failures.append("presence words: the push range is not 88 + 4W on the program that reads two")
            print("common path: other systems %s, Apple's bound part %s B2's cut" % ("==" if same_other else "!=", "==" if same_apple else "!="))
        if a.json:
            rows = [json.loads(l[5:]) for l in cases.stdout.splitlines() if l.startswith("JSON ")]
            a.json.write_text(json.dumps({"geometry": {"domain": [0, 262144], "cuts": [65536, 131072, 196608], "salign": 16,
                                                       "null_storage_range": 1}, "cases": rows}, indent=1) + "\n", encoding="utf-8")
        if a.modules:
            cross_check(mac, a, a.modules, failures)
    if failures:
        print("\n".join("FAIL: " + f for f in failures))
        sys.exit(1)
    print("PASS: segmented storage arrays, zero-length ranges, uniform gathers, layout counts and push ranges; the common path as B2")


if __name__ == "__main__":
    main()
