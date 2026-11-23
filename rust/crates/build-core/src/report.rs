//! The lines the builder apps read on stdout.
//!
//! Two dialects, as `nx2/make_game.py`'s docstring defines them:
//!
//! - the builder apps' (LongshotBuilder, the Linux builder, the Launcher): `@@stage <id> <text>`, `@@progress <0..1>`,
//!   `@@plan <changed> <total>`, `@@file <name> <seconds> <new|cached|again|failed>`, `@@eta <seconds>`,
//!   `@@times <total> <compile> <previous|-1>`, `@@check <ok|bad> <text>`, `@@done <folder>`, `@@error <text>`;
//! - RecompLauncher's, with `--prepare`: `progress <0..1> <text>` (each stage's own progress scaled into its share of
//!   the whole, [`Stage::span`]), `error <text>` and `check <ok|bad> <text>`; nothing else.
//!
//! Every other line on stdout is the log, which the apps show under "Show details". A [`Reporter`] is shared by every
//! thread of the build: each line is written whole and flushed at once.

use std::io::Write;
use std::sync::Mutex;

/// A step of the build, as the apps show it.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Stage {
    /// Reading the game files (unpack, check, the image).
    Read,
    /// Lifting the game's code.
    Lift,
    /// Compiling and linking.
    Compile,
    /// Assets, shaders, the folder's last files.
    Finish,
}

impl Stage {
    /// The id the protocol names it by.
    pub fn id(self) -> &'static str {
        match self {
            Stage::Read => "read",
            Stage::Lift => "lift",
            Stage::Compile => "compile",
            Stage::Finish => "finish",
        }
    }

    /// The share of the whole build it takes, for RecompLauncher's single progress bar (`STAGE_SPAN`, measured:
    /// docs/dev/reference/build.md, "Build times").
    pub fn span(self) -> (f64, f64) {
        match self {
            Stage::Read => (0.0, 0.15),
            Stage::Lift => (0.15, 0.26),
            Stage::Compile => (0.26, 0.87),
            Stage::Finish => (0.87, 1.0),
        }
    }
}

/// How a file of the compile came out.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FileState {
    /// Compiled now.
    New,
    /// Its object came from the cache.
    Cached,
    /// Compiled again, alone, after it failed among others (out of memory).
    Again,
    /// It did not compile.
    Failed,
}

impl FileState {
    fn word(self) -> &'static str {
        match self {
            FileState::New => "new",
            FileState::Cached => "cached",
            FileState::Again => "again",
            FileState::Failed => "failed",
        }
    }
}

/// Which dialect the reporter speaks.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Dialect {
    /// The builder apps' `@@` lines.
    Builder,
    /// RecompLauncher's `--prepare` lines.
    Prepare,
}

struct State {
    out: Box<dyn Write + Send>,
    stage: Option<Stage>,
    text: String,
}

/// The build's voice on stdout, shared by every thread.
pub struct Reporter {
    dialect: Dialect,
    state: Mutex<State>,
}

impl Reporter {
    /// A reporter writing to stdout.
    pub fn stdout(dialect: Dialect) -> Reporter {
        Reporter::to(dialect, Box::new(std::io::stdout()))
    }

    /// A reporter writing to `out` (a test's buffer).
    pub fn to(dialect: Dialect, out: Box<dyn Write + Send>) -> Reporter {
        Reporter { dialect, state: Mutex::new(State { out, stage: None, text: String::new() }) }
    }

    /// Which dialect it speaks.
    pub fn dialect(&self) -> Dialect {
        self.dialect
    }

    fn emit(&self, f: impl FnOnce(&mut State) -> Option<String>) {
        // (a thread that panicked while it held the lock left no half line: the state is still good to write with)
        let mut st = self.state.lock().unwrap_or_else(|p| p.into_inner());
        if let Some(line) = f(&mut st) {
            let _ = writeln!(st.out, "{line}");
            let _ = st.out.flush();
        }
    }

    /// A step begins.
    pub fn stage(&self, stage: Stage, text: &str) {
        let dialect = self.dialect;
        self.emit(|st| {
            st.stage = Some(stage);
            st.text = text.to_string();
            Some(match dialect {
                Dialect::Builder => format!("@@stage {} {text}", stage.id()),
                Dialect::Prepare => format!("progress {:.3} {text}", stage.span().0),
            })
        });
    }

