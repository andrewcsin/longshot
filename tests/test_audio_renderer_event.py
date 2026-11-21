"""The audio renderer's event: a frame of a closed renderer signals neither its event nor one opened again at the
same guest address.

The renderer thread (renderer_main) signals the game's event after each frame, by its guest address. When the game
closes the renderer and opens it again with an event at the same address (an nn::os::SystemEvent on the same stack or
heap slot), a frame the thread rendered for the old renderer must not signal the new event, nor (HOS_EVENT_HANDOFF=1)
hand it to a waiter: the address the thread already holds is the old event's.

The fixture runs the real renderer_main, OpenAudioRenderer, StartAudioRenderer and CloseAudioRenderer from
host/nn_audio.c on threads (portable C++: Windows and Linux); mixing, output and the OS event are stubs. The event at an
address is counted as made again (hos_system_event_init), and each signal is checked against the event the signalled
frame was rendered for. Two gated interleavings, each with the renderer open at one address:
- lookup: the thread is held after it has the event's address, before the signal looks it up; meanwhile another thread
  closes the renderer and opens it again at the same address. When the thread goes on, its signal must not reach the
  new event.
- frame: the thread is held while it renders a frame; meanwhile the renderer is closed and opened again at the same
  address. The frame's signal must not reach the new event.
In both, once the new renderer is started its frames signal the new event.

python -I -B tests/test_audio_renderer_event.py [--cxx <C++ compiler>]
"""
import argparse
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
/* (the OS event at the renderer's address: each init makes it again; made: how many times) */
static std::atomic<uint64_t> event_key{0};
static std::atomic<int> made{0};
void hos_system_event_init(uint64_t key, int) { event_key = key; ++made; }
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
int main(int argc, char **argv) {
    if (argc != 2 || (std::strcmp(argv[1], "frame") && std::strcmp(argv[1], "lookup"))) FAIL("usage: frame|lookup");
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
    with tempfile.TemporaryDirectory(prefix="audio-renderer-event-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / "fixture.exe"
        cpp.write_text(text, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++17", "-O2", "-pthread", str(cpp), "-o", str(exe)], check=True)
        for case in ("lookup", "frame"):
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
          "its frame; the renderer opened again signals its new event")


if __name__ == "__main__":
    main()
