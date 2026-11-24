//! When Skip title screen presses A: the state machine, with nothing of the game in it (the mod gives it the clock,
//! the waits the game tells, and what it needs to know through [`Env`]).
//!
//! The presses are added to whatever the player and a test's script do, and they stop as soon as the player is
//! running, or after 120 s of the skip's own time. When they come:
//!
//! - **The hook path** (the supported build): the game says when it waits. Its title sequence waits for a button of
//!   the title screen (`Title_00`), whose first button is the way on to the saves when there is one; then the file
//!   list waits (`SystemLoadList_00`, open on the newest save), and then its check (`SystemSaveLoad_00`), whose Yes
//!   ends in the game's own load of that save. The sites `menu.buttonWait` and `menu.buttonWaitNoDecideAnim` tell each
//!   wait's screen as it begins. On those three screens alone A is pressed, 300 ms after the wait begins, again every
//!   600 ms for the first 4 and every 2 s after, until the next wait begins; a wait on any other screen gets nothing,
//!   and a screen waiting a 4th time (a press that leads back) ends the presses. Once the check has had its A and a
//!   load begins after it (the loading flag seen down since the press, then up once the A is released), no more: the
//!   press was taken, and more would land on the load and the spawn.
//! - **The timed path**: on another build, whose table does not have the sites, A from 20 s after the game's first
//!   controller read, every 2 s, blind to what the game shows. On the supported build, when no wait on those three
//!   screens was told by 45 s, the same every 2 s from then (the fallback), until one is told: then the hook path again.
//!
//! **Each screen gets exactly its own press** (game/DESIGN.md, "Fixed on the way" 2). A press is held about 250 ms; a
//! wait that begins within [`TAKEN_MS`] of one of the skip's presses may have taken it, so that press is counted as
//! the new screen's (and logged so), and the screen is pressed again only as a repeat of it. The C pressed the new
//! screen once more on top: the fallback's A, landing as the file list opened, moved the list on before its own timed
//! press, so the presses and the log no longer matched.
//!
//! **The skip's clock stops while the Insert menu holds it** ("Fixed on the way" 1): the 120 s give-up, the 45 s
//! grace and the timed path's first 20 s count only the time the menu is closed. The C counted the wall clock from the
//! first read, so a menu left open on the title for more than 120 s made the skip give up as soon as it closed.

use crate::slot::{SWITCH, Start};

/// The screens whose button waits get A on the hook path, in the order the game shows them.
pub const PRESS_ON: [&str; 3] = ["Title_00", "SystemLoadList_00", "SystemSaveLoad_00"];

/// The timed path: the wait before the first press (the intro and title take about 23 s on the supported build).
pub const FIRST_MS: i64 = 20_000;
/// The timed path's gap between presses, and the hook path's after the first 4 of a wait.
pub const EVERY_MS: i64 = 2_000;
/// When the skip gives up, in its own time (the menu's time not counted).
pub const GIVE_UP_MS: i64 = 120_000;
/// The hook path: a wait's first press this long after it began (its screen's opening).
pub const SETTLE_MS: i64 = 300;
/// The hook path: a wait's next presses this often, for the first [`PRESSES_PER_WAIT`].
pub const AGAIN_MS: i64 = 600;
/// Presses of one wait at [`AGAIN_MS`] before they slow to [`EVERY_MS`].
pub const PRESSES_PER_WAIT: u32 = 4;
/// No wait on the three screens told by this long (the skip's own time): the fallback.
pub const HOOK_GRACE_MS: i64 = 45_000;
/// A screen that waits more than this many times ends the presses.
pub const BEGINS_MOST: u32 = 3;
/// A press's A (`"0:A/200"`) is released by this long after its tap.
pub const RELEASED_MS: i64 = 250;
/// A wait that begins within this long after one of the skip's presses may have taken it: the press is that wait's.
pub const TAKEN_MS: i64 = RELEASED_MS + SETTLE_MS;

/// The press, as the input movie's text writes it: pad 0's A held 200 ms.
pub const PRESS: &str = "0:A/200";
/// A move down the file list (a later slot).
pub const PRESS_DOWN: &str = "0:DOWN/200";
/// A move up the file list (an earlier slot).
pub const PRESS_UP: &str = "0:UP/200";
/// With a slot chosen, the title's A again only after this long with the title still the latest wait: a repeat that
/// landed as the file list opened would be the list's A, on the newest save.
pub const SLOT_TITLE_AGAIN_MS: i64 = 8_000;

