//! A mod's own images (an Image's `src`, a Canvas's image command): a PNG of its folder, read and decoded on one thread
//! of the game side's (`lsmod-images`, made at the first image any mod shows, below the game's threads), capped by
//! image and by mod (`ui_images.c`). assets/modding/docs/ui-channel.md, Images.
//!
//! The decoding thread only reads a job's folder and path and writes its answer under the job's lock; every state a
//! snapshot can see is changed on the main thread ([`ImageSet::frame`], at the frame's end), so a snapshot's view of an
//! image never changes. An image is one file of one mod: the nodes and draw lists naming it share it. The mod's set
//! keeps the images its tree holds now ([`ImageSet::retain`] after each batch); a snapshot that lists one keeps its
//! pixels (an `Arc`) for as long as it lives. With no image shown nothing here runs: no thread, no allocation.

use std::path::PathBuf;
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::mpsc::{Sender, channel};
use std::sync::{Arc, Mutex, OnceLock, PoisonError};

use crate::disk::Disk;

use super::snapshot::{Image as SnapImage, image_state};

/// Distinct image files a mod shows at once.
pub const IMAGES: usize = 64;
/// One PNG file, at most bytes.
pub const IMAGE_FILE_BYTES: usize = 4 << 20;
/// One image's width or height, at most pixels.
pub const IMAGE_SIDE: u32 = 2048;
/// One image decoded (RGBA8), at most bytes.
pub const IMAGE_BYTES: usize = 4 << 20;
/// A mod's images decoded, all together, at most bytes.
pub const IMAGES_BYTES: usize = 16 << 20;
/// A `src`'s bytes, at most.
pub const IMAGE_PATH: usize = 256;

/// Whether `p` names a PNG file of a mod's folder as a `src` may: 1 to 256 bytes of parts split by `/`, each of a-z,
/// A-Z, 0-9, `.`, `_` and `-` and neither `.` nor `..`, ending `.png` (any case). `Err` says why not.
pub fn path_ok(p: &str) -> Result<(), String> {
    let shown: String = p.chars().take(80).collect();
    if p.is_empty() || p.len() > IMAGE_PATH {
        return Err("an image's src is a path of 1 to 256 bytes in the mod's folder".into());
    }
    let parts: Vec<&str> = p.split('/').collect();
    for (i, part) in parts.iter().enumerate() {
        if part.is_empty() && i + 1 == parts.len() && i > 0 {
            return Err(format!("\"{shown}\" names a folder, not a PNG file"));
        }
        if part.is_empty() || *part == "." || *part == ".." {
            return Err(format!(
                "\"{shown}\": an image's src is a path inside the mod's folder (\"images/icon.png\": no leading '/', no \
                 empty, \".\" or \"..\" part)"
            ));
        }
        if !part.bytes().all(|c| c.is_ascii_alphanumeric() || b"._-".contains(&c)) {
            return Err(format!("\"{shown}\": an image's src is made of a-z, A-Z, 0-9, '.', '_', '-' and '/'"));
        }
    }
    if p.len() < 5 || !p[p.len() - 4..].eq_ignore_ascii_case(".png") {
        return Err(format!("\"{shown}\": an image is a PNG file of the mod's (its name ends .png)"));
    }
    Ok(())
}

/// The decoding thread's answer: the pixels, or why not.
type Answer = Result<(u32, u32, Vec<u8>), String>;

/// One image to decode: what the thread reads, and where it puts its answer.
struct Job {
    root: Option<PathBuf>,
    path: String,
    disk: Arc<dyn Disk>,
    answer: Mutex<Option<Answer>>,
}

impl Job {
    fn run(&self) -> Answer {
        let Some(root) = &self.root else { return Err("the mod has no folder to read it from".into()) };
        let bytes = self.disk.read_inside(root, &self.path, IMAGE_FILE_BYTES).map_err(|e| e.to_string())?;
        let img = content::assets::png::decode_rgba(&bytes, IMAGE_SIDE).map_err(|e| e.to_string())?;
        if (img.width as usize) * (img.height as usize) * 4 > IMAGE_BYTES {
            return Err(format!(
                "it is {} x {} pixels: an image may be at most {IMAGE_BYTES} bytes decoded (1024 x 1024, 2048 x 512)",
                img.width, img.height
            ));
        }
        Ok((img.width, img.height, img.rgba))
    }
}

