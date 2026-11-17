"""The Debug tab's actions wait in order, and the presses of one amount are summed (gpu/vk/cheat_queue.h, used by gpu/vk/vk_menu.cpp).

They were one atomic int that Link's update took with an exchange: a second press before the next update replaced the first, so
a held Left or Right on an item's quantity (12 presses a second, then 30) or a quick run of presses kept only the last whenever the
game ran slower than the keys repeat (issue #871, "repeated presses result in only one item being added").

The header is compiled and run: order kept, sixteen at most, an amount's presses summed into the one waiting (never into another
item's, a tool's or an unlock) within what one action holds, and a thread putting amount presses while another takes them loses
none. The menu's source is read for the wiring: every press goes through the queue and Link's update takes from it. No game, no GPU.

    python -I -B tests/test_cheat_queue.py [--cxx c++] [--tsan]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include "cheat_queue.h"
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
using mkwvk::CheatQueue;
static int item_action(int item, int delta) { return CheatQueue::kItemBase + item * CheatQueue::kItemStride + CheatQueue::kOpZero + delta; }
int main() {
    {   // order, and nothing there
        CheatQueue q;
        CHECK(q.take() == 0);
        CHECK(q.push(2) && q.push(1007) && q.push(999));
        CHECK(q.take() == 2 && q.take() == 1007 && q.take() == 999 && q.take() == 0);
        CHECK(!q.push(0) && !q.push(-5));   // (0 is "none": it is not an action)
    }
    {   // sixteen wait at most; the oldest are kept
        CheatQueue q;
        for (int i = 1; i <= 16; i++) CHECK(q.push(100 + i));
        CHECK(!q.push(200) && !q.push_amount(3, 1));
        CHECK(q.take() == 101);
        CHECK(q.push(300));   // (room again)
        for (int i = 2; i <= 16; i++) CHECK(q.take() == 100 + i);
        CHECK(q.take() == 300 && q.take() == 0);
    }
    {   // the presses of one amount sum into the action waiting
        CheatQueue q;
        CHECK(q.push_amount(1, 1) && q.push_amount(1, 1) && q.push_amount(1, 1));
        CHECK(q.take() == item_action(1, 3) && q.take() == 0);
        CHECK(q.push_amount(1, -1) && q.push_amount(1, -1));
        CHECK(q.take() == item_action(1, -2));
        CHECK(q.push_amount(4, 1) && q.push_amount(4, -1));   // (they cancel: one action of 0, which the game side ignores)
        CHECK(q.take() == item_action(4, 0));
    }
    {   // never into another item's, a tool's or an unlock; the order of what came between is kept
        CheatQueue q;
        CHECK(q.push_amount(1, 1) && q.push_amount(2, 1) && q.push_amount(1, 1));
        CHECK(q.take() == item_action(1, 1) && q.take() == item_action(2, 1) && q.take() == item_action(1, 1));
        CHECK(q.push_amount(1, 1) && q.push(999) && q.push_amount(1, 1));
        CHECK(q.take() == item_action(1, 1) && q.take() == 999 && q.take() == item_action(1, 1));
        CHECK(q.push(CheatQueue::kItemBase + 1 * CheatQueue::kItemStride + 200) && q.push_amount(1, 1));   // (an unlock, then a press)
        CHECK(q.take() == CheatQueue::kItemBase + 256 + 200 && q.take() == item_action(1, 1));
        CHECK(q.push(1000 + 5) && q.push_amount(1, 1));
        CHECK(q.take() == 1005 && q.take() == item_action(1, 1));
    }
    {   // one action holds -64 to 63: more presses than that are not kept, and nothing wraps
        CheatQueue q;
        int kept = 0;
        for (int i = 0; i < 100; i++) kept += q.push_amount(7, 1);
        CHECK(kept == 63 && q.take() == item_action(7, 63) && q.take() == 0);
        kept = 0;
        for (int i = 0; i < 100; i++) kept += q.push_amount(7, -1);
        CHECK(kept == 64 && q.take() == item_action(7, -64) && q.take() == 0);
        CHECK(!q.push_amount(-1, 1) && !q.push_amount(1, 0) && q.take() == 0);
    }
    {   // a thread putting presses while another takes: every press arrives, in the sum
        CheatQueue q;
        constexpr int kPresses = 200000;
        std::atomic<bool> done{false};
        long total = 0;
        std::thread taker([&] {
            for (;;) {
                const int a = q.take();
                if (a) total += (a - CheatQueue::kItemBase - 5 * CheatQueue::kItemStride) - CheatQueue::kOpZero;
                else if (done.load()) {
                    const int rest = q.take();
                    if (!rest) break;
                    total += (rest - CheatQueue::kItemBase - 5 * CheatQueue::kItemStride) - CheatQueue::kOpZero;
                }
            }
        });
        for (int i = 0; i < kPresses; i++)
            while (!q.push_amount(5, 1)) std::this_thread::yield();   // (the sum is at most 63: wait for the taker, as a player would)
        done.store(true);
        taker.join();
        CHECK(total == kPresses);
    }
    std::puts("PASS: the cheat queue keeps order, sums an amount's presses, holds sixteen and loses nothing between two threads");
    return 0;
}
'''


def need(ok, why):
    if not ok:
        raise SystemExit("test_cheat_queue: " + why)


def block(source, signature):
    start = source.index(signature)
    end = source.index("\n}", start)
    return source[start:end]


def wiring():
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    need('#include "cheat_queue.h"' in menu, "vk_menu.cpp does not include cheat_queue.h")
    need("CheatQueue cheat_queue;" in menu, "vk_menu.cpp has no CheatQueue")
    need("std::atomic<int> cheat_action" not in menu, "the one-slot atomic cheat_action is still there")
    need(not re.search(r"\bcheat_action\b", menu), "vk_menu.cpp still names cheat_action")
    take = block(menu, "int menu_take_cheat_action()")
    need("cheat_queue.take()" in take, "menu_take_cheat_action does not take from the queue")
    # (every amount press on the Inventory page is summed, every other action queued)
    need("cheat_queue.push_amount(item_choice, press[4] ? 1 : -1)" in menu, "the amount's Left and Right do not go through push_amount")
    pushes = re.findall(r"cheat_queue\.push\(", menu)
    need(len(pushes) >= 6, "only %d queued tool actions: the time, the pouch, the age (twice), the unlock and the teleport are queued" % len(pushes))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--tsan", action="store_true")
    args = parser.parse_args()
    wiring()
    with tempfile.TemporaryDirectory(prefix="cheat-queue-") as tmp:
        src, exe = Path(tmp) / "queue.cpp", Path(tmp) / "queue.exe"
        src.write_text(FIXTURE, encoding="utf-8")
        cmd = [args.cxx, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread", "-D_CRT_SECURE_NO_WARNINGS",
               "-I" + str(ROOT / "gpu" / "vk"), str(src), "-o", str(exe)]
        if args.tsan:
            cmd += ["-fsanitize=thread", "-fno-omit-frame-pointer"]
        subprocess.run(cmd, check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
    print(result.stdout, end="")
    if result.returncode:
        raise SystemExit("test_cheat_queue: the fixture stopped with %d\n%s" % (result.returncode, result.stderr))


if __name__ == "__main__":
    main()
