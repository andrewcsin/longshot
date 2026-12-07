"""Compile and run the rules of the BC images kept in system memory (gpu/vk/bc_keep.h: the cap, the cap of fewer blocks made,
the bytes, the kept copies, none over a block; no game/GPU) and vk_texture.cpp's keep_give_back, cut out with stand-ins (nothing
asked before the first eviction), and check that vk_texture.cpp still keeps an evicted one before its end, takes it back at a
first upload, takes its cap from the Texture RAM cache setting and the blocks made, makes their memory on a cxx_escape thread
and gives it back under memory pressure."""
import argparse
import subprocess
import tempfile
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]


def check_source():
    src = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    for needle in ('#include "bc_keep.h"',
                   "if (!dirty && !tex.uploaded && keep_take(tex)) return up_route = UP_ASTC, true;",
                   "vkCmdCopyImageToBuffer(cmd, t.image, VK_IMAGE_LAYOUT_GENERAL, k.buffer",
                   "t.last_value = std::max(t.last_value, rec_value);",
                   "vkCmdCopyBufferToImage(cmd, k.buffer, tex.image, VK_IMAGE_LAYOUT_GENERAL",
                   "found->value = std::max(found->value, rec_value);",
                   "keep_frame(completed);",
                   "copied += keep_store(*tex, keep_cmd, true);"):
        if needle not in src:
            raise SystemExit("vk_texture.cpp no longer has: " + needle)
    shape = block(src, "bool keep_shape(const Texture& t) {")
    for needle in ("t.blocks_hash", "!t.gpu_written", "t.bc"):
        if needle not in shape:
            raise SystemExit("keep_shape no longer checks " + needle)
    cap = block(src, "uint64_t keep_cap() {")
    if "settings_start().texture_ram_cache" not in cap or "getenv" in cap:
        raise SystemExit("keep_cap no longer reads the Texture RAM cache setting (the renderer reads the setting, not the switch)")
    if "keep_gone.load(std::memory_order_acquire) ? 0 : cap" not in cap:
        raise SystemExit("keep_cap still keeps after the memory was given back")
    give = block(src, "void keep_give_back() {")
    if "kept_bc.clear(dropped);" not in give or "keep_dead.insert" not in give:
        raise SystemExit("keep_give_back no longer drops every kept copy")
    frame = block(src, "void keep_frame(uint64_t completed) {")
    if "none_left && keep_gone.load" not in frame or "destroy_cached_pool(p);" not in frame:
        raise SystemExit("keep_frame no longer frees the copies' memory once they are all gone")
    for needle in ("keep_give_back();   // (the Texture RAM cache's memory first", "if (over) keep_give_back();"):
        if needle not in src:
            raise SystemExit("the memory pressure (Windows' commit, Linux's MemAvailable) no longer gives the Texture RAM "
                             "cache's memory back: " + needle)
    evict = src[src.index("keep_store(*tex, keep_cmd);"):]
    if evict.index("keep_store(*tex, keep_cmd);") > evict.index("destroy_later(*tex, completed);"):
        raise SystemExit("an evicted texture's BC image is no longer kept before its end")
    memory = block(src, "VmaPool keep_memory(uint64_t cap) {")
    if "::mkwvk::cxx_escape::spawn(" not in memory or "std::thread(" in memory:
        raise SystemExit("keep_memory's thread is not started through cxx_escape::spawn (an exception in it would end the game "
                         "with no word)")
    for needle in ("bc_keep::pool_blocks(cap, kKeepBlock)", "bc_keep::pool_cap(cap, made, kKeepBlock)",
                   "keep_pool_cap.store(held"):
        if needle not in memory:
            raise SystemExit("keep_memory no longer says what the blocks made hold: " + needle)
    store = block(src, "uint64_t keep_store(Texture& t, VkCommandBuffer& cmd, bool ahead = false) {")
    if "kept_bc.set_largest(kKeepBlock);" not in store:
        raise SystemExit("keep_store keeps copies over one block of the copies' memory")
    capped = store.find("kept_bc.set_cap(std::min(kept_bc.cap_bytes(), keep_pool_cap.load(")
    if capped < 0 or capped > store.index("kept_bc.make_room(total, dropped);"):
        raise SystemExit("keep_store no longer caps the kept copies at what the blocks made hold, before making room")
    if "keep_pool.load(std::memory_order_acquire) ? keep_ahead_bytes() : 0" not in src:
        raise SystemExit("keep_ahead_bytes (and its keep_cap) is asked before the kept images' memory is there")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    src = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="bc-keep-") as tmp:
        (Path(tmp) / "keep_give_back.inc").write_text(block(src, "void keep_give_back() {") + "\n", encoding="utf-8")
        exe = Path(tmp) / "bc-keep"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", tmp,
                        str(ROOT / "tests/test_bc_keep.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
