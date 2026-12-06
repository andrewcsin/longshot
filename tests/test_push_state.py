"""The pushed descriptors are remembered as one vector of words, compared and kept in place.

A program change pushes every write, and the next draws of it push the writes that changed. The old bookkeeping was a vector of
vectors resized to each program's writes, so a program with more writes than the one before it grew new vectors word by word.
The lean path (RX_VK_DRAW_OVERHEAD_LEAN, on by default) makes a whole push's words with words_build, in one pass over vectors
sized once: the same words and offsets as words_append's, which bind_descriptors and =check keep.
python -I -B tests/test_push_state.py [--cxx g++] [--headers <Vulkan headers>]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--headers", "{vulkan_headers}"]   # (draw_key.h includes Vulkan's, for its types)

ROOT = Path(__file__).resolve().parents[1]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--headers", type=Path, help="the Vulkan headers, where the compiler does not find them itself")
    a = p.parse_args()
    source = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    # (the functions run below are draw_key.h's, which vk_draw.cpp includes: they were cut out of vk_draw.cpp by their text)
    key = (ROOT / "gpu" / "vk" / "draw_key.h").read_text(encoding="utf-8")
    if '#include "draw_key.h"' not in source:
        raise SystemExit("vk_draw.cpp does not include draw_key.h: what runs below is not what a draw runs")
    for fn in ("size_t words_of(", "void words_append(", "void words_build(", "int words_same_store("):
        if fn in source or fn not in key:
            raise SystemExit("draw_key.h is not the one place that defines " + fn)
    bind = block(source, "bool bind_descriptors(")
    full = bind[: bind.index("static thread_local std::vector<VkWriteDescriptorSet> changed")]
    if "ps.words.clear(), ps.at.clear()" not in full or "ps.n = wr.writes.size()" not in full:
        raise SystemExit("a full push does not remember its words")
    lean = block(source, "bool bind_descriptors_lean(")
    lean_full = lean[: lean.index("static const bool ub_every")]
    if "ps.n = wr.writes.size()" not in lean_full or \
            "words_build(wr.writes.data(), wr.writes.size(), ps.words, ps.at)" not in lean_full:
        raise SystemExit("bind_descriptors_lean's full push does not remember its words with words_build")
    fixture = f'''#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
#define CHECK(x) do {{ if (!(x)) {{ std::fprintf(stderr, "FAIL:%d %s\\n", __LINE__, #x); std::exit(1); }} }} while (0)
#include "draw_key.h"
using namespace mkwvk;
// (Vulkan's own structs, as draw_key.h takes them: a handle is a made-up number, never handed to a driver)
template <class T> T handle(uint64_t v) {{ return (T)v; }}
int main() {{
    VkDescriptorBufferInfo b[2] = {{{{handle<VkBuffer>(1), 2, 3}}, {{handle<VkBuffer>(4), 5, 6}}}};
    VkDescriptorImageInfo i[1] = {{{{handle<VkSampler>(7), handle<VkImageView>(8), (VkImageLayout)1}}}};
    VkBufferView t[1] = {{handle<VkBufferView>(9)}};
    VkWriteDescriptorSet w[3] = {{}};
    // (the types by their numbers, which the words below hold: 6 a uniform buffer, 1 a combined image sampler, 4 a uniform texel buffer)
    w[0].dstBinding = 0, w[0].descriptorCount = 2, w[0].descriptorType = (VkDescriptorType)6, w[0].pBufferInfo = b;
    w[1].dstBinding = 1, w[1].descriptorCount = 1, w[1].descriptorType = (VkDescriptorType)1, w[1].pImageInfo = i;
    w[2].dstBinding = 2, w[2].descriptorCount = 1, w[2].descriptorType = (VkDescriptorType)4, w[2].pTexelBufferView = t;
    std::vector<uint64_t> words;
    std::vector<uint32_t> at;
    for (auto& x : w) at.push_back((uint32_t)words.size()), words_append(x, words);
    // (each write's type and binding, then its descriptors: the words the vector of vectors held)
    const std::vector<uint64_t> want = {{6ull << 32 | 0, 1, 2, 3, 4, 5, 6, 1ull << 32 | 1, 7, 8, 4ull << 32 | 2, 9}};
    CHECK(words == want);
    CHECK(at.size() == 3 && at[1] == 7 && at[2] == 10 && words.size() == 12);
    CHECK(words_of(w[0]) == 7 && words_of(w[1]) == 3 && words_of(w[2]) == 2);
    // (words_build: words_append's words and offsets in one pass, into vectors that held a longer push, a shorter one and none)
    std::vector<uint64_t> built(40, 0xdead);
    std::vector<uint32_t> built_at(9, 7);
    words_build(w, 3, built, built_at);
    CHECK(built == words && built_at == at);
    words_build(w + 1, 1, built, built_at);
    const std::vector<uint64_t> one = {{1ull << 32 | 1, 7, 8}};
    CHECK(built == one && built_at.size() == 1 && built_at[0] == 0);
    words_build(w, 3, built, built_at);
    CHECK(built == words && built_at == at);
    words_build(w, 0, built, built_at);
    CHECK(built.empty() && built_at.empty());
    {{   // (a write with no descriptors: its type and binding alone, as words_append's)
        VkWriteDescriptorSet e[2] = {{w[0], w[2]}};
        e[0].descriptorCount = 0;
        std::vector<uint64_t> a;
        std::vector<uint32_t> a_at;
        for (auto& x : e) a_at.push_back((uint32_t)a.size()), words_append(x, a);
        words_build(e, 2, built, built_at);
        CHECK(built == a && built_at == a_at && a.size() == 3);
    }}
    {{   // (writes the draws don't make today, each against words_append's: an image write of 2 descriptors, a texel write of 3,
         //  a write with no descriptor pointer but 3 descriptors, and one with a buffer and an image pointer both set, the buffer's
         //  taken as words_append takes it; words_of, words_build and words_same_store must agree on each)
        VkDescriptorImageInfo i2[2] = {{{{handle<VkSampler>(11), handle<VkImageView>(12), (VkImageLayout)1}},
                                        {{handle<VkSampler>(13), handle<VkImageView>(14), (VkImageLayout)1}}}};
        VkBufferView t3[3] = {{handle<VkBufferView>(21), handle<VkBufferView>(22), handle<VkBufferView>(23)}};
        VkWriteDescriptorSet m[4] = {{}};
        m[0].dstBinding = 3, m[0].descriptorCount = 2, m[0].descriptorType = (VkDescriptorType)1, m[0].pImageInfo = i2;
        m[1].dstBinding = 4, m[1].descriptorCount = 3, m[1].descriptorType = (VkDescriptorType)4, m[1].pTexelBufferView = t3;
        m[2].dstBinding = 5, m[2].descriptorCount = 3, m[2].descriptorType = (VkDescriptorType)6;
        m[3].dstBinding = 6, m[3].descriptorCount = 2, m[3].descriptorType = (VkDescriptorType)6, m[3].pBufferInfo = b,
            m[3].pImageInfo = i2;
        std::vector<uint64_t> a;
        std::vector<uint32_t> a_at;
        for (auto& x : m) a_at.push_back((uint32_t)a.size()), words_append(x, a);
        const std::vector<uint64_t> want_m = {{1ull << 32 | 3, 11, 12, 13, 14, 4ull << 32 | 4, 21, 22, 23, 6ull << 32 | 5,
                                              6ull << 32 | 6, 1, 2, 3, 4, 5, 6}};
        CHECK(a == want_m);
        words_build(m, 4, built, built_at);
        CHECK(built == a && built_at == a_at);
        for (size_t k = 0; k < 4; k++) {{
            const size_t end = k < 3 ? (size_t)a_at[k + 1] : a.size();
            CHECK(words_of(m[k]) == end - a_at[k]);
            CHECK(words_same_store(m[k], built.data() + built_at[k], built.data() + end) == 1);
        }}
        CHECK(built == a);
    }}
    const uint64_t* e = words.data();
    auto same = [&](int k) {{ return words_same_store(w[k], words.data() + at[k], e + (k < 2 ? at[k + 1] : words.size())); }};
    for (int k = 0; k < 3; k++) CHECK(same(k) == 1);
    b[1].range = 60;                                 // (a buffer range changed: that write only)
    CHECK(same(0) == 0);
    CHECK(same(0) == 1);                             // (and kept: the same again)
    CHECK(same(1) == 1 && same(2) == 1);
    i[0].imageView = handle<VkImageView>(80);
    CHECK(same(1) == 0 && same(1) == 1);
    t[0] = handle<VkBufferView>(90);
    CHECK(same(2) == 0 && same(2) == 1);
    CHECK(words[at[0] + 6] == 60 && words[at[1] + 2] == 80 && words[at[2] + 1] == 90 && words.size() == 12);
    w[0].descriptorCount = 1;                        // (a write that is not the one the words were made for: refused, nothing touched)
    const std::vector<uint64_t> before = words;
    CHECK(same(0) == -1 && words == before);
    std::printf("PASS: pushed descriptors are compared and kept in one vector, a whole push's words made in one pass\\n");
}}
'''
    with tempfile.TemporaryDirectory(prefix="push-state-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / "fixture"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk"),
                        *(["-I", str(a.headers)] if a.headers else []), str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
