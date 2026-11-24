//! Skip title screen: the most recent save, and the game's button waits (host/oot_autoload.c, and the hook sites
//! `menu.buttonWait` and `menu.buttonWaitNoDecideAnim` of host/oot_sites.c).
//!
//! The remake has one save the player chooses (its `slot_NN` folders are the game's own autosave slots). The title
//! screen and its file list need a press of A to carry on with that save, so nothing chooses a slot: the game loads
//! its save. The newest `progress.sav` is looked up to know that there is one (a first launch is left on the title
//! screen, where a new game can start) and to log it.
//!
//! The game says when it waits: its title sequence (`Sequence/NormalTitle.module.ainb`) waits for a button of
//! `Title_00`, whose `Pa_Button_00` is the way on to the saves when there is one (`ConfirmationLoad.module`); that
//! module's `LoadList.module` waits on `SystemLoadList_00` (the save the list opens on, the newest), and
//! `LoadCheck.module` on `SystemSaveLoad_00` (`Pa_CheckButton_00`, Yes, ends in `TitleToMainWithLoadSave.module`, the
//! game's own load of that save). Each wait is a sequence node, and the two sites tell its screen as it begins.
//!
//! The presses themselves (when, how often, when they stop) are the Skip title mod's.

use std::path::{Path, PathBuf};
use std::time::UNIX_EPOCH;

use guest::GuestCtx;

use crate::layout::sysmods::skip_title as layout;

/// The screens whose button waits the skip presses A on, in the order the game shows them.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Screen {
    /// The title screen (`Title_00`): its first button is the way on to the saves.
    Title,
    /// The file list (`SystemLoadList_00`), open on the newest save.
    LoadList,
    /// Its check (`SystemSaveLoad_00`): Yes loads the save.
    SaveLoad,
}

impl Screen {
    /// Every screen, in the game's order.
    pub const ALL: [Screen; 3] = [Screen::Title, Screen::LoadList, Screen::SaveLoad];

    /// Its layout's name, as the wait's node names it.
    #[must_use]
    pub const fn name(self) -> &'static str {
        match self {
            Screen::Title => "Title_00",
            Screen::LoadList => "SystemLoadList_00",
            Screen::SaveLoad => "SystemSaveLoad_00",
        }
    }

    /// The screen of that name, `None` for any other (a wait the skip presses nothing on).
    #[must_use]
    pub fn by_name(name: &str) -> Option<Self> {
        Self::ALL.into_iter().find(|s| s.name() == name)
    }

    /// Its place in [`Screen::ALL`].
    #[must_use]
    pub const fn index(self) -> usize {
        self as usize
    }
}

/// The name of the screen whose button a wait is beginning on, at `menu.buttonWait` or
/// `menu.buttonWaitNoDecideAnim` (x0 the node; `hos_site_menu_button_wait`): read as the game's function reads it next,
/// `[[node + 0xe8] & !3]`, at most 47 bytes. An empty name when it cannot be read.
#[must_use]
pub fn button_wait_screen(g: &GuestCtx<'_>) -> String {
    let node = g.x(layout::NODE_REG);
    let text = layout::NODE_SCREEN_INPUT
        .read(node)
        .map(|input| input & !layout::INPUT_TAG)
        .filter(|&input| input != 0)
        .and_then(|input| crate::mem::read_ptr(input, 0));
    let Some(text) = text else { return String::new() };
    // (byte by byte up to its NUL, as the C copied it: a name that runs to the window's end is cut there)
    let mut out = Vec::with_capacity(layout::SCREEN_NAME_MAX);
    for i in 0..layout::SCREEN_NAME_MAX as u64 {
        match crate::mem::read::<u8>(text, i) {
            Some(0) | None => break,
            Some(b) => out.push(b),
        }
    }
    String::from_utf8_lossy(&out).into_owned()
}

/// Whether the build running has the two sites, so the skip hears the game's button waits
/// (`hos_oot_button_wait_sites`): they are in this build's table, and this build is the one the node's offset is of.
#[must_use]
pub fn button_wait_sites() -> bool {
    let has = |name: &str| game_sites::SiteId::by_name(name).and_then(game_sites::SiteId::form).is_some();
    host_sys::info::build_id() == layout::SITES_BUILD && has("menu.buttonWait") && has("menu.buttonWaitNoDecideAnim")
}

/// The newest save found: its file and its time.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct NewestSave {
    /// The `progress.sav` found.
    pub path: PathBuf,
    /// Its modification time, seconds since the epoch.
    pub mtime: u64,
}

/// A file's modification time in seconds since the epoch, 0 when there is none.
fn file_time(path: &Path) -> u64 {
    std::fs::metadata(path)
        .and_then(|m| m.modified())
        .ok()
        .and_then(|t| t.duration_since(UNIX_EPOCH).ok())
        .map_or(0, |d| d.as_secs())
}

/// A folder's subfolders' names, a link to a folder too, as the C's search followed it (`None` when it cannot be
/// read).
fn folders(dir: &Path) -> Option<Vec<String>> {
    let rd = std::fs::read_dir(dir).ok()?;
    Some(
        rd.filter_map(Result::ok)
            .filter(|e| e.path().is_dir())
            .filter_map(|e| e.file_name().into_string().ok())
            .collect(),
    )
}

