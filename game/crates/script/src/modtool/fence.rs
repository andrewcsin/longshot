//! The folders a command of the mod tool may touch, and the check every file native makes against them ([`Fence`]).
//!
//! A command starts open: `lib/game-cli.js` finds the game, the SDK and the programs it needs, reading where it must,
//! then confines itself once (`longshot:native`'s `confine(write, read)`) to the folders its command needs, before any
//! of the mod's code runs. From then on a file native resolves its path and refuses one outside those folders, or one
//! that reaches outside through `..` or a link, with an error whose `.code` is Node's `ERR_ACCESS_DENIED` and whose
//! `.reason` is [`FenceError::code`]. A second `confine` is refused: the mod's code (its tests run in the tools'
//! context) cannot widen what the command was given. When the JavaScript never confines itself, the tool does it with
//! the default, the folder the command runs in (the mod's), the moment the mod's code could run: a realm made, or a
//! module loaded from outside the SDK ([`Fence::seal_default`]).
//!
//! Always allowed besides the command's folders: the SDK's own files (read only) and the run's scratch folder (a folder
//! of its own in the system's temp folder: `os.tmpdir()` under the tool, the test runner's and tsc's scratch).
//!
//! A path is resolved as the system reaches it ([`resolve`]): made absolute against the current folder, then walked a
//! part at a time, each link followed (its target walked in turn), `..` taking the parent of the folder reached (the
//! real one, past any link), a part that does not exist yet taken as written. The roots were resolved the same way
//! when they were given. So a path that leaves the roots through `..` or a link is refused, and one that comes back
//! inside through them is not.
//!
//! **It stops accidents, not a hostile mod.** The mod's own test code runs in the tools' context, beside the tools:
//! that context keeps `eval` and `Function`, shares its objects with the realms it makes, and holds the natives
//! (`globalThis.__longshotNatives`), so the mod's code can reach `longshot:native` and `node:child_process` too, and
//! a program it starts runs with the user's rights, outside the fence. The fence keeps a test file's or a fake game's
//! `fs` calls inside the mod's folder; a command is run only on a mod whose code its user trusts, as `npm test` is.
//!
//! Two reaches beyond the roots, which tell or make no more than the way to them: a look (`stat`) at a folder on the
//! way to any root, and making a folder on the way to a root the command may write (`mkdirSync`'s `recursive`, which
//! looks at and makes each folder down to the one asked for).

use std::collections::VecDeque;
use std::ffi::OsString;
use std::path::{Component, Path, PathBuf};

/// Links followed in one path at most (Linux's own limit), past which a path is refused.
const MAX_LINKS: usize = 40;

/// What a native does with a path.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Op {
    /// Reads it: a file's bytes, a folder's names, its real path, the current folder changed to it.
    Read,
    /// Looks at it (`stat`): allowed too on a folder on the way to any root.
    Look,
    /// Writes, removes or renames it.
    Write,
    /// Makes it a folder: allowed too on a folder on the way to a root the command may write.
    MakeDir,
}

impl Op {
    /// The verb an error says.
    fn verb(self) -> &'static str {
        match self {
            Op::Read => "read",
            Op::Look => "look at",
            Op::Write => "write",
            Op::MakeDir => "make a folder in",
        }
    }

    /// Whether it changes the disk (Node's `FileSystemWrite`, else `FileSystemRead`).
    #[must_use]
    pub fn writes(self) -> bool {
        matches!(self, Op::Write | Op::MakeDir)
    }
}

/// A folder (or a file) a command may use, resolved.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Root {
    /// Where it is, resolved ([`resolve`]).
    pub path: PathBuf,
    /// Whether the command may write under it (else it reads only).
    pub write: bool,
}

