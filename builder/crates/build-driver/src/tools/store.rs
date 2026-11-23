//! Longshot's store, the server's generic package registry (docs/dev/reference/releases.md, "tools.lock"): a tool's
//! archive downloaded, asked after and uploaded, with curl (as the builder's other downloads: crate::runtimes). Also the
//! server's release API, read the same way ([`json`], [`download_checked`]: `longshot-builder dev release fetch-bases`).
//! Anyone downloads with no account; an upload takes a token with write access to the organization's packages
//! (`RELEASE_TOKEN`), and goes to `FORGEJO_UPLOAD_API` (`<server>/api/v1`, past Cloudflare's 100 MB limit) when set.

use super::lock::{OWNER, SERVER, Tool};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

fn curl() -> Result<PathBuf, String> {
    crate::runtimes::downloader("curl", std::env::var_os("PATH"), &[]).ok_or_else(|| "no curl on this PC".into())
}

/// `url` into `to`, refused past `most` bytes (the network's [`super::archive::Getter`]).
pub fn download(url: &str, to: &Path, most: u64) -> Result<(), String> {
    let s = Command::new(curl()?)
        .args(["-q", "--globoff", "--proto", "=https", "--proto-redir", "=https", "-fsSL", "--retry", "3"])
        .args(["--connect-timeout", "60", "--speed-limit", "1024", "--speed-time", "60", "-A", "longshot-tools"])
        .args(["--max-filesize", &most.to_string(), "-o"])
        .arg(to)
        .arg(url)
        .status()
        .map_err(|e| format!("curl did not start: {e}"))?;
    if s.success() { Ok(()) } else { Err(format!("{url}: curl failed ({s})")) }
}

/// `url`'s JSON (anonymous, https only), asked again up to three times in all, 10 s then 20 s apart, when the answer
/// fails or is not JSON; the last try's error.
pub fn json(url: &str) -> Result<serde_json::Value, String> {
    let mut last = String::new();
    for n in 0..3u64 {
        if n > 0 {
            std::thread::sleep(std::time::Duration::from_secs(10 * n));
        }
        let out = Command::new(curl()?)
            .args(["-q", "--globoff", "--proto", "=https", "--proto-redir", "=https", "-fsSL", "--max-time", "120"])
            .args(["-A", "longshot-tools", "-H", "Accept: application/json"])
            .arg(url)
            .output();
        last = match out {
            Ok(o) if o.status.success() => match serde_json::from_slice(&o.stdout) {
                Ok(v) => return Ok(v),
                Err(e) => format!("{url}: not JSON ({e})"),
            },
            Ok(o) => format!("{url}: curl failed ({})", o.status),
            Err(e) => format!("curl did not start: {e}"),
        };
    }
    Err(last)
}

/// `url` into `to` (through `to.part`, removed whatever happens), checked to be `size` bytes with this SHA-256; nothing
/// downloaded when `to` has those bytes already.
pub fn download_checked(url: &str, to: &Path, sha256: &str, size: u64) -> Result<(), String> {
    if super::archive::sha256_file(to).is_ok_and(|(sha, n)| sha == sha256 && n == size) {
        return Ok(());
    }
    if let Some(parent) = to.parent() {
        std::fs::create_dir_all(parent).map_err(|e| format!("{}: {e}", parent.display()))?;
    }
    let mut part = to.as_os_str().to_owned();
    part.push(".part");
    let part = PathBuf::from(part);
    let got = download(url, &part, size).and_then(|()| super::archive::sha256_file(&part)).and_then(|(sha, n)| {
        if sha == sha256 && n == size {
            std::fs::rename(&part, to).map_err(|e| format!("{}: {e}", to.display()))
        } else {
            Err(format!("{url}: {n} bytes, SHA-256 {sha}; {size} bytes, {sha256} wanted"))
        }
    });
    let _ = std::fs::remove_file(&part);
    got
}

