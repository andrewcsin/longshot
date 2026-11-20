#!/usr/bin/env python3
"""A memory tour: start a game folder through the control bridge, load a save, teleport through some areas while
sampling the game's memory and the system's, and write what it saw. For a report like "the game outgrows 16 GB of RAM
and the swap fills" (or for a change that should move it): one command, and numbers that two PCs, or two builds, can
compare.

    python -I scripts/memtour.py GAME_DIR (--save SAVE_FOLDER [--slot NN] | --repo-save NAME) [--out DIR]
        [--dests 13,1,2,3,0,7,9,11 | all] [--dwell 40] [--laps 1] [--settle 20] [--interval 2]
        [--env NAME=VALUE ...] [--exe FILE] [--image FILE --romfs DIR] [--wrapper '["admission", "command"]']

It uses the control bridge's client, `scripts/longshot_bridge.py` (docs/dev/reference/control-bridge.md): a run with
the test profile, as `longshot_ctl.py launch --profile test` (headless, a copy of the save, the game
folder's own options), A pressed until the save is loaded, the OoT debug teleport to each destination (`longshot_ctl.py
teleport` lists them; `all` takes every one) with a walk and camera swings for DWELL seconds in each, and a clean quit.
A first start prepares shaders before the first frame: give it `--launch-timeout`, or run the game once first.

Written to OUT (default `runs/memtour-<time>` in the development folder, `dev.py paths runs`; a new folder):
    mem.csv      one row every INTERVAL seconds: the game's RssAnon, RssShmem, swap (anonymous and shared), the sum
                 `game_total` (resident + swapped, file pages left out: they can be dropped), MemAvailable, swap in use;
                 then the renderer's newest `vk: budget:` line of the run's log (every 600 presents, gpu/vk/mem_account.h):
                 the VRAM its pools hold, the driver's allowance and count and what no pool reports, the RAM they hold,
                 the process's private memory, and a column for each pool (MB; empty until the first line, and
                 `vram_unaccounted` empty where the driver gives no count)
    marks.csv    the tour's events with wall times (in_play, each teleport, arrival, dwell)
    summary.md   the peaks and each area's peak, end value and lowest MemAvailable
    run/         the control run's folder (manifest, log.txt, shots/)

On Windows mem.csv's memory columns are others (WIN_COLUMNS), with the same budget columns after them: the game's
commit charge (`private`, what counts against RAM plus the page file) split by where it is in the game's address
space, from VirtualQueryEx: `guest` (the guest window's committed pages), `write_combined` (committed private memory
mapped write-combined: on NVIDIA every device-local allocation, the VRAM blocks, is charged to the process this way,
using no RAM) and `other` (the rest: the host's and the driver's heaps), with the working set, the system's commit and
its limit, and the RAM available. `--image` and `--romfs` run it on a development build that has no image beside it.

Linux (/proc) and Windows. The numbers are observations of one run: a change is shown by runs in turn, on the same
PC, the same scene and the same settings, not by one run each way. Standard library only."""
import argparse
import csv
import json
import os
import re
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import longshot_bridge  # noqa: E402
from tours.memory import proc_mb  # noqa: E402

DEFAULT_DESTS = "13,1,2,3,0,7,9,11"
# (the renderer's pools by the ledger they can be in, as gpu/vk/vk_texture.cpp and vk_memory.cpp register them:
# tests/test_mem_account.py checks that every registered name is here)
BUDGET_VRAM = ["textures", "sparse textures", "target pool", "dead images", "dead buffers", "other images", "blocks free",
               "mirrors", "shadows", "staging", "captures", "capture spares", "imports", "retired imports", "other buffers"]
BUDGET_RAM = ["imports", "retired imports", "retired records", "captures", "capture spares", "capture staging spares",
              "capture table", "staging", "textures in RAM", "target pool", "dead images", "dead buffers", "other images",
              "other buffers"]
BUDGET_COLUMNS = (["vram_sum", "vram_allowed", "vram_driver", "vram_unaccounted"]
                  + ["vram_" + n.replace(" ", "_") for n in BUDGET_VRAM] + ["vram_others", "ram_sum", "ram_private"]
                  + ["ram_" + n.replace(" ", "_") for n in BUDGET_RAM] + ["ram_others"])