/// Why a path, or a `confine`, is refused.
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum FenceError {
    /// The path is outside every folder the command may use.
    #[error("longshot mod may not {verb} {path}: it is outside the folders this command may {verb} ({roots})")]
    Outside {
        /// The path as given.
        path: String,
        /// What was asked.
        verb: &'static str,
        /// The folders it may, as a list.
        roots: String,
    },
    /// Written, the path is outside; it is only because of its `..` parts (no link takes it there).
    #[error("longshot mod may not {verb} {path}: its `..` leads outside the folders this command may {verb} ({roots})")]
    DotDot {
        /// The path as given.
        path: String,
        /// What was asked.
        verb: &'static str,
        /// The folders it may, as a list.
        roots: String,
    },
    /// Written, the path is inside; a link in it leads outside.
    #[error(
        "longshot mod may not {verb} {path}: a link in it leads outside the folders this command may {verb} ({roots})"
    )]
    Link {
        /// The path as given.
        path: String,
        /// What was asked.
        verb: &'static str,
        /// The folders it may, as a list.
        roots: String,
    },
    /// The path's links go round, or past [`MAX_LINKS`].
    #[error("{0}: more than 40 links (a loop of links)")]
    Loop(String),
    /// A second `confine`: a command is confined once.
    #[error("this command's folders are set already: a command confines itself once, before the mod's code runs")]
    Sealed,
    /// A root that is the file system's root (or a drive's): no confinement at all.
    #[error("{0}: the file system's root (or a drive's) is no folder a command may be given")]
    TooWide(String),
}

impl FenceError {
    /// The error's stable code.
    #[must_use]
    pub fn code(&self) -> &'static str {
        match self {
            FenceError::Outside { .. } => "modtool.fence.outside",
            FenceError::DotDot { .. } => "modtool.fence.dotdot",
            FenceError::Link { .. } => "modtool.fence.link",
            FenceError::Loop(_) => "modtool.fence.loop",
            FenceError::Sealed => "modtool.fence.sealed",
            FenceError::TooWide(_) => "modtool.fence.too_wide",
        }
    }
}

/// The folders a command may use: open until it is confined, then its roots and the roots it always has.
#[derive(Debug, Clone, Default)]
pub struct Fence {
    /// The roots every command has (the SDK, read only; the scratch folder).
    always: Vec<Root>,
    /// The command's own, once confined.
    roots: Vec<Root>,
    /// Whether it is confined.
    sealed: bool,
}

impl Fence {
    /// An open fence whose confinement will always add `always` (paths as given, resolved against `cwd`; `true`: the
    /// command may write there).
    #[must_use]
    pub fn new(cwd: &Path, always: &[(PathBuf, bool)]) -> Fence {
        let always = always
            .iter()
            .filter_map(|(p, write)| resolve(cwd, p, true).ok().map(|path| Root { path, write: *write }))
            .collect();
        Fence { always, roots: Vec::new(), sealed: false }
    }

    /// Whether the command is confined.
    #[must_use]
    pub fn is_sealed(&self) -> bool {
        self.sealed
    }

    /// Every root the command has once confined: its own, then those it always has.
    pub fn roots(&self) -> impl Iterator<Item = &Root> {
        self.roots.iter().chain(self.always.iter())
    }

    /// The command confined to `write` (read and written) and `read` (read only), each resolved against `cwd`: refused
    /// once it is confined already, or for a root that is the file system's (nothing is confined then). An empty path
    /// is left out.
    pub fn seal(&mut self, cwd: &Path, write: &[PathBuf], read: &[PathBuf]) -> Result<(), FenceError> {
        if self.sealed {
            return Err(FenceError::Sealed);
        }
        let mut roots = Vec::new();
        for (list, w) in [(write, true), (read, false)] {
            for p in list.iter().filter(|p| !p.as_os_str().is_empty()) {
                let shown = p.display().to_string();
                let path = resolve(cwd, p, true).map_err(|_| FenceError::Loop(shown.clone()))?;
                if path.parent().is_none() {
                    return Err(FenceError::TooWide(shown));
                }
                roots.push(Root { path, write: w });
            }
        }
        self.roots = roots;
        self.sealed = true;
        Ok(())
    }

