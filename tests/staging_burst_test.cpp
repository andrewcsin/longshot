// tests/test_staging_burst.py puts vk_texture.cpp's staging() and texture_frame's give-back loop where ACTUAL is and
// runs the cases below: frames that stage, then present, on a clock the fixture moves.
#include <vulkan/vulkan.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "mem_account.h"   // (the arbiter's Ask, which the staging pool's ask reads)

namespace fixture {
using mkwvk::mem_account::Ask;
using mkwvk::mem_account::VRAM;
void require(bool ok, const char* why) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", why);
        std::exit(1);
    }
}
int64_t now_ns = 1'000'000'000;
struct Clock {   // (std::chrono::steady_clock in the code cut out)
    using duration = std::chrono::nanoseconds;
    using rep = duration::rep;
    using period = duration::period;
    using time_point = std::chrono::time_point<Clock, duration>;
    static constexpr bool is_steady = true;
    static time_point now() { return time_point(duration(now_ns)); }
};
struct VmaAllocation_T {};
using VmaAllocation = VmaAllocation_T*;
unsigned makes = 0, destroys = 0;
uint8_t mapped_stand_in;   // (never written: the cases only count arenas)
uint64_t rec_value = 1, completed_value = 0;
struct { VkPhysicalDeviceProperties props{}; } dev;
// (no 16 MB arena can be made, RAM nearly gone: staging() makes one of the size asked for instead. The busy case sets it)
bool big_fails = false;
bool create_buffer(uint64_t size, VkBufferUsageFlags, bool, VkBuffer& b, VmaAllocation& a, void** map) {
    if (big_fails && size >= (16ull << 20)) return false;
    a = new VmaAllocation_T;
    b = reinterpret_cast<VkBuffer>(a);
    *map = &mapped_stand_in;
    makes++;
    return true;
}
void destroy_buffer(VkBuffer b, VmaAllocation a) {
    require(a && b == reinterpret_cast<VkBuffer>(a), "an arena is destroyed with its own allocation");
    delete a;
    destroys++;
}
void logf(const char*, ...) {}
int tex_btree_fast_cur_mode() { const char* e = std::getenv("FAST"); return e ? std::atoi(e) : 0; }
enum LogLevel : int { log_error, log_warn, log_info, log_debug, log_trace };
void logf_at(LogLevel, const char*, ...) {}
// (texture_frame's: Linux memory pressure is on, and it has just begun; VRAM is near what the driver allows. The cases
// set them)
bool ram_pressed = false;
// (an arena's memory, as VMA gives it: VRAM behind the BAR unless a case says system RAM)
bool arenas_vram = true;
bool allocation_in_vram(VmaAllocation) { return arenas_vram; }
// (an integrated GPU's device-local heap is system RAM where it is the only heap; beside a host heap, set aside at boot)
bool host_heap = true;
bool system_heap_exists() { return host_heap; }
bool ram_commit_short = false;   // (the RAM hold on, Windows' commit short: ram_frame)
uint8_t pool_pressure = 0;   // (0 normal, 1 pressed, 2 critical)
// (staging()'s count of every arena it makes, and their time: the log's "staging ... made so far")
std::atomic<uint64_t> st_arena_makes{0};
std::atomic<int64_t> st_arena_make_ns{0};
// (the game's map load as load_frame saw it: a load or its arrival's 10 s; the cases set it)
struct { bool on = false; bool active() const { return on; } } load_seen;
bool env_on_or(const char* name, int def) { const char* e = std::getenv(name); return e ? std::atoi(e) != 0 : def != 0; }

/* ACTUAL */

