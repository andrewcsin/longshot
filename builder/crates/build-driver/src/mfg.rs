//! The optional Linux DLSS-G companion built beside the game.

use crate::options::Upscaler;
use build_compile::{
    options::Settings,
    packages,
    toolchain::{self, Toolchain},
};
use build_core::report::Reporter;
use build_core::{Error, IoContext, Result, child};
use std::path::{Path, PathBuf};
use std::process::Command;

/// Marker written beside the game when its companion is installed.
pub const MARK: &str = ".longshot_linux_dlssg_mfg";
/// Preloaded companion library beside the game.
pub const LIBRARY: &str = "liblongshot_dlssg_unlocker.so";

/// Load the installed companion when the builder starts the Linux game.
pub fn configure_launch(cmd: &mut Command) {
    let Some(folder) = Path::new(cmd.get_program()).parent() else { return };
    if !cfg!(target_os = "linux") || !folder.join(MARK).is_file() || !folder.join(LIBRARY).is_file() {
        return;
    }
    // Let the dynamic loader expand the path so spaces and colons in the game folder are safe.
    let mut preload = std::ffi::OsString::from(format!("$ORIGIN/{LIBRARY}"));
    if let Some(other) = build_core::game_env::real(cmd)("LD_PRELOAD").filter(|v| !v.is_empty()) {
        preload.push(":");
        preload.push(other);
    }
    cmd.env("LD_PRELOAD", preload).env("LONGSHOT_DLSSG_UNLOCK", "1").env("LONGSHOT_DLSSG_MFG_PROBE", "1");
}

/// Whether the final set of upscalers calls for the companion.
pub(crate) fn enabled(windows: bool, upscalers: &[Upscaler], requested: Option<bool>) -> bool {
    !windows && upscalers.contains(&Upscaler::Dlss) && requested.unwrap_or(true)
}

/// Whether a requested setting needs a full build even if the build stamp still matches.
pub fn needs_change(folder: &Path, enabled: bool) -> bool {
    let marked = folder.join(MARK).is_file();
    let library = folder.join(LIBRARY).is_file();
    let recorded = crate::folder::Record::read(folder).is_ok_and(|record| record.dlss_mfg);
    if enabled { !(marked && library && recorded) } else { marked || library || recorded }
}

/// Compile the companion with the same toolchain and Vulkan headers as the renderer.
pub fn compile(root: &Path, work: &Path, settings: &Settings, r: &Reporter) -> Result<(PathBuf, PathBuf)> {
    if settings.windows {
        return Err(Error::player("mfg_linux_only", "Experimental DLSS MFG supports Linux builds only."));
    }
    let source = root.join("host/dlssg_unlocker.cpp");
    if !source.is_file() {
        return Err(Error::player(
            "mfg_source_missing",
            format!("The MFG companion source is missing: {}", source.display()),
        ));
    }
    let headers = packages::header_package(
        &packages::VK_HEADERS[0],
        settings.header_dirs[0].as_deref(),
        settings.headers.as_deref(),
    )
    .ok_or_else(|| Error::player("mfg_vulkan_headers_missing", "Experimental DLSS MFG needs Vulkan headers."))?;
    let tc = Toolchain::find(settings, work, toolchain::Build::of_tree(root), &|line| r.log(line))?;
    std::fs::create_dir_all(work).at(work)?;
    let library = work.join(LIBRARY);
    let marker = work.join(MARK);
    let mut cmd = toolchain::clang(&tc.cxx);
    cmd.args(&tc.cxx_mode).args(&tc.target);
    cmd.args(["-std=c++20", "-O2", "-fPIC", "-shared"]);
    cmd.arg(format!("-I{}", headers.join("include").display()));
    cmd.arg(&source).arg("-o").arg(&library).arg("-ldl");
    let output = child::output(&mut cmd).at(&tc.cxx)?;
    if !output.status.success() {
        return Err(Error::player(
            "mfg_companion_failed",
            format!("Experimental DLSS MFG companion did not compile: {}", String::from_utf8_lossy(&output.stderr)),
        ));
    }
    std::fs::write(&marker, []).at(&marker)?;
    r.log(format!("Experimental DLSS MFG: {}", library.display()));
    Ok((library, marker))
}

#[cfg(all(test, target_os = "linux"))]
mod tests {
    use super::*;

    #[test]
    fn mfg_launch_preserves_preloads_and_requires_both_installed_files() {
        let folder = crate::scratch("mfg-launch");
        let mut cmd = Command::new(folder.join("longshot-game"));
        cmd.env("LD_PRELOAD", "overlay.so");
        std::fs::write(folder.join(MARK), []).unwrap();
        configure_launch(&mut cmd);
        assert_eq!(build_core::game_env::real(&cmd)("LD_PRELOAD").unwrap(), "overlay.so");
        std::fs::write(folder.join(LIBRARY), []).unwrap();
        configure_launch(&mut cmd);
        let get = build_core::game_env::real(&cmd);
        assert_eq!(get("LD_PRELOAD").unwrap(), format!("$ORIGIN/{LIBRARY}:overlay.so").as_str());
        assert_eq!(get("LONGSHOT_DLSSG_UNLOCK").unwrap(), "1");
        assert_eq!(get("LONGSHOT_DLSSG_MFG_PROBE").unwrap(), "1");
        std::fs::remove_dir_all(folder).unwrap();
    }
}
