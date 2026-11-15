"""Run the production buffer/image copy layout against synthetic mapped pool spans, and copy_b2t across a segment's cut.

The layout part cuts buffer_side and its helpers out of gpu/vk/vk_xfer.cpp and checks the rows and the span it binds. The
segmented part (SegXfer, docs/segmented-binding.md) runs copy_b2t itself in tests/copy_b2t_span_test.cpp, on a model of SegMem's
segments and SegBind's arena (vk_internal.h): a buffer side across a segment's cut is gathered into the arena (a B2T's source; a
T2B's current bytes, so its row padding keeps them), the image copied from or to the arena with bufferOffset re-based there (a
multiple of the texel block, 12-byte texels included), and a T2B's every byte scattered back, then stamped and noted over the span;
no room in the arena is refused loudly, never skipped silently. With no domain the recorded commands are the base's
(COMMON_SHA256: B2, 08cccafb262b73a7a9d5c8043ef33a13c74d45ef, or --base <tree>); against the base the segmented cases fail.

    python -I -B tests/test_vulkan_copy_span.py --headers <Vulkan-Headers/include> [--source <file or tree>] [--arch ...]
        [--base <tree>] [--json-out <seg-b2t.json>]
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
ENV_ON_H = ROOT / "gpu/vk/compat/longshot_env.h"   # (env_on, the switches' rule, before the code cut out of the sources)

# (the copy_b2t fixture's common case, as B2's copy_b2t records it: sha256 of its lines joined by newlines; recorded from
# `--source <git archive of 08cccafb> --print-common`, the same on arm64 and x86_64)
COMMON_SHA256 = {
    "b2t.common": "578dba825d1e0bd28ae8e5a381c5912f43ce419f26565a8dff42e4bc66681ca9",
}


def block(source, marker):
    start = source.index(marker)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def tree_of(source):
    """--source is vk_xfer.cpp itself (older callers) or a tree"""
    return source.parents[2] if source.is_file() else source


def span_stubs(tree, model=False):
    """SegMem's interface as buffer_side sees it: vk_internal.h's SpanPiece and SpanRef, and (model False) no domain: gpu_span_any
    false, so gpu_span_bind is never reached. Empty for a tree without them"""
    internal = (tree / "gpu/vk/vk_internal.h").read_text(encoding="utf-8")
    if "struct SpanRef {" not in internal:
        return ""
    text = ("#include <optional>\n#include <vector>\n" + block(internal, "struct SpanPiece {") + ";\n" +
            block(internal, "struct SpanRef {") + ";\n")
    if not model:
        text += ("bool gpu_span_any() { return false; }\n"
                 "SpanRef gpu_span_bind(uint64_t, uint64_t, bool) { std::abort(); }\n")
    return text


def layout_cut(source):
    # (buffer_side's rows and size, split out for copy_b2t's admission (vk_internal.h memory_admit): the same code, bound after)
    extent = ("bool buffer_extent(",) if "bool buffer_extent(" in source else ()
    return block(source, "struct Sub {") + ";\n" + "\n".join(
        block(source, marker) for marker in ("VkImageSubresourceLayers layers(", "VkOffset3D offset(",
                                             "VkExtent3D extent(", *extent, "bool buffer_side("))


def compile_run(cxx, headers, cpp_text, label, temp, arch, flags=(), libraries=(), args=(), timeout=10, include_dirs=()):
    cpp, exe = Path(temp) / (label + ".cpp"), Path(temp) / (label + "-" + (arch or "native") + ".exe")
    cpp.write_text(cpp_text, encoding="utf-8")
    command = [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", *flags, "-I" + str(headers),
               *("-I" + str(d) for d in include_dirs), str(cpp), "-o", str(exe), *libraries]
    if sys.platform == "darwin" and arch:
        command += ["-arch", arch]
    subprocess.run(command, check=True)
    return subprocess.run((["arch", "-" + arch] if arch else []) + [str(exe), *args], text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, timeout=timeout)


def segmented(cxx, headers, tree, temp, arch, label="b2t"):
    xfer = (tree / "gpu/vk/vk_xfer.cpp").read_text(encoding="utf-8")
    internal = (tree / "gpu/vk/vk_internal.h").read_text(encoding="utf-8")
    types = "\n".join([block(internal, "struct BufferRef {") + ";", block(internal, "enum class DemandClass") + ";",
                       block(internal, "struct BufferDemand {") + ";", span_stubs(tree, model=True),
                       block(internal, "struct SegArenaRef {") + ";"])
    refused = block(xfer, "void seg_xfer_refused(") if "void seg_xfer_refused(" in xfer else ""
    text = (ROOT / "tests/copy_b2t_span_test.cpp").read_text(encoding="utf-8")
    text = (text.replace("/* INTERNAL_TYPES */", types).replace("/* PRODUCTION_LAYOUT */", layout_cut(xfer) + "\n" + refused)
            .replace("/* PRODUCTION_COPY */", block(xfer, "void copy_b2t(")))
    r = compile_run(cxx, headers, text, label, temp, arch, flags=["-include", str(ENV_ON_H), "-Wno-unused-parameter",
                                                                    "-Wno-unused-function", "-Wno-missing-field-initializers"],
                    timeout=60, include_dirs=[tree / "gpu/vk"])
    return r.returncode, r.stdout


def common_digests(out):
    logs = {}
    for line in out.splitlines():
        m = re.match(r"COMMON (\S+) \| (.*)$", line)
        if m:
            logs.setdefault(m.group(1), []).append(m.group(2))
    return {k: hashlib.sha256("\n".join(v).encode()).hexdigest() for k, v in logs.items()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--source", type=Path, default=ROOT, help="the tree (or its gpu/vk/vk_xfer.cpp) the code is cut from")
    parser.add_argument("--arch", action="append", choices=("arm64", "x86_64"))
    parser.add_argument("--base", type=Path, help="compare copy_b2t's common commands with this tree's (else COMMON_SHA256)")
    parser.add_argument("--json-out", type=Path, help="write the B2T/T2B layouts across a cut (the GPU probe's input) here")
    parser.add_argument("--print-common", action="store_true")
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--gpu", action="store_true", help="opt-in bounded Vulkan upload/readback on a compatible physical device")
    parser.add_argument("--gpu-device", help="case-insensitive device-name substring for the --gpu probe")
    args = parser.parse_args()
    if args.arch and sys.platform != "darwin":
        parser.error("--arch is macOS-only")
    args.gpu = args.gpu or bool(args.gpu_device)
    tree = tree_of(args.source)
    source = (tree / "gpu/vk/vk_xfer.cpp").read_text(encoding="utf-8")
    fixture = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"FAIL:%d %s\n",__LINE__,#x); std::exit(1); } } while (0)
struct Texture {};
struct NvnState { int64_t copy_stride = 0; };
struct BufferRef { VkBuffer buffer{}; uint64_t offset=0, size=0; explicit operator bool() const { return buffer != VK_NULL_HANDLE; } };
uint64_t pool_size, requested;
unsigned binds;
bool expect_written;
void warn(int, const char*) {}
BufferRef gpu_buffer_bind(uint64_t addr, uint64_t size, bool written) {
    ++binds; requested=size;
    CHECK(written == expect_written);
    return addr && size <= pool_size ? BufferRef{(VkBuffer)1, 0, size} : BufferRef{};
}
''' + span_stubs(tree) + layout_cut(source) + r'''
void run(uint32_t w, uint32_t h, uint32_t depth, uint32_t layers_n, int bw, int bh,
         uint32_t bpb, int64_t stride, uint64_t available, uint64_t expected, bool valid) {
    Sub s; s.w=w; s.h=h; s.d=depth; s.layers=layers_n; s.bw=bw; s.bh=bh; s.bpb=bpb;
    s.aspect=VK_IMAGE_ASPECT_COLOR_BIT; s.level=2; s.layer=3; s.x=4; s.y=8;
    for (bool written : {false,true}) {
        NvnState state{stride}; BufferRef span; VkBufferImageCopy copy{}; uint64_t size=0;
        pool_size=available; requested=0; binds=0; expect_written=written;
        const bool ok=buffer_side(state,s,0x1000,size,copy,span,written);
        if(ok!=valid) std::fprintf(stderr,"copy %ux%u: requested %llu bytes, pool has %llu, expected span %llu\n",
            w,h,(unsigned long long)requested,(unsigned long long)available,(unsigned long long)expected);
        CHECK(ok == valid);
        if (!valid) continue;
        CHECK(binds==1 && requested==expected && size==expected);
        CHECK(copy.bufferOffset==0 && copy.bufferRowLength==(stride ? stride/bpb*bw : ((w+bw-1)/bw)*bw));
        CHECK(copy.bufferImageHeight==((h+bh-1)/bh)*bh);
        CHECK(copy.imageSubresource.mipLevel==2 && copy.imageSubresource.baseArrayLayer==3 && copy.imageSubresource.layerCount==layers_n);
        CHECK(copy.imageOffset.x==4 && copy.imageOffset.y==8 && copy.imageExtent.width==w && copy.imageExtent.height==h && copy.imageExtent.depth==depth);
    }
}
int main() {
    run(2,2,1,1,1,1,4,16,24,24,true); // no padding is accessed after the final row
    run(2,1,1,1,1,1,4,16,8,8,true);
    run(2,2,1,3,1,1,4,16,88,88,true); // intermediate layers retain their padding
    run(2,2,3,1,1,1,4,16,88,88,true);
    run(5,5,1,1,4,4,16,48,80,80,true); // partial BC edge blocks
    run(2,2,1,1,1,1,4,0,16,16,true);
    run(2,2,1,1,1,1,4,16,23,24,false); // genuinely truncated pool
    run(2,2,1,1,1,1,4,7,32,0,false); // row too short/misaligned
    std::puts("PASS: 8 copy layouts, upload/readback, exact spans and truncated pools");
}
'''
    if args.gpu:
        fixture = (ROOT / "tests/vulkan_copy_span_gpu.cpp").read_text(encoding="utf-8").replace(
            "// PRODUCTION_COPY_LAYOUT", span_stubs(tree) + layout_cut(source))
    failed, items = [], None
    with tempfile.TemporaryDirectory(prefix="longshot-copy-span-") as directory:
        flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] if args.sanitize else []
        if args.gpu:
            flags += ["-Wno-missing-field-initializers"]
            flags += ["-static"] if os.name == "nt" and "mingw" in args.cxx.lower() else []
        libraries = ["-ldl"] if args.gpu and os.name != "nt" else []
        command = ["--device", args.gpu_device] if args.gpu_device else []
        for arch in args.arch or [None]:
            name = arch or "native"
            r = compile_run(args.cxx, args.headers, fixture, "layout", directory, arch, flags=flags, libraries=libraries,
                            args=command, timeout=20 if args.gpu else 10)
            print(r.stdout, end="", flush=True)
            if r.returncode:
                failed.append(name + ": the copy layout fixture failed")
            if args.gpu:
                continue
            # (copy_b2t across a segment's cut: only for a tree with SegMem's interface)
            if "struct SpanRef {" not in (tree / "gpu/vk/vk_internal.h").read_text(encoding="utf-8"):
                print("SKIP: copy_b2t across a cut: the source has no SegMem interface", flush=True)
                continue
            code, out = segmented(args.cxx, args.headers, tree, directory, arch)
            print(out, end="", flush=True)
            if code:
                failed.append("%s: copy_b2t across a segment's cut failed (exit %d)" % (name, code))
            got = common_digests(out)
            if args.print_common:
                for k in sorted(got):
                    print("COMMON_SHA256 %r: %r," % (k, got[k]), flush=True)
            want = common_digests(segmented(args.cxx, args.headers, args.base, directory, arch, "base")[1]) if args.base else COMMON_SHA256
            for k in sorted(set(want) | set(got)):
                if want.get(k) != got.get(k):
                    failed.append("%s: %s's commands are not the base's (%s, base %s)" % (name, k, got.get(k), want.get(k)))
                else:
                    print("COMMON_MATCH %s %s %s" % (name, k, got[k]), flush=True)
            if items is None:
                items = [json.loads(line[4:]) for line in out.splitlines() if line.startswith("B2T ")]
    if args.json_out and items is not None:
        with args.json_out.open("x", encoding="utf-8") as f:
            json.dump({"geometry": {"domain": 262144, "segment": 65536, "cuts": [65536, 131072, 196608]}, "items": items}, f, indent=2)
            f.write("\n")
        print("JSON:", args.json_out, flush=True)
    if failed:
        print("\n".join("FAIL: " + f for f in failed), flush=True)
        sys.exit(1)
    if not args.gpu:
        print("PASS: copy layouts, and copy_b2t across a segment's cut through the arena, on", ", ".join(args.arch or ["native"]),
              flush=True)


if __name__ == "__main__":
    main()
