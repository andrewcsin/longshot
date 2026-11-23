// The prepared-texture cache's store (gpu/vk/tex_cache.cpp) on a folder of its own: files written whole and named by their key,
// listed by a later start, read back byte for byte, a bad file refused and deleted, the eviction at the start, another run's stale
// temporary files, the size cap. tests/test_tex_cache.py runs it: tex_cache_store_test <empty folder>
#include "../gpu/vk/tex_cache.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <thread>
#include <vector>

namespace tc = mkwvk::tex_cache;
namespace fs = std::filesystem;

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        failures++;
    }
}
static std::vector<std::string> lines;
static void log_line(const char* s) {
    lines.push_back(s);
    std::printf("  log: %s\n", s);
}
static bool wait_for(bool (*cond)(), int ms = 10000) {
    for (int i = 0; i < ms / 5; i++) {
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return cond();
}

static tc::Shape bc3(uint32_t size, uint32_t levels, uint32_t layers) {
    tc::Shape s;
    s.format = 137, s.width = s.height = size, s.levels = levels, s.layers = layers;
    s.block_w = s.block_h = 4, s.block_bytes = 16;
    s.nvn_format = 0x80, s.astc_w = 6, s.astc_h = 6, s.layout = 4;
    s.d_width = s.d_height = size, s.d_depth = 1, s.d_levels = levels;
    s.layer_size = 4096, s.storage_size = 4096ull * layers;
    return s;
}
struct Tex {
    tc::Header h;
    std::vector<uint8_t> data;
};
static Tex make(uint64_t stamp, uint64_t blocks, const tc::Shape& s) {
    Tex t;
    t.h.stamp = stamp, t.h.blocks_hash = blocks, t.h.shape = s;
    t.h.key = tc::fold_key(blocks, s, stamp);
    t.h.payload_bytes = tc::payload_bytes(s);
    t.data.resize((size_t)t.h.payload_bytes);
    for (size_t i = 0; i < t.data.size(); i++) t.data[i] = (uint8_t)((i * 2654435761u + blocks) >> 7);
    return t;
}
static fs::path path_of(const fs::path& dir, const tc::Header& h) {
    return dir / tc::hex16(h.stamp) / tc::sub_dir(h.key) / tc::file_name(h.key);
}
static std::vector<uint64_t> got_back;
static size_t want_back = 0;
static bool all_back() {
    for (uint64_t c : tc::written()) got_back.push_back(c);
    return got_back.size() >= want_back;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <empty folder>\n", argv[0]);
        return 2;
    }
    const fs::path dir = fs::path(argv[1]) / "textures";
    const uint64_t stamp = 0x1111;
    tc::Settings s;
    s.dir = dir, s.stamp = stamp, s.cap_bytes_exact = 64 * tc::kMB, s.disk_floor = false, s.log = log_line;

    // 1. a folder that is not there yet: made, listed empty
    expect(tc::open(s), "the store opens");
    expect(!tc::open(s), "a second open is refused");
    expect(wait_for(tc::ready), "the index is listed");
    expect(fs::is_directory(dir / tc::hex16(stamp)), "the stamp's folder is made");
    expect(tc::counters().files == 0 && !tc::find(1), "an empty folder: nothing found");

    // 2. three textures written: BC3 683 x 683 x 3 (10 levels), BC3 1365 x 1365 x 1 (11 levels), BC3 64 x 64 x 2
    Tex a = make(stamp, 0xA1, bc3(683, 10, 3)), b = make(stamp, 0xB2, bc3(1365, 11, 1)), c = make(stamp, 0xC3, bc3(64, 7, 2));
    tc::Job ja{a.h, a.data.data(), 1}, jb{b.h, b.data.data(), 2}, jc{c.h, c.data.data(), 3};
    expect(tc::write(ja) == tc::WriteResult::queued && tc::write(jb) == tc::WriteResult::queued &&
               tc::write(jc) == tc::WriteResult::queued,
           "three writes queued");
    expect(tc::write(ja) == tc::WriteResult::known && tc::known(a.h.key), "the same key again: known, not queued twice");
    want_back = 3;
    expect(wait_for(all_back), "the writer gives the three jobs back");
    expect(tc::find(a.h.key) && tc::find(b.h.key) && tc::find(c.h.key), "the three are found once written");
    std::error_code ec;
    expect(fs::file_size(path_of(dir, a.h), ec) == tc::kHeaderBytes + a.h.payload_bytes, "a file: the header and its payload");
    expect(tc::counters().writes == 3 && tc::counters().write_bytes == a.h.payload_bytes + b.h.payload_bytes + c.h.payload_bytes,
           "the writes are counted");
    bool no_tmp = true;
    for (const auto& e : fs::recursive_directory_iterator(dir))
        if (e.path().filename().string().find(".tmp-") != std::string::npos) no_tmp = false;
    expect(no_tmp, "no temporary file is left");

    // 3. read back byte for byte
    std::vector<uint8_t> into(a.data.size(), 0x5A);
    expect(tc::read(a.h, into.data()) == tc::ReadResult::ok && into == a.data, "a file reads back its payload exactly");
    std::vector<uint8_t> into_b(b.data.size());
    expect(tc::read(b.h, into_b.data()) == tc::ReadResult::ok && into_b == b.data, "the 1365 array's payload (over 4 MiB) too");
    expect(tc::read(make(stamp, 0xD4, bc3(64, 7, 2)).h, into.data()) == tc::ReadResult::missing, "a key not written: missing");

    // 4. a bad file: one payload byte changed: refused by its checksum, taken out of the index and deleted
    {
        std::fstream f(path_of(dir, c.h), std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(tc::kHeaderBytes + 100);
        const char x = (char)(c.data[100] ^ 0x40);
        f.write(&x, 1);
    }
    std::vector<uint8_t> into_c(c.data.size());
    expect(tc::read(c.h, into_c.data()) == tc::ReadResult::checksum, "a changed byte: the checksum refuses the file");
    expect(!tc::find(c.h.key), "and it is out of the index");
    expect(wait_for([] { return tc::counters().deleted_bad == 1; }), "and counted");
    // (the writer deletes it: wait for the file to go)
    const fs::path cp = path_of(dir, c.h);
    for (int i = 0; i < 400 && fs::exists(cp); i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    expect(!fs::exists(cp), "and deleted by the writer");
    // a header that names another shape for the same key: refused, deleted
    Tex wrong = b;
    wrong.h.shape.layers = 2;
    wrong.h.payload_bytes = tc::payload_bytes(wrong.h.shape);
    std::vector<uint8_t> into_w(wrong.h.payload_bytes);
    tc::Check why = tc::Check::ok;
    expect(tc::read(wrong.h, into_w.data(), &why) == tc::ReadResult::header && why == tc::Check::shape,
           "the same key asked with another shape: the header refuses it");
    expect(!tc::find(b.h.key), "and it is out of the index");

    // 5. touch: a file read gets its time now
    const fs::path ap = path_of(dir, a.h);
    const auto old = fs::file_time_type::clock::now() - std::chrono::hours(48);
    fs::last_write_time(ap, old);
    tc::touch(a.h.key);
    bool touched = false;
    for (int i = 0; i < 400 && !touched; i++) {
        touched = fs::last_write_time(ap) > old + std::chrono::hours(47);
        if (!touched) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    expect(touched, "touch makes a file's time now");
    tc::close(5000);
    expect(!tc::ready(), "closed: no lookups");

    // 6. a later start lists what is there; another stamp lists nothing of it
    expect(tc::open(s) && wait_for(tc::ready), "opened again");
    expect(tc::find(a.h.key) && !tc::find(b.h.key) && !tc::find(c.h.key), "the start lists the files left");
    {
        std::vector<uint8_t> again(a.data.size());
        expect(tc::read(a.h, again.data()) == tc::ReadResult::ok && again == a.data, "and reads them back");
    }
    tc::close(5000);
    // (another stamp on a copy of the folder: its start deletes the files of the stamp the copy holds, as it should)
    const fs::path copy = dir.parent_path() / (dir.filename().string() + "-other-stamp");
    fs::remove_all(copy);
    fs::copy(dir, copy, fs::copy_options::recursive);
    tc::Settings other = s;
    other.dir = copy, other.stamp = 0x2223;
    expect(tc::open(other) && wait_for(tc::ready), "opened with another stamp");
    expect(!tc::find(a.h.key) && tc::counters().files == 0 && tc::counters().other_bytes > 0, "another stamp's files are not listed");
    expect(tc::counters().evicted_files > 0 && !fs::exists(copy / tc::hex16(stamp)),
           "and they are deleted at that start (unreachable: the stamp is in their names), the cap far above them");
    tc::close(5000);
    fs::remove_all(copy);

    // 7. at the start: every other stamp's file goes; then, over the cap, this stamp's by time down to nine tenths of it; a stale
    // temporary file goes, a fresh one stays
    const auto filler = [&](uint64_t st, uint64_t key, uint64_t bytes, int hours_old) {
        const fs::path p = dir / tc::hex16(st) / tc::sub_dir(key) / tc::file_name(key);
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << std::string((size_t)bytes, 'x');
        fs::last_write_time(p, fs::file_time_type::clock::now() - std::chrono::hours(hours_old));
        return p;
    };
    const fs::path o1 = filler(0x3333, 0x1000000000000001ull, 10 * tc::kMB, 30);   // (another stamp, oldest)
    const fs::path o2 = filler(0x3333, 0x2000000000000001ull, 10 * tc::kMB, 20);
    const fs::path o3 = filler(0x4445, 0x3000000000000001ull, 10 * tc::kMB, 25);
    const fs::path m1 = filler(stamp, 0x4000000000000001ull, 10 * tc::kMB, 40);    // (this stamp, the oldest of all)
    const fs::path stale = dir / tc::hex16(stamp) / "aa" / "aa00000000000001.ltc.tmp-1-2";
    const fs::path fresh = dir / tc::hex16(stamp) / "aa" / "aa00000000000002.ltc.tmp-1-3";
    fs::create_directories(stale.parent_path());
    std::ofstream(stale) << "x";
    std::ofstream(fresh) << "x";
    fs::last_write_time(stale, fs::file_time_type::clock::now() - std::chrono::hours(2));
    // (now: a (~2 MB, this stamp), m1 10 MB, o1-o3 30 MB of other stamps; the 0x2223 stamp's folder is empty. A cap of 40 MB)
    tc::Settings small = s;
    small.cap_bytes_exact = 40 * tc::kMB;
    expect(tc::open(small) && wait_for(tc::ready), "opened with a 40 MB cap");
    expect(!fs::exists(o1) && !fs::exists(o2) && !fs::exists(o3) && fs::exists(m1) && tc::find(a.h.key),
           "within the cap: every other stamp's file went, and none of this stamp's");
    expect(tc::counters().evicted_files == 3, "three files deleted");
    expect(!fs::exists(stale) && fs::exists(fresh), "a stale temporary file is deleted, a fresh one is not");
    // a write past the cap is refused
    Tex big = make(stamp, 0xE5, bc3(2048, 1, 8));   // (32 MB)
    tc::Job jbig{big.h, big.data.data(), 9};
    expect(tc::write(jbig) == tc::WriteResult::full && tc::counters().refused_full == 1, "a write past the cap: refused");
    tc::close(5000);
    tc::Settings tiny = s;
    tiny.cap_bytes_exact = 5 * tc::kMB;
    expect(tc::open(tiny) && wait_for(tc::ready), "opened with a 5 MB cap");
    expect(!fs::exists(m1) && tc::find(a.h.key),
           "over a 5 MB cap this stamp's least recently used went (m1, 40 hours old), the file read last stays");
    expect(!fs::exists(dir / tc::hex16(0x3333)) && fs::exists(dir / tc::hex16(stamp)), "other stamps' emptied folders go");
    tc::close(5000);

    // 8. RX_VK_TEX_CACHE_VERIFY=0: a read does not check the checksum
    tc::Settings fast = s;
    fast.verify = false;
    expect(tc::open(fast) && wait_for(tc::ready), "opened without the check");
    {
        std::fstream f(ap, std::ios::in | std::ios::out | std::ios::binary);
        f.seekp(tc::kHeaderBytes + 7);
        const char x = (char)(a.data[7] ^ 1);
        f.write(&x, 1);
    }
    std::vector<uint8_t> unchecked(a.data.size());
    expect(tc::read(a.h, unchecked.data()) == tc::ReadResult::ok && unchecked[7] == (uint8_t)(a.data[7] ^ 1),
           "without the check a changed byte is read as it is (the size and header still checked)");
    tc::close(5000);

    // 9. a close while a big file is written: it returns within its wait, and leaves no temporary file and no file cut short
    fs::remove(fresh);   // (step 7's, kept on purpose there)
    tc::Settings roomy = s;
    roomy.cap_bytes_exact = 1ull << 30;
    expect(tc::open(roomy) && wait_for(tc::ready), "opened for a close in a write");
    Tex huge = make(stamp, 0xF6, bc3(2048, 1, 64));   // (256 MB)
    tc::Job jh{huge.h, huge.data.data(), 11};
    expect(tc::write(jh) == tc::WriteResult::queued, "a 256 MB write queued");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto c0 = std::chrono::steady_clock::now();
    tc::close(5000);
    const double close_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
    std::printf("  (close in a 256 MB write: %.0f ms)\n", close_ms);
    expect(close_ms < 5000, "close returns within its wait");
    bool left_tmp = false;
    for (const auto& e : fs::recursive_directory_iterator(dir))
        if (e.path().filename().string().find(".tmp-") != std::string::npos) left_tmp = true;
    expect(!left_tmp, "no temporary file is left by a close in a write");
    const fs::path hp = path_of(dir, huge.h);
    expect(!fs::exists(hp) || fs::file_size(hp) == tc::kHeaderBytes + huge.h.payload_bytes, "the file is whole or not there");

    if (failures) return 1;
    std::printf("tex_cache store: all passed\n");
    return 0;
}
