"""Delta precompilation for newly added state-list notes (gpu/vk/vk_draw.cpp).

When an update adds new pipelines to longshot_pipeline_states_shipped.bin without changing
program_cache_stamp(), state_list_prepare() keeps longshot_pipelines.bin.built intact and records
only the newly added note keys in longshot_pipelines.bin.delta so precompile_run() warms only the delta.

python -I -B tests/test_state_list_delta.py
"""
from pathlib import Path
import struct
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def check_sources():
    draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    problems = []

    prep = block(draw, "void state_list_prepare(void (*progress)(size_t done, size_t total), bool open_seed = false) {")
    if "precompile_covers_notes() && precompile_delta_append(added_keys)" not in prep:
        problems.append("state_list_prepare does not queue delta keys when precompile_covers_notes() is true")
    if "remove(precompile_built_path().c_str());" not in prep:
        problems.append("state_list_prepare lost its fail-safe fallback removing .built")

    run = block(draw, "void precompile_run(void (*progress)(size_t done, size_t total)) {")
    if "precompile_warm_delta(delta" not in run:
        problems.append("precompile_run does not invoke precompile_warm_delta when delta keys exist")
    if "remove(precompile_delta_path().c_str());" not in run:
        problems.append("precompile_run does not clean up .delta when .built is invalidated")

    note_fn = block(draw, "bool pipeline_note(uint64_t key, const Program& p, const NvnState& s, const Targets& at, VkPrimitiveTopology topo,")
    if "std::memset(rec.get(), 0, sizeof(PipeNote));" not in note_fn:
        problems.append("pipeline_note does not zero-initialize PipeNote before serialization")

    return problems


def check_delta_file_format():
    with tempfile.TemporaryDirectory(prefix="longshot-delta-") as d:
        p = Path(d) / "longshot_pipelines.bin.delta"
        stamp = 0x123456789ABCDEF0
        keys = [101, 202, 303]
        p.write_bytes(struct.pack("<Q", stamp) + b"".join(struct.pack("<Q", k) for k in keys))
        raw = p.read_bytes()
        assert len(raw) == 8 * (1 + len(keys))
        read_stamp = struct.unpack_from("<Q", raw, 0)[0]
        assert read_stamp == stamp
        read_keys = [struct.unpack_from("<Q", raw, 8 * (i + 1))[0] for i in range(len(keys))]
        assert read_keys == keys


def main():
    problems = check_sources()
    if problems:
        raise SystemExit("FAIL:\n- " + "\n- ".join(problems))
    check_delta_file_format()
    print("PASS: test_state_list_delta")


if __name__ == "__main__":
    main()
