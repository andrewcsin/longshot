#include "stream_prediction_file.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <chrono>
#include <iostream>
#include <thread>
#include <atomic>
using namespace stream_prediction;
static void require(bool condition, const char *why) {
    if (!condition)
        throw std::runtime_error(why);
}
static View pose(std::uint64_t scene, double time, float x, float z, float yaw = 0) {
    return {scene, time, x, 0, z, yaw, true};
}
static void train_route(Model &model, double &clock) {
    for (int lap = 0; lap < 6; ++lap) {
        model.update(pose(99, clock += .25, 0, 0));
        for (unsigned sample = 0; sample < 40; ++sample) {
            const float z = 1.25f * sample;
            model.update(pose(1, clock += .25, 0, z));
            model.observe(1000 + unsigned(z / 8));
            model.observe(7000);
        }
    }
}
static void test_held_out_route() {
    Model model;
    double clock = 0;
    train_route(model, clock);
    model.update(pose(99, clock += .25, 0, 0));
    unsigned predictions = 0, evaluations = 0;
    for (unsigned sample = 0; sample < 33; ++sample) {
        const float z = .6f + sample * 1.25f;
        model.update(pose(1, clock += .25, 1.5f, z, 3));
        if (sample && unsigned(z / 8) != unsigned((z + 6) / 8)) {
            const auto target = model.query(1000 + unsigned((z + 6) / 8));
            const auto unrelated = model.query(999999);
            predictions += target.learned && target.priority > unrelated.priority && target.priority > .02f;
            ++evaluations;
        }
        // Evaluation never feeds the target textures back to the model.
    }
    require(evaluations > 10 && predictions == evaluations, "held-out route prediction");
    std::cout << "held_out_route " << predictions << "/" << evaluations << "\n";
    model.update(pose(99, clock += .25, 0, 0));
    predictions = evaluations = 0;
    for (unsigned sample = 0; sample < 29; ++sample) {
        const float z = 43.4f - sample * 1.25f;
        model.update(pose(1, clock += .25, -.8f, z, -3));
        if (sample && unsigned(z / 8) != unsigned((z - 6) / 8)) {
            const auto target = model.query(1000 + unsigned((z - 6) / 8));
            predictions += target.learned && target.priority > .02f;
            ++evaluations;
        }
    }
    require(evaluations > 10 && predictions == evaluations, "held-out reverse route prediction");
    std::cout << "held_out_reverse_route " << predictions << "/" << evaluations << "\n";
}
static void test_held_out_pan() {
    Model model;
    double clock = 0;
    for (unsigned lap = 0; lap < 5; ++lap) {
        for (unsigned angle = 0; angle < 360; angle += 5) {
            const float yaw = float(angle) - 180;
            model.update(pose(2, clock += .25, 4, 4, yaw));
            model.observe(2000 + unsigned((yaw + 180) / 22.5f));
        }
    }
    model.update(pose(2, clock += .25, 4, 4, 170));
    model.update(pose(2, clock += .25, 4, 4, -170));
    const auto velocity = model.motion();
    require(velocity.valid && std::abs(velocity.x) < .001f && std::abs(velocity.z) < .001f,
            "stationary pan invented movement");
    require(velocity.yaw_degrees_per_second > 0 && velocity.yaw_degrees_per_second < 200, "bearing wrap went long way");
    const auto predicted = model.query(2000 + 3); // -112.5 to -90 degrees lies ahead of the wrapped pan.
    require(predicted.learned && predicted.priority > .01f, "held-out wrapped pan prediction");
}
static void test_reset_and_retention() {
    Model model;
    model.update(pose(1, 1, 0, 0));
    model.observe(42);
    require(model.retain(42) && model.query(42).recent, "real use not protected");
    model.update(pose(1, 1.25, 0, 1.25));
    model.observe(43);
    require(model.motion().valid && model.motion().z > 4, "4Hz walking velocity");
    model.update(pose(1, 1.375, 0, 1.25, 5));
    require(std::abs(model.motion().z) < .001f && model.motion().yaw_degrees_per_second > 0,
            "stopped pan kept walking ahead");
    require(!model.update(pose(1, 1.5, 100, 100)), "teleport not reset");
    require(!model.retain(42) && !model.motion().valid, "teleport retained stale motion");
    model.observe(55);
    require(!model.update(pose(2, 1.75, 100, 100)) && !model.retain(55), "scene change retained old textures");
    model.observe(66);
    require(!model.update(pose(2, 10, 100, 100)) && !model.retain(66), "sample gap retained old textures");
    require(!model.update(pose(2, 9, 100, 100)), "backward time not reset");
    model.update(pose(2, 9.25, 100, 101.25));
    model.observe(77);
    const auto bins = model.bin_count();
    require(model.update(pose(2, 9.25, 100, 101.25)) && bins == model.bin_count(), "duplicate pose gained visits");
    model.update(pose(2, 9.5, 100, 102.5));
    View invalid = pose(2, 9.75, 100, 102.5);
    invalid.x = std::numeric_limits<float>::quiet_NaN();
    require(!model.update(invalid) && !model.retain(77), "invalid pose not cleared");
    Model turn;
    turn.update(pose(7, 1, 0, 0));
    turn.observe(88);
    for (int i = 1; i <= 14; ++i)
        turn.update(pose(7, 1 + i * .25, 0, i * 1.25f));
    require(!turn.retain(88), "ordinary retention failed to expire");
    turn.update(pose(7, 4.75, 0, 16.25f, 180));
    require(turn.retain(88), "U-turn failed to protect recently crossed textures");
}
static void fix_crc(std::vector<std::uint8_t> &bytes) {
    const auto crc = detail::crc32(std::span<const std::uint8_t>(bytes).subspan(detail::header_bytes));
    for (unsigned i = 0; i < 4; ++i)
        bytes[36 + i] = std::uint8_t(crc >> (8 * i));
}
static void test_codec() {
    Model model;
    double clock = 0;
    train_route(model, clock);
    const auto bytes = model.encode();
    require(bytes.size() <= detail::max_file_bytes, "cache exceeds file bound");
    Model loaded;
    require(loaded.decode(bytes), "valid cache refused");
    require(loaded.encode() == bytes && loaded.bin_count() == model.bin_count(), "cache round trip changed history");
    loaded.update(pose(1, clock += .25, 1, 12, 2));
    require(loaded.query(1001).learned && !loaded.retain(7000), "runtime retention persisted across load");
    const auto stable = loaded.encode();
    for (std::size_t size = 0; size < bytes.size(); ++size) {
        require(!loaded.decode(std::span<const std::uint8_t>(bytes).first(size)), "truncated cache accepted");
    }
    require(loaded.encode() == stable && loaded.query(1001).learned, "failed load changed active state");
    for (std::size_t at = 0; at < bytes.size(); ++at) {
        auto corrupt = bytes;
        corrupt[at] ^= 0x40;
        require(!loaded.decode(corrupt), "corrupt cache accepted");
    }
    auto extra = bytes;
    extra.push_back(0);
    require(!loaded.decode(extra), "trailing cache data accepted");
    auto version = bytes;
    version[8] = 2;
    require(!loaded.decode(version), "future version accepted");
    auto reserved = bytes;
    reserved[44] = 1;
    require(!loaded.decode(reserved), "header reserved bytes ignored");
    auto zero_scene = bytes;
    for (unsigned i = 0; i < 8; ++i)
        zero_scene[detail::header_bytes + i] = 0;
    fix_crc(zero_scene);
    require(!loaded.decode(zero_scene), "zero scene accepted with valid checksum");
    auto invalid_heading = bytes;
    invalid_heading[detail::header_bytes + 20] = 16;
    fix_crc(invalid_heading);
    require(!loaded.decode(invalid_heading), "invalid heading accepted with valid checksum");
    std::vector<std::uint8_t> huge(detail::max_file_bytes + 1);
    require(!loaded.decode(huge), "oversized file accepted");
    Config different;
    different.cell_metres = 16;
    Model other(different);
    require(!other.decode(bytes), "incompatible cells accepted");
}
static void test_bounds_and_frequency() {
    Config config;
    config.max_bins = 7;
    config.max_entries_per_bin = 5;
    config.max_recent = 9;
    Model model(config);
    double clock = 0;
    for (unsigned i = 0; i < 400; ++i) {
        model.update(pose(1 + i / 10, clock += .25, float(i * 8), 0, float(i % 16) * 22.5f));
        for (unsigned j = 0; j < 20; ++j)
            model.observe(1 + i * 20 + j);
        require(model.bin_count() <= 7 && model.entry_count() <= 35 && model.recent_count() <= 9,
                "runtime bound exceeded");
    }
    Model loaded(config);
    require(loaded.decode(model.encode()), "bounded cache does not reload");
    Config maximum;
    maximum.max_bins = 9999;
    maximum.max_entries_per_bin = 9999;
    maximum.max_recent = 9999;
    Model full(maximum);
    for (unsigned i = 0; i < 320; ++i) {
        full.update(pose(i + 1, (i + 1) * .25, float(i * 8), 0));
        for (unsigned sig = 1; sig <= 80; ++sig)
            full.observe(1000 + sig);
    }
    require(full.bin_count() == 256 && full.entry_count() == 256 * 64 && full.encode().size() <= detail::max_file_bytes,
            "maximum configured cache exceeded byte bound");
    Model full_loaded(maximum);
    require(full_loaded.decode(full.encode()), "full cache failed reload");
    Model frequent;
    for (unsigned i = 0; i < 10000; ++i) {
        frequent.update(pose(1, (i + 1) * .25, 4, 4));
        frequent.observe(22);
        frequent.observe(22);
        if (i % 8 == 0)
            frequent.observe(33);
    }
    require(frequent.query(22).probability > frequent.query(33).probability * 3, "visits/frequency or decay failed");
    Model decay;
    require(decay.decode(frequent.encode()), "decayed counts failed format bounds");
    Model tiny;
    tiny.update(pose(1, 0, 0, 0));
    tiny.update(pose(1, 1e-320, 0, 0));
    require(std::isfinite(tiny.motion().z) && std::isfinite(tiny.motion().yaw_degrees_per_second),
            "tiny time delta created nonfinite motion");
    require(!tiny.update(pose(1, 2e-320, 0, 1e-30f)), "tiny time delta bypassed speed reset");
    Model cold;
    require(!cold.query(1).learned && !cold.query(1).priority && !cold.retain(1), "cold state fabricated prediction");
    cold.update(pose(9, 1, 1, 1));
    require(!cold.query(1).learned, "unknown bin fabricated prediction");
}
static void test_suggest() {
    Model model;
    for (unsigned i = 0; i < 20; ++i) {
        model.update(pose(1, (i + 1) * .25, 4, 4));
        model.observe(10);
        if (!(i % 2))
            model.observe(20);
        if (!(i % 5))
            model.observe(30);
        if (!i)
            model.observe(40);
    }
    model.observe(20);
    model.observe(30);
    model.observe(40);
    const auto expected = [&](const Model &source) {
        std::vector<std::uint64_t> values{10, 20, 30, 40};
        std::sort(values.begin(), values.end(), [&](auto a, auto b) {
            const float x = source.query(a).probability, y = source.query(b).probability;
            return x != y ? x > y : a < b;
        });
        return values;
    };
    std::vector<std::uint64_t> wanted{999999};
    model.suggest(wanted, 2);
    auto top = expected(model);
    top.resize(2);
    require(wanted == top, "suggest top-K differs from query");
    model.suggest(wanted, 2, [](std::uint64_t signature) { return signature != 10 && signature != 20; });
    require(wanted == std::vector<std::uint64_t>({30, 40}),
            "residency-filtered suggestions failed to fill requested top-K");
    Model reopened;
    require(reopened.decode(model.encode()), "suggest history reopen");
    reopened.update(pose(1, 100, 4, 4));
    reopened.suggest(wanted, 32);
    require(wanted == expected(reopened), "observed assets missing after residency-independent reopen");
    model.suggest(wanted, 0);
    require(wanted.empty(), "zero suggestion limit");
    Model ties;
    ties.update(pose(2, 1, 4, 4));
    for (std::uint64_t value : {44, 11, 33, 22})
        ties.observe(value);
    ties.suggest(wanted, 32);
    require(wanted == std::vector<std::uint64_t>({11, 22, 33, 44}), "suggest tie order depends on hash iteration");
    Config small;
    small.max_entries_per_bin = 4;
    Model limited(small);
    limited.update(pose(2, 1, 4, 4));
    for (std::uint64_t value : {1, 2, 3, 4, 99})
        limited.observe(value);
    require(limited.retain(99) && !limited.query(99).learned, "test recent-only signature not recent-only");
    limited.suggest(wanted, 32);
    require(std::find(wanted.begin(), wanted.end(), 99) == wanted.end(),
            "recent-only signature leaked into learned list");
    Model wide;
    double clock = 0;
    unsigned signatures = 1;
    for (int x = -1; x <= 1; ++x)
        for (int z = -1; z <= 1; ++z)
            for (int angle = -1; angle <= 1; ++angle) {
                wide.update(pose(3, clock += .25, float(x * 8 + 4), float(z * 8 + 4), float(angle) * 22.5f));
                for (unsigned i = 0; i < 48; ++i)
                    wide.observe(signatures++);
            }
    wide.update(pose(3, clock += .25, 4, 4));
    wide.suggest(wanted, 1000000);
    require(wanted.size() == Model::max_suggestions, "suggest hard output bound");
    for (std::size_t i = 1; i < wanted.size(); ++i) {
        const auto a = wide.query(wanted[i - 1]).probability, b = wide.query(wanted[i]).probability;
        require(a > b || (a == b && wanted[i - 1] < wanted[i]), "suggest global ordering");
    }
    View invalid{};
    invalid.valid = false;
    wide.update(invalid);
    wide.suggest(wanted, 32);
    require(wanted.empty(), "stale suggestions after pose reset");
}

