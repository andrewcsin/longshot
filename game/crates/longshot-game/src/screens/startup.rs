//! The start-up screen (shown while the renderer prepares its shaders and pipelines, before any mod runs): the logo,
//! the wordmark, the build's name, what the start does with a bar, and its end's fade to black. The renderer says what
//! it shows (`MkwVkRenderer.startup_view`, `host_sys::settings_link::startup_view`), in the menu's language already;
//! this builds its tree on UI, in the menu's theme, and the renderer paints it as it paints every other UI frame.
//!
//! Built again whole (a reset and its few nodes) when what it shows changes: its texts, the bar by a step of 0.2 %,
//! the fade by a step of 1/255. Nothing at all once it ends.

use std::sync::Arc;

use api::json::string as js;
use game_ui::core::Msg;
use game_ui::ops::{Change, Surface};
use game_ui::shadow::{Grants, Shadow};
use host_sys::settings_link::{LsStartupView, c_text};

/// The engine tree's id.
pub const ID: &str = "engine:startup";
/// Its UI serial: the mods' have `SERIAL_BIT` and count up from 1; this is far past any of theirs.
pub const SERIAL: u32 = api::services::ui::SERIAL_BIT | 0x7fff_ff00;
/// The logo's image id (an image's id is never used again in a run: the mods' count up from 1).
const LOGO_ID: u32 = 0x7fff_ff00; // (below MKW_UI_PAGE_BIT: an id with it names a glyph page)
/// The logo's `src`.
const LOGO_SRC: &str = "longshot.png";
/// The logo's PNG (`assets/longshot.png`).
pub(crate) const LOGO_PNG: &[u8] = include_bytes!("../../../../../assets/longshot.png");

/// What a build of the screen shows, as compared between presents.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Shown {
    /// The renderer's texts: version, run name, step, title, percentage, left, right, hint.
    pub texts: [String; 8],
    /// The bar in steps of 1/500 (negative: none).
    pub bar: i32,
    /// The fade in steps of 1/255.
    pub fade: u8,
}

impl Shown {
    /// What `v` shows.
    #[must_use]
    pub fn of(v: &LsStartupView) -> Self {
        let texts = [
            c_text(&v.version),
            c_text(&v.run_name),
            c_text(&v.step),
            c_text(&v.title),
            c_text(&v.pct),
            c_text(&v.left),
            c_text(&v.right),
            c_text(&v.hint),
        ];
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss, reason = "both clamped first")]
        let (bar, fade) = (
            if v.fraction < 0.0 || !v.fraction.is_finite() { -1 } else { (v.fraction.min(1.0) * 500.0).round() as i32 },
            (v.fade.clamp(0.0, 1.0) * 255.0).round() as u8,
        );
        Self { texts, bar, fade }
    }
}

// (the styles, by their ids; sizes are virtual px of a 1080-line screen: the old screen's points of a 720-line one
// times 1.5, what is under the logo at 0.86 of its scale)
const ROOT: u32 = 1;
const GLOW: u32 = 2;
const LOGO: u32 = 3;
const WORDMARK: u32 = 4;
const VERSION: u32 = 5;
const RUN_NAME: u32 = 6;
const STEP: u32 = 7;
const TITLE: u32 = 8;
const BAR: u32 = 9;
const FILL: u32 = 10;
const PCT: u32 = 11;
const UNDER: u32 = 12;
const UNDER_TEXT: u32 = 13;
const HINT: u32 = 14;
const FADE: u32 = 15;
const PROGRESS: u32 = 16;
const LOGO_BOX: u32 = 17;

