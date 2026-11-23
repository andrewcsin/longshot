//! What the mod API knows of each permission, by name: the schema's `[[permission]]`s (through the generated
//! [`Permission`](crate::bindings::Permission)), and the one taken by its pattern, `net:<origin>`.
//!
//! Every reader of permissions (the manifest, the grants, the prompt, the Mods tab) asks here, so the schema is the one
//! list: a mod never asks for a permission the player is never told of.

use crate::bindings::{Permission, Risk};

/// The permission that was removed with native mods: a manifest that names it is refused, saying so.
pub const NATIVE: &str = "native";
/// The template name of the per-origin network permissions.
pub const NET_ORIGIN: &str = "net:<origin>";
/// What a manifest or a grant naming [`NATIVE`] is told.
pub const NATIVE_GONE: &str = "native mods are no longer supported: a mod's own compiled code does not run in Longshot (a mod that needs native speed is a script with data rules or its own hook sites)";

/// One permission as the prompt and the Mods tab tell it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Info {
    /// The schema's permission (for `net:wss://x.org` the template `net:<origin>`).
    pub permission: Permission,
    /// Its name as the schema has it.
    pub name: &'static str,
    /// What the player is told it does.
    pub told: &'static str,
    /// How risky it is.
    pub risk: Risk,
    /// Only Longshot's own system mods may hold it.
    pub system: bool,
    /// It is a way off the PC (spec 12.5): never held together with raw game data.
    pub off_pc: bool,
}

impl Info {
    /// Whether it is of the unsafe tier.
    #[must_use]
    pub fn is_unsafe(&self) -> bool {
        self.risk == Risk::Unsafe
    }
}

/// What the schema says of a permission's name: `net:<origin>` for a well-formed origin's (`net:wss://x.org`), the
/// permission itself for the others; `None` for a name the schema does not have (`native` among them).
#[must_use]
pub fn info(name: &str) -> Option<Info> {
    let schema_name = if is_origin_permission(name) { NET_ORIGIN } else { name };
    if schema_name.contains('<') && name == schema_name {
        return None; // ("net:<origin>" itself is no permission a mod asks for)
    }
    let p = Permission::by_name(schema_name)?;
    Some(Info { permission: p, name: p.name(), told: p.told(), risk: p.risk(), system: p.system(), off_pc: p.off_pc() })
}

/// Whether a manifest may name `name`: a permission of the schema, or `net:` and an origin a mod may reach.
#[must_use]
pub fn known(name: &str) -> bool {
    if let Some(origin) = name.strip_prefix("net:")
        && origin != "*"
        && !origin.contains('<')
    {
        return net_origin_ok(origin) && info(name).is_some();
    }
    info(name).is_some()
}

/// Whether `name` is `net:` and an origin (not `net:*`, which is a permission of its own).
#[must_use]
pub fn is_origin_permission(name: &str) -> bool {
    name.strip_prefix("net:").is_some_and(|o| o != "*" && !o.contains('<'))
}

/// An origin as a manifest declares one: `https://` or `wss://`, a lower-case host name (letters, digits, `-` and `.`,
/// at most 253 bytes, no `.` or `-` at either end, no `..`), an optional `:port` (1 to 65535), and nothing after it.
#[must_use]
pub fn net_origin_ok(s: &str) -> bool {
    let Some(rest) = s.strip_prefix("https://").or_else(|| s.strip_prefix("wss://")) else { return false };
    let hn = rest.bytes().take_while(|&c| super::version::lower_or_digit(c) || c == b'-' || c == b'.').count();
    let host = &rest[..hn];
    if host.is_empty()
        || host.len() > 253
        || host.starts_with(['.', '-'])
        || host.ends_with(['.', '-'])
        || host.contains("..")
    {
        return false;
    }
    let after = &rest[hn..];
    if after.is_empty() {
        return true;
    }
    let Some(port) = after.strip_prefix(':') else { return false };
    matches!(super::version::number(port), Some((p, "")) if p > 0)
}

