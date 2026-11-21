"""The audio renderer's event: a frame of a closed renderer signals neither its event nor one opened again at the
same guest address.

The renderer thread (renderer_main) signals the game's event after each frame, by its guest address. When the game
closes the renderer and opens it again with an event at the same address (an nn::os::SystemEvent on the same stack or
heap slot), a frame the thread rendered for the old renderer must not signal the new event, nor (HOS_EVENT_HANDOFF=1)
hand it to a waiter: the address the thread already holds is the old event's.

The fixture runs the real renderer_main, OpenAudioRenderer, StartAudioRenderer and CloseAudioRenderer from
host/nn_audio.c on threads (portable C++: Windows and Linux); mixing, output and the OS event are stubs. The event at an
address is counted as made again (hos_system_event_init), and each signal is checked against the event the signalled
frame was rendered for. Two gated interleavings, each with the renderer open at one address, and a virtual-core case:
- lookup: the thread is held after it has the event's address, before the signal looks it up; meanwhile another thread
  closes the renderer and opens it again at the same address. When the thread goes on, its signal must not reach the
  new event.
- frame: the thread is held while it renders a frame; meanwhile the renderer is closed and opened again at the same
  address. The frame's signal must not reach the new event.
In both, once the new renderer is started its frames signal the new event.
- checkpoint (virtual cores: one core, modelled): a guest thread holding the core opens the renderer while another waits
  for the core to close it. The event's init in host/nn_os_sync.c reaches obj()'s checkpoint (hos_vcore_checkpoint),
  which gives the core to the waiting thread: Open must not hold renderer_event_lk then (that thread would wait for the
  lock with the core, and Open for the core with the lock): both must end within 2 s. The fixture's
  hos_system_event_init performs the checkpoint and its hos_system_event_init_nockpt does not, as the real ones do:
  checked on host/nn_os_sync.c (the first reaches hos_vcore_checkpoint through the functions it calls, the second not).

python -I -B tests/test_audio_renderer_event.py [--cxx <C++ compiler>]
"""
import argparse
import re
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
THREAD_START, THREAD_END = "/* ---- the renderer thread", "/* ---- renderer lifecycle"
HLES = ("HLE(_ZN2nn5audio17OpenAudioRenderer", "HLE(_ZN2nn5audio18StartAudioRenderer",
        "HLE(_ZN2nn5audio18CloseAudioRenderer")

HARNESS = r"""
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <mutex>
#include <shared_mutex>
#include <thread>
typedef unsigned long DWORD;
typedef void *HANDLE;
#define WINAPI
struct SRWLOCK { std::shared_mutex m; };
#define SRWLOCK_INIT {}
static void AcquireSRWLockShared(SRWLOCK *l) { l->m.lock_shared(); }
static void ReleaseSRWLockShared(SRWLOCK *l) { l->m.unlock_shared(); }
static void AcquireSRWLockExclusive(SRWLOCK *l) { l->m.lock(); }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { l->m.unlock(); }
struct Ctx { uint64_t x[31]; };
#define HLE(sym) static void sym(Ctx *c)
#define ARG(n) (c->x[n])
#define RET(v) (c->x[0] = (uint64_t)(v))
static uint64_t handle_out;
#define G64(a) (*(uint64_t *)&handle_out)
#define FRAME 240
#define OUT_MAX_CH 6
enum { HOS_OPT_AUDIO_OUTPUT = 1 };
static int out_channels = 2, ncmds;
static int64_t last_update_ns;
#define FAIL(...) do { std::fprintf(stderr, "FAIL: " __VA_ARGS__); std::fputc('\n', stderr); std::fflush(stderr); std::_Exit(1); } while (0)
static int64_t hos_now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static void hos_sleep_ns(int64_t) { std::this_thread::sleep_for(std::chrono::microseconds(200)); }
static int64_t audio_mix_deadline(int64_t now, int64_t, int64_t period) { return now + period; }
static void hos_thread_boost(int) {}
static void output_open() {}
static void output_route_update() {}
static void au_lock() {}
static void au_unlock() {}
static void commit() {}
static float audio_player_gain() { return 1.0f; }
static float audio_apply_gain(int16_t *, int, int, float from, float) { return from; }
int rx_option(int, int otherwise) { return otherwise; }
static void audio_mono(int16_t *, int, int, int) {}
static void output_frame(const int16_t *) {}
static void dump_finish() {}
static void hos_log(const char *, ...) {}
/* (virtual cores: one core, held by the guest thread that runs. hos_vcore_checkpoint, as obj()'s in host/nn_os_sync.c,
   with another guest thread waiting for the core gives it to that one and waits to have it back; checkpoints counts
   those. guest: this thread's guest id, 0 on a host thread (the renderer thread's)) */
static std::mutex core_mx;
static std::condition_variable core_cv;
static int core_owner, core_queued;
static thread_local int guest;
static std::atomic<int> checkpoints{0};
static void core_take() {
    std::unique_lock<std::mutex> l(core_mx);
    if (!core_owner) {
        core_owner = guest;
        return;
    }
    core_queued = guest;
    core_cv.wait(l, [] { return core_owner == guest; });
}
static void core_give() {
    std::lock_guard<std::mutex> l(core_mx);
    core_owner = core_queued;
    core_queued = 0;
    core_cv.notify_all();
}
static bool core_owner_is(int id) { std::lock_guard<std::mutex> l(core_mx); return core_owner == id; }
static bool core_queued_is(int id) { std::lock_guard<std::mutex> l(core_mx); return core_queued == id; }
void hos_vcore_checkpoint() {
    if (!guest) return;
    std::unique_lock<std::mutex> l(core_mx);
    if (!core_queued) return;
    ++checkpoints;
    core_owner = core_queued;
    core_queued = guest;
    core_cv.notify_all();
    core_cv.wait(l, [] { return core_owner == guest; });
}
/* (the OS event at the renderer's address: each init makes it again; made: how many times. hos_system_event_init
   reaches obj()'s checkpoint (event_init, fresh, obj), the _nockpt one does not: checked on host/nn_os_sync.c below) */
static std::atomic<uint64_t> event_key{0};
static std::atomic<int> made{0};
void hos_system_event_init(uint64_t key, int) { hos_vcore_checkpoint(); event_key = key; ++made; }
void hos_system_event_init_nockpt(uint64_t key, int) { event_key = key; ++made; }
/* (gates: the renderer thread held in its frame (1) or at its signal's lookup (2), once) */
static std::atomic<int> gate_at{0};
static std::atomic<bool> held{false}, go{false};
static void gate(int where) {
    if (gate_at.load() != where || held.exchange(true)) return;
    while (!go.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
static std::atomic<int> frame_made{0}, stale{0}, fresh_signals{0};
static void render_frame(int16_t *, int) {
    frame_made = made.load();   /* (the event this frame is rendered for) */
    gate(1);
}
void hos_system_event_signal(uint64_t key) {
    gate(2);   /* (the address in hand, before the lookup) */
    if (key != event_key.load()) FAIL("the renderer signalled %#llx, not its event", (unsigned long long)key);
    if (made.load() != frame_made.load()) ++stale;
    else if (made.load() == 2) ++fresh_signals;
}
static HANDLE CreateThread(void *, int, DWORD (*f)(void *), void *, int, void *) {
    std::thread(f, nullptr).detach();
    return (HANDLE)1;
}
"""

