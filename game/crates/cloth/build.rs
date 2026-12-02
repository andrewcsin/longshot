//! The cloth kernels (`kernels/*.cpp`, C++ written from the specs in docs/dev/reference/native-cloth/) compiled into
//! this crate, so they reach the game inside `liblongshot_rs.a` with the Rust that calls them.
//!
//! C++ that needs nothing of the C++ runtime: no exceptions, no RTTI, no standard library linked (the game is linked by
//! the C driver). No contraction of products into sums (the kernels' pragmas say so too: `-ffp-contract=fast` would
//! override them). x86-64 at the level the rest of the game is built for ([`target_cpu`]: x86-64-v3 for a release,
//! this CPU's for a build from source, builder/crates/build-compile/src/toolchain.rs), the kernels' SSE4.1, FMA and AVX2
//! forms where it has them. The compiler is the one the builder hands cargo for the game's
//! target (`CXX_<target>`, `build-compile`'s `cc_env`), else cc's default.

const KERNELS: [&str; 13] = [
    "cloth_aabb",
    "cloth_anchor",
    "cloth_bend",
    "cloth_bend_link",
    "cloth_bones",
    "cloth_capsule",
    "cloth_cull",
    "cloth_link",
    "cloth_matrices",
    "cloth_skin",
    "cloth_sphere",
    "cloth_tether",
    "cloth_verlet",
];

fn main() {
    // (the compiler that would build the kernels is the C++ one, CXX: it is the one judged, not CC)
    let mut b = cc::Build::new();
    b.cpp(true);
    println!("cargo:rerun-if-env-changed=LONGSHOT_GAME_RUST");
    println!("cargo::rustc-check-cfg=cfg(cloth_stand_ins)");
    if b.get_compiler().is_like_msvc() {
        // (the game's own Rust, which build-compile's rust.rs marks: the game runs the kernels, so never stand-ins there)
        if std::env::var_os("LONGSHOT_GAME_RUST").is_some() {
            panic!(
                "the cloth's kernels need clang or GCC, not MSVC's compiler: build the Windows game with llvm-mingw \
                 (LONGSHOT_MINGW, or the checkout's tools/llvm-mingw: mise run tools)"
            );
        }
        return msvc_stand_ins();
    }
    b.cpp_link_stdlib(None)
        .std("c++17")
        .flag("-fno-exceptions")
        .flag("-fno-rtti")
        .flag("-ffp-contract=off")
        .opt_level(2)
        .warnings(false)
        // (GCC, where it is the C++ compiler: its note on the kernels' always_inline helpers)
        .flag_if_supported("-Wno-attributes");
    if std::env::var("CARGO_CFG_TARGET_ARCH").as_deref() == Ok("x86_64") {
        b.flag(format!("-march={}", target_cpu()));
    }
    for k in KERNELS {
        b.file(format!("kernels/{k}.cpp"));
    }
    // (the interfaces' sizes and offsets, which the Rust side's structs are checked against: src/ffi.rs)
    b.file("kernels/layout.cpp");
    println!("cargo:rerun-if-changed=kernels");
    b.compile("cloth_kernels");
}

/// An MSVC-like compiler (cl, which has no `__int128` and none of the kernels' GCC attributes, builtins and pragmas;
/// clang-cl, which takes cl's flags, not the ones above): a developer's `longshot-builder` on Windows, built by mise's
/// Rust for its MSVC host (scripts/devtools/packs.py), has `game-core` and this crate inside but never runs the game's
/// cloth (the game is another program, whose Rust build-compile's rust.rs marks with `LONGSHOT_GAME_RUST`: refused
/// above). In place of the kernels, one function for each that `src/ffi.rs` declares, which says so and stops the
/// program, so the link finds them all and none is ever wrong. The crate's tests that need the kernels
/// (`cloth_layout` among them) are left out of such a build (`cfg(cloth_stand_ins)`): they run where clang or GCC compiles
/// them. The stand-ins are C, built by the C compiler (CC), whichever it is.
fn msvc_stand_ins() {
    println!("cargo::rustc-cfg=cloth_stand_ins");
    println!("cargo:rerun-if-changed=src/ffi.rs");
    println!("cargo:warning=cloth: built by an MSVC-like compiler, with stand-ins for its kernels (never run here)");
    let ffi = std::fs::read_to_string("src/ffi.rs").expect("src/ffi.rs");
    let block = ffi.split("unsafe extern \"C\" {").nth(1).expect("src/ffi.rs: its unsafe extern \"C\" block");
    let block = &block[..block.find("\n}").expect("the extern block's end")];
    let mut c = String::from("#include <stdio.h>\n#include <stdlib.h>\n");
    for line in block.lines().map(str::trim) {
        let Some(name) = line.strip_prefix("pub fn ").and_then(|r| r.split('(').next()) else { continue };
        c += &format!(
            "void {name}(void) {{ fputs(\"cloth: {name}: this program was built by MSVC, without the cloth's kernels\\n\", stderr); abort(); }}\n"
        );
    }
    let out = std::path::PathBuf::from(std::env::var_os("OUT_DIR").expect("OUT_DIR")).join("cloth_msvc_stand_ins.c");
    std::fs::write(&out, c).expect("the stand-ins' C");
    cc::Build::new().file(out).compile("cloth_kernels");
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
