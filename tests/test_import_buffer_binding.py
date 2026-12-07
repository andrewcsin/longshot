"""Execute complete host/DMA import factories, rollback, fallback and real failure holds; and the imports' table read by
several Direct contexts while another thread retires, evicts and reaps (tests/import_threads_test.cpp: bind_while_retiring,
retired_import_outlives_inflight_op)."""
import argparse
from pathlib import Path
import subprocess
import tempfile
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

# (env_on, the switches' rule, before the code cut out of the sources: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(Path(__file__).resolve().parents[1] / "gpu" / "vk" / "compat" / "longshot_env.h")

RUN_ALL_ARGS = ['--cxx', '{cxx}', '--headers', '{vulkan_headers}']

ROOT = Path(__file__).resolve().parents[1]
THREAD_CASES = ("bind_while_retiring", "retired_import_outlives_inflight_op", "mirror_epoch_moves_mid_bind")


def struct(source, marker):
    return block(source, marker) + ";"


def threads(a, source):
    """The imports' table on several threads: vk_memory.cpp's own lookups, memos, retirement, eviction and reaps, with the
    real grace epoch (gpu/vk/vk_direct_ctx.cpp), stand-in imports (tests/import_threads_test.cpp)"""
    fast = (ROOT / "gpu/vk/ubo_ssbo_fast.h").read_text(encoding="utf-8")
    header = (ROOT / "gpu/vk/vk_internal.h").read_text(encoding="utf-8")
    types = "\n\n".join([block(fast, "inline uint64_t read_span_heat_cap("), block(fast, "inline uint64_t read_span_heat_of("),
                         struct(header, "struct BufferRef {"), struct(source, "struct Pool {"), struct(source, "struct TlPool {"),
                         struct(source, "struct WriteBack {"), struct(source, "struct LastPool {"),
                         struct(source, "struct DeadImport {")])
    declared = ["thread_local BindMemo bind_memo[256];", "thread_local SpanMemoTable span_memo_tbl;",
                "thread_local TlPool tl_pools[1024];"]
    for line in declared:
        assert line in source, "vk_memory.cpp no longer declares " + line
    actual = "\n\n".join([
        block(source, "std::map<uint64_t, Pool>::iterator imported_add("),
        block(source, "std::map<uint64_t, Pool>::node_type imported_take("),
        block(source, "Pool* last_pool_of("), block(source, "Pool* last_pool_keep("),
        block(source, "Pool* pool_of(MemCtx& mc, uint64_t guest, uint64_t size) {"),
        block(source, "inline uint64_t calc_bind_stamp("), block(source, "inline void update_bind_stamp_fast("),
        block(source, "uint32_t bind_slot("), block(source, "bool bind_memo_hit("), struct(source, "struct BindMemo {"),
        struct(source, "struct SpanMemo {"), struct(source, "struct SpanMemoTable {"), *declared,
        block(source, "Pool* span_memo_live_pool("), block(source, "void span_memo_flush("), block(source, "bool span_memo_hit("),
        block(source, "void span_memo_store("), block(source, "BufferRef gpu_buffer_bind(uint64_t gpu"),
        block(source, "void retire_pool(std::map<uint64_t, Pool>::iterator it) {"), block(source, "void retired_import_drop("),
        block(source, "void dead_imports_reap("), block(source, "void import_evict("), block(source, "void evicted_pools_reap(")])
    with tempfile.TemporaryDirectory(prefix="import-threads-") as temp:
        (Path(temp) / "import_threads_types.inc").write_text(types + "\n", encoding="utf-8")
        (Path(temp) / "import_threads_actual.inc").write_text(actual + "\n", encoding="utf-8")
        exe = Path(temp) / "import_threads.exe"
        subprocess.run([a.cxx, "-std=c++20", "-include", ENV_ON_H, "-O1", "-Wall", "-Wextra", "-Werror",
                        "-Wno-missing-field-initializers", "-pthread", "-I" + temp, "-I" + str(ROOT / "gpu/vk"),
                        *(["-fsanitize=thread"] if a.sanitize else []),
                        str(ROOT / "tests/import_threads_test.cpp"), str(ROOT / "gpu/vk/vk_direct_ctx.cpp"), "-o", str(exe)],
                       check=True)
        for case in THREAD_CASES:
            subprocess.run([str(exe), case], check=True, timeout=120)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--headers", type=Path, required=True)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--sanitize", action="store_true")
    a = p.parse_args()
    source = (a.source / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    owner_release = block(source, "void destroy_import_buffer(") if "void destroy_import_buffer(" in source else ""
    actual = owner_release + "\n" + "\n".join(block(source, marker) for marker in [
        "bool import_on_hold(", "void import_remember_failure(", "bool import_dma_buf(", "bool import_pool("])
    # Select both platform routes independently of the machine running the game-free test.
    assert actual.count("#ifdef __linux__") == 1
    actual = actual.replace("#ifdef __linux__", "#if TEST_DMA_FALLBACK")
    fixture = (ROOT / "tests/import_buffer_binding_test.cpp").read_text(encoding="utf-8")
    fixture = fixture.replace("/* ACTUAL */", actual)
    cases = [(route, case) for route in ["host", "dma"] for case in [
        "healthy", "create-error", "allocate-error", "host-oom", "device-oom", "unknown-bind"]]
    cases += [("host", "hold-retry"), ("host", "properties-error"), ("host", "per-pointer-type"), ("host", "buffer-type-bits"),
              ("host", "buffer-too-big"), ("dma", "sparse-delegation"), ("dma", "nvidia")]
    with tempfile.TemporaryDirectory(prefix="import-buffer-binding-") as temp:
        cpp = Path(temp) / "fixture.cpp"
        cpp.write_text(fixture, encoding="utf-8")
        for platform in [0, 1]:
            exe = Path(temp) / ("fixture-" + str(platform) + ".exe")
            subprocess.run([a.cxx, "-std=c++20", "-include", ENV_ON_H, "-O1", "-Wall", "-Wextra", "-Werror",
                            "-Wno-missing-field-initializers", "-pthread", "-DTEST_DMA_FALLBACK=" + str(platform),
                            "-I" + str(a.headers), "-I" + str(ROOT / "gpu/vk"),
                            *(["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie"] if a.sanitize else []),
                            str(cpp), "-o", str(exe)], check=True)
            for route, case in cases:
                subprocess.run([str(exe), route, case], check=True, timeout=15)
            if platform:
                for case in ["dma-bind-fallback", "dma-create-fallback", "dma-allocate-fallback", "both-bind-fail", "nvidia"]:
                    subprocess.run([str(exe), "pool", case], check=True, timeout=15)
    print(f"{len(cases) * 2 + 5} factory/rollback/fallback/hold cases passed")
    threads(a, source)
    print(f"{len(THREAD_CASES)} import table thread cases passed")


if __name__ == "__main__":
    main()
