// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot) More than one pipeline cache before play: the files and steps of the start's caches past the first (vk_draw.cpp,
// "The start's caches past pcache"). Nothing of Vulkan here: tests/test_pcache_split.py.
//
// Qualcomm's Adreno driver keeps the first 1024.5 MB put into a VkPipelineCache and drops every pipeline after that with no
// error (31.0.178.0 on an X1-85, issue 1551: a game-free probe built 27,267 compute pipelines of 60 KB into one cache; its data
// stopped at 1024.5 MB, and a cache made from it held the first 17,458 and none after). A start builds its compute pipelines
// first, then the mesh fallback's, then the noted graphics ones: on a first start the compute ones filled it, so the ~43,000
// graphics pipelines were compiled again at every start (582 s on 12 threads), and the file was never written again, its size
// being held. Adding to a cache that large was slow as well: each 100 MB took 10 s at first and 60 s near 1 GiB.
//
// So where device_policy.h's pcache_split says (Qualcomm's own driver: 768 MB; RX_VK_PCACHE_SPLIT_MB), what the start-up
// compiles goes into the cache until its data is that large, then into another, written to its own file (part_name), and so
// on; each is asked before one is compiled. Elsewhere 0: the one cache.
#pragma once
#include <cstdlib>
#include <string>

namespace pcache_split {

/// The caches past the first at most (each a split's worth: 6 GB more at Qualcomm's 768 MB)
constexpr int kMostParts = 8;
/// The open cache's size is looked at once every this many pipelines compiled into it
constexpr int kLookEvery = 16;
inline const char* kPartPrefix = "longshot_vk_pipelines_part_";

/// The file of the n-th cache past the first (1 to kMostParts), beside longshot_vk_pipelines.bin
inline std::string part_name(int n) { return kPartPrefix + std::to_string(n) + ".bin"; }

/// Which part name is (1 to kMostParts), or 0: none
inline int part_of(const std::string& name) {
    const std::string pre = kPartPrefix, suf = ".bin";
    if (name.size() <= pre.size() + suf.size() || name.compare(0, pre.size(), pre) ||
        name.compare(name.size() - suf.size(), suf.size(), suf))
        return 0;
    const std::string num = name.substr(pre.size(), name.size() - pre.size() - suf.size());
    if (num.size() > 2 || num.find_first_not_of("0123456789") != std::string::npos || num[0] == '0') return 0;
    const int n = std::atoi(num.c_str());
    return n >= 1 && n <= kMostParts ? n : 0;
}

}  // namespace pcache_split
