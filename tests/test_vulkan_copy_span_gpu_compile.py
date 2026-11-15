"""Compile the opt-in Vulkan hardware fixture without loading Vulkan or executing GPU work.

The fixture (tests/vulkan_copy_span_gpu.cpp) takes buffer_side and its helpers cut out of gpu/vk/vk_xfer.cpp, with SegMem's
interface as buffer_side sees it (vk_internal.h's SpanPiece and SpanRef, no domain: test_vulkan_copy_span.span_stubs), so the
production layout compiles as the renderer has it, with or without SegXfer's pieces. --arch compiles each macOS architecture.
"""
import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]


def copy_span():
    spec = importlib.util.spec_from_file_location("copy_span_layout", ROOT / "tests/test_vulkan_copy_span.py")
    if spec is None or spec.loader is None:
        raise ImportError("tests/test_vulkan_copy_span.py")
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="clang++")
    parser.add_argument("--headers", type=Path)
    parser.add_argument("--source", type=Path, default=ROOT, help="the tree (or its gpu/vk/vk_xfer.cpp) the code is cut from")
    parser.add_argument("--arch", action="append", choices=("arm64", "x86_64"))
    args = parser.parse_args()
    if args.arch and sys.platform != "darwin":
        parser.error("--arch is macOS-only")
    compiler = shutil.which(args.cxx) or (args.cxx if Path(args.cxx).is_file() else None)
    if not compiler:
        print(f"SKIP: C++ compiler unavailable: {args.cxx}")
        return 0
    if not args.headers or not (args.headers / "vulkan/vulkan_core.h").is_file():
        print("SKIP: Vulkan headers unavailable")
        return 0
    layout = copy_span()
    tree = layout.tree_of(args.source)
    source = (tree / "gpu/vk/vk_xfer.cpp").read_text(encoding="utf-8")
    fixture = (ROOT / "tests/vulkan_copy_span_gpu.cpp").read_text(encoding="utf-8").replace(
        "// PRODUCTION_COPY_LAYOUT", layout.span_stubs(tree) + layout.layout_cut(source)
    )
    with tempfile.TemporaryDirectory(prefix="longshot-copy-span-gpu-compile-") as directory:
        cpp = Path(directory) / "fixture.cpp"
        cpp.write_text(fixture, encoding="utf-8")
        for arch in args.arch or [None]:
            exe = Path(directory) / ("fixture-" + (arch or "native") + ".exe")
            flags = ["-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers"]
            if os.name == "nt" and "mingw" in compiler.lower():
                flags.append("-static")
            if sys.platform == "darwin" and arch:
                flags += ["-arch", arch]
            libraries = ["-ldl"] if os.name != "nt" else []
            subprocess.run([compiler, *flags, "-I" + str(args.headers), str(cpp), "-o", str(exe), *libraries],
                           check=True, timeout=120)
    print("PASS: Vulkan hardware fixture compiled; no Vulkan loader or GPU work executed")


if __name__ == "__main__":
    main()
