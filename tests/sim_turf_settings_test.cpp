// SPDX-License-Identifier: GPL-3.0-or-later
// The per-area simulated-turf settings over a sparse stand-in for the guest
// window, without Vulkan or the game.
#define NOMINMAX
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include "vk_api.h"

namespace mkwvk {
static uint8_t* memory;
static int64_t clock_ns;
static int perf_calls;
static std::filesystem::path fixture;
static std::string test_area;

static uint8_t* mock_base() { return memory; }
static uint64_t mock_size() { return 0x85000000ull; }
static int64_t mock_now() { return clock_ns; }
static const char* mock_perf(char* out, int size, int64_t[5], float[5], int* has_pose) {
    ++perf_calls;
    std::snprintf(out, size, "%s", test_area.c_str());
    *has_pose = 0;
    return "fixture";
}
static MkwVkHost mock;
const MkwVkHost* host = &mock;
std::string options_path() {
    const auto path = (fixture / "longshot_options.ini").u8string();
    return {reinterpret_cast<const char*>(path.data()), path.size()};
}
void logf(const char*, ...) {}
void menu_redraw() {}
} // namespace mkwvk

#include "menu/sim_turf_settings.h"

namespace {
using namespace mkwvk;
using namespace mkwvk::sim_turf_settings;

template<class T> void put(uint64_t at, T value) { std::memcpy(memory + at, &value, sizeof value); }
template<class T> T get(uint64_t at) {
    T value{};
    assert(read(at, value));
    return value;
}

void scene_data(uint64_t address, float start, float density, int blades, float far_power) {
    put(address, vtable);
    put(address + 8, address + 1);
    put(address + 0x7c, start);
    put(address + 0x68, density);
    put(address + 0x70, blades);
    put(address + 0x6c, far_power);
    for (const auto& field : fields) put(address + field.flag, uint8_t{1});
}

void load(uint64_t address, const char* area) {
    put<uint64_t>(0x14150, address);
    test_area = area;
    for (int i = 0; i < 5; ++i) {
        clock_ns += 250'000'000;
        tick(clock_ns);
    }
    assert(ready);
}

std::string config_text() {
    std::ifstream in(config_path());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_config(const char* text) {
    std::ofstream out(config_path(), std::ios::trunc);
    out << text;
    assert(!!out);
}
} // namespace

int main(int argc, char** argv) {
    assert(argc == 2);
    using namespace mkwvk;
    using namespace mkwvk::sim_turf_settings;
    fixture = std::filesystem::path(argv[1]) / std::filesystem::path(u8"sim-turf-測試");
    assert(std::filesystem::create_directories(fixture));
    assert(!std::filesystem::exists(config_path()));
    write_config("version 1\n"
                 "global 1 10 20 10 10\n"
                 "area \"Market_Adult (adult)\" 2 0 300 0 0\n"
                 "area \"LegacyRaw_Adult (adult)\" 7 1000 500 4 0\n"
                 "area \"LegacyMax_Adult (adult)\" 1 2000 1 0 0\n");
    load_config();
    assert(selected_preset == custom_preset && legacy_global && multipliers[1] == 20);

    mock.guest_base = mock_base;
    mock.guest_size = mock_size;
    mock.now_ns = mock_now;
    mock.perf_info = mock_perf;
#ifdef _WIN32
    memory = static_cast<uint8_t*>(VirtualAlloc(nullptr, mock_size(), MEM_RESERVE, PAGE_READWRITE));
    assert(memory);
    assert(VirtualAlloc(memory + 0x10000, 0x10000, MEM_COMMIT, PAGE_READWRITE));
    assert(VirtualAlloc(memory + 0x84e42000, 4096, MEM_COMMIT, PAGE_READWRITE));
#else
    void* reserved = mmap(nullptr, mock_size(), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(reserved != MAP_FAILED);
    memory = static_cast<uint8_t*>(reserved);
    assert(mprotect(memory + 0x10000, 0x10000, PROT_READ | PROT_WRITE) == 0);
    assert(mprotect(memory + 0x84e42000, 4096, PROT_READ | PROT_WRITE) == 0);
#endif
    put<uint64_t>(0x84e42540, 0x10000);
    put<uint64_t>(0x100f0, 0x11000);
    put<uint64_t>(0x13a90, 0x14000);
    put<float>(0x1014c, NAN);
    put<float>(0x10150, NAN);

    constexpr uint64_t field = 0x18000, market = 0x19000, parent = 0x1a000, legacy = 0x1c000, legacy_raw = 0x1d000;
    scene_data(field, 20.0f, 100.0f, 24, 0.8f);
    scene_data(market, 8.0f, 200.0f, 2, 0.0f);
    scene_data(parent, 8.0f, 200.0f, 2, 2.0f);
    scene_data(legacy, 20.0f, 100.0f, 24, 0.8f);
    scene_data(legacy_raw, 20.0f, 100.0f, 24, 0.8f);
    put(market + 0xb1, uint8_t{0});
    put<uint64_t>(market + 0x10, 1);
    put<uint64_t>(market + 0x18, 0x1b000);
    put<uint64_t>(0x1b000, parent);
    put<uint32_t>(market + 0x20, 1);
    put<uint32_t>(0x1b000 + 0xc, 1);

    // Version-one density multipliers divide the installed raw field. Their
    // direct-percentage display is therefore inverted, and editing another row
    // must preserve that live density. The resulting v2 file reloads the same.
    load(legacy, "LegacyGlobal_Adult (adult)");
    assert(values[1] == 50 && get<float>(legacy + 0x68) == 50.0f);
    values[2] = 36;
    area_changed(2);
    assert(get<float>(legacy + 0x68) == 50.0f && get<int>(legacy + 0x70) == 36);
    assert(std::isnan(get<float>(0x1014c)) && std::isnan(get<float>(0x10150)));
    flush_config();
    assert(config_text().find("version 2") != std::string::npos);
    global = 0;
    multipliers = {one, one, one, one};
    values = {};
    endpoint = stock_endpoint;
    selected_preset = game_preset;
    presets.clear();
    legacy_presets.clear();
    legacy_global = false;
    load_config();
    assert(selected_preset == custom_preset && legacy_global && multipliers[1] == 20);
    display_values();
    apply();
    assert(values[1] == 50 && get<float>(legacy + 0x68) == 50.0f && get<int>(legacy + 0x70) == 36);

    // Version-one per-area values remain exact until that particular row is
    // edited, even when the old value is outside the new control's choices.
    global = 0;
    mode_changed();
    load(legacy_raw, "LegacyRaw_Adult (adult)");
    assert(values[0] == 640 && values[1] == 200 && values[2] == 12);
    assert(get<float>(legacy_raw + 0x7c) == 100.0f);
    assert(get<float>(legacy_raw + 0x68) == 500.0f && get<int>(legacy_raw + 0x70) == 4);
    assert(legacy_presets.at("LegacyRaw_Adult (adult)").changed == 7 && !presets.contains("LegacyRaw_Adult (adult)"));
    values[1] = 150;
    area_changed(1);
    assert(get<float>(legacy_raw + 0x68) == 150.0f && get<int>(legacy_raw + 0x70) == 4);
    assert(get<float>(legacy_raw + 0x7c) == 100.0f);
    assert(legacy_presets.at("LegacyRaw_Adult (adult)").changed == 5);
    values[2] = 36;
    area_changed(2);
    assert(get<float>(legacy_raw + 0x68) == 150.0f && get<int>(legacy_raw + 0x70) == 36);
    assert(legacy_presets.at("LegacyRaw_Adult (adult)").changed == 1);
    flush_config();
    legacy_presets.clear();
    presets.clear();
    load_config();
    display_values();
    apply();
    assert(get<float>(legacy_raw + 0x7c) == 100.0f);
    assert(legacy_presets.at("LegacyMax_Adult (adult)").values[0] == 2000);
    values[0] = 300;
    area_changed(0);
    assert(get<float>(legacy_raw + 0x7c) == 30.0f);
    assert(!legacy_presets.contains("LegacyRaw_Adult (adult)"));

    selected_preset = game_preset;
    preset_changed();
    load(field, "HyruleField_Adult (adult)");
    assert((values == std::array<int, 4>{200, 100, 24, 80}));
    assert(endpoint == 650 && selected_preset == game_preset && std::isnan(get<float>(0x1014c)) && std::isnan(get<float>(0x10150)));
    const int default_sample_calls = perf_calls;
    clock_ns += 250'000'000;
    tick(clock_ns);
    assert(perf_calls == default_sample_calls + 1);

    // Named presets are global transformations of each area's installed profile.
    selected_preset = low_preset;
    preset_changed();
    assert(get<float>(field + 0x7c) == 20.0f && get<float>(field + 0x68) == 25.0f);
    assert(get<int>(field + 0x70) == 24 && get<float>(field + 0x6c) == 1.0f);
    assert(values[1] == 25 && endpoint == 650 && std::isnan(get<float>(0x1014c)) && std::isnan(get<float>(0x10150)));

    selected_preset = high_preset;
    preset_changed();
    assert(get<float>(field + 0x7c) == 80.0f && get<float>(field + 0x68) == 200.0f);
    assert(get<int>(field + 0x70) == 24 && get<float>(field + 0x6c) == 1.0f);
    assert(endpoint == 975 && get<float>(0x1014c) == 80.0f && get<float>(0x10150) == 97.5f);
    put<float>(0x1014c, NAN);
    put<float>(0x10150, NAN);
    clock_ns += 250'000'000;
    tick(clock_ns);
    assert(get<float>(0x1014c) == 80.0f && get<float>(0x10150) == 97.5f);

    selected_preset = highest_preset;
    preset_changed();
    assert(get<float>(field + 0x7c) == 129.0f && get<float>(field + 0x68) == 100.0f);
    assert(get<int>(field + 0x70) == 36 && endpoint == 1300 && get<float>(0x1014c) == 129.0f && get<float>(0x10150) == 130.0f);

    selected_preset = extreme_preset;
    preset_changed();
    assert(get<float>(field + 0x7c) == 109.5f && get<float>(field + 0x68) == 50.0f);
    assert(get<int>(field + 0x70) == 24 && get<float>(field + 0x6c) == 0.5f);
    assert(endpoint == 1105 && get<float>(0x1014c) == 109.5f && get<float>(0x10150) == 110.5f);

    selected_preset = off_preset;
    preset_changed();
    assert(get<float>(field + 0x7c) == 0.0f && get<float>(field + 0x68) == 100.0f);
    assert(get<int>(field + 0x70) == 24 && get<float>(field + 0x6c) == 0.8f);

    selected_preset = game_preset;
    preset_changed();
    assert(get<float>(field + 0x7c) == 20.0f && get<float>(field + 0x68) == 100.0f);
    assert(get<int>(field + 0x70) == 24 && get<float>(field + 0x6c) == 0.8f);
    assert(std::isnan(get<float>(0x1014c)) && std::isnan(get<float>(0x10150)));

    // Any manual value makes a per-area Custom preset. The range callbacks
    // preserve a 1.0-unit gap at both limits.
    values[0] = 2000;
    area_changed(0);
    assert(selected_preset == custom_preset && values[0] == 1990 && endpoint == 2000);
    assert(get<float>(field + 0x7c) == 199.0f && get<float>(0x1014c) == 199.0f && get<float>(0x10150) == 200.0f);
    endpoint = 100;
    endpoint_changed();
    assert(values[0] == 90 && get<float>(field + 0x7c) == 9.0f && get<float>(0x1014c) == 9.0f && get<float>(0x10150) == 10.0f);
    values[1] = 200;
    area_changed(1);
    values[2] = 36;
    area_changed(2);
    flush_config();
    assert(get<float>(field + 0x68) == 200.0f && get<int>(field + 0x70) == 36);
    assert(!config_dirty && config_text().find("version 2") != std::string::npos);
    assert(config_text().find("HyruleField_Adult") != std::string::npos);

    // The v1 Market record migrates from raw 300 to 150% once its installed
    // baseline is known. A density-only edit must not snap stock blades from 2
    // to 12 or enable the paired range override.
    selected_preset = custom_preset;
    preset_changed();
    load(market, "Market_Adult (adult)");
    assert(values[1] == 150 && get<float>(market + 0x68) == 300.0f);
    assert(get<int>(market + 0x70) == 2 && std::isnan(get<float>(0x1014c)) && std::isnan(get<float>(0x10150)));
    selected_preset = game_preset;
    preset_changed();
    values[1] = 150;
    area_changed(1);
    assert(presets.at("Market_Adult (adult)").changed == (1u << 1));
    assert(get<float>(market + 0x68) == 300.0f && get<int>(market + 0x70) == 2);
    assert(std::isnan(get<float>(0x1014c)) && std::isnan(get<float>(0x10150)));

    // The named selection follows the player between areas and uses the new
    // area's stock values.
    selected_preset = high_preset;
    preset_changed();
    assert(get<float>(market + 0x7c) == 32.0f && get<float>(market + 0x68) == 400.0f);
    assert(get<int>(market + 0x70) == 24 && get<float>(market + 0x6c) == 1.0f);
    assert(endpoint == 975 && get<float>(0x1014c) == 32.0f && get<float>(0x10150) == 97.5f);

    // Starting from a named preset keeps its other active fields when one row
    // becomes Custom.
    values[1] = 150;
    area_changed(1);
    assert(get<float>(market + 0x7c) == 32.0f && get<float>(market + 0x68) == 300.0f);
    assert(get<int>(market + 0x70) == 24 && get<float>(market + 0x6c) == 1.0f);
    assert(endpoint == 975 && get<float>(0x1014c) == 32.0f && get<float>(0x10150) == 97.5f);

    // A failed atomic reset keeps both the saved edit and the live values; a
    // successful one restores the install.
    values[2] = 36;
    area_changed(2);
    flush_config();
    assert(can_reset_area() && get<int>(market + 0x70) == 36);
    const auto before_reset = config_text();
    auto blocked_temp = config_path();
#ifdef _WIN32
    blocked_temp += L".tmp." + std::to_wstring(GetCurrentProcessId());
#else
    blocked_temp += ".tmp." + std::to_string((long long)getpid());
#endif
    assert(std::filesystem::create_directory(blocked_temp));
    reset_area();
    assert(save_failed && can_reset_area() && config_text() == before_reset);
    assert(get<int>(market + 0x70) == 36);
    // (the failed save removes its temp path: std::filesystem::remove takes the empty directory with it, DeleteFileW does not)
    assert(!std::filesystem::exists(blocked_temp) || std::filesystem::remove(blocked_temp));
    reset_area();
    assert(!save_failed && !can_reset_area());
    assert(get<int>(market + 0x70) == 2 && get<uint8_t>(market + 0xb1) == 0);

    // Returning to the first area reapplies its Custom edit, not Market's values.
    load(field, "HyruleField_Adult (adult)");
    assert(get<float>(field + 0x7c) == 9.0f && get<int>(field + 0x70) == 36);
    load(market, "Market_Adult (adult)");
    assert(get<int>(market + 0x70) == 2 && !can_reset_area());
#ifdef _WIN32
    assert(VirtualFree(memory, 0, MEM_RELEASE));
#else
    assert(munmap(memory, mock_size()) == 0);
#endif
    std::puts("PASS: global simulated-turf presets, Custom ranges, inheritance, "
              "persistence and reset rollback");
}