COLUMNS = ["t", "wall", "pid", "rss", "anon", "shmem", "file", "vmswap", "swap_all", "shmem_swapped", "game_total",
           "memavail", "swapused", "sys_shmem"] + BUDGET_COLUMNS
# ("unaccounted n/a": the driver gives no count of its own, so there is nothing to take the sum from: an empty cell)
BUDGET_LINE = re.compile(r"vk: budget: VRAM (\d+) of (\d+) MB \((\d+) MB by the driver, (?:(-?\d+) MB unaccounted|unaccounted "
                         r"n/a)\): (.*); RAM (\d+) MB \(the process's private memory (\d+) MB\): (.*)$")


def sample(pid, proc="/proc"):
    """One row of memory numbers (MB) for process `pid`, or None. game_total = RssAnon + RssShmem + smaps Swap: what the
    game holds in RAM and in swap, shared memory included (VmSwap counts only the anonymous swap entries)."""
    st = proc_mb(f"{proc}/{pid}/status", ("VmRSS", "RssAnon", "RssShmem", "RssFile", "VmSwap"))
    sm = proc_mb(f"{proc}/{pid}/smaps_rollup", ("Swap",))
    mi = proc_mb(f"{proc}/meminfo", ("MemAvailable", "SwapTotal", "SwapFree", "Shmem"))
    if not st or sm is None or not mi or "RssAnon" not in st or "MemAvailable" not in mi:
        return None
    swap_all, vmswap = sm.get("Swap", 0), st.get("VmSwap", 0)
    return dict(pid=pid, rss=st["VmRSS"], anon=st["RssAnon"], shmem=st["RssShmem"], file=st.get("RssFile", 0),
                vmswap=vmswap, swap_all=swap_all, shmem_swapped=max(swap_all - vmswap, 0),
                game_total=st["RssAnon"] + st["RssShmem"] + swap_all, memavail=mi["MemAvailable"],
                swapused=mi.get("SwapTotal", 0) - mi.get("SwapFree", 0), sys_shmem=mi.get("Shmem", 0))


def parse_budget(line):
    """{column: MB} for a log line with the renderer's `vk: budget:` in it (every BUDGET_COLUMNS key), or None. A pool
    the line leaves out holds nothing: 0. A pool this script has no column for is added to its ledger's others."""
    m = BUDGET_LINE.search(line.rstrip("\r\n"))
    if not m:
        return None
    out = dict.fromkeys(BUDGET_COLUMNS, 0)
    out.update(vram_sum=int(m[1]), vram_allowed=int(m[2]), vram_driver=int(m[3]),
               vram_unaccounted="" if m[4] is None else int(m[4]), ram_sum=int(m[6]), ram_private=int(m[7]))
    for ledger, known, pools in (("vram_", BUDGET_VRAM, m[5]), ("ram_", BUDGET_RAM, m[8])):
        for item in pools.split(", "):
            name, _, mb = item.rpartition(" ")
            if not name or not mb.isdigit():   # ("none", or a list the log cut short)
                continue
            out[ledger + (name.replace(" ", "_") if name in known else "others")] += int(mb)
    return out

# (Windows' rows: the commit charge split by where it is, then the same budget columns from the log)
WIN_COLUMNS = ["t", "wall", "pid", "private", "working_set", "guest", "write_combined", "other", "commit", "commit_limit",
               "ram_avail"] + BUDGET_COLUMNS
GUEST_BASE = 0x100000000000   # (A64_HOST_BASE, third_party/a64-kit/rt/a64.h: the guest window's reservation)
MEM_COMMIT, MEM_PRIVATE, PAGE_WRITECOMBINE = 0x1000, 0x20000, 0x400


def split_regions(regions, guest_base=GUEST_BASE):
    """{guest, write_combined, other} in MB: the committed private memory of `regions`, (allocation base, type, state,
    protect, size) each as VirtualQueryEx gives them, by where it is: the guest window's reservation, memory mapped
    write-combined (on NVIDIA the VRAM blocks the driver charges to the process), and the rest"""
    out = {"guest": 0, "write_combined": 0, "other": 0}
    for base, kind, state, protect, size in regions:
        if state != MEM_COMMIT or kind != MEM_PRIVATE:
            continue
        key = "guest" if base == guest_base else "write_combined" if protect & PAGE_WRITECOMBINE else "other"
        out[key] += size
    return {k: v >> 20 for k, v in out.items()}


