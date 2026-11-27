//! Keep the game's output on the builder's JSON Lines stream.
use serde_json::{Value, json};
use std::{
    io::{self, BufRead, BufReader, Write},
    process::{Command, Stdio},
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

pub(super) struct Output([JoinHandle<()>; 2]);

impl Output {
    pub(super) fn attach(game: &mut Command) -> io::Result<Self> {
        let (stdout, out) = io::pipe()?;
        let (stderr, err) = io::pipe()?;
        game.stdout(Stdio::from(out)).stderr(Stdio::from(err));
        Ok(Self([
            thread::Builder::new().spawn(move || relay(stdout, "stdout"))?,
            thread::Builder::new().spawn(move || relay(stderr, "stderr"))?,
        ]))
    }

    pub(super) fn finish(self) {
        // An app opened by the game can inherit its streams and outlive the game.
        let deadline = Instant::now() + Duration::from_millis(250);
        while self.0.iter().any(|reader| !reader.is_finished()) && Instant::now() < deadline {
            thread::sleep(Duration::from_millis(5));
        }
        for reader in self.0 {
            if reader.is_finished() {
                let _ = reader.join();
            }
        }
    }
}

fn event(line: &[u8], stream: &str) -> Value {
    if stream == "stdout"
        && let Ok(event) = serde_json::from_slice::<Value>(line)
        && event["v"] == build_core::report::VERSION
        && matches!(event["type"].as_str(), Some("startup_progress" | "game_ready"))
    {
        return event;
    }
    json!({"v": build_core::report::VERSION, "type": "log", "source": "game", "stream": stream,
           "text": String::from_utf8_lossy(line).trim_end_matches('\r')})
}

fn relay(reader: io::PipeReader, stream: &str) {
    let mut connected = true;
    for line in BufReader::new(reader).split(b'\n').map_while(Result::ok) {
        // Keep draining so a disconnected log reader cannot stop the game with SIGPIPE.
        if !connected {
            continue;
        }
        let mut out = io::stdout().lock();
        connected = writeln!(out, "{}", event(&line, stream)).and_then(|()| out.flush()).is_ok();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn forwards_startup_events_and_wraps_other_game_output() {
        let ready = br#"{"v":1,"type":"startup_progress","stage":"pipelines","permille":50}"#;
        assert_eq!(event(ready, "stdout")["permille"], 50);
        assert_eq!(event(ready, "stderr")["type"], "log");
        let diagnostic = event(b"a driver's \"message\"\r", "stderr");
        assert_eq!(diagnostic["v"], 1);
        assert_eq!(diagnostic["stream"], "stderr");
        assert_eq!(diagnostic["text"], "a driver's \"message\"");
        assert_eq!(event(br#"{"v":1,"type":"done"}"#, "stdout")["type"], "log");
    }
}
