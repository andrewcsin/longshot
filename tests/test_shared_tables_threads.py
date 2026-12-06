"""gpu/vk/vk_draw.cpp's smaller shared tables, used by the threads that draw (M1 Task 3f), each under a lock of its own.

tests/shared_tables_threads_test.cpp, with the real code cut from vk_draw.cpp, one case a process:
- clear_failures_threads: 4 threads x 10,000 masked clears (clear_pipeline) over 64 keys, an eighth of them refused by the
  driver: clear_pipes, clear_failures and clear_layout under clear_mu. One pipeline a key, the same on every thread, a
  pipeline two threads made at once destroyed once and never the kept one, one pipeline layout, no shader module left;
- mask_old_threads: 4 threads x 10,000 retirements and reaps of the history blend's images (mask_retire, mask_reap) under
  mask_old_mu: each retired image and view destroyed once, none lost.
The other tables of the audit's list are under their locks already (the sim-turf lists, the history blend, the driver-fault
quarantine, the preparation's journal, draw's RX_VK_SKIP_CODE memo); vk_shader.cpp's read_live_code::recent is reached only
under shader_mu; vk_programs.cpp's pipeline_source() is a stateless magic static.

python -I -B tests/test_shared_tables_threads.py --headers <Vulkan headers> [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
RUN_ALL_ALONE = True   # (it races threads)

ROOT = Path(__file__).resolve().parents[1]
CASES = ("clear_failures_threads", "mask_old_threads")


def vulkan_headers():
    """The folder holding vulkan/vulkan.h under LONGSHOT_VULKAN_HEADERS or LONGSHOT_HEADERS (the tools' headers), or None"""
    for var in ("LONGSHOT_VULKAN_HEADERS", "LONGSHOT_HEADERS"):
        base = os.environ.get(var)
        if base and Path(base).is_dir():
            for h in sorted(Path(base).rglob("vulkan.h")):
                if h.parent.name == "vulkan":
                    return h.parent.parent
    return None


def fixture():
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    clears = (block(draw, "std::vector<uint32_t> spirv_location(") + "\n" +
              between(draw, "std::unordered_map<uint64_t, VkPipeline> clear_pipes;", "/// The pipeline of a masked clear") +
              block(draw, "VkPipeline clear_pipeline(const Targets& at, int index, uint32_t mask, int kind) {"))
    masks = between(draw, "struct MaskOld {", "/// A program's history: its two images")
    text = (ROOT / "tests/shared_tables_threads_test.cpp").read_text(encoding="utf-8")
    return text.replace("/* CLEARS */", clears).replace("/* MASKS */", masks)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"), help="GCC/Clang C++ compiler")
    parser.add_argument("--headers", type=Path, help="the folder holding vulkan/vulkan.h (else found under LONGSHOT_HEADERS)")
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        sys.exit("C++ compiler not found: " + args.cxx)
    headers = args.headers or vulkan_headers()
    if not headers:
        sys.exit("the Vulkan headers were not found: --headers <folder holding vulkan/vulkan.h>, or LONGSHOT_HEADERS")
    windows = os.name == "nt"
    creation = subprocess.CREATE_NO_WINDOW if windows else 0   # (normal priority: below it, a loaded runner starved the threads)
    env = dict(os.environ)
    env["PATH"] = str(Path(cxx).parent) + os.pathsep + env.get("PATH", "")   # (llvm-mingw's runtime DLLs beside it)
    with tempfile.TemporaryDirectory(prefix="longshot-shared-tables-") as folder:
        cpp = Path(folder) / "shared_tables_threads_test.cpp"
        cpp.write_text(fixture(), encoding="utf-8")
        exe = Path(folder) / ("shared_tables.exe" if windows else "shared_tables")
        made = subprocess.run([cxx, "-std=c++20", "-O1", *([] if windows else ["-pthread"]), "-Wall", "-Wextra", "-Werror",
                               "-Wno-unused-parameter", "-Wno-missing-field-initializers", "-I" + str(headers),
                               "-I" + str(ROOT / "gpu" / "vk"), str(cpp),
                               "-o", str(exe)],
                              capture_output=True, text=True, env=env, timeout=1200, creationflags=creation)
        if made.returncode:
            print(made.stdout + made.stderr, end="")
            sys.exit("FAIL: shared_tables_threads_test.cpp does not compile with vk_draw.cpp's tables")
        failed = 0
        for case in CASES:
            r = subprocess.run([str(exe), case], capture_output=True, text=True, env=env, timeout=300, creationflags=creation)
            out = (r.stdout + r.stderr).strip()
            print(out or "FAIL: %s: no output (exit %d)" % (case, r.returncode))
            failed += r.returncode != 0 or out != "PASS: " + case
    if failed:
        sys.exit("FAIL: %d of %d cases" % (failed, len(CASES)))


if __name__ == "__main__":
    main()
