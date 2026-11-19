# A library and a mod that depends on it

Two mods, and the manifests around them that the resolver has to refuse or reorder:

| Folder | Mod | What it is |
|---|---|---|
| [`lib/`](lib) | `local/example-lib` 1.2.0 | A small library: one helper, `count`, in [`src/format.ts`](lib/src/format.ts), exported by its entry. Needs no permission |
| [`dependent/`](dependent) | `local/example-dependent` 1.0.0 | Logs the rupees Link gains and spends. Depends on `"local/example-lib >= 1.1.0"` |
| [`variants/`](variants) | (not mods) | The same manifests changed, for the resolver's cases below |

What it shows:

- **A dependency, at the manifest level.** API 0.1 has no calls between mods (the spec's `mods` namespace comes in M7),
  and the fake game refuses `import "mod:..."`: so the dependent keeps its own copy of `count`, and the dependency only
  decides, before anything runs, whether the dependent loads and that it loads after the library.
- **A version bound.** A dependency takes one operator: `>= 1.1.0` is a lower bound. There is no upper bound in the same
  entry, and an id may not be listed twice, so "1.1 up to but not 2.0" cannot be written yet.
- **What the resolver does with them**, as cases of `tests/mod_vectors/resolve.json` named
  `example lib-and-dependent: ...`, each built from these files:

  | Case | Files | Result |
  |---|---|---|
  | the list names the dependent first | `lib`, `dependent` | the library loads first, then the dependent |
  | a library older than the range | [`lib-1.0.0`](variants/lib-1.0.0.json), `dependent` | the dependent is off: `dependency-version` |
  | the list pins the library to 1.0.0 | `lib`, `lib-1.0.0`, `dependent` | the same: a pin is kept |
  | no library installed / the library off | `dependent` | off: `dependency-missing` / `dependency-disabled` |
  | an optional dependency | [`dependent-optional`](variants/dependent-optional.json) (`? local/example-lib >= 1.1.0`) | loads without the library; with it, after it; with 1.0.0, off (`dependency-version`) |
  | an incompatible pair | [`rival`](variants/rival.json) (`! local/example-lib`), `lib`, `dependent` | the rival is off (`incompatible`); the other two load |
  | a cycle | [`lib-cyclic`](variants/lib-cyclic.json) (needs the dependent), `dependent` | both off: `cycle` |
  | the cycle broken with `~` | [`lib-unordered`](variants/lib-unordered.json) (`~ local/example-dependent`), `dependent` | both load, the library first |

- **Two TypeScript modules, one import.** The library's entry imports `./format.js`: the name of the file the build
  makes from `src/format.ts`, as the game will find it. Its tests import the helper the same way
  (`../src/format.js`).
- **Packing.** `tests/test_mod_examples.py` packs `lib/` and `dependent/` into `.lsmod` archives with Python's zipfile,
  holding what `longshot-mod pack` puts in (`mod.json`, `dist/`, the README; not `src/`, tests or the npm and
  TypeScript files), as [packages.md](../../../docs/modding/packages.md#making-a-package) shows, and checks that Longshot's archive reader
  takes them (and its manifest reader their `mod.json`), and refuses a copy with a `..` name or a name twice. It also
  checks that the resolve cases use exactly these files.

The tests in the fake game: the library says it is ready, needs no permission, and `count` picks the word; the dependent
runs alone (the fake game does not resolve dependencies), logs each gain and spend once, starts again after the title
screen, shows why it `requires` `player.state.rupees` (without it the rupees read null), and leaves the wallet out of
its line on a build without `player.state.maxRupees` (a feature of its own, which the game does not read yet).

Both mods are TypeScript (`src/`, `test/*.test.ts`, `tsconfig.json`, `typescript` in their devDependencies). Their
`dist/` is committed, built from `src/` (each file's first line says so), because the package check packs it with no
compiler there; after changing `src/`, run `npm run build` in that mod's folder and commit `dist/` with it.

Run the tests in each mod's folder after `npm install` (`npm test`; `npm run check` for the types), or from the root of a
Longshot checkout with no install, on Node 22.13 or later, one mod at a time:

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/lib-and-dependent/lib
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/lib-and-dependent/dependent
```

and the manifest and package checks (they need a C compiler):

```sh
python -I tests/test_mod_manifest.py --cc gcc
python -I tests/test_mod_examples.py --cc gcc
```