CASES = r"""
static void wait_until_true(const std::atomic<bool> &v, const char *what) {
    for (int i = 0; i < 5000 && !v.load(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!v.load()) FAIL("%s in 5 s", what);
}
/* checkpoint: guest 1 holds the core and opens the renderer while guest 2 waits for the core, to close it. Open's
   checkpoint gives guest 2 the core; Open must not hold renderer_event_lk then, or guest 2 waits for the lock with the
   core and guest 1 for the core with the lock (and the renderer thread's next signal waits for the lock too) */
static void checkpoint_case() {
    std::atomic<bool> opened{false}, closed{false}, go1{false};
    std::thread g1([&] {
        guest = 1;
        core_take();
        while (!go1.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        Ctx c{};
        c.x[1] = 0x81000040;
        _ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvm(&c);
        opened = true;
        core_give();
    });
    std::thread g2([&] {
        while (!core_owner_is(1)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        guest = 2;
        core_take();   /* (behind guest 1) */
        Ctx c{};
        c.x[1] = 0x81000040;
        _ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE(&c);
        closed = true;
        core_give();
    });
    for (int i = 0; i < 5000 && !core_queued_is(2); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!core_queued_is(2)) FAIL("the second guest thread did not wait for the core in 5 s");
    go1 = true;
    for (int i = 0; i < 2000 && !(opened.load() && closed.load()); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!opened.load() || !closed.load())
        FAIL("Open gave its virtual core up at a checkpoint while it held renderer_event_lk: in 2 s the guest thread on the "
             "core did not get the lock (Close %s) and Open did not get the core back (%s)", closed.load() ? "done" : "waiting",
             opened.load() ? "done" : "waiting");
    g1.join();
    g2.join();
    if (checkpoints.load() != 1) FAIL("Open's checkpoint gave the core to the waiting guest thread %d times, not once", checkpoints.load());
    if (made.load() != 1) FAIL("the event was made %d times, not once", made.load());
    std::printf("checkpoint: Open gave its core up at its checkpoint to a guest thread that closed the renderer, and both "
                "ended\nok\n");
    std::fflush(stdout);
    std::_Exit(0);
}
int main(int argc, char **argv) {
    if (argc != 2 || (std::strcmp(argv[1], "frame") && std::strcmp(argv[1], "lookup") && std::strcmp(argv[1], "checkpoint")))
        FAIL("usage: frame|lookup|checkpoint");
    if (!std::strcmp(argv[1], "checkpoint")) checkpoint_case();
    const int where = !std::strcmp(argv[1], "frame") ? 1 : 2;
    Ctx c{};
    c.x[1] = 0x81000040;   /* (the game's SystemEvent: the same address each time) */
    _ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvm(&c);
    _ZN2nn5audio18StartAudioRendererENS0_19AudioRendererHandleE(&c);
    for (int i = 0; i < 5000 && frame_made.load() == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (made.load() != 1 || frame_made.load() != 1) FAIL("the renderer rendered no frame for its event");
    gate_at = where;
    wait_until_true(held, where == 1 ? "the renderer thread reached no frame" : "the renderer thread reached no signal");
    std::atomic<bool> reopened{false};
    std::thread closer([&] {   /* (the game: close, then open again with an event at the same address) */
        Ctx cc{};
        cc.x[1] = c.x[1];
        _ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE(&cc);
        _ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvm(&cc);
        reopened = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));   /* (closed and opened again by now, unless it waits) */
    const bool before = reopened.load();
    go = true;
    closer.join();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));   /* (the held frame's signal, if any, is made) */
    if (made.load() != 2) FAIL("the event was made %d times, not twice (open, open again)", made.load());
    if (stale.load())
        FAIL("a frame rendered for the closed renderer signalled the event opened again at the same address (held %s; "
             "the renderer %s opened again while it was held)", where == 1 ? "in its frame" : "at its signal's lookup",
             before ? "was" : "was not");
    _ZN2nn5audio18StartAudioRendererENS0_19AudioRendererHandleE(&c);
    for (int i = 0; i < 5000 && fresh_signals.load() == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (!fresh_signals.load()) FAIL("the renderer opened again and started signals its event no more");
    std::printf("%s: held, the renderer %s opened again; no stale signal; the new renderer's frames signal its event\nok\n",
                argv[1], before ? "was" : "waited to be");
    std::fflush(stdout);
    std::_Exit(0);
}
"""


