//! Play: the program a player starts. RecompLauncher's release zip carries this program as `Longshot.exe` (Windows) or
//! `Longshot.x86_64` (Linux), beside the game folder `Longshot/` that recomplauncher.json's `prepare` builds (release_cmd.rs).
//! Started by that name with no command (RecompLauncher's Play with Easy Setup off, a shortcut, a Steam entry), or as
//! `longshot-builder play`, it brings the game folder up to date and starts the game: one program players start, which
//! builds the game when it must and then runs it (RecompLauncher's DEVELOPERS.md, "Recomp Standards").
//!
//! - Built (the folder has its record): `update`, quietly (a few seconds when nothing changed), then the game.
//! - `--game <file.nup | dump folder>`: a build from that copy, keeping the folder's upscalers, then the game.
//! - Neither: a message (run Easy Setup, or pass `--game`), exit status [`NOT_BUILT`].
//!
//! The game starts in its folder with every other argument; its exit status is this program's (on Linux it replaces
//! this process). A build or an update that fails, or a game that cannot start, is said in a message box (Windows; zenity
//! or kdialog on Linux, when there; stderr always), unless RecompLauncher's Big Picture mode started it, and exit status
//! [`FAILED`]: recomplauncher.json's `exit_codes` explain both, and the update's log is `logs/longshot_update.log`.

use build_core::report::Format;
use build_driver::folder::Record;
use build_driver::{BuildOptions, GameSource, build};
use std::path::{Path, PathBuf};

/// The names this program plays by (RecompLauncher's zip, release_cmd.rs; recomplauncher.json's `start.program`).
pub const NAMES: [&str; 2] = ["Longshot.exe", "Longshot.x86_64"];
/// The game folder beside it: recomplauncher.json's `--out {install}/Longshot`.
pub const FOLDER: &str = "Longshot";
/// Exit status: the game folder was never built, and no copy was given.
pub const NOT_BUILT: i32 = 120;
/// Exit status: the build or the update failed, or the game could not start.
pub const FAILED: i32 = 121;
/// The update's log, in the game folder's `logs/` beside the game's own.
pub const LOG: &str = "logs/longshot_update.log";
/// The messages' title.
const TITLE: &str = "Longshot";

/// The builder's commands: under a play name, a first word that is none of these starts the game with it.
const COMMANDS: [&str; 19] = [
    "build",
    "update",
    "check",
    "image",
    "index",
    "lift",
    "compile",
    "prepare",
    "share",
    "sources",
    "perf-report",
    "stamps",
    "dev",
    "play",
    "panic-test",
    "--version",
    "--help",
    "-h",
    "help",
];

/// Whether this run plays, for the program at `exe` given `args`: `play`, or a play name ([`NAMES`]) and no builder
/// command first. The arguments it plays with.
pub fn wanted(exe: &Path, args: &[String]) -> Option<Vec<String>> {
    if args.first().map(String::as_str) == Some("play") {
        return Some(args[1..].to_vec());
    }
    let name = exe.file_name()?.to_string_lossy();
    let named = NAMES.iter().any(|n| n.eq_ignore_ascii_case(&name));
    (named && !args.first().is_some_and(|a| COMMANDS.contains(&a.as_str()))).then(|| args.to_vec())
}

/// `--game <copy>` (or `--game=<copy>`) taken out of `args`: the copy, and the game's arguments.
fn split_game(args: &[String]) -> (Option<PathBuf>, Vec<String>) {
    let (mut game, mut rest) = (None, Vec::new());
    let mut it = args.iter();
    while let Some(a) = it.next() {
        match a.strip_prefix("--game") {
            Some("") => game = it.next().map(PathBuf::from),
            Some(v) if v.starts_with('=') => game = Some(PathBuf::from(&v[1..])),
            _ => rest.push(a.clone()),
        }
    }
    (game, rest)
}

/// The game's program in `folder`: `longshot` (`longshot.exe` on Windows), or in its `bin/`.
pub fn game_program(folder: &Path) -> PathBuf {
    let name = if cfg!(windows) { "longshot.exe" } else { "longshot" };
    let (top, bin) = (folder.join(name), folder.join("bin").join(name));
    if !top.is_file() && bin.is_file() { bin } else { top }
}