/// An origin of a URL as the network engine compares them (`bnet_origin_of`): `wss://host[:port]` or
/// `https://host[:port]`, the scheme and host lower-cased and the default port (443) dropped, and the rest of the URL
/// after it. `None` when the URL is not `wss:` or `https:`, or not well formed (userinfo, a space or a control
/// character, a host of anything but letters, digits, `-` and `.`, or a bracketed IPv6 literal).
#[must_use]
pub fn origin_of(url: &str) -> Option<(String, &str)> {
    let colon = url.find("://")?;
    let scheme = url[..colon].to_ascii_lowercase();
    if scheme != "https" && scheme != "wss" {
        return None;
    }
    let rest = &url[colon + 3..];
    let end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let authority = &rest[..end];
    if authority.is_empty() || authority.contains('@') || authority.bytes().any(|c| c <= b' ' || c == 0x7f) {
        return None;
    }
    let (host, port) = if let Some(v6) = authority.strip_prefix('[') {
        let close = v6.find(']')?;
        let inner = &v6[..close];
        if inner.is_empty() || !inner.bytes().all(|c| c.is_ascii_hexdigit() || c == b':' || c == b'.') {
            return None;
        }
        (format!("[{}]", inner.to_ascii_lowercase()), &v6[close + 1..])
    } else {
        let hn = authority.find(':').unwrap_or(authority.len());
        let h = &authority[..hn];
        if h.is_empty() || !h.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'-' || c == b'.') {
            return None;
        }
        (h.to_ascii_lowercase(), &authority[hn..])
    };
    let port = match port.strip_prefix(':') {
        None if port.is_empty() => None,
        None => return None,
        Some(p) => {
            if p.is_empty() || p.len() > 5 || !p.bytes().all(|c| c.is_ascii_digit()) {
                return None;
            }
            let n: u32 = p.parse().ok()?;
            if n == 0 || n > 65_535 {
                return None;
            }
            (n != 443).then_some(n)
        }
    };
    let origin = match port {
        Some(p) => format!("{scheme}://{host}:{p}"),
        None => format!("{scheme}://{host}"),
    };
    Some((origin, &rest[end..]))
}

/// A `net:<origin>` permission's name normalized (`net:wss://X.org:443` is `net:wss://x.org`), `None` when it is not
/// one (`net:*` included).
#[must_use]
pub fn origin_name(name: &str) -> Option<String> {
    let origin = name.strip_prefix("net:")?;
    if origin == "*" {
        return None;
    }
    match origin_of(origin) {
        Some((o, "")) => Some(format!("net:{o}")),
        _ => None,
    }
}

/// An entry of a system mod's `"ipc"`: a local endpoint pattern, `"unix:<path>"` (an absolute path, or one under
/// `$XDG_RUNTIME_DIR/` or `$TMPDIR/`) or `"pipe:<name>"`, of printable ASCII with no `..` part, at most one `{a-b}` digit
/// range, at most 256 bytes.
#[must_use]
pub fn ipc_pattern_ok(s: &str) -> bool {
    if s.len() > 256 || !s.bytes().all(|c| (0x21..0x7f).contains(&c)) {
        return false;
    }
    let body = if let Some(path) = s.strip_prefix("unix:") {
        let rel = path
            .strip_prefix("$XDG_RUNTIME_DIR/")
            .or_else(|| path.strip_prefix("$TMPDIR/"))
            .or_else(|| path.strip_prefix('/'));
        let Some(rel) = rel else { return false };
        if rel.is_empty() || rel.split('/').any(|p| p.is_empty() || p == "." || p == "..") || rel.contains('$') {
            return false;
        }
        rel
    } else if let Some(name) = s.strip_prefix("pipe:") {
        if name.is_empty() || name.contains(['/', '\\', '$']) {
            return false;
        }
        name
    } else {
        return false;
    };
    // (one range at most, "{0-9}": a digit to a digit not below it)
    let opens = body.matches('{').count();
    if opens != body.matches('}').count() || opens > 1 {
        return false;
    }
    if let Some(at) = body.find('{') {
        let r = body[at..].as_bytes();
        if r.len() < 5 || !r[1].is_ascii_digit() || r[2] != b'-' || !r[3].is_ascii_digit() || r[4] != b'}' || r[1] > r[3] {
            return false;
        }
    }
    true
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn origins_as_declared() {
        assert!(net_origin_ok("wss://tracker.example.org"));
        assert!(net_origin_ok("https://a.org:8443"));
        for bad in ["ftp://a.org", "ws://a.org", "https://a.org/x", "https://A.org", "https://a..org", "https://a.org:0", "https://"] {
            assert!(!net_origin_ok(bad), "{bad}");
        }
    }

    #[test]
    fn origins_normalized() {
        assert_eq!(origin_name("net:wss://X.org:443").as_deref(), Some("net:wss://x.org"));
        assert_eq!(origin_name("net:https://a.org:8443").as_deref(), Some("net:https://a.org:8443"));
        assert_eq!(origin_name("net:*"), None);
        assert_eq!(origin_name("net:http://a.org"), None);
        assert_eq!(origin_of("https://a.org/path?q").map(|(o, r)| (o, r.to_owned())), Some(("https://a.org".into(), "/path?q".into())));
        assert_eq!(origin_of("https://u@a.org"), None);
    }

    #[test]
    fn ipc_patterns() {
        assert!(ipc_pattern_ok("unix:$XDG_RUNTIME_DIR/discord-ipc-{0-9}"));
        assert!(ipc_pattern_ok("unix:/tmp/app/com.discordapp.Discord/discord-ipc-{0-9}"));
        assert!(ipc_pattern_ok("pipe:discord-ipc-{0-9}"));
        for bad in ["tcp:1.2.3.4", "unix:relative", "unix:/a/../b", "pipe:", "pipe:a/b", "unix:/a{9-0}", "unix:/a{0-9}{0-9}"] {
            assert!(!ipc_pattern_ok(bad), "{bad}");
        }
    }
}
