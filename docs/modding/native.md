# Native source mods

> **Preview (API 0.1, native API 1.0, milestone M11 of the
> [Plan](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Plan)).** Built and checked without the game;
> not yet played. The design is the [Modding API Spec](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Spec),
> section 8.6.

A native source mod ships **C or C++ sources**, and the player's own build compiles them, with the compiler and flags that
build the game, into a library of the mod's own beside the game. Because the player builds it, one mod works on Windows
and Linux alike. It is the unsafe tier's strongest step: **the code runs as the player**, with everything they can do on
their PC. Use it only for what the [script API](scripting.md) and the [unsafe tier](unsafe.md) cannot do: a fast
algorithm, a library written in C, a hook whose work cannot wait for the next frame.

## For players

A native mod is marked **Unsafe, native code** in the Mods tab. It is off when it is found; turning it on shows its warning:

> This mod brings native code: C or C++ that the build compiles on this PC and the game runs. It runs as you, with full
> access to your PC: your files, your network, your other programs, and the game. Longshot cannot check, limit or stop
> it. Only a mod whose source you trust is safe.

Accepting it keeps a hash of its code in `mods.json`; a changed source asks again. Its code is compiled at the next
**Rebuild for mods** (seconds a mod: the game itself is not compiled again). A mod whose code does not compile is left
out alone, and the Mods tab shows the compiler's first error lines; the other mods are built. Turning a native mod off in
the game stops its code from being called at once.

## For authors

```
my-mod/
  mod.json
  main.js            (optional: its script)
  native/
    hello.c          (any .c, .cc, .cpp, .cxx and headers; vendored code is fine)
```

```json
{ "id": "me/my-mod", "version": "1.0.0", "api": "0.1", "runtime": "js", "entry": "main.js",
  "permissions": ["native"], "native": { "entry": "hello.c", "std": "c17" } }
```

- `native.entry`: the source that holds `LSN_MOD_MAIN`. Every C and C++ source of `native/` is compiled.
- `native.std`: `c11`, `c17`, `c23`, `c++17`, `c++20` or `c++23`, the entry's language (the other language's files get
  `c17` or `c++20`).
- The only include path is [`longshot_native.h`](../../modapi/native/longshot_native.h) and your own `native/` folder.
  Nothing else of Longshot is linked: everything you call is in the table the game hands your entry. The library exports
  `lsn_mod_main` alone (`-fvisibility=hidden`); an undefined symbol fails the link.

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

```js
import { call } from "longshot/native";
call("add", [2, 3]);   // 5
```

The table (`LsnApi`, version 1.0): `mod_id`, `mod_dir`, `log`; `on_frame`, `on_update`, `on_shutdown`; `export_fn` (the
script's `call`); `listen_site` (a named site of the game's table), `listen_own_site` (a site of your `sites.toml`,
[the unsafe tier](unsafe.md)), with `site_name`, `site_reg`, `site_nargs`, `site_arg`, `site_writable`, `site_set_arg`,
`site_answer`; `mem_read`, `mem_write`; `setting_json`. The header says each one's rules. The ones that matter most:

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
- A mod that depends on yours calls your functions as `call("me/my-mod:add", [...])`.

Test your script without the game: the fake game's `game.native.register("add", (a, b) => a + b)` stands in for the C.
Compile your C as the build does: `python -I nx2/native_mods.py <your mod folder> --out <folder>`. The example is
[native-hello](../../modapi/examples/native-hello).
