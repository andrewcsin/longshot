//! System mods (`assets/modding/docs/system-mods.md`): the mods that ship with Longshot, loaded before the player's,
//! under the ids `"system/<name>"`. They hold what no mod the player installs can: no permission prompt, and the
//! system-only permissions (`mods.inspect`, `mods.control`, `ipc`).
//!
//! Two kinds, both through the API alone:
//!
//! - **native**: a Rust crate implementing [`Mod`](crate::mods::Mod), registered at compile time (a list of
//!   [`ModCtor`](crate::mods::ModCtor) the loader is given). Trusted by being in the binary.
//! - **script**: a folder of the game folder's `system_mods/<name>/`, installed by the build. Trust is never the
//!   manifest's own claim: a folder is a system mod only when its name is in the build's [`SystemTable`] and its files,
//!   every one of them, hash to that table's entry ([`tree_hash`]: sha256 over `"<rel>\n<sha256 of the file>\n"` for
//!   each file, sorted bytewise; a file added, changed or left out, a link, a folder copied in by hand, fails it). The
//!   hash is checked again before each start of the mod ([`verify`]), so files changed while the game runs are not run
//!   with its trust.
//!
//! With no mod of the player's and no system mod that loads without one (`always`), nothing here reads a file.
//! `HOS_SYSTEM_MODS_OFF` names system mods not looked at this run (`*`: none).

/// The build's table of its system mods' folders (`SYSTEM_MODS`, `SYSTEM_IPC`, `SYSTEM_SWITCHES`,
/// `system_switch_of`), made by `build.rs` from `game/mods` with the schema crate.
#[allow(missing_docs, clippy::all, clippy::pedantic)]
pub mod built {
    include!(concat!(env!("OUT_DIR"), "/system_mods.rs"));
}

use std::borrow::Cow;
use std::path::{Path, PathBuf};

use crate::disk::{Disk, EntryKind};

/// Files of one system mod, at most.
pub const FILES_MAX: usize = 256;
/// Folders deep, at most.
pub const DEPTH_MAX: usize = 8;
/// A file's bytes, at most.
pub const FILE_MAX: usize = 4 << 20;

/// One script system mod of the build, as the schema crate generates its entry from `assets/modding/system/<name>/`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SystemEntry {
    /// Its folder's name: its id is `"system/<name>"`, installed as `<game>/system_mods/<name>`.
    pub name: Cow<'static, str>,
    /// Its shipped files' tree hash, 64 lower-case hex digits.
    pub sha256: Cow<'static, str>,
    /// On unless the player switched it off (its manifest's default).
    pub on: bool,
    /// Loads with no mod of the player's too (`"enabled": "always"`); else only beside one.
    pub always: bool,
    /// The player cannot switch it off.
    pub required: bool,
    /// The `longshot_options.ini` key that was its switch before it was a mod (`"system"."legacySwitch"`).
    pub legacy_switch: Option<Cow<'static, str>>,
    /// A switch from before it was a mod whose `0` or `false` leaves it unread this run (`"offSwitch"`).
    pub off_switch: Option<Cow<'static, str>>,
    /// Switches that set one of its settings for the run (`"settingSwitches"`): (setting id, switch).
    pub setting_switches: Cow<'static, [(Cow<'static, str>, Cow<'static, str>)]>,
}

/// The build's table of script system mods, and the local endpoints they declare (the only ones the network engine
/// opens, whoever asks).
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct SystemTable {
    /// Each script system mod.
    pub mods: Cow<'static, [SystemEntry]>,
    /// Every `"ipc"` pattern the system mods declare.
    pub ipc: Cow<'static, [Cow<'static, str>]>,
}

impl SystemTable {
    /// The entry of `name`.
    #[must_use]
    pub fn entry(&self, name: &str) -> Option<&SystemEntry> {
        self.mods.iter().find(|e| e.name == name)
    }

