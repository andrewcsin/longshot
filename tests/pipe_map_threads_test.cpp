// tests/test_pipe_map_threads.py's fixture: vk_draw.cpp's pipeline map (PipeEntry, pipelines, pipe_entry, compute_pipeline_publish)
// and graphics_pipeline's worker job, cut from the source, on threads. One case a process: argv[1].
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#endif
#include "vk_direct_ctx.h"
#include "quick_pipe.h"

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL: %s: line %d: %s\n", which, __LINE__, #c); std::exit(1); } } while (0)

namespace {
const char* which = "";
}

namespace mkwvk {
template <class H> H handle(uint64_t v) { return reinterpret_cast<H>(uintptr_t(v)); }

// ---- stand-ins for what the cut code names
struct { VkDevice device = handle<VkDevice>(0x1234); } dev;
std::mutex destroyed_mu;
std::vector<VkPipeline> destroyed;
void vkDestroyPipeline(VkDevice, VkPipeline p, const VkAllocationCallbacks*) {
    std::lock_guard lk(destroyed_mu);
    destroyed.push_back(p);
}
void logf(const char*, ...) {}
struct Program {
    uint64_t key = 0;
    std::atomic<VkPipeline> compute_pipeline{VK_NULL_HANDLE};
};
struct NvnState { uint32_t words[64]{}; };   // (copied into the job, as the draw's state is)
struct Targets { int n = 1; };
struct UseCounters { int made_how = 0; };
thread_local UseCounters use_counters;       // (vk_programs.h: the thread's own, plain)
thread_local bool slow_full_build = false;   // (vk_draw.cpp: the thread's own, plain)
std::atomic<int> builds{0};
bool program_cache_complete_graphics(const Program&) { return true; }
VkPipeline build_graphics(const Program& p, const NvnState& s, const Targets&, VkPrimitiveTopology, int part = -1, bool* = nullptr) {
    builds++;
    use_counters.made_how = 3;
    return handle<VkPipeline>(p.key << 8 | s.words[0] << 4 | (uint64_t)(part + 1));
}
std::atomic<int> predicted{0};
void predicted_use(int) { predicted++; }
std::vector<std::function<void()>> queued;   // (jobs the job pushes: not run here)
void jobs_push(std::function<void()> fn, bool = false, const std::atomic<bool>* = nullptr, std::function<void()> = {}) {
    queued.push_back(std::move(fn));
}
void gpl_build_cold(const Program&, const NvnState&, const Targets&, VkPrimitiveTopology, int, uint64_t) {}

// ---- every context object of the translator's files, poisoned: their accessors read the bound context's slots
struct Poisoned { int x = 0; };
/* POISON */

// ---- the real code
/* PIPE_MAP */

/* JOB_STRUCT */;
/// graphics_pipeline's worker job, made as graphics_pipeline makes it and run here
void run_job(PipeEntry* e, const Program* p, const NvnState& s, const Targets& at, VkPrimitiveTopology topo, bool predicted) {
    auto job = std::make_shared<Job>();
    job->e = e, job->p = p, job->s = s, job->at = at, job->topo = topo, job->cold[0] = 0, job->cold[1] = 0;
    job->predicted = predicted;
    /* JOB_BUILD */;
    build();
}
}  // namespace mkwvk

using namespace mkwvk;

