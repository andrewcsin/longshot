// (longshot) The GPU's clock on the Steam Deck (vk_gpu_clock.h; why and when: gpu_clock.h).
//
// The device's render node (VK_EXT_physical_device_drm: /dev/dri/renderD<minor>) is opened once more, beside the driver's own
// file, and an amdgpu context is made on it with DRM_IOCTL_AMDGPU_CTX (AMDGPU_CTX_OP_ALLOC_CTX). That context asks for the
// stable power state (AMDGPU_CTX_OP_SET_STABLE_PSTATE), which the driver applies to the whole device. The file stays open
// until the process ends: then the driver frees the context and puts back the level it found (auto), whether the game closed
// or crashed. Nothing is submitted on the context. The level is read from sysfs first (/sys/dev/char/<major>:<minor>/device/
// power_dpm_force_performance_level, readable by every user), so that a level someone chose is left alone. On the Steam Deck
// by default (the device policy's gpu_clock_adapt), elsewhere only when RX_VK_GPU_CLOCK asks for it (gpu_clock.h looked_at,
// choose): there, unset, nothing is opened or read. RX_VK_GPU_CLOCK=adaptive: the same context changes the state as gpu_clock.h's Adapt says, on a thread of
// its own (adapt_start).
#include "vk_gpu_clock.h"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <thread>

#ifdef __linux__
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#endif

#include "gpu_clock.h"
#include "settings/settings.h"   // (settings_start: gpu_clock)
#include "setting_text.h"
#include "vk_internal.h"

