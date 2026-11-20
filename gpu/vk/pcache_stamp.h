// (longshot) What the pipeline cache's files were made for (vk_draw.cpp's pcache_init), apart from Vulkan so that
// tests/test_pcache_stamp.py can run it.
//
// longshot_vk_pipelines.bin is checked against the GPU, the driver and the cache UUID only. A new translator (or a switch that changes
// what it makes) gives every program new SPIR-V: the program cache and the prepare record start over (program_cache_stamp), but
// the pipeline cache kept every older translator's pipelines, none of which can be hit again. It only grew: 2.4 GB after a
// few dozen test builds in one folder, read whole at every start and held by the driver, a working set of 18.7 GB in a field
// walk against 14.2 GB with a fresh file (the same build, the same walk). Now the stamp the files were made with is kept beside
// them in longshot_vk_pipelines.stamp, and files of another stamp are dropped before they are read.
//
// But a new translator gives most programs the same SPIR-V (99.6% of them between a stable and a nightly): dropping the file made
// every update a cold compile of every pipeline, hours on AMD, for pipelines the driver still had. So another translator's files
// are carried, within a bound: a cache that holds one translator's pipelines alone is always carried (none of it is dead weight
// yet), and the first carry records its size as the base (longshot_vk_pipelines.base); from then on, while the file holds
// pipelines no one hits again, it is carried only while it is at most kCarryGrowth of that base, and dropped past it (and the
// base with it: one translator's alone again). A translator change that rewrote much of the SPIR-V grows the file past the bound
// within a carry or two. A Vulkan pipeline cache cannot be pruned (no enumeration; vkMergePipelineCaches only adds), so the growth
// is bounded this way. The base file names the stamp it was written beside, and is not taken under another (a build from before
// it, which drops by the stamp alone, ran in between); it is a file of its own so that such a build reads the stamp file as ever.
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

