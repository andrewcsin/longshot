// tests/test_engine_submit.py's cases: queue-order submit, cross-queue events, waits, and deferred marks
// (gpu/vk/engine_submit.cpp + vk_replay.cpp scheduler cut via tests/srccut.py).
#include "engine_list.h"
#include "vk_internal.h"
#include "vk_draw.h"
#include "vk_texture.h"
#include "../render/rx_nvn.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mkwvk {

// ---- Test harness infrastructure & fakes ----
Device dev;
static MkwVkHost g_host{};
const MkwVkHost* host = &g_host;
void logf(const char*, ...) {}
int64_t prof_ns[PROF_COUNT]{};

static std::mutex g_log_mu;
static std::vector<std::string> g_events_log;
static std::vector<std::string> g_marks_log;
static std::atomic<int> g_memo_resets{0};

static void record_event(const std::string& s) {
    std::lock_guard lk(g_log_mu);
    g_events_log.push_back(s);
}
static void record_mark(const std::string& s) {
    std::lock_guard lk(g_log_mu);
    g_marks_log.push_back(s);
}

// Engine context / t_eng_list (defined in engine_api.cpp in production; provided here since engine_api.cpp is not linked)
namespace engine {
DirectCtx& eng_ctx_make() { return ctx_of_thread(); }
EngList* engine_list_of_ctx() { return t_eng_list; }
} // namespace engine

// Fake guest memory for nvn_event objects & GPU event words
static std::mutex g_mem_mu;
static std::unordered_map<uint64_t, uint32_t> g_gpu_words;
static std::unordered_map<uint64_t, nvn_event> g_events_mem;

static int fake_gpu_read(uint64_t gpu, void* dst, uint64_t n) {
    std::lock_guard lk(g_mem_mu);
    if (n == sizeof(nvn_event)) {
        auto it = g_events_mem.find(gpu);
        if (it != g_events_mem.end()) {
            std::memcpy(dst, &it->second, sizeof(nvn_event));
            return 1;
        }
    }
    if (n == 4) {
        auto it = g_gpu_words.find(gpu);
        uint32_t v = it != g_gpu_words.end() ? it->second : 0;
        std::memcpy(dst, &v, 4);
        return 1;
    }
    std::memset(dst, 0, (size_t)n);
    return 1;
}

// Fake timeline + fake Vulkan driver
static std::mutex g_vk_mu;
static std::condition_variable g_vk_cv;
static uint64_t g_timeline_done = 0;
static uint64_t g_rec_timeline_done = 0;
static VkSemaphore timeline = (VkSemaphore)(uintptr_t)0x1111;
static VkSemaphore rec_timeline = (VkSemaphore)(uintptr_t)0x2222;
static std::unordered_map<VkCommandBuffer, std::string> g_cb_names;

static VKAPI_ATTR VkResult VKAPI_CALL fake_queue_submit2(VkQueue, uint32_t submitCount, const VkSubmitInfo2* pSubmits, VkFence) {
    std::lock_guard lk(g_vk_mu);
    for (uint32_t i = 0; i < submitCount; i++) {
        const VkSubmitInfo2& si = pSubmits[i];
        for (uint32_t j = 0; j < si.commandBufferInfoCount; j++) {
            auto it = g_cb_names.find(si.pCommandBufferInfos[j].commandBuffer);
            record_event("submit:" + (it != g_cb_names.end() ? it->second : "nvn"));
        }
        for (uint32_t j = 0; j < si.signalSemaphoreInfoCount; j++) {
            const auto& sig = si.pSignalSemaphoreInfos[j];
            if (sig.semaphore == timeline && sig.value > g_timeline_done) {
                // Keep timeline advancement controllable or immediate depending on test flag
            }
        }
    }
    return VK_SUCCESS;
}