/// What the machine asks of the game and the host.
pub trait Env {
    /// Whether the Skip title screen setting is on.
    fn setting_on(&mut self) -> bool;
    /// The run's start: the launcher's slot (`HOS_START_SLOT`), else the newest save ([`Start::Newest`]).
    fn start(&mut self) -> Start;
    /// Whether the Insert menu is open (its presses are its own: the skip holds still meanwhile).
    fn menu_open(&mut self) -> bool;
    /// Whether the player is running (the game is loaded).
    fn player_seen(&mut self) -> bool;
    /// Whether the game is loading a map.
    fn loading(&mut self) -> bool;
    /// The most recent save's path, `None` when the game has none yet.
    fn newest_save(&mut self) -> Option<String>;
    /// Whether this build has `menu.buttonWait`'s sites.
    fn has_wait_sites(&mut self) -> bool;
    /// The frame the log's lines name.
    fn frame(&mut self) -> i64;
    /// Presses A.
    fn tap(&mut self, presses: &str);
    /// A line of the log.
    fn log(&mut self, line: &str);
}

/// A wait the game told: its screen (its index in [`PRESS_ON`], `None` another) and when it began (the host's clock,
/// in ms).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Wait {
    /// Its screen, by its index in [`PRESS_ON`].
    pub screen: Option<usize>,
    /// When it began, in ms of the host's clock.
    pub begun_ms: i64,
}

/// The skip's state, kept by the input thread (each controller read).
#[derive(Debug, Default)]
pub struct Machine {
    started: bool,
    active: bool,
    finished: bool,
    hooked: bool,
    blind: bool,
    pressable: bool,
    checked: bool,
    down_since: bool,
    released_ms: i64,
    done_pressing: bool,
    /// The skip's own clock: ms counted while the menu was closed.
    own_ms: i64,
    /// The host's clock at the last input, to count the skip's own time.
    last_now: Option<i64>,
    /// The next press is due when the skip's own clock reaches this.
    next_own: i64,
    /// The latest wait taken.
    wait: Option<Wait>,
    wait_presses: u32,
    begins: [u32; 3],
    /// The skip's last press: the host's clock when tapped.
    last_press_ms: Option<i64>,
    save: Option<String>,
    first_ms: i64,
    /// The launcher chose the start (`HOS_START_SLOT`): followed with the row off, and no blind presses.
    explicit: bool,
    /// The chosen slot cannot be followed: the file list is left for the player.
    list_only: bool,
    /// The file list's cursor moves still to make before its A (down when positive).
    moves_left: i32,
}

impl Machine {
    /// A machine that has not started.
    #[must_use]
    pub fn new() -> Self {
        Self::default()
    }

    /// Whether the skip is over: the sites read nothing more.
    #[must_use]
    pub fn finished(&self) -> bool {
        self.finished
    }

    fn finish(&mut self) {
        self.active = false;
        self.finished = true;
    }

