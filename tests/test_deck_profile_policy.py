"""Compile the real Deck detection, startup log and precompile policies without a GPU."""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]


def definition(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    vk = ROOT / "gpu" / "vk"
    source = {name: (vk / name).read_text(encoding="utf-8")
              for name in ("vk_main.cpp", "vk_replay.cpp", "vk_draw.cpp")}
    functions = "\n".join(definition(source[file], marker) for file, marker in (
        ("vk_main.cpp", "bool deck_found("),
        ("vk_main.cpp", "bool handheld_found("),
        ("vk_replay.cpp", "bool recorder_profile_thread()"),
        ("vk_main.cpp", "void deck_profile_decide()"),
        ("vk_draw.cpp", "bool precompile_graphics_none()"),
    ))
    code = r'''
#include "gpu/vk/auto_settings.h"
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
const char* steam = nullptr;
const char* profile = nullptr;
const char* recorder = nullptr;
const char* parallel = nullptr;
const char* graphics = nullptr;
bool prepare = false;
const char* test_getenv(const char* name) {
    if (!strcmp(name, "SteamDeck")) return steam;
    if (!strcmp(name, "RX_VK_STEAM_DECK")) return profile;
    if (!strcmp(name, "RX_VK_RECORDER")) return recorder;
    if (!strcmp(name, "RX_VK_PARALLEL")) return parallel;
    if (!strcmp(name, "RX_VK_PRECOMPILE_GRAPHICS")) return graphics;
    return nullptr;
}
#define getenv test_getenv
enum { VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU = 1, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU = 2 };
struct VkPhysicalDeviceProperties { unsigned vendorID, deviceID; char deviceName[256]; int deviceType; };
namespace mkwvk {
struct { VkPhysicalDeviceProperties props{0x1002, 0x1435, "Authored Deck", VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU}; } dev;
struct { int threaded_rendering = 0; } opts;
bool deck_profile_now = false;
bool deck_profile_on() { return deck_profile_now; }
int menu_steam_deck() { return -1; }
bool env_on(const char*) { return prepare; }
std::string logs;
void logf(const char* fmt, ...) {
    char text[1024];
    va_list args; va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args); logs += text; logs += '\n';
}
namespace rec {
enum { THREAD = 3 };
int calls = 0;
bool parallel_configured() { return parallel && atoi(parallel) >= 2; }
bool set_unset_mode(int) { ++calls; return true; }
}
''' + functions + r'''
}
using namespace mkwvk;
void need(bool ok, const char* why) { if (!ok) { fprintf(stderr, "%s\n", why); exit(1); } }
int main() {
    VkPhysicalDeviceProperties other{0x1002, 0x1681, "Authored handheld", VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU};
    steam = "1";
    need(!deck_found(other) && handheld_found(other), "session flag must not enable the Deck-only profile");
    other.deviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    need(!deck_found(other) && !handheld_found(other), "a discrete GPU in a Deck-style session is not a handheld");
    steam = nullptr;
    need(!deck_found(other) && !handheld_found(other), "a non-Deck desktop must not enable either policy");
    need(deck_found(dev.props), "OLED APU detection");
    dev.props.deviceID = 0x163f;
    need(deck_found(dev.props), "LCD APU detection");
    deck_profile_decide();
    need(deck_profile_now && rec::calls == 1, "profile requests the recorder");
    need(logs.find("Frame generation 2x") == std::string::npos &&
         logs.find("no graphics pipelines kept ready") == std::string::npos, "startup advertises unapplied defaults");
    opts.threaded_rendering = 2;
    deck_profile_decide();
    need(rec::calls == 1 && logs.find("Threaded rendering is Off") != std::string::npos, "saved Off must win");
    opts.threaded_rendering = 0; parallel = "4";
    deck_profile_decide();
    need(rec::calls == 1, "parallel recording must not request a recorder thread");
    parallel = nullptr;
    graphics = "None"; need(precompile_graphics_none(), "mixed-case none");
    graphics = "NONE"; need(precompile_graphics_none(), "uppercase none");
    graphics = "ALL"; need(!precompile_graphics_none(), "uppercase all");
    graphics = "typo"; need(!precompile_graphics_none() && logs.find("not none or all") != std::string::npos,
                            "invalid policy must be diagnosed");
    graphics = "none"; prepare = true;
    need(!precompile_graphics_none(), "preparation still builds all pipelines");
    prepare = false; graphics = nullptr;
    need(precompile_graphics_none(), "Deck default");
    deck_profile_now = false;
    need(!precompile_graphics_none(), "non-Deck default");
    puts("Deck profile policies: passed");
}
'''
    with tempfile.TemporaryDirectory(prefix="deck-policy-") as temp:
        cpp = Path(temp) / "policy.cpp"
        exe = Path(temp) / "policy.exe"
        cpp.write_text(code, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT), str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