    /// The switch that is system mod `id`'s setting this run (its `settingSwitches`), when it is set: its value.
    /// Never for a mod that is not a system mod.
    #[must_use]
    pub fn setting_switch(&self, id: &str, setting: &str) -> Option<String> {
        let e = self.entry(id.strip_prefix("system/")?)?;
        let (_, sw) = e.setting_switches.iter().find(|(s, _)| s == setting)?;
        host_sys::paths::switch(sw).filter(|v| !v.is_empty())
    }
}

/// Why a folder is not the system mod it would be. Its code is stable.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum SystemError {
    /// The name is not in the build's table.
    NotInTable,
    /// Its files cannot be hashed as shipped (why).
    Unreadable(String),
    /// Its files hash to another tree than the build's.
    Changed {
        /// The hash found.
        found: String,
        /// The build's.
        want: String,
    },
}

impl std::fmt::Display for SystemError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        let head = |h: &str| h.chars().take(16).collect::<String>();
        match self {
            SystemError::NotInTable => f.write_str("it is not one of this Longshot's built-in mods"),
            SystemError::Unreadable(why) => {
                write!(f, "its files are not the ones this Longshot's build installed ({why})")
            }
            SystemError::Changed { found, want } => write!(
                f,
                "its files are not the ones this Longshot's build installed (their hash is {}, the build's {}): a file \
                 was changed, added or removed since",
                head(found),
                head(want)
            ),
        }
    }
}

impl std::error::Error for SystemError {}

impl SystemError {
    /// The stable code: 1 not in the table, 2 unreadable, 3 changed.
    #[must_use]
    pub fn code(&self) -> u16 {
        match self {
            SystemError::NotInTable => 1,
            SystemError::Unreadable(_) => 2,
            SystemError::Changed { .. } => 3,
        }
    }
}

/// A file of a folder as [`tree_hash`] read it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Kept {
    /// Its path in the folder, `/` between parts.
    pub rel: String,
    /// Its bytes.
    pub data: Vec<u8>,
}

fn walk(disk: &dyn Disk, dir: &Path, rel: &str, depth: usize, out: &mut Vec<String>) -> Result<(), String> {
    if depth > DEPTH_MAX {
        return Err(format!("it has more than {FILES_MAX} files or {DEPTH_MAX} folders deep"));
    }
    let Some(entries) = disk.list(dir) else { return Err("it holds a link, or a name too long to read".into()) };
    for e in entries {
        // (a link, a device, a name that cannot be read: it fails the hash; a dot file counts too: not shipped)
        let Some(name) = e.name.filter(|_| e.kind != EntryKind::Other) else {
            return Err("it holds a link, or a name too long to read".into());
        };
        let sub = if rel.is_empty() { name.clone() } else { format!("{rel}/{name}") };
        if e.kind == EntryKind::Dir {
            walk(disk, &dir.join(&name), &sub, depth + 1, out)?;
            continue;
        }
        if out.len() >= FILES_MAX {
            return Err(format!("it has more than {FILES_MAX} files or {DEPTH_MAX} folders deep"));
        }
        out.push(sub);
    }
    Ok(())
}

/// The tree hash of a folder's files (`nx2/system_mods.py` `tree_hash`), and each file's bytes as hashed when `keep`.
pub fn tree_hash(disk: &dyn Disk, folder: &Path, keep: bool) -> Result<(String, Vec<Kept>), String> {
    let mut rels = Vec::new();
    walk(disk, folder, "", 0, &mut rels)?;
    if rels.is_empty() {
        return Err("its folder is empty, or cannot be read".into());
    }
    rels.sort_unstable_by(|a, b| a.as_bytes().cmp(b.as_bytes()));
    let mut list = String::new();
    let mut kept = Vec::new();
    for rel in rels {
        // (read as a mod's module is read: inside its folder, never through a link, at every part of the path)
        let data = disk.read_inside(folder, &rel, FILE_MAX).map_err(|e| format!("{rel}: {e}"))?;
        list.push_str(&rel);
        list.push('\n');
        list.push_str(&hex(&sha256(&data)));
        list.push('\n');
        if keep {
            kept.push(Kept { rel, data });
        }
    }
    Ok((hex(&sha256(list.as_bytes())), kept))
}