namespace mkwvk {

std::atomic<bool> gpu_clock_adapting{false};
std::atomic<int64_t> gpu_clock_wait_ns{0};

#ifdef __linux__
namespace {

// The amdgpu context ioctl as the kernel's include/uapi/drm/amdgpu_drm.h has it (union drm_amdgpu_ctx, DRM_IOCTL_AMDGPU_CTX),
// written out so that the build needs neither libdrm nor the kernel's headers; tests/test_gpu_clock.py compares it with the
// system's header where there is one
struct CtxIn {
    uint32_t op, flags, ctx_id;
    int32_t priority;
};
union CtxOut {
    struct {
        uint32_t ctx_id, pad;
    } alloc;
    struct {
        uint64_t flags;
        uint32_t hangs, reset_status;
    } state;
    struct {
        uint32_t flags, pad;
    } pstate;
};
union Ctx {
    CtxIn in;
    CtxOut out;
};
static_assert(sizeof(Ctx) == 16, "union drm_amdgpu_ctx is 16 bytes");
constexpr uint32_t kOpAllocCtx = 1;          // (AMDGPU_CTX_OP_ALLOC_CTX)
constexpr uint32_t kOpSetStablePstate = 6;   // (AMDGPU_CTX_OP_SET_STABLE_PSTATE)
// (DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_CTX, union drm_amdgpu_ctx): DRM_IOCTL_BASE 'd', DRM_COMMAND_BASE 0x40, DRM_AMDGPU_CTX 2)
const unsigned long kIoctlAmdgpuCtx = _IOWR('d', 0x40 + 0x02, Ctx);

bool read_line(const char* path, char* out, size_t n) {
    FILE* f = fopen(path, "r");
    if (!f) return false;
    const bool ok = fgets(out, (int)n, f) != nullptr;
    fclose(f);
    if (ok) out[strcspn(out, "\r\n")] = 0;
    return ok;
}

// (RX_VK_GPU_CLOCK=adaptive) The rule's thread (gpu_clock.h Adapt): a tick every half second, and a change of state asked
// here, as each takes the driver 5-11 ms (the Deck OLED, 2026-12-07: standard and peak in turn on one context), so that no
// frame of the game waits for it. The power level is read before each change: a level someone set meanwhile (SteamOS's GPU
// clock, a tool's write to power_dpm_force_performance_level, which takes over from the context) ends the adapting, and the
// clocks stay theirs. What it cannot tell: a write of the very level held, and one between the read and the change (the
// driver says nothing of who set its level, and has no change-if; the start's read of auto has the same window, as the
// held states' does); on a kernel without amdgpu's fix to its context's teardown (stable kernels got it in 2026), the context's end
// gives back auto over a level someone wrote meanwhile, as with a held state. A change the driver refused may be
// part made (the Deck's driver sets the GPU's clock limits before the CPU's, and keeps the level it had): it ends the
// adapting with the clocks as the driver left them, as a held state's refused start does, since a request for that
// same level again is answered without a change. The thread lasts as long as the process, as the file does; with no
// thread, the standard state stays
void adapt_start(int fd, uint32_t id, const char* path, unsigned start) {
    gpu_clock_adapting.store(true, std::memory_order_relaxed);
    std::array<char, 96> level_path{};   // (no allocation before the try below: the renderer's new_handler ends the game)
    snprintf(level_path.data(), level_path.size(), "%s", path);
    try {
    std::thread([fd, id, level_path, start] {
        const auto now_ns = [] {
            return (int64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count();
        };
        gpu_clock::Adapt a;
        a.state = start;
        a.change(start, now_ns());
        int changes = 0;
        bool unread = false;   // (a read of the level failed: said once)
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const gpu_clock::Adapt before = a;
            const unsigned held = a.state;
            const unsigned want = a.step(now_ns(), gpu_clock_wait_ns.load(std::memory_order_relaxed));
            if (want == held) continue;
            char level[48] = "";
            if (!read_line(level_path.data(), level, sizeof level)) {
                // (not read now, a GPU asleep say: no change; the rule as it was before this tick, its looks begun again)
                if (!unread)
                    logf("vk: GPU clock: adaptive: the power level could not be read; the %s state stays until it can be",
                         gpu_clock::name(held));
                unread = true;
                a.not_made(before);
                continue;
            }
            const char* ours = held == gpu_clock::PEAK ? "profile_peak" : "profile_standard";
            if (strcmp(level, ours)) {
                logf("vk: GPU clock: adaptive ends: the power level is %s, not the %s state it held (set by someone else): it "
                     "stays theirs", level, gpu_clock::name(held));
                break;
            }
            Ctx q{};
            q.in.op = kOpSetStablePstate, q.in.ctx_id = id, q.in.flags = want;
            if (ioctl(fd, kIoctlAmdgpuCtx, &q) != 0) {
                logf("vk: GPU clock: adaptive ends: amdgpu refused the %s power state (%s); its level stays %s, the clocks as "
                     "the driver left them", gpu_clock::name(want), strerror(errno), gpu_clock::name(held));
                break;
            }
            a.applied(now_ns());   // (the hold and the settling from the change itself, however late it came)
            ++changes;
            if (want == gpu_clock::PEAK)
                logf("vk: GPU clock: adaptive: peak (the game waited for the GPU %.1f%% of its last look at the standard state; the "
                     "standard tried again in %.0f s), change %d", a.share * 100, a.hold / 1e9, changes);
            else
                logf("vk: GPU clock: adaptive: standard (tried after %.0f s at the peak), change %d", a.hold / 1e9, changes);
        }
        gpu_clock_adapting.store(false, std::memory_order_relaxed);
    }).detach();
    } catch (const std::exception& e) {   // (std::system_error: no thread to be had, at a task limit)
        gpu_clock_adapting.store(false, std::memory_order_relaxed);
        logf("vk: GPU clock: adaptive ends: no thread for it (%s); the standard state stays", e.what());
    }
}

} // namespace

void gpu_clock_device_created(bool drm) {
    const VkPhysicalDeviceProperties& p = dev.props;
    gpu_clock::Facts f;
    f.amd = p.vendorID == 0x1002;
    f.deck = gpu_clock::steam_deck(p.deviceName, getenv("SteamDeck"), p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
    f.auto_adapt = dev.policy.gpu_clock_adapt;   // (device_policy.h: the Deck's own APU, on Linux)
    // (the gpu_clock setting, RX_VK_GPU_CLOCK, as the switch's text: Auto none, Off "0", Peak "peak", Standard "standard",
    // Adaptive "adaptive")
    f.env = setting_word(settings_start().gpu_clock, {nullptr, "0", "peak", "standard", "adaptive"});
    if (!gpu_clock::looked_at(f)) return;   // (no line: not the Deck and not asked, =0, or another vendor, with no such state)
    VkPhysicalDeviceDrmPropertiesEXT node{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT};
    if (drm) {
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        p2.pNext = &node;
        vkGetPhysicalDeviceProperties2(dev.physical, &p2);
    }
    if (!node.hasRender) {
        logf("vk: GPU clock: the driver's own (the device's render node is not known: no VK_EXT_physical_device_drm)");
        return;
    }
    char path[96], level[48] = "";
    snprintf(path, sizeof path, "/sys/dev/char/%lld:%lld/device/power_dpm_force_performance_level", (long long)node.renderMajor,
             (long long)node.renderMinor);
    f.level = read_line(path, level, sizeof level) ? level : nullptr;
    f.render_thread = replay_render_thread_on();   // (vk_internal.h; decided once, from the settings)
    const gpu_clock::Choice c = gpu_clock::choose(f);
    if (c.pstate == gpu_clock::NONE) {
        logf("vk: GPU clock: the driver's own: %s (the power level: %s)", c.why, f.level ? level : "not read");
        return;
    }
    char node_path[48];
    snprintf(node_path, sizeof node_path, "/dev/dri/renderD%lld", (long long)node.renderMinor);
    const int fd = open(node_path, O_RDWR | O_CLOEXEC);
    struct stat st{};
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISCHR(st.st_mode) ||
        st.st_rdev != makedev((unsigned)node.renderMajor, (unsigned)node.renderMinor)) {
        logf("vk: GPU clock: the driver's own: %s is not the device's render node (%s)", node_path, fd < 0 ? strerror(errno) : "");
        if (fd >= 0) close(fd);
        return;
    }
    Ctx a{};
    a.in.op = kOpAllocCtx;
    if (ioctl(fd, kIoctlAmdgpuCtx, &a) != 0) {
        logf("vk: GPU clock: the driver's own: no amdgpu context on %s (%s)", node_path, strerror(errno));
        close(fd);
        return;
    }
    const uint32_t id = a.out.alloc.ctx_id;
    a = Ctx{};
    a.in.op = kOpSetStablePstate, a.in.ctx_id = id, a.in.flags = c.pstate;
    if (ioctl(fd, kIoctlAmdgpuCtx, &a) != 0) {
        logf("vk: GPU clock: the driver's own: amdgpu refused the %s power state (%s)", gpu_clock::name(c.pstate), strerror(errno));
        close(fd);   // (the context with it)
        return;
    }
    // (fd stays open, and the context on it, until the process ends: the driver then puts the level back)
    char now[48] = "";
    read_line(path, now, sizeof now);
    logf("vk: GPU clock: amdgpu's %s power state held while the game runs%s (%s; the power level %s -> %s). RX_VK_GPU_CLOCK=0 "
         "leaves the clocks to the driver", gpu_clock::name(c.pstate), c.adapt ? ", then the peak where the game waits for the GPU" : "",
         c.why, f.level ? level : "not read", now[0] ? now : "not read");
    if (c.adapt) adapt_start(fd, id, path, c.pstate);
}

#else
void gpu_clock_device_created(bool) {}
#endif

} // namespace mkwvk
