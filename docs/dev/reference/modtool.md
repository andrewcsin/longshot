# The mod tool: `longshot mod`

The game exe's command line for mod authors and their coding agents ([the commands](../../../assets/modding/docs/tools.md#the-games-own-commands),
[making mods with an agent](../../../assets/modding/docs/agents.md)). `host/hos_main.c` hands `mod`, `--version` and `--help` to
`host/modtool/` first in both mains, before the broker, the crash window's helper, the settings or the sandbox: nothing
of the game starts.

## How it runs

- `host/modtool/modtool.c` runs `<game>/sdk/tools/lib/game-cli.js`'s `main(argv)` in QuickJS-ng (the game's own,
  `third_party/quickjs-ng`), with a module loader for files, `node:*` and `longshot:*`, and a loop for promise jobs and
  timers. `LONGSHOT_SDK=<folder>` runs another SDK's tools (the tests use it).
- `host/modtool/shim.js` (embedded with `#embed`) makes the `node:*` modules out of `longshot:native`;
  `host/modtool/natives.c` is that module: files, the process, a socket client, processes, deflate (miniz), zstd's
  decoder (`third_party/zstd`, as the game links it), SHA-256.
- `longshot:host` is the game's own parts: `version()`, `gameDir()` (the exe's folder, or its parent when the exe is
  in `bin/` beside `image.bin`, as `host/hos_paths.h`), `exePath()`, `transform(source, file)` (the game's TypeScript
  compiler, `host/ts`, when the build links it), `tsVersion()`, `helper(name)` (oxc's runtime helpers the game serves a
  compiled module, as `host/modapi/ts.c`), `manifest(text)` (`host/mod_manifest.c`), `link(entry, resolve)` and
  `evalScript(text, file)`.
- `link` is the link check of `check` and `dev` (mod-tools' `lib/link.js`, which decides what each import resolves
  to): the modules are compiled in a context of their own (a realm, the same runtime), with the check's module loader
  set while it runs. Each module's code gets one more import at its end, of a stop module whose body throws: linking
  is part of evaluating, and a module runs only after all it imports has, so the first module evaluated is a stop and
  nothing of the mod runs. A link error is thrown back; the stop's throw means it linked. `host-game.js` says QuickJS's
  "Could not find export" as Node's "does not provide an export named", so the check prints the same in both.
- The two native modules are also `globalThis.__longshotNatives` (`modtool.c`'s start sets it), which `host-game.js`
  reads instead of importing them, so Node loads that file too. `host.js` imports both sides and picks one: no
  top-level await anywhere in the tools, since QuickJS-ng 0.18 never settles a module imported after an async module
  (one with a top-level await, or importing one) was evaluated. `import.meta.url` is the module's `file:` URL, as Node's.
- The JavaScript is mod-tools' (`assets/modding/packages/mod-tools/lib/`): `game-cli.js` (the game's commands: where,
  doctor, new, run, attach, status, reload, restart, log, eval, shot, press, stick, sequence, teleport, wait, raw,
  allow, stop), `mod-commands.js` (those on a mod's folder: check, lint, pack, types, dev, test --game, test --live,
  add, publish, anim, skeleton), `dev-loop.js` (dev over the bridge: polling, `mod_reload`, `mod_log`, and
  `mod_restart` with `manifest` when `mod.json` changes in a field of `dev.js`'s `RESTART_FIELDS`), `game-run.js` (the
  test mode's run, and the results' printing `test --live` shares), `game-find.js` (finding the game and its paths),
  `control-client.js` (the control bridge's client; `needCommand` checks `status`'s `modCommands` first, so an older
  game says it lacks a command) and `host.js` (`host-game.js` under the game, `host-node.js` in Node). `host.js`'s
  `isTTY(fd)` and `readLine()` (a line typed at the standard input, `null` at its end: `natives.c`'s `isatty` and
  `readLine` under the game) are what `allow` asks with. The commands' own code is the same lib/ the Node tools run:
  `manifest.js` reads `mod.json` and `json-module.js` holds the fake game's one node:vm part, so nothing a command
  imports needs node:vm. `pack` deflates with `deflate.js`, the same bytes from either host. The npm `longshot-mod`
  (`bin/longshot-mod.js`) is a thin wrapper: it forwards where, doctor, new, run, attach, status, reload, restart, log,
  eval, shot, press, stick, sequence, teleport, wait, raw, allow and stop to the game's exe whenever it finds a game,
  and check, lint, pack, types, dev, test --game, test --live, add, publish, anim and skeleton unless it runs in a
  checkout or with `LONGSHOT_MOD_NODE=1` (then, or with no game, `game-cli.js` runs in Node); the fake game's `test`,
  `shaders` and `sites port` are Node's alone.