/// Whether a tool's copy is in the store: `(there, size, sha256)` from the package API's list of its version's files
/// (anonymous; a HEAD through Cloudflare gives no size). Not there, or not reached: `(false, None, None)`.
pub fn exists(t: &Tool) -> (bool, Option<u64>, Option<String>) {
    let api = format!("{SERVER}/api/v1/packages/{OWNER}/generic/{}-{}/{}/files", t.name, t.system, t.version);
    let file = format!("{}-{}{}", t.sha256, t.name, super::lock::EXT);
    let Ok(c) = curl() else { return (false, None, None) };
    let out = Command::new(c)
        .args(["-q", "--globoff", "--proto", "=https", "-fsS", "--max-time", "60", "-A", "longshot-tools"])
        .args(["-H", "Accept: application/json"])
        .arg(&api)
        .output();
    let Some(out) = out.ok().filter(|o| o.status.success()) else { return (false, None, None) };
    let Ok(serde_json::Value::Array(files)) = serde_json::from_slice(&out.stdout) else { return (false, None, None) };
    files
        .iter()
        .find(|f| f["name"].as_str() == Some(file.as_str()))
        .map(|f| {
            let size = f.get("Size").or_else(|| f.get("size")).and_then(serde_json::Value::as_u64);
            (true, size, f["sha256"].as_str().map(str::to_string))
        })
        .unwrap_or((false, None, None))
}

/// Where an upload goes: `FORGEJO_UPLOAD_API`'s server when it names one (`<server>/api/v1`), else the store's.
pub fn upload_server(upload_api: Option<&str>) -> String {
    let base = upload_api.unwrap_or("").trim_end_matches('/');
    base.strip_suffix("/api/v1").unwrap_or(SERVER).to_string()
}

/// The archive at `path` put in the store as `t`'s copy (PUT). A copy there already (409) is kept when it is the same:
/// its bytes cannot change. Returns the copy's URL.
pub fn put(path: &Path, t: &Tool) -> Result<String, String> {
    let url = t.store_url(SERVER);
    let to = t.store_url(&upload_server(crate::env("FORGEJO_UPLOAD_API").as_deref()));
    let token = crate::env("RELEASE_TOKEN")
        .filter(|t| !t.is_empty())
        .ok_or_else(|| format!("RELEASE_TOKEN is needed (a token with write access to {OWNER}'s packages)"))?;
    // (the token by stdin, never on the command line: `-H @-`)
    let mut child = Command::new(curl()?)
        .args(["-q", "--globoff", "-sS", "-X", "PUT", "--max-time", "1800", "-A", "longshot-tools"])
        .args(["-H", "@-", "-H", "Content-Type: application/zstd", "--upload-file"])
        .arg(path)
        .args(["-w", "\n%{http_code}"])
        .arg(&to)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .map_err(|e| format!("curl did not start: {e}"))?;
    if let Some(mut stdin) = child.stdin.take() {
        stdin.write_all(format!("Authorization: token {token}\n").as_bytes()).map_err(|e| e.to_string())?;
    }
    let out = child.wait_with_output().map_err(|e| e.to_string())?;
    let text = String::from_utf8_lossy(&out.stdout);
    let (body, code) = text.rsplit_once('\n').unwrap_or(("", &text));
    match code.trim() {
        "200" | "201" => println!("uploaded {url}"),
        "409" => {
            let (there, size, sha) = exists(t);
            if !there || size != Some(t.size) || sha.as_deref() != Some(t.sha256.as_str()) {
                return Err(format!(
                    "{url} is in the package registry already with other bytes ({size:?} bytes, SHA-256 {sha:?}): a new \
                     version, then"
                ));
            }
            println!("{url} is in the package registry already");
        }
        c => return Err(format!("PUT {url}: HTTP {c} {}", body.chars().take(300).collect::<String>())),
    }
    Ok(url)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_upload_goes_to_the_upload_api_s_server() {
        assert_eq!(upload_server(Some("http://forgejo:3000/api/v1")), "http://forgejo:3000");
        assert_eq!(upload_server(Some("http://forgejo:3000/api/v1/")), "http://forgejo:3000");
        assert_eq!(upload_server(None), SERVER);
        assert_eq!(upload_server(Some("elsewhere")), SERVER, "not an API address: the store's own");
    }
}
