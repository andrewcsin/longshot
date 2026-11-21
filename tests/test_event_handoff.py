"""Exercise host event handoff with real competing threads, with HOS_EVENT_HANDOFF off (main's behaviour) and on.

The real event_peek, event_clear, event_signal and event_wait from host/nn_os_sync.c run on std::thread over a
condition-variable model of the host's sleep and wake (portable: Windows and Linux). Each case runs in a process of its
own, handoff off and on:
- basic: two signals with nobody waiting set the event once; 8 sleepers, one signal each, let one go each; a
  manual-clear signal lets all 8 go.
- busy: of two auto-clear sleepers, the one a wake of one picks is pinned to a busy virtual core and cannot run; the
  one on the free core must take the signal (main wakes all when several sleep; the hand-off must keep that).
With the hand-off on also:
- late: a sleeper is handed the signal and held on its way back; a TryWait then fails, and a timed wait started after
  the signal times out: only the earlier sleeper may take it, and does once it is let go.
- timeout: a timed sleeper handed the signal before its deadline and held past it returns the signal, and nothing is
  left behind.
- expired: a timed sleeper whose wait has ended at its deadline is held on its way back (its virtual core busy); a
  signal after the deadline is not handed to it: the event is set (WaitAny poked) and a TryWait takes it; the sleeper
  then times out.
- lat (HOS_WAKE_LAT): two signals 30 ms apart hand the event to two held sleepers, released 20 ms after the second, on
  a controlled clock: the two latencies must be exactly 50 and 20 ms (each from its own signal). Controls that must
  fail it: every hand-off timed by the event's last signal, and every hand-off timed by the first.
- crossing, crossing_lat (HOS_WAKE_LAT off and on; also run with the hand-off off): a timed sleeper's wait has ended
  and it is held on its way back; a signal begins 1 ms before its deadline and has e->lk 1 ms after it (the controlled
  clock steps while the signaling thread waits for the lock). The signal is not handed to the sleeper: the event is set
  (WaitAny poked) and a TryWait takes it; the sleeper times out. The same with the diagnostic on and off. Control that
  must fail crossing_lat: the hand-off's time taken before e->lk when HOS_WAKE_LAT has one.

python -I -B tests/test_event_handoff.py [--cxx <C++ compiler>]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

HARNESS = r"""
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include <cstdint>
#include <climits>
struct EventHandoff;   // (host/nn_os_sync.c's, below: an event's hand-offs, made by its first sleeper with the switch on)
struct Obj {
    uint64_t key{}; int signaled{}, autoclear{}, mwait{}; EventHandoff *ho{}; int64_t sig_ns{};
    std::mutex lk; std::condition_variable_any cv;
};
std::atomic<int> wakes{}, parked{}, passed{}, gated{};
constexpr unsigned INFINITE = UINT_MAX;
#define HOS_CHAIN(...) ((void)0)
int hos_chain_on = 0;
enum { HOS_CHAIN_WAIT, HOS_CHAIN_WOKE };
void hos_chain_note(int, uint64_t, int) {}
// (a step of the controlled clock (below), taken when the thread lock_stepper next waits for a lock: time that passes
// while it waits)
std::atomic<int64_t> lock_step_ns{0};
std::thread::id lock_stepper;
extern std::atomic<int64_t> fake_ns;
void AcquireSRWLockExclusive(std::mutex* m) {
    if (lock_step_ns && std::this_thread::get_id() == lock_stepper) fake_ns += lock_step_ns.exchange(0);
    m->lock();
}
void ReleaseSRWLockExclusive(std::mutex* m) { m->unlock(); }
// Model a legal host wake-one choice: core 0's worker wakes first, but cannot
// resume guest execution until its busy core is available. Core 1 is idle.
// Core 2: a worker held on its way back from a wake until gate_open (under e.lk).
thread_local int core = -1;
bool model_cores = false, core0_available = false, gate_open = true;
unsigned runnable = 0;
void WakeConditionVariable(std::condition_variable_any* cv) {
    ++wakes;
    if (model_cores) { runnable |= 1; cv->notify_all(); }
    else cv->notify_one();
}
void WakeAllConditionVariable(std::condition_variable_any* cv) { ++wakes;
    if (model_cores) runnable |= 3;
    cv->notify_all();
}
std::atomic<int> pokes{};
void poke_multiwait(Obj*) { ++pokes; }
bool lat_on = false;
std::mutex lat_mu;
std::vector<int64_t> lats;
int wake_lat_on() { return lat_on; }
void wake_lat_note(int how, int64_t lat) { if (how == 2) { std::lock_guard<std::mutex> l(lat_mu); lats.push_back(lat); } }
int spin_until_set(Obj*, volatile int*) { return 0; }
// (a controlled clock: the time the cases set, where they set it)
std::atomic<bool> fake_clock{false};
std::atomic<int64_t> fake_ns{0};
int64_t hos_now_ns() { if (fake_clock) return fake_ns; return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void hos_cv_sleep(std::condition_variable_any* cv, std::mutex* m, unsigned ms) {
    ++parked;
    if (model_cores) {
        cv->wait(*m, [] { return runnable & (1u << core); });
        runnable &= ~(1u << core);
        if (core == 0) cv->wait(*m, [] { return core0_available; });
    } else if (ms == INFINITE) cv->wait(*m);
    else cv->wait_for(*m,std::chrono::milliseconds(ms));
    if (core == 2) { ++gated; cv->wait(*m, [] { return gate_open; }); --gated; }
    --parked;
}
int wait_until(Obj* e,int64_t deadline,int park) {
    (void)park;
    auto remaining=deadline-hos_now_ns();
    if (remaining<=0) return 0;
    hos_cv_sleep(&e->cv,&e->lk,(unsigned)((remaining+999999)/1000000));
    return 1;
}
// (the park, HOS_CV_PARK=1: host/hos_thread.c; its sleep and its wake of one or all are the condition variable's here)
void hos_park_sleep(std::condition_variable_any* cv, std::mutex* m, unsigned ms, int spun) { (void)spun; hos_cv_sleep(cv, m, ms); }
void hos_park_wake(std::condition_variable_any* cv, int all) { if (all) WakeAllConditionVariable(cv); else WakeConditionVariable(cv); }
int handoff_on = 0;
int event_handoff() { return handoff_on; }
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"FAIL %s\n",#x); std::exit(1); } } while (0)
#define FAIL(what) do { std::fprintf(stderr,"FAIL: %s\n",what); std::exit(1); } while (0)
"""

CASES = r"""
static void open_gate(Obj& e) {
    { std::lock_guard<std::mutex> l(e.lk); gate_open = true; }
    e.cv.notify_all();
}
static void case_basic(Obj& e) {
    e.autoclear=1;
    event_signal(&e); event_signal(&e);
    CHECK(event_peek(&e)); CHECK(!event_wait(&e,0,1));
    CHECK(!event_wait(&e,1000000,0));
    CHECK(wakes==0);
    std::vector<std::thread> workers;
    for (int i=0;i<8;++i) workers.emplace_back([&] { if (event_wait(&e,0,0)) ++passed; });
    while (parked!=8) std::this_thread::yield();
    for (int i=1;i<=8;++i) {
        event_signal(&e);
        while (passed<i) std::this_thread::yield();
        CHECK(passed==i);
    }
    for(auto& w:workers) w.join();
    workers.clear(); e.autoclear=0; passed=0;
    for(int i=0;i<8;++i) workers.emplace_back([&] { if (event_wait(&e,0,0)) ++passed; });
    while(parked!=8) std::this_thread::yield();
    event_signal(&e);
    for(auto& w:workers) w.join();
    CHECK(passed==8); CHECK(event_peek(&e)); CHECK(event_wait(&e,0,1));
    event_clear(&e); CHECK(!event_peek(&e));
}
static void case_busy(Obj& e) {
    std::vector<std::thread> workers;
    e.autoclear=1; model_cores=true;
    std::atomic<int> consumer{-1};
    for (int i=0;i<2;++i) workers.emplace_back([&,i] {
        core=i;
        if (event_wait(&e,0,0)) consumer=i;
    });
    while(parked!=2) std::this_thread::yield();
    event_signal(&e);
    {
        std::lock_guard<std::mutex> lock(e.lk);
        CHECK((runnable & 2) || parked < 2); // core 1 was notified or has resumed
    }
    while(consumer==-1) std::this_thread::yield();
    CHECK(consumer==1 && !event_peek(&e));
    {
        std::lock_guard<std::mutex> lock(e.lk);
        core0_available=true;
        e.cv.notify_all();
    }
    event_signal(&e);
    for(auto& w:workers) w.join();
    CHECK(consumer==0 && !event_peek(&e));
}
static void case_late(Obj& e) {
    e.autoclear=1; gate_open=false;
    std::atomic<int> a{-1}, b{-1};
    std::thread A([&] { core=2; a=event_wait(&e,0,0); });
    while (parked!=1) std::this_thread::yield();
    event_signal(&e);                       // (handed to A, held on its way back)
    CHECK(!event_wait(&e,0,1));             // (a TryWait during the reservation)
    CHECK(!event_peek(&e));
    std::thread B([&] { b=event_wait(&e,20000000,0); });   // (started after the signal: 20 ms)
    B.join();
    if (b!=0) FAIL("a timed wait started after the signal took the event handed to the sleeper before it");
    open_gate(e);
    A.join();
    CHECK(a==1 && e.ho && e.ho->grants==0 && !event_peek(&e));
}
static void case_timeout(Obj& e) {
    e.autoclear=1; gate_open=false;
    std::atomic<int> a{-1};
    std::thread A([&] { core=2; a=event_wait(&e,30000000,0); });   // (30 ms)
    while (parked!=1) std::this_thread::yield();
    event_signal(&e);                                               // (handed to A before its deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(60));     // (A held past it)
    open_gate(e);
    A.join();
    CHECK(a==1 && e.ho && e.ho->grants==0 && !event_peek(&e));
}
static void case_expired(Obj& e) {
    e.autoclear=1; gate_open=false; fake_clock=true; fake_ns=1000000000;
    std::atomic<int> a{-1};
    std::thread A([&] { core=2; a=event_wait(&e,30000000,0); });   // (30 ms on the controlled clock)
    while (gated!=1) std::this_thread::yield();                     // (its wait ended; held on its way back)
    fake_ns+=60000000;                                              // (its deadline has passed)
    const int p0=pokes;
    event_signal(&e);                                               // (after the deadline)
    const bool ready=event_wait(&e,0,1);                            // (a TryWait)
    if (!ready) FAIL("a signal after a timed sleeper's deadline was handed to it while it had not yet returned: a TryWait could not take it");
    if (pokes==p0) FAIL("a signal after a timed sleeper's deadline did not tell WaitAny");
    open_gate(e);
    A.join();
    CHECK(a==0 && (!e.ho || e.ho->grants==0) && !event_peek(&e));
}
// (a timed sleeper's deadline passes while a signal that began just before it waits for e->lk: whether the signal is
// handed to the sleeper is judged at e->lk, the same with HOS_WAKE_LAT on and off)
static void case_crossing(Obj& e, bool lat) {
    e.autoclear=1; gate_open=false; lat_on=lat; fake_clock=true; fake_ns=1000000000;
    std::atomic<int> a{-1};
    std::thread A([&] { core=2; a=event_wait(&e,30000000,0); });   // (its deadline at 1.030 s on the controlled clock)
    while (gated!=1) std::this_thread::yield();                     // (its wait ended; held on its way back)
    fake_ns=1029000000;                                             // (the signal begins 1 ms before the deadline,
    lock_stepper=std::this_thread::get_id(); lock_step_ns=2000000;  //  and has e->lk 1 ms after it)
    const int p0=pokes;
    event_signal(&e);
    CHECK(lock_step_ns==0);                                         // (the signal waited for e->lk)
    const bool ready=event_wait(&e,0,1);                            // (a TryWait)
    if (!ready) FAIL(lat ? "with HOS_WAKE_LAT=1, a signal that had e->lk after a timed sleeper's deadline was handed to it (its time taken before the lock): a TryWait could not take it"
                         : "a signal that had e->lk after a timed sleeper's deadline was handed to it: a TryWait could not take it");
    if (pokes==p0) FAIL("a signal that had e->lk after a timed sleeper's deadline did not tell WaitAny");
    open_gate(e);
    A.join();
    CHECK(a==0 && (!e.ho || e.ho->grants==0) && !event_peek(&e));
}
static void case_lat(Obj& e) {
    e.autoclear=1; gate_open=false; lat_on=true; fake_clock=true; fake_ns=1000000000;
    std::vector<std::thread> workers;
    for (int i=0;i<2;++i) workers.emplace_back([&] { core=2; CHECK(event_wait(&e,0,0)); });
    while (parked!=2) std::this_thread::yield();
    event_signal(&e);                 // (at 1.000 s)
    fake_ns+=30000000;
    event_signal(&e);                 // (at 1.030 s)
    fake_ns+=20000000;                // (both let go at 1.050 s)
    open_gate(e);
    for(auto& w:workers) w.join();
    CHECK(lats.size()==2);
    const int64_t hi=std::max(lats[0],lats[1]), lo=std::min(lats[0],lats[1]);
    std::printf("lat: %lld and %lld us\n",(long long)(lo/1000),(long long)(hi/1000));
    if (hi!=50000000 || lo!=20000000)
        FAIL("the two sleepers' latencies are not 50 and 20 ms, each from its own signal (HOS_WAKE_LAT took another signal's time)");
}
int main(int argc, char** argv) {
    if (argc!=3) FAIL("usage: <0|1> <case>");
    handoff_on=argv[1][0]=='1';
    Obj e;
    const char* c=argv[2];
    if (!std::strcmp(c,"basic")) case_basic(e);
    else if (!std::strcmp(c,"busy")) case_busy(e);
    else if (!std::strcmp(c,"late")) case_late(e);
    else if (!std::strcmp(c,"timeout")) case_timeout(e);
    else if (!std::strcmp(c,"expired")) case_expired(e);
    else if (!std::strcmp(c,"lat")) case_lat(e);
    else if (!std::strcmp(c,"crossing")) case_crossing(e,false);
    else if (!std::strcmp(c,"crossing_lat")) case_crossing(e,true);
    else FAIL("no such case");
    std::printf("ok\n");
}
"""

RUNS = (("0", "basic"), ("0", "busy"), ("1", "basic"), ("1", "busy"), ("1", "late"), ("1", "timeout"), ("1", "expired"),
        ("1", "lat"), ("0", "crossing"), ("0", "crossing_lat"), ("1", "crossing"), ("1", "crossing_lat"))
# (source text, its replacement, what passing would mean, the case): each must fail its case
CONTROLS = (("signaled_at = h->grant[g].ns;", "signaled_at = __atomic_load_n(&e->sig_ns, __ATOMIC_RELAXED);",
             "every hand-off timed by the event's last signal passes", "lat"),
            ("h->grant[h->grants].ns = now;", "h->grant[h->grants].ns = h->grants ? h->grant[0].ns : now;",
             "every hand-off timed by the first signal passes", "lat"),
            ("            now = hos_now_ns();", "            now = sig ? sig : hos_now_ns();",
             "a hand-off's time taken before e->lk with HOS_WAKE_LAT passes", "crossing_lat"))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    source = (ROOT / "host/nn_os_sync.c").read_text()
    functions = "\n".join(block(source, name) + (";" if name.startswith("struct ") else "") for name in
                          ("struct EventSleeper {", "struct EventHandoff {", "static int event_peek(", "static void event_clear(", "static void event_signal(",
                           "static int event_wait("))
    failed = []
    text = HARNESS + functions + CASES
    with tempfile.TemporaryDirectory() as tmp:
        def build(name, cpp_text):
            cpp = Path(tmp) / (name + ".cpp")
            exe = cpp.with_suffix(".exe")
            cpp.write_text(cpp_text)
            subprocess.run([args.cxx, "-std=c++17", "-O2", "-pthread", str(cpp), "-o", str(exe)], check=True)
            return exe

        def run(exe, on, case):
            try:
                r = subprocess.run([str(exe), on, case], capture_output=True, text=True, timeout=15)
                return r.returncode == 0 and r.stdout.strip().endswith("ok"), (r.stdout + r.stderr).strip().replace("\n", " | ")
            except subprocess.TimeoutExpired:
                return False, "stalled (no exit in 15 s)"

        exe = build("handoff", text)
        for on, case in RUNS:
            name = "HOS_EVENT_HANDOFF %s, %s" % ("on" if on == "1" else "off", case)
            ok, out = run(exe, on, case)
            if not ok:
                failed.append("%s: %s" % (name, out))
            print("%s: %s" % (name, out))
        for i, (old, new, what, case) in enumerate(CONTROLS):
            if text.count(old) != 1:
                failed.append("control: '%s' is not in the cut source once" % old)
                continue
            ok, out = run(build("control%d" % i, text.replace(old, new)), "1", case)
            if ok:
                failed.append("control: " + what)
            else:
                print("control fails as it should (%s): %s" % (what.split(" passes")[0], out))
    if failed:
        raise SystemExit("FAIL:\n" + "\n".join(failed))
    print("PASS: main's event behaviour with the hand-off off and on, including the busy virtual core; with it on, "
          "only a sleeper from before the signal takes it, a reservation made before a deadline is the outcome, a signal "
          "after a deadline (also one that has e->lk after it, HOS_WAKE_LAT on or off) is set for a TryWait or WaitAny, "
          "and each hand-off's latency is from its own signal; the controls fail")


if __name__ == "__main__":
    main()
