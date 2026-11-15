# Review checklist

What a reviewer of a Longshot pull request reads and runs, on top of the shared procedure
(Tooling's [review skill](https://git.magicbean.dev/MagicBeanDev/Tooling/src/branch/main/skills/review/SKILL.md),
`/magicbean:review`): picking, safety, the verdict, one review shown to the person first, the cold review of a branch.

## Read

- **The project's rules** ([CONTRIBUTING.md](../CONTRIBUTING.md#code-and-data-conventions)): `third_party/` untouched;
  `*_spv.h` regenerated, not edited; `MKWVK_API_VERSION` bumped when `MkwVkHost` or `MkwVkRenderer` changed; a switch
  documented and shipped at its recommended value; Python on the standard library with `-I`; nothing from the game or
  the dump; GPL-compatible sources.
- **The replay's rules** ([docs/design.md](design.md#4-the-lessons-from-mkw-as-rules-here)): nothing the replay reads
  comes from live guest memory, waits are honoured per queue, registrations stay in submission order.
- **Costs players pay without seeing them:** any change to the shader translator's files (`nx2/translator_files.py`
  names them; a comment counts) has every player translate every program again; a change to saves,
  `longshot_options.ini` or the caches must say so under Compatibility.
- **Correctness:** a new switch, unset, behaves exactly as `main` (follow both paths); error paths clean up; threads,
  locks and their order; a GPU resource's lifetime against the work still in flight; overflow and truncation; Windows
  and Linux; NVIDIA, AMD and Intel paths. Nothing may break a higher hardware tier to help a lower one
  ([docs/workflow.md](workflow.md#hardware-tiers-stability-across-machines)).
- **The test:** it checks the behaviour, not the text of the fix; it would fail on `main`; it would fail if the fix's
  key line were undone. Say what it doesn't model (timing, the GPU, a driver).
- **The evidence:** numbers from the commits the pull request has, the same scene and settings on both sides, at least
  two interleaved runs each, the log lines pasted ([CONTRIBUTING.md](../CONTRIBUTING.md#measurements)). A GPU-time
  saving in a frame held by something else moves no fps.

## Run

- The description: `python -I scripts/check_pr_description.py --pr <n>`, from a checkout of current `main`.
- The tests the change adds or touches, at the head and at the merge base (with the test file from the head): passes
  at the head, fails at the base. C++ ones with both compilers (`CXX=g++ ...`, then `CXX=clang++ ...`, after checking
  `clang++ --version`: the runner silently takes another compiler when `CXX` names a missing one); a skip is not a
  pass.
- The changed source files built or compiled whole (the tests compile cuts), and `python -I -B tests/run_all.py` when
  the PC has room for it.
- Say in the review what you ran, and what you didn't.
