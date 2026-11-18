"""Exercise queue broadcasts at readiness transitions and queue/multiwait semantics.

Run python -I -B tests/test_message_queue_readiness.py --cxx c++.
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
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

struct Obj {
    uint64_t key{}, data[3]{}, *q = data;
    int qhead{}, qcap = 3, qlen{};
    int64_t sig_ns{};
    std::mutex lk;
    std::condition_variable_any cv;
};
std::atomic<int> wakes{}, pokes{}, parked{};
constexpr unsigned INFINITE = ~0u;
enum { HOS_CHAIN_SIGNAL, HOS_CHAIN_WAIT, HOS_CHAIN_WOKE };
#define HOS_CHAIN(...) ((void)0)
int hos_chain_on = 0;
void hos_chain_note(int, uint64_t, int) {}
void queue_trace(Obj*, uint64_t, const char*) {}
void spin_until_set(Obj*, volatile int*) {}
void AcquireSRWLockExclusive(std::mutex* m) { m->lock(); }
void ReleaseSRWLockExclusive(std::mutex* m) { m->unlock(); }
void WakeAllConditionVariable(std::condition_variable_any* cv) { ++wakes; cv->notify_all(); }
void poke_multiwait(Obj*) { ++pokes; }
int wake_lat_on() { return 0; }
void wake_lat_note(int, int64_t) {}
int64_t hos_now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
void hos_cv_sleep(std::condition_variable_any* cv, std::mutex* m, unsigned) {
    ++parked; cv->wait(*m); --parked;
}
bool wait_until(Obj* q, int64_t deadline) {
    if (hos_now_ns() >= deadline) return false;
    ++parked;
    q->cv.wait_for(q->lk, std::chrono::nanoseconds(deadline - hos_now_ns()));
    --parked;
    return true;
}
void check(bool ok, const char* name) {
    if (!ok) { std::fprintf(stderr, "%s\n", name); std::exit(1); }
}
void await_waiters(int n) {
    const auto end = hos_now_ns() + 2000000000;
    while (parked < n && hos_now_ns() < end) std::this_thread::yield();
    check(parked >= n, "waiters did not park");
}

FUNCTIONS

int main() {
    Obj q;
    uint64_t v = 0;
    check(!queue_get(&q, &v, 1, 0), "empty try-receive");
    check(queue_put(&q, 10, 0, 1) && queue_put(&q, 20, 0, 1) && queue_put(&q, 5, 1, 1), "send and jam");
    check(!queue_put(&q, 99, 1, 1), "full try-jam");
    check(queue_get(&q, &v, 0, 0) && v == 5, "peek at jammed front");
    for (uint64_t expected : {5u, 10u, 20u})
        check(queue_get(&q, &v, 1, 0) && v == expected, "drain in order");
    check(pokes == 6, "multiwait publication for every successful mutation");
    check(wakes == 2, "one queue broadcast per newly satisfied predicate in a fill/drain burst");
    check(!queue_get(&q, &v, 0, 1000000), "timed peek on empty queue");

    // A single transition must wake every peeker. Peeking leaves the queue readable.
    std::vector<std::thread> readers;
    for (int i = 0; i < 3; ++i) readers.emplace_back([&] {
        uint64_t value;
        check(queue_get(&q, &value, 0, -1) && value == 42, "parked peeker");
    });
    await_waiters(3);
    check(queue_put(&q, 42, 0, 1), "publish to peekers");
    for (auto& thread : readers) thread.join();

    // A full queue's parked producer can run after one take, and its value stays last.
    check(queue_put(&q, 43, 0, 1) && queue_put(&q, 44, 0, 1), "fill for producer");
    std::thread writer([&] { check(queue_put(&q, 45, 0, 0), "parked writer"); });
    await_waiters(1);
    check(queue_get(&q, &v, 1, 0) && v == 42, "release producer");
    writer.join();
    for (uint64_t expected : {43u, 44u, 45u})
        check(queue_get(&q, &v, 1, 0) && v == expected, "producer order");
}
"""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    source = (ROOT / "host/nn_os_sync.c").read_text()
    functions = "\n".join(block(source, start) for start in ("static int queue_put(", "static int queue_get("))
    with tempfile.TemporaryDirectory() as td:
        src = Path(td) / "queue.cpp"
        exe = Path(td) / "queue.exe"
        src.write_text(HARNESS.replace("FUNCTIONS", functions))
        subprocess.run([args.cxx, "-std=c++17", "-pthread", "-Wall", "-Wextra", "-Werror",
                        str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], timeout=10, check=True)


if __name__ == "__main__":
    main()
