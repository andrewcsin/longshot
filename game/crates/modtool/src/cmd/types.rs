//! `mod types [folder]`: the API's types in the mod's folder written again (`types/longshot.d.ts`, the test API's
//! `types/longshot-testing.d.ts`, and the mod's own of them, `types/longshot-env.d.ts`: [`crate::apitypes`]), after a Longshot update or a change of `mod.json`'s
//! `requires` or `settings`. A file that already says the same is left as it is.
//!
//! Not ported: the old `types --game` (the player's own game's actor components and behaviour tree nodes) and a
//! library's `mod.d.ts` (made with tsc's declarations).
//!
//! The result (`--output json`): `{"api": "<API version>", "files": [{"file", "written"}]}`.

use std::ffi::OsString;

use serde_json::json;

use crate::apitypes;
use crate::args::Args;
use crate::cx::BuilderCx;
use crate::error::{Error, Result};
use crate::moddir::{self, ModDir};
use crate::out::Out;

/// Runs `mod types`.
pub(crate) fn run(args: &[OsString], _cx: &BuilderCx<'_>, out: &mut Out) -> Result<()> {
    let a = Args::parse("types", args, &[], &[])?;
    let dir = moddir::folder(a.at_most("types", 1)?);
    let m = ModDir::open(&dir)?;
    let written = apitypes::write(&dir, m.manifest.as_ref().ok())?;
    for (rel, w) in &written {
        out.line(if *w { format!("wrote {rel}") } else { format!("{rel}: up to date") });
    }
    out.result(json!({
        "api": api::bindings::API_VERSION,
        "files": written.iter().map(|(f, w)| json!({"file": f, "written": w})).collect::<Vec<_>>(),
    }));
    match &m.manifest {
        Ok(_) => Ok(()),
        Err(e) => Err(Error::Failed(format!(
            "{}: {e}: {} not written (mod check says more)",
            moddir::MANIFEST,
            apitypes::ENV_FILE
        ))),
    }
}

#[cfg(test)]
mod tests {
    use crate::testing::{FakeBuilder, Scratch};

    #[test]
    fn the_types_are_written_and_a_second_run_changes_nothing() {
        let s = Scratch::new("types");
        s.write(
            "mod.json",
            r#"{"id": "me/t", "name": "T", "version": "1.0.0", "api": "0.1", "runtime": "js", "entry": "src/main.ts",
                "game": {"builds": ["*"]}, "settings": [{"id": "on", "type": "toggle", "label": "On"}]}"#,
        );
        let dir = s.path().to_string_lossy().into_owned();
        let b = FakeBuilder::new("types");
        let (r, text) = b.run(&["types", &dir]);
        assert!(r.is_ok(), "{text}");
        assert!(text.contains("wrote types/longshot.d.ts") && text.contains("wrote types/longshot-env.d.ts"), "{text}");
        let env = std::fs::read_to_string(s.path().join("types/longshot-env.d.ts")).expect("written");
        assert!(env.contains("\"on\": boolean;"), "{env}");
        let (r, text) = b.run(&["types", &dir]);
        assert!(r.is_ok());
        assert!(text.contains("types/longshot.d.ts: up to date"), "{text}");
    }

    #[test]
    fn a_refused_manifest_still_gets_the_api_types() {
        let s = Scratch::new("types-bad");
        s.write("mod.json", r#"{"id": "Not An Id"}"#);
        let dir = s.path().to_string_lossy().into_owned();
        let (r, _) = FakeBuilder::new("types-bad").run(&["types", &dir]);
        assert!(matches!(r, Err(crate::Error::Failed(_))));
        assert!(s.path().join("types/longshot.d.ts").is_file());
        assert!(!s.path().join("types/longshot-env.d.ts").exists());
    }
}