def reaches(text, name, callee):
    """Whether function name of a C source calls callee itself or through the source's functions it calls (None: no
    name there)"""
    code = re.sub(r"/\*.*?\*/|//[^\n]*", " ", text, flags=re.S)   # (words in comments are not calls)
    defs = {}
    for m in re.finditer(r"\b(\w+)\s*\(((?:[^;{}()]|\([^()]*\))*)\)\s*\{", code):
        if m.group(1) not in ("if", "for", "while", "switch", "return", "sizeof"):
            body = block(code[m.start():], m.group(0), unique=False)
            defs.setdefault(m.group(1), []).append(body[body.index("{"):])
    if name not in defs:
        return None
    seen, todo = set(), [name]
    while todo:
        n = todo.pop()
        if n in seen or n not in defs:
            continue
        seen.add(n)
        for body in defs[n]:
            for c in re.findall(r"\b(\w+)\s*\(", body):
                if c == callee:
                    return True
                todo.append(c)
    return False


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cxx", default="c++")
    a = p.parse_args()
    source = (ROOT / "host" / "nn_audio.c").read_text(encoding="utf-8")
    if THREAD_START not in source or THREAD_END not in source:
        raise SystemExit("FAIL: host/nn_audio.c has no renderer thread section ('%s')" % THREAD_START)
    thread = source[source.index(THREAD_START):source.index(THREAD_END)]
    text = HARNESS + thread + "\n".join(block(source, h) for h in HLES) + CASES
    failed = []
    # (the fixture's two event inits are host/nn_os_sync.c's: the one reaches obj()'s checkpoint, the other does not)
    sync = (ROOT / "host" / "nn_os_sync.c").read_text(encoding="utf-8")
    for name, want in (("hos_system_event_init", True), ("hos_system_event_init_nockpt", False)):
        got = reaches(sync, name, "hos_vcore_checkpoint")
        if got is None:
            failed.append("host/nn_os_sync.c has no %s" % name)
        elif got != want:
            failed.append("host/nn_os_sync.c's %s %s hos_vcore_checkpoint" % (name, "does not reach" if want else "reaches"))
    with tempfile.TemporaryDirectory(prefix="audio-renderer-event-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / "fixture.exe"
        cpp.write_text(text, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++17", "-O2", "-pthread", str(cpp), "-o", str(exe)], check=True)
        for case in ("lookup", "frame", "checkpoint"):
            try:
                r = subprocess.run([str(exe), case], capture_output=True, text=True, timeout=60)
                out = (r.stdout + r.stderr).strip().replace("\n", " | ")
                if r.returncode != 0 or not r.stdout.strip().endswith("ok"):
                    failed.append("%s: %s" % (case, out))
            except subprocess.TimeoutExpired:
                out = "stalled (no exit in 60 s)"
                failed.append("%s: %s" % (case, out))
            print("%s: %s" % (case, out))
    if failed:
        raise SystemExit("FAIL:\n" + "\n".join(failed))
    print("PASS: a frame of a closed renderer signals no event opened again at its address, held at its lookup or in "
          "its frame; the renderer opened again signals its new event; Open gives its core up at its checkpoint without "
          "renderer_event_lk held, and its event's init under the lock reaches no checkpoint")


if __name__ == "__main__":
    main()
