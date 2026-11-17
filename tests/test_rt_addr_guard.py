"""A hit record never names memory that is gone (gpu/vk/rt_addr_guard.h; docs/ray-tracing.md, Persistent instances): the policy built as C++ and run on invented
ranges (tests/test_rt_addr_guard.cpp: a record is withdrawn by any address in a range given back, by range and not by generation, a ring overrun withdraws every record
that names an address, the fault's line), and that the replay notes every buffer it gives back, that the hit records and the exact alpha records are checked against
them before every upload, and that the device fault's report says where its address is. No game, GPU or Vulkan.

python -I -B tests/test_rt_addr_guard.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_addr_guard.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2", str(ROOT / "tests" / "test_rt_addr_guard.cpp"), "-o", str(exe)], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_addr_guard.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_addr_guard.cpp failed:\n" + r.stderr + r.stdout)
    guard = (VK / "rt_addr_guard.h").read_text(encoding="utf-8")
    need("vulkan" not in guard.lower().replace("nothing of vulkan here", ""), "rt_addr_guard.h is free of Vulkan")
    memory = (VK / "vk_memory.cpp").read_text(encoding="utf-8")
    # every place the replay lets go of a buffer a record may name notes it first: a mirror (mirror_free), a retired import, an evicted import, a sparse block
    free = memory[memory.index("void mirror_free(Pool& p) {"):]
    free = free[:free.index("\n}\n")]
    need('given_back_note(p.lo, p.mirror, 0, p.hi - p.lo, "mirror");' in free and free.index("given_back_note") < free.index("dead_mirrors.push_back") and free.index("given_back_note") < free.index("dead_sparse.push_back"),
         "mirror_free notes the range before the buffer is queued, sparse or not")
    for want in ('given_back_note(p.lo, VK_NULL_HANDLE, p.address, p.hi - p.lo, "import");\n            dead_imports.push_back(',
                 'given_back_note(p.lo, VK_NULL_HANDLE, p.address, p.hi - p.lo, "import");\n        n++;\n        evicted_pools.push_back',
                 'given_back_note(p.lo, VK_NULL_HANDLE, mirror_at + (a - p.lo), e - a, "sparse block")'):
        need(want.replace("\n        n++;\n        evicted_pools.push_back", "\n        n++;") in memory or want in memory, "vk_memory.cpp: " + want)
    need(memory.count("given_back_note(") >= 5, "vk_memory.cpp notes each buffer it queues for destruction")
    need("uint64_t gpu_given_back_since(" in memory and "std::string gpu_address_describe(" in memory and "std::try_to_lock" in memory, "vk_memory.cpp answers the scene's and the fault report's questions")
    internal = (VK / "vk_internal.h").read_text(encoding="utf-8")
    need("uint64_t gpu_given_back_since(" in internal and "std::string gpu_address_describe(" in internal, "vk_internal.h says them")
    hitrec = (VK / "vk_rt_hitrec.cpp").read_text(encoding="utf-8")
    flush = hitrec[hitrec.index("void flush(VkCommandBuffer cmd, uint32_t instances) {"):]
    flush = flush[:flush.index("\n}\n")]
    need("gpu_given_back_since(S.given_seen, &given_back, &given_lost)" in flush and "addr_guard::names_gone(S.records[i], given_back, given_lost)" in flush and "addr_guard::withdrawn(" in flush,
         "hit records are checked against the ranges given back in flush")
    need(flush.index("names_gone") < flush.index("vkCmdUpdateBuffer") and "all || withdrawn ||" in flush, "before the upload, and a withdrawal writes the stored rows whole")
    need("withdrawn" in hitrec and "records withdrawn in the last 600 frames" in hitrec, "hit records tell how many were withdrawn")
    alphax = (VK / "vk_rt_alphax.cpp").read_text(encoding="utf-8")
    aflush = alphax[alphax.index("void flush(VkCommandBuffer cmd, uint32_t instances) {"):]
    aflush = aflush[:aflush.index("\n}\n")]
    need("gpu_given_back_since(S.given_seen, &given_back, &given_lost)" in aflush and "rt_alphax::none()" in aflush and aflush.index("addr_guard::gone") < aflush.index("vkCmdUpdateBuffer") and "all || withdrawn ||" in aflush,
         "exact alpha records are checked against the ranges given back in flush, before the upload")
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    need("gpu_address_describe(a.reportedAddress)" in draw and "vk:   address: %s" in draw, "the device fault's report says where its address is")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    need("std::string describe_scene_address(uint64_t address) {" in scene, "the scene says whether an address is in one of its buffers")
    # textures: the bindless table's descriptors name the views of textures that moved (the VRAM compaction) or went; they are pointed at the dummy when the texture side says so,
    # before the old view and image are let go
    texture = (VK / "vk_texture.cpp").read_text(encoding="utf-8")
    need(texture.count("rt::bindless::texture_gone(") == 2, "vk_texture.cpp tells the bindless table of a texture that went (destroy_later) and of one the compaction moved")
    move = texture[texture.index("t->image = image;"):]
    need(move.index("texture_gone(t->id)") < move.index("compact.moved++"), "a moved texture is told before the pass goes on")
    need("compact.old_views.push_back(kv.second);" in texture and texture.index("texture_gone(t->id)") > texture.index("compact.old_views.push_back(kv.second);") - 1, "the old views are queued as before")
    need("std::string texture_fault_hint() {" in texture and "texture_fault_hint()" in draw, "the fault report names a compaction or textures that went lately")
    bindless = (VK / "vk_rt_bindless.cpp").read_text(encoding="utf-8")
    need(bindless.count("drain_gone(s);") >= 4 and "write_dummy(s, slot, 1);" in bindless and "listening" in bindless, "the bindless table points the slots of a texture that went at the dummy at its next call (prepare, slot_for, touch, frame)")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("A record never names memory that is gone" in docs and "a texture that moved or went" in docs and "VRAM compaction" in docs and "vk:   address:" in docs and "records withdrawn" in docs, "docs/ray-tracing.md says the rule and the lines")
    print("ok: test_rt_addr_guard")


if __name__ == "__main__":
    main()
