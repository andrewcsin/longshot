"""replay()'s stack frame stays under a page (gpu/vk/vk_replay.cpp). Its entry is a cost every record pays: a frame of a page
or more makes each call probe it page by page (___chkstk_ms; with NOP_COPY_B2B's 64 KB bounce buffer inside, 17 pages and
12-100 ns a call, spike S4). So replay()'s body declares no local array of 1 KB or more, and the two helpers it calls with
big buffers (copy_b2b_on_cpu's bounce buffer, gpu_fill's CPU pattern) are kept out of it with noinline. The frame itself
is the compiler's: measured with -Rpass-analysis=stack-frame-layout when this changes (M1 Task 2d's report).

python -I -B tests/test_replay_frame.py
"""
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SIZES = {"char": 1, "uint8_t": 1, "int8_t": 1, "uint16_t": 2, "int16_t": 2, "uint32_t": 4, "int32_t": 4, "int": 4,
         "float": 4, "uint64_t": 8, "int64_t": 8, "double": 8, "VkBufferCopy": 24}
ARRAY = re.compile(r"\b(\w+)\s+\w+\[(\d+)\]\s*(?:=\s*\{\s*\})?\s*;")


def main():
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    body = block(replay, "void replay(VkCommandBuffer& cmd, NvnState& s, const uint8_t* p, const TurfActorSnapshot& turf_actor")
    big = [(t, n) for t, n in ARRAY.findall(body) if SIZES.get(t, 8) * int(n) >= 1024]
    if big:
        raise SystemExit("FAIL: replay() holds a local array of 1 KB or more: %s (move it into a noinline helper)" % big)
    for marker, called in (("[[gnu::noinline]] void copy_b2b_on_cpu(", "copy_b2b_on_cpu(c);"),
                           ("[[gnu::noinline]] bool gpu_fill(", "gpu_fill(cmd, c.dst, c.size, c.value, in_stream);")):
        if marker not in replay:
            raise SystemExit("FAIL: %s is not kept out of replay()'s frame (noinline)" % marker.split()[2])
        if called not in body:
            raise SystemExit("FAIL: replay() no longer calls %s: check where its buffer went" % called)
    print("PASS: replay() holds no local array of 1 KB or more; its big buffers are noinline helpers'")


if __name__ == "__main__":
    main()
