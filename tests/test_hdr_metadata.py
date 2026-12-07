"""Exercise the native HDR metadata calls with a stub driver and a pending presenter frame."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdint>
#include <initializer_list>
#include <mutex>
#include <vector>

template<class T> T handle(uintptr_t n) { return reinterpret_cast<T>(n); }
struct QueueLock {
    bool held = false;
    void lock() { assert(!held); held = true; }
    void unlock() { assert(held); held = false; }
};
struct {
    bool hdr_metadata = false, hdr = true, present_wait = false, present_queue_supported = false;
    uint64_t swapchain_generation = 0;
    VkDevice device = handle<VkDevice>(1);
    VkSwapchainKHR swapchain = handle<VkSwapchainKHR>(2);
    VkQueue queue = handle<VkQueue>(3), present_queue = handle<VkQueue>(4);
    uint32_t queue_family = 0, present_family = 1;
    VkPresentModeKHR swap_mode = VK_PRESENT_MODE_FIFO_KHR;
    VkSemaphore swap_rendered[1]{handle<VkSemaphore>(5)};
    VkExtent2D swap_extent{1920, 1080};
    std::atomic<uint64_t> swap_resize{0};
    QueueLock present_mu, present_queue_mu, presenter_queue_mu;
} dev;

struct Event { VkQueue queue; float peak; bool swapchain_locked = true; };  // null queue records a metadata update
std::vector<Event> events;
VKAPI_ATTR void VKAPI_CALL set_metadata(VkDevice device, uint32_t count, const VkSwapchainKHR* chains,
                                        const VkHdrMetadataEXT* meta) {
    assert(device == dev.device && count == 1 && *chains == dev.swapchain);
    assert(dev.presenter_queue_mu.held && (dev.present_mu.held || dev.present_queue_mu.held));
    assert(meta->sType == VK_STRUCTURE_TYPE_HDR_METADATA_EXT && !meta->pNext);
    assert(meta->minLuminance == 0.05f && meta->maxContentLightLevel == 0.0f);
    assert(meta->maxFrameAverageLightLevel == 0.0f);
    assert(meta->displayPrimaryRed.x == 0.708f && meta->displayPrimaryRed.y == 0.292f);
    assert(meta->displayPrimaryGreen.x == 0.170f && meta->displayPrimaryGreen.y == 0.797f);
    assert(meta->displayPrimaryBlue.x == 0.131f && meta->displayPrimaryBlue.y == 0.046f);
    assert(meta->whitePoint.x == 0.3127f && meta->whitePoint.y == 0.3290f);
    events.push_back({VK_NULL_HANDLE, meta->maxLuminance});
}
VkResult vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* pi) {
    assert(*pi->pSwapchains == dev.swapchain);
    assert(queue == dev.queue ? dev.present_mu.held : dev.present_queue_mu.held);
    events.push_back({queue, 0, dev.presenter_queue_mu.held});
    return VK_SUCCESS;
}
namespace vkx {
PFN_vkSetHdrMetadataEXT vkSetHdrMetadataEXT = set_metadata;
VkResult vkWaitForFences(VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t) { return VK_SUCCESS; }
}
struct OutputTrialSource { uint64_t generation = 0; };
struct OutputTrialFrame {};
enum class OutputPath { FifoShown, Unavailable };
OutputTrialFrame make_output_trial_frame(OutputTrialSource, uint64_t, OutputPath) { return {}; }
struct { int hdr_peak_brightness = 1000, hdr_paper_white = 200; } settings;
const auto& settings_now() { return settings; }
VkFence present_copy_done = VK_NULL_HANDLE;
bool present_acquire_ahead = false, drain_succeeds = true;
int64_t present_shown_at = 0, present_shown_wait = 0;
int64_t pace_cap_period() { return 0; }
bool present_thread_on() { return true; }
void presenter_loop() {}  // the test schedules the extracted presenter dispatch itself
namespace mkwvk::cxx_escape { void spawn_needed(const char*, void (*)()) {} }
void presenter_wait_idle(std::unique_lock<std::mutex>&) {}
uint64_t present_gate_arm() { return 0; }
const void* reflex_present_id(const void*) { return nullptr; }
void reflex_present_handed_off() {}
void reflex_presented() {}
constexpr uint64_t kAntiLagThisFrame = 0;
uint64_t reflex_present_frame = 0, antilag_present_frame = 0;
bool antilag_available() { return false; }
uint64_t antilag_frame() { return 0; }
void antilag_present() {}
bool fps_breakdown_on() { return false; }
int64_t fps_clock() { return 0; }
namespace fps_stats { enum { kGpuWait, kPace }; }
void fps_wait(int, int64_t) {}
int probe_family() { return 0; }
bool probe_ready(int) { return false; }
void probe_note(bool) {}
VkResult probe_present(VkQueue queue, const VkPresentInfoKHR& pi, uint32_t, uint64_t) {
    return vkQueuePresentKHR(queue, &pi);
}
void device_lost() { assert(false); }
void invalidate_lost_surface(VkResult) { assert(false); }
void present_finish(VkResult, bool) {}
void create_swapchain(uint32_t, uint32_t) { assert(false); }
template<class... Args> void logf(const char*, Args...) {}

@@PRESENTER_STATE@@
@@HAND_OFF@@
@@METADATA@@

void dispatch_handed_frame() {
    const VkSwapchainKHR sc = presenter.swapchain;
@@TAKE_FRAME@@
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.pSwapchains = &sc;
    VkResult res;
    {
@@PRESENTER_DISPATCH@@
    }
    assert(res == VK_SUCCESS);
    presenter.busy = false;
}
bool present_thread_drain() {
    assert(!dev.present_mu.held);
    if (!drain_succeeds) {
        assert(presenter.busy);
        dev.present_mu.lock();  // the pending presenter still holds the replay queue when the drain times out
        return false;
    }
    if (presenter.busy) dispatch_handed_frame();
    return true;
}

@@DIRECT@@

bool present(bool hand_off = false) {
    present_copy_done = hand_off ? handle<VkFence>(6) : VK_NULL_HANDLE;
    std::unique_lock qk(dev.present_mu);
    return present_out(0, qk, {}, false);
}
void expect(std::initializer_list<Event> expected) {
    assert(events.size() == expected.size() && "unexpected number of HDR metadata and present events");
    assert(std::equal(events.begin(), events.end(), expected.begin(), [](Event a, Event b) {
        return a.queue == b.queue && a.peak == b.peak;
    }));
    for (const Event& event : events) assert(event.swapchain_locked);
    events.clear();
}

int main() {
    const Event replay{dev.queue, 0}, own{dev.present_queue, 0};
    // On main both frames present, but neither sends metadata.
    dev.hdr_metadata = true;
    assert(present(true)); expect({});
    settings.hdr_peak_brightness = 1200;
    assert(present()); expect({{VK_NULL_HANDLE, 1000}, replay, {VK_NULL_HANDLE, 1200}, replay});
    settings.hdr_paper_white = 300;
    assert(present()); expect({replay});
    dev.present_queue_supported = true;
    assert(present(true)); dispatch_handed_frame(); expect({own});  // shared cache across paths
    ++dev.swapchain_generation;  // a new swapchain can reuse the same handle
    assert(present()); expect({{VK_NULL_HANDLE, 1200}, own});
    settings.hdr_peak_brightness = 100;
    assert(present(true)); dispatch_handed_frame(); expect({{VK_NULL_HANDLE, 400}, own});
    settings.hdr_peak_brightness = 20000;
    assert(present()); expect({{VK_NULL_HANDLE, 10000}, own});

    assert(present(true));
    ++dev.swapchain_generation;  // the old hand-off may not apply metadata to a reused handle
    dispatch_handed_frame(); expect({own});
    dev.present_queue_supported = false;
    assert(present(true));
    drain_succeeds = false;
    assert(!present()); expect({});
    assert(dev.swap_resize == (uint64_t{1920} << 32 | 1080));
    assert(dev.present_mu.held);
    dev.present_mu.unlock();
    drain_succeeds = true;
    assert(present()); expect({{VK_NULL_HANDLE, 10000}, replay, replay});

    ++dev.swapchain_generation;  // exercise the guards without a cached update
    dev.hdr_metadata = false;
    assert(present()); expect({replay});  // HDR, extension unavailable
    assert(present(true)); expect({});
    dispatch_handed_frame(); expect({replay});
    dev.hdr_metadata = true;
    vkx::vkSetHdrMetadataEXT = nullptr;
    assert(present()); expect({replay});
    vkx::vkSetHdrMetadataEXT = set_metadata;
    dev.hdr = false;
    assert(present()); expect({replay});
    assert(present(true)); expect({});
    dispatch_handed_frame(); expect({replay});  // SDR, extension available
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT)
    parser.add_argument("--cxx", default="clang++")
    parser.add_argument("--headers", type=Path, required=True)
    args = parser.parse_args()
    replay = (args.source / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    loop = block(replay, "void presenter_loop() {")
    metadata_marker = "static void present_hdr_metadata("
    parts = {
        "PRESENTER_STATE": between(replay, "struct Presenter {", "/// The copy's fence"),
        "HAND_OFF": block(replay, "void present_hand_off(uint32_t index, VkFence done, uint64_t reflex_id, "
                          "uint64_t antilag_id, OutputTrialFrame trial, uint64_t gate) {"),
        "METADATA": block(replay, metadata_marker) if metadata_marker in replay else "",
        "TAKE_FRAME": between(loop, "        const uint64_t generation = presenter.generation;",
                              "        const int64_t game_at = presenter.game_at"),
        "PRESENTER_DISPATCH": between(loop, "                const bool own = dev.present_queue",
                                     "\n            }"),
        "DIRECT": block(replay, "static bool present_out(uint32_t index, std::unique_lock<decltype(dev.present_mu)>& qk, "
                        "OutputTrialSource trial, bool preview_path) {"),
    }
    source = FIXTURE
    for name, code in parts.items():
        source = source.replace(f"@@{name}@@", code)
    with tempfile.TemporaryDirectory(prefix="hdr-metadata-") as temp:
        cpp, exe = Path(temp) / "fixture.cpp", Path(temp) / "fixture.exe"
        cpp.write_text(source, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                        "-Wno-unused-variable", "-Wno-unused-function",
                        "-pthread", "-I" + str(args.headers), str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == "__main__":
    main()