/// The one decoding thread, made at the first job; `None` when it could not be made.
static DECODER: OnceLock<Option<Mutex<Sender<Arc<Job>>>>> = OnceLock::new();
/// Images made in this run: an image's id is never used again.
static NEXT_ID: AtomicU32 = AtomicU32::new(0);

fn decoder() -> Option<&'static Mutex<Sender<Arc<Job>>>> {
    DECODER
        .get_or_init(|| {
            let (tx, rx) = channel::<Arc<Job>>();
            let made = std::thread::Builder::new().name("lsmod-images".into()).stack_size(256 << 10).spawn(move || {
                host_sys::run::thread_background(); // (the together step's binding of hos_thread_background)
                while let Ok(job) = rx.recv() {
                    let a = job.run();
                    *job.answer.lock().unwrap_or_else(PoisonError::into_inner) = Some(a);
                }
            });
            made.ok().map(|_| Mutex::new(tx))
        })
        .as_ref()
}

#[derive(Debug, Clone)]
enum State {
    /// Made in this frame: queued at its end.
    New,
    /// The thread has it.
    Queued(Arc<JobRef>),
    /// Its pixels, counted in the mod's bytes.
    Ready { w: u32, h: u32, rgba: Arc<[u8]> },
    /// It failed: its place is shown.
    Failed,
}

/// A job as the set keeps it (opaque to `Debug`).
struct JobRef(Arc<Job>);

impl std::fmt::Debug for JobRef {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.0.path)
    }
}

/// One image of a mod's.
#[derive(Debug, Clone)]
struct Entry {
    id: u32,
    path: String,
    state: State,
    why: String,
    told: bool,
}

/// A mod's images: the ones its tree holds, and the bytes of those decoded.
#[derive(Debug, Default)]
pub struct ImageSet {
    entries: Vec<Entry>,
    bytes: usize,
}

impl ImageSet {
    /// The mod's image of `path`, made (its decoding queued at the frame's end) when it has none: its id. `Err`: a
    /// path [`path_ok`] refuses, or a new image past [`IMAGES`].
    pub fn get(&mut self, path: &str) -> Result<u32, String> {
        path_ok(path)?;
        if let Some(e) = self.entries.iter().find(|e| e.path == path) {
            return Ok(e.id);
        }
        if self.entries.len() >= IMAGES {
            let shown: String = path.chars().take(80).collect();
            return Err(format!("a mod may show {IMAGES} image files at once (\"{shown}\" would be one more)"));
        }
        // (wrapping: ids are never given back, and every mod's batches count; 0 is no image's)
        let id = NEXT_ID.fetch_add(1, Ordering::Relaxed).wrapping_add(1).max(1);
        self.entries.push(Entry { id, path: path.to_owned(), state: State::New, why: String::new(), told: false });
        Ok(id)
    }

    /// Only the images in `used` kept (the tree's after a batch): the others let go (a snapshot may still hold their
    /// pixels).
    pub fn retain(&mut self, used: &std::collections::BTreeSet<u32>) {
        let mut freed = 0;
        self.entries.retain(|e| {
            let keep = used.contains(&e.id);
            if !keep && let State::Ready { rgba, .. } = &e.state {
                freed += rgba.len();
            }
            keep
        });
        self.bytes -= freed;
    }

    /// How many it holds.
    #[must_use]
    pub fn len(&self) -> usize {
        self.entries.len()
    }

    /// It holds none.
    #[must_use]
    pub fn is_empty(&self) -> bool {
        self.entries.is_empty()
    }

    /// Bytes of its images decoded.
    #[must_use]
    pub fn bytes(&self) -> usize {
        self.bytes
    }

    /// Image `id` as a snapshot shows it now.
    #[must_use]
    pub fn view(&self, id: u32) -> Option<SnapImage> {
        let e = self.entries.iter().find(|e| e.id == id)?;
        Some(match &e.state {
            State::Ready { w, h, rgba } => {
                SnapImage { id, state: image_state::READY, w: *w, h: *h, rgba: Some(Arc::clone(rgba)) }
            }
            State::Failed => SnapImage { id, state: image_state::FAILED, ..SnapImage::default() },
            State::New | State::Queued(_) => SnapImage { id, state: image_state::LOADING, ..SnapImage::default() },
        })
    }