/// Whether `folder` is the system mod `name` of this build.
pub fn verify(disk: &dyn Disk, table: &SystemTable, folder: &Path, name: &str) -> Result<(), SystemError> {
    let e = table.entry(name).ok_or(SystemError::NotInTable)?;
    let (found, _) = tree_hash(disk, folder, false).map_err(SystemError::Unreadable)?;
    if found != e.sha256 {
        return Err(SystemError::Changed { found, want: e.sha256.to_string() });
    }
    Ok(())
}

/// The files of `folder` that hash to the build's entry for `name` (what a start runs with its trust: the
/// TypeScript compiled ahead from them), or none.
#[must_use]
pub fn trusted_files(disk: &dyn Disk, table: &SystemTable, folder: &Path, name: &str) -> Vec<Kept> {
    let Some(e) = table.entry(name) else { return Vec::new() };
    match tree_hash(disk, folder, true) {
        Ok((h, kept)) if h == e.sha256 => kept,
        _ => Vec::new(),
    }
}

/// Whether system mod `name` is switched off for this run: its `offSwitch` says `0` or `false`, or
/// `HOS_SYSTEM_MODS_OFF` names it (or is `*`).
#[must_use]
pub fn switched_off(entry: &SystemEntry, switch: &dyn Fn(&str) -> Option<String>) -> bool {
    if let Some(sw) = &entry.off_switch
        && let Some(v) = switch(sw)
        && (v == "0" || v == "false")
    {
        return true;
    }
    let Some(v) = switch("HOS_SYSTEM_MODS_OFF") else { return false };
    v.split([',', ' ']).filter(|p| !p.is_empty()).any(|p| p == "*" || p == entry.name)
}

/// One script system mod the scan looked at.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Scanned {
    /// Its id, `"system/<name>"`.
    pub id: String,
    /// Its folder.
    pub folder: PathBuf,
    /// Its table entry.
    pub entry: SystemEntry,
    /// Why it is refused, `None` when its files are the build's.
    pub refused: Option<String>,
}

/// What a scan of `system_mods/` found.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Scan {
    /// The table's mods looked at this start that are installed, in the table's order.
    pub found: Vec<Scanned>,
    /// The table's mods looked at and missing (their folder is not there).
    pub missing: Vec<String>,
    /// Folders there that are in no build's table: never read.
    pub strangers: Vec<String>,
}

/// The script system mods of this start: with a mod of the player's (`player_mods`), every one of the table's; with
/// none (or Safe start's `always_only`), the ones that load without (`always`). Nothing is read when none is.
#[must_use]
pub fn scan(
    disk: &dyn Disk,
    table: &SystemTable,
    game_dir: &Path,
    player_mods: bool,
    always_only: bool,
    switch: &dyn Fn(&str) -> Option<String>,
) -> Scan {
    let looked = |e: &SystemEntry| !switched_off(e, switch) && (player_mods || e.always) && (!always_only || e.always);
    let mut out = Scan::default();
    if !table.mods.iter().any(looked) {
        return out; // (a game with no mods of the player's: nothing is read)
    }
    let base = game_dir.join("system_mods");
    if !always_only && disk.kind(&base) == Some(EntryKind::Dir) {
        for e in disk.list(&base).unwrap_or_default() {
            let name = e.name.unwrap_or_default();
            if table.entry(&name).is_none() {
                out.strangers.push(name);
            }
        }
    }
    for e in table.mods.iter().filter(|&e| looked(e)) {
        let folder = base.join(e.name.as_ref());
        if disk.kind(&folder) != Some(EntryKind::Dir) {
            out.missing.push(e.name.to_string());
            continue;
        }
        let refused = verify(disk, table, &folder, &e.name).err().map(|x| x.to_string());
        out.found.push(Scanned { id: format!("system/{}", e.name), folder, entry: e.clone(), refused });
    }
    out
}

