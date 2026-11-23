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
> theirs; a field no service reads has its feature absent (`timeOfDay`, `velocity` and `maxRupees` are read since
> 2026-11-20, from the game's code: [game-events.md](../../../docs/dev/reference/game-events.md#the-time-of-day-the-wallet-and-links-velocity)).
> `longshot/storage` is the host's own (`host/modapi/storage.c`): three namespaces binding one interface, `Store`.
> Writes (M7 piece 1: `game.flags.set` and `player.set`, behind `state.write`) are `host/modapi/writes.c`'s, checked at
> the call and made after `update`, with their rules in the schema ([below](#the-write-rules); [writes.md](writes.md)).
> `longshot/input` and `longshot/camera` (M7 piece 6, with the claims of piece 8) are `host/modapi/input.c`, `camera.c`
> and `claims.c`, over the game's halves in `services_input.c` (host/game/pad.h, camera.h); they brought the schema's
> [handles](#handles) and [filters](#filters). `longshot/rules` and `longshot/actors` (M7 pieces 2 and 4) are
> `host/modapi/rules.c` and `actors.c` over `host/game/rules.h` and `actors.h` (its spawning, `spawn.c` over
> `host/game/spawn.h`, the create co-op's #68 makes its bodies with; its attaching and answers, `attach.c` over
> `host/game/attach.h` and `queries.h`); `longshot/settings`, `longshot/permissions`,
> `longshot/time` and `longshot/dev` (M4) are `settings.c`, `perms.c`, `timers.c` and `dev.c`. `longshot/audio` is
> `host/modapi/audio.c` over `audio_mix.c` (decoding on a thread of its own, the mods' bus mixed by `host/nn_audio.c`:
> [docs/dev/reference/mods-audio.md](../../../docs/dev/reference/mods-audio.md)).
>
> Mods working together (M7: `longshot/mods`, `longshot/net`, `longshot/ipc`, `longshot/worker`) are modules the host ships as
> JavaScript, `modapi/together/runtime.js`, over `host/modapi/together.c`, `net.c` and `worker.c`
> ([mods together](mods-together.md#for-contributors), [the network](net.md), [workers](workers.md)).
>
> Around the API: the game compiles a mod's TypeScript as it loads it (`host/modapi/ts.c` over `host/ts`, oxc 0.157.0),
> trusts its system mods by their files' hash (`system.c`), reloads mods as their files change (`watch.c`) and runs a
> mod's tests in its test mode (`testing.c`). The first three are in [docs/dev/reference/mods.md](../../../docs/dev/reference/mods.md)
> and [system mods](system-mods.md), the test mode in [testing](testing.md).

## Layout

```
modapi/                                  the modding API's definition, apart from the game's host and the build
  schema/*.toml                          the one source of truth
  generate.py                            the generator: python -I modapi/generate.py [--check]
  ui/runtime.js                          longshot/ui and its jsx-runtime: the reconciler, in JavaScript (ui.md)
  ui/longshot-ui.d.ts                    their types, by hand, included in longshot.d.ts
  behaviour/runtime.js, *.d.ts           longshot/behaviour (scripted components), in JavaScript (behaviour.md)
  testing/runner.js                      the test runner of the game's test mode (testing.md): no module of the API
assets/modding/                          what the build ships of it (in assets/, which every builder carries)
  packages/api/                          @longshot/api: package.json + longshot.d.ts (generated)
  packages/mod-tools/                    @longshot/mod-tools: the longshot-mod command and the fake game
    bin/longshot-mod.js                  the command: test, check, pack, types, dev, lint... (tools.md); no build
    lib/schema.json                      the fake game's copy of the schema (generated)
    lib/fake-game.js, prelude.js, services.js, values.js, storage.js, test-runner.js, env-types.js
    lib/fake-ui.js                       the fake game's UI host: a mod's batches applied, read and pressed by tests
    lib/fake-input.js                    the fake game's controller and camera (game.input, game.camera)
    lib/fake-audio.js                    the fake game's longshot/audio: plays recorded, files' headers read (game.audio)
    lib/ui-runtime.js                    longshot/ui's reconciler, for the fake game (generated from modapi/ui/runtime.js)
    lib/compile.js, ts-hooks.js          TypeScript: oxc-transform with the game's options; the mod's tsc for check
    lib/source-maps.js                   the fake game's twin of host/modapi/sourcemap.c (Node's SourceMap)
    lib/check.js, pack.js                longshot-mod check and pack
    lib/game-test.js                     longshot-mod test --game: the same tests in the real game (testing.md)
  system/<name>/                         the system mods the build ships: discord, mod-inspector (system-mods.md)
  examples/                              example mods with their tests (examples.md); heart-log is the guide's.
                                         all TypeScript (src/, .tsx for a UI; test/*.test.ts; no dist/)
  templates/new-mod/                     the mod `longshot mod new` writes
host/modapi/longshot_api.h               the host's bindings (generated)
host/modapi/native/longshot_native.h     the C interface of native mods (native.md): the host's and the mods' one copy
host/modapi/modrt.h                      the loader, as host/mods.c sees it
host/modapi/runtime.c                    one QuickJS-ng runtime per mod: its heap, budgets and faults
host/modapi/sourcemap.c                  a mod's source maps, read at its first stack line that needs one: a fault's and a
                                         logged warning's frames named by the original file (dev.md#source-maps)
host/modapi/bindings.c                   the adapter: the API's objects and modules, the value model, lsapi_host_*, events,
                                         the error classes, the prelude
host/modapi/services.c, services_game.c  the lsapi_impl_*: the host's own, and the game's (M3's)
host/modapi/storage.c, storage.h        longshot/storage (the Store's services): files under the user folder, a writer thread, save
                                         following the game's save slots (host/nn_fs.c, hos_main.c tell it; storage.md)
host/modapi/writes.c                     the writes' lsapi_impl_*: the deny list, kinds and ranges, the queue made after
                                         update (modrt_writes_apply), the trace
host/modapi/items.c                      items: their events, the mods' grants and their queue (docs/dev/reference/items.md)
host/modapi/content.c                    the content stage: a mod's content module run once at the start (context content),
                                         its plan and outputs cached, longshot/content's services (docs/dev/reference/content.md)
host/modapi/content_read.c               longshot/content's read (content.read): the calls, the reader thread, the files kept; the
                                         formats in host/mod_read.c (docs/dev/reference/content.md#reading-the-merged-data)
host/modapi/input.c, camera.c            longshot/input and longshot/camera, game.pause: actions, filters, presses, rumble,
                                         the pointer, the camera override (docs/dev/reference/mods-input.md, docs/dev/reference/camera.md)
host/modapi/audio.c, audio_mix.c         longshot/audio: the services and placed voices; decoding (stb_vorbis), the voices, the
                                         mods' bus and its limiter (docs/dev/reference/mods-audio.md)
host/modapi/claims.c                     claims at run time (spec 9.8): camera, input.pad; the Mods tab's note
host/modapi/services_input.c             their game halves, over host/game/pad.h and camera.h
host/modapi/loader.c                     manifests, the resolver, grants, packages, the acquire phase
host/modapi/ts.c                         TypeScript compiled as a module loads (host/ts, oxc), its cache in modcache/js
host/modapi/system.c, system_mods.h      the system mods: their trust by the hash of their files (system_mods.h generated)
host/modapi/watch.c                      hot reload: the mods folder watched, its changes applied at the acquire phase
host/modapi/testing.c, testing_js.h      the game's test mode (--mod-tests; testing_js.h generated)
host/modapi/ui_module.c, ui_js.h         the modules the host ships as JavaScript, made at the first import (ui_js.h generated)
host/modapi/memory.c, hooks.c           the unsafe tier: longshot/memory and longshot/romfs, longshot/hooks over the mods' own
                                         site slots (host/game/modsites.c; assets/modding/docs/unsafe.md)
host/modapi/together.c, together.h,     longshot/mods (exports, events, registries), claims, longshot/worker, longshot/net's and
  claims.c, worker.c, net.c, together_js.h  longshot/ipc's game side (mods-together.md, workers.md, net.md, ipc.md; together_js.h
                                         generated)
host/broker_net.c, broker_net.h,         the network engine longshot/net and longshot/ipc use, and its messages
  broker_net_frame.h, ipc_endpoint.h       (docs/dev/reference/broker-net.md); ipc_endpoint.h the endpoints' grammar
modapi/together/runtime.js, *.d.ts       longshot/mods, longshot/net, longshot/ipc and longshot/worker in JavaScript, and their
                                         types
third_party/quickjs-ng/                  the interpreter, unmodified, with its PROVENANCE.md
assets/modding/docs/                            the guide, and the reference and permission table (generated)
tests/test_modapi_schema.py              generated files match the schema; the examples' tests in the fake game
tests/test_modapi_ts.py                  the game's compiler (host/ts, through nx2/mod_ts.py's tool) and oxc-transform
                                         give the same bytes for every example's sources
tests/test_modrt.py, modrt_test.c        the runtime and the loader with a stub host; the example in the real runtime
tests/test_modstore.py                   storage with the same stub host; save-tally in the real runtime
```

Why these names:

- **`modapi/` at the top**, not under `nx2/` or `host/`: the schema belongs to no one language. It feeds the host's C,
  the TypeScript types, the docs and a Node tool, and later perhaps Lua (the spec's 7.1). `nx2/` is the game build and
  `host/` the runtime, and both stay close to their upstreams; a new subsystem in new files keeps Hookshot ports easy.
- **`assets/modding/`** for what the build ships to players from it: the system mods (`system/`, installed into the game
  folder) and what the game folder's `sdk/` is made of (the packages, the examples and the template, `nx2/sdk.py`). In
  `assets/` because every builder carries that folder: a pull request built over a nightly's tools (the launcher's
  pull-request track replaces only the top folders the nightly has) ships its own, as `tests/test_launcher_pr_build.py`
  checks. The generator stays in `modapi/`: the build reads only what it generates.
- **`assets/modding/packages/<name>/`**, one folder per npm package, named after the package (`@longshot/api` is `api`), so
  each can be published from its own folder. They are `"private": true` until the API is ready to publish.
- **`host/modapi/`** holds the runtime adapter (QuickJS, piece 3) and the loader (piece 4), beside the header they
  include: one subsystem in new files. host/mods.c calls the loader for the folders and packages with `mod.json` it
  finds, and nothing else of the host calls it. The game services themselves go to `host/game/` (M3), as the spec says.
- **`assets/modding/docs/`** gathers every page for mod authors, with the rest of what the game folder's `sdk/` is made
  of (it ships them as `sdk/docs/modding/`); the loader's contract, [mods.md](../../../docs/dev/reference/mods.md), and
  the players' [using-mods.md](../../../docs/user/using-mods.md) stay with the developers' and the players' pages in
  `docs/`, which the SDK links on the forge.
- Not `gen/`: the repository ignores `gen/` (it is the lifter's output).

## Generated files

Generated files are committed, like the SPIR-V headers in `gpu/vk/shaders/`: each names the schema's SHA-256 (over
every `modapi/schema/*.toml`, LF line endings) in its first lines, and `python -I modapi/generate.py --check` (run by
`tests/test_modapi_schema.py`) fails when one differs from what the schema makes now. Never edit one: change the
schema and run the generator.

| File | What it is |
|---|---|
| `host/modapi/longshot_api.h` | The host's half, in C (and C++-clean), with no interpreter in it. See [The C bindings](#the-c-bindings) |
| `assets/modding/packages/api/longshot.d.ts` | One `declare module` per module (`"longshot"`, `"longshot/game"`...), each with its named exports and its default (the namespace object); every member with its permission, context, feature, errors and `@since` in its doc comment. The shared types, the interfaces (`Store`), the closed `Feature` union, `Opt<F, T>` and the error classes are the module `"longshot"`'s |
| `assets/modding/packages/mod-tools/lib/schema.json` | The schema resolved to plain JSON for the fake game: types already parsed, implied errors added, features listed |
| `assets/modding/docs/reference.md` | The reference |
| `assets/modding/docs/permissions.md` | The permission table, with what needs each permission |
| `assets/modding/docs/scripting.md` | Only the blocks between `<!-- generated:NAME -->` and `<!-- /generated:NAME -->`: the namespace, permission, phase, event and feature tables. The prose around them is hand-written |
| `host/modapi/ui_js.h` | `modapi/ui/runtime.js` as a C string (`modui_js_source`), naming the source's own SHA-256 (`MODUI_JS_SOURCE_SHA256`) |
| `host/modapi/together_js.h`, `assets/modding/packages/mod-tools/lib/together-runtime.js` | `modapi/together/runtime.js` the same way (`modtogether_js_source`) |
| `host/modapi/behaviour_js.h`, `assets/modding/packages/mod-tools/lib/behaviour-runtime.js` | `modapi/behaviour/runtime.js` the same way (`modbehaviour_js_source`) |
| `host/modapi/testing_js.h`, `assets/modding/packages/mod-tools/lib/testing-runtime.js` | `modapi/testing/runner.js`, the game's test runner, the same way (`modtesting_js_source`) |
| `host/modapi/system_mods.h` | The system mods the build ships (`assets/modding/system/<name>/`): each one's name, the hash of its files and its manifest's `system` defaults, and the local endpoints they declare (`modrt_system_ipc`). Made from `assets/modding/system/`, not from the schema; a library system mod's `mod.d.ts` goes into `longshot.d.ts` |
| `assets/modding/packages/mod-tools/lib/ui-runtime.js` | The same source, for the fake game, with a line naming where it comes from |

The generator also checks that both packages' `version` is the API's `major.minor`.

## The schema

`modapi/schema/api.toml` is the root: the API version, the namespaces in order, the modules, and the shared
vocabulary.

```toml
[api]
version = "0.1"
namespaces = ["longshot", "log", "game", "game.flags", "player"]

[[module]]              # what a script imports: "longshot", "longshot/game", "longshot/player", "longshot/log";
                        # js + types + guide for one the host ships as JavaScript ("longshot/ui", "longshot/mods"...),
                        # with the features has() answers for it and the permissions its members check;
                        # reserved = true for a name kept for later: importing it is refused, saying so
[[context]]             # where script runs: "mod" (the mod's interpreter), "worker" and "content"
[[thread]]              # the game's threads events fire on: "main"
[[phase]]               # serial points of the frame: "acquire", on the main thread (plan S1)
[[error]]               # classes: the base (LongshotError, base = true), then ArgumentError, ContextError,
                        # PermissionError, NotAvailableError, UnknownNameError, LimitError, HostError, with fields
[[permission]]          # name, risk (low/medium/high/unsafe), told (what the player reads), since. A permission with
                        # an argument is written as its pattern: "net:<origin>" (LSAPI_PERM_NET_ORIGIN), "net:*"
```

### Modules

The API is reached only by import: there is no global. A namespace lives in a module: its own `module` key in
`[namespace]`, or by default the module of its top-level name (`longshot` is the module `"longshot"`; `game` and
`game.flags` are `"longshot/game"`). Each module that is not reserved holds exactly one namespace at its top, and that
namespace's object is the module's **default export**; its members, and its nested namespaces (`flags`), are its
**named exports**. So `import game from "longshot/game"; game.flags.get(...)` and `import { flags } from
"longshot/game"` reach the same function. The module `"longshot"` also exports the error classes. A namespace nested
twice (`storage.save.flags`) is a member of its parent's object, not an export of its own: in the types, a member of
the parent's type (`save.flags.get(...)`), and it holds functions only.

A module's exports are **fixed for an API version**: the bindings make every member on every game build, and one whose
feature the build lacks throws `NotAvailableError` when called. An import therefore never fails because of the game
build, and the export lists are what the types say. A mod written for another API version never gets as far as
linking: the resolver keeps it off from its manifest's `api` (reason `api`).

**Lua** (after 1.0, spec 7.1) gets the same modules as tables: `require("longshot.game")` returns the table whose
members are the module's exports, the same objects `import game from "longshot/game"` gives JavaScript.

**Workers** (spec 7.4, [workers.md](workers.md)) import only `"longshot"`, `"longshot/log"`, `"longshot/worker"`,
`"longshot/files"` and their mod's own files (`host/modapi/runtime.c`'s module normalizer); their context is `worker`, so
the thunks refuse every function whose `contexts` does not name it.

**The content module** (spec 6.2, [content.md](content.md)) imports only `"longshot"`, `"longshot/log"`,
`"longshot/content"`, `"longshot/settings"` (its `get`), `"longshot/files"` and its mod's own files; its context is
`content`, the only one `longshot/content`'s functions name (and `longshot/content` is refused in the other two). Besides
`longshot` and `log`, only `files` (the mod's own files, read-only) and `settings.get` may name the `worker` or `content`
context: the generator refuses any other function that does. Its namespace's `ts_types` (a string of TypeScript in its
`[namespace]`) declares the shapes its `value` arguments take, beside the module's members in `longshot.d.ts`.

**Another mod's exports** are imported as `"mod:<owner>/<name>"` (spec 9.8): not a module of the schema but the callee's
manifest's `exports`, each an async function ([mods together](mods-together.md)).

### Modules implemented in JavaScript

Some of the API is better written in the language the mod runs than as schema functions: `longshot/ui`'s components,
hooks and reconciler (spec 11.1: "JavaScript that ships with the API and runs inside the mod's own sandbox"). Such a
module is a `[[module]]` with `js`, the source (one of `generate.py`'s `JS_SOURCES`), and `types`, its hand-written
declarations (one of `JS_TYPES`); it holds no namespace of the schema. The generator makes the source a C string
(`host/modapi/ui_js.h`) and a copy for the fake game (`lib/ui-runtime.js`), and includes the declarations in
`longshot.d.ts`.

The source is one function expression, `(native, api) => ({ [specifier]: moduleObject })`. The host evaluates it in the
mod's context the first time the mod imports one of its modules (`host/modapi/ui_module.c`, from the module loader, under
the entry's budget), so a mod that never imports it never pays for it, and calls it with:

- `native`: the host's part, `modui_js_define`'s object (the UI's host side, [the channel](ui-channel.md)): `commit(ops)`,
  `onEvents(fn)` and `requestFlush(fn)` (call `fn` once at the end of this frame's update round; a host without it
  would have the reconciler commit from a promise job); and `settings` (`get(id)`, `set(id, value)`, `onChange(fn)`:
  `longshot/settings`' `get`, `set` and `changed.on`, the mod's own functions, so `useSetting` is the same service;
  a host without it would have `useSetting` throw `NotAvailableError`);
- `api`: `{ game, longshot, permissions }`, the mod's own frozen objects of those modules (events to subscribe to, error
  classes, and `permissions.has`, which `mount` asks for the surface's permission before it sends anything).

It returns each module's object, frozen; `bindings.c` makes a C module of it as of a schema namespace (its own members
named exports, the object the default). The fake game does the same in the mod's realm (`lib/prelude.js` makes the
`native` object there, so the source never holds a Node object). `lsapi_modules` marks such a module `js` (its `ns` is
-1); the prelude does not freeze it (it freezes itself). The guide for authors is [Mods' UI](ui.md).

A second source, `modapi/together/runtime.js` (made into `host/modapi/together_js.h` and `lib/together-runtime.js`),
makes `longshot/mods`, `longshot/net`, `longshot/ipc` and `longshot/worker`, in a mod's runtime or a worker's. It is
called with `native`, `modtogether_js_define`'s object (`host/modapi/together.c`, with `worker.c`'s and `net.c`'s
members; the list is in [mods together](mods-together.md#for-contributors)), and `api`, `{ longshot }`. A third,
`modapi/behaviour/runtime.js`, makes `longshot/behaviour` ([behaviour.md](behaviour.md)), called with `native`, `{
attached }`, and `api`, `{ longshot, actors, game, log }`. `ui_module.c` picks the source by
the specifier (`longshot/ui...` is the UI's). Such a module's `[[module]]` also names its `guide` (the page of
`assets/modding/docs/`), its `features` (what `has()` answers: `mods`, `net`, `net.connect`, `net.fetch`, `ipc`, `ipc.connect`,
`worker`, answered by `host/modapi/services.c`) and the `permissions` its members check (so the permission table lists them).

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
contexts = ["mod"]                 # only longshot and log may add "worker" and "content"; content's are ["content"]
doc = "A flag's value. A flag that is a switch reads 0 or 1."
params = [{ name = "name", type = "string", doc = "The flag's name from the name list." }]
returns = { type = "int", doc = "Its value now." }
throws = ["UnknownNameError"]      # the others are implied (below)
unknown_name = { list = "flags", param = "name" }   # what UnknownNameError's list and value say
```

```toml
[[function]]                       # in game.toml
name = "state"
cache = "frame"                    # the result is frozen and the same object within a game frame
returns = { type = "GameState", doc = "..." }      # a cached record carries its `frame`
```

```toml
[[event]]                          # in game.toml
name = "update"
since = "0.1"
permission = "state.read"          # checked when a mod subscribes
phase = "acquire"                  # where it fires; the thread comes from the phase
order = 2                          # within the phase: frame is 0, storage.save.loaded 1, update 2
payload = "Frame"                  # a record of types.toml (frame and update share it)
doc = "..."
```

```toml
[[function]]                       # in time.toml: a function that keeps a callback
name = "every"
params = [{ name = "seconds", type = "Seconds", doc = "..." }, { name = "fn", type = "callback", doc = "..." }]
returns = { type = "subscription", doc = "..." }   # off() lets the callback go; the mod's stop ends it too

[[function]]                       # in permissions.toml: an async function
name = "request"
params = [{ name = "permission", type = "string", doc = "..." }]
returns = { type = "bool", async = true, doc = "..." }   # a Promise<boolean>, settled later by the host

[[function]]                       # in settings.toml: the TypeScript signature written by hand
name = "get"
ts = "get<K extends SettingId>(id: K): SettingValue<K>"   # the C side keeps the schema's types (value)

[[event]]
name = "changed"                   # in settings.toml
scope = "mod"                      # fired to one mod by the host (lsapi_fire_settings_changed(ctx, &payload)), not to all
```

- **`callback`** is a parameter type: a function of the mod's the host keeps (`lsapi_callback`, an id; at most one per
  function). The host calls it with `lsapi_host_callback_call` (dev.keep's `init`, at once, its result as JSON) or fires
  it later (`modrt_callback_fire`: a timer's, at a serial point, under the mod's budget), and lets it go with
  `modrt_callback_release`. It counts among the mod's subscriptions (1024).
- **`subscription`** is a result type: the function returns a `Subscription` whose `off()` (and `[Symbol.dispose]`)
  releases its callback, as an event's `on()` does.
- **`async = true`** on a result: the thunk makes a Promise and hands the service an `lsapi_promise`, which it settles
  later, from any thread, with the typed `lsapi_resolve_<fn>(promise, value)` (or `lsapi_host_settle` to reject). The
  settlements are queued and delivered at the next serial point of the acquire phase (`modrt_promises_settle`, before
  `frame`), each one's continuations run there under the mod's budget: a mod's code after an `await` runs at a serial
  point, on the main thread, as the rest of it does. A mod that stops leaves its Promises pending. A Promise settles with
  a `bool`, `int`, `number`, `string`, enum, `value` or `bytes` (`files.bytes`: copied when settled, a frozen
  `ArrayBuffer` of the mod's at its frame).
- **`ts`** writes a function's TypeScript signature by hand (generics over a mod's own types: `ModSettings`); a
  param's `ts` its type. The C side and the checks keep the schema's types.
- **`scope = "mod"`** on an event: the host fires it to one mod (`lsapi_fire_<event>(ctx, &payload)` through
  `lsapi_host_fire_to`), for what is the mod's own (its settings, its permissions, its reload).
- A **permission's `host`** key names where it is checked when no function of the schema needs it: the UI's
  surfaces (`ui.hud`, `ui.window`, `ui.settings`, checked by `host/modapi/ui.c`'s mount and the reconciler's). A
  JavaScript module's `permissions` (`longshot/net`'s `net:<origin>`, `net:*`, `net.lan`) are its users too: every
  permission has a user (a member, a JavaScript module, or its `host`), and one with a member or a module has no
  `host`. These features of the schema came with settings (callback, subscription, async, ts, scope, host) and with
  mods together (JavaScript modules beside `longshot/ui`'s, patterned permissions, the modules' features and guides).

**Lua**: a `callback` is a Lua function and a `subscription` the same object with `off`. An async function **yields**:
called in a coroutine (every callback the host makes runs in one), it suspends it until the host settles the Promise at
the serial point, and resumes it there with the value (or raises the error), under the resuming callback's budget, as a
JavaScript continuation runs; called outside a coroutine it is an error. So Lua's `local ok = permissions.request("ui.hud")`
reads as the JavaScript `const ok = await permissions.request("ui.hud")`.

An event is a value: the export `update` is an object whose `on(listener, options?)` returns a `Subscription`, whose
`off()` is also its `[Symbol.dispose]` (so `using sub = update.on(fn)` works). `options` is the record
`SubscribeOptions`, which has no field yet: a function that will grow takes a trailing options record from the start
(an `options = true` record in types.toml), so what it gains later is a field, not an argument. A `[[constant]]` is a
string (its `value` here; `"{api.version}"` is replaced) or a record, whose value the host gives once a runtime
(`version`).

### The write rules

`game.flags.toml` alone may also hold the rules every write keeps (spec 9.3), so that the game, the fake game and the
reference are made from one copy ([writes.md](writes.md) explains them for authors):

```toml
[[writable]]                       # a kind of flag a mod may write, and its values
kind = "bool"                      # "bool" or "int" (host/game/flags.h's containers)
since = "0.1"
min = 0
max = 1
doc = "..."

[[deny]]                           # a flag no mod writes, by the game's name (the host compares hashes)
flag = "Sequence_IsChildhood"
since = "0.1"
doc = "Why: what Longshot drives with it, or what the game cannot recover from."

[[range]]                          # a flag bounded more than its kind
flag = "PlayerStatus.Life"
field = "life"                     # optional: the PlayerState field it is, which player.set's record writes
since = "0.1"
min = 0
max = 2147483647
maxFlag = "PlayerStatus.MaxLife"   # optional, with maxField: a flag bounding it from above, read at the write
maxField = "maxLife"
doc = "..."
```

They become `lsapi_flag_kinds`, `lsapi_flag_deny` and `lsapi_flag_ranges` in `longshot_api.h` (each list ending in an
empty entry), `writes` in the fake game's `schema.json`, and the reference's Writes. The generator checks that values
fit 32 bits, that no flag is denied twice or both denied and ranged, that `field` and `maxField` are int fields of
`PlayerState` (or units of one), and that `player.set` takes one options record (`PlayerChanges`) whose fields are
exactly the ranges' fields, and returns a bool (false: not in play now).

### Types

`types.toml` holds `[[enum]]` (string values) and `[[record]]` (named fields) types. A type expression is one of the
value model's (the spec's 7.1):

| Expression | Means | C | TypeScript |
|---|---|---|---|
| `bool` | | `bool` | `boolean` |
| `int` | a whole number within ±2^53 (every language holds it exactly) | `int64_t` | `number` |
| `number` | a finite double: NaN and the infinities are refused, `-0` may read back as `0` | `double` | `number` |
| `string` | UTF-8 text | `lsapi_str` (pointer, length) | `string` |
| `bytes` | a byte buffer, at most 4 MiB (`LSAPI_BYTES_MAX`): a parameter takes a `Uint8Array` or an `ArrayBuffer`, copied by the adapter; a result is a fresh frozen `ArrayBuffer` (`longshot/memory`, `longshot/romfs`, `longshot/files`), the service's own storage valid until its next call (an async one's copied when it settles). Neither variadic, optional nor cached | `lsapi_bytes` | `Uint8Array \| ArrayBuffer` in, `ArrayBuffer` out |
| `value` | as log's variadic parts: anything, shown as text. Anywhere else, a structured value: JSON's data within `api.toml`'s `[value]` limits (depth, bytes), crossing as checked JSON text (`LSAPI_V_JSON`) | `lsapi_value` (parts); `lsapi_json` | `unknown` (parts); `Value` |
| `feature` | a feature's name (has()'s parameter): any text at run time, `LSAPI_FEATURE_NONE` for a name this version does not have (has() says false); the types name the closed list | `lsapi_feature` | `Feature` |
| a `[[unit]]` | an `int` or `number` with a meaning (`QuarterHearts`, `Seconds`, `Hours`), named in the types | its number type | `type QuarterHearts = number` |
| `list<T>` | as a result only, of `bool`, `int`, `number` or `string` (`storage.*.keys`), or of a record (`actors.list`: snapshots, frozen each and all) | `lsapi_<t>_list` (pointer, count; `LSAPI_V_LIST`, with the record's `desc`) | `readonly T[]` |
| a `[[handle]]` | a game object or a mod's resource held by reference (`Actor`, `Rule`): a parameter, a result or a field of a record that is not an options record (a field `T?` too: `lifter: Actor?`, an actor or null) | `lsapi_handle` (id, generation, and its `lsapi_handle_type`, which the thunks check and set) | an interface with only its methods |
| `T?` | T or nothing | `bool has_x` beside the field | `T \| null` |
| `Name` | an enum or record | `lsapi_<name>` | `Name` |

A record field may name a **feature**, the path of the function returning its record (or of an event carrying it)
then the field's name (`feature = "player.state.life"`, `"actors.lifted.lifter"`): on a build without it, the field reads `null`, never a made-up 0, and its
TypeScript type is `Opt<"player.state.life", QuarterHearts>`, which a mod's `longshot-env.d.ts` (`longshot-mod types`,
from its manifest's `requires`) narrows to the plain type. Records may contain records declared before them. An
`options = true` record is an argument's options: all its fields may be left out, and it may have none yet.

### Handles, records inside records, and filtered events

Three parts of the grammar arrived with `rules` and `actors` (M7); handles came with `input` and `camera` as well,
and are one grammar ([below](#handles)):

- **Handles of the game's.** `Actor` and `Rule` are [handles](#handles): a type a script holds by reference, whose
  methods are its module's functions with `method = true` (`actors.info(actor)` is `actor.info()`).
- **Records inside options records.** An options record's field may be another options record declared before it (a
  rule's `where`, and its `damage`): the C struct holds it with its `has_`, the thunk's `lsapi_arg_rec_<record>` checks
  it with the inner record's own, and the adapter hands a plain object inside a record over as `LSAPI_V_FIELDS` too,
  at most 4 deep.
- **Filtered events.** An `[[event]]` with `filter = "<OptionsRecord>"` takes that record in `on(listener, filter?)` in
  place of `SubscribeOptions`. Each of its fields must be a field of the payload of the same type (bool, int, string or
  enum); a listener is called only with the payloads equal to every field it gave. The filter is checked at `on()` as
  an argument is (`lsapi_event_info.parse_filter`), kept with the subscription (its strings copied), and compared at
  each fire from the generated `lsapi_filter_field` table, before the payload is made into a script object.

### Interfaces

An `[[interface]]` in types.toml is a set of functions written **once** and bound by every namespace that says
`implements = "<Name>"` in its `[namespace]`. `Store` is the first: `storage.global`, `storage.profile` and
`storage.save` each bind it, and `storage.save` adds its own members (`slot`, the event `loaded`) beside it.

```toml
[[interface]]                      # in types.toml
name = "Store"
since = "0.1"
doc = "A key-value store of the mod's own data..."

[[interface.function]]             # a function as a namespace's, without cache
name = "get"
permission = "storage"
...

[namespace]                        # in storage.global.toml
name = "storage.global"
implements = "Store"
```

What each output makes of it:

- **Bindings**: each binding gets the interface's functions as its own members, first, with its own path and feature
  (`storage.global.get`), so `has()`, `requires`, permissions and the fake game see three ordinary functions. Every
  function is a plain one (no `this`): `const { get } = save` works, and so does Lua's `storage.save.get(k)` with a
  `.`, no `self`, on a table with the same members (the reason for an interface rather than a class).
- **C**: one service a function, `lsapi_impl_store_get(ctx, lsapi_store_binding binding, ...)`, told which binding
  was called (`LSAPI_STORE_STORAGE_GLOBAL`...; `lsapi_store_bindings` names them); each binding still has its own
  thunk and table row.
- **TypeScript**: `export interface Store` in the module `"longshot"`, and each binding a `const` of it
  (`export const global: Store;`), or of `Store & { ... }` when it has members of its own.
- **The reference**: the interface once, under Types (`Store (interface)`), and each binding says it is one.
- **The fake game**: a fake per binding's function in `services.js` (they call one implementation, `lib/storage.js`).

The interface's name is a type name (UpperCamelCase, not taken); an interface no namespace implements is refused.

### Handles

A `[[handle]]` in types.toml is a type a script holds **by reference**: in C an `lsapi_handle` (an id, a generation and
its `lsapi_handle_type`, never an address), in the script an object with no data of its own whose members are its
methods and events. One grammar covers both kinds, and the one key that tells them apart is `release`:

| | A **mod's resource** (`Action`, `PointerCapture`, `CameraOverride`, `GamePause`, `Rule`) | A **game object** (`Actor`) |
|---|---|---|
| `release` | names the method that ends it (also its `[Symbol.dispose]`, so `using` ends it) | absent |
| After it ends | its other members throw `StaleHandleError` (released, or the mod stopped); `release` again does nothing | the game no longer has it: its methods **answer** `null` or `false` (`info()` is `null`, `alive()` `false`), never throw |
| TypeScript | `extends Handle` when its release is its own `release()`; else `[Symbol.dispose]` beside the method | its methods only |

Both behaviours are deliberate: a mod ends its own resource, so touching it after is the mod's bug and throws; a game
object goes when the game says (an actor despawns between two frames), so asking about one is normal and answers.

The keys:

- `name`, `since`, `doc`: as any type. `release` (optional): a method of its own, or a method of its module.
- `[[handle.function]]` (optional): a method of its own, a function as a namespace's (mod context only, not cached).
  Its service gets the handle first: `lsapi_impl_camera_override_set_position(ctx, lsapi_handle self, ...)`. The
  release named among these takes nothing, returns nothing and needs no permission.
- `[[handle.event]]` (optional): an event of each handle, whose listeners hear only that handle
  (`lsapi_fire_<handle>_<event>(h, &payload)`, `lsapi_host_fire_handle`); a released handle's listeners go with it.
- **A namespace's** `[[function]]` with `method = true` takes the handle as its first parameter and is also its method
  (`actors.info(actor)` is `actor.info()`, `rules.remove(rule)` is `rule.remove()`). When the handle's `release` names
  it, it takes only the handle and is also the handle's `[Symbol.dispose]` (`lsapi_function.dispose`); on a handle
  with a `release`, the generator adds `StaleHandleError` to every other member.

```toml
[[handle]]
name = "CameraOverride"            # a mod's resource, with methods of its own
since = "0.1"
release = "release"
doc = "..."

[[handle.function]]
name = "setPosition"
permission = "camera.write"
contexts = ["mod"]
params = [{ name = "position", type = "Vec3", doc = "..." }]

[[handle]]
name = "Rule"                      # a mod's resource whose release is its module's function
since = "0.1"
release = "remove"                 # rules.toml: remove(rule), method = true
doc = "..."

[[handle]]
name = "Actor"                     # a game object: no release
since = "0.1"
doc = "..."
```

A function returns one by naming its type (`returns = { type = "CameraOverride" }`); a parameter or a record field may
be one too. What each output makes of it:

- **C**: the service fills id and generation (`id` 0 is refused as a host bug); the thunk sets a result's type and a
  record field's descriptor does (`lsapi_field_desc.handle_type`), and a parameter's thunk refuses a handle of another
  type, a forged one and anything else (`lsapi_arg_handle`). Own methods are rows of `lsapi_functions` with `ns` -1 and
  `handle` their type; module methods have `method` their type. `lsapi_handle_types` gives each type's name and its
  release (-1 for a game object's). Staleness is the service's: a mod's resource answers `LSAPI_E_STALE_HANDLE`, a game
  object's answers null or false.
- **The adapter** (`bindings.c` `handle_object`): a frozen object of the handle class (so it crosses back as
  `LSAPI_V_HANDLE`) whose prototype is its type's (`ModRt.handle_proto`: the module methods, and the dispose of a release
  that is one), with its own methods bound to it and each event an object with `on`.
- **The fake game**: `lib/prelude.js` `makeHandle` makes the same object; a handle crosses the bridge as its id (own
  methods' fakes in `services.js` get it first, by their path, `cameraOverride.setPosition`) or as `{ $handle, id,
  generation }` (the module methods' fakes, `actors.info`).

Handles have no features of their own: a handle exists only where the function that made it does. A mod's resources
are given back when the mod stops (`runtime.c` `modrt_destroy` calls `modrt_input_gone`, `modrt_camera_gone`,
`modrt_claims_gone`, `modrt_rules_mod_gone`).

### Filters

A `[[filter]]` in a namespace's file is spec 8.2's filter shape: `name(filter, options?)` subscribes a function that is
handed a **draft** of a record at a phase and may change it; filters chain in the mods' load order. `readonly` lists the
draft's fixed fields, and `claim` the exclusive claim `options.exclusive` takes (then that filter runs last, after every
other). Its options are the record `FilterOptions`, whose one field is `exclusive`.

```toml
[[filter]]                         # in input.pad.toml
name = "intercept"
since = "0.1"
permission = "input.write"         # a filter changes the game: it needs a permission
phase = "acquire"
order = 0                          # among the phase's filters
draft = "PadState"
readonly = ["frame", "connected"]
claim = "input.pad"
doc = "..."
```

- **C**: `lsapi_filters` (path, phase, permission, feature, the draft's descriptor, the fixed fields' bits, the claim) and
  a typed runner, `bool lsapi_filter_input_pad_intercept(lsapi_pad_state *draft)` (`lsapi_host_filter`): false when a filter
  cancelled. The service calls it at the phase with the record it made, and uses what comes back.
- **The adapter** (`bindings.c` `run_filter`): the draft is a plain object (nested records too), sealed, its fixed fields
  not writable, with `cancel()`. After each filter it is read back field by field (`draft_from_js`): a value of another type
  (or not finite) skips that filter for the frame and counts as a fault, as a throw does.
- **TypeScript**: `export function intercept(filter: (draft: Draft<PadState, "frame" | "connected">) => void, options?:
  FilterOptions): Subscription`.
- **The fake game**: `lib/prelude.js` `makeFilter` and `runFilters`, the same rules.

A filter is a feature (`input.pad.intercept`), as a function is.

### Rules the generator enforces

- Every name is ASCII lowerCamelCase (types UpperCamelCase) and none is a reserved word of JavaScript, Lua or C, so
  the same names work in a Lua adapter later. (One exception, `global`, which Lua 5.5 reserves for declarations:
  `storage.global` keeps it, as the Lua adapter is to be built with `LUA_COMPAT_GLOBAL`; see `generate.py`'s
  RESERVED.) No overloading, no default arguments, no classes: functions, records,
  enums, events.
- Every item has `since`, and every `since` is 0.x and not newer than the API's version.
- Unknown keys are errors, so a typo does not silently drop a field.
- A permission must be used by something; it arrives with its first user. So must a unit.
- Parameters are scalars, enums, structured `value`s, `bytes`, records or a trailing variadic `value`; lists and
  optionals as parameters, and a list of anything but `bool`, `int`, `number`, `string` and records as a result, are
  refused until the bindings grow them (the first user extends `generate.py`'s argument helpers).
- A record parameter is an options record with fields (`options = true`: every field may be left out, none is null),
  whose fields are scalars, enums or units (`player.set`'s `PlayerChanges`), or a plain record of scalars whose every
  field must be given (`setPosition`'s `Vec3`: the thunk refuses one short of a field). The adapter hands a plain object's own
  fields over by name (`LSAPI_V_FIELDS`; a field holding `undefined` is left out, as TypeScript's optional fields are);
  the thunk's generated `lsapi_arg_rec_<record>` checks each (known, given once, of its type) into a C struct with a
  `has_<field>` beside each field, and the service gets a pointer to it. `lsapi_function.record_args` says which
  arguments are records; the fake game's `values.js` makes the same checks.
- The last parameter, when it is an options record, may be declared `optional = true` (`items.grant`'s `options`):
  then the call may leave it out, or pass `undefined` (the adapter drops a trailing `undefined` record), and the thunk
  hands the service a record with no field given (`lsapi_no_fields`). TypeScript sees `options?: GrantOptions`.
- A structured `value` (a parameter that is not variadic, or a result) needs `api.toml`'s `[value]` table: `depth`,
  `bytes` and its `doc`. The adapter turns the script's value into JSON text, refusing what JSON cannot hold as it is
  (host/modapi/bindings.c `to_json`); the thunk checks the text again (`lsapi_json_scan`: well-formed, UTF-8, finite
  numbers, the depth and the size); a result is handed back as a fresh copy. `lsapi_function.json_args` says which
  arguments are structured. The fake game's `values.js` makes the same refusals.
- Every function also throws `ArgumentError` and `ContextError`; one with a permission `PermissionError`; one outside
  the module `longshot` `NotAvailableError`. These are added for you. One that throws `UnknownNameError` says which
  list and which argument (`unknown_name`).
- **Features**: every namespace but `longshot`'s own, every function and event in them (`game.flags.get`,
  `game.frame`), every field feature (named by its record's path), and a function's `features`, parts of what it takes
  that a game run has yet to confirm (`features = ["content.flag.saved"]`: its path, then a word; the function is there
  while the part's `has()` is false until the host turns it on). The module `longshot`'s own members always
  exist. The types' `Feature` union is this version's closed list; at run time `has()` takes any text and answers
  `false` for a name the version does not have (a newer API's), so a mod for a newer API asks an older game.
- A function cached per frame takes nothing and returns a record that has a `frame` field.

## The C bindings

`host/modapi/longshot_api.h` is the spec's "C bindings, with every argument validated and copied in one generated
place", without the interpreter. One file defines `LSAPI_IMPLEMENTATION` before including it to get the tables and
thunks; the rest get declarations.

- **The value model**: `lsapi_value`, a tagged union a runtime adapter converts its own values to and from. Handles
  are an id and a generation, never a pointer.
- **Tables**: `lsapi_modules` (specifier, its namespace, reserved), `lsapi_namespaces` (name, member name, parent,
  module), `lsapi_permissions`, `lsapi_feature_names` (sorted, with `lsapi_feature_find`), `lsapi_functions` (path,
  namespace, permission, contexts, feature, since, cached per frame, thunk), `lsapi_events` (namespace, phase, order,
  thread, permission, payload), `lsapi_constants` (a string's value, or a record's getter), `lsapi_status_names` and
  `lsapi_status_fields` (the error classes a script sees, and their fields; `LSAPI_ERROR_BASE` is the base's name),
  `lsapi_<interface>_bindings` (each binding's namespace, by `lsapi_<interface>_binding`).
- **Records** as C structs, with `lsapi_record_desc` field descriptors (name, kind, offset, feature) so an adapter
  turns any record result into a script object without knowing it.
- **Thunks**: `lsapi_call_<path>(ctx, args, argc, result, scratch)` checks the context, the permission, the feature,
  the argument count and each argument (UTF-8, whole numbers within ±2^53, enum names, feature names), then calls
  `lsapi_impl_<path>` with typed arguments, and puts its typed result into `result->value` (a `T?` result: the
  service sets `*present`). No allocation: a record result lives in the caller's `lsapi_scratch`. The result carries
  what the error needs: the argument and why, the permission, the feature, the name list and the name's argument.
- **What the host writes**: `lsapi_host_context`, `lsapi_host_granted`, `lsapi_host_feature`, `lsapi_host_fire`
  (the runtime), every `lsapi_impl_*` (the services) and `lsapi_impl_const_*` (a record constant). The game services
  fire events with the typed `lsapi_fire_<path>(&payload)` at their phase.

How the runtime (`host/modapi/bindings.c`) makes the modules: at a runtime's start it builds one object per namespace
(functions, event objects with their `on`, constants, a nested namespace on its parent) and keeps them; the prelude
adds the error classes to the module `"longshot"`'s object and freezes them all. When a script imports
`"longshot/game"`, the module loader resolves exactly the specifiers of `lsapi_modules` (a reserved one is refused
naming why, any other bare specifier as before) and makes a C module (`JS_NewCModule`) whose exports are the frozen
object's own members and `default` (the object itself). Nothing is put on the global.

## The frame's order

Everything a script sees happens at the `acquire` phase, in two of the runtime's steps (`host/modapi/loader.c`: orders
100 and 110 of `host/game/phases.h`), always in this order. Each service keeps its place by its events' `order` in the
schema; the fake game (`lib/fake-game.js` `frames`) and the runtime's check (`tests/modrt_test.c` `step`) follow the same
list.

`on_frame` (100):

1. The game's save moments (`modstore_frame`), then the player's answers to the permission prompt (`modrt_perms_frame`);
   a mod that waited for a grant, or one in the start queue, starts (one a frame, in the resolver's load order); in the
   game's test mode, a mod's test runner starts or ends (`modrt_tests_frame`, [testing.md](testing.md)). With a mod
   running, a write of Link's life is kept before anything reads it (`modrt_writes_frame`).
2. The frame begins (`modrt_frame_begin`), the UI's events of the last frame (`modui_frame_begin`), and the API's
   Promises settled since (`modrt_promises_settle`, `permissions.request`'s).
3. `game.frame` (0), `storage.save.loaded` (1), then the timers due (`modrt_timers_frame`: `time.after`, `time.every`,
   `game.after`).

`on_update` (110):

4. `game.update` (2), `items.checked` and `items.granted` (3, 4), the actors' poll and `actors.removed`, `spawned`,
   `died`, `lifted`, `thrown`, `dropped` (5 to 10), then `actors.damaged` (11); `actors.spawn`'s Promises settled from
   what the game made since (`modrt_spawn_frame`); then what the mods' worker sites recorded since the last frame, to
   their listeners (`modrt_hooks_frame`, [unsafe.md](unsafe.md)).
5. `settings.changed` (12) and `permissions.changed` (13), for each mod on its own.
6. Input settles to the mods: the actions' `pressed` and `released` and a pointer capture's `moved` (14 to 16), then the
   pad's filters, and what the game reads until the next frame (`modrt_input_frame`).
7. Mods together (`modtogether_frame`): calls between mods and their answers, mods' events, registries, the network and
   workers.
8. The UI's batch, once a mod (`modui_update_end`), then the frame's writes (`modrt_writes_apply`), the writes to actors
   (`modrt_actor_writes_flush`), the answers and the attachments asked and undone (`modrt_attach_frame`), the memory
   writes (`modrt_memory_apply`), a turned-off mod's changes undone as the player asked (`modrt_journal_frame`,
   [lifecycle](lifecycle.md#undoing-a-mods-changes)), the placed sounds heard from this frame's camera (`modrt_audio_frame`) and the data rules'
   table for the game (`modrt_rules_frame`).
9. `dev.reloading` (17) and the reloads (`modrt_dev_frame`), then `lifecycle.stopping` (18) and the Mods tab's switches
   (`switch_frame`: a mod turned off is stopped, one turned on starts at the next frame; [lifecycle](lifecycle.md)).
10. The game's moments (`modrt_game_events_frame`, [game-events.md](game-events.md)): `game.mapLoading` and
    `game.mapLoaded` (19, 20), `game.saveWriting` (21), `game.flagChanged` (22) and `game.paused` (23). Last, so what their listeners write
    is made at the next frame's writes, and a UI change drawn from the next frame.
11. The frame's end and the Mods tab's numbers, the reap of the mods that stopped, input settled again without them
    (`modrt_input_settle`), the UI's snapshot (`modui_frame_end`) and the world layer's list (`modrt_world_frame_end`).

With no mod running, `on_update` starts a watched mod again at its change (`modrt_watch_reloads`) and looks at the Mods
tab's switches (a mod turned on starts at the next frame); otherwise it only gives back what the last mod left: the UI's
snapshots and the world layer's list, the game's own controller read and mouse, the actors' site, the spawns, actor
writes and attachments still going away, the rules' table and the moments' watches.

## The fake game

`@longshot/mod-tools` implements the same schema in Node, for `longshot-mod test` (the spec's 13). How a mod runs in
it:

1. `lib/fake-game.js` reads `lib/schema.json`, and refuses to load when `lib/services.js` does not have exactly one
   fake per function and one payload per event: a function added to the schema without its fake fails at once.
   `generate.py --check` makes the same comparison by reading `services.js` as text, so it fails without Node too.
2. Each mod gets a fresh `node:vm` context (`vm.constants.DONT_CONTEXTIFY`, so its global is its own realm's)
   with code generation from strings and WebAssembly off.
   `lib/prelude.js` runs in it first and builds the API's objects from the schema, in the mod's own realm: argument
   checks (`lib/values.js`, the same function the host side uses), the events' `on()` with their subscriptions, the
   per-frame records, the error classes, then the language cuts (`eval`, `SharedArrayBuffer`, `Atomics`,
   `WebAssembly` removed) and a deep freeze of the built-ins and the API. The fake game makes one
   `vm.SyntheticModule` per specifier from those objects (named exports and `default`); nothing goes on the global.
   Only strings cross between the realm and the fake game, so the API never hands a script a host object. **This is fidelity, not security:** `node:vm` is not a security boundary, a hostile mod can reach Node
   from it, and the guide tells authors to run only the tests of mods they trust. The game's protection is the
   QuickJS runtime and the process sandbox, not this.
3. The mod's entry is loaded as ES modules (`vm.SourceTextModule`, hence `--experimental-vm-modules`, which the
   command adds itself). Only the API's modules and relative imports inside the mod's folder resolve, as in the game;
   a manifest whose `api` is not the fake game's is refused before the mod's code is read. A TypeScript mod
   (`src/**/*.ts` or `.tsx`, `"entry": "src/main.ts"`) runs from its sources, as in the game, with nothing built:
   `lib/compile.js` compiles each module as it is imported with `oxc-transform` (the npm build of the oxc release the
   game links, pinned as mod-tools' one dependency), with the game's options (`OXC_OPTIONS`: target `es2023`, JSX for
   `longshot/ui/jsx-runtime`'s automatic runtime, a source map, the file named by its path in the mod's folder), and
   keeps it in memory until the file changes. An import of `./format.js` is `./format.js`, else `./format.ts`, else
   `./format.tsx`, as the game resolves it. A module that does not compile fails the start with the game's message
   (`src/main.ts:3:7: ...`). Without `oxc-transform`, exit 77 saying what to install. Nothing is downloaded.
4. A test scripts state (`enterMap`, `setPlayer`, `setFlag`, `grant`, `removeFeature`...) and calls
   `frames(n)`: each frame walks the schema's phases and fires their events in order, skipping events nobody
   listens to or that a revoked permission or a removed feature no longer delivers, then lets the mod's promises
   settle. Every call checks context, permission and feature first and then the arguments, in the C thunks'
   order; every result and payload is checked against the schema. The entry module and each round of listeners
   have a time limit (2 s, to catch an endless loop, not the game's 5 ms budget).
5. **Mods together** (`lib/together.js`): a test can add mods (`game.addMod(folder)`, before the first frame) and stand
   in for one (`game.fakeMod(id, { exports, ... })`); they share the world and run in load order, and the together step
   runs after items as in the game, in the same rounds. `game.net.server(origin)` is a fake server (WebSocket handlers,
   HTTPS routes) the mod's `longshot/net` reaches under the host's rules. A worker is a realm of its own, its turns run
   between the step's rounds (in order, not on a thread: determinism over realism).

`longshot-mod test` finds `test/**/*.test.ts` and `.test.js` (and `.mts`, `.mjs`), gives each test a fresh fake game
and `node:assert/strict`, and exits 1 when one fails. TypeScript tests load through `lib/ts-hooks.js`, registered with
`node:module`'s `register`: the hooks compile them (and the sources they import) with the same `oxc-transform` and
options, in memory, so each test keeps its own path and its relative imports. `check` compiles and links the mod's
modules without running them (an import that names no file, or a name a module does not export, fails there), then
runs `tsc --noEmit`; `pack` writes the `.lsmod` (`mod.json`, `src/` and the assets) after checking its names against
`host/mod_archive.c`'s rules (assets/modding/docs/packages.md). There is no `build`: the game compiles `src/` itself.
`longshot-mod types` writes the mod's `longshot-env.d.ts` from its manifest's `requires`, and for a library (a manifest
with `exports`) `mod.d.ts` beside `mod.json`, its exports' types with every return wrapped in `Promise`, as dependents
see them (`lib/declarations.js`: read from the declarations `tsc` writes of the entry, `emitDeclarationOnly`). `dev`, `lint`, `add`, `publish` and `sites port` are the rest of the spec's loop ([the tools](tools.md)); `lint` reads
which permission each member needs from `lib/schema.json`'s namespaces (`lib/scan.js`).

## Adding to the API

1. Add the namespace's file to `modapi/schema/` and its name to `api.toml`'s list (a nested namespace after its
   parent), or add members to an existing file. A new module is a `[[module]]` in `api.toml` (drop `reserved` from one
   that was kept for it). New permissions go to `api.toml` with their first user. A function that will grow takes a
   trailing options record now.
2. `python -I modapi/generate.py`.
3. Add the fakes to `assets/modding/packages/mod-tools/lib/services.js` (a function's, an event's payload, a record constant's
   value; and fake state with its setter in `fake-game.js`).
4. Write the host's `lsapi_impl_*`: in `host/modapi/services.c` when the host has it itself, in
   `host/modapi/services_game.c` (with its feature turned on in `modrt_game_has`) when it reads the game through an M3
   service. Until the service exists, the function returns `NotAvailable` and its feature stays absent. Add its scripted
   twin to `tests/modrt_test.c`.
5. Bump `[api] version` (and both packages' `version`) when the release that carries the change is cut; while the
   API is 0.x, a minor may break.

## Where the later namespaces go

| Spec section | Namespace (module) | Permission | Milestone | Notes for the schema |
|---|---|---|---|---|
| 7.6 | `dev` (`keep`), event `reloading` | none | M4 piece 5 | **In** ([dev.md](dev.md)): its own module (`longshot/dev`), with `settings`, `permissions` and `time` beside it ([settings.md](settings.md)) |
| 11 | `ui`, settings (`longshot/ui` and `longshot/ui/jsx-runtime`: JavaScript, [Modules implemented in JavaScript](#modules-implemented-in-javascript)) | `ui.*` | M4 pieces 6 and 7 | The modules are here; the permissions `ui.hud`, `ui.window`, `ui.settings` arrive with a schema user (the host checks them at mount), and the settings registry (`native.settings`) with the settings service |
| 9.3 | `game.flags.set`, `player.set` | `state.write` | M7 piece 1 | **Done** (writes.md). Checked at the call, made after `update` (reads within a frame see its snapshot); `player.set` takes a record (`PlayerChanges`) |
| 8.2 | `once()`/`next()` and intercepting filters on events | as the event's | later | Additive on `Event<T>`; `on()`'s options record grows fields (priority). Events filtered by value (`filter`) are in |
| 8.2, 9.3 | `rules` (data rules) | `state.write` | M7 piece 2 | **In** for damage ([rules.md](rules.md), [docs/dev/reference/actors.md](../../../docs/dev/reference/actors.md)): a rule is an options record argument (records inside it), the host makes one table per site and the game applies it in C (an inline table rule, [hooks.md](../../../docs/dev/reference/hooks.md#inline-data-rules)); `rewards` **in** (a namespace with its own `add`, its `Rule` handles beside the damage rules', under the claim `items.rewards`: [rules.md](rules.md#rewards)); `actorLife` **in** (an actor's maximum life as the game sets it up, applied at two inline sites: [rules.md](rules.md#an-actors-health-at-spawn-actorlife)); `prices` **in**, Preview (a shop offer's price, under the claim `items.prices`: [rules.md](rules.md#prices)); `heals`, `falls`, `rupees` **in**, Preview (amounts scaled: [rules.md](rules.md#scales)); `bottles` **in**, Preview (what an empty bottle is filled with: [rules.md](rules.md#bottles)) |
| 9.1 | `items` | `items.read`, `items.grant` | **In** (checks, items, grants: [docs/dev/reference/items.md](../../../docs/dev/reference/items.md)); the rest M7 piece 3 | `grant(item, options?)` takes the options record `GrantOptions` (`optional = true`: it may be left out) and answers with a Promise of a `GrantResult` (`given` when the item arrived, `known`, `dropped`); `items.rewards` is a data rule (below) |
| 6.2 | `content` (`longshot/content`), context `content` | `content.add`, `content.patch` | M5 piece 6 | **In** ([content.md](content.md), [docs/dev/reference/content.md](../../../docs/dev/reference/content.md)): the first context besides `mod` and `worker`, whose functions are callable only there (`generate.py` refuses another), each taking one structured `value` (its shape in the namespace's `ts_types`, TypeScript the module declares) and returning a game name; `content.read` **in** (`row`, `text`, `actorName`... under its own `content.read`: [docs/dev/reference/content.md](../../../docs/dev/reference/content.md#reading-the-merged-data)); `content.patch` **in** (`patch`: a `patches/` file's JSON as a call, the stage writing it as that file, its first user) |
| 9.3 | `actors` | `actors.read`, `actors.write`, `actors.spawn` | M7 piece 4 | **In** for reading ([actors.md](actors.md)): the first handles (`Actor`, and `Rule`), a list of records, filtered events. A handle that is gone answers null and false rather than throwing `StaleHandleError` (a game object's: [Handles](#handles)); `actors.write` **in** for life and position (`setLife`, `setPosition`: methods of `Actor` with `method = true`, answering a `bool` at the call, made at the actor's own update: [actors.md](actors.md#writes)); spawning **in** under its own `actors.spawn` (`spawn`, async, its Promise settled with the list's key, and `remove` of the mod's own: [actors.md](actors.md#spawning), over the create co-op's #68 makes its bodies with: [docs/dev/reference/actors.md](../../../docs/dev/reference/actors.md#spawning)); attaching **in** under `actors.write` (`attach`, `detach`, `attached`, methods too: the game's model bind made at the child's own update, [actors.md](actors.md#attaching)); answers **in** for three behaviour-tree queries (`answer`, a callback and a subscription: [actors.md](actors.md#answers)) |
| 9.9 | `input` | `input.read`, `input.write` | M7 piece 6 | **In** ([input.md](input.md)): handles that the mod releases, and the first [filter](#filters); the filter needs no site (plan S1) |
| 9.10 | `camera` | `state.read`, `camera.write` | M7 piece 6 | **In** ([camera.md](camera.md)). Spec 12.4's `camera.control`, named for what it changes as `state.write` is |
| 9.4 | `net` (`longshot/net`: JavaScript) | `net:<origin>`, `net:*`, `net.lan` | M7 | **In** ([net.md](net.md)). The permission grammar has its pattern form (`net:<origin>`); the network is the engine of `host/broker_net.h`, the broker's when the game is confined ([broker-net.md](../../../docs/dev/reference/broker-net.md)) |
| 9.4.1 | `ipc` (`longshot/ipc`: JavaScript) | `ipc` | | **In** for system mods ([ipc.md](ipc.md)): a local endpoint the manifest's `ipc` declares, opened by the same engine; only an endpoint a system mod of this build declares (`modrt_system_ipc`) |
| 9.8 | `mods` (`longshot/mods`: JavaScript) | none | M7 | **In** ([mods-together.md](mods-together.md)): exports (`"mod:<id>"`), events, registries, claims; values cross as the value model |
| 7.4 | `worker` (`longshot/worker`: JavaScript) | none | M7 | **In** ([workers.md](workers.md)): a worker's runtime imports `longshot`, `longshot/log`, `longshot/worker` and `longshot/files` |
| 7.6 | `lifecycle` (`stopping`) | none | | **In** ([lifecycle.md](lifecycle.md)): the Mods tab's switch while the game runs |
| 9 | `audio` | `audio` | M7 | **In** ([audio.md](audio.md)): `Sound`, a mod's resource; `Voice`, a handle that ends rather than being released (its methods answer `false`, as a game object's); `playAt`/`playOn` as module methods, since a handle's own method makes no handle yet and an options record holds no handle or `Vec3`; setters (`setVolume`) rather than properties |
| | `files` (`longshot/files`), JSON modules | none | | **In** ([data-files.md](data-files.md)): the mod's own files, read-only: `text`, `bytes` and `json` async in the mod's script (`bytes` an async `bytes` result), `textSync` and `bytesSync` in a worker and the content module, `list`, `exists` and `size` in all three; `NotFoundError`. A JSON file imported with `with { type: "json" }` (the runtime's loader takes import attributes) |
| 9.7 | `session` | `session` | M9 | |
| 10 | `gfx` (`longshot/gfx`), later `world`, `capture` | `gfx.shader`, later `gfx.world` | M10 | **In** for screen effects ([gfx.md](gfx.md)): `gfx.effect(options)` takes one structured `value` (its TypeScript type `EffectOptions` written by hand with `ts`, as a record cannot hold a `value` field), checked by the host; the `Effect` handle's `set` takes the params as a `value` too. The world layer **in** (`gfx.world`, under its own `gfx.world`: [world.md](world.md)); models later |
| 9 | `world` (`ray`) | `state.read` | | A Promise of the first hit on the scenery (no options yet: other layers wait for a run), cast by the game's physics step after the frame that asked it (at most 64 a frame a mod; null after 4 frames uncast). Preview: no build answers it yet (`has("world.ray")` is false), as `modapi/schema/world.toml` says |
| 8.6 | `native` (`call`) and native source mods | none (the mod is marked unsafe) | M11 | **In** ([native.md](native.md)): C built with the game from the mod's `native/`, called from its script |
| | `behaviour` (`longshot/behaviour`: JavaScript) | `actors.read` | the actor kit | **In** ([behaviour.md](behaviour.md)): scripted components on actor types |
| 8.3, 12.4 | `memory`, `romfs`, `hooks` | `memory.read`, `memory.write`, `romfs.read`, `hooks.unsafe` | M11 | **In** ([unsafe.md](unsafe.md)): `bytes` results and parameters; `hooks.listen` by the site's name in the mod's own `sites.toml` (not a namespace a site: a mod's sites are its own, and are known at the build, not to the schema) |

Each later phase (for example one after the job threads join, if plan S1's trace finds it) is a new `[[phase]]` in
`api.toml`; events name their phase, so nothing else changes.
