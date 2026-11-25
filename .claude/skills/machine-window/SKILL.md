---
name: machine-window
description: Own a measurement window on the shared PC - one owner, a soak of N continuous samples with an explicit reset rule, a gate derived from measured peaks rather than configured caps, abort conditions checked before and during the run, and contamination marked instead of averaged. Use when queueing a timing, memory, suite or A/B window, when another agent shares the box, or when deciding whether a contaminated attempt can still be counted.
---

# One owner, one window

The job queue keeps ordinary work apart ([share a PC](../../../docs/dev/developing.md#share-a-pc-the-job-queue)); a
window is stricter. Between the first and last sample nothing else runs, and the count is only as good as its
continuity.

The paths this page cites are machine-local, so a fresh clone has neither: `prrefresh-logs/` is git-ignored and lives in
the checkout the run happened in, and `~/.local/share/longshot-dev/` is that PC's own state directory.

## 1. Take the window

- **One owner, one purpose, one ticket.** No second suite, no build, no game start, no `dev.py pack` beside it - not
  even a short one.
- **Check the box before claiming it**: `python -I scripts/dev.py queue status` (playing, running, waiting), then
  `~/.local/share/longshot-dev/ablock.sh status` for the timing lock. A held `ab.lock` belongs to `abrun`'s job; never
  release a live holder, and sweep only a lock whose `pid=` has no `/proc/<pid>`
  (`~/.local/share/longshot-dev/goal/lanes.md` lines 348-349).
- **`ppid == 1` does not mean orphan on a box where the harness is a subreaper.** `opencode serve` adopts MCP children
  when a session ends, so every one shows the same parent; only `cwd` separates one session's generation from another's,
  and "one process per working directory" means one per session, not one per reload.
- **Ask before taking the box** when someone plays on it or another agent's run is in flight; the
  [measure skill](../measure/SKILL.md) asks the same before every `dev.py ab`.
- **A game measurement goes through the queue in `timing` mode**; a soak that is not a game run still names its
  systemd scope so a sampler can watch it (`systemd-run --user --scope --unit=<name>`).
- **Never on a RAM file system.** Samples, logs and captures go on a disk.

## 2. Write the window down before the first sample

- **The shape**: N continuous samples, one every S seconds, from `<start>` to `<end>`; a missed sample is not
  interpolated.
- **The reset rule**: what invalidates the window and restarts the count from zero - a missed sample, the sampler
  dying, `MemAvailable` under the floor, a foreign process, an abort condition, the thing under test restarting. The
  count restarts whole; a gap patched over afterwards is not a window.
- **The abort conditions, listed first**, each with the file or command that shows it: the memory floor, the PSI
  ceiling, an OOM, a queue job starting, the scope exiting, the deadline.
- **What the window is for**, in one line: a memory gate, a stability claim, a peak for headroom.

## 3. The gate comes from the window

- **Peak measured inside this window, plus headroom, is the gate.** The suite floor of 9,000 MiB is the worked
  example: the highest observed `--jobs 5` peak that round was 8.43 GiB, and 9,000 - 8,632 = 368 MiB of margin
  (`prrefresh-logs/run-suite-queue.sh:44-54`). Say which sample set and which peak (all-in or anon) the number came
  from.
- **Never from a cap or a spec sheet.** `memory.max`, VRAM, a vendor's recommended RAM and a previous head's peak are
  not measurements of this box now. A cap only bounds what the window could have shown.
- **State the gate with its evidence**: `floor 9,000 MiB = 8.43 GiB peak (prrefresh-logs/LANE-STATUS.txt peak_GiB) +
  368 MiB`, and the date it was derived.

## 4. Say the window held, or mark it

- **Held**: `window <name> held: <N>/<N> samples, <start>-<end>, peak <X>, gate <Y>, no foreign load (sample file
  prrefresh-logs/<name>-pressure.log)`.
- **Contaminated**: name what touched the box, when, and which samples are excluded; keep the file, cite the excluded
  numbers as excluded, and do not turn the window into a verdict.
- **Void**: an abort that fired, a sampler that attached late, or a window that started below its floor is void, not
  "close enough". The run is repeated, and the reason is written down with it.

## 5. The case this encodes

`suite-2141-12ed3a32` was adopted in flight: its scope was already active when the agent arrived, no sampler existed,
and `sampler4.sh` attached at 22:21:52 - after a start whose `MemAvailable` was 7,588,372 kB against a 9,962,752 kB
floor (`prrefresh-logs/LANE-STATUS.txt:3`). Its counts are recorded as observed and carry no verdict. The next ticket,
`suite-2257-448c312f`, then lost two attempts to FOREIGN LOAD at 22:25:49 and 22:26:50, pids 192035 and 196629
(`prrefresh-logs/suite-2257-448c312f-pressure.log:3`, `:6`); only its third attempt, started clean at 22:27:21,
counted. Averaging those two attempts in would have reported a number no clean run produced.