    /// Confined to the default when it is open still: the current folder (the mod's), written; with the roots it
    /// always has alone when that folder is the file system's root. Nothing when confined already.
    pub fn seal_default(&mut self, cwd: &Path) {
        if self.sealed {
            return;
        }
        if self.seal(cwd, &[cwd.to_path_buf()], &[]).is_err() {
            self.roots.clear();
            self.sealed = true;
        }
    }

    /// `path` checked for `op` (`follow`: a link at its end is followed, as by every call but `lstat`, `unlink`,
    /// `rmdir`, `rename` and `mkdir`): the path to work on (open: the path as given; confined: the path resolved), or
    /// why it is refused.
    pub fn check(&self, cwd: &Path, path: &Path, op: Op, follow: bool) -> Result<PathBuf, FenceError> {
        if !self.sealed {
            return Ok(path.to_path_buf());
        }
        let shown = path.display().to_string();
        let real = resolve(cwd, path, follow).map_err(|_| FenceError::Loop(shown.clone()))?;
        if self.allows(&real, op) {
            return Ok(real);
        }
        let verb = op.verb();
        let roots = self.list(op);
        let written = lexical(&absolute(cwd, path));
        Err(if self.allows(&written, op) {
            FenceError::Link { path: shown, verb, roots }
        } else if path.components().any(|c| c == Component::ParentDir) {
            FenceError::DotDot { path: shown, verb, roots }
        } else {
            FenceError::Outside { path: shown, verb, roots }
        })
    }

    /// Whether `p` (resolved) is allowed for `op`.
    fn allows(&self, p: &Path, op: Op) -> bool {
        self.roots().any(|r| {
            let may = r.write || !op.writes();
            (may && within(p, &r.path))
                || (op == Op::Look && within(&r.path, p))
                || (op == Op::MakeDir && r.write && within(&r.path, p))
        })
    }

    /// The roots `op` may use, as an error lists them.
    fn list(&self, op: Op) -> String {
        let names: Vec<String> =
            self.roots().filter(|r| r.write || !op.writes()).map(|r| r.path.display().to_string()).collect();
        if names.is_empty() { "none".into() } else { names.join(", ") }
    }
}

/// `path` made absolute against `cwd`.
fn absolute(cwd: &Path, path: &Path) -> PathBuf {
    if path.is_absolute() { path.to_path_buf() } else { cwd.join(path) }
}

/// A part of a path, as the walk takes them.
#[derive(Debug, Clone)]
enum Part {
    /// Its root: `/`, or a drive's (`C:\`).
    Root(PathBuf),
    /// `..`.
    Up,
    /// A name.
    Name(OsString),
}

/// A path's parts (`.` left out; a drive's prefix and the root after it one root).
fn parts_of(p: &Path) -> VecDeque<Part> {
    let mut out = VecDeque::new();
    let mut root = PathBuf::new();
    let flush = |root: &mut PathBuf, out: &mut VecDeque<Part>| {
        if !root.as_os_str().is_empty() {
            out.push_back(Part::Root(std::mem::take(root)));
        }
    };
    for c in p.components() {
        match c {
            Component::Prefix(_) => root.push(c.as_os_str()),
            Component::RootDir => {
                root.push(c.as_os_str());
                flush(&mut root, &mut out);
            }
            Component::CurDir => {}
            Component::ParentDir => {
                flush(&mut root, &mut out);
                out.push_back(Part::Up);
            }
            Component::Normal(n) => {
                flush(&mut root, &mut out);
                out.push_back(Part::Name(n.to_os_string()));
            }
        }
    }
    flush(&mut root, &mut out);
    out
}

/// A path without Windows' verbatim prefix (`\\?\C:\x` is `C:\x`, `\\?\UNC\s\x` is `\\s\x`), as roots and link targets
/// are compared.
fn plain(p: &Path) -> PathBuf {
    let s = p.to_string_lossy();
    match s.strip_prefix(r"\\?\") {
        Some(rest) if rest.as_bytes().get(1) == Some(&b':') => PathBuf::from(rest),
        Some(rest) if rest.starts_with("UNC\\") => PathBuf::from(format!(r"\\{}", &rest[4..])),
        _ => p.to_path_buf(),
    }
}