/// SHA-256 of `data` (FIPS 180-4).
#[must_use]
pub fn sha256(data: &[u8]) -> [u8; 32] {
    const K: [u32; 64] = [
        0x428a_2f98,
        0x7137_4491,
        0xb5c0_fbcf,
        0xe9b5_dba5,
        0x3956_c25b,
        0x59f1_11f1,
        0x923f_82a4,
        0xab1c_5ed5,
        0xd807_aa98,
        0x1283_5b01,
        0x2431_85be,
        0x550c_7dc3,
        0x72be_5d74,
        0x80de_b1fe,
        0x9bdc_06a7,
        0xc19b_f174,
        0xe49b_69c1,
        0xefbe_4786,
        0x0fc1_9dc6,
        0x240c_a1cc,
        0x2de9_2c6f,
        0x4a74_84aa,
        0x5cb0_a9dc,
        0x76f9_88da,
        0x983e_5152,
        0xa831_c66d,
        0xb003_27c8,
        0xbf59_7fc7,
        0xc6e0_0bf3,
        0xd5a7_9147,
        0x06ca_6351,
        0x1429_2967,
        0x27b7_0a85,
        0x2e1b_2138,
        0x4d2c_6dfc,
        0x5338_0d13,
        0x650a_7354,
        0x766a_0abb,
        0x81c2_c92e,
        0x9272_2c85,
        0xa2bf_e8a1,
        0xa81a_664b,
        0xc24b_8b70,
        0xc76c_51a3,
        0xd192_e819,
        0xd699_0624,
        0xf40e_3585,
        0x106a_a070,
        0x19a4_c116,
        0x1e37_6c08,
        0x2748_774c,
        0x34b0_bcb5,
        0x391c_0cb3,
        0x4ed8_aa4a,
        0x5b9c_ca4f,
        0x682e_6ff3,
        0x748f_82ee,
        0x78a5_636f,
        0x84c8_7814,
        0x8cc7_0208,
        0x90be_fffa,
        0xa450_6ceb,
        0xbef9_a3f7,
        0xc671_78f2,
    ];
    let mut h: [u32; 8] =
        [0x6a09_e667, 0xbb67_ae85, 0x3c6e_f372, 0xa54f_f53a, 0x510e_527f, 0x9b05_688c, 0x1f83_d9ab, 0x5be0_cd19];
    let mut msg = data.to_vec();
    let bits = (data.len() as u64).wrapping_mul(8);
    msg.push(0x80);
    while msg.len() % 64 != 56 {
        msg.push(0);
    }
    msg.extend_from_slice(&bits.to_be_bytes());
    for block in msg.as_chunks::<64>().0 {
        let mut w = [0u32; 64];
        for (i, word) in block.as_chunks::<4>().0.iter().enumerate() {
            w[i] = u32::from_be_bytes([word[0], word[1], word[2], word[3]]);
        }
        for i in 16..64 {
            let s0 = w[i - 15].rotate_right(7) ^ w[i - 15].rotate_right(18) ^ (w[i - 15] >> 3);
            let s1 = w[i - 2].rotate_right(17) ^ w[i - 2].rotate_right(19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16].wrapping_add(s0).wrapping_add(w[i - 7]).wrapping_add(s1);
        }
        let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut hh] = h;
        for i in 0..64 {
            let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
            let ch = (e & f) ^ (!e & g);
            let t1 = hh.wrapping_add(s1).wrapping_add(ch).wrapping_add(K[i]).wrapping_add(w[i]);
            let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
            let maj = (a & b) ^ (a & c) ^ (b & c);
            let t2 = s0.wrapping_add(maj);
            hh = g;
            g = f;
            f = e;
            e = d.wrapping_add(t1);
            d = c;
            c = b;
            b = a;
            a = t1.wrapping_add(t2);
        }
        for (x, y) in h.iter_mut().zip([a, b, c, d, e, f, g, hh]) {
            *x = x.wrapping_add(y);
        }
    }
    let mut out = [0u8; 32];
    for (i, v) in h.iter().enumerate() {
        out[i * 4..i * 4 + 4].copy_from_slice(&v.to_be_bytes());
    }
    out
}

