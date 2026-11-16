"""Buffer updates on MoltenVK (reports/2026-11-14-copy-race.md). No game or GPU required.

MoltenVK (1.4.2, its newest release) stages vkCmdUpdateBuffer's bytes in a temporary MTLBuffer of the command pool when it encodes,
and every direct draw whose pipeline reads the draw index zeroes the first word of the temporary MTLBuffer its own draw-index word
lies in, not that word (MVKCmdDraw.mm:212 and :495; fixed upstream after the release in bc0d5bf733). CR-01 measured it: every
update so placed lost its first word, as 0, before the GPU copied it; copies from memory the renderer owns never did. So the
renderer records its buffer updates through cmd_update_buffer (vk_draw.cpp): on MoltenVK a copy from the recording's stream,
elsewhere vkCmdUpdateBuffer as before.

Runs tests/update_staging_test.cpp, which cuts cmd_update_buffer out of vk_draw.cpp: on MoltenVK every update is one copy from the
stream, 16-aligned, in order, in the recording's command buffer, the bytes as they were at the call, and the guest bytes exact under
the model of MoltenVK's clobber (which the model shows losing a plain update's count); on another driver vkCmdUpdateBuffer with the
caller's bytes and nothing else; without room, outside the recording's command buffer or with no recording, vkCmdUpdateBuffer,
logged and counted. Then checks the source: the gate is MoltenVK's driver id, gpu_write reaches cmd_update_buffer through gpu_put
(vk_replay.cpp), and the only other vkCmdUpdateBuffer in gpu/vk is the page table's (vk_memory.cpp memory_table_flush, in the upload
command buffer, whose pool records no draw).

python -I -B tests/test_update_staging.py --headers <Vulkan-Headers/include> [--cxx c++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def function(source, start, what):
    """A function from start to its closing brace at the start of a line"""
    at = source.find(start)
    if at < 0:
        raise SystemExit("%s is missing" % what)
    body = source[at:]
    return body[:body.index("\n}\n") + 3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--headers", type=Path, required=True)
    args = parser.parse_args()

    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    memory = (VK / "vk_memory.cpp").read_text(encoding="utf-8")
    cut = function(draw, "std::atomic<int64_t> st_update_unstaged{0};", "cmd_update_buffer (vk_draw.cpp)")
    if "void cmd_update_buffer(VkCommandBuffer cmd, VkBuffer dst, uint64_t offset, uint64_t n, const void* data) {" not in cut:
        raise SystemExit("cmd_update_buffer does not follow st_update_unstaged")
    if "if (dev.driver_id == VK_DRIVER_ID_MOLTENVK && n) {" not in cut:
        raise SystemExit("cmd_update_buffer's gate is not MoltenVK's driver id alone")

    # The write's shared put records every aligned update through cmd_update_buffer, across pool and segment boundaries too.
    write = function(replay, "void gpu_write(VkCommandBuffer cmd, uint64_t gpu, const void* data, uint64_t n) {", "gpu_write")
    if "gpu_piece_bind(gpu, k)" not in write or "gpu_put(cmd, b, d, k)" not in write or "vkCmdUpdateBuffer(" in write:
        raise SystemExit("gpu_write does not use the ordered piece binding and put")
    put = function(replay, "bool gpu_put(VkCommandBuffer cmd, const BufferRef& b, const uint8_t* d, uint64_t k) {", "gpu_put")
    if "cmd_update_buffer(cmd," not in put or "vkCmdUpdateBuffer(" in put:
        raise SystemExit("gpu_put does not record its updates through cmd_update_buffer")
    table = function(memory, "bool memory_table_flush() {", "memory_table_flush (vk_memory.cpp)")
    if "VkCommandBuffer cmd = upload_command_buffer();" not in table or "vkCmdUpdateBuffer(cmd, guest_pages_buffer," not in table:
        raise SystemExit("memory_table_flush no longer updates the page table in the upload command buffer")
    found = []
    for path in sorted(VK.glob("*.cpp")):
        text = path.read_text(encoding="utf-8")
        for m in re.finditer(r"\bvkCmdUpdateBuffer\(", text):
            line = text.count("\n", 0, m.start()) + 1
            inside = [n for n, s in (("cmd_update_buffer", cut), ("memory_table_flush", table)) if s in text and
                      text.index(s) <= m.start() < text.index(s) + len(s)]
            if not inside:
                found.append("%s:%d" % (path.name, line))
    if found:
        raise SystemExit("vkCmdUpdateBuffer outside cmd_update_buffer and the page table's: %s" % ", ".join(found))
    print("PASS: the source records buffer updates through cmd_update_buffer (the page table's in the upload command buffer)")

    fixture = (ROOT / "tests" / "update_staging_test.cpp").read_text(encoding="utf-8")
    if "/* CUT_CMD_UPDATE_BUFFER */" not in fixture:
        raise SystemExit("update_staging_test.cpp: no CUT_CMD_UPDATE_BUFFER")
    with tempfile.TemporaryDirectory(prefix="update-staging-") as temp:
        cpp = Path(temp) / "update_staging_test.cpp"
        exe = Path(temp) / "update_staging_test"
        cpp.write_text(fixture.replace("/* CUT_CMD_UPDATE_BUFFER */", cut), encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(args.headers), str(cpp), "-o", str(exe)],
                       check=True)
        r = subprocess.run([str(exe)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
        print(r.stdout, end="")
        if r.returncode or "ALL PASS" not in r.stdout:
            raise SystemExit("update_staging_test failed (exit %d)" % r.returncode)


if __name__ == "__main__":
    main()
