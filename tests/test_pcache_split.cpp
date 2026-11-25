// tests/test_pcache_split.py compiles and runs this: gpu/vk/pcache_split.h, the files of the start's pipeline caches past the first.
#include "../gpu/vk/pcache_split.h"
#include <cstdio>

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

int main() {
    using namespace pcache_split;
    // (the parts' files, 1 to kMostParts, beside longshot_vk_pipelines.bin)
    CHECK(part_name(1) == "longshot_vk_pipelines_part_1.bin" && part_name(kMostParts) == "longshot_vk_pipelines_part_8.bin");
    for (int n = 1; n <= kMostParts; n++) CHECK(part_of(part_name(n)) == n);
    CHECK(part_of("longshot_vk_pipelines.bin") == 0 && part_of("longshot_vk_pipelines_play_1.bin") == 0);
    CHECK(part_of("longshot_vk_pipelines_part_0.bin") == 0 && part_of("longshot_vk_pipelines_part_9.bin") == 0 &&
          part_of("longshot_vk_pipelines_part_01.bin") == 0 && part_of("longshot_vk_pipelines_part_.bin") == 0 &&
          part_of("longshot_vk_pipelines_part_1.bin.tmp") == 0 && part_of("longshot_vk_pipelines_part_x.bin") == 0);
    CHECK(kLookEvery > 0 && kMostParts >= 2);
    std::printf("pcache_split: ok\n");
    return 0;
}
