//! The effect area's kernels (`kernels/*.c`, C written from the specs in docs/dev/reference/native-fx/) compiled into
//! this crate, so they reach the game inside `liblongshot_rs.a` with the Rust that calls them.
//!
//! One file a kernel: `reverb_kernel.c` (the reverb) and `fxt_kernels.c` (the emitter axes and the angle fraction).
//! Clang only ([`use_clang`]). Plain C (gnu11) that needs no runtime but the C library: SSE / AVX intrinsics where the
//! build has them, the x86 float environment set and restored around the float work. No contraction of products into
//! sums (the specs say where an operation is fused), no strict aliasing (the kernels read guest bytes through casts).
//! The trigger kernels at the level the rest of the game is built for ([`target_cpu`]: x86-64-v3 for a release, this
//! CPU's for a build from source, builder/crates/build-compile/src/toolchain.rs; the target's baseline when cargo is
//! run without one). The reverb's kernel works with AVX2 and FMA only: it is built for x86-64-v3 under a name of its
//! own and called only on a CPU that has both (src/ffi.rs); on any other every reverb call runs lifted.

fn main() {
    refuse_msvc();
    let x86 = std::env::var("CARGO_CFG_TARGET_ARCH").as_deref() == Ok("x86_64");
    let cpu = target_cpu();
    // (the trigger kernels and the layout at the game's level: their plain forms are exact at every level)
    let mut b = base();
    if x86 && let Some(cpu) = &cpu {
        b.flag(format!("-march={cpu}"));
    }
    b.file("kernels/fxt_kernels.c");
    // (the interface's sizes and offsets, which the Rust side is checked against: src/ffi.rs)
    b.file("kernels/layout.c");
    b.compile("fx_kernels");
    // (the reverb's kernel does its work with AVX2 and FMA only: built for x86-64-v3 whatever the game's level, under a
    // name of its own, and called only on a CPU that has both (src/ffi.rs, reverb_fast))
    if x86 {
        let mut r = base();
        r.flag("-march=x86-64-v3").define("reverb_process", "fx_reverb_process_v3");
        r.file("kernels/reverb_kernel.c");
        r.compile("fx_reverb_v3");
    }
    println!("cargo:rerun-if-changed=kernels");
}

/// A build of the kernels' C: clang, gnu11, no contraction of products into sums, no strict aliasing, -O2.
fn base() -> cc::Build {
    let mut b = cc::Build::new();
    b.std("gnu11").flag("-ffp-contract=off").flag("-fno-strict-aliasing").opt_level(2).warnings(false);
    use_clang(&mut b);
    b
}

/// The CPU level the Rust of the game is built for (its `-Ctarget-cpu`, which build-compile takes from the C's
/// `-march`: `x86-64-v3` for a release, `native` for a build from source, `RX_MARCH`'s level), so the kernels run on
/// every CPU the rest of the game does; none (the target's baseline) when cargo is run without one.
fn target_cpu() -> Option<String> {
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
    cpu
}

/// Only clang: the kernels change the x86 float environment (flush-to-zero, and the exception flags they read back)
/// around their float operations with intrinsics, and are proven exact as clang compiles them. Longshot's toolchain is
/// clang on both platforms (tools.lock's llvm-mingw on Windows, clang on Linux). The compiler cargo is given for the
/// target (`CC_<target>`, `TARGET_CC`, `CC`) is taken when it is clang; when none was given and the default is another
/// (GCC as `cc` on a Linux PC), `clang` from PATH is taken; otherwise the build stops, naming the compiler.
fn use_clang(b: &mut cc::Build) {
    if b.get_compiler().is_like_clang() {
        return;
    }
    let target = std::env::var("TARGET").unwrap_or_default();
    let given = [format!("CC_{target}"), format!("CC_{}", target.replace('-', "_")), "TARGET_CC".into(), "CC".into()]
        .iter()
        .any(|v| {
            println!("cargo:rerun-if-env-changed={v}");
            std::env::var_os(v).is_some()
        });
    let clang_on_path = std::process::Command::new("clang").arg("--version").output().is_ok_and(|o| o.status.success());
    if !given && clang_on_path {
        b.compiler("clang");
        return;
    }
    panic!(
        "the effect area's kernels need clang, not {}: they change the x86 float environment around their float          operations and are proven exact as clang builds them. Longshot builds with clang (tools.lock's llvm-mingw on          Windows, clang on Linux): `python -I scripts/dev.py cargo -- ...` gives cargo the right one          (docs/dev/setup.md); elsewhere set CC_<target> to clang",
        b.get_compiler().path().display()
    );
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
