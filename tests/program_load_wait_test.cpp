// The load a create call queues and the first draw that needs it (gpu/vk/vk_programs.cpp: LoadJob, load_done, load_publish,
// programs_load_wait and programs_retire_freed, cut from the source by tests/test_program_load_wait.py), on stand-ins for the
// programs' lists and the job's work. A first use before any worker began the job runs it itself; one that comes while a
// worker runs it waits for it; either way what the job read is in the programs' lists once when the wait returns, and a worker
// that takes the job later does nothing. With RX_VK_LOAD_RETIRE=1 (this runs with it set and unset), a job no draw asked for
// is published at the replay's part of the free call of its unit's last program (programs_freed, then programs_retire_freed
// with that call's serial, both the source's), and one not done then at the next present or release once it is
// (programs_retire_ready); unset, nothing of that is noted or kept. The jobs are queued by the source's load_queue.
#include <atomic>
#include <chrono>
#include <string>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../gpu/vk/program_life.h"
#include "../gpu/vk/compat/longshot_env.h"

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
using Clock = std::chrono::steady_clock;
struct Program {
    uint64_t key = 0, variant = 1;
};
std::mutex shader_mu, life_mu;
std::unordered_map<uint64_t, std::vector<std::unique_ptr<Program>>> programs;
struct {
    std::atomic<int64_t> load_pipes{0}, load_pipes_cold{0}, load_pipes_deferred{0}, units_queued{0}, freed{0}, freed_undrawn{0};
    std::atomic<int64_t> units_loaded{0}, units_run_by_draw{0}, units_waited{0}, unit_wait_ns{0}, units_retired{0};
    std::atomic<int64_t> load_wait_lookups{0}, load_wait_misses{0}, retire_passes{0}, retire_ns{0};
} census;
std::atomic<bool> programs_life_flag{false};
void logf(const char*, ...) {}
program_life::Table table;
// (programs_freed's: the program, the life log off, loads at create on)
struct nvn_prog { uint64_t serial; };
bool programs_life_on() { return false; }
bool programs_load_at_create() { return true; }
void program_created_forget(uint64_t) {}
struct Life { bool is_freed = false, used = false; Clock::time_point created, freed; };
std::unordered_map<uint64_t, Life> lives;
std::deque<std::pair<Clock::time_point, uint64_t>> freed_serials;
constexpr double kFreedKeepS = 10;
std::atomic<int64_t> game_presents{0};
double secs(Clock::time_point) { return 0; }
double ms_between(Clock::time_point, Clock::time_point) { return 0; }
#include "load_types.inc"
std::atomic<int> works{0};
std::atomic<bool> hold{false};
// Run the renderer's graphics-note loop with a controllable pipeline source.
struct NoteAt { unsigned variant, at, key; };
struct PipeNote {};
using VkPipeline = int;
std::atomic<bool> hold_read{false};
std::atomic<int> reads{0};
bool pipe_note_at(FILE*, unsigned, PipeNote*) {
    reads++;
    while (hold_read.load()) std::this_thread::yield();
    return true;
}
std::vector<uint64_t> deferred_keys;
void pipeline_defer(unsigned key) { deferred_keys.push_back(key); }
bool pipeline_keep_ready(unsigned, VkPipeline) { return true; }
std::atomic<int> probes{0};
struct {
    VkPipeline graphics(const Program&, const PipeNote&) {
        probes++;
        while (hold.load()) std::this_thread::yield();
        return 1;
    }
} source;
void load_work(LoadJob& job) {
    works++;
    const std::pair<int, std::vector<NoteAt>> records{0, {{1, 0, 1}, {2, 1, 9}, {1, 2, 2}}};
    const auto* notes = &records;
    auto note = std::make_unique<PipeNote>();
    FILE* notes_in = nullptr;
    const int reads_before = reads.load();
    int64_t bytes = 0;
    for (const uint64_t key : job.keys) {
        auto p = std::make_unique<Program>();
        p->key = key;
        size_t built = 0, left = 0;   // (load_work's: whether the program's modules may go once its notes are built)
#include "load_graphics_notes.inc"
        (void)built, (void)left;
        job.made.push_back({key, std::move(p)});
    }
    CHECK(bytes == (reads.load() - reads_before) * (int64_t)sizeof(PipeNote));
}
void load_wait_note(int64_t) {}   // (the safety net of the default, gpu/vk/vk_programs.cpp: not here)
void programs_retire_ready();
#include "load_functions.inc"

