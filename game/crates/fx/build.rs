//! The effect area's kernels (`kernels/*.c`, C written from the specs in docs/dev/reference/native-fx/) compiled into
//! this crate, so they reach the game inside `liblongshot_rs.a` with the Rust that calls them.
//!
//! One file a kernel: `reverb_kernel.c` (the reverb) and `fxt_kernels.c` (the emitter axes and the angle fraction).
//! Clang only ([`refuse_other_than_clang`]). Plain C (gnu11) that needs no runtime but the C library: SSE / AVX
//! intrinsics where the build has them, the x86 float environment set and restored around the float work. No
//! contraction of products into sums (the specs say where an operation is fused), no strict aliasing (the kernels read
//! guest bytes through casts). x86-64 at the level the rest of the game is built for ([`target_cpu`]: x86-64-v3 for a
//! release, this CPU's for a build from source, builder/crates/build-compile/src/toolchain.rs). The reverb's kernel
//! needs AVX2 and FMA: below x86-64-v3 it declines every call and the lifted routine runs. The compiler is the one the
//! builder hands cargo for the game's target (`CC_<target>`, `build-compile`'s `cc_env`), else cc's default.

fn main() {
    refuse_msvc();
    let mut b = cc::Build::new();
    b.std("gnu11").flag("-ffp-contract=off").flag("-fno-strict-aliasing").opt_level(2).warnings(false);
    if std::env::var("CARGO_CFG_TARGET_ARCH").as_deref() == Ok("x86_64") {
        b.flag(format!("-march={}", target_cpu()));
    }
    refuse_other_than_clang(&b);
    b.file("kernels/reverb_kernel.c");
    b.file("kernels/fxt_kernels.c");
    // (the interface's sizes and offsets, which the Rust side is checked against: src/ffi.rs)
    b.file("kernels/layout.c");
    println!("cargo:rerun-if-changed=kernels");
    b.compile("fx_kernels");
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

/// Only clang: the kernels change the x86 float environment (flush-to-zero, and the exception flags they read back)
/// around their float operations with intrinsics, and are proven exact as clang compiles them. Longshot's toolchain is
/// clang on both platforms (tools.lock's llvm-mingw on Windows, clang on Linux), so a build with any other compiler is
/// a mistake.
fn refuse_other_than_clang(b: &cc::Build) {
    let cc = b.get_compiler();
    if !cc.is_like_clang() {
        panic!(
            "the effect area's kernels need clang, not {}: they change the x86 float environment around their float \
             operations and are proven exact as clang builds them. Longshot builds with clang (tools.lock's \
             llvm-mingw on Windows, clang on Linux): `python -I scripts/dev.py cargo -- ...` gives cargo the right one \
             (docs/dev/setup.md); elsewhere set CC_<target> to clang",
            cc.path().display()
        );
    }
}

/// No build for MSVC: the builder and the game are built for `x86_64-pc-windows-gnullvm` with llvm-mingw, on Windows too.
fn refuse_msvc() {
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("msvc") {
        panic!(
            "the effect area's kernels need clang, not MSVC's compiler (GNU C): Longshot is built for \
             x86_64-pc-windows-gnullvm with tools.lock's llvm-mingw, which `python -I scripts/dev.py cargo -- ...` \
             gives cargo (docs/dev/setup.md, \"Windows\")"
        );
    }
}
