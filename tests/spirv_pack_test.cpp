// The shader store (gpu/vk/spirv_pack.h), on its own: tests/test_spirv_pack.py builds and runs this.
// Synthetic SPIR-V words only. Two Store objects on one folder stand for two Longshots sharing it (each takes the store's lock
// as another process would).
#include "spirv_pack.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(c)                                                                 \
    do {                                                                         \
        if (!(c)) std::printf("FAIL line %d: %s\n", __LINE__, #c), failures++;   \
    } while (0)

static std::vector<uint32_t> words(uint32_t seed, size_t n) {
    std::vector<uint32_t> w(n);
    w[0] = 0x07230203;   // (SPIR-V's magic, as a stage's first word)
    for (size_t i = 1; i < n; i++) w[i] = seed * 2654435761u + (uint32_t)i * 40503u;
    return w;
}
static bool reads(const spirv_pack::Store& s, int64_t at, const std::vector<uint32_t>& want) {
    std::vector<uint32_t> got(want.size());
    return s.read(at, want.size(), got.data()) && got == want;
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string dir = argv[1];
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    const auto a = words(1, 1000), b = words(2, 1000), c = words(3, 7);

    // (one Longshot: the same words are one blob, read back by their place)
    spirv_pack::Store one;
    CHECK(one.open(dir));
    CHECK(one.on() && one.id() != 0);
    const int64_t at_a = one.put(a.data(), a.size());
    const int64_t at_b = one.put(b.data(), b.size());
    CHECK(at_a > 0 && at_b > 0 && at_a != at_b);
    CHECK(one.put(a.data(), a.size()) == at_a);   // (once)
    CHECK(one.blob_count() == 2);
    CHECK(reads(one, at_a, a) && reads(one, at_b, b));
    {
        std::vector<uint32_t> got(a.size());
        CHECK(!one.read(at_a, a.size() + 1, got.data()));   // (another count than the blob's head: not read)
        CHECK(!one.read(at_a + 4, a.size(), got.data()));   // (not a blob's place)
        CHECK(!one.read(0, a.size(), got.data()));
    }
    const uint32_t id = one.id();

    // (a second Longshot on the same store: it finds the first one's blobs, and each finds what the other adds)
    spirv_pack::Store two;
    CHECK(two.open(dir));
    CHECK(two.id() == id);
    CHECK(two.put(a.data(), a.size()) == at_a);
    const int64_t at_c = two.put(c.data(), c.size());
    CHECK(at_c > at_b);
    CHECK(one.put(c.data(), c.size()) == at_c);   // (read from the index the other wrote, not written again)
    CHECK(reads(one, at_c, c) && reads(two, at_b, b));
    CHECK(one.blob_count() == 3 && two.blob_count() == 3);

    // (the next start: the same store, the same blobs)
    one.close();
    two.close();
    CHECK(!one.on());
    spirv_pack::Store again;
    CHECK(again.open(dir));
    CHECK(again.id() == id && again.blob_count() == 3);
    CHECK(reads(again, at_a, a) && reads(again, at_c, c));

    // (a write cut short: bytes past the last entry, named by nothing; the same words are written again whole, after them)
    {
        FILE* f = std::fopen((dir + "/spirv.pack").c_str(), "ab");
        CHECK(f != nullptr);
        const uint64_t junk[3] = {1, 2, 500};
        std::fwrite(junk, 8, 3, f);
        std::fclose(f);
    }
    const auto d = words(4, 500);
    const int64_t at_d = again.put(d.data(), d.size());
    CHECK(at_d > at_c && reads(again, at_d, d));
    again.close();

    // (an index naming bytes the pack does not have, a pack cut short by hand: not taken)
    {
        const auto size = std::filesystem::file_size(dir + "/spirv.pack");
        std::filesystem::resize_file(dir + "/spirv.pack", size - 8);
        spirv_pack::Store cut;
        CHECK(cut.open(dir));
        CHECK(cut.blob_count() == 3);   // (d's entry left out)
        std::vector<uint32_t> got(d.size());
        CHECK(!cut.read(at_d, d.size(), got.data()));
        CHECK(reads(cut, at_a, a));
        CHECK(cut.put(d.data(), d.size()) > at_d);   // (written again: the cache names the new place)
        cut.close();
    }

    // (the store deleted, by the player or the launcher: a new store, with another id, that has none of the old blobs)
    std::filesystem::remove(dir + "/spirv.pack", ec);
    std::filesystem::remove(dir + "/spirv.idx", ec);
    spirv_pack::Store fresh;
    CHECK(fresh.open(dir));
    CHECK(fresh.id() != 0 && fresh.id() != id && fresh.blob_count() == 0);
    {
        std::vector<uint32_t> got(a.size());
        CHECK(!fresh.read(at_a, a.size(), got.data()));
    }
    // (one of the two files of another store: a new store too)
    fresh.close();
    std::filesystem::remove(dir + "/spirv.idx", ec);
    spirv_pack::Store half;
    CHECK(half.open(dir));
    CHECK(half.blob_count() == 0);
    half.close();

    // (no folder: none)
    spirv_pack::Store none;
    CHECK(!none.open(""));
    CHECK(none.put(a.data(), a.size()) == -1);

    // (the hash: the words' order and count are in it)
    std::vector<uint32_t> swapped = a;
    std::swap(swapped[5], swapped[6]);
    CHECK(!(spirv_pack::hash_words(a.data(), a.size()) == spirv_pack::hash_words(swapped.data(), swapped.size())));
    CHECK(!(spirv_pack::hash_words(a.data(), a.size()) == spirv_pack::hash_words(a.data(), a.size() - 1)));
    CHECK(spirv_pack::hash_words(a.data(), a.size()) == spirv_pack::hash_words(a.data(), a.size()));

    std::filesystem::remove_all(dir, ec);
    if (failures) return 1;
    std::printf("ok\n");
    return 0;
}
