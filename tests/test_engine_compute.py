"""gpu/vk/engine_api.cpp compute recording entries, vk_state_apply.{h,cpp} barrier_for, and vk_replay.cpp helpers.

tests/engine_compute_test.cpp, compiled with gpu/vk/engine_api.cpp, gpu/vk/vk_direct_ctx.cpp, gpu/vk/vk_state_apply.cpp,
gpu/vk/census.cpp, gpu/vk/draw_tuple.cpp, and the replay compute/barrier/counter/copy cases cut from gpu/vk/vk_replay.cpp
against a fake Vulkan and fake host:
- dispatch_uses_list_state: binds/program on list A while rstream().cur_state holds a different state -> dispatch sees list A's
  binds, program, ubo_gen, census site, CtxOp and turf_actor; rstream().cur_state is untouched afterward;
- same_calls_as_replay: identical bind/dispatch/barrier/indirect/copy/counter sequence via replay() vs engine_api.cpp produces
  the exact same renderer call log and counter bytes;
- barrier_flags_map_as_replay: every NVN barrier bit maps identically via barrier_for(flags, cmd) and engine_api.cpp barrier;
- events_append_to_list: event_signal and event_wait append EngEvent{kind, e, position} to l.events.

python -I -B tests/test_engine_compute.py [--cxx clang++] [--headers <Vulkan-Headers/include>]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
CASES = ("dispatch_uses_list_state", "same_calls_as_replay", "barrier_flags_map_as_replay", "events_append_to_list")


def vulkan_headers():
    if os.environ.get("LONGSHOT_VULKAN_HEADERS"):
        return Path(os.environ["LONGSHOT_VULKAN_HEADERS"])
    for headers in (os.environ.get("LONGSHOT_HEADERS"), str(ROOT / "tools" / "headers")):
        d = Path(headers or "") / "vulkanheaders"
        if headers and d.is_dir() and any(d.iterdir()):
            inc = sorted(d.iterdir())[-1] / "include"
            if (inc / "vulkan" / "vulkan.h").exists():
                return inc
    return None


def extract_replay_cut(replay_text):
    parts = [
        block(replay_text, "void report_counter_write("),
        block(replay_text, "ReplayStateScope::ReplayStateScope("),
        block(replay_text, "ReplayStateScope::~ReplayStateScope()"),
        block(replay_text, "TurfActorSnapshot replay_turf_actor()"),
    ]
    replay_fn = block(replay_text, "void replay(VkCommandBuffer& cmd, NvnState& s, const uint8_t* p, const TurfActorSnapshot& turf_actor")
    cases = [
        between(replay_fn, "        case NOP_REPORT_COUNTER:", "        case NOP_RESET_COUNTER:"),
        between(replay_fn, "        case NOP_COPY_T2T:", "        case NOP_CLEAR_TEX:"),
        between(replay_fn, "        case NOP_BARRIER:", "        // ---- work ----"),
        between(replay_fn, "        case NOP_DISPATCH:", "        default: break;"),
    ]
    fn = (
        "\ninline bool replay_compute_case(VkCommandBuffer& cmd, NvnState& s, const nvn_op_hdr& h, "
        "const uint8_t* p, const uint8_t* end, const uint8_t* a, uint32_t avail, "
        "const TurfActorSnapshot& turf_actor, ReplayStream& rs) {\n"
        "    (void)rs;\n"
        "    switch (h.op) {\n"
        + cases[0] + "\n"
        + cases[1] + "\n"
        + cases[2] + "\n"
        + cases[3] + "\n"
        "    default: return false;\n"
        "    }\n"
        "    return true;\n"
        "}\n"
    )
    return "\n".join(parts) + "\n" + fn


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
    env = {k: v for k, v in os.environ.items() if not k.startswith("RX_VK_ENGINE")}
    env["PATH"] = str(Path(cxx).parent) + os.pathsep + env.get("PATH", "")
    replay_text = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="longshot-engine-compute-") as folder:
        tmp = Path(folder)
        (tmp / "replay_cut.inc").write_text(extract_replay_cut(replay_text), encoding="utf-8")
        exe = tmp / ("engine_compute.exe" if windows else "engine_compute")
        cmd = [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-DVK_NO_PROTOTYPES", "-D_CRT_SECURE_NO_WARNINGS",
               "-I" + str(tmp), "-I" + str(VK), "-I" + str(VK / "compat"), "-I" + str(ROOT / "gpu" / "render"),
               "-I" + str(headers)]
        if not windows:
            cmd += ["-I" + str(ROOT / "host" / "posix"), "-pthread"]
        cmd += [str(ROOT / "tests" / "engine_compute_test.cpp"), str(VK / "engine_api.cpp"), str(VK / "vk_direct_ctx.cpp"),
                str(VK / "vk_state_apply.cpp"), str(VK / "census.cpp"), str(VK / "draw_tuple.cpp"), "-o", str(exe)]
        made = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=600, creationflags=creation)
        if made.returncode:
            print(made.stdout + made.stderr, end="")
            sys.exit("FAIL: engine_compute_test.cpp does not compile")
        failed = 0
        for case in CASES:
            r = subprocess.run([str(exe), case], capture_output=True, text=True, env=env, timeout=120, creationflags=creation)
            out = (r.stdout + r.stderr).strip()
            print(out or "FAIL: %s: no output (exit %d)" % (case, r.returncode))
            failed += r.returncode != 0 or out != "PASS: " + case
    if failed:
        sys.exit("FAIL: %d of %d cases" % (failed, len(CASES)))


if __name__ == "__main__":
    main()
