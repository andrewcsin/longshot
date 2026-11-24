//! `longshot/capture` (Modding API spec 9, 18): a thumbnail of the game's picture as an opaque image. A mod asks for a
//! part of the picture at a size ([`Services::thumbnail`]); the ask is listed in the mods' UI snapshot
//! (`MkwVkUiSnapshot.captures`) until the renderer answers with its pixels (`MKWVK_UI_EVENT_CAPTURED`, through the
//! UI sink's [`UiSink::take_captured`](super::host::UiSink::take_captured)), taken at the next frame's start
//! ([`Services::capture_frame`]). The pixels stay here and in the mod's images (`ui/images.rs`): an `<Image>` of the
//! thumbnail's `src` shows them, and `save` writes them as a PNG under `<user>/modstore/captures/<mod>/`, a folder no
//! mod reads. A script gets the handle, its `src`, its state and its size, never a pixel (spec 12.5).
//!
//! Everything here is on the main thread.

use std::path::PathBuf;
use std::sync::Arc;

use content::assets::png;
use game_sites::MainThread;

use crate::bindings::{CaptureApi, HandleType, ThumbnailApi, ThumbnailOptions, ThumbnailState};
use crate::call::{CallCx, ModId};
use crate::disk::EntryKind;
use crate::error::{ApiError, ApiResult};
use crate::journal::LiveKey;
use crate::value::Handle;

use super::Services;
use super::slots::Slots;
use super::ui::images::{CAPTURE_PREFIX, Captured};
use super::ui::snapshot::CaptureAsk;

/// Thumbnails a mod holds at once.
pub const THUMBS: usize = 16;
/// Of those, asked for and not taken yet.
pub const PENDING: usize = 4;
/// A thumbnail's side, at least and at most pixels.
pub const SIDE_MIN: u32 = 16;
/// Likewise.
pub const SIDE_MAX: u32 = 256;
/// A side left out.
pub const SIDE_DEFAULT: u32 = 128;
/// Thumbnails a mod keeps saved.
pub const SAVED: usize = 64;
/// How long an ask waits for the renderer before it fails.
pub const WAIT_NS: i64 = 4_000_000_000;
/// A saved thumbnail's file, at most bytes (a 256 x 256 PNG stored whole is about 260 KB).
const FILE_MAX: usize = 1 << 20;

/// Where a thumbnail is.
#[derive(Debug, Clone)]
enum State {
    /// Asked for (the ask's id), at that time.
    Pending { ask: u32, since_ns: i64 },
    /// Its pixels.
    Ready { w: u32, h: u32, px: Arc<[u8]> },
    /// Why not.
    Failed(String),
}

#[derive(Debug)]
struct Thumb {
    src: String,
    state: State,
    key: LiveKey,
}

/// The service's state (`Services::capture`).
pub(crate) struct CaptureService {
    thumbs: Slots<Thumb>,
    /// The asks the renderer has not answered, in order.
    asks: Vec<CaptureAsk>,
    next_src: u64,
    next_ask: u32,
}

impl Default for CaptureService {
    fn default() -> Self {
        CaptureService { thumbs: Slots::new(HandleType::Thumbnail, 4096), asks: Vec::new(), next_src: 0, next_ask: 0 }
    }
}

/// A saved thumbnail's name: 1 to 64 of a-z, 0-9, `_` and `-`.
fn name_ok(name: &str) -> ApiResult<()> {
    let ok = !name.is_empty()
        && name.len() <= 64
        && name.bytes().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == b'_' || c == b'-');
    if ok {
        return Ok(());
    }
    let shown: String = name.chars().take(40).collect();
    Err(ApiError::argument(format!("\"{shown}\" is not a thumbnail's name: 1 to 64 of a-z, 0-9, '_' and '-'")))
}

/// The part of the picture and the size asked for, checked: `(x, y, width, height)` as fractions and `(w, h)` pixels.
#[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
pub(crate) fn ask_of(o: &ThumbnailOptions) -> ApiResult<([f32; 4], (u32, u32))> {
    let r = o.rect.clone().unwrap_or_default();
    let x = r.x.unwrap_or(0.0);
    let y = r.y.unwrap_or(0.0);
    let w = r.width.unwrap_or(1.0 - x);
    let h = r.height.unwrap_or(1.0 - y);
    let inside = |v: f64| v.is_finite() && (0.0..=1.0).contains(&v);
    if !(inside(x) && inside(y) && inside(w) && inside(h)) || w < 0.01 || h < 0.01 || x + w > 1.0001 || y + h > 1.0001 {
        return Err(ApiError::argument(
            "a thumbnail's rect is a part of the picture: x, y, width and height from 0 to 1, within it, at least 0.01 \
             each way",
        ));
    }
    let s = o.size.clone().unwrap_or_default();
    let side = |v: Option<i64>| -> ApiResult<u32> {
        let v = v.unwrap_or(i64::from(SIDE_DEFAULT));
        u32::try_from(v).ok().filter(|v| (SIDE_MIN..=SIDE_MAX).contains(v)).ok_or_else(|| {
            ApiError::argument(format!("a thumbnail's size is {SIDE_MIN} to {SIDE_MAX} pixels each way, not {v}"))
        })
    };
    Ok(([x as f32, y as f32, w as f32, h as f32], (side(s.width)?, side(s.height)?)))
}

