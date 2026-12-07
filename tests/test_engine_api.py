"""gpu/vk/engine_api.cpp: the engine API's command lists and their bind state (engine_list.h EngList, EngBind), the table
RX_VK_ENGINE hands the game (MkwVkEngine, engine_api.h).

tests/engine_api_test.cpp, compiled with gpu/vk/engine_api.cpp, gpu/vk/vk_direct_ctx.cpp and gpu/vk/vk_state_apply.cpp against a
fake Vulkan (vk_loader.h's pointers, as tests/recorder_sync_test.cpp's) and a fake timeline, one case a process:
- binds_reach_list_state: bind_buffers and bind_handles through the table reach the list's NvnState, bind_gen, tex_gen and the
  uniform generations as op_apply leaves them for the same records (every kind, dropped slots, a slot of 0xffffffff); the
  replay's map of uniform generations is never asked; the table's line is logged;
- two_lists_interleaved_one_thread: two lists open on one thread, binds alternated: each list's state holds only its own; in an
  entry a TLS_OBJECT is the thread's engine context's and a STREAM_OBJECT the list's, nested entries included;
- lists_on_threads_apart: 6 threads x 200 lists, each binding its own ranges: no list sees another's, each thread used only its
  own pools and engine context, freed at the thread's end;
- pool_reset_after_retire: a pool whose lists ended at frame value 5 is reset only once the timeline passes 5, never under an
  open list; a discarded list returns its command buffer; a secondary list a secondary command buffer;
- empty_parts_same_as_unset: RX_VK_ENGINE_PARTS="" in a fresh process behaves identically to unset (same table line, no ignored warning).

python -I -B tests/test_engine_api.py [--cxx clang++] [--headers <Vulkan-Headers/include>]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
CASES = ("binds_reach_list_state", "two_lists_interleaved_one_thread", "lists_on_threads_apart", "pool_reset_after_retire",
         "empty_parts_same_as_unset")


def vulkan_headers():
    """run_all's rule: LONGSHOT_VULKAN_HEADERS, else the newest vulkanheaders/<version>/include under LONGSHOT_HEADERS or the
    checkout's tools/headers"""
    if os.environ.get("LONGSHOT_VULKAN_HEADERS"):
        return Path(os.environ["LONGSHOT_VULKAN_HEADERS"])
    for headers in (os.environ.get("LONGSHOT_HEADERS"), str(ROOT / "tools" / "headers")):
        d = Path(headers or "") / "vulkanheaders"
        if headers and d.is_dir() and any(d.iterdir()):
            inc = sorted(d.iterdir())[-1] / "include"
            if (inc / "vulkan" / "vulkan.h").exists():
                return inc
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"), help="GCC/Clang C++ compiler")
    parser.add_argument("--headers", type=Path, default=None, help="Vulkan-Headers' include folder")
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        sys.exit("C++ compiler not found: " + args.cxx)
    headers = args.headers or vulkan_headers()
    if not headers:
        sys.exit("Vulkan headers not found: pass --headers or set LONGSHOT_HEADERS")
    windows = os.name == "nt"
    creation = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if windows else 0
    env = {k: v for k, v in os.environ.items() if not k.startswith("RX_VK_ENGINE")}   # (the table's line wants no group named)
    env["PATH"] = str(Path(cxx).parent) + os.pathsep + env.get("PATH", "")   # (llvm-mingw's runtime DLLs beside it)
    with tempfile.TemporaryDirectory(prefix="longshot-engine-api-") as folder:
        exe = Path(folder) / ("engine_api.exe" if windows else "engine_api")
        cmd = [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-DVK_NO_PROTOTYPES", "-D_CRT_SECURE_NO_WARNINGS",
               "-I" + str(VK), "-I" + str(headers)]
        if not windows:
            cmd += ["-I" + str(ROOT / "host" / "posix"), "-pthread"]   # (vk_loader.h's windows.h)
        cmd += [str(ROOT / "tests" / "engine_api_test.cpp"), str(VK / "engine_api.cpp"), str(VK / "vk_direct_ctx.cpp"),
                str(VK / "vk_state_apply.cpp"), "-o", str(exe)]
        made = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=600, creationflags=creation)
        if made.returncode:
            print(made.stdout + made.stderr, end="")
            sys.exit("FAIL: engine_api_test.cpp does not compile")
        failed = 0
        for case in CASES:
            case_env = {**env, "RX_VK_ENGINE_PARTS": ""} if case == "empty_parts_same_as_unset" else env
            r = subprocess.run([str(exe), case], capture_output=True, text=True, env=case_env, timeout=120, creationflags=creation)
            out = (r.stdout + r.stderr).strip()
            print(out or "FAIL: %s: no output (exit %d)" % (case, r.returncode))
            failed += r.returncode != 0 or out != "PASS: " + case
    if failed:
        sys.exit("FAIL: %d of %d cases" % (failed, len(CASES)))


if __name__ == "__main__":
    main()
