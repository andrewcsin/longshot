//! Build the spec-written C kernel with the gate's flags and the game's CPU level.

fn main() {
    refuse_msvc();
    let mut build = cc::Build::new();
    build
        .std("gnu11")
        .flag("-ffp-contract=off")
        .flag("-fno-strict-aliasing")
        .opt_level(2)
        .warnings(true)
        .extra_warnings(true)
        .warnings_into_errors(true)
        .file("kernels/visibility_kernels.c");
    if std::env::var("CARGO_CFG_TARGET_ARCH").as_deref() == Ok("x86_64") {
        build.flag(format!("-march={}", target_cpu()));
    }
    println!("cargo:rerun-if-changed=kernels");
    build.compile("visibility_kernels");
}

/// Longshot's Windows C compiler is llvm-mingw, with the GNU LLVM Rust target.
fn refuse_msvc() {
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("msvc") {
        panic!(
            "the visibility kernel needs clang or GCC. On Windows use `python -I scripts/dev.py cargo -- ...` \
             for Longshot's x86_64-pc-windows-gnullvm target (docs/dev/setup.md, Windows)"
        );
    }
}

fn target_cpu() -> String {
    println!("cargo:rerun-if-env-changed=CARGO_ENCODED_RUSTFLAGS");
    let flags = std::env::var("CARGO_ENCODED_RUSTFLAGS").unwrap_or_default();
    let mut words = flags.split('\x1f');
    let mut cpu = "x86-64-v3";
    while let Some(word) = words.next() {
        let contents = if word == "-C" { words.next() } else { word.strip_prefix("-C") };
        if let Some(value) = contents.and_then(|flag| flag.strip_prefix("target-cpu=")) {
            cpu = value;
        }
    }
    cpu.to_owned()
}
