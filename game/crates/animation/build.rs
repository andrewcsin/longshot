//! The animation kernels (`kernels/*.c`, C written from the specs in docs/dev/reference/native-animation/) compiled
//! into this crate, so they reach the game inside `liblongshot_rs.a` with the Rust that calls them.
//!
//! One file a kit ([`KERNELS`]): a piece is dropped by taking its file out of the list (with its module in `src/` and
//! its sites), the others untouched. Clang only ([`clang`]). Plain C (gnu11) that needs no runtime:
//! SSE and AVX intrinsics, MXCSR read and put back. No contraction of products into sums (the specs round each product
//! apart from its sum unless they say "fused"), no strict aliasing (the kernels read guest bytes through casts). x86-64
//! at the level the rest of the game is built for ([`target_cpu`]: x86-64-v3 for a release, this CPU's for a build from
//! source, builder/crates/build-compile/src/toolchain.rs). The rotations, curves and palette kernels answer only where
//! the build has SSE4.1 and FMA (each declines every call otherwise, as its spec says); the world and bone kernels
//! answer in any x86-64 build (their fused steps computed exactly without the instruction). The compiler is the one
//! the builder hands cargo for the game's target (`CC_<target>`, `build-compile`'s `cc_env`), else cc's default if
//! that is clang, else `clang` from PATH ([`clang`]).

/// The kernels, one a kit: the blends and the rotation rows (three entry points), one bone's curves, the skinning
/// palette's loops, the world matrices, the bone matrices.
const KERNELS: &[&str] = &[
    "kernels/anim_rotations.c",
    "kernels/anim_curves.c",
    "kernels/anim_palette.c",
    "kernels/anim_world.c",
    "kernels/anim_bones.c",
];

fn main() {
    refuse_msvc();
    let mut b = cc::Build::new();
    b.std("gnu11").flag("-ffp-contract=off").flag("-fno-strict-aliasing").opt_level(2).warnings(false);
    if std::env::var("CARGO_CFG_TARGET_ARCH").as_deref() == Ok("x86_64") {
        b.flag(format!("-march={}", target_cpu()));
    }
    clang(&mut b);
    b.files(KERNELS);
    // (the interfaces' sizes and offsets, which the Rust side is checked against: src/ffi.rs)
    b.file("kernels/layout.c");
    println!("cargo:rerun-if-changed=kernels");
    b.compile("animation_kernels");
}

/// The CPU level the Rust of the game is built for (its `-Ctarget-cpu`, which build-compile takes from the C's
/// `-march`: `x86-64-v3` for a release, `native` for a build from source, `RX_MARCH`'s level), so the kernels run on
/// every CPU the rest of the game does; `x86-64-v3` when cargo is run without one.
fn target_cpu() -> String {
    println!("cargo:rerun-if-env-changed=CARGO_ENCODED_RUSTFLAGS");
    let flags = std::env::var("CARGO_ENCODED_RUSTFLAGS").unwrap_or_default();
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
    cpu.unwrap_or_else(|| "x86-64-v3".to_string())
}

/// Only clang: the kernels were written and proven with clang (their specs' checks build them with it), and they keep
/// products apart from sums and MXCSR's reads and writes in order by what clang honours (`-ffp-contract=off`, inline
/// asm barriers). Longshot's toolchain is clang on both platforms (tools.lock's llvm-mingw on Windows, clang on Linux).
/// A compiler named for the target (`CC_<target>`, `TARGET_CC`, `CC`) is kept, and refused unless it is clang; with
/// none named, cc's default if it is clang, else `clang` from PATH (a Linux system whose `cc` is GCC), else a clear
/// error.
fn clang(b: &mut cc::Build) {
    let target = std::env::var("TARGET").unwrap_or_default();
    let named = [format!("CC_{target}"), format!("CC_{}", target.replace('-', "_")), "TARGET_CC".into(), "CC".into()];
    for n in &named {
        println!("cargo:rerun-if-env-changed={n}");
    }
    let explicit = named.iter().any(|n| std::env::var_os(n).is_some_and(|v| !v.is_empty()));
    if b.get_compiler().is_like_clang() {
        return;
    }
    if !explicit && runs("clang") {
        b.compiler("clang");
        if b.get_compiler().is_like_clang() {
            return;
        }
    }
    panic!(
        "the animation kernels need clang, not {}: they were written and proven with clang. Longshot builds with \
         clang (tools.lock's llvm-mingw on Windows, clang on Linux): `python -I scripts/dev.py cargo -- ...` gives \
         cargo the right one (docs/dev/setup.md); elsewhere install clang, or set CC_<target> to it",
        b.get_compiler().path().display()
    );
}

/// Whether `cmd --version` runs.
fn runs(cmd: &str) -> bool {
    std::process::Command::new(cmd).arg("--version").output().is_ok_and(|o| o.status.success())
}

/// No build for MSVC: the builder and the game are built for `x86_64-pc-windows-gnullvm` with llvm-mingw, on Windows
/// too.
fn refuse_msvc() {
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("msvc") {
        panic!(
            "the animation kernels need clang, not MSVC's compiler (inline asm, GNU C): Longshot is built for \
             x86_64-pc-windows-gnullvm with tools.lock's llvm-mingw, which `python -I scripts/dev.py cargo -- ...` \
             gives cargo (docs/dev/setup.md, \"Windows\")"
        );
    }
}