impl Services {
    /// Where a mod's saved thumbnails are: `<user>/modstore/captures/<the mod's id as a file name>/`.
    fn captures_dir(&self, id: &ModId) -> PathBuf {
        let file = crate::storage::file_name(id.as_str());
        self.captures_root.join(file.strip_suffix(".json").unwrap_or(&file))
    }

    /// A thumbnail made for a mod (its handle), counted against its caps.
    fn thumb_add(&self, main: &MainThread, id: &ModId, state: State) -> ApiResult<Handle> {
        let src = {
            let mut c = self.capture.borrow_mut();
            if c.thumbs.count_of(id) >= THUMBS {
                return Err(ApiError::limit(format!("a mod holds at most {THUMBS} thumbnails: release one first")));
            }
            c.next_src += 1;
            format!("{CAPTURE_PREFIX}{}", c.next_src)
        };
        let h = self
            .capture
            .borrow_mut()
            .thumbs
            .insert(id, Thumb { src, state, key: LiveKey::default() })
            .ok_or_else(|| ApiError::limit("the game holds too many thumbnails"))?;
        let owner = id.clone();
        let key = self.live_add(main, id, "a thumbnail".into(), move |s, _| s.thumb_drop(&owner, h));
        if let Some(t) = self.capture.borrow_mut().thumbs.get_mut(id, h) {
            t.key = key;
        }
        Ok(h)
    }

    fn thumb_drop(&self, id: &ModId, h: Handle) {
        let mut c = self.capture.borrow_mut();
        if let Some(t) = c.thumbs.remove(id, h)
            && let State::Pending { ask, .. } = t.state
        {
            c.asks.retain(|a| a.id != ask);
            drop(c);
            self.ui_changed();
        }
    }

    /// At the frame's start: the renderer's answers taken (each thumbnail's pixels, or its failure), and an ask
    /// unanswered for [`WAIT_NS`] failed. The UI is built again when anything changed (the asks left, the images).
    pub(crate) fn capture_frame(&self) {
        let answers = match self.hosts().ui {
            Some(sink) if !self.capture.borrow().asks.is_empty() => sink.take_captured(),
            _ => Vec::new(),
        };
        let now = host_sys::time::now_ns();
        let mut changed = false;
        let mut c = self.capture.borrow_mut();
        for a in answers {
            let Some(t) = c
                .thumbs
                .iter_mut()
                .find_map(|(_, _, t)| matches!(t.state, State::Pending { ask, .. } if ask == a.id).then_some(t))
            else {
                continue;
            };
            t.state = match a.pixels {
                Some((w, h, px)) if px.len() == (w as usize) * (h as usize) * 4 => {
                    State::Ready { w, h, px: Arc::from(px) }
                }
                _ => State::Failed("the renderer could not copy the picture".into()),
            };
            changed = true;
        }
        for (_, _, t) in c.thumbs.iter_mut() {
            if let State::Pending { since_ns, .. } = t.state
                && now - since_ns > WAIT_NS
            {
                t.state = State::Failed("the renderer did not copy the picture within 4 seconds".into());
                changed = true;
            }
        }
        if changed {
            let pending: Vec<u32> = c
                .thumbs
                .iter()
                .filter_map(|(_, _, t)| match t.state {
                    State::Pending { ask, .. } => Some(ask),
                    _ => None,
                })
                .collect();
            c.asks.retain(|a| pending.contains(&a.id));
            drop(c);
            self.ui_changed();
        }
    }

    /// The asks the renderer has not answered, for the UI's snapshot.
    pub(crate) fn capture_asks(&self) -> Vec<CaptureAsk> {
        self.capture.borrow().asks.clone()
    }

    /// A mod's thumbnail by its `src`, as its images see it.
    pub(crate) fn capture_pixels(&self, id: &ModId, src: &str) -> Captured {
        let c = self.capture.borrow();
        let found = c.thumbs.iter().find(|(_, owner, t)| *owner == id && t.src == src).map(|(_, _, t)| &t.state);
        match found {
            None => Captured::Failed("the mod has no thumbnail of that src (released, or another mod's)".into()),
            Some(State::Pending { .. }) => Captured::Waiting,
            Some(State::Ready { w, h, px }) => Captured::Ready(*w, *h, Arc::clone(px)),
            Some(State::Failed(why)) => Captured::Failed(why.clone()),
        }
    }

    fn saved_names(&self, id: &ModId) -> Vec<String> {
        let mut names: Vec<String> = self
            .disk
            .list(&self.captures_dir(id))
            .unwrap_or_default()
            .into_iter()
            .filter(|e| e.kind == EntryKind::File)
            .filter_map(|e| e.name.and_then(|n| n.strip_suffix(".png").map(str::to_owned)))
            .filter(|n| name_ok(n).is_ok())
            .collect();
        names.sort();
        names
    }
}