static void test_file(const std::filesystem::path &root) {
    std::filesystem::create_directories(root);
    const auto path = (root / "prediction.bin").string();
    Model model;
    model.update(pose(1, 1, 4, 4));
    model.observe(8);
    require(save_file_atomic(model, path) && !model.dirty(), "atomic first save");
    const auto first = model.encode();
    model.update(pose(1, 1.25, 4, 4));
    model.observe(9);
    require(save_file_atomic(model, path), "atomic replacement save");
    Model loaded;
    require(load_file(loaded, path) && loaded.encode() == model.encode(), "atomic saved bytes");
    model.update(pose(1, 1.5, 4, 4));
    model.observe(10);
    require(model.dirty(), "training did not dirty cache");
    require(!save_file_atomic(model, (root / "missing" / "bad.bin").string()) && model.dirty(),
            "failed save cleared dirty cache");
    require(load_file(loaded, path) && loaded.encode() != model.encode(), "failed save changed previous file");
    Model other;
    other.update(pose(3, 1, 4, 4));
    other.observe(44);
    const auto expected_a = model.encode(), expected_b = other.encode();
    std::atomic<bool> done{false};
    std::atomic<unsigned> bad_reads{0}, good_reads{0}, rejected_reads{0};
    require(save_file_atomic(model, path), "concurrent baseline save");
    std::thread reader([&] {
        while (!done.load()) {
            Model seen;
            if (!load_file(seen, path))
                ++rejected_reads;
            else {
                const auto state = seen.encode();
                if (state != expected_a && state != expected_b)
                    ++bad_reads;
                else
                    ++good_reads;
            }
        }
    });
    bool writes_ok = true;
    for (unsigned i = 0; i < 12; ++i) {
        if (!save_file_atomic((i & 1) ? model : other, path)) {
            writes_ok = false;
            break;
        }
        std::this_thread::yield();
    }
    done = true;
    reader.join();
    require(writes_ok, "concurrent replacement save");
    std::cout << "atomic_reader bad " << bad_reads << " good " << good_reads << " rejected " << rejected_reads << "\n";
    require(!bad_reads && good_reads, "reader saw partial atomic save");
    std::cout << "atomic_reader_complete_snapshots " << good_reads << "\n";
    const auto stable = loaded.encode();
    {
        std::ofstream bad(path, std::ios::binary | std::ios::trunc);
        bad << "LSP";
    }
    require(!load_file(loaded, path) && loaded.encode() == stable, "corrupt file changed model");
    for (const auto &p : std::filesystem::directory_iterator(root))
        require(p.path().filename() == "prediction.bin", "atomic save left scratch files");
}
int main(int argc, char **argv) {
    try {
        require(argc == 2, "give disk-backed artifact directory");
        test_held_out_route();
        test_held_out_pan();
        test_reset_and_retention();
        test_codec();
        test_bounds_and_frequency();
        test_suggest();
        test_file(argv[1]);
        std::cout << "PASS prediction routes, 4Hz motion, reset/retention, codec corruption, frequency decay, bounds, "
                     "atomic files\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << "FAIL " << e.what() << "\n";
        return 1;
    }
}
