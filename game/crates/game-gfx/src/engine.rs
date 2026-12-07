//! The engine API (`gpu/vk/engine_api.h`, `MkwVkEngine`) as a Rust backend: what the ported code records through.
//!
//! [`backend`] is the renderer's table behind [`Backend`]. The engine callbacks are installed at start, before the
//! renderer exists, so the table is asked for at the first call that wants it, not at install: while the host gives
//! none (the renderer not started, or started without `RX_VK_ENGINE`) the answer is `None` and the next call asks
//! again; once given it is kept for the run. A ported callback goes through its [`Port`]: no table, it answers 0 (the
//! lifted body runs) and says so in the log once.
//!
//! Nothing here writes anything shared per call (an increment of one shared counter a call, measured, cost 12-29 times
//! the call itself at 6 threads): the table is read with a load, and a port's one line is written only while there is
//! no table.
#![allow(unsafe_code)]

use core::sync::atomic::{AtomicBool, Ordering::Relaxed};
use std::sync::OnceLock;

use host_sys::gfx_engine::{MkwVkEngList, MkwVkEngListDesc, MkwVkEngRange, MkwVkEngine};

/// A command list of the backend's: the renderer's `MkwVkEngList` pointer, or the trace's number; 0 is none.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct ListId(pub u64);

/// The engine API's entries (`MkwVkEngine`'s), each as the table's, its arrays as slices.
pub trait Backend: Sync {
    /// A list begun; `ListId(0)` when none can be had.
    fn list_begin(&self, d: &MkwVkEngListDesc) -> ListId;
    /// The list ended: then submitted or called.
    fn list_end(&self, l: ListId);
    /// The list dropped unended: nothing of it runs.
    fn list_discard(&self, l: ListId);
    /// Buffer ranges of `kind` (`MKWVK_ENG_UNIFORM`, `MKWVK_ENG_STORAGE`) bound to a stage's slots from `first`.
    fn bind_buffers(&self, l: ListId, kind: u32, stage: u32, first: u32, r: &[MkwVkEngRange]);
    /// Handles of `kind` (`MKWVK_ENG_TEXTURE`, `MKWVK_ENG_IMAGE`, `MKWVK_ENG_SAMPLER`) bound to a stage's slots from
    /// `first`.
    fn bind_handles(&self, l: ListId, kind: u32, stage: u32, first: u32, h: &[u64]);
}

/// The renderer's table: each entry called as it is (the table lives for the run).
struct Table(&'static MkwVkEngine);

fn list_ptr(l: ListId) -> *mut MkwVkEngList {
    core::ptr::with_exposed_provenance_mut(l.0 as usize)
}

/// A slice's length as the table's count (a slice past `u32::MAX` items is cut: none is).
fn count<T>(s: &[T]) -> u32 {
    u32::try_from(s.len()).unwrap_or(u32::MAX)
}

impl Backend for Table {
    fn list_begin(&self, d: &MkwVkEngListDesc) -> ListId {
        let Some(f) = self.0.list_begin else { return ListId(0) };
        // SAFETY: the renderer's entry, given a descriptor that outlives the call.
        ListId(unsafe { f(d) }.expose_provenance() as u64)
    }

    fn list_end(&self, l: ListId) {
        if let Some(f) = self.0.list_end {
            // SAFETY: a list the renderer gave.
            unsafe { f(list_ptr(l)) }
        }
    }

    fn list_discard(&self, l: ListId) {
        if let Some(f) = self.0.list_discard {
            // SAFETY: a list the renderer gave.
            unsafe { f(list_ptr(l)) }
        }
    }

    fn bind_buffers(&self, l: ListId, kind: u32, stage: u32, first: u32, r: &[MkwVkEngRange]) {
        if let Some(f) = self.0.bind_buffers {
            // SAFETY: a list the renderer gave; count(r) ranges at r's start, alive for the call.
            unsafe { f(list_ptr(l), kind, stage, first, count(r), r.as_ptr()) }
        }
    }

    fn bind_handles(&self, l: ListId, kind: u32, stage: u32, first: u32, h: &[u64]) {
        if let Some(f) = self.0.bind_handles {
            // SAFETY: a list the renderer gave; count(h) handles at h's start, alive for the call.
            unsafe { f(list_ptr(l), kind, stage, first, count(h), h.as_ptr()) }
        }
    }
}

/// The table once the host has given it.
static TABLE: OnceLock<Table> = OnceLock::new();

/// The renderer's engine API, `None` while the host has no table (asked again at the next call).
#[must_use]
pub fn backend() -> Option<&'static dyn Backend> {
    #[cfg(any(test, feature = "fake"))]
    if let Some(b) = SCOPED.get() {
        return Some(b);
    }
    if let Some(t) = TABLE.get() {
        return Some(t);
    }
    // SAFETY: the host's table is the renderer's, which stays for the whole run once started (the stand-in host's, a
    // static's).
    let t = unsafe { host_sys::gfx_engine::table().as_ref() }?;
    Some(TABLE.get_or_init(|| Table(t)))
}

/// A ported site's way to the backend: each port has one, a `static`, by its site's name.
pub struct Port {
    site: &'static str,
    said: AtomicBool,
}

impl Port {
    /// The port at the site `site`.
    #[must_use]
    pub const fn new(site: &'static str) -> Self {
        Self { site, said: AtomicBool::new(false) }
    }

    /// [`backend`]; `None` (the callback answers 0: the lifted body runs) said once in the log, `engine: <site>: no
    /// table`.
    pub fn backend(&self) -> Option<&'static dyn Backend> {
        let b = backend();
        if b.is_none() && !self.said.load(Relaxed) && !self.said.swap(true, Relaxed) {
            host_sys::log::warn(&format!("engine: {}: no table", self.site));
        }
        b
    }
}

#[cfg(any(test, feature = "fake"))]
thread_local! {
    /// The backend [`with_backend`] set on this thread.
    static SCOPED: core::cell::Cell<Option<&'static dyn Backend>> = const { core::cell::Cell::new(None) };
}

/// Runs `f` with [`backend`] answering `b` on this thread (a test's trace), and as before after.
#[cfg(any(test, feature = "fake"))]
pub fn with_backend<R>(b: &dyn Backend, f: impl FnOnce() -> R) -> R {
    /// Puts the backend before back, `f` returned or not.
    struct Restore(Option<&'static dyn Backend>);
    impl Drop for Restore {
        fn drop(&mut self) {
            SCOPED.set(self.0);
        }
    }
    // SAFETY: the reference is answered only on this thread while f runs (Restore takes it back as f ends, panic or
    // not); what f does with backend()'s answer is a test's own (it must not keep it past f).
    let b = unsafe { core::mem::transmute::<&dyn Backend, &'static dyn Backend>(b) };
    let _restore = Restore(SCOPED.replace(Some(b)));
    f()
}
