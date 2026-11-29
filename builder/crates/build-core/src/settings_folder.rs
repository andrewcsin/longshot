//! The game's settings file and its folder, made ready by the builder before it starts the game in its sandbox
//! (docs/dev/reference/sandbox.md): host/options_path.c's choice of the file (`hos_options_choose`) and the moves it
//! makes once, done here, where the player's folders can still be written. The confined game then finds every file in
//! place and repeats nothing (its own moves find their files there already).
//!
//! - A profile's (`LONGSHOT_PROFILE`): `<profile>/settings/settings.toml`, the folder made; an older Longshot's
//!   `settings.ini` at the profile's top moved into `settings/` once, when neither `settings.toml` nor
//!   `settings/settings.ini` is there (moved, else copied and the old one kept).
//! - None (a developer's game folder, a test): the game folder's `settings/settings.toml` (`config/` organized), the
//!   folder made; a `settings.toml` or `settings.ini` beside the game, from before the folder, moved in once.

use std::path::{Path, PathBuf};

/// The game folder's settings folder without a profile (host/options_path.c `settings_folder`; `config` organized).
pub fn game_folder_dir(game: &Path, organized: bool) -> PathBuf {
    game.join(if organized { "config" } else { "settings" })
}

/// `from` moved to `to` when `to` is not there and `from` is: renamed, else copied whole (the old one kept).
fn move_in(from: &Path, to: &Path) {
    if to.exists() || !from.exists() {
        return;
    }
    if std::fs::rename(from, to).is_err()
        && let Ok(bytes) = std::fs::read(from)
    {
        let _ = crate::fsx::write_atomic(to, &bytes);
    }
}

/// The settings file the game will choose, its folder made and its one-time moves done (`hos_options_choose`).
/// `profile` is `LONGSHOT_PROFILE`'s value (made whole against `cwd`, as the game's relative path would be).
pub fn choose(profile: Option<&Path>, game: &Path, organized: bool, cwd: &Path) -> PathBuf {
    if let Some(profile) = profile.filter(|p| !p.as_os_str().is_empty()) {
        let profile = cwd.join(profile);
        let dir = profile.join("settings");
        let _ = std::fs::create_dir(&dir);
        let file = dir.join("settings.toml");
        if !file.exists() {
            let ini = dir.join("settings.ini");
            if !ini.exists() {
                move_in(&profile.join("settings.ini"), &ini);
            }
        }
        return file;
    }
    let dir = game_folder_dir(game, organized);
    let _ = std::fs::create_dir(&dir);
    for name in ["settings.toml", "settings.ini"] {
        move_in(&game.join(name), &dir.join(name));
    }
    dir.join("settings.toml")
}

#[cfg(test)]
mod tests {
    use super::*;

    fn scratch(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("build-core-settings-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn a_profile_s_old_file_moves_into_its_folder_once() {
        let d = scratch("profile");
        let profile = d.join("p");
        std::fs::create_dir_all(&profile).unwrap();
        std::fs::write(profile.join("settings.ini"), "vsync=1\n").unwrap();
        let file = choose(Some(&profile), &d.join("game"), false, &d);
        assert_eq!(file, profile.join("settings/settings.toml"));
        assert!(!profile.join("settings.ini").exists());
        assert_eq!(std::fs::read_to_string(profile.join("settings/settings.ini")).unwrap(), "vsync=1\n");
        // (a second old file is never moved over the first)
        std::fs::write(profile.join("settings.ini"), "vsync=0\n").unwrap();
        choose(Some(&profile), &d.join("game"), false, &d);
        assert_eq!(std::fs::read_to_string(profile.join("settings/settings.ini")).unwrap(), "vsync=1\n");
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn a_game_folder_s_files_move_into_its_folder() {
        let d = scratch("game");
        std::fs::write(d.join("settings.toml"), "a = 1\n").unwrap();
        let file = choose(None, &d, false, &d);
        assert_eq!(file, d.join("settings/settings.toml"));
        assert!(file.exists() && !d.join("settings.toml").exists());
        assert_eq!(choose(None, &d, true, &d), d.join("config/settings.toml"));
        assert!(d.join("config").is_dir());
        let _ = std::fs::remove_dir_all(&d);
    }
}