constexpr uint64_t MB = 1ull << 20;
// (what is kept between loads: one 16 MB arena here, RX_VK_STAGING_KEEP_MB=16, so that the rule is what keeps the second
// of two taking turns; the rule's own 128 MB on a card of 6.5 GB or less and 256 MB above hold eight and sixteen)
uint64_t keep = 16 * MB;
const std::vector<uint64_t> kLoad(20, 15 * MB);   // (a load: 15 + 15 MB do not fit one arena, so twenty, 320 MB)
// One frame: a submission that stages the pieces, then the present. The GPU finishes a frame's submission between that
// frame's present and the next one (one frame in flight)
void frame(const std::vector<uint64_t>& pieces, int64_t ms = 33) {
    rec_value++;
    for (uint64_t n : pieces) require(staging(n).buffer != VK_NULL_HANDLE, "a piece is staged");
    completed_value = rec_value - 1;
    give_back(completed_value, keep);
    now_ns += ms * 1'000'000;
}
uint64_t held() {
    uint64_t n = 0;
    for (const Arena& a : arenas) n += a.size;
    return n;
}

int run(int argc, char** argv) {
    require(argc == 2, "a case");
    const std::string test = argv[1];
    const bool off = getenv("RX_VK_STAGING_BURST_S") && atoll(getenv("RX_VK_STAGING_BURST_S")) == 0;
    dev.props.limits.nonCoherentAtomSize = 64;
    if (test == "consecutive") {
        // a little staged in each of 20 frames in a row: the frame before's arena is not the GPU's to give yet, so two take
        // turns. Kept to one arena, the idle one of the two went at every second present and was made again a frame later
        for (int i = 0; i < 20; i++) frame({1 * MB});
        if (off) require(makes >= 8, "RX_VK_STAGING_BURST_S=0: an arena made every second frame, as before");
        else require(makes == 2 && destroys == 0, "two arenas made for 20 frames in a row, none given back between");
        require(st_arena_makes.load() == makes, "every arena made is counted, for the log's line");
    } else if (test == "settles") {
        keep = 64 * MB;   // (four arenas: more than the two kept warm)
        frame({15 * MB, 15 * MB, 15 * MB, 15 * MB});
        for (int i = 0; i < 70; i++) frame({});   // (2.3 s with nothing staged)
        require(arenas.size() == 4 && held() == 64 * MB, "the load over, what is kept between loads is left");
        for (int i = 0; i < 6; i++) frame({}, 1000);
        require(arenas.size() == 4, "nothing staged for 8 s, no memory pressure: all kept");
        for (int i = 0; i < 25; i++) frame({}, 1000);
        require(arenas.size() == 2 && held() == 32 * MB, "nothing staged for 30 s: two kept warm, the others gone");
    } else if (test == "cap") {
        frame(kLoad);
        require(arenas.size() == 20, "twenty arenas for twenty pieces of 15 MB");
        frame({});
        if (off) require(held() == 16 * MB, "RX_VK_STAGING_BURST_S=0: what is kept between loads, as before");
        else require(held() == 256 * MB, "at most 256 MB of the arenas just used are kept");
    } else if (test == "big") {
        frame({100 * MB});
        require(arenas.size() == 1 && arenas[0].size == 100 * MB, "a piece over 16 MB has an arena of its size");
        frame({});
        require(arenas.empty(), "an arena over 16 MB goes once the GPU is done with it, used a moment ago or not");
    } else if (test == "keep256") {
        keep = 256 * MB;   // (a card over 6.5 GB: the rule adds nothing to what it keeps)
        for (int i = 0; i < 20; i++) frame({1 * MB});
        require(makes == 2 && destroys == 0, "256 MB kept between loads: two arenas for 20 frames, as before");
        frame(kLoad);
        frame({});
        require(held() == 256 * MB, "256 MB kept between loads: no more than that after a load");
    } else if (test == "pressure") {
        // Linux memory pressure: an idle arena goes after 5 s, not 30 (two stay warm), and when the pressure begins the
        // idle ones go at once, the ones a load used a moment ago too
        // Each arena by its own memory: one in VRAM on a discrete card waits its 30 s, unless Windows' commit is short too
        keep = 64 * MB;
        frame({15 * MB, 15 * MB, 15 * MB, 15 * MB});
        for (int i = 0; i < 70; i++) frame({});
        require(arenas.size() == 4, "the load over: four arenas kept");
        ram_pressed = true;
        for (int i = 0; i < 6; i++) frame({}, 1000);
        require(arenas.size() == 4, "the RAM hold, arenas in VRAM on a discrete card: their 30 s, not 5");
        ram_commit_short = true;
        for (int i = 0; i < 2; i++) frame({}, 1000);
        require(arenas.size() == 2, "and Windows' commit short: 5 s, two kept warm");
        ram_commit_short = false, ram_pressed = false;
        arenas_flush = kFlushAll;
        frame({});
        arenas_vram = false;   // (system RAM: no resizable BAR)
        frame({15 * MB, 15 * MB, 15 * MB, 15 * MB});
        for (int i = 0; i < 70; i++) frame({});
        require(arenas.size() == 4, "the load over: four arenas kept");
        ram_pressed = true;
        for (int i = 0; i < 6; i++) frame({}, 1000);
        require(arenas.size() == 2, "under memory pressure, nothing staged for 5 s: two kept warm, the others gone");
        ram_pressed = false;
        for (int i = 0; i < 20; i++) frame({1 * MB});
        require(arenas.size() == 2, "two arenas taking turns again");
        arenas_flush = kFlushAll;
        frame({});
        require(arenas.empty(), "a submit refused: the idle arenas go at once");
    } else if (test == "entry") {
        // what each pressure's start lets go, by the arenas' memory (BeanBot, #3456 L1): the RAM hold's those in system RAM
        // (on an integrated GPU every one), or any while Windows' commit is short, two kept warm; VRAM's every one in VRAM;
        // a refused submit every one
        keep = 64 * MB;
        const auto settled = [] {   // (from none: four arenas a load used, idle since)
            arenas_flush = kFlushAll;
            frame({});
            require(arenas.empty(), "a submit refused: every idle arena goes");
            frame({15 * MB, 15 * MB, 15 * MB, 15 * MB});
            for (int i = 0; i < 70; i++) frame({});
            require(arenas.size() == 4, "the load over: four arenas kept");
        };
        settled();
        arenas_flush = kFlushRam;
        frame({});
        require(arenas.size() == 4, "the RAM hold begins on a discrete card: its arenas in VRAM stay");
        arenas_flush = kFlushCommit;
        frame({});
        require(arenas.size() == 2, "the RAM hold begins with Windows' commit short: all but two kept warm go, VRAM's too");
        settled();
        arenas_flush = kFlushVram;
        frame({});
        require(arenas.empty(), "VRAM's pressure begins: every idle arena in VRAM goes");
        arenas_vram = false;
        settled();
        arenas_flush = kFlushVram;
        frame({});
        require(arenas.size() == 4, "VRAM's pressure begins: the arenas in system RAM stay");
        arenas_flush = kFlushRam;
        frame({});
        require(arenas.size() == 2, "the RAM hold begins: the arenas in system RAM go, two kept warm");
        settled();
        arenas_flush = kFlushCommit;
        frame({});
        require(arenas.size() == 2, "Windows' commit short: the arenas in system RAM go as well, two kept warm");
        settled();
        arenas_flush = kFlushAll;
        frame({});
        require(arenas.empty(), "a submit refused: every idle arena goes");
        arenas_vram = true, dev.props.deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, host_heap = false;
        settled();
        arenas_flush = kFlushRam;
        frame({});
        require(arenas.size() == 2, "the RAM hold begins on an integrated GPU: its arenas are that RAM, two kept warm");
        require(arenas_flush == 0, "the flags are taken at the arenas' look");
        settled();
        arenas_flush = kFlushRam | kFlushVram;   // (the hold's ask of the arbiter reaches VRAM's on an integrated GPU too)
        frame({});
        require(arenas.size() == 2, "the RAM hold and its VRAM ask at once on an integrated GPU: still two kept warm");
        host_heap = true;   // (an APU's: its device-local heap set aside at boot, beside a host heap)
        settled();
        arenas_flush = kFlushRam;
        frame({});
        require(arenas.size() == 4, "the RAM hold on an APU: the arenas in its boot carve-out give no RAM back, they stay");
    } else if (test == "short") {
        // VRAM near what the driver allows (over 90% of it, or Linux memory pressure on an integrated GPU): the rule is off,
        // and what stays is what the card keeps between loads, as before the rule. On a card of 6.5 GB or less the arenas are
        // VRAM behind the BAR: the 192 MB more would come off what a load's textures need
        pool_pressure = 1;
        frame(kLoad);
        require(arenas.size() == 20, "twenty arenas for twenty pieces of 15 MB");
        frame({});
        require(held() == 16 * MB, "VRAM short: what is kept between loads, not a burst's 256 MB");
        const unsigned loaded = makes;
        for (int i = 0; i < 20; i++) frame({1 * MB});
        require(makes >= loaded + 8, "VRAM short: an arena made every second frame, as before the rule");
        pool_pressure = 0;   // (room again: the rule is back)
        const unsigned before = makes;
        for (int i = 0; i < 20; i++) frame({1 * MB});
        require(makes <= before + 1, "room again: two arenas take turns, none made every second frame");
        frame(kLoad);
        frame({});
        require(held() == 256 * MB, "room again: at most 256 MB of the arenas just used are kept");
    } else if (test == "busy") {
        // the RAM hold's two warm are idle arenas in the memory it is short of, the ones staging() can take for the next
        // upload: two a submission still reads, or two in VRAM, do not take their place (BeanBot, #3456 L1)
        keep = 64 * MB;
        arenas_vram = false;   // (system RAM: no resizable BAR)
        arenas_flush = kFlushAll;
        frame({});
        frame({15 * MB, 15 * MB, 15 * MB, 15 * MB});
        for (int i = 0; i < 70; i++) frame({});
        require(arenas.size() == 4, "the load over: four arenas kept");
        arenas_flush = kFlushRam;   // (the hold begins as a frame stages: staging() takes the first two idle arenas)
        frame({15 * MB, 15 * MB});
        require(arenas.size() == 4, "the RAM hold begins with two arenas in flight: the two idle ones are its warm two, kept");
        frame({});
        require(arenas.size() == 4 && destroys == 0, "the two in flight done: nothing let go after the hold's start");
        // (two in VRAM behind the BAR, then two in system RAM, all idle: a discrete card the hold begins on)
        arenas_flush = kFlushAll;
        frame({});
        arenas_vram = true;
        frame({15 * MB, 15 * MB});
        arenas_vram = false;
        frame({15 * MB, 15 * MB});
        for (int i = 0; i < 70; i++) frame({});
        require(arenas.size() == 4 && arenas[0].vram && !arenas[0].ram && arenas[3].ram, "two in VRAM, then two in system RAM");
        arenas_flush = kFlushRam;
        frame({});
        require(arenas.size() == 4, "the RAM hold begins: the two in system RAM are its warm two, the VRAM's do not count");
        arenas_flush = kFlushCommit;   // (Windows' commit short: every arena's memory is short, two warm of all four)
        frame({});
        require(arenas.size() == 2, "and Windows' commit short: two kept warm of the four");
        // (arenas under 16 MB, staging()'s own when no 16 MB one could be made: the warm two are 32 MB of them, by size)
        arenas_flush = kFlushAll;
        frame({});
        big_fails = true;
        frame({1 * MB, 1 * MB, 1 * MB});
        big_fails = false;
        for (int i = 0; i < 70; i++) frame({});
        require(arenas.size() == 3 && held() == 3 * MB, "three arenas of 1 MB, no 16 MB one made");
        arenas_flush = kFlushRam;
        frame({});
        require(arenas.size() == 3, "the RAM hold begins: three small arenas are within its 32 MB kept warm");
    } else if (test == "hold_ask") {
        // the RAM hold's own ask of the arbiter's staging pool, on an integrated GPU (ram_frame, after its flags): it offers
        // what those flags let go and never sets VRAM's, which let go an APU's arenas in its boot carve-out for no RAM
        // (BeanBot, #3456 L1). VRAM's own ask still lets them go
        keep = 64 * MB;
        arenas_vram = true, dev.props.deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
        const auto settled = [] {   // (from none: four arenas a load used, idle since)
            arenas_flush = kFlushAll;
            frame({});
            require(arenas.empty(), "a submit refused: every idle arena goes");
            frame({15 * MB, 15 * MB, 15 * MB, 15 * MB});
            for (int i = 0; i < 70; i++) frame({});
            require(arenas.size() == 4, "the load over: four arenas kept");
        };
        const Ask hold{VRAM, 512 * MB, 1, true, true}, vram{VRAM, 512 * MB, 1, true};
        host_heap = true;   // (an APU's: its device-local heap set aside at boot, beside a host heap)
        settled();
        arenas_flush = kFlushRam;
        require(staging_ask(hold) == 0, "the hold's ask on an APU: the carve-out's arenas give no RAM, none offered");
        require(arenas_flush == kFlushRam, "the hold's ask on an APU: VRAM's flag left unset");
        frame({});
        require(arenas.size() == 4, "the RAM hold and its ask on an APU: the carve-out's arenas stay");
        arenas_flush = kFlushRam | kFlushCommit;
        require(staging_ask(hold) == 32 * MB, "the hold's ask on an APU with Windows' commit short: all but two warm");
        frame({});
        require(arenas.size() == 2, "the RAM hold on an APU with Windows' commit short: two kept warm");
        // (VRAM's own ask comes in texture_frame's pass, after the arenas' look took the hold's flags: a hold begun at the next
        // look meets the flag VRAM's ask set)
        settled();
        require(staging_ask(vram) == 64 * MB && arenas_flush == kFlushVram, "VRAM's own pressure on an APU: every idle one");
        arenas_flush |= kFlushRam;
        frame({});
        require(arenas.empty(), "VRAM's own pressure on an APU, then the RAM hold: the carve-out's arenas go");
        host_heap = false;   // (an integrated GPU whose device-local heap is the system's RAM)
        settled();
        arenas_flush = kFlushRam;
        require(staging_ask(hold) == 32 * MB, "the hold's ask on an integrated GPU: its arenas are RAM, all but two warm");
        require(arenas_flush == kFlushRam, "the hold's ask: VRAM's flag left unset");
        frame({});
        require(arenas.size() == 2, "the RAM hold and its ask on an integrated GPU: two kept warm");
        settled();
        require(staging_ask(vram) == 64 * MB && arenas_flush == kFlushVram, "VRAM's own pressure on an integrated GPU: every idle one");
        arenas_flush |= kFlushRam;
        frame({});
        require(arenas.size() == 2, "VRAM's own pressure, then the RAM hold on an integrated GPU: two kept warm");
        arenas_flush = 0;
        require(staging_ask(Ask{mkwvk::mem_account::RAM, 512 * MB, 1, true, true}) == 0 && arenas_flush == 0,
                "the RAM ledger's ask: the pool answers VRAM's only, as before");
    } else if (test == "system") {
        // arenas in system RAM (no resizable BAR). In a load's window each goes by its own memory (the map-change proposal 03's
        // step 6): VRAM near what the driver allows leaves a burst's arenas kept, the RAM hold does not. In play, and with
        // RX_VK_LOAD_KEEP=0 in a load too, as before: VRAM's pressure stops every arena's burst keep, the RAM hold none
        const char* keep = getenv("RX_VK_LOAD_KEEP");   // (env_on_or's off: the value 0)
        const bool as_before = keep && std::string(keep) == "0";
        arenas_vram = false;
        for (const bool in_load : {false, true}) {
            const bool own = in_load && !as_before;
            load_seen.on = in_load;
            pool_pressure = 2, ram_pressed = false;
            frame(kLoad);
            frame({});
            if (own) require(held() == 256 * MB, "in a load, VRAM short, the arenas in system RAM: a burst's 256 MB kept");
            else require(held() == 16 * MB, "in play or RX_VK_LOAD_KEEP=0, VRAM short: the arenas in system RAM go too, as before");
            pool_pressure = 0, ram_pressed = true;
            frame(kLoad);
            frame({});
            if (own) require(held() == 16 * MB, "in a load, the RAM hold on, the arenas in system RAM: what is kept between loads");
            else require(held() == 256 * MB, "in play or RX_VK_LOAD_KEEP=0, the RAM hold on: a burst's 256 MB kept, as before");
            ram_pressed = false;
        }
        load_seen.on = false;
    } else if (test == "load") {
        // through a map load and its arrival (load_seen), 256 MB of the arenas stay however long idle; once it is over they go
        // by the burst's 2 s and what is kept between loads
        load_seen.on = true;
        frame(kLoad);
        for (int i = 0; i < 8; i++) frame({}, 1000);
        if (getenv("RX_VK_LOAD_KEEP")) require(held() == 16 * MB, "RX_VK_LOAD_KEEP=0: what is kept between loads, as before");
        else require(held() == 256 * MB, "8 s idle in a load: 256 MB of its arenas kept");
        load_seen.on = false;
        frame({});
        require(held() == 16 * MB, "the load's window over: what is kept between loads");
    } else if (test == "loadbig") {
        // in a load an arena up to 64 MB stays too; one over goes once idle, and the others once the window is over
        load_seen.on = true;
        frame({40 * MB});
        frame({});
        if (getenv("RX_VK_LOAD_KEEP")) require(arenas.empty(), "RX_VK_LOAD_KEEP=0: an arena over 16 MB goes once idle, as before");
        else require(arenas.size() == 1 && held() == 40 * MB, "in a load: a 40 MB arena kept once idle");
        frame({100 * MB});
        frame({});
        require(held() <= 40 * MB, "in a load: a 100 MB arena still goes once idle");
        load_seen.on = false;
        frame({});
        require(arenas.empty(), "the load's window over: an arena over 16 MB goes");
    } else if (test == "loadshort") {
        // in a load, an arena whose memory is short is not kept for it: VRAM's arenas near the driver's limit, system RAM's
        // under the RAM hold; and the hold's start frees them, two kept warm
        load_seen.on = true;
        pool_pressure = 1;
        frame(kLoad);
        frame({});
        require(held() == 16 * MB, "in a load, VRAM short: the VRAM arenas as between loads");
        pool_pressure = 0, arenas_vram = false, ram_pressed = true;
        frame(kLoad);
        frame({});
        require(held() == 16 * MB, "in a load, the RAM hold on: the arenas in system RAM as between loads");
        ram_pressed = false;
        frame(kLoad);
        frame({});
        require(held() == 256 * MB, "in a load, nothing short: 256 MB kept");
        arenas_flush = kFlushRam;
        frame({});
        // (two kept warm, counted among system RAM's alone (#3456 L1): the VRAM arena the first step left is not the hold's,
        // and stays)
        uint64_t in_ram = 0;
        for (const Arena& a : arenas) in_ram += a.ram ? a.size : 0;
        require(in_ram == 32 * MB && held() == 48 * MB,
                "the RAM hold begins in a load: its arenas in system RAM go, two kept warm, the load's keep or not");
    } else {
        require(false, "a known case");
    }
    return 0;
}
} // namespace fixture
int main(int argc, char** argv) { return fixture::run(argc, argv); }