/// What a run does before the game: the options of its build or update, or the exit status and message it stops with.
fn options(folder: &Path, game: Option<&Path>) -> Result<BuildOptions, (i32, String)> {
    let failed = |e: build_core::Error| (FAILED, e.to_string());
    let Some(game) = game else {
        if Record::read(folder).is_err() {
            return Err((
                NOT_BUILT,
                format!(
                    "Longshot isn't built yet: {} has no game. Set it up with RecompLauncher's Easy Setup, which builds \
                     it from your copy of the game, or start this program once with --game <your .nup file or dump \
                     folder>.",
                    folder.display()
                ),
            ));
        }
        return build::update_options(folder).map_err(failed);
    };
    let mut o = BuildOptions::new(GameSource::from_path(game).map_err(failed)?, folder);
    if let Ok(was) = build::update_options(folder) {
        (o.upscalers, o.licenses, o.user) = (was.upscalers, was.licenses, was.user);
    }
    Ok(o)
}

/// Said to the player: on stderr, and in a message box unless RecompLauncher's Big Picture mode started this (its
/// `exit_codes` say it there). `wait`: until it is closed; else it stays while the work goes on.
fn say(text: &str, error: bool, wait: bool) {
    eprintln!("longshot: {text}");
    if std::env::var("RECOMPLAUNCHER_MODE").as_deref() == Ok("bigpicture") {
        return;
    }
    let text = text.to_string();
    let show = move || {
        if build_core::message_box(TITLE, &text, error) {
            return;
        }
        // (Linux: zenity, else kdialog, when the desktop has one)
        let kind = if error { "--error" } else { "--info" };
        let tries: [(&str, Vec<String>); 2] = [
            (
                "zenity",
                vec![kind.into(), "--title".into(), TITLE.into(), "--no-markup".into(), "--text".into(), text.clone()],
            ),
            (
                "kdialog",
                vec!["--title".into(), TITLE.into(), if error { "--error" } else { "--msgbox" }.into(), text.clone()],
            ),
        ];
        for (program, args) in tries {
            let child = std::process::Command::new(program)
                .args(args)
                .stdin(std::process::Stdio::null())
                .stdout(std::process::Stdio::null())
                .stderr(std::process::Stdio::null())
                .spawn();
            if let Ok(mut child) = child {
                let _ = child.wait();
                return;
            }
        }
    };
    if wait {
        show();
    } else {
        std::thread::spawn(show);
    }
}

/// Plays with `args`, the program at `exe`: `run_build` builds or updates (main.rs's, said in its format on stdout and
/// in the logs; the error's text when it stopped), `release` is the release this program carries. The exit status
/// (the game's, when it ran).
pub fn run(
    exe: &Path,
    args: &[String],
    run_build: fn(&BuildOptions, Format) -> Result<(), String>,
    release: Option<&str>,
) -> i32 {
    let install = exe.parent().unwrap_or(Path::new("."));
    let folder = install.join(FOLDER);
    let (game, rest) = split_game(args);
    let mut o = match options(&folder, game.as_deref()) {
        Ok(o) => o,
        Err((status, text)) => {
            say(&text, true, true);
            return status;
        }
    };
    o.log = Some(folder.join(LOG));
    // (a build that takes long: said, while it goes on. An update by the release that built the folder is quick)
    let built_by = Record::read(&folder).ok().map(|r| r.builder);
    let new_release = matches!((built_by.as_deref(), release), (Some(by), Some(this)) if by != this);
    if game.is_some() || new_release {
        say(
            "Longshot is building the game for this release (10 to 20 minutes the first time, less after). It starts \
             by itself when it's done.",
            false,
            false,
        );
    } else if shaders_to_prepare(&folder, &o) {
        // (an update that only prepares the shaders again: a driver update, another GPU. Minutes, said)
        say(
            "Longshot is preparing the shaders for your graphics driver (a few minutes). The game starts by itself when \
             it's done.",
            false,
            false,
        );
    }
    if let Err(text) = run_build(&o, Format::Text) {
        // (an update that failed leaves the folder's game as it was, whole (the swap puts in all or nothing): said,
        // then played. A folder never built has none)
        let program = game_program(&folder);
        if game.is_none() && Record::read(&folder).is_ok() && program.is_file() {
            say(&format!("{text}\n\nThe game wasn't updated: Longshot starts the version you had."), true, true);
            return start(&program, &rest);
        }
        say(&text, true, true);
        return FAILED;
    }
    start(&game_program(&folder), &rest)
}

