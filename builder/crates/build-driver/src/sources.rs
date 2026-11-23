//! What a release's longshot-builder carries: everything a player's PC builds the game with. The sources the compile
//! reads (host/, gpu/, the third-party code and assets the build reads, the release's name), the prebuilt third-party
//! objects, and the build tools, embedded in the program as one pack (`scripts/longshot_builder.py sources` makes it;
//! the longshot-builder crate's build.rs embeds the file `LONGSHOT_SOURCES` names). A developer's build carries none and
//! builds from a checkout (`--root`, `LONGSHOT_ROOT`, or the checkout the program is in).
//!
//! The pack is made of members, each a zstd frame of its own, so that a release whose tools (or most of whose sources)
//! did not change has the same bytes for those members, and a delta from the last release (`zstd --patch-from`) is
//! small:
//! - `tree/<part>`: the build's tree.
//! - `tools/<name>`: a build tool, at `tools/<name>/` in the tree ([`tool_dir`]). Each is unpacked once into
//!   `<cache>/tools/<name>-<its hash>/` and hard-linked from there into the tree, so the next release that carries the
//!   same tool unpacks nothing of it.
//!
//! The tree is `<cache>/sources/<the members' hash>/`, the build's root ([`crate::layout::tree_root`]).
//!
//! Each folder is unpacked once, its members' and every file's SHA-256 checked, into a folder of its own, put in place
//! whole (a rename) once it is complete, its [`COMPLETE`] note written last. A command that finds its folders there
//! reads the pack's table alone (the tree's hash is of the members' recorded hashes): nothing of the pack's hundreds
//! of MB is hashed again. Each use marks its folders ([`USED`]); a folder no release used for a while goes, the last
//! [`KEEP`] kept.
//!
//! ```text
//! the pack:    PACK_MAGIC, u32 members (LE), then for each: u16 name length, name, u64 offset, u64 length (from the
//!              pack's start, LE), 32 bytes SHA-256 of the member's bytes; then the members' bytes
//! a member:    one zstd frame of: MAGIC, then for each file: u16 path length (LE), path (UTF-8, / separated,
//!              relative), u8 mode (0 plain, 1 executable, 2 a relative symbolic link inside the member, its target
//!              the bytes; Unix only), u64 size (LE), 32 bytes SHA-256, the bytes; then u16 0,
//!              u64 the number of files (LE)
//! ```

use build_core::{Error, IoContext, Result, fsx};
use sha2::{Digest, Sha256};
use std::collections::BTreeMap;
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::{Mutex, OnceLock};

/// The pack's first bytes, its format's version in them.
pub const PACK_MAGIC: &[u8; 8] = b"LSPAK02\n";
/// A member's first bytes (after its zstd frame is undone).
pub const MAGIC: &[u8; 8] = b"LSSRC01\n";
/// In an unpacked folder: written last, the hash it was unpacked from and its files.
pub const COMPLETE: &str = ".complete";
/// In an unpacked folder: touched by each use (its time is the folder's last use).
pub const USED: &str = ".used";
/// How many trees and copies of each tool are kept besides the ones in use.
pub const KEEP: usize = 2;
/// How long a folder no release uses is kept anyway (a build of another release may be using it).
pub const UNUSED_FOR: std::time::Duration = std::time::Duration::from_secs(7 * 86_400);

static EMBEDDED: OnceLock<&'static [u8]> = OnceLock::new();
static TOOLS: Mutex<BTreeMap<String, PathBuf>> = Mutex::new(BTreeMap::new());

/// The pack the program carries (the longshot-builder binary sets it first thing; a developer's build, nothing).
pub fn set_embedded(pack: &'static [u8]) {
    let _ = EMBEDDED.set(pack);
}

/// The pack the program carries; empty when it carries none.
pub fn embedded() -> &'static [u8] {
    EMBEDDED.get().copied().unwrap_or(&[])
}

/// The folder a carried tool was unpacked into by the last [`unpack`], by its member's name (`tools/<name>`).
pub fn tool_dir(name: &str) -> Option<PathBuf> {
    TOOLS.lock().unwrap_or_else(|p| p.into_inner()).get(name).cloned()
}

