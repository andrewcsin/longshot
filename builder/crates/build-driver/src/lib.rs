//! The builder's driver (`longshot-builder`): a player's own dump to a game folder.
//!
//! [`build::build`] runs the stages in order, each with its cache ([`build`]'s docs): the read stage
//! ([`read::ReadStage`], over game-files and image), the lift (lift::whole), the compile (build_compile), the
//! finish (the game folder's files, [`folder`]; the assets, [`assets`], over build-assets) and the shader preparation
//! ([`shaders`], supervised by [`supervisor`]). Each stage is called through one seam ([`stages`]), so a test runs the
//! driver with its own and a stage still being written is one change to bring in.
//!
//! - [`options`]: what a build is asked (the game, the folder, the player's choices);
//! - [`layout`]: the per-user cache, a work folder per game folder, the stores every work folder shares;
//! - [`folder`]: the game folder's checks, the files swapped in, its own files and its record for `update`;
//! - [`times`], [`log`]: the builds' times and the run log.
//!
//! Everything it says goes through build-core's [`build_core::report::Reporter`]: JSON Lines with `--json`, text for
//! a person otherwise (docs/dev/reference/build-events.md).

pub mod assets;
pub mod build;
pub mod clashes;
pub mod folder;
pub mod hle;
pub mod layout;
pub mod log;
pub mod options;
pub mod perf;
pub mod read;
pub mod redact;
pub mod runtimes;
pub mod shaders;
pub mod sources;
pub mod stages;
pub mod supervisor;
pub mod times;
pub mod tools;

pub use build::{Built, Places};
/// What a compile makes (`longshot-builder compile`'s modes).
pub use build_compile::Mode as CompileMode;
pub use options::{BuildOptions, CompileShaders, GameSource, GuestProfile, Upscaler};
pub use stages::Stages;

/// An environment variable, `None` when unset or not Unicode (the one place the driver reads the environment).
pub fn env(name: &str) -> Option<String> {
    std::env::var(name).ok()
}

/// A test's own empty folder (`<temp>/build-driver-<name>-<pid>`).
#[cfg(test)]
pub(crate) fn scratch(name: &str) -> std::path::PathBuf {
    let d = std::env::temp_dir().join(format!("build-driver-{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}