/// Whether this update will prepare the shaders again (its key no longer the folder's: a driver update, another
/// GPU), as the build's shader step decides it, with no Vulkan call.
fn shaders_to_prepare(folder: &Path, o: &BuildOptions) -> bool {
    let program = game_program(folder);
    let windows = program.extension().is_some_and(|e| e == "exe");
    let Some(dir) = program.parent() else { return false };
    let level = o
        .compile_shaders
        .or_else(|| build_driver::folder::folder_compile_shaders(folder))
        .unwrap_or(build_driver::CompileShaders::Most);
    o.prepare_shaders && build_driver::shaders::would_prepare(dir, windows, level, build_driver::env)
}

/// Starts the game at `program` in its folder with `args`: its exit status (on Linux this process becomes the game; on
/// Windows it is started out of the builder's job, [`build_core::detached`]).
fn start(program: &Path, args: &[String]) -> i32 {
    let mut c = std::process::Command::new(program);
    c.args(args).current_dir(program.parent().unwrap_or(Path::new(".")));
    #[cfg(unix)]
    let e = {
        use std::os::unix::process::CommandExt;
        c.exec()
    };
    // (Windows: out of the builder's job, which ends what is in it with the builder)
    #[cfg(not(unix))]
    let e = match build_core::detached(&mut c) {
        Ok(s) => return s.code().unwrap_or(FAILED),
        Err(e) => e,
    };
    say(&format!("Longshot could not start the game {}: {e}.", program.display()), true, true);
    FAILED
}

#[cfg(test)]
mod tests {
    use super::*;

    fn words(s: &str) -> Vec<String> {
        s.split_whitespace().map(String::from).collect()
    }

    #[test]
    fn it_plays_by_its_name_or_play() {
        let named = Path::new("/i/Longshot.exe");
        assert_eq!(wanted(named, &[]), Some(vec![]), "no arguments: RecompLauncher's Play, a shortcut, Steam");
        assert_eq!(wanted(Path::new("/i/Longshot.x86_64"), &words("--fullscreen")), Some(words("--fullscreen")));
        assert_eq!(wanted(Path::new("/i/longshot.EXE"), &[]), Some(vec![]), "Windows' names are any case");
        assert_eq!(wanted(named, &words("build --game g --out o")), None, "recomplauncher.json's prepare");
        assert_eq!(wanted(named, &words("--version")), None);
        assert_eq!(wanted(Path::new("/i/longshot-builder"), &[]), None, "the builder's own name: its usage");
        assert_eq!(wanted(Path::new("/i/longshot-builder"), &words("play --game g")), Some(words("--game g")));
        assert_eq!(wanted(Path::new("/i/Longshot/longshot"), &[]), None, "the game's program is not this");
    }

    #[test]
    fn the_copy_is_taken_and_the_rest_goes_to_the_game() {
        assert_eq!(split_game(&words("--game /g/x.nup -w")), (Some(PathBuf::from("/g/x.nup")), words("-w")));
        assert_eq!(split_game(&words("-w --game=/g/x.nup")), (Some(PathBuf::from("/g/x.nup")), words("-w")));
        assert_eq!(split_game(&words("--gamepad 1")), (None, words("--gamepad 1")));
        assert_eq!(split_game(&[]), (None, vec![]));
    }

    #[test]
    fn a_folder_never_built_and_no_copy_says_so() {
        let nowhere = Path::new(env!("CARGO_MANIFEST_DIR")).join("no-such-install").join(FOLDER);
        let (status, text) = options(&nowhere, None).err().unwrap();
        assert_eq!(status, NOT_BUILT);
        assert!(text.contains("Easy Setup") && text.contains("--game"), "{text}");
    }
}