const STYLES: [(u32, &str); 15] = [
    (
        ROOT,
        r##"{"size":{"width":"100%","height":"100%"},"flexDirection":"column","alignItems":"center","justifyContent":"center","background":"#08090cff"}"##,
    ),
    (
        GLOW,
        r##"{"position":"absolute","inset":{"left":84,"top":189},"size":{"width":1,"height":1},"borderRadius":1,"boxShadow":{"blur":512,"spread":260,"color":"#1e263c99"}}"##,
    ),
    (LOGO_BOX, r#"{"size":{"width":168,"height":168}}"#),
    (LOGO, r#"{"size":{"width":168,"height":168}}"#),
    (WORDMARK, r##"{"margin":{"top":24},"fontSize":54,"fontWeight":"bold","letterSpacing":8,"color":"#ecf0f8ff"}"##),
    (VERSION, r#"{"margin":{"top":6},"fontSize":19,"color":"$muted"}"#),
    (RUN_NAME, r#"{"margin":{"top":2},"fontSize":17,"color":"$muted","opacity":0.8}"#),
    (PROGRESS, r#"{"flexDirection":"column","alignItems":"center","margin":{"top":40}}"#),
    (STEP, r#"{"fontSize":19,"color":"$accent"}"#),
    (TITLE, r#"{"margin":{"top":4},"fontSize":31,"fontWeight":"bold","color":"$ink"}"#),
    (
        BAR,
        r#"{"margin":{"top":22},"size":{"width":697,"height":34},"padding":5,"borderRadius":"$radius","background":"$surfaceSunken","border":1,"borderColor":"$border","justifyContent":"start","alignItems":"stretch"}"#,
    ),
    (
        PCT,
        r#"{"position":"absolute","inset":{"left":0,"right":0,"top":0,"bottom":0},"textAlign":"center","fontSize":19,"fontWeight":"bold","color":"$inkBright","lineHeight":1.6}"#,
    ),
    (UNDER, r#"{"margin":{"top":14},"size":{"width":697},"flexDirection":"row","justifyContent":"spaceBetween"}"#),
    (UNDER_TEXT, r#"{"fontSize":21,"color":"$ink","opacity":0.85}"#),
    (HINT, r#"{"margin":{"top":18},"fontSize":20,"color":"$muted","textAlign":"center","maxSize":{"width":900}}"#),
];

/// The screen's batch (UI's ops) for `s`, its root's id with it.
#[must_use]
pub fn build(s: &Shown) -> (String, u32) {
    let mut ops: Vec<String> = vec!["[\"reset\"]".to_owned()];
    ops.extend(STYLES.iter().map(|(id, def)| format!("[\"style\",{id},{def}]")));
    // (the bar's fill and the fade change with the view: their own styles)
    let fill = if s.bar < 0 { 0.0 } else { f64::from(s.bar) / 5.0 };
    ops.push(format!(
        "[\"style\",{FILL},{{\"size\":{{\"width\":\"{fill:.1}%\",\"height\":\"100%\"}},\"borderRadius\":\"$radius\",\"background\":\"$accent\"}}]"
    ));
    let mut next = 0u32;
    let mut node = |ops: &mut Vec<String>, parent: u32, ty: &str, style: u32, extra: &str| {
        next += 1;
        let id = next;
        ops.push(format!("[\"create\",{id},\"{ty}\",{{\"style\":{style}{extra}}}]"));
        if parent != 0 {
            ops.push(format!("[\"insert\",{parent},{id},0]"));
        }
        id
    };
    let text = |ops: &mut Vec<String>, id: u32, t: &str| ops.push(format!("[\"text\",{id},{}]", js(t)));
    let [version, run_name, step, title, pct, left, right, hint] = &s.texts;
    let root = node(&mut ops, 0, "Box", ROOT, "");
    let logo_box = node(&mut ops, root, "Box", LOGO_BOX, "");
    node(&mut ops, logo_box, "Box", GLOW, "");
    node(&mut ops, logo_box, "Image", LOGO, &format!(",\"src\":{},\"fit\":\"contain\"", js(LOGO_SRC)));
    let t = node(&mut ops, root, "Text", WORDMARK, "");
    text(&mut ops, t, "LONGSHOT");
    let t = node(&mut ops, root, "Text", VERSION, "");
    text(&mut ops, t, version);
    if !run_name.is_empty() {
        let t = node(&mut ops, root, "Text", RUN_NAME, "");
        text(&mut ops, t, run_name);
    }
    if !title.is_empty() {
        let p = node(&mut ops, root, "Box", PROGRESS, "");
        if !step.is_empty() {
            let t = node(&mut ops, p, "Text", STEP, "");
            text(&mut ops, t, step);
        }
        let t = node(&mut ops, p, "Text", TITLE, "");
        text(&mut ops, t, title);
        if s.bar >= 0 {
            let bar = node(&mut ops, p, "Box", BAR, "");
            node(&mut ops, bar, "Box", FILL, "");
            let t = node(&mut ops, bar, "Text", PCT, "");
            text(&mut ops, t, pct);
        }
        let under = node(&mut ops, p, "Box", UNDER, "");
        let t = node(&mut ops, under, "Text", UNDER_TEXT, "");
        text(&mut ops, t, left);
        if !right.is_empty() {
            let t = node(&mut ops, under, "Text", UNDER_TEXT, "");
            text(&mut ops, t, right);
        }
        if !hint.is_empty() {
            let t = node(&mut ops, p, "Text", HINT, "");
            text(&mut ops, t, hint);
        }
    }
    if s.fade > 0 {
        ops.push(format!(
            "[\"style\",{FADE},{{\"position\":\"absolute\",\"inset\":{{\"left\":0,\"right\":0,\"top\":0,\"bottom\":0}},\"background\":\"#000000{:02x}\"}}]",
            s.fade
        ));
        node(&mut ops, root, "Box", FADE, "");
    }
    (format!("[{}]", ops.join(",")), root)
}

/// The screen's state between presents (the presenting thread's).
#[derive(Default)]
pub struct Startup {
    shadow: Shadow,
    shown: Option<Shown>,
    logo_sent: bool,
}

impl Startup {
    /// One present: the renderer's view `v` (`None`: no renderer, or the screen is not up) made the UI's, its
    /// messages handed to `send`.
    pub fn tick(&mut self, v: Option<&LsStartupView>, send: &mut dyn FnMut(Msg)) {
        let now = v.filter(|v| v.on == 1).map(Shown::of);
        if now == self.shown {
            return;
        }
        let Some(s) = now else {
            // (the end: the tree and its image gone)
            self.shown = None;
            self.shadow = Shadow::default();
            self.logo_sent = false;
            send(Msg::Gone(SERIAL));
            return;
        };
        let (ops, root) = build(&s);
        let Ok(batch) = serde_json::from_str::<serde_json::Value>(&ops) else { return };
        let grants = Grants::default();
        let mut changes = match self.shadow.commit(&batch, grants, &|_| Ok(())) {
            Ok(c) => c,
            Err(e) => {
                host_sys::log::warn(&format!("mods: UI: the start-up screen's tree was refused: {e}"));
                self.shown = Some(s);
                return;
            }
        };
        changes.push(Change::Mount(root, Surface::Screen));
        send(Msg::Batch { mod_serial: SERIAL, id: Arc::from(ID), name: Arc::from("Longshot"), changes });
        if !self.logo_sent {
            self.logo_sent = true;
            match content::assets::png::decode_rgba(LOGO_PNG, 1024) {
                Ok(img) => send(Msg::Image {
                    mod_serial: SERIAL,
                    src: Arc::from(LOGO_SRC),
                    id: LOGO_ID,
                    width: img.width,
                    height: img.height,
                    rgba: Arc::from(img.rgba),
                }),
                Err(e) => host_sys::log::warn(&format!("mods: UI: the start-up screen's logo: {e}")),
            }
        }
        self.shown = Some(s);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn view(title: &str, fraction: f32) -> LsStartupView {
        let mut v = LsStartupView { on: 1, fraction, ..LsStartupView::default() };
        let put = |to: &mut [u8], t: &str| to[..t.len()].copy_from_slice(t.as_bytes());
        put(&mut v.version, "v3.0.0");
        put(&mut v.title, title);
        put(&mut v.pct, "32%");
        put(&mut v.left, "12 / 38 shaders");
        v
    }

    #[test]
    fn the_screen_is_mounted_whole_and_built_again_only_on_a_change() {
        let mut st = Startup::default();
        let mut sent = Vec::new();
        st.tick(Some(&view("Preparing shaders", 0.32)), &mut |m| sent.push(m));
        assert_eq!(sent.len(), 2, "its tree, then its logo");
        let Msg::Batch { changes, .. } = &sent[0] else { panic!("a batch first") };
        assert!(changes.iter().any(|c| matches!(c, Change::Mount(_, Surface::Screen))));
        sent.clear();
        st.tick(Some(&view("Preparing shaders", 0.3201)), &mut |m| sent.push(m));
        assert!(sent.is_empty(), "the bar moved by less than a step");
        st.tick(Some(&view("Preparing shaders", 0.5)), &mut |m| sent.push(m));
        assert_eq!(sent.len(), 1, "the tree again, not the logo");
        sent.clear();
        st.tick(None, &mut |m| sent.push(m));
        assert!(matches!(sent[..], [Msg::Gone(SERIAL)]));
    }

    #[test]
    fn every_build_is_a_batch_ui_takes() {
        for (title, f) in [("", -1.0), ("Preparing shaders", 0.0), ("Preparing shaders", 1.0)] {
            let mut s = Shown::of(&view(title, f));
            s.fade = 128;
            s.texts[1] = "a run's \"name\"".into();
            let (ops, _) = build(&s);
            let v: serde_json::Value = serde_json::from_str(&ops).unwrap();
            let g = Grants::default();
            Shadow::default().commit(&v, g, &|_| Ok(())).unwrap();
        }
    }
}
