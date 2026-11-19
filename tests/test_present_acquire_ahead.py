"""Acquire ahead: the window's next image is asked for right after a present, and #1376's hang stays impossible.

Since #1458 the swapchain's image is waited for on the CPU at its present (present_image: the acquire's fence, image_free).
AMD's driver on Windows hands the image back from vkAcquireNextImageKHR at once and leaves the wait to the fence; in a window
the system gives it back about 3 ms later, and the render thread waited for it every frame. With the switch the next image is
asked for right after a present (a timeout of 0), so its fence is signaled while the next frame is made.

present_image's acquire (from its image index to the frame's command pool reset), its copy's submit info, and its end (from
the present to the function's end) are cut out of gpu/vk/vk_replay.cpp, with the helpers before it (the image's fence, the
held image, the image-wait counter) and the ahead acquire after it, and compiled against a model of a presentation engine:
an acquire hands an image back at once and its fence is signaled a while later (AMD's driver on Windows), or never while
the window is hidden; or, NVIDIA-like, the wait is in the acquire and a timeout of 0 gives none. Each platform's side of the
source's _WIN32 lines is compiled on its own.

It is on by default with AMD's own driver on Windows and off with every other driver (device_policy.h's acquire_ahead,
whose rule tests/test_device_policy.py checks on its made-up PCs), and RX_VK_ACQUIRE_AHEAD=0 or =1 is read over that
default (device_policy_env). The fixture runs each platform side six ways: the default off (another driver) and on (AMD's
Windows driver), each with the switch unset, =0 and =1, and dev.policy as device_policy_env leaves it. Checked:

- off (another driver's default, or =0): one acquire in each present, before its copy, waited for there (#1458's order);
- on (AMD's Windows driver's default, or =1): the acquire for present k+1 made after present k's vkQueuePresentKHR, with
  the queue's lock let go and a timeout of 0; never two images out; present k+1 does not wait when the fence was signaled
  meanwhile;
- the first present's line says which way it went: on or off by the driver's default (and the switch that turns it the
  other way), or set by RX_VK_ACQUIRE_AHEAD; once;
- the image-wait counter only with the switch set to on: every 600 presents a line saying the images were asked for ahead
  and found free; by default (on or off) and with =0 none (the default costs nothing, and a player's log gets no line);
- =1, the image still not free at its present: waited for up to kImageFreeNs, shown, no frame dropped;
- =1, #1458's own case (the window hidden): no copy waits on the GPU for the image, no copy into an image not given back,
  no other acquire while it is held, and the frames are shown again once it is given back;
- =1, the swapchain made again with an ahead image out (before a present, and by the present's own SUBOPTIMAL): the image is
  let go, a fresh fence is used (never an acquire with a signaled or pending fence), the next present copies;
- =1, frame generation, the presenter thread, FIFO and the start-up screen's presents: no ahead acquire;
- =1, an NVIDIA-like engine: the ahead acquire never waits; with none given at once each present acquires as before;
- =1, a lost device at the ahead acquire is reported;
- the swapchain out of date at the ahead acquire (switch off: at the present's): no image taken from that answer, the fence
  left as it was, the next present makes the swapchain again, and the presents after it copy.

Broken variants that must fail: the ahead acquire before the present is queued; the wait at the present removed (a late
image dropped); the drop at a new swapchain removed; the FIFO gate removed; the ahead acquire with a timeout; the frame
generation gate removed; the presenter thread's gate removed; an out-of-date answer to the ahead acquire taken as an image;
the present's wait for a hidden window's image not bounded at 250 ms; the policy ignored, on with every driver (run with
another driver's default); the policy ignored, off with AMD's Windows driver (run with its default); the image-wait counter
with the switch off (another driver's default); the counter by AMD's default too, not only with =1; the first present's line
not saying the default went on by the driver.

No GPU.

python -I -B tests/test_present_acquire_ahead.py [--cxx clang++]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import between, block   # noqa: E402
from test_present_image_free import platform_side   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE_HEAD = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
using VkResult = int;
using VkFence = uint64_t; using VkSemaphore = uint64_t; using VkSwapchainKHR = uint64_t; using VkCommandBuffer = uint64_t;
using VkCommandPool = uint64_t;
constexpr uint64_t VK_NULL_HANDLE = 0;
constexpr VkResult VK_SUCCESS = 0, VK_NOT_READY = 1, VK_TIMEOUT = 2, VK_ERROR_DEVICE_LOST = -4,
    VK_ERROR_SURFACE_LOST_KHR = -1000000000, VK_SUBOPTIMAL_KHR = 1000001003, VK_ERROR_OUT_OF_DATE_KHR = -1000001004;
constexpr int VK_TRUE = 1, VK_STRUCTURE_TYPE_FENCE_CREATE_INFO = 8, VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO = 1000314005,
    VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO = 1000314006, VK_STRUCTURE_TYPE_SUBMIT_INFO_2 = 1000314004;
using VkPresentModeKHR = int;
constexpr VkPresentModeKHR VK_PRESENT_MODE_IMMEDIATE_KHR = 0, VK_PRESENT_MODE_MAILBOX_KHR = 1, VK_PRESENT_MODE_FIFO_KHR = 2;
constexpr uint64_t VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT = 0x10000;
struct VkFenceCreateInfo { int sType; const void* pNext = nullptr; int flags = 0; };
struct VkSemaphoreSubmitInfo { int sType; const void* pNext = nullptr; VkSemaphore semaphore = 0; uint64_t value = 0;
    uint64_t stageMask = 0; uint32_t deviceIndex = 0; };
struct VkCommandBufferSubmitInfo { int sType; const void* pNext = nullptr; VkCommandBuffer commandBuffer = 0; uint32_t deviceMask = 0; };
struct VkSubmitInfo2 { int sType; const void* pNext = nullptr; int flags = 0; uint32_t waitSemaphoreInfoCount = 0;
    const VkSemaphoreSubmitInfo* pWaitSemaphoreInfos = nullptr; uint32_t commandBufferInfoCount = 0;
    const VkCommandBufferSubmitInfo* pCommandBufferInfos = nullptr; uint32_t signalSemaphoreInfoCount = 0;
    const VkSemaphoreSubmitInfo* pSignalSemaphoreInfos = nullptr; };
struct Extent { uint32_t width = 1920, height = 1080; };
struct QueueLock {   // (dev.present_mu: the replay's submits take it; held or not, as the model reads it)
    bool held = false;
    void lock() { held = true; }
    void unlock() { held = false; }
    bool try_lock() { return held ? false : (held = true); }
};
enum class Sw { acquire_ahead };
struct Policy {   // (device_policy.h's acquire_ahead: the PC's default, RX_VK_ACQUIRE_AHEAD over it; main sets it)
    bool acquire_ahead = false, by_switch = false;
    bool set(Sw) const { return by_switch; }
};
struct Device { int device = 1; VkSwapchainKHR swapchain = 1; uint64_t swapchain_generation = 0; Extent swap_extent;
    std::vector<VkSemaphore> swap_rendered{901, 902, 903, 904}; QueueLock present_mu;
    VkPresentModeKHR swap_mode = VK_PRESENT_MODE_IMMEDIATE_KHR; Policy policy; } dev;
struct Frame { VkCommandPool pool = 11; VkCommandBuffer cmd = 12; VkFence done = 13; };
namespace fps_stats { enum { kGpuWait, kPace }; }
namespace gpu_wait_stats { struct Exclude { Exclude() {} }; }
void fps_wait(int, int64_t) {}
int64_t now_ns = 0;   // (the model's clock: only the waits move it, and the frames' work)
int64_t fps_clock() { return now_ns; }
std::vector<std::string> logs;
template<class... T> void logf(const char* f, T... a) {
    char b[1024];
    if constexpr (sizeof...(T) == 0) std::snprintf(b, sizeof b, "%s", f);
    else std::snprintf(b, sizeof b, f, a...);
    logs.push_back(b);
}
void present_thread_drain() {}
bool invalidate_lost_surface(VkResult) { return true; }
bool fg_on = false, presenter_on = false;
bool framegen_on() { return fg_on; }
bool present_thread_on() { return presenter_on; }
struct Lost {};
int lost_reports = 0;
[[noreturn]] void device_lost() { ++lost_reports; throw Lost{}; }

// ---- the presentation engine ----
constexpr int kImages = 4;
constexpr int64_t kNever = INT64_MAX, kMs = 1000000;
int64_t delay_ns = 3 * kMs;   // (an image's fence is signaled this long after its acquire, AMD-like)
bool shown = true;            // (the window seen; hidden: no image acquired is given back until engine_lets_go)
bool give_at_once = true;     // (false, NVIDIA-like: the wait is in the acquire, and a timeout of 0 gives no image)
bool lose_at_ahead = false;   // (the device lost at the next ahead acquire)
bool out_of_date = false;     // (every acquire answers VK_ERROR_OUT_OF_DATE_KHR until the swapchain is made again)
int problems = 0;
void problem(const char* what) {   // (the first 12 said)
    if (++problems <= 12) std::printf("FAIL (%s, %s): %s\n", PLATFORM, MODE, what);
}
struct FenceState { VkFence fence; int64_t at; };   // (handed to an acquire and not reset: signaled once now >= at)
std::vector<FenceState> fences;
struct Out { VkSwapchainKHR sc; int image; VkFence fence; bool given_back; };   // (acquired, not presented)
std::vector<Out> out;
int next_image = 0, acquires = 0, ahead_acquires = 0, presents = 0, submits = 0, copied_into = -1, ahead_out_of_date = 0;
bool presented_in_call = false, ahead_waited = false;
VkResult next_present_result = VK_SUCCESS;
FenceState* fence_of(VkFence f) { for (auto& s : fences) if (s.fence == f) return &s; return nullptr; }
void remake() {   // (the swapchain made again: the old one's images never given back, their fences never signaled)
    for (const Out& o : out) if (FenceState* s = fence_of(o.fence)) s->at = kNever;
    out.clear();
    dev.swapchain_generation++, dev.swapchain++, next_image = 0, out_of_date = false;
}
bool create_swapchain(uint32_t, uint32_t) { remake(); return true; }
void engine_lets_go() { for (auto& s : fences) if (s.at == kNever) s.at = now_ns; }
void hide() {   // (the window hidden: what is out and not given back yet stays so, an image asked for ahead too)
    shown = false;
    for (auto& s : fences) if (s.at > now_ns) s.at = kNever;
}
VkResult vkAcquireNextImageKHR(int, VkSwapchainKHR sc, uint64_t timeout, VkSemaphore, VkFence fence, uint32_t* index) {
    const bool ahead = presented_in_call;   // (after this present_image's own present: the ahead acquire)
    if (ahead && lose_at_ahead) return VK_ERROR_DEVICE_LOST;
    if (sc != dev.swapchain) problem("an acquire on a swapchain made again since");
    if (!fence) problem("an acquire without the image's fence");
    if (fence_of(fence)) problem("the acquire's fence is signaled or still in use (VUID-vkAcquireNextImageKHR-fence-01287)");
    if (dev.present_mu.held) problem("an acquire with the queue's lock held: the replay's submits wait for it");
    if (!out.empty()) problem("a second image acquired while one is out (one at most)");
    if (ahead && timeout) problem("the ahead acquire may wait: a timeout that is not 0");
    if (out_of_date) { if (ahead) ++ahead_out_of_date; return VK_ERROR_OUT_OF_DATE_KHR; }   // (no image, the fence untouched)
    if (!give_at_once) {
        if (!timeout) return VK_NOT_READY;
        now_ns += delay_ns;   // (the wait in the acquire)
        if (ahead) ahead_waited = true;
    }
    ++acquires;
    if (ahead) ++ahead_acquires;
    *index = (uint32_t)next_image;
    fences.push_back({fence, give_at_once ? (shown ? now_ns + delay_ns : kNever) : now_ns});
    out.push_back({sc, next_image, fence, false});
    next_image = (next_image + 1) % kImages;
    return VK_SUCCESS;
}
VkResult vkWaitForFences(int, uint32_t, const VkFence* f, int, uint64_t timeout) {
    if (*f == 13) return VK_SUCCESS;   // (the frame slot's own: done)
    FenceState* s = fence_of(*f);
    if (!s) {
        if (timeout == UINT64_MAX) problem("a wait without end on a fence no acquire was given");
        else now_ns += (int64_t)timeout;
        return VK_TIMEOUT;
    }
    if (s->at <= now_ns) return VK_SUCCESS;
    if (s->at != kNever && (uint64_t)(s->at - now_ns) <= timeout) { now_ns = s->at; return VK_SUCCESS; }
    if (timeout == UINT64_MAX) { problem("a wait without end on an image never given back"); return VK_TIMEOUT; }
    now_ns += (int64_t)timeout;
    return VK_TIMEOUT;
}
VkResult vkResetFences(int, uint32_t, const VkFence* f) {
    if (*f == 13) return VK_SUCCESS;
    for (size_t i = 0; i < fences.size(); i++) {
        if (fences[i].fence != *f) continue;
        if (fences[i].at > now_ns) problem("a fence reset while the presentation engine may still signal it");
        for (Out& o : out) if (o.fence == *f) o.given_back = true;
        fences.erase(fences.begin() + i);
        break;
    }
    return VK_SUCCESS;
}
uint64_t next_fence = 500;
VkResult vkCreateFence(int, const VkFenceCreateInfo*, void*, VkFence* made) { *made = ++next_fence; return VK_SUCCESS; }
VkResult vkEndCommandBuffer(VkCommandBuffer) { return VK_SUCCESS; }
VkFence present_copy_done = VK_NULL_HANDLE;
bool present_unlocks = false;   // (the presents' own queue: present_out lets the queue's lock go)
bool present_out(uint32_t index, std::unique_lock<QueueLock>& qk) {   // (vkQueuePresentKHR, as present_out makes it)
    if (!qk.owns_lock()) problem("the present made without the queue's lock");
    if (present_unlocks) qk.unlock();
    bool found = false;
    for (size_t i = 0; i < out.size(); i++) {
        if (out[i].image != (int)index || out[i].sc != dev.swapchain) continue;
        found = true;
        out.erase(out.begin() + i);
        break;
    }
    if (!found) problem("a present of an image not acquired from the swapchain as it is");
    ++presents, presented_in_call = true;
    const VkResult r = next_present_result;
    next_present_result = VK_SUCCESS;
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) remake();
    return r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR;
}
'''

FIXTURE_TAIL = r'''
void present(Frame& f, bool game = true) {
    presented_in_call = false;
    const uint64_t src = game ? 77 : 0;
    const int64_t fence_t0 = 0;
    (void)fence_t0;
@@ACQUIRE@@
@@SUBMIT@@
    ++submits, copied_into = (int)index;
    if (si.waitSemaphoreInfoCount)
        problem("the copy waits on the GPU, on the replay's queue, for the window's image: whatever holds the image holds the "
                "game's work too, and the GPU hang watch ends the game (#1376)");
    for (const Out& o : out)
        if (o.image == (int)index && o.sc == dev.swapchain && !o.given_back)
            problem("a copy submitted into an image the system has not given back");
    std::unique_lock qk(dev.present_mu);
@@TAIL@@
}

Frame fr;
int64_t step(int64_t work_ns, bool game = true) {   // (a frame's work, then its present: what the present waited)
    now_ns += work_ns;
    const int64_t t0 = now_ns;
    present(fr, game);
    return now_ns - t0;
}
const std::string* last_log(const char* start) {
    for (size_t i = logs.size(); i-- > 0;) if (logs[i].rfind(start, 0) == 0) return &logs[i];
    return nullptr;
}

int main() {
    {   // (the mode: the driver's default, then the switch over it by device_policy_env's rule, for the values the check sets)
        const char* d = std::getenv("MODEL_DEFAULT_ON");
        dev.policy.acquire_ahead = d && std::strcmp(d, "1") == 0;
        if (const char* e = std::getenv("RX_VK_ACQUIRE_AHEAD"); e && *e)
            dev.policy.acquire_ahead = std::strcmp(e, "0") != 0, dev.policy.by_switch = true;
    }
    const bool on = dev.policy.acquire_ahead, counted = on && dev.policy.by_switch;
    @@INIT@@
    // 1. the window seen, the image back 3 ms after its acquire, frames of 10 ms: 600 presents
    int64_t waited = 0, waited_later = 0;
    for (int i = 0; i < 600; i++) {
        const int a = acquires, ah = ahead_acquires, p = presents, s = submits;
        const int64_t w = step(10 * kMs);
        waited += w;
        if (i) waited_later += w;
        if (presents != p + 1 || submits != s + 1) { problem("a present with the window seen was not made"); break; }
        if (out.size() > 1) { problem("more than one image out"); break; }
        if (!on && (acquires != a + 1 || ahead_acquires != ah))
            { problem("switch off: not one acquire in the present, before its copy (#1458's order)"); break; }
        if (on && ahead_acquires != ah + 1)
            { problem("switch on: the next image was not asked for right after the present"); break; }
        if (on && i && acquires != a + 1) { problem("switch on: an acquire in the present though one was made ahead"); break; }
    }
    if (!on && waited != 600 * delay_ns) problem("switch off: the presents did not wait for the image as before (#1458)");
    if (on && waited_later) problem("switch on: a present waited for an image asked for a present ahead and given back meanwhile");
    {
        const std::string* l = last_log("vk: the window's image (600 presents): waited for ");
        double ms = -1;
        if (!counted && l)
            problem("a counter line for the window's image without RX_VK_ACQUIRE_AHEAD set to on (a player's log gets none)");
        else if (counted && (!l || std::sscanf(l->c_str(), "vk: the window's image (600 presents): waited for %lf", &ms) != 1))
            problem("RX_VK_ACQUIRE_AHEAD=1: no counter line for the window's image after 600 presents");
        else if (counted && (ms > 0.01 || l->find("asked for a present ahead") == std::string::npos ||
                             l->find(" 0 waited for there") == std::string::npos))
            problem("RX_VK_ACQUIRE_AHEAD=1: the counter line does not say the images were asked for ahead and found free");
    }
    {   // (the first present's line: which way it went, and why; once)
        int said = 0;
        const std::string* first = nullptr;
        for (const std::string& l : logs)
            if ((l.rfind("vk: acquire ahead: on", 0) == 0 || l.rfind("vk: acquire ahead: off", 0) == 0) && !said++) first = &l;
        const char* want = dev.policy.by_switch ? (on ? "vk: acquire ahead: on: " : "vk: acquire ahead: off: ")
                           : on ? "vk: acquire ahead: on by default with AMD's Windows driver"
                                : "vk: acquire ahead: off by default with this driver";
        if (said != 1) problem("the first present's line on which way acquire ahead went is not said once");
        else if (first->rfind(want, 0) != 0) problem("the first present's line does not say which way it went, and why");
        else if (dev.policy.by_switch && first->find("set by RX_VK_ACQUIRE_AHEAD") == std::string::npos)
            problem("the first present's line does not say RX_VK_ACQUIRE_AHEAD set it");
    }
    // 2. the image back 20 ms after its acquire, frames of 10 ms, the presents on a queue of their own: none dropped
    delay_ns = 20 * kMs, present_unlocks = true;
    for (int i = 0; i < 6; i++) {
        const int p = presents;
        const int64_t w = step(10 * kMs);
        if (presents != p + 1) { problem("an image given back late (in kImageFreeNs) was not waited for: its frame dropped"); break; }
        if (!on && w != 20 * kMs) { problem("switch off: the late image's wait is not as before"); break; }
        if (on && i && w > 10 * kMs) { problem("switch on: the late image was waited for longer than it needed"); break; }
    }
    delay_ns = 3 * kMs, present_unlocks = false;
    step(10 * kMs);
    // 3. #1458's own case: the window hidden, nothing given back
    hide();
    {
        const int s = submits;
        // (with the switch: the image asked for at the last present, never given back; waited for 250 ms, no more, then held)
        if (step(10 * kMs) != 250 * kMs)
            problem("the first present with the window hidden did not wait the image's 250 ms (kImageFreeNs) and then go on");
        if (submits != s) problem("a copy submitted into an image the system has not given back");
        const int a = acquires, ah0 = ahead_acquires;
        for (int i = 0; i < 5; i++)
            if (step(10 * kMs)) { problem("a held image waited for again at a later present"); break; }
        if (acquires != a) problem("another image acquired while one is held");
        if (submits != s) problem("a held image copied into before it was given back");
        shown = true;
        engine_lets_go();
        step(10 * kMs);
        if (submits != s + 1 || acquires - ahead_acquires != a - ah0)   // (an ahead acquire after its present: allowed)
            problem("the held image was not the next one copied into once given back");
        step(10 * kMs);
        if (submits != s + 2) problem("the present after the held image did not go on");
    }
    // 4. the swapchain made again with an image asked for ahead (a resize at the next present; the present's own SUBOPTIMAL)
    step(10 * kMs);
    {
        remake();
        const int s = submits;
        step(10 * kMs);
        if (submits != s + 1) problem("no copy after the swapchain was made again with an image out");
        step(10 * kMs);
        if (submits != s + 2) problem("the second present on the new swapchain did not copy");
        const int ah = ahead_acquires;
        next_present_result = VK_SUBOPTIMAL_KHR;
        step(10 * kMs);
        if (ahead_acquires != ah) problem("an image asked for ahead of a swapchain made again by the present before it");
        const int s2 = submits;
        step(10 * kMs);
        step(10 * kMs);
        if (submits != s2 + 2) problem("no copies after the present's own SUBOPTIMAL made the swapchain again");
    }
    // 5. no ahead acquire with frame generation, the presenter thread, FIFO, or at the start-up screen's presents
    for (int gate = 0; gate < 4; gate++) {
        step(10 * kMs);
        fg_on = gate == 0, presenter_on = gate == 1;
        if (gate == 2) dev.swap_mode = VK_PRESENT_MODE_FIFO_KHR;
        const int ah = ahead_acquires, s = submits;
        for (int i = 0; i < 4; i++) step(10 * kMs, gate != 3);
        if (ahead_acquires != ah) {
            const char* what[] = {"frame generation", "the presenter thread", "FIFO", "the start-up screen's presents"};
            char b[160];
            std::snprintf(b, sizeof b, "an image asked for ahead with %s", what[gate]);
            problem(b);
        }
        if (submits != s + 4) problem("a present not made while the ahead acquire is off");
        fg_on = presenter_on = false, dev.swap_mode = VK_PRESENT_MODE_MAILBOX_KHR;
    }
    // 6. NVIDIA-like: the wait in the acquire; none given at a timeout of 0
    step(10 * kMs);
    give_at_once = false;
    {
        const int s = submits;
        for (int i = 0; i < 6; i++) step(10 * kMs);
        if (ahead_waited) problem("the ahead acquire waited for an image");
        if (submits != s + 6) problem("with none given at once, a present was not made");
    }
    give_at_once = true;
    // 7. a lost device at the ahead acquire: reported
    step(10 * kMs);
    if (on) {
        lose_at_ahead = true;
        bool thrown = false;
        try { step(10 * kMs); } catch (const Lost&) { thrown = true; }
        if (!thrown || lost_reports != 1) problem("a lost device at the ahead acquire was not reported");
        lose_at_ahead = false;
    }
    // 8. the swapchain out of date at the ahead acquire (switch off: at the present's own acquire): no image taken from that
    //    answer, the fence left as it was, the next present makes the swapchain again, and the presents after it copy
    step(10 * kMs);
    step(10 * kMs);
    {
        out_of_date = true;
        const int s = submits, ah = ahead_acquires;
        const uint64_t gen = dev.swapchain_generation;
        step(10 * kMs);   // (on: the image asked for at the present before is copied; its own ahead acquire is answered out of date)
        if (on && (submits != s + 1 || ahead_out_of_date != 1 || ahead_acquires != ah || !out.empty()))
            problem("an out-of-date answer to the ahead acquire: an image taken from it, or the present before it not made");
        if (!on && (submits != s || dev.swapchain_generation == gen))
            problem("switch off: an out-of-date answer at the present did not make the swapchain again");
        if (on) {
            step(10 * kMs);   // (the present's own acquire meets it: the swapchain made again, nothing copied)
            if (submits != s + 1 || dev.swapchain_generation == gen)
                problem("after an out-of-date answer to the ahead acquire, the next present did not make the swapchain again");
        }
        const int s2 = submits;
        step(10 * kMs);
        step(10 * kMs);
        if (submits != s2 + 2) problem("no copies after the out-of-date swapchain was made again");
    }
    if (problems) return 1;
    std::printf("PASS (%s, %s): %s%s; late, hidden and given back, swapchain made again, gates, NVIDIA-like, device lost, out of "
                "date\n", PLATFORM, MODE, on ? "the next image asked for after each present and found free" : "#1458's order kept",
                counted ? ", the counter line" : "");
    return 0;
}
'''

BROKEN = [
    ("the ahead acquire before the present is queued",
     "    const bool shown = present_out(index, qk);",
     "    acquire_ahead();\n    const bool shown = present_out(index, qk);"),
    ("the wait at the present removed",
     "else image_waits.ahead_waited++, ready = image_free(kImageFreeNs);",
     "else image_waits.ahead_waited++;"),
    ("the drop at a new swapchain removed",
     "    if (held_image.held && held_image.generation != dev.swapchain_generation) held_image_drop();",
     "    if (false) held_image_drop();"),
    ("the FIFO gate removed",
     "dev.swap_mode != VK_PRESENT_MODE_IMMEDIATE_KHR && dev.swap_mode != VK_PRESENT_MODE_MAILBOX_KHR ? 3 : 0",
     "false ? 3 : 0"),
    ("the ahead acquire with a timeout",
     "vkAcquireNextImageKHR(dev.device, dev.swapchain, 0, VK_NULL_HANDLE, acquire_fence, &index);",
     "vkAcquireNextImageKHR(dev.device, dev.swapchain, 1000000000ull, VK_NULL_HANDLE, acquire_fence, &index);"),
    ("the frame generation gate removed",
     "const int why = framegen_on() ? 1 : present_thread_on() ? 2",
     "const int why = false ? 1 : present_thread_on() ? 2"),
    ("the presenter thread's gate removed",
     "const int why = framegen_on() ? 1 : present_thread_on() ? 2",
     "const int why = framegen_on() ? 1 : false ? 2"),
    ("an out-of-date answer to the ahead acquire taken as an image",
     "    if (res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR) {   // (no image: the fence untouched, the next present acquires)",
     "    if (res == VK_NOT_READY || res == VK_TIMEOUT) {   // (no image: the fence untouched, the next present acquires)"),
    ("the present's wait for a hidden window's image not bounded at 250 ms (30 s)",
     "constexpr uint64_t kImageFreeNs = 250000000ull;",
     "constexpr uint64_t kImageFreeNs = 30000000000ull;"),
    ("the policy ignored: on with every driver (another driver's default, unset)",
     "        const bool v = dev.policy.acquire_ahead;",
     "        const bool v = true;",
     ((False, None),)),
    ("the policy ignored: off with AMD's Windows driver (its default, unset)",
     "        const bool v = dev.policy.acquire_ahead;",
     "        const bool v = false;",
     ((True, None),)),
    ("the image-wait counter with the switch off (another driver's default, unset)",
     "const bool image_count = acquire_ahead_counted();",
     "const bool image_count = true;",
     ((False, None),)),
    ("the image-wait counter by AMD's default too, not only with =1 (its default, unset)",
     "acquire_ahead_on() && dev.policy.set(Sw::acquire_ahead);",
     "acquire_ahead_on();",
     ((True, None),)),
    ("the first present's line not saying the default went on by the driver (AMD's default, unset)",
     '"vk: acquire ahead: on by default with AMD\'s Windows driver: the next image asked for right after each present "',
     '"vk: acquire ahead: on: the next image asked for right after each present "',
     ((True, None),)),
]


def fixture(replay, windows, mode):
    present = block(replay, "void present_image(VkImage src,")
    acquire = between(present, "    uint32_t index = 0;", "    if (vkResetCommandPool(dev.device, f.pool, 0)")
    submit = between(present, "    if (vkEndCommandBuffer(f.cmd) == VK_ERROR_DEVICE_LOST) device_lost();",
                     "    std::unique_lock qk(dev.present_mu);")
    tail = between(present, "    present_copy_done = f.done;", "\n}") if present.count("\n}") == 1 else None
    if tail is None:
        raise SystemExit("FAIL: present_image's end (from 'present_copy_done = f.done;' to its closing brace) not found")
    helpers = between(replay, "static VkFence acquire_fence = VK_NULL_HANDLE;", "void present_image(VkImage src,")
    marker = "static bool acquire_ahead_wanted() {"   # (the base has none: its presents then fail the checks)
    ahead = between(replay, marker, "bool present_commit(const PendingPresent& p) {") if marker in replay else ""
    init = "{ VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; vkCreateFence(dev.device, &fi, nullptr, &acquire_fence); }"
    body = (FIXTURE_TAIL.replace("@@INIT@@", init).replace("@@ACQUIRE@@", platform_side(acquire, windows))
            .replace("@@SUBMIT@@", platform_side(submit, windows)).replace("@@TAIL@@", platform_side(tail, windows)))
    return ('#define PLATFORM "%s"\n#define MODE "%s"\n#include <mutex>\n' % ("Windows" if windows else "Linux", mode)
            + FIXTURE_HEAD + platform_side(helpers, windows) + platform_side(ahead, windows) + body)


# (the driver's default: off, another driver's; on, AMD's own on Windows), and RX_VK_ACQUIRE_AHEAD over it (None: unset)
MODES = [(False, None), (False, "0"), (False, "1"), (True, None), (True, "0"), (True, "1")]


def build_and_run(cxx, replay, windows, temp, name, modes, quiet=False):
    """Compiles the fixture and runs it in each of modes (the driver's default, RX_VK_ACQUIRE_AHEAD): whether every run passed"""
    cpp, exe = Path(temp) / (name + ".cpp"), Path(temp) / (name + ".exe")
    ok = True
    for default_on, value in modes:
        src = fixture(replay, windows, "default %s, RX_VK_ACQUIRE_AHEAD=%s" % ("on" if default_on else "off",
                                                                            value if value is not None else "unset"))
        cpp.write_text(src, encoding="utf-8")
        subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-variable",
                        "-Wno-unused-parameter", "-Wno-unused-function", "-Wno-missing-field-initializers", str(cpp), "-o",
                        str(exe)], check=True)
        env = dict(os.environ)
        env.pop("RX_VK_ACQUIRE_AHEAD", None)
        env["MODEL_DEFAULT_ON"] = "1" if default_on else "0"
        if value is not None:
            env["RX_VK_ACQUIRE_AHEAD"] = value
        r = subprocess.run([str(exe)], env=env, timeout=30, capture_output=quiet, text=True)
        ok &= r.returncode == 0
    return ok


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--cxx", default="clang++")
    a = p.parse_args()
    replay = (a.source / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    failed = False
    with tempfile.TemporaryDirectory(prefix="present-acquire-ahead-") as temp:
        for windows in (True, False):
            failed |= not build_and_run(a.cxx, replay, windows, temp, "Windows" if windows else "Linux", MODES)
        for what, old, new, *modes in BROKEN:
            if replay.count(old) != 1:
                print("FAIL: the broken variant '%s' finds its place %d times, not once (the source changed?)" % (what, replay.count(old)))
                failed = True
                continue
            if build_and_run(a.cxx, replay.replace(old, new), True, temp, "broken", modes[0] if modes else ((False, "1"),),
                             quiet=True):
                print("FAIL: the broken variant '%s' passes: the check does not see it" % what)
                failed = True
            else:
                print("ok: the broken variant '%s' fails" % what)
    raise SystemExit(1 if failed else 0)


if __name__ == "__main__":
    main()
