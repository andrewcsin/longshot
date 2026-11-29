//! The cloth kernels (`kernels/*.cpp`, C++ written from the specs in docs/dev/reference/native-cloth/) compiled into
//! this crate, so they reach the game inside `liblongshot_rs.a` with the Rust that calls them.
//!
//! C++ that needs nothing of the C++ runtime: no exceptions, no RTTI, no standard library linked (the game is linked by
//! the C driver). No contraction of products into sums (the kernels' pragmas say so too: `-ffp-contract=fast` would
//! override them). x86-64 at the level Longshot runs at, x86-64-v3 (builder/crates/build-compile/src/toolchain.rs,
//! `CPU_TOO_OLD`): the kernels' SSE4.1 and FMA forms. The compiler is the one the builder hands cargo for the game's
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
    let mut b = cc::Build::new();
    b.cpp(true)
        .cpp_link_stdlib(None)
        .std("c++17")
        .flag("-fno-exceptions")
        .flag("-fno-rtti")
        .flag("-ffp-contract=off")
        .opt_level(2)
        .warnings(false)
        // (GCC, where it is the C++ compiler: its note on the kernels' always_inline helpers)
        .flag_if_supported("-Wno-attributes");
    if std::env::var("CARGO_CFG_TARGET_ARCH").as_deref() == Ok("x86_64") {
        b.flag("-march=x86-64-v3");
    }
    for k in KERNELS {
        b.file(format!("kernels/{k}.cpp"));
    }
    // (the interfaces' sizes and offsets, which the Rust side's structs are checked against: src/ffi.rs)
    b.file("kernels/layout.cpp");
    println!("cargo:rerun-if-changed=kernels");
    b.compile("cloth_kernels");
}