// ---- the poison context: a DirectCtx on a page nothing may read; a read of it ends the process with "CONTEXT READ"
namespace {
char* poison_page = nullptr;
size_t poison_size = 0;
bool in_poison(const void* a) {
    const char* p = static_cast<const char*>(a);
    return poison_page && p >= poison_page && p < poison_page + poison_size;
}
void context_read() {
    std::fprintf(stdout, "CONTEXT READ: %s\n", which);
    std::fflush(stdout);
    std::_Exit(3);
}
#ifdef _WIN32
LONG WINAPI on_fault(EXCEPTION_POINTERS* x) {
    const EXCEPTION_RECORD* r = x->ExceptionRecord;
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2 &&
        in_poison(reinterpret_cast<const void*>(r->ExceptionInformation[1])))
        context_read();
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
void on_fault(int, siginfo_t* info, void*) {
    if (in_poison(info->si_addr)) context_read();
    std::_Exit(4);
}
#endif
DirectCtx* poison_ctx() {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    poison_size = (sizeof(DirectCtx) + si.dwPageSize - 1) / si.dwPageSize * si.dwPageSize;
    poison_page = static_cast<char*>(VirtualAlloc(nullptr, poison_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
#else
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    poison_size = (sizeof(DirectCtx) + page - 1) / page * page;
    void* m = mmap(nullptr, poison_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    poison_page = m == MAP_FAILED ? nullptr : static_cast<char*>(m);
#endif
    if (!poison_page) std::_Exit(5);
    DirectCtx* c = new (poison_page) DirectCtx();
    c->kind = CtxKind::Direct;   // (never registered: ctx_all_past does not walk it)
#ifdef _WIN32
    DWORD old;
    VirtualProtect(poison_page, poison_size, PAGE_NOACCESS, &old);
    AddVectoredExceptionHandler(1, on_fault);
#else
    mprotect(poison_page, poison_size, PROT_NONE);
    struct sigaction sa {};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
#endif
    return c;
}
/// fn on a thread of its own, which has the poison context bound (as a worker running a job pushed from a Direct context must
/// not read any context: its own is not the drawing one's)
void on_poisoned_thread(const std::function<void()>& fn) {
    DirectCtx* poison = poison_ctx();
    std::thread t([&] {
        CtxBind bind(*poison);
        fn();
    });
    t.join();
}

void one_build_per_key() {
    constexpr int kThreads = 8, kCalls = 20000, kKeys = 500;
    std::atomic<int> made{0};
    std::vector<std::vector<PipeEntry*>> got(kThreads, std::vector<PipeEntry*>(kKeys, nullptr));
    std::atomic<bool> go{false};
    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; t++)
        ts.emplace_back([&, t] {
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            uint64_t x = 0x9e3779b97f4a7c15ull * (uint64_t)(t + 1);
            for (int i = 0; i < kCalls; i++) {
                x ^= x << 13, x ^= x >> 7, x ^= x << 17;
                const int k = (int)(x % kKeys);
                bool made_here = true;
                PipeEntry* e = pipe_entry(0x5000 + (uint64_t)k, made_here);
                CHECK(e);
                if (made_here) {   // (the one caller that builds it)
                    made++;
                    e->pipeline.store(handle<VkPipeline>(0x5000 + (uint64_t)k), std::memory_order_relaxed);
                    e->ready.store(true, std::memory_order_release);
                }
                CHECK(!got[t][k] || got[t][k] == e);
                got[t][k] = e;
            }
        });
    go.store(true, std::memory_order_release);
    for (auto& t : ts) t.join();
    CHECK(made.load() == kKeys);
    for (int k = 0; k < kKeys; k++) {
        PipeEntry* first = nullptr;
        for (int t = 0; t < kThreads; t++) {
            if (!got[t][k]) continue;
            if (!first) first = got[t][k];
            CHECK(got[t][k] == first);
        }
        CHECK(first && first->ready.load() && first->pipeline.load() == handle<VkPipeline>(0x5000 + (uint64_t)k));
        CHECK(pipe_find(0x5000 + (uint64_t)k) == first);
    }
    // (the precompile's: an entry it puts is ready with its pipeline; one already there keeps its own, and the put is refused)
    CHECK(pipe_entry_put(0x9000, handle<VkPipeline>(0x9001)));
    CHECK(pipe_find(0x9000) && pipe_find(0x9000)->ready.load() && pipe_find(0x9000)->pipeline.load() == handle<VkPipeline>(0x9001));
    CHECK(!pipe_entry_put(0x5000, handle<VkPipeline>(0x9002)));
    CHECK(pipe_find(0x5000)->pipeline.load() == handle<VkPipeline>(0x5000));
}

void compute_publish_once() {
    constexpr int kThreads = 8;
    for (int round = 0; round < 40; round++) {   // (each round 8 threads at once: few, so a loaded runner keeps up)
        Program p;
        destroyed.clear();
        std::atomic<int> won{0};
        std::atomic<bool> go{false};
        std::vector<std::thread> ts;
        for (int t = 0; t < kThreads; t++)
            ts.emplace_back([&, t] {
                while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
                if (compute_pipeline_publish(p, handle<VkPipeline>(0x100 + (uint64_t)t))) won++;
            });
        go.store(true, std::memory_order_release);
        for (auto& t : ts) t.join();
        const VkPipeline kept = p.compute_pipeline.load();
        CHECK(won.load() == 1 && kept);
        CHECK(destroyed.size() == kThreads - 1);   // (each loser destroyed its own, never the program's)
        for (VkPipeline d : destroyed) CHECK(d != kept);
        CHECK(!compute_pipeline_publish(p, VK_NULL_HANDLE) && p.compute_pipeline.load() == kept);   // (nothing made: nothing lost)
    }
}

void job_reads_no_context_state() {
    Program p;
    p.key = 0x77;
    PipeEntry e;
    NvnState s;
    s.words[0] = 5;
    on_poisoned_thread([&] { run_job(&e, &p, s, Targets{}, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, true); });
    CHECK(builds.load() == 1 && predicted.load() == 1);
    CHECK(e.ready.load() && e.pipeline.load() == handle<VkPipeline>(0x77 << 8 | 5 << 4));
    CHECK(e.how.load() == 3);
}

/// (the instrument: a context object read on the poisoned thread ends the process, as job_reads_no_context_state relies on)
void poison_trips() {
    on_poisoned_thread([] { std::printf("%d\n", POISON_PROBE().x); });
}
}  // namespace

int main(int argc, char** argv) {
    const std::string c = argc > 1 ? argv[1] : "";
    which = argv[argc > 1 ? 1 : 0];
    if (c == "one_build_per_key") one_build_per_key();
    else if (c == "compute_publish_once") compute_publish_once();
    else if (c == "job_reads_no_context_state") job_reads_no_context_state();
    else if (c == "poison_trips") poison_trips();
    else return std::fprintf(stderr, "no case %s\n", c.c_str()), 2;
    std::printf("PASS: %s\n", c.c_str());
    return 0;
}