namespace pcache_stamp {

inline const char* kStampFile = "longshot_vk_pipelines.stamp";
inline const char* kMainFile = "longshot_vk_pipelines.bin";
inline const char* kPlayPrefix = "longshot_vk_pipelines_play_";
inline const char* kBaseFile = "longshot_vk_pipelines.base";

/// How far the main file may have grown past its base and still be carried to another translator (3/2: half as large again)
constexpr uint64_t kCarryGrowthNum = 3, kCarryGrowthDen = 2;

/// The stamp kept in dir's stamp file; false: none (no file, or not 8 bytes)
inline bool read(const std::string& dir, uint64_t* stamp) {
    FILE* f = fopen((dir + kStampFile).c_str(), "rb");
    if (!f) return false;
    uint64_t v = 0;
    const bool ok = fread(&v, sizeof v, 1, f) == 1 && fgetc(f) == EOF;
    fclose(f);
    if (ok) *stamp = v;
    return ok;
}

/// stamp into dir's stamp file, through a .tmp renamed over it; whether it is in place
inline bool write(const std::string& dir, uint64_t stamp) {
    const std::string path = dir + kStampFile, tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(&stamp, sizeof stamp, 1, f) == 1;
    ok = fclose(f) == 0 && ok;
    std::error_code ec;
    if (ok) std::filesystem::rename(tmp, path, ec);
    return ok && !ec;
}

/// The base file: the main file's size at the first carry (bytes) and the stamp written beside it then (stamp). Taken only beside
/// that stamp (read_base: 0 otherwise, none known)
struct Base { uint64_t bytes = 0, stamp = 0; };
inline uint64_t read_base(const std::string& dir, uint64_t kept) {
    FILE* f = fopen((dir + kBaseFile).c_str(), "rb");
    if (!f) return 0;
    uint64_t v[2]{};
    const bool ok = fread(v, sizeof v, 1, f) == 1 && fgetc(f) == EOF;
    fclose(f);
    return ok && v[1] == kept ? v[0] : 0;
}

/// b into dir's base file (bytes 0: the file removed, none known); whether it is so
inline bool write_base(const std::string& dir, Base b) {
    const std::string path = dir + kBaseFile, tmp = path + ".tmp";
    std::error_code ec;
    if (!b.bytes) return std::filesystem::remove(path, ec) || !std::filesystem::exists(path, ec);
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    const uint64_t v[2] = {b.bytes, b.stamp};
    bool ok = fwrite(v, sizeof v, 1, f) == 1;
    ok = fclose(f) == 0 && ok;
    if (ok) std::filesystem::rename(tmp, path, ec);
    return ok && !ec;
}

/// What a start does with the cache's files. Keep: made for this stamp (or one `also` takes). Carry: another translator's, the
/// cache one translator's alone (base 0: no carry since it began with none), or the main file within kCarryGrowth of its base.
/// Drop: a folder from before the stamp file, or the main file grown past the carry's bound, or none to carry
enum class Verdict { Keep, Carry, Drop };
inline Verdict judge(bool have_stamp, uint64_t kept, uint64_t stamp, bool (*also)(uint64_t), uint64_t main_bytes, uint64_t base) {
    if (!have_stamp) return Verdict::Drop;
    if (kept == stamp || (also && also(kept))) return Verdict::Keep;
    if (!main_bytes) return Verdict::Drop;
    return !base || main_bytes * kCarryGrowthDen <= base * kCarryGrowthNum ? Verdict::Carry : Verdict::Drop;
}

/// Whether name is one of the pipeline cache's files: the main one, or a play file (longshot_vk_pipelines_play_<n>.bin, also .tmp)
inline bool is_cache_file(const std::string& name) {
    if (name == kMainFile || name == std::string(kMainFile) + ".tmp") return true;
    const std::string pre = kPlayPrefix;
    if (name.size() <= pre.size() || name.compare(0, pre.size(), pre)) return false;
    const std::string rest = name.substr(pre.size());
    const size_t dot = rest.find('.');
    if (dot == 0 || dot == std::string::npos || rest.substr(0, dot).find_first_not_of("0123456789") != std::string::npos) return false;
    const std::string ext = rest.substr(dot);
    return ext == ".bin" || ext == ".bin.tmp";
}

struct Dropped {
    size_t files = 0;
    uint64_t bytes = 0;
    bool carried = false;          // (another translator's files, kept: Verdict::Carry)
    uint64_t main = 0, base = 0;   // (the main file's size, and its base after the start: for the log)
};

/// The cache's files in dir judged (judge): kept as they are; carried to this stamp (the stamp file says `stamp`, the base the
/// main file's size if none is known, else as it was, beside `stamp`); or dropped, the stamp file then saying `stamp` and the
/// base gone (after the files: a start cut short in between finds a base beside another stamp, not taken). A stamp `also`
/// takes is kept too, as it is (vk_draw.cpp: the same translator under an earlier program cache format, pipelines_stamp_ok).
/// What went, and what was carried
inline Dropped check(const std::string& dir, uint64_t stamp, bool (*also)(uint64_t) = nullptr) {
    Dropped d;
    uint64_t kept = 0;
    const bool have = read(dir, &kept);
    std::error_code size_ec;
    const uintmax_t main = std::filesystem::file_size(dir + kMainFile, size_ec);
    d.main = size_ec ? 0 : (uint64_t)main;
    d.base = have ? read_base(dir, kept) : 0;
    const Verdict v = judge(have, kept, stamp, also, d.main, d.base);
    if (v == Verdict::Keep) return d;
    if (v == Verdict::Carry) {
        if (!d.base) d.base = d.main;   // (one translator's alone until now: its size)
        write_base(dir, Base{d.base, stamp});
        write(dir, stamp);
        d.carried = true;
        return d;
    }
    // (nothing here may throw: it runs at every start. The range-for's ++ throws on an error, and path::string() throws on
    // Windows for a name the code page cannot hold, so the iterator is stepped by increment(ec) and such a name, never one of
    // ours, is passed over)
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name;
        try {
            name = it->path().filename().string();
        } catch (...) {
            continue;
        }
        if (!is_cache_file(name)) continue;
        std::error_code ec2;
        const uint64_t size = it->file_size(ec2);
        const bool sized = !ec2;
        if (std::filesystem::remove(it->path(), ec2)) d.files++, d.bytes += sized ? size : 0;
    }
    write(dir, stamp);
    write_base(dir, Base{});
    d.base = 0;
    return d;
}

}   // namespace pcache_stamp
