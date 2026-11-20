# Mods' network engine

How script mods reach the network (the Modding API spec, sections 9.4 and 12.7). For contributors; mod authors want
[the `longshot/net` guide](../../modding/net.md). The code is `host/broker_net.c` (the engine and the game's link to it),
`host/broker_net.h` (what the game calls) and `host/broker_net_frame.h` (the messages, plain C); the game's side of
`longshot/net` (the mods' grants, limits and promises) is `host/modapi/net.c`. `tests/test_broker_net.py` checks the
messages and the rules.

## What runs where

The engine is the only code that opens a socket for a mod. It reads the game's messages on one thread, keeps each mod's
grant, and runs each connection on a thread of its own, which does the connection's I/O and sends its events back.

| Where | When | How the game reaches it |
|---|---|---|
| A thread of the game process (`bnet_link_open`'s in-process engine) | On this branch, and later whenever no broker runs and the game is not confined | Two in-memory queues of frames |
| The network broker (`host/broker.c`, branch `mods/sandbox`) | After the two branches join, whenever the game is confined | A `SOCK_SEQPACKET` socket pair of its own (`broker_net_serve`, `bnet_link_from_fd`) |

Both carry the same frames, so the in-process engine runs the codec and its checks in the same way the broker will.
The engine starts only when a link is opened (`host/modapi/net.c` opens it when a mod first uses the network), so a game
with no network mod starts no thread. `bnet_available()` only loads libcurl and looks its functions up; libcurl's
protocols are checked and libcurl initialised (and with it its TLS library) at the first `bnet_link_open`.

**The link's life.** `bnet_link_close` returns at once: it marks the link closed and lets go of it. The engine sees that
at its next look, closes every connection, waits for their threads on its own thread, and frees itself; nothing waits on
the game's thread, even for a connection stuck in a TLS handshake. A link can be opened again after one was closed or
died. `bnet_poll` says -1 once the link is dead (the engine gone, or a frame that broke the framing), and every call after
it says -1 too: close that link and open another. At the process's exit, after the last close, `bnet_shutdown()` tells
every engine still running to stop and waits at most 2 s for their threads (it never cleans libcurl up, since a thread
may still hold it); the host calls it once.

## The messages

A frame is framed like the broker's: an 8-byte header (`u16` type, `u16` flags that must be 0, `u32` payload length,
little-endian), then at most 16 KiB of payload. The payload starts with `u32 conn` (the connection the message is about;
0 for the link's own messages) and `u8 chunk` (`FIRST` = 1 on a message's first frame, `LAST` = 2 on its last), then the
next piece of the message. A message of up to 1 MiB (a WebSocket message, a body) travels as many frames; one connection
has one message in progress at a time.

The net channel is a channel of its own, so its types have a space of their own, and either side may send at any time.
`str` is a `u32` length and that many bytes.

| Type | From | conn | Fields |
|---|---|---|---|
| 1 `HELLO` | game | 0 | `u32` version (1) |
| 2 `GRANT` | game | 0 | `u32` mod, `u8` any (`net:*`), `u8` lan (`net.lan`), `u16` n, n × `str` origin (at most 64, 300 bytes each). Replaces what the mod had; nothing granted means its connections close |
| 3 `OPEN` | game | the new connection | `u32` mod, `u8` kind (0 fetch, 1 WebSocket), `u32` timeout in ms (at most 120 s), `str` url, `str` method (fetch only), `str` protocols (WebSocket), `str` headers (`name: value\n` lines, at most 16 KiB), `str` body (fetch only, at most 1 MiB) |
| 4 `SEND` | game | a WebSocket | `u8` binary, `str` data (at most 1 MiB; text must be UTF-8) |
| 5 `CLOSE` | game | a connection | `u16` code, `str` reason (at most 123 bytes) |
| 17 `HELLO_R` | engine | 0 | `u32` version, `u8` available (the engine has TLS here) |
| 18 `OPENED` | engine | the connection | `i32` result, `u16` status (a fetch's HTTP status), `str` url (after redirects), `str` protocol (WebSocket), `str` headers (a fetch's response, names in lower case, at most 16 KiB) |
| 19 `DATA` | engine | the connection | `u8` binary, `str` data: a WebSocket message, or a fetch's whole body once |
| 20 `CLOSED` | engine | the connection | `i32` result, `u16` code (a WebSocket's close code, 1006 when it was not closed cleanly), `str` reason (the close reason, or what failed) |

Every `OPEN` is answered by exactly one `OPENED` and then exactly one `CLOSED`, whether it was refused, failed or
worked. A fetch that works sends `OPENED`, one `DATA` with the body, then `CLOSED` with result 0.

Results are `BNET_E_*` in `host/broker_net.h`, and `NetError`'s `reason` in the script: `refused`, `address`, `redirect`,
`failed`, `timeout`, `limit`, `unavailable`.

**Strict reading.** A frame that is short, too long, of the other side's type or an unknown one, with flags set, with
conn 0 where a connection is named (or the other way round), out of order (a piece with no `FIRST`, a second `FIRST`, a
frame of another type mid-message) or past its message type's size ends the link: the side that reads it answers nothing
more and closes the channel, as the broker does with its own frames. So does a link message (`HELLO`, `GRANT`,
`HELLO_R`) whose fields break their limits.

**One connection's bad message fails that connection, not the link.** A connection's message whose fields break their
limits or leave bytes over ends only that connection: the engine closes it (a WebSocket with 1002) or refuses the open;
the game's side gives a `CLOSED` with `failed` for it, tells the engine to close it, and drops whatever else comes for it
until the engine's own `CLOSED`. An `OPEN` for a connection number still in use fails that connection.

**What each side sends, the other reads.** The engine cleans every text it sends to what the game's reader takes: header
names that are not tokens are dropped, and in header values, the protocol, the URL and a close reason each control
character and DEL becomes a space (`bnet_clean`, `bnet_header_keep`). The game's side does the same for a close reason
(`bnet_close`) and origins, and refuses to send an open whose URL, method, protocols or headers hold a control
character.

## The rules the engine keeps

The engine checks these itself, whatever the game asked: a game whose script runtime was taken over can ask anything,
and is refused the same way.

- **Origins.** A URL is `wss://` or `https://`, a host of letters, digits, `-` and `.` (an IDN in punycode) or a
  bracketed IPv6 literal, an optional port, no userinfo, and no space, control character, backslash or byte outside
  ASCII anywhere. Its origin is the scheme and host in lower case with the port, and port 443 dropped. A WebSocket goes
  to a `wss:` URL and a fetch to an `https:` one. The origin must be one the mod was granted, exactly (no subdomains),
  or the mod holds `net:*`.
- **Addresses.** The host is resolved once per connection. If any of its addresses is one only `net.lan` reaches
  (loopback, private, the shared address space 100.64/10, link-local, unspecified, multicast and reserved, IPv6 unique
  local, link-local and site-local, and an IPv4 address inside IPv6 by the IPv4 rule), the connection is refused with
  `address` unless the mod holds `net.lan`. The ranges also hold 198.18/15, 64:ff9b:1::/48 (a network's own NAT64) and
  the IPv4-translated ::ffff:0:a.b.c.d. A home network on global IPv6 addresses cannot be told from the internet: the rule
  does not cover it. On Linux the connection then goes to the address that was checked (pinned with
  `CURLOPT_RESOLVE`, `bnet_resolve_entry`), so a second lookup cannot answer differently. On Windows WinHTTP resolves the
  host itself, so the engine checks the address WinHTTP connected to, in its `CONNECTED_TO_SERVER` status callback, and
  closes the request there, before the TLS handshake and before anything is sent, when it is one the rule refuses
  (`bnet_peer_refused`).
- **Redirects.** A fetch follows at most 5, by hand: each new URL is joined to the last and checked against the grant as
  it is then (`bnet_redirect_step`; a refused one ends the fetch with `redirect`), and every hop, the first included,
  goes through the same check of the grant, the lookup and the address rule (`bnet_hop_check`). 301 and 302 (for anything but HEAD) and
  303 become a GET with no body; 307 and 308 keep the method and the body.
- **Requests.** The method is GET, HEAD, POST, PUT, PATCH or DELETE, and a GET or HEAD has no body. A mod's headers
  are `name: value` with a token name and no control character, and none of the network's own: `host`,
  `content-length`, `transfer-encoding`, `connection`, `upgrade`, `te`, `trailer`, `expect`, `keep-alive`, `proxy-*`,
  `sec-websocket-*`. No cookies are kept.
- **No proxy.** Neither engine uses a proxy, from the environment or the system's settings: a proxy would resolve the
  host itself, past the address rule. A player behind a proxy that is the only way out has no mods' network.
- **Limits, per mod** (`host/broker_net.h`): 8 connections (sockets and fetches in flight together; the ninth is
  refused with `limit`), 1 MiB a message or body (a larger one received closes the WebSocket with 1009, or ends the
  fetch, with `limit`), 1 MiB a second each way. Receiving is paced: past the second's budget the engine stops reading
  the mod's sockets until the next second. Sending is refused by the game's side first (`LimitError`); the engine also
  counts, and closes a WebSocket with `limit` past twice the rate in its own second (`bnet_send_allowed`), or past 4 MiB
  of messages waiting.
- **Grants change.** A `GRANT` replaces what the mod had, and every connection of the mod the new grant does not cover
  is closed with `refused` (a WebSocket with 1008), whatever it is doing.
- **Close frames.** The engine sends a WebSocket's messages whole, on the connection's own thread, and its close frame
  only between them; a message that could be sent only in part ends the connection with no close frame.
- **Text.** A WebSocket text message is UTF-8 both ways; one from the server that is not is closed with 1007.

## Linux: libcurl

The engine loads the system's libcurl at run time (`dlopen("libcurl.so.4")`, then `libcurl-gnutls.so.4`), so the game
has no build-time dependency and no TLS library of its own. It declares the handful of functions and option numbers it
uses itself, checked against curl's headers. `bnet_available()` is true when libcurl loads, has every function, and lists
both `https` and `wss` among its protocols (WebSockets came in 7.86 and were experimental until 8.11; a libcurl built
without them makes the network unavailable rather than half there). A fetch is one `curl_easy_perform` a hop; a
WebSocket uses `CURLOPT_CONNECT_ONLY = 2`, then polls its socket and calls `curl_ws_recv` and `curl_ws_send`, joining a
message's fragments. libcurl answers pings itself. libcurl reads no `.curlrc`; the engine sets no cookie file, no
proxy, `CURLOPT_PROTOCOLS_STR` to the one protocol, and no signals.

## Windows: WinHTTP

WinHTTP (already on the game's link) makes both: a fetch with redirects and cookies switched off, a WebSocket with
`WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET` and the `WinHttpWebSocket*` functions, which the engine looks up at run time so the
game still starts where they are missing. A WebSocket has two threads, since WinHTTP's receive waits: one receives, the
other sends and closes. Once upgraded, a WebSocket's receive has no timeout (an idle socket stays open; WinHTTP's
keepalive pings it). `getaddrinfo` (ws2_32, on the Windows link for this) checks the host's addresses before WinHTTP
connects, and the status callback checks the one it connected to.

## Joining the sandbox branch

When `mods/sandbox` and this branch join:

1. `host/broker_frame.h`: a request type `BROKER_NET_CHANNEL` (the next number, 7), with no payload, answered with a new
   socket pair's end beside the reply (`SCM_RIGHTS`), as `BROKER_CHANNEL` is. At most one at a time for the game.
   `BROKER_TYPE_LAST` moves to it, and `tests/test_broker_frame.py` gets the new type.
2. `host/broker.c`'s `serve()`: for `BROKER_NET_CHANNEL`, make a `socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC)`,
   hand one end to the game, and run `broker_net_serve(<the other end>)` on a thread of its own. It returns when the
   game closes the channel; the broker's poll loop is not involved. The broker links `host/broker_net.c` (it is part of
   the same executable already) and loads libcurl only when the first net channel is asked for, so a broker with no
   network mod does not load it.
3. `host/broker.h`: `int hos_broker_net_channel(void)`, the game's call for it (the channel's fd, -1 none).
4. `bnet_link_open` in `host/broker_net.c`: when `hos_broker_running()`, `bnet_link_from_fd(hos_broker_net_channel())`;
   else, when the game is confined (`hos_sandbox_*` says so), `NULL`, which `host/modapi/net.c` reports as
   `unavailable`: a confined game never falls back to the in-process engine, which could not connect anyway. Only an
   unconfined game (no script mod on the sandbox's rule, `HOS_SANDBOX=0`, or Windows until it has a broker) runs the
   in-process engine.
5. The sandbox's rules stay as they are: the confined game makes no socket but `AF_UNIX`, and the net channel is a
   socket pair it was handed. The broker is not confined, and the engine's own checks (origins, addresses, limits) are
   what bound a mod there.
6. The game's side of the channel sends with a blocking `send`: a broker that stops reading would stall the game's main
   thread. Before the join this cannot happen (the in-process queues never block the game); with the broker, give the
   game's end a send queue of its own or a non-blocking socket that keeps what it could not send.
7. `docs/sandbox.md`'s broker section names the network, and this page's table moves the broker row to "now".

## Not verified here

Nothing in this engine has run against a server from this branch: the checks are game-free and reach no network (the
stuck-handshake check talks to a listener on 127.0.0.1 that never answers). What only a run would confirm: libcurl's
WebSocket calls across its versions (`curl_ws_send` on `CURLE_AGAIN`, `CURLWS_CONT` and `bytesleft` at a message's end,
and whether `CURLOPT_TIMEOUT_MS` bounds only the handshake in `CONNECT_ONLY` mode); whether loading libcurl (its
constructors) already initialises its TLS library; WinHTTP's WebSocket upgrade and close, closing a request from inside
its `CONNECTED_TO_SERVER` callback, and an infinite receive timeout on a WebSocket handle; and the receive pacing under a
fast server.
