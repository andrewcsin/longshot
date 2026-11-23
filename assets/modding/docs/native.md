# Native source mods

> **Preview (API 0.1, native API 1.2, milestone M11 of the
> [Plan](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Plan)).** Built and checked without the game;
> not yet played. The design is the [Modding API Spec](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Spec),
> section 8.6.

A native source mod ships **C or C++ sources**, and the player's own build compiles them, with the compiler and flags that
build the game, into a library of the mod's own beside the game. Because the player builds it, one mod works on Windows
and Linux alike. It is the unsafe tier's strongest step: **the code runs as the player**, with everything they can do on
their PC. Use it only for what the [script API](scripting.md) and the [unsafe tier](unsafe.md) cannot do: a fast
algorithm, a library written in C, a hook whose work cannot wait for the next frame.

## For players

A native mod is marked **Unsafe, native code** in the Mods tab (its line on the list says "unsafe"). It is off when it is found; turning it on shows its warning:

> This mod brings native code: C or C++ that the build compiles on this PC and the game runs. It runs as you, with full
> access to your PC: your files, your network, your other programs, and the game. Longshot cannot check, limit or stop
> it. Only a mod whose source you trust is safe: read its native folder, or trust its author.

Accepting it keeps a hash of its code in `mods.json`; a changed source asks again. Its code is compiled at the next
**Rebuild for mods** (seconds a mod: the game itself is not compiled again). A mod whose code does not compile is left
out alone, and the Mods tab shows the compiler's first error lines; the other mods are built. Turning a native mod off in
the game stops its code from being called at once.

A native mod may come as a folder or packed (a `.lsmod`, or a `.zip` with `mod.json` at its root). Its code's hash is the
same either way, so one you accepted as a folder stays accepted when you install it packed. A packed native mod's code
starts once its package is unpacked for the game, after its script's permissions are granted.

Its time shows in the mod inspector (F8): each native mod's main-thread time in the last frame, over a second and the
most, and its hook sites' time and count.

## For authors

```
my-mod/
  mod.json
  src/main.ts        (optional: its script)
  native/
    hello.c          (any .c, .cc, .cpp, .cxx and headers; vendored code is fine)
```

```json
{ "id": "me/my-mod", "version": "1.0.0", "api": "0.1", "runtime": "js", "entry": "src/main.ts",
  "permissions": ["native"], "requires": ["native.call"], "native": { "entry": "hello.c", "std": "c17" } }
```

- `native.entry`: the source that holds `LSN_MOD_MAIN`. Every C and C++ source of `native/` is compiled.
- `native.std`: `c11`, `c17`, `c23`, `c++17`, `c++20` or `c++23`, the entry's language (the other language's files get
  `c17` or `c++20`).
