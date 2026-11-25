//! The fake game's network: the network engine's side (the broker's, `host/broker_net.c`) played over the stand-in
//! host's engine (`host_sys::fake::net`), under the API's own `longshot/net` service. A test's servers
//! (`game.net.server(origin)`, fake.js) are scripted in the test: after each frame they are given what the mods opened,
//! sent and closed, and what they answer is the engine's events at the next frame's poll. What the broker decides
//! itself is decided here, in its words: an origin with no server cannot be resolved, and a server on the player's own
//! network is refused to a mod without net.lan.

use std::collections::HashMap;

use host_sys::fake::net as engine;
use host_sys::net::{EventKind, Kind, NetEvent, NetResult};
use serde_json::{Value as J, json};

/// The servers and how far the engine's records were taken.
#[derive(Debug, Default)]
pub struct Net {
    /// Each server's origin, and whether it is on the player's own network.
    servers: HashMap<String, bool>,
    opens: usize,
    sends: usize,
    closes: usize,
}

/// A URL's origin (`wss://host[:port]`) and host.
fn origin(url: &str) -> (String, String) {
    let (scheme, rest) = url.split_once("://").unwrap_or(("", url));
    let auth = rest.split(['/', '?', '#']).next().unwrap_or("");
    let host = auth.rsplit_once(':').map_or(auth, |(h, _)| h);
    (format!("{scheme}://{auth}"), host.to_owned())
}

fn event(kind: EventKind, conn: u32, result: NetResult) -> NetEvent {
    NetEvent {
        kind,
        conn,
        result,
        status: 0,
        code: 0,
        binary: false,
        url: None,
        headers: None,
        protocol: None,
        reason: None,
        data: Vec::new(),
    }
}

/// A connection that fails before it opens: its one Closed, with the broker's reason.
fn refuse(conn: u32, result: NetResult, why: String) {
    let mut e = event(EventKind::Closed, conn, result);
    e.reason = Some(why);
    engine::push(e);
}

impl Net {
    /// The engine there for a new game: WebSockets and fetches available.
    pub fn start() {
        engine::set_available(Kind::WebSocket, true);
        engine::set_available(Kind::Fetch, true);
    }

    /// A test's server at `origin` (`local`: on the player's own network).
    pub fn server(&mut self, origin: &str, local: bool) {
        self.servers.insert(origin.trim_end_matches('/').to_owned(), local);
    }

    /// What the mods did since the last take, for the test's servers: `[{ type: "open", conn, url, origin,
    /// protocols }, { type: "message", conn, text, bytes }, { type: "close", conn, code, reason }]`. An open no server
    /// takes is refused here, as the broker refuses it.
    pub fn take(&mut self) -> J {
        let mut out = Vec::new();
        let opens = engine::opens();
        let grants = engine::grants();
        for (no, conn, o) in opens.iter().skip(self.opens) {
            let (origin, host) = origin(&o.url);
            let lan = grants.iter().rev().find(|(n, _)| n == no).is_some_and(|(_, g)| g.lan);
            match self.servers.get(&origin) {
                None => refuse(*conn, NetResult::Failed, format!("{host} could not be resolved")),
                Some(true) if !lan => refuse(
                    *conn,
                    NetResult::Address,
                    format!("{host} is on this PC or your own network (the mod would need net.lan)"),
                ),
                Some(_) => {
                    let protocols: Vec<&str> = o.protocols.split([',', ' ']).filter(|p| !p.is_empty()).collect();
                    out.push(json!({ "type": "open", "conn": conn, "url": o.url, "origin": origin,
                        "protocols": protocols, "fetch": o.kind == Kind::Fetch }));
                }
            }
        }
        self.opens = opens.len();
        let sends = engine::sends();
        for (conn, binary, data) in sends.iter().skip(self.sends) {
            let text = if *binary { None } else { std::str::from_utf8(data).ok() };
            let bytes = if text.is_some() { J::Null } else { json!(data) };
            out.push(json!({ "type": "message", "conn": conn, "text": text, "bytes": bytes }));
        }
        self.sends = sends.len();
        let closes = engine::closes();
        for (conn, code, reason) in closes.iter().skip(self.closes) {
            out.push(json!({ "type": "close", "conn": conn, "code": code, "reason": reason }));
        }
        self.closes = closes.len();
        J::Array(out)
    }

    /// A server's answer, an engine event at the next poll: `{ conn, type: "opened", protocol }`, `{ conn, type:
    /// "message", text | bytes }` or `{ conn, type: "close", code, reason }`.
    pub fn push(a: &J) -> Result<(), String> {
        let conn = a["conn"].as_u64().and_then(|c| u32::try_from(c).ok()).ok_or("net: a connection's number")?;
        let e = match a["type"].as_str().unwrap_or("") {
            "opened" => {
                let mut e = event(EventKind::Opened, conn, NetResult::Ok);
                e.status = 101;
                e.protocol = a["protocol"].as_str().map(str::to_owned);
                e
            }
            "message" => {
                let mut e = event(EventKind::Data, conn, NetResult::Ok);
                if let Some(t) = a["text"].as_str() {
                    e.data = t.as_bytes().to_vec();
                } else {
                    e.binary = true;
                    e.data = a["bytes"].as_array().map_or_else(Vec::new, |b| {
                        b.iter().filter_map(|x| x.as_u64().and_then(|x| u8::try_from(x).ok())).collect()
                    });
                }
                e
            }
            "close" => {
                let mut e = event(EventKind::Closed, conn, NetResult::Ok);
                e.code = a["code"].as_i64().and_then(|c| i32::try_from(c).ok()).unwrap_or(1000);
                e.reason = a["reason"].as_str().map(str::to_owned);
                e
            }
            t => return Err(format!("net: no such answer \"{t}\"")),
        };
        // (a message over the limit is never delivered: the broker stops the socket, 1009, in its words)
        if e.kind == EventKind::Data && e.data.len() > api::services::net::MESSAGE_MAX {
            let mut stop = event(EventKind::Closed, conn, NetResult::Limit);
            stop.code = 1009;
            stop.reason = Some("a message larger than the limit".into());
            engine::push(stop);
            return Ok(());
        }
        engine::push(e);
        Ok(())
    }
}
