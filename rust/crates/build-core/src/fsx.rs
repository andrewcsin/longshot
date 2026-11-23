//! File operations a build must make safe against a stopped run, a full disk, a second program in the folder.
//!
//! A file the build writes is whole or not there: it is written beside its place and renamed over it
//! ([`write_atomic`]), so a run stopped half way never leaves half a file that the next one takes for done (the lift's
//! "cut short" checks exist because of that). A file that is the same as before is not touched ([`write_if_changed`]),
//! so its date stays and nothing that depends on it is rebuilt.

use crate::Result;
use crate::error::IoContext;
use std::fs;
use std::io::Write;
use std::path::{Path, PathBuf};

/// `path`'s parent, made if it is missing.
fn parent_made(path: &Path) -> Result<()> {
    match path.parent().filter(|p| !p.as_os_str().is_empty()) {
        Some(dir) => fs::create_dir_all(dir).at(dir),
        None => Ok(()),
    }
}

/// The temporary name `path` is written to before it takes its place: beside it, so the rename stays on one drive.
fn temporary(path: &Path) -> PathBuf {
    let mut name = path.file_name().map(|n| n.to_os_string()).unwrap_or_default();
    name.push(format!(".{}.tmp", std::process::id()));
    path.with_file_name(name)
}

/// `bytes` written to `path` whole: to a temporary file beside it, flushed to the disk, then renamed over it.
pub fn write_atomic(path: &Path, bytes: &[u8]) -> Result<()> {
    parent_made(path)?;
    let tmp = temporary(path);
    let written = (|| {
        let mut f = fs::File::create(&tmp)?;
        f.write_all(bytes)?;
        f.sync_all()
    })();
    if let Err(e) = written {
        let _ = fs::remove_file(&tmp);
        return Err(crate::Error::io(path, e));
    }
    fs::rename(&tmp, path).map_err(|e| {
        let _ = fs::remove_file(&tmp);
        crate::Error::io(path, e)
    })
}

/// `bytes` written to `path` only if it holds something else (or nothing): whether it was written.
pub fn write_if_changed(path: &Path, bytes: &[u8]) -> Result<bool> {
    match fs::read(path) {
        Ok(old) if old == bytes => Ok(false),
        _ => write_atomic(path, bytes).map(|()| true),
    }
}

/// A folder and everything under it removed; nothing to do if it is not there.
pub fn remove_tree(path: &Path) -> Result<()> {
    match fs::remove_dir_all(path) {
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(crate::Error::io(path, e)),
        _ => Ok(()),
    }
}

/// A file removed; nothing to do if it is not there.
pub fn remove_file(path: &Path) -> Result<()> {
    match fs::remove_file(path) {
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(crate::Error::io(path, e)),
        _ => Ok(()),
    }
}

/// How a file got to its place.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Placed {
    /// A hard link to the source (the same data, no copy).
    Linked,
    /// A copy.
    Copied,
}

/// `from` hard-linked at `to`, or copied where a link is refused (another drive, a file system without links, a
/// sandbox): the romfs in a game folder is linked to the unpacked one, not copied (26 GB).
pub fn link_or_copy(from: &Path, to: &Path) -> Result<Placed> {
    parent_made(to)?;
    remove_file(to)?;
    match fs::hard_link(from, to) {
        Ok(()) => Ok(Placed::Linked),
        Err(_) => fs::copy(from, to).at(to).map(|_| Placed::Copied),
    }
}

/// Every file under `dir`, relative to it, sorted (a stable order: what the caches and the lists are made from).
pub fn files_under(dir: &Path) -> Result<Vec<PathBuf>> {
    fn walk(base: &Path, dir: &Path, out: &mut Vec<PathBuf>) -> Result<()> {
        for entry in fs::read_dir(dir).at(dir)? {
            let entry = entry.at(dir)?;
            let path = entry.path();
            let kind = entry.file_type().at(&path)?;
            if kind.is_dir() {
                walk(base, &path, out)?;
            } else {
                out.push(path.strip_prefix(base).unwrap_or(&path).to_path_buf());
            }
        }
        Ok(())
    }
    let mut out = Vec::new();
    walk(dir, dir, &mut out)?;
    out.sort();
    Ok(out)
}

/// A tree of files placed under `to` as it is under `from`, each linked where it can be, else copied.
pub fn link_tree(from: &Path, to: &Path) -> Result<Placed> {
    let mut how = Placed::Linked;
    for rel in files_under(from)? {
        if link_or_copy(&from.join(&rel), &to.join(&rel))? == Placed::Copied {
            how = Placed::Copied;
        }
    }
    Ok(how)
}

/// A tree of files copied under `to` as it is under `from`.
pub fn copy_tree(from: &Path, to: &Path) -> Result<()> {
    for rel in files_under(from)? {
        let dst = to.join(&rel);
        parent_made(&dst)?;
        fs::copy(from.join(&rel), &dst).at(&dst)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn scratch(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("build-core-fsx-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn an_atomic_write_leaves_no_temporary_and_an_unchanged_file_is_not_written() {
        let d = scratch("atomic");
        let p = d.join("a/b.txt");
        write_atomic(&p, b"one").unwrap();
        assert_eq!(fs::read(&p).unwrap(), b"one");
        assert!(!write_if_changed(&p, b"one").unwrap());
        assert!(write_if_changed(&p, b"two").unwrap());
        assert_eq!(files_under(&d).unwrap(), [PathBuf::from("a/b.txt")]);
        fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn a_tree_is_linked_or_copied_whole() {
        let d = scratch("tree");
        write_atomic(&d.join("src/x/1"), b"1").unwrap();
        write_atomic(&d.join("src/2"), b"2").unwrap();
        link_tree(&d.join("src"), &d.join("dst")).unwrap();
        copy_tree(&d.join("src"), &d.join("cp")).unwrap();
        for t in ["dst", "cp"] {
            assert_eq!(files_under(&d.join(t)).unwrap(), files_under(&d.join("src")).unwrap());
            assert_eq!(fs::read(d.join(t).join("x/1")).unwrap(), b"1");
        }
        fs::remove_dir_all(&d).unwrap();
    }
}