/// Whether a folder's name is one of the game's slots (`slot_*`; any case on Windows, as its file search matches).
fn is_slot(name: &str) -> bool {
    let head = name.get(..5);
    if cfg!(windows) { head.is_some_and(|h| h.eq_ignore_ascii_case("slot_")) } else { head == Some("slot_") }
}

/// The newest `progress.sav` in one profile's slots: the game writes a new save to a slot of its own choosing, so the
/// file's time is the save's.
fn profile_save(profile: &Path) -> Option<NewestSave> {
    let mut best: Option<NewestSave> = None;
    for slot in folders(profile)?.into_iter().filter(|s| is_slot(s)) {
        let path = profile.join(&slot).join("progress.sav");
        let mtime = file_time(&path);
        if mtime > best.as_ref().map_or(0, |b| b.mtime) {
            best = Some(NewestSave { path, mtime });
        }
    }
    best
}

/// The newest `progress.sav` under `saves/save/<profile>/slot_*` (`hos_oot_newest_save`; `saves` the saves' folder:
/// the profile's `saves/`, `LONGSHOT_PROFILE`, else the user folder): `None` when there is none. Profiles whose name starts with a dot are not
/// looked in.
#[must_use]
pub fn newest_save(saves_dir: &Path) -> Option<NewestSave> {
    if saves_dir.as_os_str().is_empty() {
        return None;
    }
    let saves = saves_dir.join("save");
    let mut best: Option<NewestSave> = None;
    for profile in folders(&saves)?.into_iter().filter(|p| !p.starts_with('.')) {
        if let Some(found) = profile_save(&saves.join(profile))
            && found.mtime > best.as_ref().map_or(0, |b| b.mtime)
        {
            best = Some(found);
        }
    }
    best
}

/// [`newest_save`] in the run's saves folder (the profile's `saves/`, else the user folder).
#[must_use]
pub fn newest_save_here() -> Option<NewestSave> {
    // (the saves' folder: a launcher profile's saves/, else the user folder)
    newest_save(&host_sys::paths::dir(host_sys::paths::Dir::Saves)?)
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    #[test]
    fn the_screens_by_name() {
        assert_eq!(Screen::by_name("SystemLoadList_00"), Some(Screen::LoadList));
        assert_eq!(Screen::by_name("Title_01"), None);
        assert_eq!(Screen::SaveLoad.index(), 2);
    }

    #[test]
    fn the_wait_names_its_screen() {
        fake::reset();
        let node = 0x9000_0000u64;
        fake::map(node, 0x200);
        fake::write_u64(node + layout::NODE_SCREEN_INPUT.offset(), (node + 0x100) | 1);
        fake::write_u64(node + 0x100, node + 0x180);
        fake::write(node + 0x180, b"Title_00\0");
        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = node;
        let g = GuestCtx::new(&mut raw);
        assert_eq!(button_wait_screen(&g), "Title_00");
        fake::write(node + 0x180, &[b'A'; 64]);
        assert_eq!(button_wait_screen(&g).len(), layout::SCREEN_NAME_MAX, "cut as the C's buffer");
    }

    #[test]
    fn the_newest_save_of_every_profile() {
        let root = std::env::temp_dir().join(format!("longshot-skip-title-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        assert_eq!(newest_save(&root), None, "no save folder");
        let slot = root.join("save").join("0001").join("slot_00");
        std::fs::create_dir_all(&slot).expect("a slot");
        std::fs::create_dir_all(root.join("save").join(".hidden").join("slot_00")).expect("a hidden profile");
        assert_eq!(newest_save(&root), None, "no progress.sav yet");
        std::fs::write(slot.join("progress.sav"), b"x").expect("a save");
        let found = newest_save(&root).expect("the save");
        assert_eq!(found.path, slot.join("progress.sav"));
        assert!(found.mtime > 0);
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn the_newest_save_is_the_save_folders_not_the_user_folders() {
        // (LONGSHOT_PROFILE: a launcher profile's saves, the host's hos_saves_root; the user folder's own saves are another
        // profile's and never looked at)
        let root = std::env::temp_dir().join(format!("longshot-skip-title-saves-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let (user, profile) = (root.join("user"), root.join("profiles").join("two"));
        for (base, text) in [(&user, b"user's".as_slice()), (&profile, b"profile's".as_slice())] {
            let slot = base.join("save").join("0001").join("slot_00");
            std::fs::create_dir_all(&slot).expect("a slot");
            std::fs::write(slot.join("progress.sav"), text).expect("a save");
        }
        fake::reset();
        fake::set_dir(host_sys::paths::Dir::User, &user);
        assert_eq!(
            newest_save_here().map(|s| s.path),
            Some(user.join("save/0001/slot_00/progress.sav")),
            "unset: the user folder's"
        );
        fake::set_dir(host_sys::paths::Dir::Saves, &profile);
        assert_eq!(
            newest_save_here().map(|s| s.path),
            Some(profile.join("save/0001/slot_00/progress.sav")),
            "a profile: its saves alone"
        );
        let _ = std::fs::remove_dir_all(&root);
    }
}
