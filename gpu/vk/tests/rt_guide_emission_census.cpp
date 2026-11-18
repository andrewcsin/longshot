// SPDX-License-Identifier: GPL-3.0-or-later
// The emission guide's census over a program cache (scripts/guide_emission_census.py extracts the fragment modules): each module goes through rt_guide_spirv::patch; the totals say how many are lit programs
// the guides patch, how many of them store an emission term, and why the others do not. Game data stays local: this prints keys and numbers only.
//   usage: census <modules.bin> [--list] ; the file is records of (u64 key, u32 words, the module's words)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../rt_guide_spirv.h"

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const bool list = argc > 2 && !std::strcmp(argv[2], "--list");
    const char* dump = argc > 3 && !std::strcmp(argv[2], "--dump") ? argv[3] : nullptr;   // (--dump <folder> <count>: the first <count> modules that store an emission term, patched and as read, for spirv-val)
    const long dump_max = dump && argc > 4 ? std::atol(argv[4]) : 0;
    long dumped = 0;
    FILE* f = std::fopen(argv[1], "rb");
    if (!f) return 2;
    std::map<std::string, long> guide_refused, emission_why;
    long modules = 0, patched = 0, emits = 0, large = 0, textured = 0;
    while (true) {
        uint64_t key;
        uint32_t words;
        if (std::fread(&key, 8, 1, f) != 1 || std::fread(&words, 4, 1, f) != 1) break;
        std::vector<uint32_t> in(words), out;
        if (std::fread(in.data(), 4, words, f) != words) break;
        modules++;
        rt_guide_spirv::Result r;
        if (!rt_guide_spirv::patch(in, out, 1, r)) {
            guide_refused[rt_guide_spirv::reason_text(r.why)]++;
            continue;
        }
        patched++;
        if (r.emission) emits++, large += out.size() > in.size() + 4000, textured += r.emission_textured;
        else emission_why[rt_guide_emission::why_text(r.emission_why)]++;
        if (dump && r.emission && dumped < dump_max) {
            for (int pass = 0; pass < 2; pass++) {
                char name[512];
                std::snprintf(name, sizeof name, "%s/%016llx_%s.spv", dump, static_cast<unsigned long long>(key), pass ? "patched" : "original");
                if (FILE* o = std::fopen(name, "wb")) {
                    const std::vector<uint32_t>& w = pass ? out : in;
                    std::fwrite(w.data(), 4, w.size(), o), std::fclose(o);
                }
            }
            dumped++;
        }
        if (list && (r.emission || r.emission_why != rt_guide_emission::Why::kNothing)) std::printf("%016llx\t%s\t%zu -> %zu\n", static_cast<unsigned long long>(key), r.emission ? "stores" : rt_guide_emission::why_text(r.emission_why), in.size(), out.size());
    }
    std::fclose(f);
    std::printf("fragment modules read: %ld; patched with guides: %ld; of them storing an emission term: %ld (%ld grew by over 4000 words; %ld with a texture in the emission, %ld a colour of the draw\'s words alone)\n", modules, patched, emits, large, textured, emits - textured);
    for (const auto& kv : emission_why) std::printf("  no emission store, %s: %ld\n", kv.first.c_str(), kv.second);
    for (const auto& kv : guide_refused) std::printf("  no guides at all, %s: %ld\n", kv.first.c_str(), kv.second);
    return 0;
}
