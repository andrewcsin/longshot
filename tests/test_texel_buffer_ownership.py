"""Run formatted views with real binding resolution and completed import destruction.

(TexelDesc, design T5) And the texel views as texel codecs make them (gpu/vk/vk_texture.cpp texel_buffer_view with its plan,
texel_zero_view, texel_view_pieces, texel_piece_views; plans from the real gpu/vk/texel_codec.h over MoltenVK 1.4.2's format
rows, tests/moltenvk_142_formats.txt): a carrier's key apart from the native one on one backing, whole-texel ranges for all ten
carrier codecs and the three aliases, the maxTexelBufferElements x element clamp rounded down to whole texels, a typed access's
view, zero views (cached, 16 bytes, uniform and storage apart, never VK_NULL_HANDLE where the stand-ins exist, none where they
do not), release taking carrier, piece and zero views with their own backings, piece views on each segment's buffer (across a
cut, over-long on Apple alone, a stale count, an unbound piece, a seam, a written seam refused loudly). --json-out DIR writes the
GPU probe's inputs texel-views.json (TD1) and texel-pieces.json (TD2), made by this code.
"""
import argparse
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

import texel_desc_cut as cut  # noqa: E402

# (env_on, the switches' rule, before the code cut out of the sources: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(Path(__file__).resolve().parents[1] / "gpu" / "vk" / "compat" / "longshot_env.h")

RUN_ALL_ARGS = ['--cxx', '{cxx}', '--headers', '{vulkan_headers}']

ROOT = Path(__file__).resolve().parents[1]

ORIGINAL = ["healthy", "remap", "offset", "format", "range", "liveness", "late-map",
            "host-oom", "device-oom", "other-error", "registry-commit", "view-commit",
            "cached-after-failure", "independent", "retirement", "eviction", "reuse-handle",
            "storage", "alignment", "zero-limit", "clamped-range", "invalid", "unsupported", "unsupported-dummy",
            "concurrent"]