// (as load_at_create: the program's serial (unit * 10) made, its unit loading, the job queued by the source's load_queue)
std::shared_ptr<LoadJob> queue_job(uint64_t unit, std::vector<uint64_t> keys) {
    {
        std::lock_guard lk(life_mu);
        CHECK(table.create(unit * 10, unit, true));
        table.loading(unit);
    }
    load_queue(unit, false, std::move(keys));
    std::lock_guard lk(jobs_mu);
    return job_queue.back();
}
// what a worker does with a job it takes from the queue (load_worker's body, without its wait)
void worker_takes(const std::shared_ptr<LoadJob>& job) {
    int queued = 0;
    if (!job->state.compare_exchange_strong(queued, 1)) return;
    load_work(*job);
    load_done(*job);   // (a worker never publishes: it never takes shader_mu)
}

int main() {
    // no job for the key: nothing happens, nothing waits
    {
        std::lock_guard lk(shader_mu);
        programs_load_wait(99);
    }
    CHECK(works == 0 && programs.empty());
    // a first use before any worker began the job: run here, published before the wait returns, counted
    auto a = queue_job(1, {11, 12});
    {
        std::lock_guard lk(shader_mu);
        programs_load_wait(12);
        CHECK(programs[11].size() == 1 && programs[12].size() == 1);
    }
    CHECK(deferred_keys == std::vector<uint64_t>({1, 2, 1, 2}));
    CHECK(probes == 0 && reads == 0 && census.load_pipes_deferred == 4);  // A draw running its own load only needs the program.
    CHECK(works == 1 && census.units_run_by_draw == 1 && census.units_waited == 0 && census.units_loaded == 1);
    CHECK(jobs_in_flight == 0 && job_by_key.empty());
    CHECK(table.find(1)->state == program_life::State::Ready);
    worker_takes(a);   // (the worker reaches it in the queue later: nothing to do, nothing published twice)
    CHECK(works == 1 && programs[11].size() == 1 && programs[12].size() == 1);
    {
        std::lock_guard lk(shader_mu);
        programs_load_wait(11);   // (a later pick of the other key: no job any more)
    }
    CHECK(works == 1 && programs[11].size() == 1);
    // a first use while a worker runs the job: waits for it, then publishes what the worker read (the worker's own publish,
    // behind shader_mu, then finds it done)
    auto b = queue_job(2, {21, 22});
    hold = true;
    std::thread worker([&] { worker_takes(b); });
    while (!probes.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::thread release([&] {
        while (!b->draw_waiting.load()) std::this_thread::yield();
        hold = false;
    });
    {
        std::lock_guard lk(shader_mu);
        programs_load_wait(21);
        CHECK(programs[21].size() == 1 && programs[22].size() == 1);   // (in the list when the wait returns: the pick finds it, and translates nothing)
    }
    worker.join(), release.join();
    CHECK(deferred_keys == std::vector<uint64_t>({1, 2, 1, 2, 2, 1, 2}));
    CHECK(probes == 1 && census.load_pipes_deferred == 7);  // The worker finished its in-flight probe and published both keys.
    CHECK(works == 2 && census.units_waited == 1 && census.units_run_by_draw == 1 && programs[21].size() == 1);
    CHECK(census.units_loaded == 2 && jobs_in_flight == 0 && job_by_key.empty());
    // a job a worker finished before any draw asked: ready, and what it read stays the job's (the worker took no lock of the
    // picks') until a pick asks for the key, which then finds it at once, with no wait counted
    auto c = queue_job(3, {31});
    worker_takes(c);
    CHECK(probes == 3);  // With no draw waiting the worker warmed both pipelines.
    CHECK(works == 3 && census.units_loaded == 3 && table.find(3)->state == program_life::State::Ready);
    CHECK(programs.count(31) == 0 && jobs_in_flight == 1);
    {
        std::lock_guard lk(shader_mu);
        programs_load_wait(31);
        CHECK(programs[31].size() == 1);
    }
    CHECK(works == 3 && census.units_waited == 1 && census.units_run_by_draw == 1 && jobs_in_flight == 0 && job_by_key.empty());
    // a job that read nothing (its records were gone): the unit is not ready, and its first use takes the path there was before
    auto d = queue_job(4, {});
    worker_takes(d);
    CHECK(table.find(4)->state == program_life::State::Created && table.use(4) == program_life::Use::Miss && census.units_loaded == 3);
    // A draw arriving during disk I/O can request that exact pipeline later, without a speculative driver call here.
    auto e = queue_job(5, {51});
    const int before = reads.load();
    hold_read = true;
    std::thread reading([&] { worker_takes(e); });
    while (reads.load() == before) std::this_thread::yield();
    std::thread finish_read([&] {
        while (!e->draw_waiting.load()) std::this_thread::yield();
        hold_read = false;
    });
    {
        std::lock_guard lk(shader_mu);
        programs_load_wait(51);
    }
    reading.join();
    finish_read.join();
    CHECK(reads == before + 1 && probes == 3 && census.load_pipes_deferred == 9);
    CHECK(deferred_keys == std::vector<uint64_t>({1, 2, 1, 2, 2, 1, 2, 1, 2}));
    CHECK(works == 5 && programs[51].size() == 1);
    // ---- RX_VK_LOAD_RETIRE: a job no draw ever asked for, at the free call of its unit's last program (programs_freed, the
    // game's thread) and that call's part on the replay (programs_retire_freed with its serial; it takes shader_mu itself) ----
    const bool on = load_retire_on();
    const auto free_call = [](uint64_t serial) {
        const nvn_prog p{serial};
        programs_freed(&p);
    };
    const auto release_part = [](uint64_t serial) { programs_retire_freed(serial); };
    const auto published = [](uint64_t key) {
        std::lock_guard lk(shader_mu);
        return programs.count(key) ? programs[key].size() : 0;
    };
    const auto by_unit = [](uint64_t unit) {
        std::lock_guard lk(jobs_mu);
        return job_by_unit.count(unit);
    };
    CHECK(jobs_in_flight == 1);   // (d: read nothing, never asked for)
    CHECK(by_unit(4) == (on ? 1u : 0u) && (on || job_by_unit.empty()));   // (off: the unit index is never filled)
    free_call(40);
    CHECK(retire_noted == (on ? 1 : 0));
    release_part(40);
    CHECK(retire_noted == 0 && jobs_in_flight == (on ? 0 : 1) && census.units_retired == (on ? 1 : 0) && job_by_unit.empty());
    const int64_t retired0 = census.units_retired;
    // two programs of one unit (serials 70 and 71): the first free notes nothing; the second notes the job, and only that
    // call's part on the replay publishes it, not before
    auto g = queue_job(7, {701, 702});
    {
        std::lock_guard lk(life_mu);
        CHECK(!table.create(71, 7, false));   // (stages met before: no second job)
    }
    worker_takes(g);
    CHECK(published(701) == 0);
    free_call(70);
    CHECK(retire_noted == 0);   // (71 still has those stages)
    release_part(70);
    CHECK(published(701) == 0 && census.units_retired == retired0);
    free_call(71);
    CHECK(retire_noted == (on ? 1 : 0) && published(701) == 0);   // (noted at the game's call; nothing published there)
    release_part(71);
    CHECK(published(701) == (on ? 1u : 0u) && published(702) == (on ? 1u : 0u) && census.units_retired == retired0 + (on ? 1 : 0));
    {
        std::lock_guard lk(shader_mu);
        programs_load_wait(701);   // (a later pick: published once, by whichever came first)
    }
    CHECK(published(701) == 1 && published(702) == 1 && by_unit(7) == 0);
    // two units freed by the game before the replay reaches either release: the first release publishes its own job only; a
    // draw replayed between them publishes the second's (a pick), and the second release then finds it published
    auto x = queue_job(8, {801});
    auto y = queue_job(9, {901});
    worker_takes(x), worker_takes(y);
    free_call(80), free_call(90);
    CHECK(retire_noted == (on ? 2 : 0));
    const int64_t retired1 = census.units_retired;
    release_part(80);
    CHECK(published(801) == (on ? 1u : 0u) && published(901) == 0 && by_unit(9) == (on ? 1u : 0u));
    {
        std::lock_guard lk(shader_mu);
        programs_load_wait(901);   // (the draw between the releases: its pick publishes it)
    }
    CHECK(published(901) == 1);
    release_part(90);
    CHECK(published(901) == 1 && census.units_retired == retired1 + (on ? 1 : 0) && retire_noted == 0 && by_unit(9) == 0);
    {
        std::lock_guard lk(shader_mu);
        programs_load_wait(801);
    }
    // the last program of a unit with no job to retire: one a pick published (c, unit 3), and one never queued: nothing noted
    free_call(30);
    {
        std::lock_guard lk(life_mu);
        CHECK(!table.create(110, 11, false));
    }
    free_call(110);
    CHECK(retire_noted == 0);
    // a burst of 65 last-program frees whose jobs no worker has done yet: their releases keep every one (none dropped), and once
    // the workers are done the replay publishes them with no other free, 64 at most a pass
    std::vector<std::shared_ptr<LoadJob>> burst;
    for (uint64_t u = 100; u < 165; u++) burst.push_back(queue_job(u, {u * 10 + 1}));
    for (uint64_t u = 100; u < 165; u++) free_call(u * 10);
    CHECK(retire_noted == (on ? 65 : 0));
    for (uint64_t u = 100; u < 165; u++) release_part(u * 10);
    CHECK(retire_noted == 0 && retire_waiting.size() == (on ? 65u : 0u) && retire_ready == 0);
    const int64_t retired2 = census.units_retired;
    for (auto& job : burst) worker_takes(job);
    CHECK(retire_ready == (on ? 1 : 0));   // (load_done: the replay is told)
    programs_retire_ready();   // (a present)
    CHECK(census.units_retired == retired2 + (on ? 64 : 0) && retire_waiting.size() == (on ? 1u : 0u) && retire_ready == (on ? 1 : 0));
    programs_retire_ready();
    CHECK(census.units_retired == retired2 + (on ? 65 : 0) && retire_waiting.empty() && retire_ready == 0);
    for (uint64_t u = 100; u < 165; u++) CHECK(published(u * 10 + 1) == (on ? 1u : 0u) && by_unit(u) == 0);
    {
        std::lock_guard lk(shader_mu);
        for (uint64_t u = 100; u < 165; u++) programs_load_wait(u * 10 + 1);
    }
    // a worker that stored 2 under the job's lock and was then set aside (the lock still held): the release does not wait for it
    auto h = queue_job(200, {2001});
    {
        int queued = 0;
        CHECK(h->state.compare_exchange_strong(queued, 1));
    }
    load_work(*h);
    std::unique_lock held(h->mu);
    h->state.store(2, std::memory_order_release);
    free_call(2000);
    std::atomic<bool> released{false};
    std::thread replay([&] { release_part(2000); released = true; });
    const auto t0 = Clock::now();
    while (!released.load() && Clock::now() - t0 < std::chrono::seconds(5)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!released.load()) {
        std::fprintf(stderr, "FAIL:%d the release waited for the job's lock, held by its worker\n", __LINE__);
        std::_Exit(1);
    }
    held.unlock();
    replay.join();
    CHECK(published(2001) == (on ? 1u : 0u));
    {
        std::lock_guard lk(shader_mu);
        programs_load_wait(2001);
    }
    CHECK(published(2001) == 1 && jobs_in_flight == (on ? 0 : 1) && job_by_unit.empty() && retire_waiting.empty());
    {
        // (nothing noted and nothing due: the release's part returns before it takes the picks' lock, here held, as a pick would)
        std::lock_guard lk(shader_mu);
        programs_retire_freed(12345);
    }
    std::printf("program_load_wait: ok (RX_VK_LOAD_RETIRE %s)\n", on ? "on" : "off");
    return 0;
}
