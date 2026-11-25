//! The fake game's UI2 (`game.ui2`): the UI thread's [`Core`], run synchronously at each frame of the test, so a mod's
//! `longshot/ui/next` tree gets real layout (taffy, parley with the bundled fonts) headless, and the reference
//! renderer draws its picture (`snapshot()`). The test acts as the player through the same input the renderer gives.

use std::cell::RefCell;
use std::sync::Arc;

use api::services::ui2::Ui2Sink;
use game_ui::core::{Core, Msg};
use game_ui::draw::Frame;
use game_ui::events::Event;
use game_ui::input::{Input, button, flag, nav};
use game_ui::reference::{Picture, Textures};
use serde_json::{Value as J, json};

/// The target the fake game draws at.
pub const SIZE: [u32; 2] = [1920, 1080];

// (the UI's Core holds the fonts' caches, which stay on one thread: the fake game's, where the test, the services and
//  its sink all run)
thread_local! {
    static INNER: RefCell<Inner> = RefCell::new(Inner::default());
}

#[derive(Default)]
struct Inner {
    core: Core,
    events: Vec<Event>,
    textures: Textures,
    picture: Option<Picture>,
}

/// UI2 as the fake game runs it (its state the fake game's thread's).
#[derive(Debug, Default)]
pub struct FakeUi2;

fn with<T>(f: impl FnOnce(&mut Inner) -> T) -> T {
    INNER.with(|i| f(&mut i.borrow_mut()))
}

impl Ui2Sink for FakeUi2 {
    fn send(&self, m: Msg) {
        with(|g| {
            // (the test's runs never read the system's fonts: the same pictures on every PC)
            g.core.fonts().set_system_auto(false);
            g.core.apply(m);
        });
    }

    fn take_events(&self) -> (Vec<Event>, u64) {
        with(|g| (std::mem::take(&mut g.events), 0))
    }
}

fn draw(g: &mut Inner, f: &Frame) {
    g.textures.take(f);
    g.picture = Some(game_ui::reference::render(f, &g.textures));
}

impl FakeUi2 {
    fn tick(&self, input: &Input) {
        with(|g| {
            if let Some(f) = g.core.tick(input, SIZE[0], SIZE[1]) {
                draw(g, &f);
            }
            let ev = g.core.take_events();
            g.events.extend(ev);
        });
    }

    /// One call of `game.ui2`'s.
    pub fn call(&self, op: &str, a: &J) -> Result<J, String> {
        match op {
            // (each frame of the test: a present with no input)
            "tick" => {
                self.tick(&Input { dt: 1.0 / 60.0, ..Input::default() });
                Ok(J::Null)
            }
            "tree" => Ok(with(|g| g.core.tree())),
            "layout" | "press" | "click" => {
                let key = self.target(a)?;
                if op == "layout" {
                    let r = with(|g| g.core.layout_of(key.0, key.1))
                        .ok_or("game.ui2.layout: it is not laid out (not shown?)")?;
                    return Ok(json!({ "x": r[0], "y": r[1], "width": r[2], "height": r[3] }));
                }
                let p = with(|g| g.core.middle_of(key)).ok_or("game.ui2.press: it is not drawn")?;
                let at = |pressed, released, buttons| Input {
                    flags: flag::POINTER_IN,
                    pointer: p,
                    pressed,
                    released,
                    buttons,
                    ..Input::default()
                };
                self.tick(&at(0, 0, 0));
                self.tick(&at(button::LEFT, 0, button::LEFT));
                self.tick(&at(0, button::LEFT, 0));
                Ok(J::Null)
            }
            "nav" => {
                let bit = match a.as_str() {
                    Some("up") => nav::UP,
                    Some("down") => nav::DOWN,
                    Some("left") => nav::LEFT,
                    Some("right") => nav::RIGHT,
                    Some("confirm") => nav::CONFIRM,
                    Some("back") => nav::BACK,
                    Some("tabPrev") => nav::TAB_PREV,
                    Some("tabNext") => nav::TAB_NEXT,
                    Some("reset") => nav::RESET,
                    _ => {
                        return Err(
                            "game.ui2.nav(dir): \"up\", \"down\", \"left\", \"right\", \"confirm\", \"back\", \
                                     \"tabPrev\", \"tabNext\" or \"reset\""
                                .into(),
                        );
                    }
                };
                self.tick(&Input { nav: bit, flags: flag::PAD, ..Input::default() });
                Ok(J::Null)
            }
            "type" => {
                let text = a.as_str().ok_or("game.ui2.type(text): text")?;
                self.tick(&Input { text: text.into(), ..Input::default() });
                Ok(J::Null)
            }
            "key" => {
                let vk =
                    a.as_u64().and_then(|v| u16::try_from(v).ok()).ok_or("game.ui2.key(vk): a virtual-key code")?;
                self.tick(&Input { keys: vec![vk], ..Input::default() });
                Ok(J::Null)
            }
            "focused" => {
                let (w, f) = with(|g| g.core.focused());
                Ok(json!({ "window": w.map(|k| k.1), "control": f.map(|k| k.1) }))
            }
            "snapshot" => {
                let png = with(|g| g.picture.as_ref().map(Picture::png).unwrap_or_default());
                // (its bytes, which fake.js makes a Uint8Array: what the guide and the tests read)
                Ok(J::Array(png.into_iter().map(J::from).collect()))
            }
            _ => Err(format!("game.ui2.{op}: not in the fake game")),
        }
    }

    fn target(&self, a: &J) -> Result<(u32, u32), String> {
        if let Some(id) = a.as_u64().and_then(|v| u32::try_from(v).ok()) {
            let tree = with(|g| g.core.tree());
            let serial = tree
                .as_array()
                .and_then(|l| l.first())
                .and_then(|r| r["mod"].as_u64())
                .and_then(|v| u32::try_from(v).ok())
                .ok_or("game.ui2: nothing is mounted")?;
            return Ok((serial, id));
        }
        let text = a.as_str().ok_or("game.ui2: a target is a node id or a text shown")?;
        with(|g| g.core.find(text)).ok_or_else(|| format!("game.ui2: no text \"{text}\" is shown"))
    }
}

/// The fake game's UI2 for a session: the last session's let go.
#[must_use]
pub fn new() -> Arc<FakeUi2> {
    with(|g| *g = Inner::default());
    Arc::new(FakeUi2)
}
