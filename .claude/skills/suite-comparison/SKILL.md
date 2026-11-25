---
name: suite-comparison
description: Compare game-free suites by failing-id set, never by pass/fail counts, keep "gate-clean" separate from "comparable", and treat baseline drift as a condition on the box rather than a fault in the head. Use when a PR's suite is compared with a baseline, when the counts differ by one, when the baseline has moved, or when deciding whether a suite box can be ticked.
---

# Compare id sets, not counts

The rule is written and frozen:
`/home/daze/.local/share/longshot-dev/goal/resume-2026-11-23/SUITE-COMPARISON-RULE.md`. Read it before the first tick;
this page is the shape of the comparison and the failures it exists to stop, not a second rule.

The paths this page cites are machine-local, so a fresh clone has neither: `prrefresh-logs/` is git-ignored and lives in
the checkout the run happened in, and `~/.local/share/longshot-dev/` is that PC's own state directory.

## 1. The unit is the failing-id set

- **Failing set**: every id whose status is not `pass`; `TIMEOUT` is a failure. Compare exact strings, no
  normalisation, no prefix matching, no case folding (`SUITE-COMPARISON-RULE.md` §1).
- **Skip set**: every id and its `(<reason>)` from the final table, compared id by id; counts are checked after
  declared additions (§2.2).
- **Never the passed count.** Equal counts hide a swap: one check fixed, another broken, the same `942/19/18` both
  times. Same id with a different status is a difference too.
- **Read the log's own blocks**, not the exit code: `exit 1` is the same for a failing suite and a guarded stop (§5).

## 2. Gate-clean is not comparable

A run can pass the gate - started above the floor, sampler attached, no foreign load - and still be useless as a
comparison. Name the reason instead of comparing:

- **Different base**: the head moved, or the baseline is another commit. `git rev-parse HEAD` must equal `<ticket>.head`
  and the baseline's full sha.
- **Different exclusions**: another skip set, `--no-skip`, a changed `RUN_ALL_SKIP`, a check the diff adds without its
  declaration.
- **Different environment**: another `--jobs`, `--strict` off, other header env, another header check count, a
  truncated log, JUnit totals that do not reconcile.
- **Any of these voids the comparison** (§5): re-run both sides at one invocation; never adjust the numbers.

## 3. Baseline drift is a box condition

When a failure appears on every head and in no earlier run, it is a property of the box or the environment until
proven otherwise - not a regression in the head. `tests/test_crash_record.py` is the worked case: five runs pass it,
the last finishing 21:58:14; every run starting at or after 22:18:08 fails it at a flat 10.5 s, and that onset
coincides with the first run started 2,318 MiB under the memory floor. Say `box condition, onset <time>, cause
untested`, hold the tick, and never publish it as a head's failure or as a fix on `main`
(`~/.local/share/longshot-dev/goal/resume-2026-11-23/SUITE-EXCEPTIONS.md` §3).

## 4. Write the verdict

- **Pass**, **fail on a new id**, **comparability failure** or **recorded fix**, in §6's wording verbatim, with the
  head's full 40-character sha.
- **Each id gets its line.** A vanished baseline id is a recorded fix only with its quoted baseline text and the head's
  evidence beside it; silence about it is a hole, not a pass.
- **Stop and ask** when the rule does not decide the case: the comparison is void, not argued.

## 5. The case this encodes

`suite-2141-12ed3a32` reported `941 passed, 20 failed, 18 skipped in 405 s (linux, 5 at once)`
(`prrefresh-logs/suite-2141-12ed3a32.log:2742`) against the baseline's `942/19/18`. The counts differ by one, and that
one is not a count: the comparison found `ids_same=19` and `ids_new=tests/test_crash_record.py`
(`prrefresh-logs/suite-2141-12ed3a32.compare.txt:9-10`). The run has no exit code either: the file
`prrefresh-logs/suite-2141-12ed3a32.exit` contains `unknown`, and `...compare.txt:18` records `suite_rc=unknown`,
because it was adopted mid-flight rather than started by the lane. Its counts are recorded as observed, and it carries
no tick (`SUITE-EXCEPTIONS.md` §1).
