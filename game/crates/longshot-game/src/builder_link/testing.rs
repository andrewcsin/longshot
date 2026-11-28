//! The tests' fake builder: the other ends of the channel's two pipes.

use std::io::{BufRead as _, BufReader, PipeReader, PipeWriter, Write as _};
use std::time::{Duration, Instant};

use serde_json::{Value, json};

use super::{GAME_OPS, Link};

/// A fake builder on the other ends of two pipes: it reads the game's lines and writes what the test says.
pub(crate) struct FakeBuilder {
    from_game: BufReader<PipeReader>,
    to_game: PipeWriter,
}

impl FakeBuilder {
    /// The next line the game sent, as JSON.
    pub(crate) fn next(&mut self) -> Value {
        let mut line = String::new();
        self.from_game.read_line(&mut line).expect("a line from the game");
        serde_json::from_str(&line).expect("JSON")
    }

    pub(crate) fn say(&mut self, v: &Value) {
        writeln!(self.to_game, "{v}").expect("to the game");
    }
}

/// A link to a fake builder that answered `hello` with `ops`.
pub(crate) fn linked(ops: &[&str]) -> (Link, FakeBuilder) {
    let (game_rd, builder_wr) = std::io::pipe().unwrap();
    let (builder_rd, game_wr) = std::io::pipe().unwrap();
    let mut b = FakeBuilder { from_game: BufReader::new(builder_rd), to_game: builder_wr };
    let ops: Vec<String> = ops.iter().map(|s| (*s).to_owned()).collect();
    let builder = std::thread::spawn(move || {
        let hello = b.next();
        assert_eq!(hello, json!({"id": 1, "op": "hello", "v": 1, "stamp": ""}), "the fake host has no stamp");
        // (an event before the answer is skipped)
        b.say(&json!({"event": "profile_changed"}));
        b.say(&json!({"id": 1, "ok": true, "result": {"v": 1, "builder": "test", "ops": ops}}));
        b
    });
    let link = Link::connect(game_rd, game_wr).expect("hello answered");
    (link, builder.join().unwrap())
}

/// Waits (five seconds at most) for `f` to give something.
pub(crate) fn wait<T>(mut f: impl FnMut() -> Option<T>) -> T {
    let until = Instant::now() + Duration::from_secs(5);
    loop {
        if let Some(t) = f() {
            return t;
        }
        assert!(Instant::now() < until, "nothing came");
        std::thread::sleep(Duration::from_millis(5));
    }
}

/// Every op a builder with the mod tooling names in its `hello`.
pub(crate) fn all_ops() -> Vec<&'static str> {
    let mut v = vec!["hello", "profile"];
    v.extend(GAME_OPS);
    v
}
