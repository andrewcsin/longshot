//! The Insert menu's fallback: a few rows drawn with the mods' UI (UI, `api::services::ui`) when the menu's system mods (`system/menu` and
//! `system/mods-tab`, TypeScript) do not run (the script engine or a script failed to load or start). Engine code, not a
//! mod: its tree is the engine's own (`engine:menu-fallback`, `api::services::ui::ENGINE_PREFIX`), so it is never in the
//! mods' list, `profile.json` or the trust file, and a player cannot list, switch or remove it (game/DESIGN.md: the one
//! built-in part with no folder of its own). Never the normal path: it mounts only while one of the two does not run, and
//! UI thread hosts its page in `system/menu`'s place whenever it has one (`game_ui::core::Host`'s `fallback`, set by
//! `crate::ui` for the Insert menu's body).
//!
//! Its rows: Resume (closes the menu: the host's `@close` key), Output resolution (the renderer's `output_res` row),
//! Turn mods off (every mod of the player's switched off, from the next start) with Restart now after it, and Quit
//! (asked first). Built only while the menu is open.

use std::collections::BTreeMap;
use std::sync::{Mutex, PoisonError};

use api::call::ModId;
use api::json::string as js;
use api::loader::Edit;
use api::services::Services;
use game_sites::MainThread;
use game_ui::events::{Kind, Payload};
use host_sys::renderer_settings as rs;

/// The engine tree's id.
pub const ID: &str = "engine:menu-fallback";
/// The system mods it stands in for: it shows while one of them does not run.
pub const MENU_MODS: [&str; 2] = ["system/menu", "system/mods-tab"];
/// The renderer's row of the output resolution.
pub const RESOLUTION: &str = "output_res";
/// The renderer's option that says the Insert menu is open (`MkwVkRenderer.option` 1).
const MENU_OPEN: i32 = 1;
/// The most options a `Choice` takes (the UI channel's cap).
const CHOICES: usize = 64;

/// What a button or a choice does.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Action {
    /// Quit asked: its question shown.
    AskQuit,
    /// Quit.
    Quit,
    /// The question answered no.
    No,
    /// Every mod of the player's switched off.
    ModsOff,
    /// Restart now.
    Restart,
    /// The resolution set to the value of the option's index.
    Resolution(Vec<i32>),
}

/// What the page drew from: the resolution row, and the player's mods that are on.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Facts {
    /// `output_res`'s texts of its values, its values and its value now (`None`: no such row).
    pub resolution: Option<(Vec<String>, Vec<i32>, i32)>,
    /// The player's mods that are on (the ones Turn mods off switches off).
    pub mods_on: Vec<String>,
}

/// The tree drawn, and each input node's action.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Built {
    /// Its batch.
    pub ops: String,
    /// Each input node's action, by its id.
    pub actions: BTreeMap<u32, Action>,
}

