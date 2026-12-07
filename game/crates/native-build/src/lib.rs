//! What the native areas' build scripts share (`game/crates/<area>/build.rs`): the C compiler their kernels are built
//! with and the CPU level they are built for. A build-dependency of each area crate; nothing of it reaches the game.
//!
//! **The compiler.** The kernels are proven exact as clang builds them: they change the x86 float environment
//! (flush-to-zero, the exception flags they read back) around their float work with intrinsics, and the order clang
//! keeps there is part of the proof. So they are built with clang whatever compiler the rest of the build uses
//! ([`use_clang`]): the one cargo is given for the target when it is clang, else the clang the game's build needs
//! anyway (it compiles the renderer with clang++; builder/crates/build-compile/src/toolchain.rs finds it the same way:
//! `LONGSHOT_MINGW`'s for a Windows game, `LONGSHOT_LLVM`'s `bin`, `EMSDK`'s `upstream/bin`, the PATH's). Only the
//! kernels take it: the rest of the build keeps the compiler it was given, GCC included.
//!
//! **The CPU level.** The level the Rust of the game is built for ([`target_cpu`]: `x86-64-v3` for a release, this
//! CPU's for a build from source), so the kernels run on every CPU the rest of the game does; the target's baseline
//! when cargo is run without one (a crate's own `cargo test`), so its tests run on any x86-64 PC. A kernel that needs
//! more than the baseline is built for that level under a name of its own and called only after the CPU is checked.

use std::path::PathBuf;

/// The CPU level the Rust of the game is built for (its `-Ctarget-cpu`, which build-compile takes from the C's
/// `-march`: `x86-64-v3` for a release, `native` for a build from source, `RX_MARCH`'s level); none when cargo is run
/// without one, and then the kernels are built for the target's baseline.
pub fn target_cpu() -> Option<String> {
    println!("cargo:rerun-if-env-changed=CARGO_ENCODED_RUSTFLAGS");
    cpu_of(&std::env::var("CARGO_ENCODED_RUSTFLAGS").unwrap_or_default())
}

fn cpu_of(flags: &str) -> Option<String> {
    let mut words = flags.split('\x1f');
    let mut cpu = None;
    while let Some(w) = words.next() {
        if let Some(v) = w.strip_prefix("-Ctarget-cpu=") {
            cpu = Some(v.to_string());
        } else if w == "-C"
            && let Some(v) = words.next().and_then(|n| n.strip_prefix("target-cpu="))
        {
            cpu = Some(v.to_string());
        }
    }
    cpu
}

/// `-march=` the game's level ([`target_cpu`]) on an x86-64 build that was given one; nothing otherwise (the target's
/// baseline).
pub fn at_game_level(b: &mut cc::Build) {
    if std::env::var("CARGO_CFG_TARGET_ARCH").as_deref() == Ok("x86_64")
        && let Some(cpu) = target_cpu()
    {
        b.flag(format!("-march={cpu}"));
    }
}

/// `b` built with clang: the compiler cargo is given for the target when it is clang, else the game's build's clang
/// (the crate's docs). Stops the build, naming `area` and where clang was looked for, only where the game's build
/// would stop too (no clang at all: build-compile's `compiler_missing`), or for MSVC ([`refuse_msvc`]).
pub fn use_clang(b: &mut cc::Build, area: &str) {
    refuse_msvc(area);
    if b.try_get_compiler().is_ok_and(|t| t.is_like_clang()) {
        return;
    }
    let looked = clang_places();
    if let Some(clang) = looked.iter().find(|p| p.is_file()).cloned().or_else(|| on_path("clang")) {
        println!(
            "cargo:warning={area}: the kernels are built with {} (the C compiler given for the rest is not clang)",
            clang.display()
        );
        b.compiler(clang);
        return;
    }
    panic!(
        "{area}'s kernels need clang, and none was found (looked in {} and the PATH): Longshot's build needs it too \
         (docs/dev/setup.md); `python -I scripts/dev.py cargo -- ...` gives cargo tools.lock's",
        looked.iter().map(|p| p.display().to_string()).collect::<Vec<_>>().join(", ")
    );
}

/// The clangs the game's build would take before the PATH's, in its order (build-compile's toolchain.rs `find`).
fn clang_places() -> Vec<PathBuf> {
    let exe = if cfg!(windows) { "clang.exe" } else { "clang" };
    let windows_game = std::env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("windows");
    let mut places = Vec::new();
    for (var, sub) in [("LONGSHOT_MINGW", "bin"), ("LONGSHOT_LLVM", "bin"), ("EMSDK", "upstream/bin")] {
        println!("cargo:rerun-if-env-changed={var}");
        if var == "LONGSHOT_MINGW" && !windows_game {
            continue;
        }
        if let Some(dir) = std::env::var_os(var) {
            places.push(PathBuf::from(dir).join(sub).join(exe));
        }
    }
    places
}

fn on_path(tool: &str) -> Option<PathBuf> {
    let exts: &[&str] = if cfg!(windows) { &[".exe", ""] } else { &[""] };
    std::env::split_paths(&std::env::var_os("PATH")?)
        .flat_map(|d| exts.iter().map(move |e| d.join(format!("{tool}{e}"))))
        .find(|p| p.is_file())
}

/// No build for MSVC: the builder and the game are built for `x86_64-pc-windows-gnullvm` with llvm-mingw, on Windows
/// too.
pub fn refuse_msvc(area: &str) {
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("msvc") {
        panic!(
            "{area}'s kernels need clang, not MSVC's compiler: Longshot is built for x86_64-pc-windows-gnullvm with \
             tools.lock's llvm-mingw, which `python -I scripts/dev.py cargo -- ...` gives cargo (docs/dev/setup.md, \
             \"Windows\")"
        );
    }
}

#[cfg(test)]
mod tests {
    use super::cpu_of;

    #[test]
    fn the_level_is_the_last_target_cpu_given_in_either_spelling() {
        assert_eq!(cpu_of(""), None);
        assert_eq!(cpu_of("-Copt-level=3"), None);
        assert_eq!(cpu_of("-Ctarget-cpu=x86-64-v3"), Some("x86-64-v3".into()));
        assert_eq!(cpu_of("-C\x1ftarget-cpu=native"), Some("native".into()));
        assert_eq!(cpu_of("-Ctarget-cpu=x86-64\x1f-C\x1ftarget-cpu=znver3"), Some("znver3".into()));
    }
}