impl CaptureApi for Services {
    fn thumbnail(&self, cx: &mut CallCx<'_>, options: &ThumbnailOptions) -> ApiResult<Handle> {
        let main = cx.main()?;
        let (rect, (width, height)) = ask_of(options)?;
        let id = cx.mod_id.clone();
        let pending = self
            .capture
            .borrow()
            .thumbs
            .iter()
            .filter(|(_, owner, t)| *owner == &id && matches!(t.state, State::Pending { .. }))
            .count();
        if pending >= PENDING {
            return Err(ApiError::limit(format!(
                "a mod has at most {PENDING} thumbnails waiting for the picture: wait for one to be taken"
            )));
        }
        let ask = {
            let mut c = self.capture.borrow_mut();
            c.next_ask = c.next_ask.wrapping_add(1).max(1);
            c.next_ask
        };
        let handle = self.thumb_add(main, &id, State::Pending { ask, since_ns: host_sys::time::now_ns() })?;
        self.capture.borrow_mut().asks.push(CaptureAsk { id: ask, w: width, h: height, rect });
        self.ui_changed();
        Ok(handle)
    }

    fn load(&self, cx: &mut CallCx<'_>, name: &str) -> ApiResult<Handle> {
        let main = cx.main()?;
        name_ok(name)?;
        let id = cx.mod_id.clone();
        let path = self.captures_dir(&id).join(format!("{name}.png"));
        let Ok(bytes) = self.disk.read(&path, FILE_MAX) else {
            return Err(ApiError::new(
                crate::error::ErrorClass::NotFound,
                format!("the mod saved no thumbnail \"{name}\""),
            ));
        };
        let state = match png::decode_rgba(&bytes, SIDE_MAX) {
            Ok(img) => State::Ready { w: img.width, h: img.height, px: Arc::from(img.rgba) },
            Err(e) => State::Failed(format!("its file could not be read: {e}")),
        };
        self.thumb_add(main, &id, state)
    }

    fn saved(&self, cx: &mut CallCx<'_>) -> ApiResult<Vec<String>> {
        Ok(self.saved_names(cx.mod_id))
    }

    fn remove(&self, cx: &mut CallCx<'_>, name: &str) -> ApiResult<bool> {
        name_ok(name)?;
        let path = self.captures_dir(cx.mod_id).join(format!("{name}.png"));
        Ok(self.disk.kind(&path) == Some(EntryKind::File) && self.disk.remove_file(&path))
    }
}

impl ThumbnailApi for Services {
    fn src(&self, cx: &mut CallCx<'_>, this: Handle) -> ApiResult<String> {
        let c = self.capture.borrow();
        let t = c.thumbs.get(cx.mod_id, this).ok_or_else(|| ApiError::stale("thumbnail"))?;
        Ok(t.src.clone())
    }

    fn state(&self, cx: &mut CallCx<'_>, this: Handle) -> ApiResult<ThumbnailState> {
        let c = self.capture.borrow();
        let t = c.thumbs.get(cx.mod_id, this).ok_or_else(|| ApiError::stale("thumbnail"))?;
        Ok(match t.state {
            State::Pending { .. } => ThumbnailState::Pending,
            State::Ready { .. } => ThumbnailState::Ready,
            State::Failed(_) => ThumbnailState::Failed,
        })
    }

    fn failure(&self, cx: &mut CallCx<'_>, this: Handle) -> ApiResult<String> {
        let c = self.capture.borrow();
        let t = c.thumbs.get(cx.mod_id, this).ok_or_else(|| ApiError::stale("thumbnail"))?;
        Ok(match &t.state {
            State::Failed(why) => why.clone(),
            _ => String::new(),
        })
    }

    fn save(&self, cx: &mut CallCx<'_>, this: Handle, name: &str) -> ApiResult<()> {
        name_ok(name)?;
        let id = cx.mod_id.clone();
        let (w, h, px) = {
            let c = self.capture.borrow();
            let t = c.thumbs.get(&id, this).ok_or_else(|| ApiError::stale("thumbnail"))?;
            match &t.state {
                State::Ready { w, h, px } => (*w, *h, Arc::clone(px)),
                _ => return Err(ApiError::context("the thumbnail is not taken: save it once its state() is ready")),
            }
        };
        let dir = self.captures_dir(&id);
        let names = self.saved_names(&id);
        if names.len() >= SAVED && !names.iter().any(|n| n == name) {
            return Err(ApiError::limit(format!("a mod keeps at most {SAVED} thumbnails: remove one first")));
        }
        let png = png::encode_rgba(w, h, &px).ok_or_else(|| ApiError::host("the thumbnail could not be made a PNG"))?;
        if !self.disk.make_dirs(&dir) || !self.disk.write_atomic(&dir.join(format!("{name}.png")), &png) {
            return Err(ApiError::host(format!("the thumbnail {name} could not be written")));
        }
        Ok(())
    }

    fn release(&self, cx: &mut CallCx<'_>, this: Handle) -> ApiResult<()> {
        let key = self.capture.borrow().thumbs.get(cx.mod_id, this).map(|t| t.key);
        if let Some(k) = key {
            self.thumb_drop(cx.mod_id, this);
            self.live_end(k);
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests;
