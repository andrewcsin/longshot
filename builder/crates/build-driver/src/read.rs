//! The read stage over the game-files and image crates: the [`GameFiles`] the builder runs with.

use crate::options::GameSource;
use crate::stages::{Check, Disk, GameFiles, GameRead, Patches, RomfsPlaced};
use build_core::report::Reporter;
use build_core::{IoContext, Result, fsx};
use game_files::nup::{self, Nup, Part};
use game_files::{checks, disk, nso, patches, romfs, title};
use std::collections::BTreeSet;
use std::path::Path;

/// The read stage.
#[derive(Clone, Copy, Debug, Default)]
pub struct ReadStage;

impl GameFiles for ReadStage {
    fn check(&self, game: &GameSource) -> Result<Check> {
        let (ok, build, text) = match game {
            GameSource::Nup(p) => checks::check(Some(p), None)?,
            GameSource::Folder { exefs, .. } => checks::check(None, Some(exefs))?,
        };
        Ok(Check { ok, build, text })
    }

    fn disk(&self, folder: &Path) -> Disk {
        Disk { free: disk::free_bytes(folder), spinning: disk::spinning(folder) }
    }

    fn check_writable(&self, out: &Path) -> Result<()> {
        checks::check_writable(out)
    }

    fn read_exefs(&self, game: &GameSource, exefs: &Path, out: &Path, r: &Reporter) -> Result<GameRead> {
        read_exefs_of(game, exefs, out, r, &[checks::SUPPORTED_BUILD])
    }

    fn patches(&self, exefs: &Path, out: &Path, user: Option<&Path>, tables: &Path, r: &Reporter) -> Result<Patches> {
        let main = nso::Nso::load(&exefs.join("main"))?;
        let cx = patches::Context::new(out, user, crate::env);
        let mut files = patches::collect(&main, &cx, &mut |l| r.log(l))?;
        if !files.is_empty() {
            crate::clashes::refuse(&main, &sites::Tables::new(tables), &mut files)?;
        }
        let applied = files.iter().filter(|f| f.kind.applies()).count();
        let list = if files.is_empty() { String::new() } else { patches::list_text(&files) };
        Ok(Patches { files: patches::to_json(&files), list, applied })
    }

    fn image(&self, exefs: &Path, p: &Patches, hle: &BTreeSet<String>, image: &Path, r: &Reporter) -> Result<()> {
        let files = if p.files.is_empty() { Vec::new() } else { patches::from_json(&p.files)? };
        let opts = image::build::Options { hle: hle.clone(), ..Default::default() };
        let built = image::build::build_from_exefs(exefs, &files, &opts)?;
        built.write(image)?;
        r.log(format!(
            "image: {} modules, {} MB, {} hooks, {} unresolved imports",
            built.modules.len(),
            built.mem.len() >> 20,
            built.hooks.len(),
            built.unresolved.len()
        ));
        Ok(())
    }

    fn romfs(&self, game: &GameSource, out: &Path, r: &Reporter) -> Result<RomfsPlaced> {
        match game {
            GameSource::Nup(p) => {
                let n = Nup::open(p)?;
                let t = n.pick_title(None)?;
                let (done, kept) = romfs::index_or_keep(&n, t, out, &mut |_| {})?;
                if kept {
                    r.log("romfs: the game folder's index is of this .nup, made by these rules: kept");
                }
                let index = romfs::Index::open(&out.join(romfs::INDEX_FILE))?;
                checks::check_game_romfs(&checks::Romfs::Index(&index), &format!("Your .nup file {}", p.display()))?;
                let note = out.join(checks::DAMAGED_NOTE);
                if done.stand_ins.is_empty() {
                    fsx::remove_file(&note)?;
                } else {
                    fsx::write_atomic(&note, checks::damaged_note(&done.stand_ins).as_bytes())?;
                    checks::unresolved(&done.stand_ins)?;
                }
                // (the game reads a romfs folder beside it before the index (host/hos_main.c): the links a build from a
                // dump folder made there go, as that build removes the index)
                if out.join("romfs").is_dir() {
                    r.log("the game folder's romfs folder, a dump's linked by a build before, removed: the .nup's is read");
                    fsx::remove_tree(&out.join("romfs"))?;
                }
                Ok(RomfsPlaced {
                    files: done.entries,
                    bytes: done.bytes,
                    stood_in: done.stand_ins.iter().map(|s| s.damaged.clone()).collect(),
                })
            }
            GameSource::Folder { romfs: from, .. } => {
                checks::check_romfs_folder(from)?;
                checks::refuse_dump_links(from)?;
                fsx::remove_file(&out.join(romfs::INDEX_FILE))?; // (a folder's romfs: no index read over it)
                // (hard links, no copy: where a link is refused, another drive, it is a copy of 26 GB)
                let how = fsx::link_tree(from, &out.join("romfs"))?;
                if how == fsx::Placed::Copied {
                    r.warn(
                        "romfs_copied",
                        "The romfs was copied into the game folder (it is on another drive): 26 GB.",
                    );
                }
                let files = fsx::files_under(from)?.len();
                Ok(RomfsPlaced { files, ..RomfsPlaced::default() })
            }
        }
    }
}

/// The read stage's exefs ([`GameFiles::read_exefs`]) for a game of one of `builds` (each a build id's start): the
/// builder's own asks for the supported build alone; a test's synthetic game is a build of its own
/// (builder/crates/synthetic-game).
pub fn read_exefs_of(game: &GameSource, exefs: &Path, out: &Path, r: &Reporter, builds: &[&str]) -> Result<GameRead> {
    // (made again from nothing: a module an earlier build or another dump left would be loaded with these)
    fsx::remove_tree(exefs)?;
    let mut read = GameRead::default();
    match game {
        GameSource::Nup(p) => {
            let n = Nup::open(p)?;
            let t = n.pick_title(None)?;
            // (beside its place, then renamed: a read stopped half way leaves no exefs that looks whole)
            let part = exefs.with_extension("part");
            fsx::remove_tree(&part)?;
            nup::extract(&n, t, &part, Some(Part::Exefs), &mut |_| {})?;
            std::fs::rename(part.join(Part::Exefs.name()), exefs).at(exefs)?;
            fsx::remove_tree(&part)?;
            // (the game's own name and icon: nothing here stops a build)
            match title::from_nup(&n) {
                Ok(Some((name, icon))) => {
                    title::keep(out, &name, icon.as_deref())?;
                    read.title = Some(name);
                }
                Ok(None) => {}
                Err(e) => r.log(format!("the game's name and icon could not be read from the .nup ({e})")),
            }
        }
        GameSource::Folder { exefs: from, .. } => {
            checks::refuse_dump_links(from)?;
            fsx::copy_tree(from, exefs)?; // (unpacked in the copy: the player's dump stays as it is)
            for rel in fsx::files_under(exefs)? {
                nso::unpack_in_place(&exefs.join(rel))?;
            }
        }
    }
    checks::check_modules(exefs)?;
    checks::check_build_in(exefs, builds)?;
    read.build_id = checks::main_build_id(exefs)?;
    let (name, icon) = title::kept(out);
    r.log(format!(
        "the game: build {}, named {}, {}",
        &read.build_id[..read.build_id.len().min(8)],
        name.as_deref().unwrap_or("Longshot"),
        if icon.is_some() { "with its icon" } else { "no icon" }
    ));
    Ok(read)
}