TEXEL_DESC = ["carrier-keys", "whole-texels", "carrier-clamp", "typed-view", "zero-view", "zero-off", "release-kinds", "pieces-cut",
              "pieces-stale", "pieces-span-fail", "pieces-storage", "pieces-seam", "pieces-written-seam", "pieces-long",
              "pieces-long-off-apple", "probe-views", "probe-pieces"]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--headers", type=Path, required=True)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--sanitize", action="store_true")
    p.add_argument("--arch", choices=("arm64", "x86_64"))
    p.add_argument("--json-out", type=Path)
    a = p.parse_args()
    if a.arch and sys.platform != "darwin":
        p.error("--arch is macOS-only")
    arch_flags = (["-mmacosx-version-min=14.4"] + (["-arch", a.arch] if a.arch else [])) if sys.platform == "darwin" else []
    run_prefix = ["arch", "-" + a.arch] if a.arch else []
    texture = (a.source / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    memory = (a.source / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    internal = (a.source / "gpu/vk/vk_internal.h").read_text(encoding="utf-8")
    for marker in ("VkBufferView texel_view_locked(", "bool texel_piece_views(", "VkBufferView texel_zero_view(",
                   "const texel_codec::Plan& plan) {"):
        if marker not in texture:
            raise SystemExit("FAIL: vk_texture.cpp has no %r (TexelDesc's texel views)" % marker)
    start = texture.index("using TexelViewKey =")
    end = texture.index("} // namespace", start)
    state = texture[start:end]
    # Use std::map's real allocation/commit behavior with a throwing allocator. No production branch is replaced.
    assert state.count("std::map<") == 2
    state = state.replace("std::map<", "FaultMap<")
    eviction = block(memory, "void imports_give_back()")
    eviction = eviction[:eviction.index("    // (longshot) Default by OS and vendor")] + "}\n"
    # (TexelDesc's helpers: the anonymous namespace before null_dummies_on, kApple a fixture variable the cases set)
    helpers = texture[texture.index("namespace {\n#if defined(__APPLE__)\nconstexpr bool kApple"):texture.index("bool null_dummies_on() {")]
    helpers, n = re.subn(r"#if defined\(__APPLE__\)\nconstexpr bool kApple = true;[^\n]*\n#else\nconstexpr bool kApple = false;\n#endif\n",
                         "", helpers)
    assert n == 1, "kApple's definition moved"
    actual = "\n".join([
        "namespace {", state, "} // namespace",
        block(texture, "void release_texel_buffer_views("),
        block(memory, "void destroy_import_buffer("),
        block(memory, "template<class T> void destroy_import("),
        block(memory, "BufferRef gpu_buffer("),
        block(texture, "bool texel_buffer_extent("),
        helpers,
        block(texture, "bool null_dummies_on() {"),
        block(texture, "VkBufferView texel_zero_view("),
        block(texture, "VkBufferView texel_buffer_view("),
        block(texture, "uint32_t texel_view_pieces("),
        block(texture, "bool texel_piece_views("),
        block(memory, "void reap_mirrors("),
        eviction,
    ])
    # Rollback, an import with no memory type for its pointer, prefetch drops, a trim's rollback (mirrors_trim) and both
    # published-import reapers must share the same owner-release point.
    assert memory.count("vkDestroyBuffer(") == 1
    assert memory.count("destroy_import_buffer(") == 7
    for marker in ("void bg_drain(", "bool mirrors_trim(", "void imports_give_back(", "void reap_mirrors("):
        body = block(memory, marker)
        assert "destroy_import(" in body and "vkFreeMemory(" not in body, marker
    # These original factory consumers exercise the non-Apple owner; Apple sharing has its own compiled lifetime test.
    actual = actual.replace("#if defined(__APPLE__)", "#if 0")
    span_types = "\n".join(block(internal, m) + ";" for m in ("struct SpanPiece {", "struct SpanRef {", "struct SpanLayout {"))
    fixture = (ROOT / "tests/texel_buffer_ownership_test.cpp").read_text(encoding="utf-8")
    dead = block(memory, "struct DeadImport {").replace("#if defined(__APPLE__)", "#if 0")
    fixture = fixture.replace("/* DEAD IMPORT */", dead + ";")
    fixture = fixture.replace("/* SPAN TYPES */", span_types)
    fixture = fixture.replace("/* FEATURES */", cut.features_cpp("arm64"))
    fixture = fixture.replace("/* ACTUAL */", actual)
    cases = ORIGINAL + TEXEL_DESC
    found = {"texel-views": [], "texel-pieces-domain": [], "texel-pieces-view": []}
    with tempfile.TemporaryDirectory(prefix="texel-buffer-ownership-") as temp:
        inc = cut.write_headers(a.source, temp)
        cpp, exe = Path(temp) / "fixture.cpp", Path(temp) / "fixture.exe"
        cpp.write_text(fixture, encoding="utf-8")
        command = [a.cxx, "-std=c++20", "-include", ENV_ON_H, "-O1", "-Wall", "-Wextra", "-Werror",
                   "-Wno-missing-field-initializers", "-Wno-unused-function", "-Wno-unused-variable", "-pthread", "-I" + str(a.headers),
                   *inc, *arch_flags,
                   *(["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie"] if a.sanitize else []),
                   str(cpp), "-o", str(exe)]
        print("COMPILE:", " ".join(command), flush=True)
        subprocess.run(command, check=True)
        for case in cases:
            command = run_prefix + [str(exe), case]
            print("RUN:", " ".join(command), flush=True)
            r = subprocess.run(command, timeout=60, capture_output=True, text=True)
            sys.stderr.write(r.stderr)
            if r.returncode:
                raise SystemExit("FAIL: case %s exited %d" % (case, r.returncode))
            for line in r.stdout.splitlines():
                if line.startswith("JSON "):
                    tag, _, body = line[5:].partition(" ")
                    found[tag].append(json.loads(body))
    if len(found["texel-views"]) != 2 or len(found["texel-pieces-view"]) != 3 or len(found["texel-pieces-domain"]) != 1:
        raise SystemExit("FAIL: the probe cases printed %s" % {k: len(v) for k, v in found.items()})
    if a.json_out:
        r = cut.rows("arm64")
        names = {f["value"]: k for k, f in r["formats"].items()}
        a.json_out.mkdir(parents=True, exist_ok=True)
        limits = {"minTexelBufferOffsetAlignment": 16, "maxTexelBufferElements": 67108864}
        views = []
        for v in found["texel-views"]:
            v["native_name"], v["view_format_name"] = names[v["native_format"]], names[v["view_format"]]
            views.append(v)
        (a.json_out / "texel-views.json").write_text(json.dumps({"limits": limits, "views": views}, indent=1, sort_keys=True) + "\n",
                                                     encoding="utf-8")
        d = found["texel-pieces-domain"][0]
        bounds = [d["lo"], *d["cuts"], d["hi"]]
        segments = [{"index": i, "lo": bounds[i], "hi": bounds[i + 1]} for i in range(len(bounds) - 1)]
        (a.json_out / "texel-pieces.json").write_text(
            json.dumps({"limits": limits, "domain": d, "segments": segments, "views": found["texel-pieces-view"]}, indent=1,
                       sort_keys=True) + "\n", encoding="utf-8")
        print("wrote", a.json_out / "texel-views.json", "and", a.json_out / "texel-pieces.json")
    print(f"{len(cases)} binding/view/retirement cases passed ({len(TEXEL_DESC)} of them TexelDesc's texel view cases)")


if __name__ == "__main__":
    main()