use build_core::key::to_hex as hex;

/// An unpacked pack.
#[derive(Clone, Debug)]
pub struct Unpacked {
    /// The tree's folder: the build's root.
    pub dir: PathBuf,
    /// The tree's hash (of its members').
    pub hash: String,
    /// The tree's files.
    pub files: u64,
    /// Each carried tool's folder.
    pub tools: BTreeMap<String, PathBuf>,
    /// Folders this call unpacked (the others were there).
    pub fresh: usize,
}

fn bad(why: impl Into<String>) -> Error {
    Error::player(
        "tools_incomplete",
        format!(
            "What this longshot-builder carries could not be unpacked ({}). Download longshot-builder again.",
            why.into()
        ),
    )
}

/// A path a member may name: relative, /-separated, with no `..`, drive or stream in it.
fn path_ok(p: &str) -> bool {
    !p.is_empty()
        && !p.starts_with('/')
        && !p.contains('\\')
        && !p.contains(':')
        && p.split('/').all(|c| !c.is_empty() && c != "." && c != "..")
}

/// The first folder of `rel` under `dir` that is a symbolic link already there: nothing is written through a link a
/// member wrote (`a/b -> ..`, then `a/b/c -> ..`, would escape the folder).
fn through_link(dir: &Path, rel: &str) -> Option<String> {
    let mut at = dir.to_path_buf();
    let mut so_far = Vec::new();
    for part in rel.split('/') {
        at.push(part);
        so_far.push(part);
        if std::fs::symlink_metadata(&at).is_ok_and(|m| m.file_type().is_symlink()) {
            return Some(so_far.join("/"));
        }
    }
    None
}

/// A link at `rel` to `target` stays inside its folder: relative, its `..` never climbing above the folder.
fn link_inside(rel: &str, target: &str) -> bool {
    if target.is_empty() || target.starts_with('/') || target.contains('\\') || target.contains(':') {
        return false;
    }
    let mut depth = rel.split('/').count() as i64 - 1;
    for c in target.split('/') {
        match c {
            "" | "." => {}
            ".." => depth -= 1,
            _ => depth += 1,
        }
        if depth < 0 {
            return false;
        }
    }
    true
}

fn read_exact(r: &mut impl Read, n: usize) -> Result<Vec<u8>> {
    let mut b = vec![0; n];
    r.read_exact(&mut b).map_err(|e| bad(e.to_string()))?;
    Ok(b)
}

fn le_u64(b: &[u8]) -> u64 {
    u64::from_le_bytes(b.try_into().unwrap_or_default())
}

/// One member of the pack.
struct Member<'a> {
    name: String,
    bytes: &'a [u8],
    sha: String,
}

/// The pack's members, from its table (their bytes are checked when they are unpacked: [`place`]).
fn members(pack: &[u8]) -> Result<Vec<Member<'_>>> {
    let short = || bad("the pack ends early");
    if pack.get(..8) != Some(&PACK_MAGIC[..]) {
        return Err(bad("not a pack of this format"));
    }
    let count = u32::from_le_bytes(pack.get(8..12).ok_or_else(short)?.try_into().unwrap_or_default()) as usize;
    let mut at = 12;
    let mut out = Vec::with_capacity(count);
    for _ in 0..count {
        let len = u16::from_le_bytes(pack.get(at..at + 2).ok_or_else(short)?.try_into().unwrap_or_default()) as usize;
        at += 2;
        let name = std::str::from_utf8(pack.get(at..at + len).ok_or_else(short)?)
            .map_err(|_| bad("a member's name is not UTF-8"))?
            .to_string();
        at += len;
        let head = pack.get(at..at + 48).ok_or_else(short)?;
        let (off, n) = (le_u64(&head[..8]) as usize, le_u64(&head[8..16]) as usize);
        let want = hex(&head[16..48]);
        at += 48;
        let bytes = pack.get(off..off.checked_add(n).ok_or_else(short)?).ok_or_else(short)?;
        let ok = name.strip_prefix("tree/").or_else(|| name.strip_prefix("tools/")).is_some_and(path_ok);
        if !ok {
            return Err(bad(format!("a member named {name:?}")));
        }
        out.push(Member { name, bytes, sha: want });
    }
    Ok(out)
}