def win_api():
    """(regions(pid), counters(pid), system()) over kernel32 and psapi; each gives None when it can't read"""
    import ctypes
    from ctypes import wintypes as W

    class MBI(ctypes.Structure):
        _fields_ = [("BaseAddress", ctypes.c_uint64), ("AllocationBase", ctypes.c_uint64), ("AllocationProtect", W.DWORD),
                    ("PartitionId", W.WORD), ("RegionSize", ctypes.c_uint64), ("State", W.DWORD), ("Protect", W.DWORD),
                    ("Type", W.DWORD)]

    class PMC(ctypes.Structure):
        _fields_ = [("cb", W.DWORD), ("PageFaultCount", W.DWORD)] + [(n, ctypes.c_size_t) for n in (
            "PeakWorkingSetSize", "WorkingSetSize", "QuotaPeakPagedPoolUsage", "QuotaPagedPoolUsage",
            "QuotaPeakNonPagedPoolUsage", "QuotaNonPagedPoolUsage", "PagefileUsage", "PeakPagefileUsage", "PrivateUsage")]

    class PI(ctypes.Structure):
        _fields_ = [("cb", W.DWORD)] + [(n, ctypes.c_size_t) for n in (
            "CommitTotal", "CommitLimit", "CommitPeak", "PhysicalTotal", "PhysicalAvailable", "SystemCache", "KernelTotal",
            "KernelPaged", "KernelNonpaged", "PageSize")] + [(n, W.DWORD) for n in ("HandleCount", "ProcessCount",
                                                                                   "ThreadCount")]

    k = ctypes.WinDLL("kernel32", use_last_error=True)
    psapi = ctypes.WinDLL("psapi", use_last_error=True)
    k.OpenProcess.restype = W.HANDLE
    k.OpenProcess.argtypes = [W.DWORD, W.BOOL, W.DWORD]
    k.CloseHandle.argtypes = [W.HANDLE]
    k.GetExitCodeProcess.argtypes = [W.HANDLE, ctypes.POINTER(W.DWORD)]
    k.VirtualQueryEx.argtypes = [W.HANDLE, ctypes.c_uint64, ctypes.POINTER(MBI), ctypes.c_size_t]
    k.VirtualQueryEx.restype = ctypes.c_size_t
    psapi.GetProcessMemoryInfo.argtypes = [W.HANDLE, ctypes.POINTER(PMC), W.DWORD]
    psapi.GetPerformanceInfo.argtypes = [ctypes.POINTER(PI), W.DWORD]
    QUERY = 0x400   # (PROCESS_QUERY_INFORMATION: the layout and the counters, never the memory's contents)
    STILL_ACTIVE = 259

    def opened(pid, fn):
        h = k.OpenProcess(QUERY, False, pid)
        if not h:
            return None
        try:
            code = W.DWORD()
            if not k.GetExitCodeProcess(h, ctypes.byref(code)) or code.value != STILL_ACTIVE:
                return None
            return fn(h)
        finally:
            k.CloseHandle(h)

    def regions(pid):
        def walk(h):
            out, addr, m = [], 0, MBI()
            while addr < 1 << 47 and k.VirtualQueryEx(h, addr, ctypes.byref(m), ctypes.sizeof(m)):
                out.append((m.AllocationBase, m.Type, m.State, m.Protect, m.RegionSize))
                addr = m.BaseAddress + m.RegionSize
            return out
        return opened(pid, walk)

    def counters(pid):
        def read(h):
            c = PMC()
            c.cb = ctypes.sizeof(PMC)
            return (c.PrivateUsage >> 20, c.WorkingSetSize >> 20) if psapi.GetProcessMemoryInfo(h, ctypes.byref(c), c.cb) \
                else None
        return opened(pid, read)

    def system():
        p = PI()
        p.cb = ctypes.sizeof(PI)
        if not psapi.GetPerformanceInfo(ctypes.byref(p), p.cb):
            return None
        mb = lambda pages: pages * p.PageSize >> 20
        return mb(p.CommitTotal), mb(p.CommitLimit), mb(p.PhysicalAvailable)

    return regions, counters, system