/// Bytes as lower-case hex.
#[must_use]
pub fn hex(b: &[u8]) -> String {
    use std::fmt::Write as _;
    b.iter().fold(String::with_capacity(b.len() * 2), |mut s, x| {
        let _ = write!(s, "{x:02x}");
        s
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::disk::MemDisk;

    /// The builder installs a script system mod's shipped files (the schema crate's pick, build-driver's
    /// system_mod_files) and the table was hashed by the schema crate; the game hashes the installed folder with its
    /// own code here. The two must agree on every system mod of the tree, or the game refuses its own mods.
    #[test]
    fn the_games_hash_of_an_installed_system_mod_is_the_tables() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../..");
        let out = Path::new(env!("OUT_DIR")).join("system-mods-installed");
        let _ = std::fs::remove_dir_all(&out);
        for m in built::SYSTEM_MODS.iter() {
            let src = root.join("game/mods").join(m.name);
            let dst = out.join(m.name);
            for rel in schema::system_mods::shipped_files(&src).unwrap() {
                let to = rel.split('/').fold(dst.clone(), |p, part| p.join(part));
                std::fs::create_dir_all(to.parent().unwrap()).unwrap();
                std::fs::copy(rel.split('/').fold(src.clone(), |p, part| p.join(part)), &to).unwrap();
            }
            let (got, _) = tree_hash(&crate::disk::OsDisk, &dst, false).unwrap();
            assert_eq!(got, m.sha256, "system_mods/{}: the game's hash of the installed files", m.name);
        }
        let _ = std::fs::remove_dir_all(&out);
    }

    #[test]
    fn sha256_vectors() {
        assert_eq!(hex(&sha256(b"")), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        assert_eq!(hex(&sha256(b"abc")), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        let long = vec![b'a'; 1000];
        assert_eq!(hex(&sha256(&long)), "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3");
    }

    fn table(sha: String) -> SystemTable {
        SystemTable {
            mods: vec![SystemEntry {
                name: "inspector".into(),
                sha256: sha.into(),
                on: true,
                always: false,
                required: false,
                legacy_switch: None,
                off_switch: Some("HOS_INSPECTOR".into()),
                setting_switches: Vec::new().into(),
            }]
            .into(),
            ipc: Vec::new().into(),
        }
    }

    #[test]
    fn trusted_only_when_the_tree_is_the_builds() {
        let d = MemDisk::new();
        d.put("/g/system_mods/inspector/mod.json", "{}");
        d.put("/g/system_mods/inspector/src/main.ts", "x");
        d.put("/g/system_mods/stranger/mod.json", "{}");
        let folder = Path::new("/g/system_mods/inspector");
        // (the hash by its definition: each file's path and hash, sorted)
        let list = format!("mod.json\n{}\nsrc/main.ts\n{}\n", hex(&sha256(b"{}")), hex(&sha256(b"x")));
        let want = hex(&sha256(list.as_bytes()));
        assert_eq!(tree_hash(&d, folder, false).unwrap().0, want);
        let t = table(want);
        let none = |_: &str| None;
        let s = scan(&d, &t, Path::new("/g"), true, false, &none);
        assert_eq!(s.found.len(), 1);
        assert_eq!(s.found[0].refused, None);
        assert_eq!(s.strangers, ["stranger"]);
        assert!(scan(&d, &t, Path::new("/g"), false, false, &none).found.is_empty(), "with-mods: not without one");
        d.put("/g/system_mods/inspector/src/extra.ts", "y");
        assert_eq!(verify(&d, &t, folder, "inspector").unwrap_err().code(), 3);
        d.put_link("/g/system_mods/inspector/src/link.ts");
        assert_eq!(verify(&d, &t, folder, "inspector").unwrap_err().code(), 2);
        let off = |k: &str| (k == "HOS_INSPECTOR").then(|| "0".to_owned());
        assert!(scan(&d, &t, Path::new("/g"), true, false, &off).found.is_empty());
    }
}
