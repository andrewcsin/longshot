//! Installed game files. Flat folders remain readable by developer tools and older releases.
use std::path::{Path, PathBuf};

/// A new build carries its game image in data/. Development and earlier builds keep it at the root.
pub fn organized(game: &Path) -> bool {
    game.join("data/image.bin").is_file()
}

/// Resolve a packaged asset for a game or a flat preparation workspace.
pub fn data(game: &Path) -> PathBuf {
    if organized(game) { game.join("data") } else { game.to_owned() }
}

/// Logs and reports belonging to this run.
pub fn diagnostics(game: &Path) -> PathBuf {
    if organized(game) { game.join("diagnostics") } else { game.to_owned() }
}

/// Per-build defaults. Player preferences live in the profile.
pub fn config(game: &Path) -> PathBuf {
    if organized(game) { game.join("config") } else { game.to_owned() }
}

/// The game process's file name: never started by a player (the builder, `Longshot.exe` or `Longshot`, is the
/// game and starts it; started any other way it refuses, host/builder_channel.c). A name nobody would take for the
/// game's own program. NVIDIA's Linux driver files its shader cache by it: renaming it starts that cache afresh once.
pub fn program_name(windows: bool) -> &'static str {
    if windows { "longshot-game.exe" } else { "longshot-game" }
}

/// [`program_name`] for this system.
pub fn program_name_here() -> &'static str {
    program_name(cfg!(windows))
}

/// language.txt's first text, as the game writes it (host/nn_applet.c language_template): the line to change and the
/// codes to choose from.
pub fn language_template() -> String {
    const LANGUAGES: [(&str, &str); 16] = [
        ("en-US", "English (US)"),
        ("en-GB", "English (UK)"),
        ("fr", "French (France)"),
        ("fr-CA", "French (Canada)"),
        ("de", "German"),
        ("it", "Italian"),
        ("es", "Spanish (Spain)"),
        ("es-419", "Spanish (Latin America)"),
        ("pt-BR", "Portuguese (Brazil)"),
        ("nl", "Dutch"),
        ("pl", "Polish"),
        ("ru", "Russian"),
        ("ja", "Japanese"),
        ("ko", "Korean"),
        ("zh-Hans", "Chinese (Simplified)"),
        ("zh-Hant", "Chinese (Traditional)"),
    ];
    let mut t = String::from(
        "# The game's language. Change the line below to one of the codes listed here, save, and start the game again.\n\nen-US\n\n",
    );
    for (code, name) in LANGUAGES {
        t.push_str(&format!("# {code:<8} {name}\n"));
    }
    t
}