def win_sample(pid, api=None):
    """One row of WIN_COLUMNS' memory numbers (MB) for process `pid` on Windows, or None when it is gone. `api`:
    win_api()'s three"""
    regions, counters, system = api or win_api()
    c = counters(pid)
    r = regions(pid) if c else None
    s = system() if r is not None else None
    if not c or r is None or not s:
        return None
    return dict(pid=pid, private=c[0], working_set=c[1], **split_regions(r), commit=s[0], commit_limit=s[1],
                ram_avail=s[2])


class BudgetLog:
    """The newest `vk: budget:` line of a log that is still being written: newest() reads what was added since the
    last call and returns parse_budget's columns for the last such line so far ({} before the first, or with no log)"""

    def __init__(self, path):
        self.path, self.at, self.rest, self.last = path, 0, b"", {}

    def newest(self):
        if not self.path:
            return self.last
        try:
            with open(self.path, "rb") as f:
                f.seek(self.at)
                data = self.rest + f.read()
                self.at = f.tell()
        except OSError:
            return self.last
        lines = data.split(b"\n")
        self.rest = lines.pop()   # (a line still being written: read whole at the next call)
        for line in reversed(lines):   # (the pools' line, not the arbiter's "vk: budget: gave back ..." ones)
            row = parse_budget(line.decode("utf-8", "replace")) if b"vk: budget: VRAM" in line else None
            if row:
                self.last = row
                break
        return self.last


class Sampler(threading.Thread):
    """Writes a row to `path` every `interval` seconds until stopped or the process is gone. `log`: the game's log,
    for the budget columns (none: they stay empty). Linux reads `proc`; on Windows (`windows`, the default there) the
    rows are win_sample's, WIN_COLUMNS, and `api` stands in for win_api()"""

    def __init__(self, pid, path, interval=2.0, proc="/proc", log=None, windows=None, api=None):
        super().__init__(daemon=True)
        self.pid, self.path, self.interval, self.proc = pid, path, interval, proc
        self.budget = BudgetLog(log)
        self.windows = os.name == "nt" if windows is None else windows
        self.api = api
        self.columns = WIN_COLUMNS if self.windows else COLUMNS
        self.stop_event = threading.Event()

    def take(self):
        """A row, None for none this time, or False once the process is gone"""
        if self.windows:
            return win_sample(self.pid, self.api) or False   # (OpenProcess or its exit code: gone)
        row = sample(self.pid, self.proc)
        return False if row is None and not os.path.isdir(f"{self.proc}/{self.pid}") else row

    def run(self):
        t0 = time.time()
        if self.windows and self.api is None:
            self.api = win_api()
        with open(self.path, "w", buffering=1, newline="") as f:
            w = csv.writer(f)
            w.writerow(self.columns)
            while not self.stop_event.is_set():
                now = time.time()
                row = self.take()
                if row is False:
                    break
                if row:
                    row.update(t=round(now - t0, 1), wall=round(now, 1))
                    row.update(self.budget.newest())
                    w.writerow([row.get(c, "") for c in self.columns])
                self.stop_event.wait(max(0.0, self.interval - (time.time() - now)))

    def stop(self):
        self.stop_event.set()
        self.join(10)


class Marks:
    """Events with wall times, to marks.csv as they happen and in memory for the summary"""

    def __init__(self, path, echo=True):
        self.rows, self.echo = [], echo
        self.f = open(path, "w", buffering=1, newline="")
        self.w = csv.writer(self.f)
        self.w.writerow(["wall", "event", "detail"])

    def __call__(self, event, detail=""):
        wall = time.time()
        self.rows.append((wall, event, str(detail)))
        self.w.writerow([f"{wall:.1f}", event, detail])
        if self.echo:
            print(f'{time.strftime("%H:%M:%S")} {event} {detail}', flush=True)

    def close(self):
        self.f.close()