    /// One controller read, at `now` (the host's clock, ms), with the waits the game told since the last read
    /// (oldest first: the latest is the one that counts).
    pub fn input(&mut self, now: i64, told: &[Wait], env: &mut dyn Env) {
        // (the skip's own clock: the time since the last read, unless the menu holds it)
        let held = self.started && env.menu_open();
        if let Some(last) = self.last_now
            && !held
        {
            self.own_ms += (now - last).max(0);
        }
        self.last_now = Some(now);
        if !self.started {
            self.started = true;
            self.first_ms = now;
            self.next_own = FIRST_MS;
            let start = env.start();
            self.explicit = start.explicit();
            if !self.explicit && !env.setting_on() {
                self.finish();
                return;
            }
            let Some(save) = env.newest_save() else {
                env.log("skip title: no saved game yet: the title screen stays");
                self.finish();
                return;
            };
            self.active = true;
            self.hooked = env.has_wait_sites();
            let frame = env.frame();
            if self.explicit && !self.hooked {
                env.log(&format!(
                    "skip title: {SWITCH} is set, but this build has no menu.buttonWait sites, so no slot can be \
                     chosen: the title screen stays"
                ));
                self.finish();
                return;
            }
            match start {
                Start::Slot { slot, moves } => {
                    self.moves_left = moves;
                    env.log(&format!(
                        "skip title: {SWITCH}={slot}: the launcher's slot_{slot:02}, {} on the file list from the \
                         newest save ({save}): pressing A on the title, moving on its list and A on its check, as the \
                         game waits on each, from frame {frame}",
                        match moves {
                            0 => "no move".to_owned(),
                            m if m > 0 => format!("{m} down"),
                            m => format!("{} up", -m),
                        }
                    ));
                }
                Start::List { asked, why } => {
                    self.list_only = true;
                    env.log(&format!(
                        "skip title: {SWITCH}={asked}: {why}: pressing A on the title only; its file list is left for \
                         you to choose, from frame {frame}"
                    ));
                }
                Start::Newest => {}
            }
            if !self.explicit && self.hooked {
                env.log(&format!(
                    "skip title: {save} is the most recent save: pressing A on the title, its file list and its check as \
                     the game waits on each (menu.buttonWait), from frame {frame}"
                ));
            } else if !self.explicit {
                env.log(&format!(
                    "skip title: {save} is the most recent save: this build has no menu.buttonWait sites: pressing A from \
                     {} s, every {} s",
                    FIRST_MS / 1000,
                    EVERY_MS / 1000
                ));
            }
            self.save = Some(save);
        }
        if !self.active {
            return;
        }
        if !self.explicit && !env.setting_on() {
            env.log("skip title: the row was turned off while waiting");
            self.finish();
            return;
        }
        if held {
            return; // (the Insert menu is open: its presses are its own, and the skip's clock stands still)
        }
        if env.player_seen() {
            let frame = env.frame();
            env.log(&format!(
                "skip title: loaded, the player is running at frame {frame}, {:.1} s after the first controller read",
                (now - self.first_ms) as f64 / 1000.0
            ));
            self.finish();
            return;
        }
        if self.own_ms >= GIVE_UP_MS {
            env.log(&format!("skip title: gave up after {} s", GIVE_UP_MS / 1000));
            self.finish();
            return;
        }
        if self.hooked {
            self.hook_input(now, told, env);
            return;
        }
        if self.own_ms < self.next_own {
            return;
        }
        self.press(now, env);
        self.next_own = self.own_ms + EVERY_MS;
    }

    fn press(&mut self, now: i64, env: &mut dyn Env) {
        env.tap(PRESS);
        self.last_press_ms = Some(now);
    }

    /// A wait the game told begins: the last press counted as its own when it may have taken it.
    fn take_wait(&mut self, w: Wait, env: &mut dyn Env) -> bool {
        self.wait = Some(w);
        self.wait_presses = 0;
        // (a new wait's first press is SETTLE_MS after it began, whatever came before)
        self.next_own = i64::MIN;
        let Some(screen) = w.screen else { return true };
        self.begins[screen] += 1;
        if self.begins[screen] > BEGINS_MOST {
            env.log(&format!(
                "skip title: the game waits on {} for the {}th time: no more presses",
                PRESS_ON[screen], self.begins[screen]
            ));
            self.finish();
            return false;
        }
        self.pressable = true;
        let frame = env.frame();
        if self.list_only && screen == 1 {
            env.log(&format!(
                "skip title: the file list is open at frame {frame}: it is yours to choose a save on (no press)"
            ));
            self.finish();
            return false;
        }
        if self.blind {
            self.blind = false;
            env.log(&format!(
                "skip title: the game waits on {} at frame {frame}: pressing as it waits again",
                PRESS_ON[screen]
            ));
        }
        // (one of the skip's presses tapped just before this wait began may be the one this screen took: it is this
        // screen's own press, and the screen is pressed again only as its repeat)
        if let Some(p) = self.last_press_ms
            && w.begun_ms >= p
            && w.begun_ms - p <= TAKEN_MS
        {
            if self.explicit && screen == 1 && self.moves_left != 0 {
                // (an A the list took as it opened chose the newest save, not the launcher's: its check is left for
                // the player, who can go back)
                env.log(&format!(
                    "skip title: the file list opened at frame {frame} as an A was pressed: it may have taken the \
                     newest save, not the chosen slot: no more presses"
                ));
                self.finish();
                return false;
            }
            self.wait_presses = 1;
            self.next_own = self.own_ms + AGAIN_MS;
            env.log(&format!(
                "skip title: A on {} at frame {frame} (the press made as it opened: counted as its own)",
                PRESS_ON[screen]
            ));
            self.note_check(screen, p, env);
        }
        true
    }

