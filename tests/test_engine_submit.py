"""gpu/vk/engine_submit.cpp + vk_replay.cpp queue-order submit, cross-queue events, waits, and deferred marks.

Cuts the queue/event submission scheduler, fence_q, submit_q, wait/wait_inner, and replay queue hooks out of
gpu/vk/vk_replay.cpp (via srccut.py) plus the mark-deferral guards from gpu/vk/vk_texture.cpp and gpu/vk/vk_memory.cpp,
and compiles them with gpu/vk/engine_submit.cpp, gpu/vk/vk_direct_ctx.cpp, and tests/engine_submit_test.cpp against a fake
Vulkan driver.

Cases (each in its own fresh process):
- queue_order_kept
- engine_list_waits_for_replayed_signal
- replayed_wait_sees_engine_signal
- wait_before_replay_submits
- marks_applied_at_submit_in_order

python -I -B tests/test_engine_submit.py [--cxx clang++] [--headers <Vulkan-Headers/include>]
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
CASES = (
    "queue_order_kept",
    "engine_list_waits_for_replayed_signal",
    "replayed_wait_sees_engine_signal",
    "wait_before_replay_submits",
    "marks_applied_at_submit_in_order",
)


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


def cut_production():
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    tex = (VK / "vk_texture.cpp").read_text(encoding="utf-8")
    mem = (VK / "vk_memory.cpp").read_text(encoding="utf-8")

    # Verify texture_written and memory_stamp_gpu defer to engine_list_of_ctx() at top.
    tw = block(tex, "void texture_written(Texture* tex, const char* why) {")
    ms = block(mem, "void memory_stamp_gpu(uint64_t guest, uint64_t size) {")
    if "engine_list_of_ctx()" not in tw or "engine_list_of_ctx()" not in ms:
        raise SystemExit("FAIL: texture_written or memory_stamp_gpu does not check engine_list_of_ctx()")

    # Cut the scheduler, queue state, submit_q, fence_q, wait, and engine submit hooks from vk_replay.cpp.
    parts = [
        block(replay, "struct CapturedSubmit {") + ";",
        "std::vector<CapturedSubmit> frame_submits;",
        "uint64_t frame_first_value = 0;",
        block(replay, "struct QueueRun {") + ";",
        block(replay, "void make_eng_wait_op("),
        between(replay, "std::unordered_map<uint64_t, QueueRun> qruns;", "int hold_ms() {", where="gpu/vk/vk_replay.cpp"),
        block(replay, "const uint8_t* op_next("),
        block(replay, "nvn_p_wait_event wait_at("),
        block(replay, "bool wait_met_at("),
        block(replay, "uint64_t oldest_unfinished("),
        between(replay, "std::mutex held_mu;", "void update_blocked() {", where="gpu/vk/vk_replay.cpp"),
        block(replay, "void update_blocked() {"),
        between(replay, "bool burst_open = false;", "void finish_recording(uint64_t value);", where="gpu/vk/vk_replay.cpp"),
        "void finish_recording(uint64_t value);",
        block(replay, "void burst_end() {"),
        block(replay, "void finish_recording(uint64_t value) {"),
        block(replay, "bool run_submit("),
        block(replay, "bool run_engine_submit("),
        block(replay, "void resume_queue("),
        block(replay, "bool cpu_wait_unmet("),
        block(replay, "void schedule() {"),
        block(replay, "void drain(int why) {"),
        block(replay, "void sync_drain(int why) {"),
        between(replay, "enum JobKind {", "std::mutex q_mu;", where="gpu/vk/vk_replay.cpp"),
        block(replay, "void submit_job("),
        block(replay, "void submit_engine_job("),
        block(replay, "uint64_t fence() {"),
        block(replay, "uint64_t fence_q(uint64_t queue) {"),
        block(replay, "int wait_inner(uint64_t f, uint64_t timeout_ns) {"),
        block(replay, "int wait(uint64_t f, uint64_t timeout_ns) {"),
        block(replay, "void submit_q("),
    ]
    engine_hooks = "\n\n".join([
        block(replay, "uint64_t replay_engine_submit_q("),
        block(replay, "int replay_engine_wait("),
    ])
    return "\n\n".join(parts), engine_hooks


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

    submit_cpp = VK / "engine_submit.cpp"
    if not submit_cpp.is_file():
        sys.exit("FAIL: gpu/vk/engine_submit.cpp does not exist")

    prod_cut, engine_hooks_cut = cut_production()
    windows = os.name == "nt"
    creation = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if windows else 0
    env = dict(os.environ)
    env["PATH"] = str(Path(cxx).parent) + os.pathsep + env.get("PATH", "")

    with tempfile.TemporaryDirectory(prefix="longshot-engine-submit-") as folder:
        tmp = Path(folder)
        (tmp / "vk_replay_scheduler_cut.inc").write_text(prod_cut, encoding="utf-8")
        (tmp / "vk_replay_engine_cut.inc").write_text(engine_hooks_cut, encoding="utf-8")
        exe = tmp / ("engine_submit.exe" if windows else "engine_submit")
        cmd = [
            cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
            "-Wno-unused-function", "-Wno-unused-parameter", "-Wno-missing-field-initializers",
            "-DVK_NO_PROTOTYPES", "-D_CRT_SECURE_NO_WARNINGS",
            "-I" + str(tmp), "-I" + str(VK), "-I" + str(headers),
        ]
        if not windows:
            cmd += ["-I" + str(ROOT / "host" / "posix"), "-pthread"]
        cmd += [
            str(ROOT / "tests" / "engine_submit_test.cpp"),
            str(submit_cpp),
            str(VK / "vk_direct_ctx.cpp"),
            "-o", str(exe),
        ]
        made = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=600, creationflags=creation)
        if made.returncode:
            print(made.stdout + made.stderr, end="")
            sys.exit("FAIL: engine_submit_test.cpp does not compile")
        failed = 0
        for case in CASES:
            log_path = tmp / (case + ".log")
            with open(log_path, "w+", encoding="utf-8") as logf:
                try:
                    r = subprocess.run([str(exe), case], stdout=logf, stderr=subprocess.STDOUT, text=True,
                                       env=env, timeout=60, creationflags=creation)
                    rc = r.returncode
                except subprocess.TimeoutExpired:
                    logf.flush()
                    out_s = log_path.read_text(encoding="utf-8", errors="replace").strip()
                    print(f"TIMEOUT: {case}\n{out_s}")
                    failed += 1
                    continue
            out = log_path.read_text(encoding="utf-8", errors="replace").strip()
            print(out or "FAIL: %s: no output (exit %d)" % (case, rc))
            failed += rc != 0 or out != "PASS: " + case
    if failed:
        sys.exit("FAIL: %d of %d cases" % (failed, len(CASES)))


if __name__ == "__main__":
    main()