/// The page's styles (the kit's looks, `modapi/ui/kit.tsx`: its Section, Button and Field), by their ids.
const STYLES: [(u32, &str); 7] = [
    (PAGE, r#"{"flexDirection":"column","gap":"$space.3"}"#),
    (TITLE, r#"{"color":"$accent","fontSize":"$text.large","fontWeight":"bold"}"#),
    (
        DIVIDER,
        r#"{"size":{"height":2},"alignSelf":"stretch","background":"$border","margin":{"top":"$space.1","bottom":"$space.1"}}"#,
    ),
    (
        BUTTON,
        r##"{"flexDirection":"row","alignItems":"center","justifyContent":"center","gap":"$space.2","minSize":{"height":"$row"},"padding":{"left":"$space.5","right":"$space.5","top":"$space.2","bottom":"$space.2"},"borderRadius":"$radius","background":"$surfaceRaised","border":2,"borderColor":"#00000000","color":"$ink","hover":{"background":"$selected"},"focus":{"borderColor":"$focus"},"press":{"background":"$accent","color":"$accentInk"},"alignSelf":"start"}"##,
    ),
    (MUTED, r#"{"color":"$muted"}"#),
    (FIELD, r#"{"flexDirection":"row","alignItems":"center","gap":"$space.4","minSize":{"height":"$row"}}"#),
    (FIELD_LABEL, r#"{"flexGrow":1,"flexShrink":0,"maxSize":{"width":"50%"},"color":"$ink"}"#),
];
const PAGE: u32 = 1;
const TITLE: u32 = 2;
const DIVIDER: u32 = 3;
const BUTTON: u32 = 4;
const MUTED: u32 = 5;
const FIELD: u32 = 6;
const FIELD_LABEL: u32 = 7;

/// A tree being built (UI's ops).
#[derive(Default)]
struct Tree {
    ops: Vec<String>,
    next: u32,
    actions: BTreeMap<u32, Action>,
}

impl Tree {
    fn node(&mut self, parent: u32, ty: &str, props: &str) -> u32 {
        self.next += 1;
        let id = self.next;
        self.ops.push(format!("[\"create\",{id},\"{ty}\",{{{props}}}]"));
        if parent != 0 {
            self.ops.push(format!("[\"insert\",{parent},{id},0]"));
        }
        id
    }

    fn text(&mut self, parent: u32, t: &str, style: u32) {
        let id = self.node(parent, "Text", &if style == 0 { String::new() } else { format!("\"style\":{style}") });
        self.ops.push(format!("[\"text\",{id},{}]", js(t)));
    }

    /// A titled column (the kit's Section): its title, a line under it.
    fn section(&mut self, parent: u32, title: &str) -> u32 {
        let id = self.node(parent, "Box", &format!("\"style\":{PAGE}"));
        self.text(id, title, TITLE);
        self.node(id, "Box", &format!("\"style\":{DIVIDER}"));
        id
    }

    fn button(&mut self, parent: u32, focus: &str, label: &str, extra: &str, a: Option<Action>) {
        let props =
            format!("\"style\":{BUTTON},\"label\":{},\"focusKey\":{},\"onPress\":true{extra}", js(label), js(focus));
        let id = self.node(parent, "Pressable", &props);
        self.text(id, label, 0);
        if let Some(a) = a {
            self.actions.insert(id, a);
        }
    }
}

/// The page for `facts`: `asking` Quit's question in its stead, `turned_off` the note after Turn mods off.
#[must_use]
pub fn build(facts: &Facts, asking: bool, turned_off: bool) -> Built {
    build_in(&api::services::i18n::menu_lang(), facts, asking, turned_off)
}

/// [`build`] in language `lang` (its texts the engine's, `game/strings`).
#[must_use]
pub fn build_in(lang: &str, facts: &Facts, asking: bool, turned_off: bool) -> Built {
    let tr = |en: &str| crate::engine_text::text_in(lang, en);
    let mut t = Tree { ops: vec!["[\"reset\"]".to_owned()], ..Tree::default() };
    t.ops.extend(STYLES.iter().map(|(id, def)| format!("[\"style\",{id},{def}]")));
    let root = t.node(0, "Scroll", "");
    let page = t.node(root, "Box", &format!("\"style\":{PAGE}"));
    if asking {
        let sec = t.section(page, &tr("Quit"));
        t.text(sec, &tr("Quit the game? Progress since your last save is lost."), 0);
        let line = t.node(sec, "Box", &format!("\"style\":{FIELD}"));
        t.button(line, "@yes", &tr("Quit"), "", Some(Action::Quit));
        t.button(line, "@no", &tr("Cancel"), ",\"autoFocus\":true", Some(Action::No));
    } else {
        let sec = t.section(page, &tr("Longshot's menu could not start"));
        t.text(
            sec,
            &tr("The menu's system mod (system/menu) did not start, so this is the fallback. The log says why."),
            MUTED,
        );
        t.button(sec, "@close", &tr("Resume"), ",\"autoFocus\":true", None);
        if let Some((texts, values, now)) = &facts.resolution {
            let options = texts.iter().map(|o| js(o)).collect::<Vec<_>>().join(",");
            let index = values.iter().position(|v| v == now).unwrap_or(0);
            let label = tr("Output resolution");
            let field = t.node(sec, "Box", &format!("\"style\":{FIELD}"));
            t.text(field, &label, FIELD_LABEL);
            let id = t.node(
                field,
                "Choice",
                &format!(
                    "\"label\":{},\"focusKey\":{},\"options\":[{options}],\"value\":{index},\"onChange\":true",
                    js(&label),
                    js(RESOLUTION)
                ),
            );
            t.actions.insert(id, Action::Resolution(values.clone()));
        }
        if !facts.mods_on.is_empty() {
            let help = format!(
                ",\"help\":{}",
                js(&tr("Switches off %s: from the next start.").replacen("%s", &facts.mods_on.join(", "), 1))
            );
            t.button(sec, "@mods-off", &tr("Turn mods off"), &help, Some(Action::ModsOff));
        }
        if turned_off {
            t.text(sec, &tr("Your mods are off from the next start."), MUTED);
            t.button(sec, "@restart", &tr("Restart now"), "", Some(Action::Restart));
        }
        t.button(sec, "@quit", &tr("Quit"), "", Some(Action::AskQuit));
    }
    t.ops.push(format!("[\"mount\",{root},\"settings\",null]"));
    Built { ops: format!("[{}]", t.ops.join(",")), actions: t.actions }
}

/// The facts now: the renderer's resolution row and the loader's mods.
fn facts() -> Facts {
    let (_, decls) = rs::list();
    let resolution = decls.iter().find(|d| d.key == RESOLUTION).and_then(|d| {
        let step = d.step.max(1);
        let values: Vec<i32> =
            std::iter::successors(Some(d.lo), |v| v.checked_add(step).filter(|n| *n <= d.hi)).take(CHOICES).collect();
        let texts = values
            .iter()
            .enumerate()
            .map(|(i, &v)| d.choices.get(i).cloned().unwrap_or_else(|| rs::text(&d.key, v)))
            .collect();
        rs::state(&d.key).map(|s| (texts, values, s.value))
    });
    let snap = crate::mods_host::latest(true);
    let mods_on = snap.rows.iter().filter(|r| r.enabled && !r.system && !r.required).map(|r| r.id.clone()).collect();
    Facts { resolution, mods_on }
}

/// Whether the fallback shows: one of the menu's system mods does not run (`runs` says which do).
#[must_use]
pub fn wanted(runs: &dyn Fn(&str) -> bool) -> bool {
    MENU_MODS.iter().any(|m| !runs(m))
}

/// The fallback's state between frames.
#[derive(Default)]
struct Fallback {
    built: Built,
    asking: bool,
    turned_off: bool,
    shown: bool,
}

static STATE: Mutex<Option<Fallback>> = Mutex::new(None);

impl Fallback {
    fn apply(&mut self, node: u32, kind: Kind, number: Option<f64>) {
        let Some(a) = self.built.actions.get(&node).cloned() else { return };
        match (a, kind) {
            (Action::AskQuit, Kind::Press) => self.asking = true,
            (Action::No, Kind::Press) => self.asking = false,
            (Action::Quit, Kind::Press) => {
                self.asking = false;
                rs::press("quit");
            }
            (Action::ModsOff, Kind::Press) => {
                for id in facts().mods_on {
                    crate::mods_host::queue(Edit::Switch { id, on: false });
                }
                self.turned_off = true;
            }
            (Action::Restart, Kind::Press) => {
                rs::press("restart");
            }
            (Action::Resolution(values), Kind::Change) => {
                let i = number.filter(|v| v.is_finite() && *v >= 0.0 && v.fract() == 0.0 && *v < 1e6);
                #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
                if let Some(&v) = i.and_then(|i| values.get(i as usize)) {
                    rs::set(RESOLUTION, v);
                }
            }
            _ => {}
        }
    }
}

/// The fallback's frame (the acquire phase, after the services'): its events, then its page mounted while it is
/// [`wanted`] and the menu is open, taken down once it is not.
pub fn frame(main: &MainThread, services: &Services) {
    let id = ModId::new(ID);
    let mut guard = STATE.lock().unwrap_or_else(PoisonError::into_inner);
    let st = guard.get_or_insert_with(Fallback::default);
    for e in services.engine_ui_take_events(&id) {
        let n = match e.payload {
            Payload::Number(n) => Some(n),
            _ => None,
        };
        st.apply(e.node, e.kind, n);
    }
    let want = wanted(&|m| services.runs(&ModId::new(m)));
    if !want {
        if st.shown {
            let _ = services.engine_ui_commit(main, &id, "[[\"reset\"]]");
            *st = Fallback::default();
        }
        return;
    }
    if host_sys::options::renderer(MENU_OPEN, 0) == 0 && st.shown {
        return;
    }
    let b = build(&facts(), st.asking, st.turned_off);
    if b.ops != st.built.ops {
        st.built = b;
        st.shown = true;
        if let Err(why) = services.engine_ui_commit(main, &id, &st.built.ops) {
            host_sys::log::warn(&format!("menu: the fallback could not be drawn: {why}"));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn kinds(b: &Built) -> Vec<Action> {
        b.actions.values().cloned().collect()
    }

    #[test]
    fn the_page_has_resume_the_resolution_mods_off_and_quit() {
        let f = Facts {
            resolution: Some((vec!["Native".into(), "1080p".into()], vec![0, 1], 1)),
            mods_on: vec!["local/a".into()],
        };
        let b = build(&f, false, false);
        assert!(b.ops.contains("\"focusKey\":\"@close\""), "Resume closes the menu: {}", b.ops);
        assert!(b.ops.contains("\"options\":[\"Native\",\"1080p\"],\"value\":1"), "{}", b.ops);
        assert_eq!(kinds(&b), [Action::Resolution(vec![0, 1]), Action::ModsOff, Action::AskQuit]);
        let none = build(&Facts::default(), false, true);
        assert_eq!(
            kinds(&none),
            [Action::Restart, Action::AskQuit],
            "no mods on, no resolution row: after Turn mods off"
        );
    }

    #[test]
    fn it_shows_when_a_menu_mod_is_broken_and_only_then() {
        assert!(!wanted(&|_| true), "both run: the TS menu");
        assert!(wanted(&|m| m != "system/menu"), "the settings mod did not start");
        assert!(wanted(&|m| m != "system/mods-tab"), "the Mods tab mod did not start");
        assert!(wanted(&|_| false), "no script engine");
    }

    /// The UI thread as a test sees it: the messages sent, the events to post.
    #[derive(Default)]
    struct Sink {
        sent: Mutex<Vec<game_ui::core::Msg>>,
        post: Mutex<Vec<game_ui::events::Event>>,
    }

    impl api::services::ui::UiSink for Sink {
        fn send(&self, m: game_ui::core::Msg) {
            self.sent.lock().unwrap_or_else(PoisonError::into_inner).push(m);
        }
        fn take_events(&self) -> (Vec<game_ui::events::Event>, u64) {
            (std::mem::take(&mut *self.post.lock().unwrap_or_else(PoisonError::into_inner)), 0)
        }
    }

    /// The last batch sent for the fallback's tree: its serial and whether it mounts a settings page.
    fn last_batch(sink: &Sink) -> Option<(u32, bool)> {
        use game_ui::ops::{Change, Surface};
        sink.sent.lock().unwrap_or_else(PoisonError::into_inner).iter().rev().find_map(|m| match m {
            game_ui::core::Msg::Batch { mod_serial, id, changes, .. } if &**id == ID => {
                Some((*mod_serial, changes.iter().any(|c| matches!(c, Change::Mount(_, Surface::Settings)))))
            }
            _ => None,
        })
    }

    /// No script engine: the fallback's frame needs none.
    struct NoScripts;

    impl api::script::ScriptHost for NoScripts {
        fn start(
            &mut self,
            _: &MainThread,
            _: &mut Services,
            _: &api::script::ScriptMod,
        ) -> Result<(), api::script::StartError> {
            Ok(())
        }
        fn frame_begin(&mut self, _: &MainThread, _: u64) {}
        fn fire(&mut self, _: &MainThread, _: &mut Services, _: u16, _: &api::value::Value, _: Option<&ModId>) {}
        fn settle(&mut self, _: &MainThread, _: &mut Services) {}
        fn frame_end(&mut self, _: &MainThread) {}
        fn stop(&mut self, _: &MainThread, _: &ModId, _: &str) {}
        fn reap(&mut self, _: &MainThread) -> Vec<(ModId, String)> {
            Vec::new()
        }
    }

    #[test]
    fn the_real_services_show_it_on_ui_while_the_menu_mod_does_not_run_and_hear_its_presses() {
        let main = MainThread::for_tests();
        let mut s = Services::for_tests(std::sync::Arc::new(api::disk::MemDisk::new()));
        let sink = std::sync::Arc::new(Sink::default());
        s.set_hosts(api::services::host::Hosts {
            ui: Some(std::sync::Arc::clone(&sink) as std::sync::Arc<dyn api::services::ui::UiSink>),
            ..Default::default()
        });
        *STATE.lock().unwrap_or_else(PoisonError::into_inner) = None;
        // (the Insert menu open, as when the player presses: closed, a page once shown is not built again)
        host_sys::fake::set_renderer_option(MENU_OPEN, 1);
        // (no script engine here: system/menu and system/mods-tab never started, as when theirs failed)
        frame(&main, &s);
        let (serial, mounted) = last_batch(&sink).expect("its batch sent to the UI thread");
        assert!(mounted, "its settings page, which the menu hosts in system/menu's place");
        let built = STATE.lock().unwrap_or_else(PoisonError::into_inner).as_ref().map(|f| f.built.clone()).unwrap();
        let quit = built.actions.iter().find(|(_, a)| **a == Action::AskQuit).map(|(n, _)| *n).expect("Quit");
        // (the player presses Quit: the event reaches the fallback at the next frame, and it asks)
        sink.post.lock().unwrap_or_else(PoisonError::into_inner).push(game_ui::events::Event {
            mod_serial: serial,
            node: quit,
            kind: Kind::Press,
            payload: Payload::None,
        });
        s.ui_frame_begin(&main, &mut NoScripts);
        frame(&main, &s);
        let st = STATE.lock().unwrap_or_else(PoisonError::into_inner);
        assert!(st.as_ref().is_some_and(|f| f.asking && f.built.ops.contains("\"@yes\"")), "Quit asks first");
    }

    #[test]
    fn its_batches_are_ones_ui_keeps() {
        let f = Facts {
            resolution: Some((vec!["Native".into(), "1080p".into()], vec![0, 1], 1)),
            mods_on: vec!["local/a".into()],
        };
        let grants = game_ui::shadow::Grants { hud: false, window: false, settings: true, world: false };
        for b in [build(&f, false, true), build(&f, true, false)] {
            let batch: serde_json::Value = serde_json::from_str(&b.ops).expect("JSON");
            game_ui::shadow::Shadow::default().commit(&batch, grants, &|_| Ok(())).expect("kept whole");
        }
    }

    #[test]
    fn its_tree_is_the_engines_never_a_mods() {
        assert!(api::services::ui::is_engine(&ModId::new(ID)));
        assert!(!api::manifest::id_valid(ID), "no mod can have its id");
    }

    #[test]
    fn quit_asks_first() {
        let b = build(&Facts::default(), true, false);
        assert!(b.ops.contains("\"@yes\"") && b.ops.contains("\"@no\""), "{}", b.ops);
        assert_eq!(kinds(&b), [Action::Quit, Action::No]);
    }

    #[test]
    fn the_fallback_speaks_the_menus_language() {
        let b = build_in("fr", &Facts::default(), false, false);
        assert!(b.ops.contains("Reprendre") && b.ops.contains("Quitter"), "{}", b.ops);
        assert!(!b.ops.contains("\"Resume\""), "{}", b.ops);
    }
}
