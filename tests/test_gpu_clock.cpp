// gpu_clock (gpu/vk/gpu_clock.h): when the renderer holds amdgpu's stable power state. tests/test_gpu_clock.py
#include "../gpu/vk/gpu_clock.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

// (the numbers vk_gpu_clock.cpp writes out, as the kernel's header has them, where the system has that header)
#if defined(__linux__) && __has_include(<drm/amdgpu_drm.h>)
#include <drm/amdgpu_drm.h>
static_assert(gpu_clock::NONE == AMDGPU_CTX_STABLE_PSTATE_NONE && gpu_clock::STANDARD == AMDGPU_CTX_STABLE_PSTATE_STANDARD &&
                  gpu_clock::PEAK == AMDGPU_CTX_STABLE_PSTATE_PEAK,
              "gpu_clock's states are amdgpu's");
static_assert(AMDGPU_CTX_OP_ALLOC_CTX == 1 && AMDGPU_CTX_OP_SET_STABLE_PSTATE == 6, "vk_gpu_clock.cpp's ops");
static_assert(DRM_COMMAND_BASE == 0x40 && DRM_AMDGPU_CTX == 0x02 && DRM_IOCTL_BASE == 'd', "vk_gpu_clock.cpp's ioctl number");
static_assert(sizeof(union drm_amdgpu_ctx) == 16, "vk_gpu_clock.cpp's Ctx");
#define HAVE_AMDGPU_HEADER 1
#endif

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        failures++;
    }
}

int main() {
    using namespace gpu_clock;
    expect(steam_deck("AMD Custom GPU 0405 (RADV VANGOGH)", nullptr), "the Deck LCD by its name");
    expect(steam_deck("AMD Custom GPU 0932 (RADV VANGOGH)", nullptr), "the Deck OLED by its name");
    expect(steam_deck("AMD Radeon 780M (RADV PHOENIX)", "1"), "SteamOS's SteamDeck=1");
    expect(!steam_deck("AMD Radeon 780M (RADV PHOENIX)", "0") && !steam_deck("AMD Radeon 780M (RADV PHOENIX)", nullptr),
           "another APU is not the Deck");

    Facts deck;
    deck.amd = true, deck.deck = true, deck.level = "auto";
    expect(choose(deck).pstate == PEAK, "the Deck, its level auto: the peak");

    Facts chosen = deck;
    for (const char* level : {"manual", "high", "low", "profile_standard", "profile_peak", "profile_min_sclk"}) {
        chosen.level = level;
        expect(choose(chosen).pstate == NONE, "the Deck with a level someone chose: left alone");
    }
    chosen.level = nullptr;
    expect(choose(chosen).pstate == NONE, "the Deck, its level unread: left alone");

    Facts apu;
    apu.amd = true, apu.level = "auto";
    expect(choose(apu).pstate == NONE, "another AMD GPU: not measured, left to the driver");

    Facts off = deck;
    for (const char* e : {"0", "off"}) {
        off.env = e;
        expect(choose(off).pstate == NONE, "RX_VK_GPU_CLOCK=0 or off: the driver's own, on the Deck too");
    }

    Facts asked = apu;
    asked.env = "peak";
    expect(choose(asked).pstate == PEAK, "RX_VK_GPU_CLOCK=peak on another AMD GPU");
    asked.env = "standard";
    expect(choose(asked).pstate == STANDARD, "RX_VK_GPU_CLOCK=standard");
    asked.level = "manual", asked.env = "peak";
    expect(choose(asked).pstate == PEAK, "asked by name: whatever the level");
    asked.env = "1";
    expect(choose(asked).pstate == NONE, "a value it does not know: the driver's own");
    Facts empty = deck;
    empty.env = "";
    expect(choose(empty).pstate == PEAK, "an empty RX_VK_GPU_CLOCK is unset");

    Facts nvidia;
    nvidia.deck = false, nvidia.level = "auto", nvidia.env = "peak";
    expect(choose(nvidia).pstate == NONE, "not AMD: nothing, even asked");

    expect(!strcmp(name(PEAK), "peak") && !strcmp(name(STANDARD), "standard"), "the names for the log");

    if (failures) return EXIT_FAILURE;
#ifdef HAVE_AMDGPU_HEADER
    std::printf("gpu clock: all checks passed (the ioctl's numbers checked against <drm/amdgpu_drm.h>)\n");
#else
    std::printf("gpu clock: all checks passed (no <drm/amdgpu_drm.h> here: the ioctl's numbers not checked)\n");
#endif
    return EXIT_SUCCESS;
}