WALK = [("L", 0, 1, 150), ("R", 0.6, 0, 60), ("L", 0.7, 0.7, 120), ("R", -0.6, 0, 60), ("L", -0.7, 0.7, 120),
        ("L", 0, -1, 90), ("R", 0.8, 0, 90)]   # (stick, x, y, frames): forward with turns and camera swings


class Tour:
    """The tour itself, against a control bridge `b` (longshot_bridge.Bridge or anything with its request()) and the
    client module `ctl` (for Failed and check)"""

    def __init__(self, ctl, b, mark, clock=time.time, sleep=time.sleep):
        self.ctl, self.b, self.mark, self.clock, self.sleep = ctl, b, mark, clock, sleep

    def request(self, cmd, **args):
        return self.ctl.check(self.b.request(cmd, **args))

    def to_play(self, timeout=600):
        """Press A through the title and the file select until the save is loaded and Link can be steered"""
        self.request("wait", event="frame", frame=1, timeout=900)
        end = self.clock() + timeout
        while True:
            if self.ctl.ready_status(self.request("status"), "play"):
                return
            if self.clock() > end:
                raise self.ctl.Failed("the save was not loaded after %d s" % timeout, 3)
            self.request("press", buttons="A", frames=8, timeout=30)
            self.request("wait", event="present", frames=60, timeout=60)

    def walk(self, seconds):
        end, i = self.clock() + seconds, 0
        while self.clock() < end:
            s, x, y, frames = WALK[i % len(WALK)]
            i += 1
            try:
                self.request("stick", stick=s, x=x, y=y, frames=frames, timeout=30)
            except self.ctl.Failed as e:
                self.mark("input_error", e)
                self.sleep(1)

    def destinations(self, spec):
        if spec != "all":
            return [int(x) for x in spec.split(",") if x.strip()]
        return [d["index"] for d in self.request("teleport")["destinations"]]

    def teleport(self, lap, d):
        """Send the teleport (the game refuses while it is busy: retried), wait for the map and for play again"""
        sent = None
        for _ in range(6):
            try:
                r = self.request("teleport", to=d, timeout=15)
            except self.ctl.Failed as e:
                self.mark("teleport_error", f"{d} {e}")
                if "event is playing" in str(e):
                    # a text box (the owl, a first visit's words) waits for A, not for time
                    try:
                        self.request("press", buttons="A", frames=8, timeout=30)
                    except self.ctl.Failed as pe:
                        self.mark("input_error", pe)
                self.sleep(3)
                continue
            if r.get("sent"):
                sent = r
                break
            self.mark("teleport_not_sent", f'{d} {r.get("refused") or r.get("error") or r}')
            self.sleep(4)
        if not sent:
            self.mark("teleport_failed", d)
            return False
        self.mark("teleport", f'{lap}:{d}:{sent.get("map")}')
        try:
            w = self.request("wait", timeout=90, event="map", map=sent.get("map"))
            self.mark("arrived", f'{lap}:{d}:{w.get("map")}')
            self.request("wait", timeout=90, event="in_play")
        except self.ctl.Failed as e:
            self.mark("arrive_error", f"{d} {e}")
        return True

    def run(self, dests, dwell, laps, settle):
        self.to_play()
        self.mark("in_play")
        self.walk(settle)
        for lap in range(laps):
            for d in dests:
                if self.teleport(lap, d):
                    self.mark("dwell", f"{lap}:{d}")
                    self.walk(dwell)
        self.mark("tour_done")


def read_rows(path):
    with open(path, newline="") as f:
        # (an empty cell: a budget column before the renderer's first line, or with no log)
        return [{k: float(v) if v != "" else float("nan") for k, v in r.items()} for r in csv.DictReader(f)]


def areas(marks):
    """[(label, start wall, end wall)] from the marks: the save's own area from in_play, then each teleport's dwell"""
    marks = [(float(w), e, d) for w, e, d in marks]
    out, cur = [], None
    for wall, event, detail in marks:
        if event in ("in_play", "teleport", "tour_done"):
            if cur:
                out.append((cur[0], cur[1], wall))
            cur = None if event == "tour_done" else (
                "start" if event == "in_play" else "teleport " + detail.replace(":", " "), wall)
    return out


