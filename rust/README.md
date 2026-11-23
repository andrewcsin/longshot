# rust/: the builder

Longshot's builder: `longshot-build`, which turns a player's own dump into a game folder, and `longshot-lift`, the
lifter's own command for developers. How it works is written in
[docs/dev/reference/builder.md](../docs/dev/reference/builder.md) (its crates in [the parts](../docs/dev/reference/builder.md#the-parts));
how to run it, its switches, its times and its errors in [docs/dev/reference/build.md](../docs/dev/reference/build.md);
what it tells a launcher in [docs/dev/reference/build-events.md](../docs/dev/reference/build-events.md).

```
cargo build --release                  # target/release/longshot-build, longshot-lift
```

Its checks: [building and checking the builder](../docs/dev/reference/builder.md#building-and-checking-the-builder).

## The crates

Each has a README: what it does, its main parts, what it uses, the rules it keeps and its tests.

| Crate | What |
|---|---|
| [a64](crates/a64/README.md) | The decoder: an instruction word to a typed `Insn` |
| [image](crates/image/README.md) | The game's image as the lift reads it (`image.bin`, `image.json`) |
| [plan](crates/plan/README.md) | The lift plan: the functions, jump tables, PLT stubs and setjmp owners discovery found |
| [cfg](crates/cfg/README.md) | Discovery: the functions and their control flow, from the image alone |
| [sites](crates/sites/README.md) | The hook sites: the tables read, each site found once and placed |
| [edits](crates/edits/README.md) | Every change Longshot makes to the game's functions, as mid IR edits |
| [mir](crates/mir/README.md) | The mid IR: a function's blocks of typed SSA values over guest state |
| [sem](crates/sem/README.md) | Each instruction's semantics, from the Arm ARM, as mid IR |
| [passes](crates/passes/README.md) | Mid IR passes: shared page marks, the state simplified, big functions split |
| [llvm](crates/llvm/README.md) | The LLVM IR writer |
| [profile](crates/profile/README.md) | The guest profile, keyed by the guest code |
| [lift](crates/lift/README.md) | The function builder, and the whole lift to gen/ with its cache |
| [game-files](crates/game-files/README.md) | The read stage: the .nup, the romfs index, the code modules, the checks, the mods' ExeFS patches |
| [image-build](crates/image-build/README.md) | The image: the modules laid out, patched, relocated and bound |
| [build-core](crates/build-core/README.md) | What every stage shares: the events, errors, jobs, the memory gate, files, keys, the lock |
| [build-compile](crates/build-compile/README.md) | The compile: units, keys, the object store, the scheduler, the links |
| [build-assets](crates/build-assets/README.md) | The finish's assets: texts, button prompts, shader list, pipeline lists, icons |
| [build-driver](crates/build-driver/README.md) | The driver: the stages in order, the work folder, the stores, the game folder |
| [longshot-build](crates/longshot-build/README.md) | The command the launcher runs |
| [longshot-lift](crates/longshot-lift/README.md) | The lifter's own command, for developers |
| [synthetic-game](crates/synthetic-game/README.md) | The builder end to end on a synthetic game |
| [rt](rt/README.md) | The runtime (C) the lifted code and the host share |

How they depend on each other, from the Cargo.toml files: an arrow goes from a crate to one it uses. An edge that a
longer path already gives is left out (each README lists every direct dependency); the dashed edges are a test's.

```mermaid
graph TD
    subgraph commands
        longshot_build[longshot-build]
        longshot_lift[longshot-lift]
    end
    subgraph tests
        synthetic_game[synthetic-game]
    end
    subgraph builder
        build_driver[build-driver]
        build_compile[build-compile]
        build_assets[build-assets]
        game_files[game-files]
        build_core[build-core]
    end
    subgraph lifter
        lift
        image_build[image-build]
        edits
        sites
        cfg
        sem
        passes
        llvm
        mir
        plan
        profile
        image
        a64
    end

    longshot_build --> build_driver
    longshot_lift --> lift
    synthetic_game -.-> build_driver
    synthetic_game -.->|testkit| game_files

    build_driver --> build_assets
    build_driver --> build_compile
    build_driver --> image_build
    build_driver --> lift
    build_assets --> build_core
    build_compile --> build_core
    image_build --> game_files
    game_files --> build_core
    game_files --> sites

    lift --> build_core
    lift --> cfg
    lift --> edits
    lift --> sem
    lift --> passes
    lift --> llvm
    edits --> sites
    edits --> mir
    sites --> a64
    sites --> image
    sites --> plan
    cfg --> a64
    cfg --> image
    cfg --> plan
    sem --> a64
    sem --> mir
    passes --> mir
    llvm --> mir
    llvm --> profile
```

Nothing in `rust/` holds or is made from the game.
