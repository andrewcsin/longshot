//! The UI thread: [`crate::core::Core`] on a thread of its own (`lsmod-ui2`), ticked per present.
//!
//! The presenting thread calls [`UiThread::present`] each present: it hands over that present's input and the
//! target's size and wakes the thread, and takes the newest frame the thread finished (so the UI is at most one
//! present behind its input, and the present never waits for a layout). With nothing changed the thread finishes no
//! new frame and the present gets the last one again, marked `same`: an idle tree costs a wake-up and a compare.
//! The main thread's batches come by [`UiThread::send`]; the events go back by [`UiThread::take_events`].

use std::sync::{Arc, Condvar, Mutex, PoisonError};
use std::thread::JoinHandle;

use crate::core::{Core, Msg};
use crate::draw::Frame;
use crate::events::Event;
use crate::input::{Input, Output};

#[derive(Default)]
struct Shared {
    msgs: Vec<Msg>,
    input: Option<(Input, u32, u32)>,
    /// The newest finished frame, not yet taken.
    done: Option<Frame>,
    events: Vec<Event>,
    out: Output,
    stop: bool,
    dropped: u64,
}

/// The UI thread's handle.
pub struct UiThread {
    shared: Arc<(Mutex<Shared>, Condvar)>,
    join: Option<JoinHandle<()>>,
    /// The frame the presenting thread holds (the renderer's until the next present).
    held: Option<Frame>,
}

impl std::fmt::Debug for UiThread {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("UiThread").finish_non_exhaustive()
    }
}

fn lock(m: &Mutex<Shared>) -> std::sync::MutexGuard<'_, Shared> {
    m.lock().unwrap_or_else(PoisonError::into_inner)
}

impl UiThread {
    /// The thread started, with an empty UI. `prepare` runs on it first (the host's below-normal priority).
    pub fn spawn(prepare: impl FnOnce() + Send + 'static) -> std::io::Result<Self> {
        let shared = Arc::new((Mutex::new(Shared::default()), Condvar::new()));
        let s2 = Arc::clone(&shared);
        let join = std::thread::Builder::new().name("lsmod-ui2".into()).spawn(move || {
            prepare();
            run(&s2);
        })?;
        Ok(Self { shared, join: Some(join), held: None })
    }

    /// A message of the main thread's, applied at the thread's next tick.
    pub fn send(&self, m: Msg) {
        let (mx, cv) = &*self.shared;
        lock(mx).msgs.push(m);
        cv.notify_one();
    }

    /// One present: its input handed over, and the newest frame (the last one again, `same`, when none is new;
    /// `None` before the first). The frame is the caller's until its next call.
    pub fn present(&mut self, input: Input, width: u32, height: u32) -> (Option<&Frame>, Output) {
        let (mx, cv) = &*self.shared;
        let (fresh, out) = {
            let mut g = lock(mx);
            g.input = Some((input, width, height));
            let mut out = g.out.clone();
            out.copy = g.out.copy.take(); // (a copy asked for once)
            (g.done.take(), out)
        };
        cv.notify_one();
        match fresh {
            Some(f) => self.held = Some(f),
            None => {
                if let Some(h) = &mut self.held {
                    h.same = true;
                    // (what changed of the textures was the last frame's: told once)
                    for p in &mut h.pages {
                        p.dirty = [0; 4];
                        p.pixels = Vec::new();
                        p.fresh = false;
                    }
                    for i in &mut h.images {
                        i.fresh = None;
                    }
                    h.dropped_pages.clear();
                    h.dropped_images.clear();
                }
            }
        }
        (self.held.as_ref(), out)
    }

    /// The events posted since the last call, and how many were dropped in all.
    pub fn take_events(&self) -> (Vec<Event>, u64) {
        let (mx, _) = &*self.shared;
        let mut g = lock(mx);
        (std::mem::take(&mut g.events), g.dropped)
    }
}

impl Drop for UiThread {
    fn drop(&mut self) {
        {
            let (mx, cv) = &*self.shared;
            lock(mx).stop = true;
            cv.notify_one();
        }
        if let Some(j) = self.join.take() {
            let _ = j.join();
        }
    }
}

fn run(shared: &Arc<(Mutex<Shared>, Condvar)>) {
    let mut core = Core::new();
    let (mx, cv) = &**shared;
    loop {
        let (msgs, input) = {
            let mut g = lock(mx);
            while !g.stop && g.msgs.is_empty() && g.input.is_none() {
                g = cv.wait(g).unwrap_or_else(PoisonError::into_inner);
            }
            if g.stop {
                return;
            }
            (std::mem::take(&mut g.msgs), g.input.take())
        };
        for m in msgs {
            core.apply(m);
        }
        let Some((input, w, h)) = input else { continue };
        let frame = core.tick(&input, w, h);
        let events = core.take_events();
        let mut g = lock(mx);
        if let Some(f) = frame {
            // (a frame not taken yet is replaced: what it said changed of the textures is carried into the new one)
            if let Some(old) = g.done.take() {
                g.done = Some(merge(old, f, &|id| core.atlas().page_pixels(id).map(<[u8]>::to_vec)));
            } else {
                g.done = Some(f);
            }
        }
        if g.events.len() + events.len() > crate::caps::EVENTS {
            let room = crate::caps::EVENTS.saturating_sub(g.events.len());
            g.dropped += u64::try_from(events.len().saturating_sub(room)).unwrap_or(0);
            g.events.extend(events.into_iter().take(room));
        } else {
            g.events.extend(events);
        }
        g.dropped += std::mem::take(&mut core.dropped);
        let mut out = core.output();
        if out.copy.is_none() {
            out.copy = g.out.copy.take(); // (one not taken yet by a present is kept)
        }
        g.out = out;
    }
}

/// `new` over `old`, a frame the renderer never took: `old`'s texture changes kept (a page's dirty rects merged, its
/// pixels taken whole from `new` when both changed it; images still fresh; drops of both).
fn merge(old: Frame, mut new: Frame, whole: &dyn Fn(u32) -> Option<Vec<u8>>) -> Frame {
    for p in &mut new.pages {
        let Some(o) = old.pages.iter().find(|o| o.id == p.id) else { continue };
        if o.dirty[2] == 0 {
            continue;
        }
        p.fresh |= o.fresh;
        if p.dirty[2] == 0 {
            p.dirty = o.dirty;
            p.pixels.clone_from(&o.pixels);
        } else {
            // (both changed it)
            let x0 = o.dirty[0].min(p.dirty[0]);
            let y0 = o.dirty[1].min(p.dirty[1]);
            let x1 = (o.dirty[0] + o.dirty[2]).max(p.dirty[0] + p.dirty[2]);
            let y1 = (o.dirty[1] + o.dirty[3]).max(p.dirty[1] + p.dirty[3]);
            if [x0, y0, x1 - x0, y1 - y0] != p.dirty
                && let Some(px) = whole(p.id)
            {
                // (the union's texels are not at hand: the page sent whole, as new, which every renderer takes)
                p.fresh = true;
                p.dirty = [0, 0, p.width, p.height];
                p.pixels = px;
            }
        }
    }
    for i in &mut new.images {
        if i.fresh.is_none()
            && let Some(o) = old.images.iter().find(|o| o.id == i.id)
        {
            i.fresh.clone_from(&o.fresh);
        }
    }
    let mut dp = old.dropped_pages;
    dp.extend(new.dropped_pages);
    new.dropped_pages = dp;
    let mut di = old.dropped_images;
    di.extend(new.dropped_images);
    new.dropped_images = di;
    new
}