- A package (`.lsmod`) holds the same files at its root. The build extracts `native/`, `sites.toml` and `mod.json` from it
  into its work folder and compiles them there; names starting with `.` (an editor's files) are left out of the code, as in
  a folder. The folder at `<owner>/<name>/` of the same id wins over a package; with no folder there, a folder and a package of one id load neither; two packages of one id with native code are both left out.
- The only include path is [`longshot_native.h`](../../../host/modapi/native/longshot_native.h) and your own `native/` folder.
  Nothing else of Longshot is linked: everything you call is in the table the game hands your entry. The library exports
  `lsn_mod_main` alone (`-fvisibility=hidden`); an undefined symbol fails the link.
- Every file of `native/` is your mod's code and is in its hash, whatever it is, but for names starting with `.` (an
  editor's files). A mod is never accepted, so never built, when `native/` has no file at all, is more than 8 folders deep
  or holds more than 1024 files, or when a name in it is not UTF-8 text or holds a tab or a line break.

```c
#include "longshot_native.h"

static LsnStatus add(void *user, const LsnValue *args, uint32_t n, LsnValue *out) {
    if (n != 2 || args[0].type != LSN_NUMBER || args[1].type != LSN_NUMBER) return LSN_E_FAILED;
    out->type = LSN_NUMBER, out->u.n = args[0].u.n + args[1].u.n;
    return LSN_OK;
}

LSN_MOD_MAIN(api, self) {
    api->log(self, LSN_LOG_INFO, "hello");
    return api->export_fn(self, "add", add, NULL);
}
```

```ts
import { call } from "longshot/native";
call("add", [2, 3]);   // 5
```

The table (`LsnApi`, version 1.2): `mod_id`, `mod_dir`, `log`; `on_frame`, `on_update`, `on_shutdown`; `export_fn` (the
script's `call`); `listen_site` (a named site of the game's table), `listen_own_site` (a site of your `sites.toml`,
[the unsafe tier](unsafe.md)), with `site_name`, `site_reg`, `site_nargs`, `site_arg`, `site_writable`, `site_set_arg`,
`site_answer`; `mem_read`, `mem_write`; `setting_json`; since 1.1, `storage_get` and `storage_set`; and, since 1.2,
`call_caller`. The header says
each one's rules. The ones that matter most:

- Register everything inside the entry. Frame, update and exported functions run on the game's main thread.
- A site callback runs inline, on whatever thread reached the site: be quick and thread-safe. Only at a serial site
  reached on the main thread may it change arguments or answer (`site_writable`): one of your own `sites.toml`, or a named
  site where your mod is the one answerer. A named site takes several listeners: Longshot's own callback first, then the
  game services', then the native mods in load order. The first of them that may answer does (Longshot's own callback,
  where the site has one); a later mod there only reads, and the log and the Mods tab say which site and who answers.
  `site_nargs` and `site_arg` give a named site's arguments by its table's `args` too. A `replace` site is read-only to a
  listener (its callback does the instruction's work). Every named site of today's table is a worker site, so there a
  native listener reads.
- Nothing can stop native code. The game times each callback and warns in the log, naming your mod, past 5 ms a
  callback or 2 ms a frame.
- Values to and from the script are JSON's plain data without objects: null, booleans, numbers, strings and arrays (16
  arguments, 8 arrays deep, 256 KB of result).
- A mod that depends on yours calls your functions as `call("me/my-mod:add", [...])`, but only when the player granted
  it the permission `native` too: your code runs as the player, and the player accepted it for your mod, not for every
  mod that names it. Without it the call throws `PermissionError` (permission `native`) and your code is not called.
  Inside an exported function, `call_caller(self)` (1.2) is the calling mod's id: compare it with `mod_id(self)` to keep
  a function, or all of them, to your own script. Treat another mod's arguments as you would any input from outside.
- Storage (1.1): `storage_get(self, scope, key, out, cap, &need)` and `storage_set(self, scope, key, json)` read and write
  your mod's [storage](storage.md) as JSON text, in the scope `LSN_STORAGE_GLOBAL`, `LSN_STORAGE_PROFILE` or
  `LSN_STORAGE_SAVE`. It is the same data your script's `longshot/storage` has, with the same quotas, and it needs
  `"storage"` in your permissions (`LSN_E_DENIED` without). A key is 1 to 256 bytes; a value any JSON of at most 1 MiB;
  `NULL` or `"null"` takes the key out. `LSN_E_LIMIT` past a quota (nothing changed) or for a buffer too small (`need`
  says how large), `LSN_E_NEWER` when a newer version of your mod wrote that scope.

```c
char buf[256];
size_t need = 0;
if (api->storage_get(self, LSN_STORAGE_GLOBAL, "runs", buf, sizeof buf, &need) != LSN_OK) strcpy(buf, "0");
snprintf(buf, sizeof buf, "%d", atoi(buf) + 1);
api->storage_set(self, LSN_STORAGE_GLOBAL, "runs", buf);
```

**Versions.** The game loads a mod built for its major version and its minor or an older one, and refuses one built for a
newer minor ("it needs a newer Longshot") before your code sees the table. A minor only adds members at the table's end:
`LSN_HAS(api, storage_get)` says whether the game you run in has one. A mod built with the 1.1 header needs a 1.1 game;
build against an older header to run on older games. Besides storage, 1.1 is where named sites came to work as above
(listeners after Longshot's own callback, one answerer, `site_arg` by the table's `args`); no game with the 1.0 table
shipped, so a 1.0 mod sees them the same way.

Test your script without the game: the fake game's `game.native.register("add", (a, b) => a + b)` stands in for the C.
Compile your C as the build does: `python -I nx2/native_mods.py <your mod folder or .lsmod> --out <folder>`. The example is
[native-hello](../examples/native-hello).
