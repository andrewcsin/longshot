//! The shaders prepared now, under the builder's progress bar, not at the game's first start behind a black window
//! (minutes on some GPUs): `longshot --prepare-shaders` (host/hos_main.c, gpu/vk/vk_main.cpp), the same work as that
//! first start, in the game's folder and environment. It never fails a build: a PC whose Vulkan can't, a run silent
//! for 15 minutes (then stopped), or any other failure leaves the work to the first start, said as a warning.

use crate::options::CompileShaders;
use build_core::report::{Reporter, Stage};
use std::io::BufRead;
use std::path::Path;
use std::process::{Command, Stdio};
use std::sync::mpsc;
use std::time::Duration;

/// How long the game may print nothing before it is stopped. Not its whole length: that is 25 minutes on some AMD
/// GPUs, and the driver's own step near the end can sit at 99 % for minutes.
pub const SILENCE: Duration = Duration::from_secs(15 * 60);

/// Why the build leaves the shaders to the game's first start, or `None`: it prepares them.
pub fn skipped(asked: bool, windows_game: bool, get: impl Fn(&str) -> Option<String>) -> Option<&'static str> {
    if !asked {
        return Some("not asked for (--no-prepare-shaders)");
    }
    if get("LONGSHOT_NO_PREPARE").is_some_and(|v| v != "0") {
        return Some("LONGSHOT_NO_PREPARE is set");
    }
    if windows_game && !cfg!(windows) {
        // (it can't run here, and under Wine it would prepare for this PC's GPU, not the one that plays it)
        return Some("a Windows game built on Linux prepares them on the PC it runs on");
    }
    None
}

/// The environment the game runs in when the builder starts it: without what the launcher (an AppImage's own
/// variables) and the tools put there (their libraries first on the search path, Python's settings, the build's
/// switches), so it loads its own SDL and the system's Vulkan, as when the player starts it. The shader store's
/// switch stays: prepared in one store and played with another, the game folder's cache would start over.
pub fn game_env(cmd: &mut Command) {
    const DROP: [&str; 6] = ["LONGSHOT_", "PYTHON", "APPDIR", "APPIMAGE", "ARGV0", "OWD"];
    for (k, _) in std::env::vars_os() {
        let k = k.to_string_lossy().into_owned();
        if k == "LD_LIBRARY_PATH" || (k != "LONGSHOT_SHADER_STORE" && DROP.iter().any(|d| k.starts_with(d))) {
            cmd.env_remove(&k);
        }
    }
}

/// A line of the game's own: its `@@progress <0..1>` the stage's progress, its other lines the log.
fn said(r: &Reporter, line: &str) {
    if let Some(f) = line.strip_prefix("@@progress ").and_then(|v| v.trim().parse::<f64>().ok()) {
        r.progress(f);
    } else if let Some(rest) = line.strip_prefix("@@stage ") {
        r.log(format!("shaders: {}", rest.split_once(' ').map_or(rest, |x| x.1)));
    } else {
        r.log(line.strip_prefix("@@").unwrap_or(line));
    }
}

/// The preparation, run: the game at `exe` in `folder`, on at most `jobs` CPUs' worth of its pools (its own
/// `LONGSHOT_JOBS`, the one build switch it is given). Whether the shaders were prepared.
pub fn prepare(exe: &Path, folder: &Path, level: CompileShaders, jobs: usize, r: &Reporter) -> bool {
    r.stage(Stage::Shaders, "Preparing the shaders");
    let mut cmd = Command::new(exe);
    cmd.args(["--prepare-shaders", "--compile-shaders", level.name()]).current_dir(folder);
    game_env(&mut cmd);
    cmd.env("LONGSHOT_JOBS", jobs.to_string());
    cmd.stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
    let mut child = match cmd.spawn() {
        Ok(c) => c,
        Err(e) => return not_prepared(r, &e.to_string()),
    };
    let (tx, rx) = mpsc::channel::<String>();
    for pipe in [
        child.stdout.take().map(|p| Box::new(p) as Box<dyn std::io::Read + Send>),
        child.stderr.take().map(|p| Box::new(p) as _),
    ]
    .into_iter()
    .flatten()
    {
        let tx = tx.clone();
        std::thread::spawn(move || {
            for line in std::io::BufReader::new(pipe).lines().map_while(std::result::Result::ok) {
                if tx.send(line).is_err() {
                    break;
                }
            }
        });
    }
    drop(tx);
    loop {
        match rx.recv_timeout(SILENCE) {
            Ok(line) => said(r, &line),
            Err(mpsc::RecvTimeoutError::Disconnected) => break,
            Err(mpsc::RecvTimeoutError::Timeout) => {
                let _ = child.kill();
                let _ = child.wait();
                return not_prepared(r, "the game printed nothing for 15 minutes and was stopped");
            }
        }
    }
    match child.wait().map(|s| s.code()) {
        Ok(Some(0)) => {
            r.progress(1.0);
            true
        }
        Ok(Some(3)) => not_prepared(r, "no usable Vulkan here"),
        // (gpu/vk/vk_main.cpp prepare_watchdog: nothing moved for minutes, the driver stuck after a fault in it)
        Ok(Some(4)) => not_prepared(r, "the GPU driver stopped responding"),
        Ok(Some(c)) => not_prepared(r, &format!("the game stopped with exit status {c}")),
        Ok(None) => not_prepared(r, "the game was stopped"),
        Err(e) => not_prepared(r, &e.to_string()),
    }
}

/// The shaders left to the first start, said: always `false`.
pub fn not_prepared(r: &Reporter, why: &str) -> bool {
    r.warn(
        "shaders_not_prepared",
        format!("The shaders were not prepared now ({why}): the game prepares them at its first start."),
    );
    false
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn when_the_preparation_is_left_to_the_game() {
        assert_eq!(skipped(true, cfg!(windows), |_| None), None);
        assert!(skipped(false, false, |_| None).is_some());
        assert!(skipped(true, false, |k| (k == "LONGSHOT_NO_PREPARE").then(|| "1".into())).is_some());
        assert_eq!(skipped(true, false, |k| (k == "LONGSHOT_NO_PREPARE").then(|| "0".into())), None);
    }
}