/// `members` unpacked together into `dir` with `links` (a folder's files linked at a path in it), unless it is there
/// already, complete with `key`; whether it was unpacked now, and its files.
fn place(members: &[&Member<'_>], key: &str, dir: &Path, links: &[(PathBuf, PathBuf)]) -> Result<(bool, u64)> {
    let complete = |d: &Path| {
        let note = std::fs::read_to_string(d.join(COMPLETE)).unwrap_or_default();
        let mut w = note.split_whitespace();
        (w.next() == Some(key)).then(|| w.next().and_then(|n| n.parse().ok()).unwrap_or(0))
    };
    if let Some(n) = complete(dir) {
        return Ok((false, n));
    }
    for m in members {
        if hex(&Sha256::digest(m.bytes)) != m.sha {
            return Err(bad(format!("{} is damaged", m.name)));
        }
    }
    let parent = dir.parent().unwrap_or(dir);
    std::fs::create_dir_all(parent).at(parent)?;
    let name = dir.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let part = parent.join(format!("{name}.part-{}", std::process::id()));
    let _ = fsx::remove_tree(&part);
    let mut files = 0;
    for m in members {
        match write_files(m, &part) {
            Ok(n) => files += n,
            Err(e) => {
                let _ = fsx::remove_tree(&part);
                return Err(e);
            }
        }
    }
    for (from, rel) in links {
        if let Err(e) = link_dir(from, &part.join(rel)) {
            let _ = fsx::remove_tree(&part);
            return Err(e);
        }
    }
    fsx::write_atomic(&part.join(COMPLETE), format!("{key} {files}\n").as_bytes())?;
    if dir.exists() {
        // (another builder's that just won, or one a stopped unpack left half done: replaced)
        if complete(dir).is_some() {
            let _ = fsx::remove_tree(&part);
            return Ok((false, files));
        }
        fsx::remove_tree(dir)?;
    }
    if let Err(e) = fsx::rename(&part, dir) {
        let _ = fsx::remove_tree(&part);
        if complete(dir).is_none() {
            return Err(Error::io(dir, e));
        }
        return Ok((false, files));
    }
    Ok((true, files))
}

/// The tree's hash: of its members' names and recorded hashes (the pack's table alone).
fn tree_hash(all: &[Member<'_>]) -> String {
    let mut h = Sha256::new();
    for m in all {
        h.update(m.name.as_bytes());
        h.update(m.sha.as_bytes());
    }
    hex(&h.finalize())
}

/// Whether [`unpack`] of `pack` into `cache` would unpack its tree now (the first run of a release: seconds, minutes
/// on a hard drive), from the pack's table alone. A pack it cannot read: true (the unpack says why).
pub fn unpacks_now(pack: &[u8], cache: &Path) -> bool {
    let Ok(all) = members(pack) else { return true };
    let hash = tree_hash(&all);
    let note = std::fs::read_to_string(cache.join("sources").join(&hash[..16]).join(COMPLETE)).unwrap_or_default();
    note.split_whitespace().next() != Some(hash.as_str())
}

/// The release a pack carries (its tree's `VERSION`, in its `tree/files` member: a few small files, decoded alone) and
/// its tree's hash (16 digits); `None` when it carries none.
pub fn carried_release(pack: &[u8]) -> Option<(String, String)> {
    let all = members(pack).ok()?;
    let hash = tree_hash(&all)[..16].to_string();
    let files = all.iter().find(|m| m.name == "tree/files")?;
    if hex(&Sha256::digest(files.bytes)) != files.sha {
        return None;
    }
    let mut z = ruzstd::decoding::StreamingDecoder::new(files.bytes).ok()?;
    if read_exact(&mut z, MAGIC.len()).ok()? != MAGIC {
        return None;
    }
    loop {
        let len = u16::from_le_bytes(read_exact(&mut z, 2).ok()?.try_into().ok()?) as usize;
        if len == 0 {
            return None;
        }
        let rel = String::from_utf8(read_exact(&mut z, len).ok()?).ok()?;
        let _mode = read_exact(&mut z, 1).ok()?;
        let size = le_u64(&read_exact(&mut z, 8).ok()?);
        let _sha = read_exact(&mut z, 32).ok()?;
        // (a top-level file is small; anything larger here is not a pack of this format)
        let bytes = read_exact(&mut z, usize::try_from(size).ok().filter(|&n| n <= 16 << 20)?).ok()?;
        if rel == "VERSION" {
            return Some((String::from_utf8_lossy(&bytes).trim().to_string(), hash));
        }
    }
}

/// `pack` unpacked into the cache: its tree into `<cache>/sources/<hash>/` with each tool at `tools/<name>/` in it,
/// hard-linked from `<cache>/tools/<name>-<hash>/`, each folder unpacked only when it is not there already. Two
/// builders at once each unpack into a folder of their own and the first rename wins; a stopped one leaves a folder
/// with no [`COMPLETE`] note, never taken for a finished one.
pub fn unpack(pack: &[u8], cache: &Path) -> Result<Unpacked> {
    let all = members(pack)?;
    let tree: Vec<&Member<'_>> = all.iter().filter(|m| m.name.starts_with("tree/")).collect();
    if tree.is_empty() {
        return Err(bad("no tree in it"));
    }
    let tool_members: Vec<&Member<'_>> = all.iter().filter(|m| m.name.starts_with("tools/")).collect();
    let hash = tree_hash(&all);
    let dir = cache.join("sources").join(&hash[..16]);
    let mut fresh = 0;
    let mut cached = BTreeMap::new();
    let tools: BTreeMap<String, PathBuf> = tool_members
        .iter()
        .map(|m| {
            let name = m.name["tools/".len()..].to_string();
            (name.clone(), dir.join("tools").join(&name))
        })
        .collect();
    // (each tool once in the cache: the tree links its files)
    let complete_tree = std::fs::read_to_string(dir.join(COMPLETE))
        .ok()
        .is_some_and(|n| n.split_whitespace().next() == Some(hash.as_str()));
    if !complete_tree {
        for m in &tool_members {
            let name = &m.name["tools/".len()..];
            let at = cache.join("tools").join(format!("{name}-{}", &m.sha[..16]));
            fresh += usize::from(place(&[*m], &m.sha, &at, &[])?.0);
            cached.insert(name.to_string(), at);
        }
    }
    let links: Vec<(PathBuf, PathBuf)> =
        cached.iter().map(|(name, at)| (at.clone(), PathBuf::from("tools").join(name))).collect();
    let (fresh_tree, files) = place(&tree, &hash, &dir, &links)?;
    fresh += usize::from(fresh_tree);
    *TOOLS.lock().unwrap_or_else(|p| p.into_inner()) = tools.clone();
    // (this release's folders marked used, and the others no release used for a while let go)
    let mut current = vec![dir.clone()];
    for m in &tool_members {
        current.push(cache.join("tools").join(format!("{}-{}", &m.name["tools/".len()..], &m.sha[..16])));
    }
    for d in &current {
        let _ = std::fs::write(d.join(USED), b"");
    }
    prune(&cache.join("sources"), &current, |_| String::new());
    // (each tool's copies apart: `<name>-<hash>`)
    prune(&cache.join("tools"), &current, |n| n.rsplit_once('-').map_or(n, |x| x.0).to_string());
    Ok(Unpacked { dir, hash, files, tools, fresh })
}

/// When a folder of the cache was last used: its [`USED`] mark's time, else its [`COMPLETE`] note's.
fn last_used(d: &Path) -> Option<std::time::SystemTime> {
    [USED, COMPLETE].iter().find_map(|f| std::fs::metadata(d.join(f)).and_then(|m| m.modified()).ok())
}

/// The folders under `parent` beside `current` let go when no use is recent: within each group (`group` of a folder's
/// name) the [`KEEP`] used last stay, and any used within [`UNUSED_FOR`]. A half unpacked folder (`.part-`) a day old
/// goes too (a stopped unpack's). Nothing here stops a build.
fn prune(parent: &Path, current: &[PathBuf], group: impl Fn(&str) -> String) {
    let now = std::time::SystemTime::now();
    let age = |t: Option<std::time::SystemTime>| t.and_then(|t| now.duration_since(t).ok()).unwrap_or_default();
    let Ok(entries) = std::fs::read_dir(parent) else { return };
    let mut groups: BTreeMap<String, Vec<(std::time::Duration, PathBuf)>> = BTreeMap::new();
    for e in entries.flatten() {
        let (path, name) = (e.path(), e.file_name().to_string_lossy().into_owned());
        if current.contains(&path) || !path.is_dir() {
            continue;
        }
        if name.contains(".part-") {
            let made = std::fs::metadata(&path).and_then(|m| m.modified()).ok();
            if age(made) > std::time::Duration::from_secs(86_400) {
                let _ = fsx::remove_tree(&path);
            }
            continue;
        }
        groups.entry(group(&name)).or_default().push((age(last_used(&path)), path));
    }
    for list in groups.values_mut() {
        list.sort();
        for (a, path) in list.iter().skip(KEEP) {
            if *a > UNUSED_FOR {
                let _ = fsx::remove_tree(path);
            }
        }
    }
}

/// `from`'s files under `to`: hard links (a copy where the drive refuses one), its symbolic links as links.
fn link_dir(from: &Path, to: &Path) -> Result<()> {
    std::fs::create_dir_all(to).at(to)?;
    for e in std::fs::read_dir(from).at(from)? {
        let e = e.at(from)?;
        let (src, dst) = (e.path(), to.join(e.file_name()));
        let kind = e.file_type().at(&src)?;
        if kind.is_symlink() {
            #[cfg(unix)]
            std::os::unix::fs::symlink(std::fs::read_link(&src).at(&src)?, &dst).at(&dst)?;
            #[cfg(not(unix))]
            return Err(bad(format!("a symbolic link, {}, on a system that unpacks none", src.display())));
        } else if kind.is_dir() {
            if e.file_name() != COMPLETE {
                link_dir(&src, &dst)?;
            }
        } else if e.file_name() != COMPLETE {
            fsx::link_or_copy(&src, &dst)?;
        }
    }
    Ok(())
}

/// A member's files written under `dir`, each checked; how many.
fn write_files(m: &Member<'_>, dir: &Path) -> Result<u64> {
    let rel_err = |e: String| bad(format!("{}: {e}", m.name));
    let mut z = ruzstd::decoding::StreamingDecoder::new(m.bytes).map_err(|e| rel_err(e.to_string()))?;
    if read_exact(&mut z, MAGIC.len())? != MAGIC {
        return Err(rel_err("not a member of this format".into()));
    }
    let mut n = 0u64;
    let mut buf = vec![0u8; 1 << 20];
    loop {
        let len = u16::from_le_bytes(read_exact(&mut z, 2)?.try_into().unwrap_or_default()) as usize;
        if len == 0 {
            let count = le_u64(&read_exact(&mut z, 8)?);
            if count != n {
                return Err(rel_err(format!("{n} files, it says {count}")));
            }
            return Ok(n);
        }
        let rel =
            String::from_utf8(read_exact(&mut z, len)?).map_err(|_| rel_err("a path that is not UTF-8".into()))?;
        if !path_ok(&rel) {
            return Err(rel_err(format!("a path outside its folder: {rel:?}")));
        }
        let mode = read_exact(&mut z, 1)?[0];
        let size = le_u64(&read_exact(&mut z, 8)?);
        let want = hex(&read_exact(&mut z, 32)?);
        let path = dir.join(&rel);
        if let Some(link) = through_link(dir, &rel) {
            return Err(rel_err(format!("{rel} goes through the link {link}")));
        }
        if std::fs::symlink_metadata(&path).is_ok() {
            return Err(rel_err(format!("{rel} is there twice")));
        }
        if let Some(parent) = path.parent() {
            std::fs::create_dir_all(parent).at(parent)?;
        }
        if mode == 2 {
            let target = read_exact(&mut z, size as usize)?;
            if hex(&Sha256::digest(&target)) != want {
                return Err(rel_err(format!("{rel} is not the link it should be")));
            }
            let target = String::from_utf8(target).map_err(|_| rel_err(format!("{rel}: a link that is not UTF-8")))?;
            if !link_inside(&rel, &target) {
                return Err(rel_err(format!("{rel} links outside its folder ({target})")));
            }
            #[cfg(unix)]
            std::os::unix::fs::symlink(&target, &path).at(&path)?;
            #[cfg(not(unix))]
            return Err(rel_err(format!("{rel}: a symbolic link, on a system that unpacks none")));
            #[cfg(unix)]
            {
                n += 1;
                continue;
            }
        }
        let mut out = std::fs::File::create(&path).at(&path)?;
        let mut h = Sha256::new();
        let mut left = size;
        while left > 0 {
            let take = left.min(buf.len() as u64) as usize;
            z.read_exact(&mut buf[..take]).map_err(|e| rel_err(format!("{rel}: {e}")))?;
            h.update(&buf[..take]);
            out.write_all(&buf[..take]).at(&path)?;
            left -= take as u64;
        }
        if hex(&h.finalize()) != want {
            return Err(rel_err(format!("{rel} is not the file it should be")));
        }
        #[cfg(unix)]
        if mode == 1 {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o755)).at(&path)?;
        }
        #[cfg(not(unix))]
        let _ = mode;
        n += 1;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A member of `files`, as scripts/longshot_builder.py writes one (its zstd level aside).
    fn member(files: &[(&str, &[u8])]) -> Vec<u8> {
        let mut raw = MAGIC.to_vec();
        for (p, data) in files {
            raw.extend((p.len() as u16).to_le_bytes());
            raw.extend(p.as_bytes());
            raw.push(0);
            raw.extend((data.len() as u64).to_le_bytes());
            raw.extend(Sha256::digest(data));
            raw.extend(*data);
        }
        raw.extend(0u16.to_le_bytes());
        raw.extend((files.len() as u64).to_le_bytes());
        ruzstd::encoding::compress_to_vec(&raw[..], ruzstd::encoding::CompressionLevel::Fastest)
    }

    /// A member of `(path, mode, bytes)` entries (mode 2: a link, its bytes the target).
    #[cfg(unix)]
    fn member_modes(files: &[(&str, u8, &[u8])]) -> Vec<u8> {
        let mut raw = MAGIC.to_vec();
        for (p, mode, data) in files {
            raw.extend((p.len() as u16).to_le_bytes());
            raw.extend(p.as_bytes());
            raw.push(*mode);
            raw.extend((data.len() as u64).to_le_bytes());
            raw.extend(Sha256::digest(data));
            raw.extend(*data);
        }
        raw.extend(0u16.to_le_bytes());
        raw.extend((files.len() as u64).to_le_bytes());
        ruzstd::encoding::compress_to_vec(&raw[..], ruzstd::encoding::CompressionLevel::Fastest)
    }

    fn pack(members: &[(&str, Vec<u8>)]) -> Vec<u8> {
        let mut head = PACK_MAGIC.to_vec();
        head.extend((members.len() as u32).to_le_bytes());
        let size: usize = members.iter().map(|(n, _)| 2 + n.len() + 48).sum();
        let mut off = head.len() + size;
        let mut body: Vec<u8> = Vec::new();
        for (n, bytes) in members {
            head.extend((n.len() as u16).to_le_bytes());
            head.extend(n.as_bytes());
            head.extend((off as u64).to_le_bytes());
            head.extend((bytes.len() as u64).to_le_bytes());
            head.extend(Sha256::digest(bytes));
            off += bytes.len();
            body.extend(bytes);
        }
        head.extend(body);
        head
    }

    /// One unpack at a time among the tests: each sets the process's tool table ([`tool_dir`]).
    fn serial() -> std::sync::MutexGuard<'static, ()> {
        static ONE: Mutex<()> = Mutex::new(());
        ONE.lock().unwrap_or_else(|p| p.into_inner())
    }

    use crate::scratch;

    #[test]
    fn unpacked_once_and_tools_kept_across_releases() {
        let _one = serial();
        let cache = scratch("once");
        let tool = member(&[("bin/clang", b"#!clang")]);
        let one = pack(&[
            ("tree/host", member(&[("host/a.c", b"int a;")])),
            ("tree/assets", member(&[("assets/x/y.bin", b"\x00\x01")])),
            ("tools/clang", tool.clone()),
        ]);
        let u = unpack(&one, &cache).unwrap();
        assert_eq!((u.files, u.fresh), (2, 2));
        assert_eq!(std::fs::read(u.dir.join("host/a.c")).unwrap(), b"int a;");
        assert_eq!(std::fs::read(u.tools["clang"].join("bin/clang")).unwrap(), b"#!clang");
        assert_eq!(u.tools["clang"], u.dir.join("tools/clang"));
        assert_eq!(tool_dir("clang"), Some(u.tools["clang"].clone()));
        assert_eq!(unpack(&one, &cache).unwrap().fresh, 0, "all there: nothing unpacked");
        // (the next release: one source changed, the same tool, which is not unpacked again)
        let two = pack(&[("tree/host", member(&[("host/a.c", b"int b;")])), ("tools/clang", tool)]);
        let v = unpack(&two, &cache).unwrap();
        assert_ne!(v.dir, u.dir);
        assert_eq!(v.fresh, 1, "the tree alone");
        assert_eq!(std::fs::read(v.tools["clang"].join("bin/clang")).unwrap(), b"#!clang");
        #[cfg(unix)]
        {
            use std::os::unix::fs::MetadataExt;
            let ino = |p: &Path| std::fs::metadata(p).unwrap().ino();
            assert_eq!(ino(&v.tools["clang"].join("bin/clang")), ino(&u.tools["clang"].join("bin/clang")), "linked");
        }
        // (a folder another builder left half done is replaced)
        std::fs::remove_file(v.dir.join(COMPLETE)).unwrap();
        assert_eq!(unpack(&two, &cache).unwrap().fresh, 1);
        let _ = std::fs::remove_dir_all(&cache);
    }

    #[test]
    fn a_pack_unpacked_before_is_not_hashed_again() {
        let _one = serial();
        let cache = scratch("unhashed");
        let mut one = pack(&[("tree/host", member(&[("host/a.c", b"int a;")]))]);
        assert_eq!(unpack(&one, &cache).unwrap().fresh, 1);
        // (a member's bytes changed after the table: only an unpack reads them)
        let last = one.len() - 3;
        one[last] ^= 0xff;
        assert_eq!(unpack(&one, &cache).unwrap().fresh, 0, "the folder there: the pack's table alone read");
        let _ = std::fs::remove_dir_all(&cache);
        assert!(unpack(&one, &cache).is_err(), "unpacked anew: its bytes checked");
        let _ = std::fs::remove_dir_all(&cache);
    }

    #[test]
    fn the_folders_no_release_used_for_a_while_go_and_the_last_ones_stay() {
        let _one = serial();
        let cache = scratch("prune");
        let old = |n: u8, days: u64| {
            let p = pack(&[("tree/host", member(&[("host/a.c", &[n])])), ("tools/clang", member(&[("bin/c", &[n])]))]);
            let u = unpack(&p, &cache).unwrap();
            let when = std::time::SystemTime::now() - std::time::Duration::from_secs(days * 86_400);
            let tools = std::fs::read_dir(cache.join("tools")).unwrap().flatten().map(|e| e.path());
            for d in tools.chain([u.dir.clone()]) {
                std::fs::File::options().write(true).open(d.join(USED)).unwrap().set_modified(when).unwrap();
            }
            u.dir
        };
        let dirs: Vec<PathBuf> = (0..4).map(|n| old(n, 30 - u64::from(n))).collect();
        // (a fifth release now: of the four before, the two used last stay, the two oldest go)
        let now = unpack(
            &pack(&[("tree/host", member(&[("host/a.c", b"5")])), ("tools/clang", member(&[("bin/c", b"5")]))]),
            &cache,
        )
        .unwrap();
        assert!(now.dir.is_dir());
        let there: Vec<bool> = dirs.iter().map(|d| d.is_dir()).collect();
        assert_eq!(there, [false, false, true, true], "{dirs:?}");
        assert_eq!(std::fs::read_dir(cache.join("tools")).unwrap().count(), 1 + KEEP);
        let _ = std::fs::remove_dir_all(&cache);
    }

    #[test]
    fn the_carried_release_is_read_from_the_pack_and_an_unpack_known_before_it_runs() {
        let _one = serial();
        let cache = scratch("release");
        let p = pack(&[
            ("tree/files", member(&[("VERSION", b"nightly-7\n"), ("README", b"r")])),
            ("tree/host", member(&[("host/a.c", b"int a;")])),
        ]);
        let (release, hash) = carried_release(&p).unwrap();
        assert_eq!((release.as_str(), hash.len()), ("nightly-7", 16));
        assert!(carried_release(&pack(&[("tree/host", member(&[("host/a.c", b"x")]))])).is_none());
        assert!(unpacks_now(&p, &cache));
        let u = unpack(&p, &cache).unwrap();
        assert!(!unpacks_now(&p, &cache) && u.hash.starts_with(&hash));
        let _ = std::fs::remove_dir_all(&cache);
    }

    #[test]
    fn links_stay_inside() {
        assert!(link_inside("lib", "usr/lib"));
        assert!(link_inside("a/b/c", "../../x"));
        assert!(!link_inside("a/b", "../../x"));
        assert!(!link_inside("a", "/etc/passwd"));
        assert!(!link_inside("a", ""));
    }

    #[cfg(unix)]
    #[test]
    fn nested_links_do_not_escape() {
        let _one = serial();
        let cache = scratch("nested");
        // (each link alone is inside: a/b -> .. is a/, a/b/c -> .. would be a/b/.. = a/ too, but written through the
        // link a/b it lands at the folder's parent's parent)
        let hostile = member_modes(&[("a/b", 2, b".."), ("a/b/c", 2, b".."), ("a/b/c/escaped", 0, b"x")]);
        assert!(unpack(&pack(&[("tree/x", hostile)]), &cache).is_err());
        assert!(!cache.join("escaped").exists() && !cache.parent().unwrap().join("escaped").exists());
        // (nor a file written over a link a member made)
        let over = member_modes(&[("a/l", 2, b"x"), ("a/l", 0, b"y")]);
        assert!(unpack(&pack(&[("tree/x", over)]), &cache).is_err());
        // (a link inside, then files beside it: fine)
        let fine = member_modes(&[("usr/lib/a.so", 0, b"a"), ("lib", 2, b"usr/lib")]);
        assert!(unpack(&pack(&[("tree/x", fine)]), &cache).is_ok());
        let _ = std::fs::remove_dir_all(&cache);
    }

    #[test]
    fn a_damaged_or_hostile_pack_is_refused() {
        let _one = serial();
        let cache = scratch("bad");
        assert!(unpack(&pack(&[("tree/x", member(&[("../escape", b"x")]))]), &cache).is_err());
        assert!(!cache.join("escape").exists());
        assert!(unpack(&pack(&[("tools/../x", member(&[("a", b"x")]))]), &cache).is_err());
        let mut p = pack(&[("tree/host", member(&[("host/a.c", b"int a;")]))]);
        let last = p.len() - 3;
        p[last] ^= 0xff;
        assert!(unpack(&p, &cache).is_err(), "a member whose SHA-256 is not its own");
        assert!(unpack(b"not a pack", &cache).is_err());
        assert!(unpack(&pack(&[("tools/clang", member(&[("a", b"x")]))]), &cache).is_err(), "no tree");
        let leftovers: Vec<std::fs::DirEntry> =
            std::fs::read_dir(cache.join("sources")).map(|d| d.flatten().collect()).unwrap_or_default();
        assert!(leftovers.is_empty(), "nothing half unpacked is left: {leftovers:?}");
        let _ = std::fs::remove_dir_all(&cache);
    }
}
