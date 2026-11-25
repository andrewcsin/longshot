//! The stand-in renderer's settings declarations (`host_sys::renderer_settings`): a list a test gives, each row's
//! state, and what the code under test asked of them.

use std::cell::RefCell;
use std::collections::HashMap;

use crate::renderer_settings::{Decl, Kind, State};

#[derive(Default)]
struct Fake {
    generation: u64,
    decls: Vec<Decl>,
    states: HashMap<String, State>,
    texts: HashMap<(String, i32), String>,
    asked: Vec<String>,
    reads: [u64; 3],
    held: bool,
}

thread_local! {
    static FAKE: RefCell<Fake> = RefCell::new(Fake::default());
}

fn with<R>(f: impl FnOnce(&mut Fake) -> R) -> R {
    FAKE.with(|h| f(&mut h.borrow_mut()))
}

pub(crate) fn reset() {
    with(|f| *f = Fake::default());
}

/// The renderer's declarations from now on (their generation moves on); every row with a value shown, at its default.
pub fn put(decls: Vec<Decl>) {
    with(|f| {
        f.generation += 1;
        for d in &decls {
            if d.kind.is_some_and(|k| k.has_value() || matches!(k, Kind::Text | Kind::Binding | Kind::Question)) {
                f.states.entry(d.key.clone()).or_insert_with(|| State {
                    value: d.default_value,
                    shown: true,
                    ..State::default()
                });
            }
        }
        f.decls = decls;
    });
}

/// A row's state.
pub fn put_state(key: &str, s: State) {
    with(|f| {
        f.states.insert(key.to_owned(), s);
    });
}

/// A value's text on a row.
pub fn put_text_of(key: &str, value: i32, text: &str) {
    with(|f| {
        f.texts.insert((key.to_owned(), value), text.to_owned());
    });
}

/// What was asked, in order: `"set <key> <value>"`, `"press <key>"`, `"text <key> <text>"`.
#[must_use]
pub fn asked() -> Vec<String> {
    with(|f| f.asked.clone())
}

/// The declarations' read held back (true), as a renderer still busy at the start: `decls` answers "not ready" until
/// it is let go.
pub fn hold(on: bool) {
    with(|f| f.held = on);
}

/// Whether the declarations' read is held back (`hold`).
#[must_use]
pub fn held() -> bool {
    with(|f| f.held)
}

/// How often the code under test read the renderer's settings: the declarations' list, a row's state, a value's text.
#[must_use]
pub fn reads() -> [u64; 3] {
    with(|f| f.reads)
}

pub(crate) fn list() -> (u64, Vec<Decl>) {
    with(|f| {
        f.reads[0] += 1;
        (f.generation, f.decls.clone())
    })
}

pub(crate) fn generation() -> u64 {
    with(|f| f.generation)
}

pub(crate) fn state(key: &str) -> Option<State> {
    with(|f| {
        f.reads[1] += 1;
        f.states.get(key).cloned()
    })
}

pub(crate) fn text(key: &str, value: i32) -> String {
    with(|f| {
        f.reads[2] += 1;
        f.texts.get(&(key.to_owned(), value)).cloned().unwrap_or_default()
    })
}

pub(crate) fn set(key: &str, value: i32) -> i32 {
    with(|f| {
        let Some(s) = f.states.get_mut(key) else { return 0 };
        if s.fixed {
            return -1;
        }
        s.value = value;
        f.asked.push(format!("set {key} {value}"));
        1
    })
}

fn has_kind(f: &Fake, key: &str, kind: Kind) -> bool {
    f.decls.iter().any(|d| d.key == key && d.kind == Some(kind))
}

pub(crate) fn press(key: &str) -> bool {
    with(|f| {
        // (a button's action, a choice's verb, a binding's defaults back)
        let presses = f.decls.iter().any(|d| {
            d.key == key
                && (d.kind == Some(Kind::Button)
                    || d.kind == Some(Kind::Binding)
                    || (d.kind == Some(Kind::Choice) && !d.verb.is_empty()))
        });
        if !presses {
            return false;
        }
        f.asked.push(format!("press {key}"));
        true
    })
}

pub(crate) fn put_text(key: &str, text: &str) -> bool {
    with(|f| {
        if !has_kind(f, key, Kind::Text) {
            return false;
        }
        f.asked.push(format!("text {key} {text}"));
        if let Some(s) = f.states.get_mut(key) {
            s.text = text.to_owned();
        }
        true
    })
}
