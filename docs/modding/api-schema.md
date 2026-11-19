# The API schema

How Longshot's modding API is defined and what is made from it. For contributors; mod authors want
[the author's guide](scripting.md). The design is the wiki's
[Modding API Spec](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Spec) (sections 7.1, 9, 12.4 and
13 above all); this page is milestone M4's pieces 1 and 2 of the
[Plan](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Plan): the schema with its generator, and the
fake game with `longshot-mod test`.

> **Status:** the schema, the generator and the fake game (pieces 1 and 2), and in the game the QuickJS-ng runtime and
> the loader of script mods (pieces 3 to 5: `host/modapi/`, below). `game.flags`, `game.state` and `player` read M3's
> game services (`host/game/flags.h`, `state.h`, `player.h`); `host/modapi/services_game.c` maps the schema's fields onto
> theirs, and the fields no service reads yet (`timeOfDay`, `vel`, `wallet`) have their features absent.

## Layout

```
modapi/                                  the modding API, apart from the game's host and the build
  schema/*.toml                          the one source of truth
  generate.py                            the generator: python -I modapi/generate.py [--check]
  packages/api/                          @longshot/api: package.json + longshot.d.ts (generated)
  packages/mod-tools/                    @longshot/mod-tools: the longshot-mod command and the fake game
    bin/longshot-mod.js                  the command
    lib/schema.json                      the fake game's copy of the schema (generated)
    lib/fake-game.js, prelude.js, services.js, values.js, test-runner.js
  examples/                              example mods with their tests (examples.md); heart-log is the guide's
host/modapi/longshot_api.h               the host's bindings (generated)
host/modapi/modrt.h                      the loader, as host/mods.c sees it
host/modapi/runtime.c                    one QuickJS-ng runtime per mod: its heap, budgets and faults
host/modapi/bindings.c                   the adapter: `longshot`, the value model, lsapi_host_*, events, the prelude
host/modapi/services.c, services_game.c  the lsapi_impl_*: the host's own, and the game's (M3's)
host/modapi/loader.c                     manifests, the resolver, grants, packages, the acquire phase
third_party/quickjs-ng/                  the interpreter, unmodified, with its PROVENANCE.md
docs/modding/                            the guide, and the reference and permission table (generated)
tests/test_modapi_schema.py              generated files match the schema; the examples' tests in the fake game
tests/test_modrt.py, modrt_test.c        the runtime and the loader with a stub host; the example in the real runtime
```

Why these names:

- **`modapi/` at the top**, not under `nx2/` or `host/`: the schema belongs to no one language. It feeds the host's C,
  the TypeScript types, the docs and a Node tool, and later perhaps Lua (the spec's 7.1). `nx2/` is the game build and
  `host/` the runtime, and both stay close to their upstreams; a new subsystem in new files keeps Hookshot ports easy.
- **`modapi/packages/<name>/`**, one folder per npm package, named after the package (`@longshot/api` is `api`), so
  each can be published from its own folder. They are `"private": true` until the API is ready to publish.
- **`host/modapi/`** holds the runtime adapter (QuickJS, piece 3) and the loader (piece 4), beside the header they
  include: one subsystem in new files. host/mods.c calls the loader for the folders and packages with `mod.json` it
  finds, and nothing else of the host calls it. The game services themselves go to `host/game/` (M3), as the spec says.
- **`docs/modding/`** gathers every page for mod authors; the existing [mods.md](../mods.md) and
  [using-mods.md](../using-mods.md) stay where other pages link to them.
- Not `gen/`: the repository ignores `gen/` (it is the lifter's output).

## Generated files

Generated files are committed, like the SPIR-V headers in `gpu/vk/shaders/`: each names the schema's SHA-256 (over
every `modapi/schema/*.toml`, LF line endings) in its first lines, and `python -I modapi/generate.py --check` (run by
`tests/test_modapi_schema.py`) fails when one differs from what the schema makes now. Never edit one: change the
schema and run the generator.

| File | What it is |
|---|---|
| `host/modapi/longshot_api.h` | The host's half, in C (and C++-clean), with no interpreter in it. See [The C bindings](#the-c-bindings) |
| `modapi/packages/api/longshot.d.ts` | `declare namespace longshot`: every member with its permission, context, feature, errors and `@since` in its doc comment |
| `modapi/packages/mod-tools/lib/schema.json` | The schema resolved to plain JSON for the fake game: types already parsed, implied errors added, features listed |
| `docs/modding/reference.md` | The reference |
| `docs/modding/permissions.md` | The permission table, with what needs each permission |
| `docs/modding/scripting.md` | Only the blocks between `<!-- generated:NAME -->` and `<!-- /generated:NAME -->`: the namespace, permission, phase, event and feature tables. The prose around them is hand-written |

The generator also checks that both packages' `version` is the API's `major.minor`.

## The schema

`modapi/schema/api.toml` is the root: the API version, the namespaces in order, and the shared vocabulary.

```toml
[api]
version = "0.1"
namespaces = ["longshot", "log", "game", "game.flags", "player"]

[[context]]             # where script runs: "mod" (the mod's interpreter) and "worker"
[[thread]]              # the game's threads events fire on: "main"
[[phase]]               # serial points of the frame: "acquire", on the main thread (plan S1)
[[error]]               # PermissionDenied, NotAvailable, WrongContext, BadArgument, UnknownName, LimitExceeded
[[permission]]          # name, risk (low/medium/high/unsafe), told (what the player reads), since
```

Each namespace is a file named after it (`game.flags.toml`), with functions, events and constants:

```toml
[namespace]
name = "game.flags"
since = "0.1"
doc = "The game's flags, by name. ..."

[[function]]
name = "get"
since = "0.1"
permission = "state.read"          # or "none"
contexts = ["mod"]                 # only longshot and log may add "worker" (spec 7.4)
doc = "A flag's value. A flag that is a switch reads 0 or 1."
params = [{ name = "name", type = "string", doc = "The flag's name from the name list." }]
returns = { type = "int", doc = "Its value now." }
throws = ["UnknownName"]           # the others are implied (below)
```

```toml
[[event]]                          # in game.toml
name = "update"
since = "0.1"
permission = "state.read"          # checked when a mod subscribes
phase = "acquire"                  # where it fires; the thread comes from the phase
order = 1                          # within the phase: frame is 0, update 1
payload = "UpdateEvent"            # a record of types.toml
doc = "..."
```

A namespace with events gets `on(event, listener) -> Subscription`; there is no `off` member, the subscription has
it. A `[[constant]]` is a string; `"{api.version}"` in its value is replaced.

### Types

`types.toml` holds `[[enum]]` (string values) and `[[record]]` (named fields) types. A type expression is one of the
value model's (the spec's 7.1):

| Expression | Means | C | TypeScript |
|---|---|---|---|
| `bool` | | `bool` | `boolean` |
| `int` | a whole number within ±2^53 (every language holds it exactly) | `int64_t` | `number` |
| `number` | a finite double: NaN and the infinities are refused, `-0` may read back as `0` | `double` | `number` |
| `string` | UTF-8 text | `lsapi_str` (pointer, length) | `string` |
| `bytes` | a byte buffer (no user yet) | `lsapi_bytes` | `Uint8Array` |
| `value` | any value, for log's parts only | `lsapi_value` | `unknown` |
| `list<T>` | (no user yet) | | `readonly T[]` |
| `T?` | T or nothing | `bool has_x` beside the field | `T \| null` |
| `Name` | an enum or record | `lsapi_<name>` | `Name` |

A record field may name a **feature** (`feature = "player.life"`): on a build without it, the field reads its zero.
Records may contain records declared before them.

### Rules the generator enforces

- Every name is ASCII lowerCamelCase (types UpperCamelCase) and none is a reserved word of JavaScript, Lua or C, so
  the same names work in a Lua adapter later. No overloading, no default arguments, no classes: functions, records,
  enums, events.
- Every item has `since`, and every `since` is 0.x and not newer than the API's version.
- Unknown keys are errors, so a typo does not silently drop a field.
- A permission must be used by something; it arrives with its first user.
- Parameters are scalars, enums or a trailing variadic; records, lists, bytes and optionals as parameters and
  `list`/`bytes`/`value` as results are refused until the bindings grow them (the first user extends
  `generate.py`'s argument helpers).
- Every function also throws `BadArgument` and `WrongContext`; one with a permission `PermissionDenied`; one below the
  global `NotAvailable`. These are added for you.
- **Features**: every namespace below the global, every function and event in them (`game.flags.get`, `game.frame`),
  and every field feature. The global's own members always exist.

## The C bindings

`host/modapi/longshot_api.h` is the spec's "C bindings, with every argument validated and copied in one generated
place", without the interpreter. One file defines `LSAPI_IMPLEMENTATION` before including it to get the tables and
thunks; the rest get declarations.

- **The value model**: `lsapi_value`, a tagged union a runtime adapter converts its own values to and from. Handles
  are an id and a generation, never a pointer.
- **Tables**: `lsapi_permissions`, `lsapi_feature_names` (sorted, with `lsapi_feature_find`), `lsapi_functions`
  (path, permission, contexts, feature, since, thunk), `lsapi_events` (phase, order, thread, permission, payload),
  `lsapi_constants`, `lsapi_status_names` (the error names a script sees).
- **Records** as C structs, with `lsapi_record_desc` field descriptors (name, kind, offset, feature) so an adapter
  turns any record result into a script object without knowing it.
- **Thunks**: `lsapi_call_<path>(ctx, args, argc, result, scratch)` checks the context, the permission, the feature,
  the argument count and each argument (UTF-8, whole numbers within ±2^53, enum names), then calls
  `lsapi_impl_<path>` with typed arguments, and puts its typed result into `result->value`. No allocation: a record
  result lives in the caller's `lsapi_scratch`.
- **What the host writes**: `lsapi_host_context`, `lsapi_host_granted`, `lsapi_host_feature`, `lsapi_host_fire`
  (the runtime), and every `lsapi_impl_*` (the services). The game services fire events with the typed
  `lsapi_fire_<path>(&payload)` at their phase.

## The fake game

`@longshot/mod-tools` implements the same schema in Node, for `longshot-mod test` (the spec's 13). How a mod runs in
it:

1. `lib/fake-game.js` reads `lib/schema.json`, and refuses to load when `lib/services.js` does not have exactly one
   fake per function and one payload per event: a function added to the schema without its fake fails at once.
   `generate.py --check` makes the same comparison by reading `services.js` as text, so it fails without Node too.
2. Each mod gets a fresh `node:vm` context (`vm.constants.DONT_CONTEXTIFY`, so its global is its own realm's)
   with code generation from strings and WebAssembly off.
   `lib/prelude.js` runs in it first and builds the `longshot` global from the schema, in the mod's own realm:
   argument checks (`lib/values.js`, the same function the host side uses), `on()` with its subscriptions, then the
   language cuts (`eval`, `SharedArrayBuffer`, `Atomics`, `WebAssembly` removed) and a deep freeze of the built-ins
   and the API. Only strings cross between the realm and the fake game, so the API never hands a script a host
   object. **This is fidelity, not security:** `node:vm` is not a security boundary, a hostile mod can reach Node
   from it, and the guide tells authors to run only the tests of mods they trust. The game's protection is the
   QuickJS runtime and the process sandbox, not this.
3. The mod's entry is loaded as ES modules (`vm.SourceTextModule`, hence `--experimental-vm-modules`, which the
   command adds itself). Only relative imports inside the mod's folder resolve, as in the game.
4. A test scripts state (`enterMap`, `setPlayer`, `setFlag`, `grant`, `removeFeature`...) and calls
   `frames(n)`: each frame walks the schema's phases and fires their events in order, skipping events nobody
   listens to or that a revoked permission or a removed feature no longer delivers, then lets the mod's promises
   settle. Every call checks context, permission and feature first and then the arguments, in the C thunks'
   order; every result and payload is checked against the schema. The entry module and each round of listeners
   have a time limit (2 s, to catch an endless loop, not the game's 5 ms budget).

`longshot-mod test` finds `test/**/*.test.js`, gives each test a fresh fake game and `node:assert/strict`, and exits
1 when one fails. The other commands of the spec (`dev`, `lint`, `pack`, `publish`) answer "not yet".

## Adding to the API

1. Add the namespace's file to `modapi/schema/` and its name to `api.toml`'s list (a nested namespace after its
   parent), or add members to an existing file. New permissions go to `api.toml` with their first user.
2. `python -I modapi/generate.py`.
3. Add the fakes to `modapi/packages/mod-tools/lib/services.js` (and fake state with its setter in `fake-game.js`).
4. Write the host's `lsapi_impl_*`: in `host/modapi/services.c` when the host has it itself, in
   `host/modapi/services_game.c` (with its feature turned on in `modrt_game_has`) when it reads the game through an M3
   service. Until the service exists, the function returns `NotAvailable` and its feature stays absent. Add its scripted
   twin to `tests/modrt_test.c`.
5. Bump `[api] version` (and both packages' `version`) when the release that carries the change is cut; while the
   API is 0.x, a minor may break.

## Where the later namespaces go

| Spec section | Namespace | Permission | Milestone | Notes for the schema |
|---|---|---|---|---|
| 7.6 | `dev` (`keep`), root event `reload` | none | M4 piece 5 | The first event on the global: lift the "events belong to a namespace" rule then |
| 9.5 | `storage` (`global`, `profile`, `save`) | `storage` | M4 / M6 | Needs `value`-typed (structured) parameters and results: extend the thunks and `lsapi_value` with records and lists |
| 11 | `ui`, settings | `ui.*` | M4 pieces 6 and 7 | UI trees are data; the TSX types go to `@longshot/api` as a second, hand-written file |
| 9.3 | `game.flags.set`, `player.set...` | `state.write` | M7 piece 1 | Writes are queued for `update`; say so with a new key on the function |
| 8.2, 9.3 | `rules` (data rules) | `state.write` | M7 piece 2 | Frozen tables applied in C on worker threads: a new kind beside function and event |
| 9.1 | `items` | `items.read`, `items.grant` | M7 piece 3 | `grant` returns a Promise: add `async = true` and a Promise result |
| 9.3 | `actors` | `actors.read`, `actors.write` | M7 piece 4 | First handle type: `handle<Actor>` in the type grammar, `StaleHandle` error |
| 9.9 | `input` | `input.read`, `input.write` | M7 piece 6 | The filter needs no site (plan S1) |
| 9.10 | `camera` | `state.read`, `camera.control` | M7 piece 6 | |
| 9.4 | `net` | `net:<origin>` | M7 piece 7 | A parameterised permission: the permission grammar grows an origin |
| 9.8 | `mods` | none | M7 piece 8 | Exports and events between mods cross as values: the value model is already the contract |
| 7.4 | `worker` | none | with M4 piece 3 | The `worker` context exists already; only `longshot` and `log` allow it |
| 9.7 | `session` | `session` | M9 | |
| 10 | `gfx`, `world`, `capture` | `gfx.world`, `gfx.shader` | M10 | |
| 8, 9.2 | `hooks`, `memory` | `hooks.unsafe`, `memory.*` | M11 | Generated from the site table, not written by hand (the spec's 7.1) |

Each later phase (for example one after the job threads join, if plan S1's trace finds it) is a new `[[phase]]` in
`api.toml`; events name their phase, so nothing else changes.