    /// After the check's press: the loading flag as it was then, and when the A is released.
    fn note_check(&mut self, screen: usize, pressed_at: i64, env: &mut dyn Env) {
        if screen == PRESS_ON.len() - 1 {
            self.checked = true;
            self.down_since = !env.loading();
            self.released_ms = pressed_at + RELEASED_MS;
        }
    }

    fn hook_input(&mut self, now: i64, told: &[Wait], env: &mut dyn Env) {
        if let Some(w) = told.last().copied()
            && !self.take_wait(w, env)
        {
            return;
        }
        if self.done_pressing {
            return;
        }
        if self.checked {
            // (the check's A taken: a load that begins after its press, seen once the A is released)
            if !env.loading() {
                self.down_since = true;
            } else if self.down_since && now >= self.released_ms {
                self.done_pressing = true;
                let frame = env.frame();
                env.log(&format!(
                    "skip title: the game is loading at frame {frame}, after the check's A: no more presses"
                ));
                return;
            }
        }
        if !self.pressable && !self.blind {
            if self.own_ms < HOOK_GRACE_MS {
                return;
            }
            if self.explicit {
                env.log(&format!(
                    "skip title: the game told no button wait on the title, its list or its check in {} s: with a slot \
                     chosen nothing is pressed blind: the title screen stays",
                    HOOK_GRACE_MS / 1000
                ));
                self.finish();
                return;
            }
            self.blind = true;
            self.next_own = self.own_ms;
            env.log(&format!(
                "skip title: the game told no button wait on the title, its list or its check in {} s: pressing A every \
                 {} s until it does",
                HOOK_GRACE_MS / 1000,
                EVERY_MS / 1000
            ));
        }
        if self.blind {
            if self.own_ms < self.next_own {
                return;
            }
            self.press(now, env);
            self.next_own = self.own_ms + EVERY_MS;
            return;
        }
        let Some(Wait { screen: Some(screen), begun_ms }) = self.wait else { return };
        if now < begun_ms + SETTLE_MS || self.own_ms < self.next_own {
            return;
        }
        if self.explicit && screen == 1 && self.moves_left != 0 {
            // (the chosen slot: the list's cursor moved first, one slot a press; not an A, so not a press a next
            // screen could take)
            let down = self.moves_left > 0;
            env.tap(if down { PRESS_DOWN } else { PRESS_UP });
            self.moves_left -= if down { 1 } else { -1 };
            let frame = env.frame();
            env.log(&format!(
                "skip title: {} on {} at frame {frame}{}",
                if down { "down" } else { "up" },
                PRESS_ON[screen],
                if self.moves_left == 0 { " (the chosen slot)" } else { "" }
            ));
            self.next_own = self.own_ms + AGAIN_MS;
            return;
        }
        self.press(now, env);
        if self.wait_presses == 0 {
            let frame = env.frame();
            env.log(&format!("skip title: A on {} at frame {frame}", PRESS_ON[screen]));
        }
        self.wait_presses += 1;
        self.note_check(screen, now, env);
        self.next_own = self.own_ms
            + if self.explicit && screen == 0 {
                SLOT_TITLE_AGAIN_MS
            } else if self.wait_presses < PRESSES_PER_WAIT {
                AGAIN_MS
            } else {
                EVERY_MS
            };
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[derive(Default)]
    struct Fake {
        on: bool,
        menu: bool,
        seen: bool,
        loading: bool,
        sites: bool,
        taps: Vec<i64>,
        lines: Vec<String>,
        now: i64,
        start: Start,
        pressed: Vec<&'static str>,
    }

    impl Env for Fake {
        fn setting_on(&mut self) -> bool {
            self.on
        }
        fn start(&mut self) -> Start {
            self.start.clone()
        }
        fn menu_open(&mut self) -> bool {
            self.menu
        }
        fn player_seen(&mut self) -> bool {
            self.seen
        }
        fn loading(&mut self) -> bool {
            self.loading
        }
        fn newest_save(&mut self) -> Option<String> {
            Some("user/save/0/slot_00/progress.sav".into())
        }
        fn has_wait_sites(&mut self) -> bool {
            self.sites
        }
        fn frame(&mut self) -> i64 {
            self.now / 16
        }
        fn tap(&mut self, presses: &str) {
            self.taps.push(self.now);
            self.pressed.push(match presses {
                PRESS => "A",
                PRESS_DOWN => "down",
                PRESS_UP => "up",
                _ => "?",
            });
        }
        fn log(&mut self, line: &str) {
            self.lines.push(line.to_owned());
        }
    }

    fn run(m: &mut Machine, f: &mut Fake, from: i64, to: i64, told: &[(i64, Option<usize>)]) {
        let mut t = from;
        while t < to {
            f.now = t;
            let now_told: Vec<Wait> = told
                .iter()
                .filter(|(at, _)| *at > t - 16 && *at <= t)
                .map(|(at, s)| Wait { screen: *s, begun_ms: *at })
                .collect();
            m.input(t, &now_told, f);
            t += 16;
        }
    }

    #[test]
    fn the_menu_held_open_past_120_s_does_not_make_it_give_up() {
        let mut m = Machine::new();
        let mut f = Fake { on: true, sites: true, ..Fake::default() };
        run(&mut m, &mut f, 0, 10_000, &[(5_000, Some(0))]);
        f.menu = true;
        run(&mut m, &mut f, 10_000, 200_000, &[]);
        f.menu = false;
        run(&mut m, &mut f, 200_000, 201_000, &[]);
        assert!(!m.finished(), "{:?}", f.lines);
        assert!(!f.lines.iter().any(|l| l.contains("gave up")));
        // and its own time still runs out after 120 s with the menu closed
        run(&mut m, &mut f, 201_000, 320_000, &[]);
        assert!(f.lines.iter().any(|l| l.contains("gave up")));
    }

    #[test]
    fn a_press_taken_by_the_list_as_it_opens_is_the_lists_own() {
        let mut m = Machine::new();
        let mut f = Fake { on: true, sites: true, ..Fake::default() };
        // the title waits at 1 s: its A at 1.3 s
        run(&mut m, &mut f, 0, 1_400, &[(1_000, Some(0))]);
        assert_eq!(f.taps.len(), 1);
        let pressed = f.taps[0];
        // the list opens 100 ms after that press: it took it
        run(&mut m, &mut f, 1_400, 1_800, &[(pressed + 100, Some(1))]);
        assert_eq!(f.taps.len(), 1, "no second press on top of the one it took");
        assert!(f.lines.iter().any(|l| l.contains("SystemLoadList_00") && l.contains("counted as its own")));
        // its next press is a repeat, AGAIN_MS later
        run(&mut m, &mut f, 1_800, 2_200, &[]);
        assert_eq!(f.taps.len(), 2);
    }

    #[test]
    fn the_fallback_press_that_lands_as_the_list_opens_is_its_own() {
        let mut m = Machine::new();
        let mut f = Fake { on: true, sites: true, ..Fake::default() };
        // no pressable wait told: the fallback from 45 s, a press every 2 s
        run(&mut m, &mut f, 0, 47_100, &[]);
        let taps = f.taps.len();
        assert!(taps >= 2);
        let last = *f.taps.last().unwrap();
        run(&mut m, &mut f, 47_100, 47_600, &[(last + 200, Some(1))]);
        assert_eq!(f.taps.len(), taps, "the list is not pressed again at once");
        assert!(f.lines.iter().any(|l| l.contains("counted as its own")));
    }

    #[test]
    fn presses_stop_once_a_load_begins_after_the_checks_a() {
        let mut m = Machine::new();
        let mut f = Fake { on: true, sites: true, ..Fake::default() };
        run(&mut m, &mut f, 0, 1_500, &[(1_000, Some(2))]);
        assert_eq!(f.taps.len(), 1);
        f.loading = true;
        run(&mut m, &mut f, 1_500, 6_000, &[]);
        assert_eq!(f.taps.len(), 1);
        assert!(f.lines.iter().any(|l| l.contains("no more presses")));
    }

    #[test]
    fn the_timed_path_presses_every_2_s_from_20_s() {
        let mut m = Machine::new();
        let mut f = Fake { on: true, sites: false, ..Fake::default() };
        run(&mut m, &mut f, 0, 25_000, &[]);
        assert_eq!(f.taps.len(), 3, "20, 22 and 24 s");
        assert!(f.taps[0] >= 20_000);
    }

    #[test]
    fn a_chosen_slot_is_followed_with_the_row_off_and_moves_before_the_lists_a() {
        let mut m = Machine::new();
        let mut f = Fake { on: false, sites: true, start: Start::Slot { slot: 5, moves: 2 }, ..Fake::default() };
        // the title waits at 1 s: one A, and no repeat before SLOT_TITLE_AGAIN_MS
        run(&mut m, &mut f, 0, 5_000, &[(1_000, Some(0))]);
        assert_eq!(f.pressed, ["A"], "{:?}", f.lines);
        // the list opens at 5 s: two moves down, then its A; the check at 8 s: its A
        run(&mut m, &mut f, 5_000, 6_600, &[(5_000, Some(1))]);
        assert_eq!(f.pressed, ["A", "down", "down", "A"], "{:?}", f.lines);
        // (the check opens 200 ms after the list's A, which it took: its own press, then its repeat)
        run(&mut m, &mut f, 6_600, 7_400, &[(6_700, Some(2))]);
        assert_eq!(f.pressed, ["A", "down", "down", "A", "A"], "the check's A: {:?}", f.lines);
        assert!(f.lines.iter().any(|l| l.contains("SystemSaveLoad_00")));
        assert!(f.lines.iter().any(|l| l.contains("HOS_START_SLOT=5") && l.contains("2 down")));
        assert!(!m.finished(), "on until the load");
    }

    #[test]
    fn an_earlier_slot_moves_up() {
        let mut m = Machine::new();
        let mut f = Fake { on: true, sites: true, start: Start::Slot { slot: 0, moves: -1 }, ..Fake::default() };
        run(&mut m, &mut f, 0, 2_000, &[(1_000, Some(0))]);
        run(&mut m, &mut f, 2_000, 4_000, &[(2_000, Some(1))]);
        assert_eq!(&f.pressed[..3], ["A", "up", "A"]);
    }

    #[test]
    fn a_slot_without_a_save_leaves_the_file_list() {
        let mut m = Machine::new();
        let mut f = Fake {
            on: false,
            sites: true,
            start: Start::List { asked: "3".into(), why: "slot_03 has no save".into() },
            ..Fake::default()
        };
        run(&mut m, &mut f, 0, 4_000, &[(1_000, Some(0))]);
        run(&mut m, &mut f, 4_000, 10_000, &[(4_000, Some(1))]);
        assert_eq!(f.pressed, ["A"], "the title's A only: nothing chosen on the list, no new game");
        assert!(m.finished());
        assert!(f.lines.iter().any(|l| l.contains("HOS_START_SLOT=3: slot_03 has no save")));
        assert!(f.lines.iter().any(|l| l.contains("file list is open") && l.contains("no press")));
    }

    #[test]
    fn unset_with_the_row_off_presses_nothing_as_before() {
        let mut m = Machine::new();
        let mut f = Fake { on: false, sites: true, ..Fake::default() };
        run(&mut m, &mut f, 0, 30_000, &[(1_000, Some(0))]);
        assert!(f.taps.is_empty() && m.finished());
    }

    #[test]
    fn a_chosen_slot_is_never_pressed_blind() {
        // (no sites: the timed path cannot choose a slot)
        let mut m = Machine::new();
        let mut f = Fake { on: true, sites: false, start: Start::Slot { slot: 2, moves: 1 }, ..Fake::default() };
        run(&mut m, &mut f, 0, 30_000, &[]);
        assert!(f.taps.is_empty() && m.finished(), "{:?}", f.lines);
        // (sites, but no wait told in 45 s: no blind fallback either)
        let mut m = Machine::new();
        let mut f = Fake { on: true, sites: true, start: Start::Slot { slot: 2, moves: 1 }, ..Fake::default() };
        run(&mut m, &mut f, 0, 60_000, &[]);
        assert!(f.taps.is_empty() && m.finished(), "{:?}", f.lines);
    }
}
