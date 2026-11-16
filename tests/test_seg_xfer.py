"""Execute SegXfer's consumers of a range across a segment's cut on a recording model (no game, no GPU).

SegMem (vk_memory.cpp) imports a connected guest span past one device allocation as segments; a range across a cut is never one
memory, so gpu_buffer_bind / gpu_buffer return it empty and the consumer binds it piece by piece (gpu_span_bind / gpu_span,
docs/segmented-binding.md). tests/seg_xfer_test.cpp runs, cut out of the source with SegMem's interface and SegBind's arena
modelled as their contracts say (vk_internal.h), every SegXfer consumer except copy_b2t (tests/test_vulkan_copy_span.py runs that):
- vk_replay.cpp gpu_write (the stream's writes), NOP_COPY_B2B and NOP_CLEAR_BUF;
- vk_texture.cpp upload_unswizzle_gpu (the GPU unswizzle's source, through gpu_span);
- vk_temporal.cpp actor_motion (the temporal actor's bones, origin, vertices and indices);
- vk_draw.cpp's side readers: the frame dump's mesh arguments (end_pass), StatsQuery's copy_watch, gpu_dump and copy_args, the
  mesh-indirect convert and the mesh fallback's indirect input (fallback_record).
Every command is logged and run on host bytes, so the checks are on the bytes moved: updates of at most 64 KiB, stopping at each
cut, unaligned writes copied from the recording's stream, the B2B [60K, 70K) -> [186K, 196K) as exactly 3 regions (same-buffer overlap
as today), fills per piece with unaligned ends copied, the unswizzle's gather in the upload command buffer before its dispatches at the storage alignment with the descriptors
on the arena, the actor's vertices and indices drawn from the arena's addresses with the bones copied per piece, each diagnostic
copy per piece, the fallback's 8-byte gather and its address, and every refusal (no arena room) loud.

The common path: with no domain (gpu_span_any() false) the recorded commands must be byte for byte the base's (B2,
08cccafb262b73a7a9d5c8043ef33a13c74d45ef), except the two replay-write cases, which now assert main's ordered-write contract
(a8a30c223815d5a7cb1203546b7f2ebd66d1e211). COMMON_SHA256 below covers those cases' logs; --base compares directly against
a base tree instead. No span or arena call may happen on the common path.

    python -I -B tests/test_seg_xfer.py --headers <Vulkan-Headers/include> [--source <tree>] [--arch arm64 --arch x86_64]
        [--base <tree>] [--json-out <seg-xfer.json>]
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]

# Each common case's log; the unchanged consumers keep their recorded B2 digests. The two replay-write cases below spell
# out the expected commands from main's ordered-write contract (not a capture from an untested merged candidate).
COMMON_SHA256 = {
    "actor.common": "93cff1de835239ba709a2ca96fb0da6344bd5bbe697fc5e09442794af8c6a5e1",
    "draw.dump.common": "574b9b95b1bcef52f25d4561139baaeb055f673694ad505b167b69dd336ca716",
    # (MeshCountDraws: the records' header reset by one 64-byte update, the census row's address in it, not four fills; recorded
    # from that commit's tree with --print-common. The span cases' gathers and refusals are unchanged)
    "draw.fallback.common": "764d83bb58c8203764993ace6d8175b0d87bbee6f6e2b3ad81836e84052e1c25",
    "draw.mesh_convert.common": "04a31945db5e22919affd51f3c6f9931df7b740f4b0afc472a78d5579dbf45a7",
    "draw.stats.common": "c60b59c5836ce0463cf9c0896acaddbf64a4c5dd0e20dae51addcbcb935f7146",
    "replay.b2b.common": "4c6bda369e0a16901a5a5b99e5380a5f34cb7100886460a7d8b4ac9a49afecc7",
    "replay.clear.common": hashlib.sha256("\n".join((
        "admit 0x2000000400 +0x1000 written", "end_pass", "span 'clear buffer (with its barriers)'", "full_barrier",
        "bind 0x2000000400 +0x1000 written", "fill 0x50+0x1400 0x1000 = 0x11223344",
        "stamp 0x42000000400 +0x1000", "full_barrier",
        "admit 0x100001e000 +0x4000 written", "end_pass", "span 'clear buffer (with its barriers)'", "full_barrier",
        "bind 0x100001e000 +0x4000 written",
        "cpu write 0x100001e000 +0x1000", "cpu write 0x100001f000 +0x1000",
        "cpu write 0x1000020000 +0x1000", "cpu write 0x1000021000 +0x1000", "full_barrier",
    )).encode()).hexdigest(),
    "replay.gpu_write.common": hashlib.sha256("\n".join((
        "bind 0x2000000100 +0x10000 written", "full_barrier", "update 0x50+0x1100 0x10000",
        "bind 0x2000010100 +0x9000 written", "full_barrier", "update 0x50+0x11100 0x9000",
        "bind 0x2000040000 +0x6 written", "full_barrier", "copy 0x901 -> 0x50, 1 regions", "  0 -> 0x41000 0x6",
        "bind 0x100000ffe0 +0x40 written", "cpu write 0x100000ffe0 +0x40",
    )).encode()).hexdigest(),
    "unswizzle.common": "8eed140150cc9f2816d6bd88bd114c2b6059e323235239ef57bf72915bb8b11c",
}


def block(text, marker):
    start = text.index(marker)
    at = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[at] == "{") - (text[at] == "}")
        at += 1
    return text[start:at]


def optional(text, marker, tail=""):
    return block(text, marker) + tail if marker in text else ""


def fixture(source):
    vk = source / "gpu/vk"
    internal = (vk / "vk_internal.h").read_text(encoding="utf-8")
    replay = (vk / "vk_replay.cpp").read_text(encoding="utf-8")
    memory = (vk / "vk_memory.cpp").read_text(encoding="utf-8")
    texture = (vk / "vk_texture.cpp").read_text(encoding="utf-8")
    temporal = (vk / "vk_temporal.cpp").read_text(encoding="utf-8")
    draw = (vk / "vk_draw.cpp").read_text(encoding="utf-8")
    types = "\n".join([block(internal, "struct BufferRef {") + ";", block(internal, "enum class DemandClass") + ";",
                       block(internal, "struct BufferDemand {") + ";", block(internal, "struct SpanPiece {") + ";",
                       block(internal, "struct SpanRef {") + ";", block(internal, "struct SegArenaRef {") + ";"])
    piece_writes = "uint64_t gpu_pool_piece(" in memory
    segment_pieces = piece_writes and "struct SegDomain {" in memory
    types += "\n#define REPLAY_PIECE_WRITES " + str(int(piece_writes))
    types += "\n#define REPLAY_SEGMENT_PIECES " + str(int(segment_pieces)) + "\n"
    pool_code = ""
    if piece_writes:
        pool_code = (block(memory, "struct GuestPool {") + ";\n" +
                     "std::vector<GuestPool> guest_pools{{kDom, kDom + kDomSize}, {kPool, kPool + kPoolSize}};\n" +
                     "std::mutex pools_mu;\n")
        if segment_pieces:
            pool_code += (block(memory, "struct SegDomain {") + ";\nstd::vector<SegDomain> seg_domains;\n" +
                          block(memory, "const SegDomain* seg_domain_of(") + "\n")
        # This model exercises the Apple segment contract on every test host; no Darwin OS code is in the excerpt.
        pool_code += block(memory, "uint64_t gpu_pool_piece(").replace("#if defined(__APPLE__)", "#if REPLAY_SEGMENT_PIECES") + "\n"
    helpers = pool_code + "\n".join(optional(replay, m) for m in (
        "bool gpu_write_pieces(", "void copy_pieces(", "void fill_pieces(",
        "BufferRef gpu_piece_bind(", "bool gpu_put(", "bool gpu_fill("))
    cases = block(replay, "        case NOP_COPY_B2B: {") + "\n" + block(replay, "        case NOP_CLEAR_BUF: {")
    tex = "\n".join([block(texture, "struct UnswizzlePush {") + ";", optional(texture, "void seg_xfer_refused("),
                     block(texture, "bool upload_unswizzle_gpu(")])
    pose = re.search(r"^constexpr uint64_t kPoseBytes = .*$", temporal, re.M)
    if pose is None:
        raise SystemExit("vk_temporal.cpp: no kPoseBytes")
    tmp = "\n".join([block(temporal, "uint64_t device_address(const BufferRef& r) {"), pose.group(0),
                     block(temporal, "struct ActorReads {") + ";", block(temporal, "ActorReads actor_reads("),
                     optional(temporal, "bool pose_read_at_draw("),   # (main's #59, shared with the resolver: P19's rework)
                     optional(temporal, "void seg_xfer_refused("), optional(temporal, "void pose_pieces("),
                     optional(temporal, "uint64_t actor_gather("), block(temporal, "int actor_motion(")])
    draw_helpers = "\n".join(optional(draw, m) for m in ("bool copy_span_into(", "void dump_pieces(", "void seg_xfer_refused("))
    dump = block(draw, "    if (dump_on() && !dump_mesh_indirect().empty()) {")
    readers = "\n".join(block(draw, m) for m in ("void StatsQuery::copy_watch(", "void StatsQuery::gpu_dump(",
                                                  "void StatsQuery::copy_args(", "bool mesh_args_rewrite_on() {",
                                                  "uint64_t mesh_convert_bytes(", "bool mesh_indirect_convert(",
                                                  "bool fallback_record("))
    text = (ROOT / "tests/seg_xfer_test.cpp").read_text(encoding="utf-8")
    for marker, value in (("/* INTERNAL_TYPES */", types), ("/* CUT_REPLAY_HELPERS */", helpers),
                          ("/* CUT_GPU_WRITE */", block(replay, "void gpu_write(VkCommandBuffer cmd,")),
                          ("/* CUT_REPLAY_CASES */", cases), ("/* CUT_TEXTURE */", tex), ("/* CUT_TEMPORAL */", tmp),
                          ("/* CUT_DRAW_HELPERS */", draw_helpers), ("/* CUT_END_PASS_DUMP */", dump), ("/* CUT_DRAW */", readers)):
        if marker not in text:
            raise SystemExit("seg_xfer_test.cpp: no " + marker)
        text = text.replace(marker, value)
    return text


def run(source, headers, cxx, arch, temp, label):
    cpp = Path(temp) / (label + ".cpp")
    exe = Path(temp) / (label + "-" + (arch or "native"))
    cpp.write_text(fixture(source), encoding="utf-8")
    command = [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
               "-Wno-unused-parameter", "-Wno-missing-field-initializers", "-Wno-unused-but-set-variable", "-pthread",
               "-I" + str(headers), "-I" + str(source / "gpu/vk"), str(cpp), "-o", str(exe)]
    if sys.platform == "darwin":
        command += ["-mmacosx-version-min=14.4"] + (["-arch", arch] if arch else [])
    print("COMPILE:", " ".join(command), flush=True)
    subprocess.run(command, check=True)
    r = subprocess.run((["arch", "-" + arch] if arch else []) + [str(exe)], text=True, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, timeout=120)
    return r.returncode, r.stdout


def common_digests(out):
    logs = {}
    for line in out.splitlines():
        m = re.match(r"COMMON (\S+) \| (.*)$", line)
        if m:
            logs.setdefault(m.group(1), []).append(m.group(2))
    return {k: hashlib.sha256("\n".join(v).encode()).hexdigest() for k, v in logs.items()}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--headers", type=Path, required=True)
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--arch", action="append", choices=("arm64", "x86_64"))
    p.add_argument("--base", type=Path, help="compare the common cases' commands with this tree's (else COMMON_SHA256)")
    p.add_argument("--json-out", type=Path, help="write the span cases' regions (the GPU probe's input) here")
    p.add_argument("--print-common", action="store_true", help="print the common cases' digests (to record COMMON_SHA256)")
    a = p.parse_args()
    if a.arch and sys.platform != "darwin":
        p.error("--arch is macOS-only")
    failed = []
    items = None
    with tempfile.TemporaryDirectory(prefix="seg-xfer-") as temp:
        for arch in a.arch or [None]:
            name = arch or "native"
            code, out = run(a.source, a.headers, a.cxx, arch, temp, "source")
            print(out, end="", flush=True)
            got = common_digests(out)
            if a.print_common:
                for k in sorted(got):
                    print("COMMON_SHA256 %r: %r," % (k, got[k]), flush=True)
            if a.base:
                _, base_out = run(a.base, a.headers, a.cxx, arch, temp, "base")
                want = common_digests(base_out)
            else:
                want = COMMON_SHA256
            if not want:
                failed.append(name + ": no common digests to compare with")
            for k in sorted(set(want) | set(got)):
                if want.get(k) != got.get(k):
                    failed.append("%s: %s's commands are not the base's (%s, base %s)" % (name, k, got.get(k), want.get(k)))
                else:
                    print("COMMON_MATCH %s %s %s" % (name, k, got[k]), flush=True)
            if code:
                failed.append("%s: the fixture failed (exit %d)" % (name, code))
            if items is None:
                items = [json.loads(line[5:]) for line in out.splitlines() if line.startswith("XFER ")]
    if a.json_out and items is not None:
        with a.json_out.open("x", encoding="utf-8") as f:
            json.dump({"geometry": {"domain": 262144, "segment": 65536, "cuts": [65536, 131072, 196608]}, "items": items}, f, indent=2)
            f.write("\n")
        print("JSON:", a.json_out, flush=True)
    if failed:
        print("\n".join("FAIL: " + f for f in failed), flush=True)
        sys.exit(1)
    print("PASS: SegXfer's consumers across a segment's cut, per piece and through the arena, and the common path the base's, on",
          ", ".join(a.arch or ["native"]), flush=True)


if __name__ == "__main__":
    main()