static std::atomic<bool> g_auto_advance_timeline{true};
static VKAPI_ATTR VkResult VKAPI_CALL fake_queue_submit2_ctrl(VkQueue q, uint32_t n, const VkSubmitInfo2* s, VkFence f) {
    fake_queue_submit2(q, n, s, f);
    if (g_auto_advance_timeline.load()) {
        std::lock_guard lk(g_vk_mu);
        for (uint32_t i = 0; i < n; i++) {
            for (uint32_t j = 0; j < s[i].signalSemaphoreInfoCount; j++) {
                const auto& sig = s[i].pSignalSemaphoreInfos[j];
                if (sig.semaphore == timeline && sig.value > g_timeline_done) g_timeline_done = sig.value;
                if (sig.semaphore == rec_timeline && sig.value > g_rec_timeline_done) g_rec_timeline_done = sig.value;
            }
        }
        g_vk_cv.notify_all();
    }
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL fake_get_sem(VkDevice, VkSemaphore sem, uint64_t* val) {
    std::lock_guard lk(g_vk_mu);
    *val = (sem == rec_timeline) ? g_rec_timeline_done : g_timeline_done;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL fake_wait_sem(VkDevice, const VkSemaphoreWaitInfo* wi, uint64_t timeout_ns) {
    std::unique_lock lk(g_vk_mu);
    auto pred = [&] {
        for (uint32_t i = 0; i < wi->semaphoreCount; i++) {
            uint64_t cur = (wi->pSemaphores[i] == rec_timeline) ? g_rec_timeline_done : g_timeline_done;
            if (cur < wi->pValues[i]) return false;
        }
        return true;
    };
    if (pred()) return VK_SUCCESS;
    if (timeout_ns == 0) return VK_TIMEOUT;
    const auto dur = timeout_ns == UINT64_MAX ? std::chrono::milliseconds(2000)
                                              : std::chrono::nanoseconds(std::min<uint64_t>(timeout_ns, 2000000000ull));
    return g_vk_cv.wait_for(lk, dur, pred) ? VK_SUCCESS : VK_TIMEOUT;
}

static VKAPI_ATTR VkResult VKAPI_CALL fake_end_cb(VkCommandBuffer) { return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_begin_cb(VkCommandBuffer, const VkCommandBufferBeginInfo*) { return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_reset_pool(VkDevice, VkCommandPool, VkCommandPoolResetFlags) { return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_reset_fences(VkDevice, uint32_t, const VkFence*) { return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL fake_wait_fences(VkDevice, uint32_t, const VkFence*, VkBool32, uint64_t) { return VK_SUCCESS; }

// Minimal stubs required by the vk_replay.cpp scheduler cut
namespace {
template <class T>
T payload(const uint8_t* p, uint32_t avail) {
    T v{};
    if (avail >= sizeof v) std::memcpy(&v, p, sizeof v);
    return v;
}
int64_t st_submits = 0;
void log_order_stats() {}
void wait_value(uint64_t) {}
void sync_watch() {}
} // namespace
namespace {
std::atomic<uint64_t> timeline_sent{0};
void note_timeline_sent(uint64_t v) {
    uint64_t was = timeline_sent.load();
    while (v > was && !timeline_sent.compare_exchange_weak(was, v)) {}
}
std::atomic<uint64_t> rec_seq_sent{0};
void note_seq_sent(uint64_t seq) {
    uint64_t was = rec_seq_sent.load();
    while (seq > was && !rec_seq_sent.compare_exchange_weak(was, seq)) {}
}
bool wait_seq_submitted(uint64_t seq, uint64_t&) { return rec_seq_sent.load() >= seq; }
uint64_t rec_seq = 0;
std::vector<uint64_t> rec_open_values;
std::mutex rec_map_mu;
std::map<uint64_t, uint64_t> value_rec, part_rec;
std::condition_variable rec_map_cv;
uint64_t rec_part_next = 0;
std::unordered_map<uint64_t, uint64_t> q_last;
std::map<uint64_t, uint64_t> value_queue;
std::atomic<uint64_t> pushed{0}, q_values{0};
std::mutex replay_mu;
struct ReplayStream {
    NvnState* cur_state = nullptr;
    uint64_t* cur_ubo_gen = nullptr;
    std::array<uint64_t, 8> state_ubo_gen_arr{};
    std::deque<int> ub_updates;
    size_t ub_first_of_recording = 0;
    uint64_t rec_value_now = 0, rec_cur_value = 0;
    int rec_parts = 0;
    int64_t part_work = 0;
    bool part_end_wanted = false, early_split_pending = false, early_end_asked = false;
};
ReplayStream g_rstream;
ReplayStream& rstream() { return g_rstream; }
struct ReplayCtx {
    const uint8_t* suspend_at = nullptr;
    const uint8_t* met_resumed_at = nullptr;
    bool suspend_ok = false;
};
thread_local ReplayCtx g_rcx;
ReplayCtx& rcx() { return g_rcx; }

struct Recording {
    int slot = 0;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    uint64_t value = 0, part = 0;
    bool submitted = false;
};
constexpr int kRecordings = 16;
Recording recordings[kRecordings];
Recording* rec_cur = nullptr;
int rec_slot_idx = 0;
uint64_t g_next_nvn_cb = 0x5000;
std::string g_active_rec_label;

Recording& begin_recording(uint64_t value) {
    Recording& r = recordings[rec_slot_idx++ % kRecordings];
    r.value = value;
    r.part = ++rec_part_next;
    r.cmd = (VkCommandBuffer)(uintptr_t)(g_next_nvn_cb++);
    g_cb_names[r.cmd] = g_active_rec_label.empty() ? ("nvn_rec@" + std::to_string(value)) : g_active_rec_label;
    return r;
}

void submit_recording(Recording& r, bool signal_value = true, uint64_t signal_at = 0) {
    uint64_t seq = 0;
    if (rec_timeline) {
        seq = ++rec_seq;
        std::lock_guard mk(rec_map_mu);
        for (uint64_t v : rec_open_values) value_rec[v] = std::max(value_rec[v], seq);
        if (r.value) value_rec[r.value] = std::max(value_rec[r.value], seq);
        rec_open_values.clear();
        rec_map_cv.notify_all();
    }
    VkSemaphoreSubmitInfo sigs[2]{};
    uint32_t nsig = 0;
    if (signal_value) {
        sigs[nsig].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        sigs[nsig].semaphore = timeline;
        sigs[nsig].value = signal_at ? signal_at : r.value;
        nsig++;
    }
    if (seq) {
        sigs[nsig].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        sigs[nsig].semaphore = rec_timeline;
        sigs[nsig].value = seq;
        nsig++;
    }
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = r.cmd;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    si.signalSemaphoreInfoCount = nsig;
    si.pSignalSemaphoreInfos = nsig ? sigs : nullptr;
    std::lock_guard lk(dev.present_mu);
    vkx::vkQueueSubmit2(dev.queue, 1, &si, VK_NULL_HANDLE);
    if (signal_value) note_timeline_sent(signal_at ? signal_at : r.value);
    if (seq) note_seq_sent(seq);
}

uint64_t completed() {
    uint64_t v = 0;
    vkx::vkGetSemaphoreCounterValue(dev.device, timeline, &v);
    return v;
}

bool g_async_mode = false;
bool async_on() { return g_async_mode; }
bool dump_on() { return false; }
bool dump_pending() { return false; }
void dump_write() {}
bool sync_waits_on() { return !async_on() && !dump_on(); }
bool per_queue_fences_off() { return false; }
bool readback_early_on() { return false; }
bool memory_split_wanted() { return false; }
void memory_sync() {}
void memory_take_capture(uint64_t, uint64_t) {}
void memory_collect_written() {}
void memory_check_submit(uint64_t) {}
void memory_capture_now(uint64_t, uint64_t) {}
void memory_begin_submission() {}
void memory_gpu_writes_begin() {}
void memory_end_submission(VkCommandBuffer, uint64_t) {}
bool memory_sparse_wait(VkSemaphoreSubmitInfo*) { return false; }
void memory_recording_value(uint64_t, uint64_t) {}
void submit_memory_work(uint64_t) {}
void submit_engine_with_mirrors(engine::EngList*, uint64_t, bool, uint64_t) {}
void ub_prune(uint64_t) {}
void ub_active_recompute(const ReplayStream&) {}
void flush_ub_updates(VkCommandBuffer) {}
void use_queue_state(uint64_t) {}
void end_pass(VkCommandBuffer) {}
void full_barrier(VkCommandBuffer, const char*) {}
void occ_copy_part(VkCommandBuffer) {}
void occ_visible_ahead(const uint64_t*, int, int, const uint8_t*) {}
void rec_open(uint64_t) {}
void rec_close() {}
void rb_span_begin(uint64_t, uint64_t) {}
void rb_span_close() {}
bool rb_writers_on() { return false; }
void texture_ahead_run() {}
void temporal_prewarm(VkCommandBuffer) {}
void queue_flush_locked() {}
uint64_t queue_flush_for(int, uint64_t = UINT64_MAX) { return 0; }
uint64_t time_left(uint64_t t, uint64_t s) { return t == UINT64_MAX ? t : s < t ? t - s : 0; }
enum { FR_WAIT = 0 };
void gf_note_value(uint64_t) {}
int64_t gf_waited_ns [[maybe_unused]] = 0;
int64_t gf_now() { return 0; }
void gate_need_value(uint64_t) {}
bool fps_breakdown_on() { return false; }
struct FpsFenceWait { explicit FpsFenceWait(bool) {} };
struct FpsRender {
    FpsRender() {}
    ~FpsRender() {}
};
struct FpsWait { explicit FpsWait(int) {} };
int fps_gpu_wait_kind() { return 0; }
bool gtl_on() { return false; }
int64_t gtl_now() { return 0; }
void gtl_line(char, uint64_t, int64_t, int64_t, int64_t, int64_t) {}
struct ReplayPin {
    ReplayPin() {}
    ~ReplayPin() {}
};
struct SlowWatch {
    explicit SlowWatch(const char*) {}
    ~SlowWatch() {}
};
struct GpuWaiter {
    explicit GpuWaiter(bool) {}
    ~GpuWaiter() {}
};
namespace rec {
enum Bound { B_vkQueueSubmit2 };
inline void boundary(Bound) {}
struct Settled {
    Settled() {}
    ~Settled() {}
};
} // namespace rec
std::mutex sync_order_mu, submit_order_mu;
struct nvn_tex {};
struct nvn_view {};
struct nvn_samp_par {};
struct nvn_prog {};
struct Job;
void enqueue(Job&&);
void do_texture_released(const nvn_tex*) {}
void do_program_released(const nvn_prog*) {}
void bh_note_waits(const uint64_t*, int) {}
void bh_note_eng_waits(const engine::EngList*) {}
TurfActorSnapshot capture_turf_actor() { return {}; }
void do_submit(const uint64_t*, int, const TurfActorSnapshot&) {}
void ensure_sync_watch() {}
void device_lost(const char* = "") {}
const void* reflex_submit_id(const void* next, uint64_t = ~0ull) { return next; }
VkResult submit_or_retry(const VkSubmitInfo2& si, VkFence f) {
    return vkx::vkQueueSubmit2(dev.queue, 1, &si, f);
}
bool wait_recorded(uint64_t f, uint64_t timeout_ns, int* ok) {
    if (!rec_timeline) return false;
    uint64_t seq = 0;
    {
        std::lock_guard mk(rec_map_mu);
        auto it = value_rec.find(f);
        if (it == value_rec.end()) return false;
        seq = it->second;
    }
    VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    wi.semaphoreCount = 1;
    wi.pSemaphores = &rec_timeline;
    wi.pValues = &seq;
    *ok = (vkx::vkWaitSemaphores(dev.device, &wi, timeout_ns) == VK_SUCCESS) ? 1 : 0;
    return true;
}

std::unordered_map<uint64_t, uint32_t> ev_values;
std::mutex ev_cpu_mu;
std::vector<std::pair<uint64_t, uint32_t>> ev_cpu_pending;
std::atomic<bool> ev_cpu_any{false};
std::atomic<uint64_t> ev_cpu_signals{0}, ev_cpu_settled{0};
std::atomic<bool> ev_wait_in_memory{false};
uint64_t ev_looked = 0;
bool ev_looked_any = false;
std::unordered_set<uint64_t> cpu_events;
std::unordered_map<uint64_t, uint64_t> ev_cpu_captures;
void ev_cpu_apply() {
    if (!ev_cpu_any.load()) return;
    std::lock_guard lk(ev_cpu_mu);
    for (const auto& e : ev_cpu_pending) ev_values[e.first] = e.second, cpu_events.insert(e.first);
    ev_cpu_pending.clear();
    ev_cpu_any.store(false);
}
int64_t st_waits_met [[maybe_unused]] = 0;
std::atomic<int64_t> st_waits_unmet{0};
bool event_wait_met(uint32_t have, uint32_t mode, uint32_t want) {
    return mode == 0 ? have == want : (int32_t)(have - want) >= 0;
}
uint32_t event_value_in(const std::unordered_map<uint64_t, uint32_t>& ev, uint64_t gpu) {
    auto it = ev.find(gpu);
    if (it != ev.end()) return it->second;
    uint32_t v = 0;
    fake_gpu_read(gpu, &v, 4);
    return v;
}

// Mini NVN command stream interpreter for replay_handle (supports NOP_SIGNAL_EVENT, NOP_WAIT_EVENT, and NOP_VK_EXEC/mark test op)
constexpr uint32_t kTestOpLabel = 0xF001;
constexpr uint32_t kTestOpMark = 0xF002;
const uint8_t* replay_handle(VkCommandBuffer&, const uint8_t* p, const TurfActorSnapshot&, bool may_stop) {
    while (p) {
        nvn_op_hdr h;
        std::memcpy(&h, p, sizeof h);
        if (h.op == NOP_END) return nullptr;
        const uint8_t* a = p + 8;
        if (h.op == NOP_SIGNAL_EVENT) {
            nvn_p_signal e;
            std::memcpy(&e, a, sizeof e);
            ev_cpu_apply();
            auto it = ev_values.find(e.gpu);
            uint32_t old = it != ev_values.end() ? it->second : 0;
            ev_values[e.gpu] = (e.mode == NVN_EVENT_SIGNAL_MODE_ADD) ? old + e.value : e.value;
            record_event("nvn_signal:" + std::to_string(e.gpu) + "=" + std::to_string(ev_values[e.gpu]));
        } else if (h.op == NOP_WAIT_EVENT) {
            nvn_p_wait_event w;
            std::memcpy(&w, a, sizeof w);
            ev_cpu_apply();
            uint32_t have = event_value_in(ev_values, w.gpu);
            if (!event_wait_met(have, w.mode, w.value) && may_stop) return p;
            record_event("nvn_wait:" + std::to_string(w.gpu) + "==" + std::to_string(w.value));
        } else if (h.op == kTestOpLabel) {
            uint64_t tag = 0;
            std::memcpy(&tag, a, 8);
            g_active_rec_label = "H" + std::to_string(tag);
            if (rec_cur) g_cb_names[rec_cur->cmd] = g_active_rec_label;
            record_event("replay:H" + std::to_string(tag));
        } else if (h.op == kTestOpMark) {
            uint64_t tag = 0;
            std::memcpy(&tag, a, 8);
            record_mark("H" + std::to_string(tag));
        }
        p += h.size;
    }
    return nullptr;
}

struct SettingsStart {
    int queue_hold_ms = 0;
    int wait_hold_us = 2001;   // (2000 us = 2 ms hold before sync_drain)
    int hold_gpu_ms = 0;
};
SettingsStart settings_start() { return {}; }

} // namespace

void draw_state_disturbed() { g_memo_resets.fetch_add(1); }

void texture_written(Texture* tex, const char* why) {
    if (!tex) return;
    if (engine::EngList* el = engine::engine_list_of_ctx()) {
        el->marks.push_back({engine::kEngMarkTextureWritten, reinterpret_cast<uint64_t>(tex),
                             reinterpret_cast<uint64_t>(why)});
        return;
    }
    record_mark(std::string("tex:") + std::to_string(reinterpret_cast<uintptr_t>(tex)) + ":" + (why ? why : "?"));
}

void memory_stamp_gpu(uint64_t guest, uint64_t size) {
    if (!size) return;
    if (engine::EngList* el = engine::engine_list_of_ctx()) {
        el->marks.push_back({engine::kEngMarkMemoryStampGpu, guest, size});
        return;
    }
    record_mark("mem:" + std::to_string(guest) + "+" + std::to_string(size));
}

void memory_eng_direct_write(uint64_t, uint64_t) {}
void memory_note_gpu_write(uint64_t, uint64_t) {}
void report_counter_write(uint64_t, uint64_t, uint64_t, uint64_t[2]) {}
void memory_capture_submit() {}
uint64_t memory_check_capture_seq() { return 0; }
void memory_check_expect_capture(uint64_t) {}
void texture_gpu_wrote(uint64_t, uint64_t) {}

namespace cxx_escape {
template <class F>
void spawn_needed(const char*, F&&) {}
} // namespace cxx_escape
namespace {
#include "vk_replay_scheduler_cut.inc"
std::deque<Job> g_async_jobs;
std::mutex g_async_mu;
void enqueue(Job&& j) {
    if (j.kind == JOB_SUBMIT) {
        j.value = ++q_values;
    }
    std::lock_guard lk(g_async_mu);
    g_async_jobs.push_back(std::move(j));
}
} // namespace

namespace engine {
#include "vk_replay_engine_cut.inc"
} // namespace engine

} // namespace mkwvk

// ---- Test cases ----
namespace {
using namespace mkwvk;
using namespace mkwvk::engine;

const char* g_running = "";
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s: %s\n", g_running, what);
    std::exit(1);
}

struct StreamBuilder {
    std::vector<uint8_t> buf;
    void add_op(uint32_t op, const void* payload, uint32_t psz) {
        uint32_t sz = (8 + psz + 7) & ~7u;
        size_t at = buf.size();
        buf.resize(at + sz, 0);
        nvn_op_hdr h{op, sz};
        std::memcpy(buf.data() + at, &h, 8);
        if (psz) std::memcpy(buf.data() + at + 8, payload, psz);
    }
    void label(uint64_t id) { add_op(kTestOpLabel, &id, 8); }
    void mark(uint64_t id) { add_op(kTestOpMark, &id, 8); }
    void signal(uint64_t gpu, uint32_t val, uint32_t mode = 0) {
        nvn_p_signal s{gpu, mode, val};
        add_op(NOP_SIGNAL_EVENT, &s, sizeof s);
    }
    void wait_ev(uint64_t gpu, uint32_t val, uint32_t mode = 0) {
        nvn_p_wait_event w{gpu, mode, val};
        add_op(NOP_WAIT_EVENT, &w, sizeof w);
    }
    uint64_t end() {
        add_op(NOP_END, nullptr, 0);
        return reinterpret_cast<uint64_t>(buf.data());
    }
};

EngList* make_eng_list(const std::string& name) {
    auto* l = new EngList();
    static uint64_t next_cb = 0x90000;
    l->cmd = (VkCommandBuffer)(uintptr_t)(next_cb++);
    g_cb_names[l->cmd] = name;
    return l;
}

void queue_order_kept() {
    StreamBuilder b1, b2;
    b1.label(1);
    uint64_t h1 = b1.end();
    b2.label(2);
    uint64_t h2 = b2.end();

    EngList* e = make_eng_list("E");
    const uint64_t q3 = 0x3000;

    submit_q(&h1, 1, q3);
    const uint64_t f1 = fence_q(q3);
    const uint64_t ve = list_submit(reinterpret_cast<MkwVkEngList*>(e), q3);
    check(ve == f1 + 1, "list_submit takes the next value of queue 3's fence order");
    check(fence_q(q3) == ve, "fence_q reflects engine submission on queue 3");
    submit_q(&h2, 1, q3);
    const uint64_t f2 = fence_q(q3);
    check(f2 == ve + 1, "H2 takes value after engine list");

    std::vector<std::string> submits;
    for (const auto& s : g_events_log)
        if (s.rfind("submit:", 0) == 0) submits.push_back(s);
    check(submits.size() == 3, "all three submissions reached vkQueueSubmit2");
    check(submits[0] == "submit:H1" && submits[1] == "submit:E" && submits[2] == "submit:H2",
          "submit order is H1, E, H2");
    check(g_memo_resets.load() >= 1, "replay state memos reset after engine list");
}

void engine_list_waits_for_replayed_signal() {
    // Queue 3 submits E waiting on event X (via nvn_event guest object), then Queue 0 submits H0 signaling X.
    const uint64_t ev_obj = 0x77000;
    const uint64_t ev_gpu = 0xAA0010;
    {
        std::lock_guard lk(g_mem_mu);
        nvn_event ne{};
        ne.magic = NVN_MAGIC('E', 'V', 'N', 'T');
        ne.gpu = ev_gpu;
        g_events_mem[ev_obj] = ne;
        g_gpu_words[ev_gpu] = 0;
    }

    EngList* e = make_eng_list("E");
    e->events.push_back({kEngEventWait, MkwVkEngEvent{ev_obj, 1, 0}, 0});
    const uint64_t q3 = 0x3000, q0 = 0x1000;

    const uint64_t ve = list_submit(reinterpret_cast<MkwVkEngList*>(e), q3);
    check(ve == 1, "E gets value 1");
    {
        std::lock_guard lk(g_log_mu);
        check(g_events_log.empty(), "E stopped at unmet wait and was NOT submitted before H0");
    }

    StreamBuilder b0;
    b0.label(0);
    b0.signal(ev_gpu, 1, 0);
    uint64_t h0 = b0.end();
    submit_q(&h0, 1, q0);

    std::vector<std::string> submits;
    for (const auto& s : g_events_log)
        if (s.rfind("submit:", 0) == 0) submits.push_back(s);
    check(submits.size() == 2, "both H0 and E submitted after H0 signaled X");
    check(submits[0] == "submit:H0" && submits[1] == "submit:E", "E submitted after H0's signal");
    check(completed() >= 2, "timeline advances once E (1) and H0 (2) have both submitted");
}

void replayed_wait_sees_engine_signal() {
    // Queue 0 submits H3 waiting on event X, then Queue 3 submits E signaling X.
    const uint64_t ev_gpu = 0xBB0020;
    {
        std::lock_guard lk(g_mem_mu);
        g_gpu_words[ev_gpu] = 0;
    }
    const uint64_t q0 = 0x1000, q3 = 0x3000;

    StreamBuilder b3;
    b3.wait_ev(ev_gpu, 1, 0);
    b3.label(3);
    uint64_t h3 = b3.end();
    submit_q(&h3, 1, q0);
    {
        std::lock_guard lk(g_log_mu);
        for (const auto& s : g_events_log)
            check(s != "submit:H3" && s != "replay:H3", "H3 stopped at unmet wait for X");
    }

    EngList* e = make_eng_list("E");
    e->events.push_back({kEngEventSignal, MkwVkEngEvent{ev_gpu, 1, 0}, 0});
    list_submit(reinterpret_cast<MkwVkEngList*>(e), q3);

    std::vector<std::string> submits;
    for (const auto& s : g_events_log)
        if (s == "submit:E" || (s.rfind("submit:H", 0) == 0)) submits.push_back(s);
    check(submits.size() == 2, "both E and H3 submitted");
    check(submits[0] == "submit:E" && submits[1] == "submit:H3", "H3 resumed and submitted after E");
}

void wait_before_replay_submits() {
    // Case 1: E is stopped in qruns (not yet submitted to driver); game thread calls engine::wait(ve, 1s).
    const uint64_t ev_gpu = 0xCC0030;
    const uint64_t q3 = 0x3000;
    g_auto_advance_timeline.store(false);

    EngList* e = make_eng_list("E");
    e->events.push_back({kEngEventWait, MkwVkEngEvent{ev_gpu, 1, 0}, 0});
    const uint64_t ve = list_submit(reinterpret_cast<MkwVkEngList*>(e), q3);
    check(ve == 1, "E assigned value 1");
    check(engine::wait(ve, 0) == 0, "poll wait(ve, 0) returns 0 before submit/completion");

    // Advance the fake timeline on a helper thread once vkQueueSubmit2 submits E
    std::atomic<bool> saw_submit{false};
    std::thread gpu([&] {
        for (int i = 0; i < 200; i++) {
            {
                std::lock_guard lk(g_log_mu);
                for (const auto& s : g_events_log)
                    if (s == "submit:E") saw_submit.store(true);
            }
            if (saw_submit.load()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        std::lock_guard lk(g_vk_mu);
        g_timeline_done = ve;
        g_rec_timeline_done = 100;
        g_vk_cv.notify_all();
    });

    const auto t0 = std::chrono::steady_clock::now();
    const int ok = engine::wait(ve, 1000000000ull);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    gpu.join();
    check(ok == 1, "wait returns 1 once E is submitted and timeline passes");
    check(saw_submit.load(), "wait forced/waited for E to be submitted");
    check(ms < 1000, "no hang within 1 s");

    // Case 2: async_on() == true (render thread has not dequeued E yet when game thread calls wait)
    g_async_mode = true;
    EngList* e2 = make_eng_list("E_ASYNC");
    const uint64_t ve2 = list_submit(reinterpret_cast<MkwVkEngList*>(e2), q3);
    check(ve2 == 2, "async E assigned value 2");
    std::thread render_thread([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        Job j;
        {
            std::lock_guard lk(g_async_mu);
            check(!g_async_jobs.empty(), "engine submit job was enqueued");
            j = std::move(g_async_jobs.front());
            g_async_jobs.pop_front();
            check(j.eng != nullptr, "enqueued job carries engine list");
        }
        g_auto_advance_timeline.store(true);
        submit_engine_job(static_cast<EngList*>(j.eng), j.value, j.queue);
    });
    const auto t1 = std::chrono::steady_clock::now();
    const int ok2 = engine::wait(ve2, 1000000000ull);
    const auto ms2 = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count();
    render_thread.join();
    g_async_mode = false;
    check(ok2 == 1, "async wait returns 1 once render thread submits E and timeline passes");
    check(ms2 < 1000, "async wait does not hang within 1 s");
}

void marks_applied_at_submit_in_order() {
    const uint64_t q3 = 0x3000;
    EngList* e = make_eng_list("E");
    Texture* texA = reinterpret_cast<Texture*>(uintptr_t(0xDEAD00));

    // Record marks under EngBind (must defer into e->marks, not mutate g_marks_log!)
    {
        EngBind bind(*e);
        texture_written(texA, "compute");
        memory_stamp_gpu(0x4000, 0x1000);
    }
    check(g_marks_log.empty(), "marks deferred during EngBind recording, not applied yet");
    check(e->marks.size() == 2, "two marks recorded on EngList");

    // Discarded list never applies marks
    EngList* disc = make_eng_list("DISC");
    {
        EngBind bind(*disc);
        memory_stamp_gpu(0x9999, 0x100);
    }
    delete disc;
    check(g_marks_log.empty(), "discarded list never applies marks");

    StreamBuilder b1, b2;
    b1.label(1);
    b1.mark(1);
    uint64_t h1 = b1.end();
    b2.label(2);
    b2.mark(2);
    uint64_t h2 = b2.end();

    submit_q(&h1, 1, q3);
    list_submit(reinterpret_cast<MkwVkEngList*>(e), q3);
    submit_q(&h2, 1, q3);

    check(g_marks_log.size() == 4, "all 4 marks applied (H1, E.tex, E.mem, H2)");
    check(g_marks_log[0] == "H1", "mark 0 is H1");
    check(g_marks_log[1].rfind("tex:", 0) == 0 && g_marks_log[1].find("compute") != std::string::npos,
          "mark 1 is E's texture_written");
    check(g_marks_log[2] == "mem:16384+4096", "mark 2 is E's memory_stamp_gpu");
    check(g_marks_log[3] == "H2", "mark 3 is H2");
}

struct Case {
    const char* name;
    void (*run)();
};
const Case kCases[] = {
    {"queue_order_kept", queue_order_kept},
    {"engine_list_waits_for_replayed_signal", engine_list_waits_for_replayed_signal},
    {"replayed_wait_sees_engine_signal", replayed_wait_sees_engine_signal},
    {"wait_before_replay_submits", wait_before_replay_submits},
    {"marks_applied_at_submit_in_order", marks_applied_at_submit_in_order},
};
} // namespace

namespace vkx {
PFN_vkQueueSubmit2 vkQueueSubmit2 = mkwvk::fake_queue_submit2_ctrl;
PFN_vkGetSemaphoreCounterValue vkGetSemaphoreCounterValue = mkwvk::fake_get_sem;
PFN_vkWaitSemaphores vkWaitSemaphores = mkwvk::fake_wait_sem;
PFN_vkEndCommandBuffer vkEndCommandBuffer = mkwvk::fake_end_cb;
PFN_vkBeginCommandBuffer vkBeginCommandBuffer = mkwvk::fake_begin_cb;
PFN_vkResetCommandPool vkResetCommandPool = mkwvk::fake_reset_pool;
PFN_vkResetFences vkResetFences = mkwvk::fake_reset_fences;
PFN_vkWaitForFences vkWaitForFences = mkwvk::fake_wait_fences;
} // namespace vkx

int main(int argc, char** argv) {
    dev.device = (VkDevice)(uintptr_t)0xde71ce;
    dev.queue = (VkQueue)(uintptr_t)0x9000;
    g_host.gpu_read = mkwvk::fake_gpu_read;
    for (const Case& c : kCases) {
        if (argc != 2 || std::strcmp(argv[1], c.name) != 0) continue;
        g_running = c.name;
        c.run();
        std::printf("PASS: %s\n", c.name);
        return 0;
    }
    std::printf("FAIL: unknown case %s\n", argc == 2 ? argv[1] : "(none)");
    return 2;
}
