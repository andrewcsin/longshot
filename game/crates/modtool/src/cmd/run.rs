//! `mod run [folder] [-- game arguments]`: the dev loop. The mod is checked as `mod check` checks it (without
//! `--types`), then the profile is played through the builder's own play path with the mod's folder linked in as a dev
//! mod: [`PlayRequest::extra_mod_dirs`], which reaches the game as `LONGSHOT_DEV_MODS`. The game reads the folder where
//! it is (the loader's `find_dev_mods`: in place of a mod of the same id in the profile, on with no list entry), and
//! its sandbox reads it too. The game starts in dev mode (`--mod-dev`), as the old `longshot mod run` started it.
//!
//! Reloading on a change is the game's own: the loader watches every running folder script mod where its folder is
//! (a folder outside the mods folder is walked every 2 s), so an edit reloads the mod with nothing more from here; a
//! change of `mod.json`, its sites or its `exefs/` waits for the next start, as for any mod. `HOS_MODS_WATCH=0` turns
//! the watch off.
//!
//! The command ends with the play: its exit status is the game's (through the builder's play).

use std::ffi::OsString;
use std::process::ExitCode;

use serde_json::json;

use crate::args::Args;
use crate::cx::{BuilderCx, PlayRequest};
use crate::error::{Error, Result};
use crate::moddir::{self, ModDir};
use crate::out::Out;
use crate::report::{Report, Severity};

/// The game's switch for dev mode (the control bridge's eval and live tests).
const DEV_MODE: &str = "--mod-dev";

/// Runs `mod run`.
pub(crate) fn run(args: &[OsString], cx: &BuilderCx<'_>, out: &mut Out) -> Result<()> {
    // (the game's own arguments after a `--`, untouched)
    let (own, game) = match args.iter().position(|a| a == "--") {
        Some(i) => (&args[..i], &args[i + 1..]),
        None => (args, &[][..]),
    };
    let a = Args::parse("run", own, &[], &[])?;
    let dir = moddir::folder(a.at_most("run", 1)?);
    // (whole, as the game starts in another folder; not resolved through links, nor made a verbatim path)
    let dir = std::path::absolute(&dir).map_err(|e| Error::io(&dir, e))?;
    let m = ModDir::open(&dir)?;
    let mut report = Report::default();
    super::check::check(&m, &mut report)?;
    let errors = report.count(Severity::Error);
    if errors > 0 || report.count(Severity::Warning) > 0 {
        report.print(out);
    }
    if errors > 0 {
        out.result(json!({"problems": report.json()}));
        return Err(Error::Failed(format!(
            "not played: {errors} problem{} (above; mod check says the same)",
            if errors == 1 { "" } else { "s" }
        )));
    }
    let id = m.manifest()?.id.clone();
    out.line(format!(
        "{id}: playing with {} linked in; an edit of its scripts reloads it while the game runs",
        dir.display()
    ));
    let mut game_args = vec![OsString::from(DEV_MODE)];
    game_args.extend(game.iter().filter(|a| *a != DEV_MODE).cloned());
    let code = (cx.play)(PlayRequest {
        profile: cx.profile_dir.clone(),
        extra_mod_dirs: vec![dir.clone()],
        game_args,
        env: Vec::new(),
    });
    out.result(json!({"id": id, "folder": dir.display().to_string()}));
    if code == ExitCode::SUCCESS { Ok(()) } else { Err(Error::Exit(code)) }
}

#[cfg(test)]
mod tests {
    use std::ffi::OsString;

    use crate::cx::PlayRequest;
    use crate::testing::{FakeBuilder, Scratch};

    fn a_mod(s: &Scratch, main: &str) {
        s.write(
            "mod.json",
            r#"{"id": "mooki/run-test", "name": "Run Test", "version": "1.0.0", "license": "MIT", "api": "0.1",
                "runtime": "js", "entry": "src/main.ts", "game": {"builds": ["*"]}, "permissions": []}"#,
        );
        s.write("src/main.ts", main);
    }

    #[test]
    fn the_profile_is_played_with_the_folder_linked_in() {
        let s = Scratch::new("run");
        a_mod(&s, "import log from \"longshot/log\";\nlog.info(\"hi\");\n");
        let mut b = FakeBuilder::new("run");
        b.profile_dir = Some(s.path().join("profile"));
        let dir = s.path().to_string_lossy().into_owned();
        let (r, text) = b.run(&["run", &dir, "--", "--windowed"]);
        assert!(r.is_ok(), "{text}");
        assert_eq!(
            *b.plays.borrow(),
            [PlayRequest {
                profile: Some(s.path().join("profile")),
                extra_mod_dirs: vec![std::path::absolute(s.path()).expect("whole")],
                game_args: vec![OsString::from("--mod-dev"), OsString::from("--windowed")],
                env: Vec::new(),
            }]
        );
    }

    #[test]
    fn a_mod_that_fails_its_check_is_not_played() {
        let s = Scratch::new("run-bad");
        a_mod(&s, "import nope from \"longshot/nope\";\nnope(;\n");
        let b = FakeBuilder::new("run-bad");
        let dir = s.path().to_string_lossy().into_owned();
        let (r, text) = b.run(&["run", &dir]);
        assert!(matches!(r, Err(crate::Error::Failed(_))), "{text}");
        assert!(b.plays.borrow().is_empty());
        let (r, _) = b.run(&["run", &s.path().join("missing").to_string_lossy()]);
        assert!(r.is_err());
        assert!(b.plays.borrow().is_empty());
    }
}