    /// How far the current step is, from 0 to 1.
    pub fn progress(&self, fraction: f64) {
        let f = fraction.clamp(0.0, 1.0);
        let dialect = self.dialect;
        self.emit(|st| match dialect {
            Dialect::Builder => Some(format!("@@progress {f:.3}")),
            Dialect::Prepare => {
                let (lo, hi) = st.stage.map_or((0.0, 1.0), Stage::span);
                Some(format!("progress {:.3} {}", lo + (hi - lo) * f, st.text))
            }
        });
    }

    /// How many files the compile builds, of all of them.
    pub fn plan(&self, changed: usize, total: usize) {
        self.builder_only(format!("@@plan {changed} {total}"));
    }

    /// One file of the compile done.
    pub fn file(&self, name: &str, seconds: f64, state: FileState) {
        self.builder_only(format!("@@file {name} {seconds:.1} {}", state.word()));
    }

    /// The compile's time left, in seconds.
    pub fn eta(&self, seconds: u64) {
        self.builder_only(format!("@@eta {seconds}"));
    }

    /// The build is done: its time, its compile's, and the last build's (if there was one).
    pub fn times(&self, total: f64, compile: f64, previous: Option<f64>) {
        let previous = previous.map_or("-1".to_string(), |p| format!("{p:.0}"));
        self.builder_only(format!("@@times {total:.0} {compile:.0} {previous}"));
    }

    /// `--check`'s answer.
    pub fn check(&self, ok: bool, text: &str) {
        let word = if ok { "ok" } else { "bad" };
        let line = match self.dialect {
            Dialect::Builder => format!("@@check {word} {text}"),
            Dialect::Prepare => format!("check {word} {text}"),
        };
        self.emit(|_| Some(line));
    }

    /// The build is done, its game folder `folder`.
    pub fn done(&self, folder: &str) {
        let line = match self.dialect {
            Dialect::Builder => format!("@@done {folder}"),
            Dialect::Prepare => "progress 1.000 Done".to_string(),
        };
        self.emit(|_| Some(line));
    }

    /// The build stopped: the sentence the player reads.
    pub fn error(&self, text: &str) {
        // (one line: the apps read the error from a single line)
        let text = text.replace(['\r', '\n'], " ");
        let line = match self.dialect {
            Dialect::Builder => format!("@@error {text}"),
            Dialect::Prepare => format!("error {text}"),
        };
        self.emit(|_| Some(line));
    }

    /// A line of the log.
    pub fn log(&self, text: &str) {
        self.emit(|_| Some(text.to_string()));
    }

    fn builder_only(&self, line: String) {
        if self.dialect == Dialect::Builder {
            self.emit(|_| Some(line));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Arc;

    #[derive(Clone, Default)]
    struct Buf(Arc<Mutex<Vec<u8>>>);

    impl Write for Buf {
        fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
            self.0.lock().unwrap().extend_from_slice(b);
            Ok(b.len())
        }
        fn flush(&mut self) -> std::io::Result<()> {
            Ok(())
        }
    }

    fn lines(dialect: Dialect, f: impl FnOnce(&Reporter)) -> Vec<String> {
        let buf = Buf::default();
        let r = Reporter::to(dialect, Box::new(buf.clone()));
        f(&r);
        String::from_utf8(buf.0.lock().unwrap().clone()).unwrap().lines().map(str::to_string).collect()
    }

    fn run(r: &Reporter) {
        r.stage(Stage::Compile, "Compiling");
        r.progress(0.5);
        r.plan(3, 10);
        r.file("code_000.c", 12.34, FileState::Cached);
        r.eta(40);
        r.times(100.4, 60.6, None);
        r.done("/games/x");
    }

    #[test]
    fn the_builder_apps_lines() {
        assert_eq!(
            lines(Dialect::Builder, run),
            [
                "@@stage compile Compiling",
                "@@progress 0.500",
                "@@plan 3 10",
                "@@file code_000.c 12.3 cached",
                "@@eta 40",
                "@@times 100 61 -1",
                "@@done /games/x"
            ]
        );
    }

    #[test]
    fn recomp_launcher_s_lines_scale_each_stage_into_its_share() {
        // (compile spans 0.26 to 0.87: half of it is 0.565)
        assert_eq!(
            lines(Dialect::Prepare, run),
            ["progress 0.260 Compiling", "progress 0.565 Compiling", "progress 1.000 Done"]
        );
    }

    #[test]
    fn an_error_is_one_line() {
        assert_eq!(lines(Dialect::Builder, |r| r.error("No room.\nFree some space.")), ["@@error No room. Free some space."]);
        assert_eq!(lines(Dialect::Prepare, |r| r.check(false, "Build 1234.")), ["check bad Build 1234."]);
    }
}