/// A path that has more than [`MAX_LINKS`] links in its walk.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct TooManyLinks;

/// `path` (absolute, or against `cwd`) as the system reaches it: each part walked in turn, a link followed (its
/// target's parts walked in its place, from its folder or its own root), `..` the parent of the folder reached, a part
/// that is not there taken as written. `follow`: the last part too is followed when it is a link (else it is taken as
/// it is, as `lstat` and `unlink` take it).
pub fn resolve(cwd: &Path, path: &Path, follow: bool) -> Result<PathBuf, TooManyLinks> {
    let mut todo = parts_of(&plain(&absolute(cwd, path)));
    let mut out = PathBuf::new();
    let mut links = 0;
    while let Some(part) = todo.pop_front() {
        match part {
            Part::Root(r) => out = r,
            Part::Up => {
                out.pop();
            }
            Part::Name(n) => {
                let next = out.join(&n);
                if todo.is_empty() && !follow {
                    out = next;
                    continue;
                }
                match std::fs::read_link(&next) {
                    Ok(target) => {
                        links += 1;
                        if links > MAX_LINKS {
                            return Err(TooManyLinks);
                        }
                        // (a relative target is walked from the link's folder, which `out` is still)
                        for p in parts_of(&plain(&target)).into_iter().rev() {
                            todo.push_front(p);
                        }
                    }
                    Err(_) => out = next,
                }
            }
        }
    }
    Ok(out)
}

/// `path` with its `..` taken as written (no link followed): where it says it is.
#[must_use]
pub fn lexical(path: &Path) -> PathBuf {
    let mut out = PathBuf::new();
    for part in parts_of(&plain(path)) {
        match part {
            Part::Root(r) => out = r,
            Part::Up => {
                out.pop();
            }
            Part::Name(n) => out.push(n),
        }
    }
    out
}

/// Whether `p` is `root` or under it, part by part (Windows: in any case, as its file systems compare names).
#[must_use]
pub fn within(p: &Path, root: &Path) -> bool {
    let mut parts = p.components();
    root.components().all(|r| parts.next().is_some_and(|c| same(c, r)))
}

