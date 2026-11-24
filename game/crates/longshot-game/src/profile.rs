//! The launcher profile the run plays: `LONGSHOT_PROFILE=<folder>` ([`profile_mods::SWITCH`], set by the builder that
//! starts the game) stands for the mods' switches of the profile's folder (`profile_mods::expand`): its `profile.json`
//! as the list of mods (`HOS_MODS_LIST`) and its `mods/` (`HOS_MODS`). Each is set here, at `game_start_args`, before
//! the sandbox and the loader read them, so everything after sees the profile's mods through the switches it already
//! knows; one the environment set already wins. Its settings, saves and start slot are the host's to take from the
//! same folder (host/longshot_profile.h).
//!
//! The switch comes from the real environment only: `longshot_env.txt` sets the game's own `HOS_`/`RX_` switches, and no
//! paths (host/hos_main.c `env_line_allowed`). Docs: docs/dev/reference/profiles.md.

use std::path::Path;

use host_sys::paths;

/// The profile's mods' switches set, when the run has one: what was done, a line each, for the start's standard error
/// (the log is not open yet). Nothing when `LONGSHOT_PROFILE` is unset or empty.
pub fn expand() -> Vec<String> {
    let Some(dir) = paths::switch(profile_mods::SWITCH).filter(|d| !d.is_empty()) else { return Vec::new() };
    let e = profile_mods::expand(Path::new(&dir), paths::switch);
    let mut said = Vec::with_capacity(e.set.len() + e.kept.len() + 1);
    said.push(format!("env: {}={dir}: the launcher profile's folder", profile_mods::SWITCH));
    for (name, value) in &e.set {
        if host_sys::run::switch_set(name, value) {
            said.push(format!("env: {name}={value} (the profile's)"));
        } else {
            said.push(format!("env: {name} could not be set to the profile's {value}"));
        }
    }
    said.extend(e.kept.iter().map(|name| format!("env: {name} as the environment set it, not the profile's")));
    said
}

#[cfg(test)]
mod tests {
    use super::*;

    fn scratch(name: &str) -> std::path::PathBuf {
        let d = std::env::temp_dir().join(format!("longshot-game-profile-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn a_profile_stands_for_its_mods_switches() {
        host_sys::fake::reset();
        assert!(expand().is_empty(), "no profile: nothing");
        let d = scratch("expand");
        host_sys::fake::set_switch(profile_mods::SWITCH, &d.to_string_lossy());
        host_sys::fake::set_switch("HOS_MODS", "/mine");
        let said = expand();
        let got = |k: &str| paths::switch(k).unwrap_or_default();
        assert_eq!(got("HOS_MODS_LIST"), d.join("profile.json").to_string_lossy());
        assert_eq!(got("HOS_MODS"), "/mine", "the environment's wins");
        assert!(said.iter().any(|l| l.contains("HOS_MODS as the environment set it")), "{said:?}");
        assert_eq!(paths::switch("HOS_START_SLOT"), None, "the start slot: the host's to take from the profile");
        host_sys::fake::reset();
    }
}