def summarize(rows, marks, header=""):
    """Markdown: the run's peaks and each area's numbers. `rows` are mem.csv's rows, `marks` (wall, event, detail)"""
    if not rows:
        return header + "\nno memory samples\n"
    if "private" in rows[0]:
        return summarize_windows(rows, marks, header)
    col = lambda k, rs=rows: [r[k] for r in rs]
    last = rows[-1]
    out = [header.rstrip(), "", "| | MB |", "|---|---|",
           f"| peak game total (resident + swapped) | {max(col('game_total')):,.0f} |",
           f"| game total at the end | {last['game_total']:,.0f} |",
           f"| peak private memory (RssAnon + its swap) | {max(r['anon'] + r['vmswap'] for r in rows):,.0f} |",
           f"| peak shared memory (resident + swapped) | {max(r['shmem'] + r['shmem_swapped'] for r in rows):,.0f} |",
           f"| lowest MemAvailable | {min(col('memavail')):,.0f} |",
           f"| system swap in use, peak | {max(col('swapused')):,.0f} |",
           f"| samples (below 500 MB available) | {len(rows)} ({sum(r['memavail'] < 500 for r in rows)}) |", ""]
    areas_ = areas(marks)
    if areas_:
        out += ["| area | peak total | end total | end private | end shared | lowest MemAvailable | swap peak |",
                "|---|---|---|---|---|---|---|"]
        for label, a, b in areas_:
            rs = [r for r in rows if a <= r["wall"] <= b]
            if not rs:
                continue
            e = rs[-1]
            out.append(f"| {label} | {max(col('game_total', rs)):,.0f} | {e['game_total']:,.0f} | "
                       f"{e['anon'] + e['vmswap']:,.0f} | {e['shmem'] + e['shmem_swapped']:,.0f} | "
                       f"{min(col('memavail', rs)):,.0f} | {max(col('swapused', rs)):,.0f} |")
    return "\n".join(out) + "\n"

def summarize_windows(rows, marks, header=""):
    """summarize for Windows' rows (WIN_COLUMNS): the commit charge and its parts, the working set, the system's commit"""
    col = lambda k, rs=rows: [r[k] for r in rs]
    last = rows[-1]
    peak = max(rows, key=lambda r: r["commit"])
    out = [header.rstrip(), "", "| | MB |", "|---|---|",
           f"| peak private memory (the commit charge, against RAM plus the page file) | {max(col('private')):,.0f} |",
           f"| private memory at the end | {last['private']:,.0f} |",
           f"| ... the guest window's, at the end | {last['guest']:,.0f} |",
           f"| ... write-combined (on NVIDIA the VRAM blocks), at the end | {last['write_combined']:,.0f} |",
           f"| ... the rest (the host's and the driver's heaps), at the end | {last['other']:,.0f} |",
           f"| peak working set | {max(col('working_set')):,.0f} |",
           f"| peak system commit (its limit then) | {peak['commit']:,.0f} ({peak['commit_limit']:,.0f}) |",
           f"| lowest RAM available | {min(col('ram_avail')):,.0f} |",
           f"| samples | {len(rows)} |", ""]
    areas_ = areas(marks)
    if areas_:
        out += ["| area | peak private | end private | end guest | end write-combined | end rest | end working set | "
                "lowest RAM available |", "|---|---|---|---|---|---|---|---|"]
        for label, a, b in areas_:
            rs = [r for r in rows if a <= r["wall"] <= b]
            if not rs:
                continue
            e = rs[-1]
            out.append(f"| {label} | {max(col('private', rs)):,.0f} | {e['private']:,.0f} | {e['guest']:,.0f} | "
                       f"{e['write_combined']:,.0f} | {e['other']:,.0f} | {e['working_set']:,.0f} | "
                       f"{min(col('ram_avail', rs)):,.0f} |")
    return "\n".join(out) + "\n"


