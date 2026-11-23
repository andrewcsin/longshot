//! The run log: the build's event stream as it goes to stdout, also written to the work folder's `build.log` (and a
//! file the caller names), whole lines at a time, without the player's home folder (players attach the log to build
//! problems; stdout, which a launcher reads, stays as it is).

use std::io::Write;
use std::path::Path;

/// stdout, and the log files.
pub struct Tee {
    out: Box<dyn Write + Send>,
    files: Vec<std::fs::File>,
    line: Vec<u8>,
    home: Option<String>,
}

impl Tee {
    /// stdout and `files` (each made again; one that cannot be opened is left out, said on stderr).
    pub fn new(out: Box<dyn Write + Send>, files: &[&Path]) -> Tee {
        let mut opened = Vec::new();
        for f in files {
            if let Some(dir) = f.parent() {
                let _ = std::fs::create_dir_all(dir);
            }
            match std::fs::File::create(f) {
                Ok(h) => opened.push(h),
                Err(e) => eprintln!("the build log {} was not opened: {e}", f.display()),
            }
        }
        let home = std::env::var(if cfg!(windows) { "USERPROFILE" } else { "HOME" }).ok().filter(|h| h.len() > 1);
        Tee { out, files: opened, line: Vec::new(), home }
    }

    fn redact(&self, line: &str) -> String {
        match &self.home {
            Some(h) => {
                let mut s = line.replace(h.as_str(), "~");
                if cfg!(windows) {
                    // (JSON escapes a backslash: the home folder as a JSON string's text too)
                    s = s.replace(&h.replace('\\', "\\\\"), "~");
                }
                s
            }
            None => line.to_string(),
        }
    }
}

impl Write for Tee {
    fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
        self.out.write_all(b)?;
        self.line.extend_from_slice(b);
        while let Some(i) = self.line.iter().position(|&c| c == b'\n') {
            let line: Vec<u8> = self.line.drain(..=i).collect();
            let text = self.redact(&String::from_utf8_lossy(&line));
            for f in &mut self.files {
                let _ = f.write_all(text.as_bytes());
            }
        }
        Ok(b.len())
    }

    fn flush(&mut self) -> std::io::Result<()> {
        for f in &mut self.files {
            let _ = f.flush();
        }
        self.out.flush()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn whole_lines_without_the_home_folder() {
        let d = std::env::temp_dir().join(format!("build-driver-log-{}", std::process::id()));
        let f = d.join("build.log");
        let mut t = Tee::new(Box::new(std::io::sink()), &[&f]);
        t.home = Some("/home/player".into());
        write!(t, "reading /home/player/Games/x.nup").unwrap();
        writeln!(t, " now").unwrap();
        write!(t, "half").unwrap();
        t.flush().unwrap();
        assert_eq!(std::fs::read_to_string(&f).unwrap(), "reading ~/Games/x.nup now\n");
        let _ = std::fs::remove_dir_all(&d);
    }
}