    /// The main thread, once a frame: the new images' decoding queued, the decoded ones taken (counted against the
    /// mod: past [`IMAGES_BYTES`] one fails), each failure logged once. `true` when an image a snapshot lists changed.
    pub fn frame(&mut self, mod_id: &str, root: Option<&PathBuf>, disk: &Arc<dyn Disk>) -> bool {
        let mut changed = false;
        let mut bytes = self.bytes;
        for e in &mut self.entries {
            match &e.state {
                State::New => {
                    let job = Arc::new(Job {
                        root: root.cloned(),
                        path: e.path.clone(),
                        disk: Arc::clone(disk),
                        answer: Mutex::new(None),
                    });
                    let sent = decoder().is_some_and(|tx| {
                        tx.lock().unwrap_or_else(PoisonError::into_inner).send(Arc::clone(&job)).is_ok()
                    });
                    if sent {
                        e.state = State::Queued(Arc::new(JobRef(job)));
                    } else {
                        e.state = State::Failed;
                        "the game could not start its thread for images".clone_into(&mut e.why);
                        changed = true;
                    }
                }
                State::Queued(job) => {
                    let Some(a) = job.0.answer.lock().unwrap_or_else(PoisonError::into_inner).take() else { continue };
                    changed = true;
                    match a {
                        Ok((w, h, px)) if bytes + px.len() > IMAGES_BYTES => {
                            e.why = format!(
                                "the mod's images would come to {} bytes decoded, over the {IMAGES_BYTES} a mod's may (16 MiB)",
                                bytes + px.len()
                            );
                            let _ = (w, h);
                            e.state = State::Failed;
                        }
                        Ok((w, h, px)) => {
                            bytes += px.len();
                            e.state = State::Ready { w, h, rgba: Arc::from(px) };
                        }
                        Err(why) => {
                            e.why = why;
                            e.state = State::Failed;
                        }
                    }
                }
                State::Ready { .. } | State::Failed => {}
            }
            if matches!(e.state, State::Failed) && !e.told {
                e.told = true;
                host_sys::log::warn(&format!("script runtime: {mod_id}: its image {} is not shown: {}", e.path, e.why));
            }
        }
        self.bytes = bytes;
        changed
    }

    /// (tests) Waits until no image of the set is with the thread any more (at most 5 s); the next
    /// [`ImageSet::frame`] takes the answers.
    pub fn settle(&self) {
        let t0 = std::time::Instant::now();
        while t0.elapsed() < std::time::Duration::from_secs(5) {
            let waiting = self.entries.iter().any(|e| match &e.state {
                State::Queued(j) => j.0.answer.lock().unwrap_or_else(PoisonError::into_inner).is_none(),
                _ => false,
            });
            if !waiting {
                return;
            }
            std::thread::sleep(std::time::Duration::from_millis(1));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::disk::MemDisk;

    #[test]
    fn a_src_is_a_png_inside_the_mods_folder() {
        assert!(path_ok("images/icon.png").is_ok());
        assert!(path_ok("A.PNG").is_ok());
        assert!(path_ok("/abs.png").unwrap_err().contains("no leading '/'"));
        assert!(path_ok("../up.png").unwrap_err().contains("\"..\""));
        assert!(path_ok("dir/").unwrap_err().contains("names a folder"));
        assert!(path_ok("a b.png").unwrap_err().contains("made of"));
        assert!(path_ok("pic.jpg").unwrap_err().contains("ends .png"));
        assert!(path_ok(&"a".repeat(260)).is_err());
    }

    #[test]
    fn an_image_is_one_a_file_and_capped_at_64() {
        let mut s = ImageSet::default();
        let a = s.get("a.png").unwrap();
        assert_eq!(s.get("a.png").unwrap(), a);
        for i in 1..IMAGES {
            s.get(&format!("i{i}.png")).unwrap();
        }
        assert!(s.get("one-more.png").unwrap_err().contains("64 image files"));
        s.retain(&[a].into_iter().collect());
        assert_eq!(s.len(), 1);
        assert_eq!(s.view(a).map(|v| v.state), Some(image_state::LOADING));
    }

    #[test]
    fn a_missing_file_fails_and_is_shown_failed() {
        host_sys::fake::reset();
        let disk: Arc<dyn Disk> = Arc::new(MemDisk::new());
        let mut s = ImageSet::default();
        let id = s.get("none.png").unwrap();
        let root = PathBuf::from("/m");
        s.frame("me/a", Some(&root), &disk);
        s.settle();
        assert!(s.frame("me/a", Some(&root), &disk));
        assert_eq!(s.view(id).map(|v| v.state), Some(image_state::FAILED));
        assert_eq!(s.bytes(), 0);
    }
}
