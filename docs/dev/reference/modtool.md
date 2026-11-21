# The mod tool: `longshot mod`

The game exe's command line for mod authors and their coding agents ([the commands](../../modding/tools.md#the-games-own-commands-longshot-mod),
[making mods with an agent](../../modding/agents.md)). `host/hos_main.c` hands `mod`, `--version` and `--help` to
`host/modtool/` first in both mains, before the broker, the crash window's helper, the settings or the sandbox: nothing
of the game starts.

## How it runs

- `host/modtool/modtool.c` runs `<game>/sdk/tools/lib/game-cli.js`'s `main(argv)` in QuickJS-ng (the game's own,
  `third_party/quickjs-ng`), with a module loader for files, `node:*` and `longshot:*`, and a loop for promise jobs and
  timers. `LONGSHOT_SDK=<folder>` runs another SDK's tools (the tests use it).
- `host/modtool/shim.js` (embedded with `#embed`) makes the `node:*` modules out of `longshot:native`;
  `host/modtool/natives.c` is that module: files, the process, a socket client, processes, deflate, SHA-256.
- `longshot:host` is the game's own parts: `version()`, `gameDir()` (the exe's folder, or its parent when the exe is
  in `bin/` beside `image.bin`, as `host/hos_paths.h`), `exePath()`, `transform(source, file)` (the game's TypeScript
  compiler, `host/ts`, when the build links it), `tsVersion()` and `manifest(text)` (`host/mod_manifest.c`).
- The JavaScript is mod-tools' (`modapi/packages/mod-tools/lib/`): `game-cli.js` (the commands), `game-find.js`
  (finding the game and its paths), `control-client.js` (the control bridge's client) and `host.js`, which takes
  `host-game.js` under the game and `host-node.js` in Node. The npm `longshot-mod` forwards the same commands to the game
  and runs them in Node when there is none.
- Windows: the release game is GUI-subsystem. For these commands its standard handles are kept when the caller gave
  some (a pipe, a file); else it attaches to the parent's console, else makes one. A console shell does not wait for a
  GUI program: run it with its output piped or redirected (as an agent's tool does), or `start /wait`.

## The node:* subset

Only these exist; a module or member not listed is missing (an import of one fails with the list's name).
`tests/test_modtool_shim.py` runs `tests/modtool_shim_fixture.js` in Node and in the game's QuickJS and wants the same
results.

| Module | Members |
|---|---|
| `node:fs` | `readFileSync` `writeFileSync` `appendFileSync` `existsSync` `statSync` `lstatSync` `readdirSync` (`withFileTypes`, `recursive`) `mkdirSync` (`recursive`) `rmSync` (`recursive`, `force`) `rmdirSync` `unlinkSync` `renameSync` `copyFileSync` `cpSync` `realpathSync` `mkdtempSync` `accessSync` `constants`, and `fs.promises`' `readFile` `writeFile` `appendFile` `mkdir` `readdir` `stat` `lstat` `rm` `rename` `copyFile` `access` `realpath` `cp` |
| `node:path` | `posix` and `win32`, each: `resolve` `normalize` `join` `relative` `dirname` `basename` `extname` `isAbsolute` `parse` `format` `sep` `delimiter` `toNamespacedPath` |
| `node:os` | `platform` `homedir` `tmpdir` `hostname` `arch` `type` `EOL` |
| `node:zlib` | `deflateRawSync` `inflateRawSync` `deflateSync` `inflateSync` `gzipSync` `gunzipSync` `crc32` `constants` (miniz) |
| `node:crypto` | `createHash("sha256")` `randomBytes` `randomUUID` |
| `node:child_process` | `spawnSync` (`cwd`, `env`, `input`, `stdio: "inherit"`, `encoding`) `execFileSync` `spawn` (`detached` with `stdio: "ignore"` only) |
| `node:process`, `process` | `argv` `env` `exit` `exitCode` `cwd` `chdir` `platform` `arch` `pid` `version` `versions` `execPath` `stdout` `stderr` `stdin` `nextTick` `hrtime.bigint` (`on` does nothing) |
| `node:buffer`, `Buffer` | `from` `alloc` `allocUnsafe` `concat` `isBuffer` `isEncoding` `byteLength` `compare`; `toString` and `write` in `utf8`, `hex`, `base64`, `base64url`, `latin1`, `ascii`, `utf16le`; the integer and float reads and writes; `equals` `compare` `copy` `fill` `indexOf` `includes` `slice` `toJSON` |
| `node:url` | `fileURLToPath` `pathToFileURL` |
| `node:util` | `format` `inspect` |
| globals | `console` `setTimeout` `clearTimeout` `setInterval` `clearInterval` `setImmediate` `queueMicrotask` `TextEncoder` `TextDecoder` |

No `node:net`, `node:vm`, `node:worker_threads` or `node:http`: the fake game (`longshot-mod test`) and the link check
need `node:vm`, so they stay Node's for now.

## The SDK

`nx2/sdk.py` (`make_game.py` `ship_sdk`, at every build) writes the game folder's `sdk/`: `docs/modding/`, the
`docs/user/` pages those link to, `examples/`, `types/` (`longshot.d.ts` and the fake game's `mod-tools/*.d.ts`),
`tools/` (mod-tools' `bin/`, `lib/`, `package.json`), `templates/new-mod/` (from `modapi/templates/new-mod/`) and
`sdk.json`. Each Markdown file's relative links are written again for their new place, or to the forge for a page the
SDK does not ship (`tests/test_sdk_ship.py`). `longshot_version.txt` gets `sdk=<version>`. The builder package and the
AppImage carry what it is made of, and a pull request built in the launcher takes its `docs/`.

## Tests

- `tests/test_modtool_cli.py`: the commands against a fake game folder with the SDK installed and a stand-in for the
  running game's bridge (`tests/fake_bridge_game.py`), and the npm package's forwarding.
- `tests/test_modtool_shim.py`: the node:* subset against Node.
- `tests/test_control.py` (its `mods` case) and `tests/test_control_prompts.py`: the bridge's side.