fn same(a: Component<'_>, b: Component<'_>) -> bool {
    if cfg!(windows) {
        a.as_os_str().to_string_lossy().to_lowercase() == b.as_os_str().to_string_lossy().to_lowercase()
    } else {
        a == b
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A folder of its own for one test, made empty, resolved (the temp folder may be a link: macOS's /tmp).
    fn scratch(test: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("longshot-fence-{test}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        resolve(Path::new("/"), &dir, true).unwrap()
    }

    /// A fence confined to `base/mod` (written) and `base/sdk` (read), with `base` the current folder.
    fn confined(base: &Path) -> Fence {
        for d in ["mod/src", "sdk/lib", "outside"] {
            std::fs::create_dir_all(base.join(d)).unwrap();
        }
        let mut f = Fence::new(base, &[(base.join("sdk"), false)]);
        f.seal(base, &[PathBuf::from("mod")], &[]).unwrap();
        f
    }

    /// The code `p` (against `cwd`) is refused with for `op`, `""` when it is let by.
    fn refusal(f: &Fence, cwd: &Path, p: impl AsRef<Path>, op: Op, follow: bool) -> &'static str {
        f.check(cwd, p.as_ref(), op, follow).err().map_or("", |e| e.code())
    }

    #[test]
    fn an_open_fence_lets_everything_by_as_it_is() {
        let f = Fence::default();
        let p = Path::new("../../etc/passwd");
        assert_eq!(f.check(Path::new("/x"), p, Op::Read, true).unwrap(), p);
    }

    #[test]
    fn the_mods_folder_is_read_and_written_the_sdk_read_only() {
        let base = scratch("roots");
        let f = confined(&base);
        let main = f.check(&base, Path::new("mod/src/main.ts"), Op::Write, true).unwrap();
        assert_eq!(main, base.join("mod/src/main.ts"));
        assert_eq!(refusal(&f, &base, base.join("sdk/lib/x.js"), Op::Read, true), "");
        assert_eq!(refusal(&f, &base, base.join("sdk/lib/x.js"), Op::Write, true), "modtool.fence.outside");
        let e = f.check(&base, &base.join("outside/a"), Op::Read, true).unwrap_err();
        assert_eq!(e.code(), "modtool.fence.outside");
        assert!(e.to_string().contains("outside the folders this command may read"), "{e}");
    }

    #[test]
    fn dotdot_out_is_refused_and_dotdot_back_in_is_not() {
        let base = scratch("dotdot");
        let f = confined(&base);
        assert_eq!(refusal(&f, &base.join("mod"), "../outside/a", Op::Read, true), "modtool.fence.dotdot");
        assert_eq!(refusal(&f, &base, "mod/src/../../mod/x", Op::Write, true), "");
        // (a folder that is not there yet is walked as written)
        assert_eq!(refusal(&f, &base, "mod/new/../x", Op::Write, true), "");
        assert_eq!(refusal(&f, &base, "mod/new/../../outside", Op::Read, true), "modtool.fence.dotdot");
    }

    #[test]
    fn the_way_to_a_root_may_be_looked_at_and_made_not_read() {
        let base = scratch("way");
        let mut f = Fence::new(&base, &[]);
        f.seal(&base, &[base.join("game/mods/local/new-mod")], &[base.join("player")]).unwrap();
        assert_eq!(refusal(&f, &base, base.join("game/mods"), Op::Look, true), "");
        assert_eq!(refusal(&f, &base, base.join("game/mods/local"), Op::MakeDir, false), "");
        assert_eq!(refusal(&f, &base, base.join("game/mods/local/new-mod/src"), Op::MakeDir, false), "");
        assert_eq!(refusal(&f, &base, base.join("game/mods"), Op::Read, true), "modtool.fence.outside");
        assert_eq!(refusal(&f, &base, base.join("game/mods/other"), Op::MakeDir, false), "modtool.fence.outside");
        // (a folder on the way to a root read only is looked at, never made)
        assert_eq!(refusal(&f, &base, &base, Op::Look, true), "");
        assert_eq!(refusal(&f, &base, base.join("player/save"), Op::MakeDir, false), "modtool.fence.outside");
    }

    #[test]
    fn a_confined_command_is_confined_once() {
        let base = scratch("once");
        let mut f = confined(&base);
        assert_eq!(f.seal(&base, &[base.join("outside")], &[]), Err(FenceError::Sealed));
        assert_eq!(refusal(&f, &base, base.join("outside/x"), Op::Write, true), "modtool.fence.outside");
        let mut g = Fence::default();
        assert_eq!(g.seal(&base, &[PathBuf::from("/")], &[]).unwrap_err().code(), "modtool.fence.too_wide");
        assert!(!g.is_sealed());
    }

    #[test]
    fn the_default_is_the_current_folder_and_the_sdk() {
        let base = scratch("default");
        for d in ["mod", "sdk", "outside"] {
            std::fs::create_dir_all(base.join(d)).unwrap();
        }
        let mut f = Fence::new(&base, &[(base.join("sdk"), false)]);
        f.seal_default(&base.join("mod"));
        assert!(f.is_sealed());
        assert_eq!(refusal(&f, &base, base.join("mod/x"), Op::Write, true), "");
        assert_eq!(refusal(&f, &base, base.join("sdk/x"), Op::Read, true), "");
        assert_eq!(refusal(&f, &base, base.join("outside/x"), Op::Read, true), "modtool.fence.outside");
        // (the file system's root as the current folder: the SDK alone)
        let mut g = Fence::new(&base, &[(base.join("sdk"), false)]);
        g.seal_default(Path::new("/"));
        assert!(g.is_sealed());
        assert_eq!(refusal(&g, &base, base.join("mod/x"), Op::Read, true), "modtool.fence.outside");
    }

    #[test]
    fn lexical_takes_dotdot_as_written() {
        assert_eq!(lexical(Path::new("/a/b/../c/./d")), Path::new("/a/c/d"));
        assert_eq!(lexical(Path::new("/../x")), Path::new("/x"));
        assert!(within(Path::new("/a/b/c"), Path::new("/a/b")));
        assert!(within(Path::new("/a/b"), Path::new("/a/b")));
        assert!(!within(Path::new("/a/bc"), Path::new("/a/b")));
        assert!(!within(Path::new("/a"), Path::new("/a/b")));
        assert_eq!(plain(Path::new(r"\\?\C:\Games\x")), Path::new(r"C:\Games\x"));
    }

    #[cfg(unix)]
    #[test]
    fn a_link_out_is_refused_and_a_link_back_in_is_not() {
        use std::os::unix::fs::symlink;
        let base = scratch("links");
        let f = confined(&base);
        std::fs::write(base.join("outside/secret"), b"x").unwrap();
        symlink(base.join("outside"), base.join("mod/out")).unwrap();
        symlink("../outside/secret", base.join("mod/rel")).unwrap();
        symlink(base.join("outside/none"), base.join("mod/dangling")).unwrap();
        symlink(base.join("mod/src"), base.join("outside/in")).unwrap();
        let e = f.check(&base, &base.join("mod/out/secret"), Op::Read, true).unwrap_err();
        assert_eq!(e.code(), "modtool.fence.link");
        assert!(e.to_string().contains("a link in it leads outside"), "{e}");
        assert_eq!(refusal(&f, &base, base.join("mod/rel"), Op::Read, true), "modtool.fence.link");
        // (a write through a link to nothing would make its target: refused)
        assert_eq!(refusal(&f, &base, base.join("mod/dangling"), Op::Write, true), "modtool.fence.link");
        // (the link itself, not followed, is the mod's to remove)
        assert_eq!(f.check(&base, &base.join("mod/out"), Op::Write, false).unwrap(), base.join("mod/out"));
        // (`..` after a link is the parent of where the link leads)
        assert_eq!(f.check(&base, &base.join("mod/out/../mod/x"), Op::Read, true).unwrap(), base.join("mod/x"));
        let back = f.check(&base, &base.join("outside/in/main.ts"), Op::Read, true).unwrap();
        assert_eq!(back, base.join("mod/src/main.ts"));
    }

    #[cfg(unix)]
    #[test]
    fn a_loop_of_links_is_refused() {
        use std::os::unix::fs::symlink;
        let base = scratch("loop");
        let f = confined(&base);
        symlink(base.join("mod/b"), base.join("mod/a")).unwrap();
        symlink(base.join("mod/a"), base.join("mod/b")).unwrap();
        assert_eq!(refusal(&f, &base, base.join("mod/a"), Op::Read, true), "modtool.fence.loop");
    }

    #[cfg(unix)]
    #[test]
    fn a_root_given_through_a_link_is_where_it_leads() {
        use std::os::unix::fs::symlink;
        let base = scratch("root-link");
        std::fs::create_dir_all(base.join("real/mod")).unwrap();
        symlink(base.join("real/mod"), base.join("mod")).unwrap();
        let mut f = Fence::new(&base, &[]);
        f.seal(&base, &[base.join("mod")], &[]).unwrap();
        assert_eq!(refusal(&f, &base, base.join("mod/x"), Op::Write, true), "");
        assert_eq!(refusal(&f, &base, base.join("real/mod/x"), Op::Write, true), "");
        assert_eq!(refusal(&f, &base, base.join("real/x"), Op::Read, true), "modtool.fence.outside");
    }
}