- Windows: the release game is GUI-subsystem. For these commands its standard handles are kept when the caller gave
  some (a pipe, a file); else it attaches to the parent's console, else makes one. A console shell does not wait for a
  GUI program: run it with its output piped or redirected (as an agent's tool does), or `start /wait`.

## The node:* subset

Only these exist; a module or member not listed is missing (an import of one fails with the list's name).
`tests/test_modtool_shim.py` runs `tests/modtool_shim_fixture.js` in Node and in the game's QuickJS and wants the same
results.

| Module | Members |
|---|---|
| `node:fs` | `readFileSync` `writeFileSync` `appendFileSync` `existsSync` `statSync` `lstatSync` `readdirSync` (`withFileTypes`, `recursive`) `mkdirSync` (`recursive`) `rmSync` (`recursive`, `force`) `rmdirSync` `unlinkSync` `renameSync` `copyFileSync` `cpSync` `realpathSync` `mkdtempSync` `accessSync` `constants`; `openSync` `readSync` `fstatSync` `closeSync` (reading only: the file is read whole when opened), and `fs.promises`' `readFile` `writeFile` `appendFile` `mkdir` `readdir` `stat` `lstat` `rm` `rename` `copyFile` `access` `realpath` `cp` |
| `node:path` | `posix` and `win32`, each: `resolve` `normalize` `join` `relative` `dirname` `basename` `extname` `isAbsolute` `parse` `format` `sep` `delimiter` `toNamespacedPath` |
| `node:os` | `platform` `homedir` `tmpdir` `hostname` `arch` `type` `EOL` |
| `node:zlib` | `deflateRawSync` `inflateRawSync` `deflateSync` `inflateSync` `gzipSync` `gunzipSync` `crc32` `constants` (miniz); `zstdDecompressSync` (`dictionary`; zstd's decoder: `types --game`) |
| `node:crypto` | `createHash("sha256")` `randomBytes` `randomUUID` |
| `node:child_process` | `spawnSync` (`cwd`, `env`, `input`, `stdio: "inherit"`, `encoding`) `execFileSync` `spawn` (`detached` with `stdio: "ignore"` only) |
| `node:process`, `process` | `argv` `env` `exit` `exitCode` `cwd` `chdir` `platform` `arch` `pid` `version` `versions` `execPath` `stdout` `stderr` `stdin` `nextTick` `hrtime.bigint` (`on` does nothing) |
| `node:buffer`, `Buffer` | `from` `alloc` `allocUnsafe` `concat` `isBuffer` `isEncoding` `byteLength` `compare`; `toString` and `write` in `utf8`, `hex`, `base64`, `base64url`, `latin1`, `ascii`, `utf16le`; the integer and float reads and writes (`readUIntLE`/`BE`, the 64-bit and `BE` float reads too); `equals` `compare` `copy` `fill` `indexOf` `includes` `slice` `toJSON` |
| `node:url` | `fileURLToPath` `pathToFileURL` |
| `node:util` | `format` `inspect` |
| `node:module` | `createRequire` (a `require` that finds nothing: the game folder has no `node_modules`; `compile.js` looks for oxc-transform with it) `builtinModules` `isBuiltin` |
| globals | `console` `setTimeout` `clearTimeout` `setInterval` `clearInterval` `setImmediate` `queueMicrotask` `TextEncoder` `TextDecoder` |

No `node:net`, `node:vm`, `node:worker_threads` or `node:http`: the fake game (`longshot-mod test`) needs `node:vm`, so
it stays Node's for now (phase 4); the link check is `longshot:host`'s `link` instead.

## The SDK

`nx2/sdk.py` (`make_game.py` `ship_sdk`, at every build) writes the game folder's `sdk/`: `assets/modding/docs/`, the
`docs/user/` pages those link to, `examples/`, `types/` (`longshot.d.ts` and the fake game's `mod-tools/*.d.ts`),
`tools/` (mod-tools' `bin/`, `lib/`, `package.json`), `templates/new-mod/` (from `assets/modding/templates/new-mod/`) and
`sdk.json`. Each Markdown file's relative links are written again for their new place, or to the forge for a page the
SDK does not ship (`tests/test_sdk_ship.py`). `longshot_version.txt` gets `sdk=<version>`. The builder package and the
AppImage carry what it is made of, and a pull request built in the launcher takes its `docs/`.

## Tests

- `tests/test_modtool_cli.py`: the commands against a fake game folder with the SDK installed and a stand-in for the
  running game's bridge (`tests/fake_bridge_game.py`): `run` (and `run --eval`'s `HOS_CONTROL_EVAL=1`), `dev`'s
  reloads, log and `mod_restart` at a `mod.json` change, `test --game`'s run, the npm package's forwarding; `eval`
  (code, `-f FILE`, an error), `restart` (and `--manifest`), `test --live`, `shot`, `press`, `stick`, `sequence`,
  `teleport`, `wait` and `raw` sending the bridge's requests and printing its replies and refusals; `allow` refusing
  with no terminal and with the game running, and at a terminal (a pty) writing the Dev list's entry with the mod's
  safe-tier permissions alone once the id is typed back.
- `tests/test_modtool_shim.py`: the node:* subset against Node, and `host.js`'s `readLine` and `isTTY` the same from a
  pipe under the game and in Node.
- `tests/test_modtool_parity.py`: `lint`, `pack` (the bytes), `types` (and `--game` over a made-up RomFS) and `check`
  of every example, and `check` of broken mods, the same from Node and from the game's QuickJS host. The one line
  meant to differ is the compiler's (`using oxc-transform ...` / `using oxc ... from the game's own compiler`) and
  tsc's (its path: the game runs TypeScript 7's native program).
- `tests/test_control.py` (its `mods` case: `status`'s `modCommands` and `eval`, and the jobs `mod_restart`,
  `mod_test` and `mod_eval` asked, refused with the game's gate, answered once done, let go past their timeout),
  `tests/test_control_mods.py` (the jobs in the mod runtime: `mod_eval` refused by each gate alone, run in the mod's
  own runtime with its grants; `mod_test` live; `mod_restart`) and `tests/test_control_prompts.py` (no command or job
  answers a prompt, grants or accepts): the bridge's side.
