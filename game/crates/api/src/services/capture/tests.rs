//! Thumbnails of the picture, game-free: the asks, the renderer's answers through the UI sink, the mod's images, the
//! saved files.

use std::sync::{Arc, Mutex};

use super::*;
use crate::bindings::{CaptureRect, ThumbnailSize};
use crate::call::CallCx;
use crate::disk::MemDisk;
use crate::manifest::{Reader, parse};
use crate::perms::Grants;
use crate::services::host::{CapturedPixels, Hosts, UiSink};
use crate::services::together::tests::Host;
use crate::services::ui::UiEvent;
use crate::services::ui::snapshot::Snapshot;

/// The renderer, made up: the snapshots published, and the thumbnails it will answer.
#[derive(Default)]
struct Renderer {
    got: Mutex<Vec<Arc<Snapshot>>>,
    answers: Mutex<Vec<CapturedPixels>>,
}

impl UiSink for Renderer {
    fn publish(&self, s: Arc<Snapshot>) {
        self.got.lock().unwrap().push(s);
    }
    fn take_events(&self) -> Vec<UiEvent> {
        Vec::new()
    }
    fn take_captured(&self) -> Vec<CapturedPixels> {
        std::mem::take(&mut *self.answers.lock().unwrap())
    }
}

fn setup() -> (MainThread, Services, ModId, Arc<Renderer>, Arc<MemDisk>) {
    host_sys::fake::reset();
    let main = MainThread::for_tests();
    let disk = Arc::new(MemDisk::new());
    let mut s = Services::for_tests(disk.clone());
    let id = ModId::new("app/editor");
    let m = Arc::new(
        parse(br#"{"id":"app/editor","name":"Editor","version":"1.0.0","permissions":["ui.window"]}"#, Reader::Player)
            .unwrap(),
    );
    s.mod_starting(&main, &id, &m, &Grants::from_names(["ui.window"]), false);
    let r = Arc::new(Renderer::default());
    s.set_hosts(Hosts { ui: Some(r.clone() as Arc<dyn UiSink>), ..Hosts::default() });
    (main, s, id, r, disk)
}

fn opts(rect: Option<CaptureRect>, w: Option<i64>, h: Option<i64>) -> ThumbnailOptions {
    ThumbnailOptions { rect, size: Some(ThumbnailSize { width: w, height: h }) }
}

#[test]
fn an_ask_is_checked() {
    let ok = ask_of(&ThumbnailOptions::default()).unwrap();
    assert_eq!(ok, ([0.0, 0.0, 1.0, 1.0], (128, 128)));
    let part = CaptureRect { x: Some(0.25), y: Some(0.5), width: Some(0.5), height: None };
    assert_eq!(ask_of(&opts(Some(part), Some(64), None)).unwrap(), ([0.25, 0.5, 0.5, 0.5], (64, 128)));
    for bad in [
        opts(None, Some(8), None),
        opts(None, Some(512), None),
        opts(Some(CaptureRect { x: Some(0.9), width: Some(0.5), ..CaptureRect::default() }), None, None),
        opts(Some(CaptureRect { x: Some(-0.1), ..CaptureRect::default() }), None, None),
        opts(Some(CaptureRect { width: Some(0.001), ..CaptureRect::default() }), None, None),
        opts(Some(CaptureRect { y: Some(f64::NAN), ..CaptureRect::default() }), None, None),
    ] {
        assert_eq!(ask_of(&bad).unwrap_err().class, crate::error::ErrorClass::Argument, "{bad:?}");
    }
}

#[test]
fn a_thumbnail_is_asked_in_the_snapshot_and_taken_from_the_renderers_answer() {
    let (main, mut s, id, r, _) = setup();
    let mut host = Host::new();
    let h = {
        let mut cx = CallCx::on_main(&main, &id, &mut host);
        let h = s.thumbnail(&mut cx, &opts(None, Some(16), Some(16))).unwrap();
        assert_eq!(s.state(&mut cx, h).unwrap(), ThumbnailState::Pending);
        h
    };
    s.ui_frame_end(&main);
    let asks = r.got.lock().unwrap().last().unwrap().captures.clone();
    assert_eq!(asks.len(), 1);
    assert_eq!((asks[0].w, asks[0].h), (16, 16));
    let src = {
        let mut cx = CallCx::on_main(&main, &id, &mut host);
        s.src(&mut cx, h).unwrap()
    };
    assert!(matches!(s.capture_pixels(&id, &src), Captured::Waiting));
    assert!(matches!(s.capture_pixels(&ModId::new("other/mod"), &src), Captured::Failed(_)), "another mod's src");
    // (the renderer's answer, taken at the next frame's start: the ask leaves the snapshot)
    r.answers.lock().unwrap().push(CapturedPixels { id: asks[0].id, pixels: Some((16, 16, vec![7; 16 * 16 * 4])) });
    s.capture_frame();
    s.ui_frame_end(&main);
    assert!(r.got.lock().unwrap().last().unwrap().captures.is_empty());
    assert!(matches!(s.capture_pixels(&id, &src), Captured::Ready(16, 16, _)));
    let mut cx = CallCx::on_main(&main, &id, &mut host);
    assert_eq!(s.state(&mut cx, h).unwrap(), ThumbnailState::Ready);
    // (released: its src shows nothing)
    s.release(&mut cx, h).unwrap();
    assert!(matches!(s.capture_pixels(&id, &src), Captured::Failed(_)));
    assert!(s.src(&mut cx, h).is_err(), "a stale handle");
}

#[test]
fn a_thumbnail_not_answered_fails_and_the_caps_hold() {
    let (main, s, id, _, _) = setup();
    let mut host = Host::new();
    let mut cx = CallCx::on_main(&main, &id, &mut host);
    let first = s.thumbnail(&mut cx, &ThumbnailOptions::default()).unwrap();
    for _ in 1..PENDING {
        s.thumbnail(&mut cx, &ThumbnailOptions::default()).unwrap();
    }
    assert_eq!(s.thumbnail(&mut cx, &ThumbnailOptions::default()).unwrap_err().class, crate::error::ErrorClass::Limit);
    host_sys::fake::advance(WAIT_NS + 1);
    s.capture_frame();
    assert_eq!(s.state(&mut cx, first).unwrap(), ThumbnailState::Failed);
    assert!(s.failure(&mut cx, first).unwrap().contains("4 seconds"));
    assert!(s.capture_asks().is_empty());
    assert_eq!(s.save(&mut cx, first, "shot").unwrap_err().class, crate::error::ErrorClass::Context, "not ready");
}

#[test]
fn a_saved_thumbnail_is_a_file_of_the_games_and_loads_again() {
    let (main, s, id, r, disk) = setup();
    let mut host = Host::new();
    let mut cx = CallCx::on_main(&main, &id, &mut host);
    let h = s.thumbnail(&mut cx, &opts(None, Some(16), Some(16))).unwrap();
    let ask = s.capture_asks()[0].id;
    r.answers.lock().unwrap().push(CapturedPixels { id: ask, pixels: Some((16, 16, vec![200; 16 * 16 * 4])) });
    s.capture_frame();
    assert!(s.save(&mut cx, h, "Bad Name").is_err());
    s.save(&mut cx, h, "octorok-1").unwrap();
    assert!(disk.get("/u/modstore/captures/app~editor/octorok-1.png").is_some(), "outside the mod's own folder");
    assert_eq!(s.saved(&mut cx).unwrap(), vec!["octorok-1".to_owned()]);
    let again = s.load(&mut cx, "octorok-1").unwrap();
    assert_eq!(s.state(&mut cx, again).unwrap(), ThumbnailState::Ready);
    let src = s.src(&mut cx, again).unwrap();
    assert!(matches!(s.capture_pixels(&id, &src), Captured::Ready(16, 16, px) if px[0] == 200));
    assert_eq!(s.load(&mut cx, "none").unwrap_err().class, crate::error::ErrorClass::NotFound);
    assert!(s.remove(&mut cx, "octorok-1").unwrap());
    assert!(!s.remove(&mut cx, "octorok-1").unwrap());
    assert!(s.saved(&mut cx).unwrap().is_empty());
}
