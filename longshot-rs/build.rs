//! The game's library is never built for MSVC: there, the cloth crate has stand-ins in place of its kernels, which stop
//! the program when called (game/crates/cloth/build.rs), and a game that calls them would. The Windows game is built for
//! `x86_64-pc-windows-gnullvm` with llvm-mingw (build-compile's rust.rs, `LONGSHOT_MINGW`), whatever runs the build:
//! longshot-builder or a direct `cargo build -p longshot-rs`.

fn main() {
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("msvc") {
        panic!(
            "longshot-rs, the game's library, is not built for MSVC (its cloth kernels would be stand-ins): build it \
             for x86_64-pc-windows-gnullvm with llvm-mingw (LONGSHOT_MINGW, or the checkout's tools/llvm-mingw: mise run \
             tools)"
        );
    }
}
