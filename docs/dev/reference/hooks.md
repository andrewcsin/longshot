# Hook sites

Longshot changes the game's code at **hook sites**, and the mods do through the Modding API: places in the game's
functions, listed as data (what each site is, once, and where it is, per game build), that the lift finds by their
instructions and hooks while it writes the C. They replaced the exact-text patches over the lifted C in
`nx2/oot_patches.py` and the C that widescreen, the field of view, the shadows and the camera jitter wrote after
instructions by address, one feature at a time (the Modding API plan's M2; the spec's sections 4 and 8): a text patch
whose line the lift no longer wrote was silently left out, where a site that does not resolve stops the build, naming
it. What is still done another way, and why, is [below](#what-is-still-done-another-way-and-why).

| What | Where |
|---|---|
| The sites' definitions: what each is, its form and its callback's arguments, the same in every build | `host/game/sites.toml` |
| Where each is, one file per supported game build | `host/game/sites/<build id>/locations.toml` |
| The reader, the resolver and the emitter | `nx2/hooks.py`, called by `nx2/lift.py` in the standalone lift |
| Each site's flag byte and callback slot, its chain: handlers and subscribers | `host/game/sites.def` (the list), `host/game/sites.c`, `host/game/sites.h` |
| The checks | `tests/test_hooks.py`, `tests/test_hooks_emit.py`, `tests/test_hook_anchors.py`, `tests/test_site_chain.py`, `tests/test_site_subscribers.py`, and each converted feature's own (`tests/test_text_speed.py`) |
| The first named hooks for mods: the items' (`items.pouchAdd`, `items.pouchAdded`, `save.load`) | `host/game/items.c`; how they were found and what they cover: [items.md](items.md) |
| The damage rules' (`rules.lifeHit`: an inline rule over a table) and the actors' (`actors.update`; `actors.write`, an inline rule over the mods' writes) | `host/game/rules.c`, `host/game/actors.c`; how they were found: [actors.md](actors.md) |
| The rewards' (`rewards.drop`, `rewards.dropOther`: inline rules over a table) | `host/game/rewards.c`; how they were found: [items.md](items.md#what-a-placement-gives) |
| The lit bombs' (`actors.lights`) and the actor-life rules' (`rules.lifeInitMax`, `rules.lifeInit`): inline rules over a table | `host/game/actors.c`, `host/game/rules.c`; [actors.md](actors.md#bombs) |
| Skip title screen's (`menu.buttonWait`, `menu.buttonWaitNoDecideAnim`: the enter of the sequence nodes that wait for a screen's button, which tell the screen's name; the title's, the file list's and the check's get A, on every user of the skip: the row, `dev.py ab`, the game's test mode) | `host/oot_autoload.c`, `host/oot_sites.c`; how they were found: the table's comment |

The build id is main's 40-digit build id in lower case, as `nx2/lift.py` reads it from the image (the supported dump's is
`e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348`, `e0f3ccfa` for short). A build with no locations file gets no hooks, as an
unsupported build gets none of the text patches. A new game build needs only its own `locations.toml`: the definitions,
the host's callbacks and their contract stay as they are.

## The format

A site is written twice, in two files. Its **definition**, in `host/game/sites.toml`, says what the site is and what its
callback may expect. That is the same in every game build. Its **location**, in `host/game/sites/<build id>/locations.toml`,
says only where the site is in that build:

```toml
# host/game/sites.toml
format = 2

[[site]]
name = "text.letterStep"
doc = "A text pane's letter animation is about to step: its letter count loaded, the letters' time in s0"
at = "after"
shape = "data"
thread = "worker"
args = ["x19:ptr:anim", "w9:u32:letters", "s0:f32:time"]
```

```toml
# host/game/sites/e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348/locations.toml
format = 2
build = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"   # (the folder's name)

[[site]]
name = "text.letterStep"
function = "f_80b1e140"
offset = 0x74                      # (ldrh w9, [x19, #0x6e]; then cbz w9 to the return)
signature_offset = 0x74
signature = "7940de69 34000009/ff00001f 37200008/fff8001f"   # (ldrh w9, [x19, #0x6e]; cbz w9, *; tbnz w8, #4, *)
```

That is the supported build's first site: the Insert menu's Text speed and Text size (`host/oot_text_step.c`). The order of
the definitions is the order of several hooks at one instruction. The locations may come in any order, but are kept in
the same one.

| Key | In | What | |
|---|---|---|---|
| `name` | both | dot-separated words, each a lower-case letter then letters and digits; its C identifier is the name with `_` for `.` (`text_letterStep`) | required, unique |
| `doc` | definition | one line: what has happened, or is about to, when the site is reached | required |
| `kind` | definition | `code` (found in the code), or `vslot` (below) | `code` |
| `at` | definition | the form: `entry`, `return`, `after`, `before`, `replace`, `branch`, `allow` or `jump` ([below](#forms)); a vslot site's `entry` or `return` | `entry` |
| `can_return` | definition | `entry` only: the callback's non-zero answer returns from the function at once | `false` |
| `rule` | definition | an inline data rule's template ([below](#inline-data-rules)) in place of a callback; `shape = "data"` | |
| `value` | definition | a rule's host value, by name (`host/game/sites.def`'s `HOS_VALUE` lines; a `HOS_TABLE` line for a rule over a table) | |
| `shape` | definition | `event` (tells), `filter` (may change the outcome; a serial site only) or `data` (a rule applied in C) | required |
| `thread` | definition | `serial` or `worker`: where the site is reached. A filter needs `serial`; say `worker` when not sure | required |
| `args` | definition; a location may repeat them | `<register>:<type>[:<name>]` for each register the site's subscribers read: `x` registers hold `ptr`, `u64`, `i64`; `w` ones `u32`, `i32`, `u16`, `i16`, `u8`, `i8`, `bool`; `s` ones `f32`; `d` ones `f64`. A build whose code holds them in other registers gives them in its location, each the same type and name, in the same order | `[]` |
| `returns` | definition | `void`, or a type: what a filter at an entry may return in x0 or s0 | `void` |
| `module` | definition | `main`, the game's code (the SDK's functions are hooked by symbol: `nx2/entry_hooks.py`) | `main` |
| `require` | definition | `false`: a build's locations may leave the site out (it is then not placed in that build). Every other site must be located in every supported build | `true` |
| `function` | location | the function's name in this build, `f_` and its address | required |
| `signature` | location | the instruction words that find the function and the site (below) | one of these three |
| `in` | location | another site's name: this site is in the function that site is found in ([anchors](#anchors)) | |
| `fingerprint` | location | what the function does, to find it by ([fingerprints](#fingerprints)); beside a `signature`, a check that both find the same function | |
| `signature_offset` | location | bytes from the function's entry to the signature's first word, a multiple of 4 | 0 |
| `offset` | location | bytes from the function's entry to the instruction of the site, a multiple of 4; the forms inside a function only | `offset` or `point` |
| `point` | location | the instruction of the site by what is there, in place of `offset` ([anchors](#anchors)) | |
| `to` | location | `jump` only: bytes from the function's entry to the instruction the jump goes to, in the same function | |
| `guards` | location | code elsewhere in the function the callback relies on: `[{ offset = <bytes from the entry>, signature = "<words>" }, ...]`, each checked where the site's function is found; one that differs stops the build as a signature not found does | `[]` |

The reader joins each definition with its location and checks the whole before anything is placed. It stops the lift on
the first fault, naming the files, the site and the rule: a location of a site with no definition, a required site the
build does not locate, a definition's key in a location (or a location's in the definitions), and other arguments than
the definition's. Unknown keys are faults, so a misspelt key is not silently left out. (`hooks.parse_table` reads a table
with both in one file, `format = 1`, as the checks write them.)

### Signatures

A signature is a few of the function's instruction words, as the CPU reads them (little-endian 32-bit), written as 8 hex
digits each:

- `7940de69`: this exact word;
- `9100?3fd`: `?` masks a nibble;
- `34000009/ff00001f`: a value and a mask, for the fields that are not nibbles: the bits set in the mask must match. A
  branch's target (`cbz`'s imm19: `ff00001f`; `tbz`'s imm14: `fff8001f`; `b`/`bl`'s imm26: `fc000000`) and an `adrp`'s page
  move when the game is rebuilt, so they are masked; the opcode, registers and a load's offset into a structure are what
  identify the place, and stay.

At least one word must be whole (the search starts from it), at most 16. Use as few as find the site exactly once, and put
them where the hook depends on the code: the text speed signature covers the load of the letter count from the control in
x19 and the test of that count, which the callback relies on.

### Anchors

A signature is the simplest way to find a site, but its words must say both which function it is and which instruction.
When the instruction has nothing unique near it, for example a call the function makes twice, a signature borrows other
words of the function and needs guards. An anchor says instead what the instruction **is**, and it is looked for only in
the function's own instructions as the lift found them, so it needs to be unique only there. Mixin's `@At` and
ReVanced's instruction filters do the same for Java bytecode.

```toml
[[site]]
name = "jump.takeoffVelocity"
function = "f_804f5030"
in = "physics.driveTargetOther"   # (the function that site is found in)
point = { from = "physics.driveTargetOther", vcall = 0x190, ordinal = 1 }
```

That is the set-velocity call through the world's vtable slot `0x190`, the second after `physics.driveTargetOther`'s
point. (The first of the two hands Havok a zero velocity. The same pair comes earlier in the function too, after
`physics.driveTarget`.)

`point` is one of:

| Key | The match |
|---|---|
| `words = "<words>"`, `at = <n>` | the words in a row, as a signature's ([above](#signatures)); the point is word `at` of them (0) |
| `call = "<name>"` | a `bl` whose callee, followed past PLT stubs as the lift calls it, is the function another site is found in (that site's name), the function `f_<address>`, or the exported symbol of that name (an SDK function, the same in every build) |
| `vcall = <slot>` | a `blr xN` whose register was loaded `ldr xN, [xM, #<slot>]` in the four instructions before it (its nearest load of xN): a virtual call, by its method's slot in the vtable |
| `string = "<text>"` | the `add` of an `adrp` + `add` pair (the `add` within the four instructions after the `adrp`) that makes the address of that string, NUL-terminated, in the module's image |

and may add:

| Key | What |
|---|---|
| `from`, `to` | the slice: only matches after `from` and before `to`. Each is another site's name (its point, which must be in the same function) or an anchor of its own (with no `from` or `to`), found in the whole function |
| `ordinal` | the match to take, from 0, in address order inside the slice. Without it, there must be exactly one |
| `shift` | whole instructions from the match to the point, after it (negative: before it): `shift = 1` is the instruction after a call |

An anchor found other than once stops the lift with the places it found (`found 4 times in f_... (+0x4, +0xc, ...)`), or
the matches it had without its slice, and `ordinal` past the end names how many there are. A site that waits on another
(`in`, a `call`, `from` or `to` naming a site) is found after it, and a cycle is a fault. A site that names one that does
not resolve is reported with it.

`in` with an `offset`, and no `point`, needs only the other site's signature: it is found with the code alone, as a
signature is. An anchor needs the lift's functions, so it is found after discovery (`hooks.locate`), where the lift has
every function's instructions. `python -I nx2/hooks.py check` finds it the same way from an earlier lift's image files.

### Fingerprints

A function can also be found by what it does, which a game rebuilt with other register allocation keeps when its masked
words change. A `fingerprint` lists tests, and the one function of the lift that passes all of them is the site's:

```toml
fingerprint = { calls = ["save.request", "_ZN2nn2os11SleepThreadENS_8TimeSpanE"], strings = ["Title_00"], size = [200, 400] }
```

| Key | The function |
|---|---|
| `calls` | calls each of these: a site's function, a function `f_<address>`, or an exported symbol, as `point.call` |
| `strings` | makes the address of each of these strings, as `point.string` |
| `words` | holds these words in a row, as a signature's |
| `size` | has `[low, high]` instructions, as the lift found them |
| `blocks` | has `[low, high]` blocks (its entry and each branch target inside it) |

At least one of `calls`, `strings` or `words` is given: those are searched in the whole module, the one with the fewest
places first, and the functions those places are in are tested against the rest. More than 256 places for that one is a
fault (too general). More than one function passing stops the lift, naming them; none stops it with the nearest misses:
each function that failed, and the tests it failed. Beside a `signature`, a fingerprint is a check: both must find the
same function. No site of the supported build's needs one yet. A fingerprint is for the first second build, where it
tells the functions apart that a signature would have to find again.

### What a table may hold

The project's rule is that no game file, and nothing made from one, leaves your PC. A table holds function names and offsets,
and a handful of instruction words per site, most of them with their operands masked, which say which instruction is
there (`ldrh w9, [x19, #0x6e]`), as the lifted C text the text patches matched and the words the by-address modules
checked used to. These words are not enough to run, rebuild or recover any of the game; they are what a patch has to
name to say where it goes. Never copy more of a function into a table than the signature needs, nor data, text, assets or
any other bytes from your dump. A `string` anchor or fingerprint names a short string of the game's, such as a screen's
name: use one only where nothing else finds the site, and never more than the name.

### Forms

| `at` | Where the hook runs | Emitted by | The function keeps |
|---|---|---|---|
| `entry` | first, before anything of the function; with `can_return`, `if (on && fn(c)) return;` | `Lifter.site_entry`, `hooks.install()`'s wrapper of the emit | its locals: the hook runs before they are loaded |
| `return` | after the function returns, by any way out (each `ret`, a tail call, an indirect jump): the function is lifted as `f_1<address>` under a wrapper `f_<address>` that calls it, then the hook | `Lifter.site_return`, the same wrapper | its locals |
| `after` | after the plain instruction at `offset` | the kit's `Lifter.after` | its registers in the context |
| `before` | before the instruction at `offset`, of any kind, after its label: on every way into it | `Lifter.site_before`, `# (hooks)` lines of `nx2/fastfp.py`'s copy of the kit's emit | its registers in the context |
| `replace` | in place of the plain instruction at `offset` while the site is on, the instruction itself while it is off: `if (on) fn(c); else { <the instruction> }`. A call (`bl`, `blr`) too: the hook sets x30 to the call's return address first, and the callback makes the call itself when it wants it (below) | `Lifter.site_replace`, the same lines | its registers in the context |
| `branch` | before the conditional branch at `offset`: a non-zero answer takes the branch, else its own test runs | `Lifter.site_branch`, the same lines | its registers in the context |
| `allow` | the conditional branch at `offset` taken only when its own test holds and the callback, asked only then, answers non-zero; while the site is off, the branch as the game has it: `if (<its test> && (!on \|\| fn(c))) <its goto>` | `Lifter.site_allow`, the same lines | its registers in the context |
| `jump` | before the instruction at `offset` (as `before`), a non-zero answer jumps to the instruction at `to`, which is made a label | `Lifter.site_jump`, the same lines | its registers in the context, and every flag store (below) |

The callback is `int fn(Ctx *A64_NOESC c)` for every form; only `can_return`, `branch`, `allow` and `jump` read the answer.
A text patch's usual shapes map onto these: a call first in a function is `entry`, `if (host(c)) return;` first is `entry`
with `can_return`, C at each `return;` is `return`, a branch's condition widened (`if (host || cond) goto`) is `branch`,
narrowed (`if (cond && host) goto`) is `allow`, `if (host) goto elsewhere;` is `jump`, a constant or an instruction's result
swapped is `replace` (or `after`, overwriting the result), C on the fall-through of a branch or after a call is `before` the
next instruction when nothing else jumps there (check the lifted C: no label on it), and a call wrapped by the host
(`host(c, the callee)` in its place) is `replace` on the call.

A replaced call: the callback is the call's wrapper ([several handlers](#several-handlers-on-one-site) wrap it in turn). It finds the callee as the guest would: for a `bl`,
`a64_lookup(hos_site_callee)`, the function the lift calls there (past any PLT stub), which the hook stores on the thread
before the callback (`host/game/sites.h`), so the callback names no address of this build's; for a `blr`,
`a64_icall(c, c->x[<n>])`. It calls it with the context; x30 is already the return address. It may also not call it (the call
held), or call it and then change what it returned. A `bl` to a function the lift does not call plainly (no entry, or a
setjmp owner, whose call takes a host setjmp) cannot be replaced: the lift stops.

A callback that names an address of the game's, a global's slot (the time object's at `0x84c9e890`, the cloth's clock at
`0x84d61fc8`) or a function, belongs to the one build whose table names its site: `host/oot_sites.c` keeps those in one block,
named, for build e0f3ccfa. A second build's table brings its own values for them before it can reuse the callbacks. What a
callback reads elsewhere in the function (a register a loop's head loaded, a stack slot written at the entry) the site
checks with `guards`, so code that moved them does not resolve.

A jump's edge is not in the lift's flow analysis (which drops flag stores nothing reads), so a function with a `jump` site
keeps every flag store (`Lifter.site_keep_flags`): the target may read flags set before the site. Its target gets a label in
every function the code is lifted in (each must have it, or the lift stops). A `jump` is the only site before its
instruction; several `before` sites at one instruction run in the table's order, and at a branch a `before` site runs ahead of
its `branch` or `allow`. One `branch` or `allow` per branch. A `jump` back (to an offset at or before its own) is reported as a
loop; a `before` site after a call on an instruction other paths reach (a label) is reported with a warning.

### Several handlers on one site

Everything that runs at a site is one chain (`host/game/sites.c`), published whole. Innermost is the site's **core**: its
own callback, the engine's (`HOS_SITE_ENGINE`) or one set at run time with `hos_site_set`, and the subscribers the
services and the native mods add with `hos_site_subscribe`, in their order with one answerer
([below](#several-subscribers-a-site)). More handlers chain around the core with `hos_site_add(name, fn, priority)`
(`host/game/sites.h`), as MixinExtras' wrap handlers do where a replacement would shut every other out:

- they run lowest `priority` first, the earlier added first among equal priorities, and the core last, innermost;
- each runs the rest with `hos_site_next(c)`, which returns their answer, and returns the site's answer itself. A wrap
  of a call (a `replace` site on a `bl`, whose own callback makes the call) or of a return value does its work before
  and after `hos_site_next`, and a condition (`allow`) is `return ok(c) && hos_site_next(c);`. A handler that does not
  call `hos_site_next` stops the chain there;
- `hos_site_remove(handle)` takes one off (`hos_site_add` returns the handle, or 0 for no such site, one past
  `HOS_SITE_HANDLERS`, 8, or a vslot site whose slot cannot be taken). With none left, and the owner alone in the core,
  the site's own callback is in its slot itself again;
- `hos_site_next` from the last handler runs the core and answers the core's answer (its answerer's); in the core, and
  outside any handler, it answers 0. A handle is one count for handlers and subscribers, and each is removed only by its
  own call (`hos_site_remove`, `hos_site_unsubscribe`).

While no handler is added and the core is the owner alone, nothing changes: the hook calls the site's own callback, and a
dormant site costs its flag's load and a predicted branch. Otherwise the hook calls the site's dispatcher
(`host/game/sites.c` `dispatch`), one more call, and each `hos_site_next` another. A chain is published whole, so a hook
that loaded the old one runs the old one; the dispatcher counts itself into the site's readers for the whole chain, and a
replaced chain is freed once that count is seen at 0 (the argument of [the tables](#when-a-replaced-table-is-freed)). A
hook reached inside a handler's call runs its own site's chain, and the first chain goes on after it. Only the host
changes: the lifted C is the same with or without handlers. `tests/test_site_chain.py` checks the handlers,
`tests/test_site_subscribers.py` the core and the two together.

### Who may change the outcome

A site reached on a `worker` thread (the job threads: most of the game's code) runs while other threads run the game,
with no frame phase around it to hand anything over. There, a site that changes the game's outcome, where it goes
(`branch`, `allow`, `jump`, and `entry` with `can_return`) or what an instruction or a call does (`replace`: the callback
does the work in its place), is one of two things:

- **an engine feature's**: a `HOS_SITE_ENGINE` line in `host/game/sites.def`, its callback Longshot's own C, on from the
  start (Disable camera centering's `jump`, a moving floor's carry's `allow`, the zstd decodes' `can_return`, the heap
  retries' replaced calls); or
- **an inline data rule** (below): the compiler's own C over a host value, no callback at all.

Never a callback a mod's service sets (a `HOS_SITE` line, off until `hos_site_set()`). A script mod reaches such a place
only through a data rule (its rules become a table the inline C reads, as `rules.lifeHit` reads the damage rules) or
through a `filter` on the `serial` thread, where its answer can be asked for in order; a worker site gives a mod's
service events to record and hand over at the next acquire phase (the items', the actors'). The reader checks it
(`nx2/hooks.py` `check_site`, with the engine's site names from `host/game/sites.def` when `load()` reads a build's
table): a mod-callback site with one of those forms on a worker thread stops the lift, naming the site. The other forms
(`entry` without `can_return`, `return`, `after`, `before`) run beside the game's code rather than in its place, and are
not checked here; on the `serial` thread any form may be any site's. (The decision of 2026-11-19, for the Modding API spec's 8.2.)

### Inline data rules

A data rule on a hot path should cost what the text patch did, not a call. A site with `rule` is inlined: the compiler's
own C for that template, reading a host value, with no flag and no callback (no `HOS_SITE` line; a `HOS_VALUE` line of the
template's type instead). Off is a value of 0: one load and a predicted branch.

| `rule` | Its `args` | Value | What it does |
|---|---|---|---|
| `mul_f32` | `sN:f32:out`, `sM:f32:in` | `uint32_t`, a float's bits | `out = in * value` when the value is not 0 (after a divide: the divide still runs, its flags as before) |
| `scale_f32` | `sN:f32:out` | `uint32_t`, a float's bits | `out *= value` unless the value is 0 or 1.0 |
| `note_u64` | `xN:...:what` | `uint64_t` | `value = what`: the game tells the host something with a store, no call |
| `life_rules_hit` | `xN:ptr:target`, `xN:ptr:life`, `wN:u32:old`, `wN:u32:next`, `wN:u32:hit` | a table (`HOS_TABLE`) | for a write that lowers the life (`next < old`, tested first) while a table is published, `next = hos_rules_life(c, table, target, life, old, next, hit)`: the mods' damage rules at an actor's life write ([actors.md](actors.md)) |
| `actor_writes` | `xN:ptr:actor` | a table | while a table is published, `hos_actor_writes(c, table, actor)`: the mods' writes to an actor, made at the entry of its own update ([actors.md](actors.md#writes-to-actors)) |
| `reward_rules_drop` | `xN:ptr:drop`, `xN:ptr:info` | a table | while a table is published, `hos_rewards_drop(c, table, drop, info)`: the mods' rewards, where a placement's drop was just read ([items.md](items.md#what-a-placement-gives)) |
| `actor_lights` | `xN:ptr:slot`, `wN:u32:state` | a table | while a table is published, `state = hos_actor_lights(c, table, slot, state)`: a query's answer, 2 (lit) for an actor a mod lit ([actors.md](actors.md#bombs)) |
| `spawn_rules_max`, `spawn_rules_life` | `xN:ptr:target`, `xN:ptr:cell`, `wN:u32:value` | a table | while a table is published, `value = hos_rules_spawn_max(...)` / `hos_rules_spawn_life(...)`: the mods' actor-life rules at a life component's set-up ([actors.md](actors.md#an-actors-life-at-spawn)) |
| `actor_binds` | `xN:ptr:actor` | a table | while a table is published, `hos_actor_binds(c, table, actor)`: the mods' asked clears and binds of an actor's model bind, made at the entry of its own update ([actors.md](actors.md#attaching)) |
| `query_answer` | `xN:ptr:node`, `wN:u32:answer` | a table | while a table is published, `answer = hos_query_answer(c, table, node, answer)`: a behaviour-tree query's answer, the mods' for an actor a mod answered for (the generalised `actor_lights`; one table a query) ([actors.md](actors.md#answers)) |

A table names a template and its registers, never C: a mod's rule (later) is the same data. Templates are added to
`RULES` in `nx2/hooks.py` with their first user; one that only hands registers to the host's C (`actor_writes`,
`reward_rules_drop`) is `TABLE_CALL` filled in, and one whose host function answers a register's new value
(`actor_lights`, `spawn_rules_*`) is `TABLE_ANSWER`: one relaxed load of the pointer while off, the reader count around
the call while on.

How the host fills a rule, with no lock on the game's side (`host/game/sites.h`):

- a **value** is one word (`HOS_VALUE(<ident>, "<name>", <type>, <symbol>)`, the symbol the feature already owns): the host
  stores it with one atomic store (`hos_value_set`, or the feature's own store), the hook reads it with one load and sees a
  whole value, old or new;
- a **table** (`HOS_TABLE(<ident>, "<name>", <symbol>)`, for rules over many keys: rewards, damage by source) is built
  whole by the host or a mod, never written again, and published with one atomic exchange of the pointer
  (`hos_table_publish`); a hook that loaded the old pointer finishes with the old table, so the old one is retired and
  freed only once no hook can still hold it (below). The first template that reads one is `life_rules_hit` (the mods'
  damage rules): it tests that the write lowers the life (most of the writes it sits at do not), then the pointer with a
  relaxed load, so with no table published it costs those and a branch, and only then enters and leaves the table as
  below (written out in the template, as
  `hos_table_enter` and `hos_table_leave` do it: a lifted file includes only `a64.h`). On, the template calls the
  host's C (`hos_rules_life`), never script: a table rule that needs more than a few instructions does its work in a
  host function, called only while a table is there.

#### When a replaced table is freed

There is no point in the game's frame where no game thread can be inside a hook, so a table is not freed at one. The
frame phase `GAME_PHASE_ACQUIRE` (`host/game/phases.h`) is the main thread's alone: the game's background threads (actor
create/delete, loading, placement) run through it, and that the job workers have joined there is not proven.
A hook on any of those threads may be between its load of the pointer and its last read of the table at that moment.

Each table counts its readers instead (`hos_table_readers_<ident>`, beside the table's symbol). A rule that reads a table
does, in its inlined C:

```c
const T *t = (const T *)hos_table_enter(&hos_table_readers_<ident>, &<symbol>);   /* count + 1, then the pointer */
/* ... read t; NULL: the rule is off ... */
hos_table_leave(&hos_table_readers_<ident>);                                     /* count - 1 */
```

`hos_table_publish` exchanges the pointer and retires the old table with its table's counter; `hos_tables_reclaim` frees
each retired table whose counter it sees at 0, and keeps the others for its next call. Why that is safe: the enter's add
and load, the publisher's exchange and the reclaim's load of the counter are all sequentially consistent, and the
publisher's exchange comes before the reclaim (the same thread, or ordered by the retirement's lock). When the reclaim
reads 0, either it came before a reader's add in that order, so the exchange did too and the reader's load gets the new
table, or it read the 0 that reader's leave (a release) wrote, after the reader's last read of the old one. A reader can
never be left holding a freed table, and no reader waits for anything.

When it runs: `hos_table_publish` calls it, and the first table ever retired adds it to the acquire phase at order 20 (the
engine's range, 0 to 99), so a retired table goes within a frame of its last reader leaving. With no table replaced,
nothing is added to the phase (parity gate 5). Past 256 tables waiting for their readers, a further old table stays
allocated: a leak, never a free too early.

The cost is on the readers: two atomic adds on a counter all of the table's readers share. A template that reads a table
on a path many threads run at once is measured before it lands, and moves to a per-thread scheme if the shared counter
shows.

### `vslot` sites

A virtual method's slot in a vtable, hooked by a host thunk in the slot (the plan's S3): virtual calls through that
class's vtable reach the site, a direct call of the method or a call through another class's vtable does not. Its
definition says it is one; its address is its location, data per build, not a signature:

```toml
# host/game/sites.toml
[[site]]
name = "actor.update"
kind = "vslot"
doc = "..."
at = "entry"            # (entry: the callback, then the method; return: the method, then the callback)
shape = "event"         # (events and data rules only: the hook runs on the caller's thread)
thread = "worker"
args = ["x0:ptr:actor"]
```

```toml
# host/game/sites/<build id>/locations.toml
[[site]]
name = "actor.update"
vtable = 0x84a2c3b0     # (the vtable's guest address in this build: 8-aligned)
slot = 5                # (the method's index in it)
function = "f_80b1e140" # (optional: the method the slot must hold)
```

Its host line is `HOS_VSLOT(<ident>, "<name>")` in `host/game/sites.def` (a flag and a slot as `HOS_SITE`'s, and a thunk).

- **The lift checks the slot** (`nx2/hooks.py` `place_vslots`, against the image as relocated): it lies in main's data
  (read-only data or data, not code); the game's loader writes it (a relocation there), so it is a pointer and not a word
  that only looks like one; it holds a function the lift found, not one of the host's HLE functions, and the one `function`
  names when the table names one; no two sites hook one slot. Any of those failing stops the lift, naming the site, as a
  signature not found does. Nothing is emitted into any function: the slot's address and the method go into `a64_table.c`
  after the kit's function table (`hos_vslot_resolved`; with no vslot site the file is byte for byte the kit's).
- **At run time** (`host/game/sites.c`): while the site's chain has anything (a handler, its owner or a subscriber), its
  slot in guest memory holds the guest address of a host call (`host/hos_hostcall.c`) whose handler is the site's thunk.
  `a64_lookup` answers that address as a plain host function, so each virtual call site caches it as it caches a lifted
  function. The thunk calls the site's callback
  and the method (`a64_lookup` of it, the lifted function) with the caller's context, x30 as the call set it. The slot is
  written by a compare-and-swap, method for thunk and back: a slot that holds anything else (another build, a mod's write)
  is never taken, and the subscription (or the handler) is refused and named as a clash.
- **Cost**: dormant, nothing at all (the slot holds the game's method); subscribed, one call more per virtual call through
  that slot.
- **What to watch for**: code that compares a vtable's slot with a method's address (the host's own `host/game/actors.c`
  checks a component's method that way) sees the thunk while the site is on. Pick slots nothing compares.

## Several subscribers a site

A site's core, the innermost link of its chain ([above](#several-handlers-on-one-site)), is its owner (the engine's
callback, a `HOS_SITE_ENGINE` line, on from the start; or the service `hos_site_set` gives it) and any number of
subscribers more (`hos_site_subscribe`, up to `HOS_SITE_SUBS` a site, `host/game/sites.h`): the game services and the
native mods' listeners (`host/modapi/native.c`). Handlers wrap the whole core, so a wrap of a return value sees the
answerer's answer, and the subscribers are called in their order within it.

- **The order**: by an order number, lower first: the engine's own callback and the owner (`HOS_SITE_ORDER_ENGINE`, 0),
  then the services (`HOS_SITE_ORDER_SERVICE` + the service's number), then the mods by load order
  (`HOS_SITE_ORDER_MOD` + its place); equal numbers by when they subscribed.
- **One answerer**: a subscriber asks to answer (`HOS_SITE_ANSWER`); the first in the order that asks is the site's
  answerer, whose answer the site's form reads (`can_return`, `branch`, `allow`, `jump`) and which alone may write the
  site's arguments. Another that asks is outranked: it is not called, or, with `HOS_SITE_READ_IF_OUTRANKED`, called and
  told it does not answer. The clash goes to `hos_site_clash_handler`'s handler once a pair: the native mods' names both
  in the log and gives the outranked mod a note in its Mods tab row ("Only reads the site ...: ... answers there"), as
  other clashes are named. Subscribers that only listen are called in order and their answers are not looked at.
- **Who may change the outcome is kept** ([above](#who-may-change-the-outcome)): a native listener asks to answer only at a
  `serial` site whose form lets a listener write (not `replace`, whose callback does the instruction's work), and writes
  or answers only when the visit is on the main thread. On a `worker` site it listens, and nobody is outranked. Every
  named site of today's table is a `worker` site.
- **What the host knows of a site's form**: `host/game/sites_forms.h`, written by `python -I nx2/hooks.py --host-forms`
  from the definitions joined with every build's locations (each callback site's form, `serial` and `can_return`, its
  `args`; a site whose builds give its arguments in other registers stops it, as the host has one line a site), read by
  `hos_site_form`;
  `tests/test_hooks.py` checks it is current. A named site's `args` are what a native listener's `site_nargs`,
  `site_arg` and `site_set_arg` read and write.
- **Cost**: a site with its owner alone keeps the owner's callback in its slot (one indirect call, as before). With more,
  the slot holds the site's dispatcher, which counts itself into the site's readers (two atomic adds) and calls each: the
  chain's cost [above](#several-handlers-on-one-site).

## How a site is placed

At lift time, after the lift has found the game's functions:

1. **Read**: `nx2/hooks.py` reads `host/game/sites.toml` and `host/game/sites/<build id>/locations.toml` for main's build
   id, and joins them. No locations file, or no sites: nothing is placed and the lift writes exactly what it wrote
   without this step (parity gate 1).
2. **Resolve**: each signature is looked for in main's code as the lift translates it (after the ExeFS patch mods are
   written into it). It must be found **exactly once**; zero or several places stop the build, naming every such site and
   up to four places, and, for a signature found nowhere, its nearest misses: the places where all its words but one
   match, and which word differs. A site at an `offset` `in` another's function is placed with that one. A hook is never
   placed by guess.
3. **Locate**: with the lift's functions, each site found by an [anchor](#anchors) or a [fingerprint](#fingerprints),
   exactly once, or the build stops naming what it found.
4. **Check against the lift**: the function found must be one the lift found, and the one `function` names; an `after`
   point must be a plain instruction of it (a branch has no "after" inside the function: pick the instruction before it
   and test the branch's condition in the callback, as text speed does with the letter count). The host must list the
   site in `host/game/sites.def`, or the game would not link.
5. **Emit**: the hook is recorded in the table its form says ([Forms](#forms)), where the lifter's emit picks it up, never
   by matching lifted text. A site inside a function keeps that function's registers in the context (and of any other
   function the same code is lifted in), since the hook reads and writes them there. A point inside a loop is reported in
   the lift's output: the hook runs each time round and needs a measurement.

The lift prints a line per site, its function, form and point, and how it was found (`[by signature]`, `[by signature;
point: the call to f_80733620, +1 instruction]`, `[by in physics.driveTargetOther's function; point: ...]`), then a
summary: `hooks: 132 site(s), each found exactly once and placed (130 by signature, 2 by an anchor in the function)`.

The hook itself:

```c
{ extern volatile uint8_t hos_site_on_text_letterStep; extern int (*volatile hos_site_fn_text_letterStep)(Ctx *A64_NOESC);
  if (hos_site_on_text_letterStep) hos_site_fn_text_letterStep(c); }   /* (nx2/hooks.py: site text.letterStep) */
```

### Why a build stops here

| The lift says | Why | What to do |
|---|---|---|
| `<site>: not found` | this game's code differs at the site: another game version, or several ExeFS patch mods together (one alone is refused before the lift, below) | turn the code mods off; for a new game version, find the site again (below). The nearest misses say which word moved |
| `<site>: found N times` | the signature is not specific enough in this build | add a word, or unmask a field |
| `its point, ...: found N times in f_...` / `not found in f_...` / `no number N` | the anchor matches other than once in its function | an `ordinal`, a slice (`from`, `to`), or more `words` |
| `the fingerprint matches N functions` / `no function passes the fingerprint; nearest: ...` | the fingerprint's tests do not tell one function apart | another test (a call, a string), or the failed test fixed |
| `it names <site>, which does not resolve` | the site waits on another that stops | that one first |
| `its signature finds f_..., the table names f_...` | the signature (or `in`, or the fingerprint) found a unique place, but in another function | the signature is wrong for this build |
| `not located in this build, and host/game/sites.toml requires it` | the build's locations leave a required site out | locate it, or `require = false` in its definition |
| `... is a cbz, not a plain instruction` | the form needs another kind of instruction there | another form (`before`, `branch`), or the instruction before |
| `... no HOS_VALUE line of the rule's type` | the host has no value for the rule, or one of another width | add the line, of the template's type |
| `host/game/sites.def has no HOS_SITE line` | the host has no flag and slot for the site | add the line |
| `vslot site(s) do not fit the image` | the vtable or slot is not this build's, or the slot holds another method | find the vtable again for this build (`python -I nx2/hooks.py` prints what each slot holds) |
| `the other kind` | a vslot site with a `HOS_SITE` line, or a code site with a `HOS_VSLOT` line | the line of its kind |

## Adding a site, or converting a text patch

1. Find the function and the point in the lifted C (`work/sa/gen`) and the instructions there (`capstone` over
   `work/sa/image/image.bin`, or the lifted text's labels).
2. Write its definition in `host/game/sites.toml` (where its feature's other sites are: that order is the order of hooks at
   one instruction) and its location in the build's `locations.toml`. Find the function with a short signature. Find
   the point with an `offset` when the signature covers it, or with an [anchor](#anchors) when it is a call, a virtual
   call or a string and the signature would have to borrow words from elsewhere in the function. A site in a function
   another site already finds says `in` that site instead of repeating its words.
3. Check it without a lift: `python -I nx2/hooks.py --signature "7940de69 34000009/ff00001f"` (one signature's places, in
   the image an earlier lift wrote), then `python -I nx2/hooks.py check` (every site found as the lift finds it, anchors
   and fingerprints over the functions walked from that image, and a line per site saying how). This reads your image
   on your PC only. The lift itself is what decides: `check` walks each function as the lift does, but does not see
   the jump tables the lift finds only through another function's.
4. Give the host its line in `host/game/sites.def`: `HOS_SITE_ENGINE(<ident>, "<name>", <callback>)` for an engine
   feature, on from the start; `HOS_SITE(<ident>, "<name>")` for a named hook nothing in the engine uses yet. The callback
   is `void <callback>(Ctx *A64_NOESC c)` and reads and writes the registers `args` names in `c`.
5. After a lift, read the hooked functions: `python -I nx2/hooks.py review` writes each site's function from `work/sa/gen`
   to `work/sa/sites-review/<site>.c`, the site's lines marked `/* >>> site <name> >>> */` (a `return` site's file has its
   wrapper and the function under it), and `index.txt`, which names any site missing from the lifted C. It is lifted
   code: it stays in `work/`, on your PC.
6. Converting a text patch: the callback does what the patch's C did, and the text patch is deleted from
   `nx2/oot_patches.py` in the same change, with its addresses (so `mentioned_addresses()` no longer keeps the function in
   the context for it). If the patch ran after a branch, the site goes on the instruction before the branch and the
   callback tests the branch's condition (`tests/test_text_speed.py` checks the two give the same guest context).
7. The [parity gates](parity-gates.md) before the pull request: gate 1 (code parity: `tests/test_hooks_emit.py`, the
   lifted C byte for byte the same with an empty table), gate 2 (speed, the `measure` skill: the build with no mods against `main`,
   inside the 2% band), gate 3 (behaviour: a scripted run through the control bridge on a fixed save, map, position and
   changed flags as on `main`).

## What a site costs

- **At play**: a dormant site (its flag 0) costs one byte load and a branch the CPU predicts, as a hand patch's test of
  its switch did. A subscribed one adds an indirect call with the context. An inline rule costs its value's load and a
  branch, and its arithmetic when on: what the text patch it replaces cost, with no call. `entry` and `return` leave the
  function's body as lifted (a `return` site adds one call, the wrapper's, which the compiler may inline); the forms
  inside a function keep its registers in the context, as every text patch did.
- **At build time**: the resolver reads main's code once (63 MB) and searches it once per signature with numpy, about 25 ms a
  site (measured on a Ryzen 9 7900X: the text speed site 24 ms; the whole table checked from a lift's image in 0.4 s,
  Python's start and numpy's import included). A slower PC takes a few times that. Forty sites would add about a second to a lift that takes minutes, against the
  per-file and per-function text searches of `nx2/oot_patches.py` each converted feature removes.
  An anchor is searched in its function alone; a fingerprint's calls, strings or words are one more pass over the
  code each.
- **The lift key** holds the definitions' and every build's locations' hash (`nx2/make_game.py` `lift_key`): a table
  changed translates the game again, the same tables do not, and a change to `host/game/`'s C alone only compiles the
  host again.

## A mod's own sites (the unsafe tier)

A manifest mod may declare sites of its own in a `sites.toml` beside its `mod.json` (with the permission `hooks.unsafe`;
for authors: [assets/modding/docs/unsafe.md](../../../assets/modding/docs/unsafe.md)), found and hooked by the same
compiler, in `nx2/mod_sites.py`, after the game's own table (`nx2/hooks.py` `apply` calls it in the lift).

- **One file, both halves in each row.** The game keeps a site's definition and each build's location apart because a
  new game build needs only its locations. A mod's site is found by its signature in whatever build the player has, so
  its definition's keys and its location's (`signature`, `signature_offset`, `offset`, `guards`) are one `[[site]]` row
  of one file, `format = 1`: the one-file form `nx2/hooks.py` `parse_table` reads, plus `builds` for what differs by build.
  `point`, `in`, `fingerprint` and `require` are the game's tables' only, for now: a mod's site is found by its words,
  its instruction by its offset in their function.

- **Found by signature in any build.** No `function`: a mod names its function per build in `builds` (`{ <build id> =
  "f_..." }`), which checks the signature where the player's build is listed and picks among several places. A site
  found nowhere, or several times and not settled, **leaves its whole mod out**, not the build: the mod is "not
  available for your game version", as the spec's 8.3 asks.
- **Slots, not lines of `sites.def`.** The host is compiled before any mod is known, so a mod's site is slot k of
  `host/game/modsites.h`'s arrays: `if (hos_modsite_on[k]) hos_modsite_call(c, k);`, and a data rule reads
  `hos_modsite_value[k]` (the template's C with its value declared as the whole array, `nx2/hooks.py` `line`). 256 slots,
  given in the list's order; one byte load and a predicted branch when off, as an engine site. `hos_modsite_call` reads the
  site's arguments by register and type, hands them to the script runtime's handler (`host/modapi/hooks.c`) and writes
  back what a filter changed, registers only.
- **Who may change the outcome, kept for mods too** ([above](#who-may-change-the-outcome)): `nx2/mod_sites.py`
  `check_mod_site` allows the forms `entry`, `return`, `after`, `before`, `branch` and `allow` (`replace` and `jump` are the
  engine's); a `worker` site is an `event` (recorded, told at the next frame) or a `data` rule (`mul_f32`, `scale_f32` over
  its slot's value), never a filter, a branch, an allow or a `can_return`. At run time the handler calls a script only at a
  `serial` site reached on the main thread, and only while no script is running; every other visit is recorded.
- **Placed whole or not at all.** `apply` takes a snapshot of the lift's tables before a mod's sites and puts it back when
  one of them does not fit (`place` stops on it), so a refused mod leaves nothing behind, and the mods after it take the
  slots.
- **Taken only as accepted.** `collect` (make_game.py) takes a mod whose `sites.toml`'s hash is its entry's `accepted` in
  mods.json (the M0 rule for code), on or off; the lift's key holds `OOT_MOD_SITES_SHA1`, the taken mods' ids, hashes and
  tables. None taken: no file, no key, and the lift writes exactly what it wrote without this (parity gate 1).
- **What happened** goes to `mod_sites.txt` in the image folder and then the game folder (a line a site, `*` for a mod
  left out whole), which the game reads to know each mod's slots and to hold back a mod whose sites it was not built with.

`python -I nx2/mod_sites.py <mod folder>` checks a mod's table and finds its sites in an image an earlier lift wrote, without
a lift. The checks: `tests/test_mod_sites.py` (the rules, two made-up game versions, the emit, a mod placed whole or not
at all, the list, the host's register reads and writes), `tests/test_modrt.py` `check_unsafe` (the runtime's side).

## ExeFS patch mods

A mod's ExeFS patch file ([mods](mods.md)) that writes the code a site is found by (its signature's words) or hooked at (the instruction of its
point; a function's first for `entry` and `return`), or that makes its signature match a second place, would stop the
build. It is refused instead, when the build collects the patch files (`nx2/exefs_patches.py` `refuse_site_clashes`, over
`nx2/hooks.py` `patch_clashes`): its kind is `refused`, its note names the site, `exefs_patches.txt` and the Mods tab say
so ("cannot be applied", with the note), and the other files apply. Each file is checked on its own against the code as the
game ships it; files that stop a site only together still stop the lift, whose message says to turn the code mods off.
`patch_clashes(build_id, code, base, [writes, ...])` is the whole check, for any code that collects patch files. It covers
what the code alone finds: each signature's words, guards and point, and a site at an offset `in` another's function.
A point by an anchor, or a function by a fingerprint alone, is found only in the lift, which checks them there.

## Not yet

- Scripts at named sites: a script's events come through a service (the items' own their slots, record what the game's
  threads report under a small lock, and hand it over at the next acquire phase, where `items.checked` and
  `items.granted` fire: [items.md](items.md)). A general queue for any site comes with the hook namespaces. The services
  still take their sites as owners (`hos_site_set`); one that only listens can subscribe instead.
- C after a call as a form of its own (today `before` the instruction after the call, when nothing else jumps there).
- An operand swapped for one instruction as a form of its own (today a `replace` site whose callback does the
  instruction's work with the host's operand: `anim.loop*`, `steer.rate*`).
- A vslot site in the table: the format, the lift's checks and the host's thunk are built, and no feature uses one yet.
- The mods' ExeFS patches are checked against code sites only (`patch_clashes`): a patch that writes a vtable a vslot site
  names is not refused (the host's compare-and-swap then leaves the slot untaken).
- A tool that proposes a new build's locations from the last build's: the fingerprints' tests are what it would match.

## What is still done another way, and why

- **The output size's edits** (`nx2/oot_patches.py` `OUT_EDITS`, eight places the supported build's lift requires).
  They write guest memory from the host, return early from a function and change constants at places the table has no
  form for yet, and one rewrites the lines around a widescreen site's hook (`wide.outSize`'s, matched as `nx2/hooks.py`
  emits it: `WIDE_OUT_HOOK`). They stay a text patch until those forms exist; a missing one stops the lift.
- **The gameplay HUD's wrapper** of a menu screen's update (f_802f1380, #1855, `nx2/oot_patches.py`
  `patch_gameplay_hud_screen`). `hos_gameplay_hud_screen` calls the body itself, between code before it and after it
  that share the body's state on the host's stack (the map's scope and placement before, put back after, and a hidden
  HUD's projection zeroed and restored), every way out of the body included. No site form runs code around a whole
  function; an `entry` and a `return` site would need a stack of their own per thread for what the wrapper keeps in
  its locals.
- **Boot and a thread's entry** (`host/hos_main.c` `call_guest_args`, `host/hos_thread.c`): they start the game's code on
  a fresh stack, before anything a `game_call` needs exists. Every other call the host makes into the game's functions
  goes through `game_call` (`host/game/game.h`), or `game_call_more` where it needs x8, its own LR or s0 and s1 back.
- **The SDK's functions** are hooked by symbol (`nx2/entry_hooks.py`, `ENTRY_HOOK_SYM`), not by the table: they are
  found by name in every build.