def parse(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("game_dir")
    where = ap.add_mutually_exclusive_group(required=True)
    where.add_argument("--save", help="a save folder: a copy is the run's save, the source is only read")
    where.add_argument("--repo-save", help="a repository save (assets/saves/NAME, longshot_ctl.py saves --repo) instead")
    ap.add_argument("--slot")
    ap.add_argument("--out", help="a new or empty folder (default runs/memtour-<time> in the development folder)")
    ap.add_argument("--dests", default=DEFAULT_DESTS, help="teleport indices, comma separated, or all")
    ap.add_argument("--dwell", type=float, default=40, help="seconds in each area")
    ap.add_argument("--laps", type=int, default=1)
    ap.add_argument("--settle", type=float, default=20, help="seconds in the save's own area before the first teleport")
    ap.add_argument("--interval", type=float, default=2.0, help="seconds between memory samples")
    ap.add_argument("--env", action="append", default=[], metavar="NAME=VALUE")
    ap.add_argument("--exe")
    ap.add_argument("--image", help="the game image, for a development build that has none beside it")
    ap.add_argument("--romfs", help="the romfs folder, with --image")
    ap.add_argument("--wrapper", help="a JSON array: an admission command the game starts behind")
    ap.add_argument("--launch-timeout", type=float, default=900)
    a = ap.parse_args(argv)
    if a.dwell < 0 or a.laps < 1 or a.settle < 0 or a.interval <= 0:
        ap.error("--dwell and --settle are not negative, --laps is at least 1, --interval is above 0")
    return a


def main(argv=None):
    a = parse(argv)
    if not sys.platform.startswith("linux") and os.name != "nt":
        print("memtour: memory is sampled from /proc on Linux and with VirtualQueryEx on Windows: neither here",
              file=sys.stderr)
        return 2
    env = {}
    for kv in a.env:
        k, sep, v = kv.partition("=")
        if not sep or not k:
            print("memtour: --env NAME=VALUE", file=sys.stderr)
            return 2
        env[k] = v
    out = Path(a.out or longshot_bridge.dev_home() / "runs" / ("memtour-" + time.strftime("%Y%m%d-%H%M%S"))).absolute()
    if out.is_symlink() or (out.exists() and (not out.is_dir() or any(out.iterdir()))):
        print(f"memtour: {out} is not a new or empty folder", file=sys.stderr)
        return 2
    out.mkdir(parents=True, exist_ok=True)
    session = sampler = bridge = None
    mark = Marks(out / "marks.csv")
    code = 0
    try:
        session = longshot_bridge.start_session(a.game_dir, run=str(out / "run"), exe=a.exe, image=a.image, romfs=a.romfs, save=a.save,
                                    slot=a.slot,
                                    repo_save=a.repo_save, profile="test", env=env, timeout=a.launch_timeout,
                                    wrapper=json.loads(a.wrapper) if a.wrapper else None)
        info = session.info()
        mark("started", f'pid {info["pid"]}')
        sampler = Sampler(info["pid"], out / "mem.csv", a.interval, log=info.get("log"))
        sampler.start()
        bridge = longshot_bridge.Bridge(info["socket"], 10)
        tour = Tour(longshot_bridge, bridge, mark)
        tour.run(tour.destinations(a.dests), a.dwell, a.laps, a.settle)
    except longshot_bridge.Failed as e:
        mark("error", e)
        print(f"memtour: {e}", file=sys.stderr)
        code = e.code if isinstance(e.code, int) and e.code else 1
    except KeyboardInterrupt:
        mark("interrupted")
        code = 130
    finally:
        if session:
            try:
                session.stop(30, terminate=True)
            except Exception as e:   # (the game is gone or going: the samples are what matter)
                print(f"memtour: stop: {e}", file=sys.stderr)
        if sampler:
            sampler.stop()
        mark.close()
        if bridge:
            bridge.close()
    header = f"# Memory tour of {a.game_dir}\n\nsave {a.save or 'repo ' + a.repo_save}, dests {a.dests}, dwell {a.dwell} s, laps {a.laps}, " \
             f"settle {a.settle} s, env {env or '-'}, {time.strftime('%Y-%m-%d %H:%M')}"
    if (out / "mem.csv").is_file():
        text = summarize(read_rows(out / "mem.csv"), mark.rows, header)
        (out / "summary.md").write_text(text)
        print(text)
    return code


if __name__ == "__main__":
    sys.exit(main())
