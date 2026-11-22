"""Mods' network engine (host/broker_net.c, host/broker_net_frame.h; docs/dev/reference/broker-net.md): the frames and messages between the
game and the engine, with every malformed, oversized and out-of-order frame refused; the rules the engine keeps (origins,
addresses only net.lan reaches, redirects joined, the headers and methods a mod may use); the in-process engine refusing
opens it must refuse; and on Linux the engine on a socket pair, which ends the channel at a frame that breaks the rules,
the link through bnet_use_broker to an engine in a child process (the broker's broker_net_serve over a real socket pair)
with the same refusals, and the game's end of that channel, which never blocks on a broker that does not read.

Also longshot/ipc's local endpoints (host/ipc_endpoint.h): the patterns' grammar, matches, where the engine reaches one,
that the engine opens only what this build's system mods declare, and on Linux the engine's local connections to a fake
Unix-socket peer, in-process and through a broker child.

And on Linux that the broker's engine keeps each grant within what the mod's own mod.json declares, read by the broker
itself (host/broker_grants.c): a grant the game made up, for an id no manifest has, is refused.

Game-free, and nothing reaches the network: the link cases are refused before an address is looked up, or look up
localhost alone (which is refused without net.lan).

    python -I tests/test_broker_net.py [--cc gcc]
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import mods_build  # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]


def build(cc, out):
    exe = out / ("broker_net_test" + (".exe" if os.name == "nt" else ""))
    libs = ["-lwinhttp", "-lws2_32"] if os.name == "nt" else ["-lpthread", "-ldl"]
    # (the broker's grants read the mods' mod.json, folders and packages: host/broker_grants.c over the manifest reader and
    # the package reader, mods_build.archive's copy of it and miniz)
    src = out / "src"
    src.mkdir()
    archive = mods_build.archive(ROOT / "host", src)
    subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Werror=implicit-function-declaration", "-D_GNU_SOURCE", "-DBNET_IPC_TEST",
                    "-I", str(src), "-I", str(ROOT / "host"), str(ROOT / "tests/broker_net_test.c"),
                    str(ROOT / "host/broker_net.c"), str(ROOT / "host/broker_grants.c"), str(ROOT / "host/mod_manifest.c"),
                    str(ROOT / "host/mod_json.c")] + archive + ["-o", str(exe)] + libs, check=True)
    return exe


def manifest(id, **more):
    m = {"id": id, "name": "A test mod", "version": "1.0.0", "api": "0.1", "runtime": "js", "entry": "main.js"}
    m.update(more)
    return json.dumps(m)


def mods_folders(root):
    """The mods folder and system_mods/ a broker's engine reads (BNET_TEST_MODS, BNET_TEST_SYSTEM): the mods the link and
    ipc cases grant, and the bound case's (a package, a folder away from its id's place)"""
    mods, system = root / "mods", root / "system_mods"
    folders = {
        "test/one": manifest("test/one", net=["https://api.example.org"]),
        "test/two": manifest("test/two", net=["https://localhost:8443"]),
        "test/net": manifest("test/net", permissions=["net.lan"], net=["https://localhost:1"]),
        "a/b": manifest("test/c", net=["*"], permissions=["net.lan"]),   # (in an owner's folder, not at test/c: not loaded)
        "test/opt": manifest("test/opt", net=["*", "https://localhost:1"], permissions=["net.lan"],
                             optionalPermissions=["net:*"]),
    }
    for rel, text in folders.items():
        (mods / rel).mkdir(parents=True)
        (mods / rel / "mod.json").write_text(text, encoding="utf-8")
    (mods / "test").mkdir(exist_ok=True)
    with zipfile.ZipFile(mods / "pkg.lsmod", "w") as z:
        z.writestr("mod.json", manifest("test/pkg", permissions=["net.lan"], net=["https://localhost:1"]))
        z.writestr("main.js", "")
    (system / "tipc").mkdir(parents=True)
    (system / "tipc" / "mod.json").write_text(manifest("system/tipc", permissions=["ipc"], ipc=[
        "unix:$XDG_RUNTIME_DIR/t-ipc-{0-9}", "unix:$XDG_RUNTIME_DIR/x-ipc-{0-9}", "unix:$TMPDIR/t-ipc-{0-9}"]),
        encoding="utf-8")
    return mods, system


def run(exe, *args, timeout=60, env=None):
    r = subprocess.run([str(exe)] + list(args), capture_output=True, text=True, timeout=timeout, env=env)
    return r.stdout.strip()


# ---- longshot/ipc (host/ipc_endpoint.h): patterns, endpoints, matches, and where the engine reaches one ----
D = "unix:$XDG_RUNTIME_DIR/discord-ipc-"
IPC_PATTERNS = [
    (D + "{0-9}", "ok"),
    ("unix:$XDG_RUNTIME_DIR/app/com.discordapp.Discord/discord-ipc-{0-9}", "ok"),
    ("unix:$TMPDIR/snap.discord/discord-ipc-{0-9}", "ok"),
    ("unix:/tmp/discord-ipc-{0-9}", "ok"),
    ("unix:$HOME/.x/y", "ok"),
    ("pipe:discord-ipc-{0-9}", "ok"),
    ("pipe:a{0-65535}", "ok"),
    ("unix:/a/...", "ok"),
    ("unix:relative/x", "refused"),         # (absolute, or one of the three variables)
    ("unix:$USER/x", "refused"),
    ("unix:$XDG_RUNTIME_DIR", "refused"),   # (the variable, then "/" and more)
    ("unix:$XDG_RUNTIME_DIRx/a", "refused"),
    ("unix:/a//b", "refused"),
    ("unix:/a/", "refused"),
    ("unix:/", "refused"),
    ("unix:/a/../b", "refused"),
    ("unix:/a/./b", "refused"),
    ("unix:/a b", "refused"),
    ("unix:/a\\b", "refused"),
    ("pipe:a/b", "refused"),
    ("pipe:", "refused"),
    ("tcp:127.0.0.1:80", "refused"),
    ("UNIX:/a", "refused"),
    ("pipe:a{01-9}", "refused"),            # (no leading 0)
    ("pipe:a{9-0}", "refused"),
    ("pipe:a{0-65536}", "refused"),
    ("pipe:a{0-9", "refused"),
    ("pipe:a{x-9}", "refused"),
    ("pipe:{0-1}{0-1}{0-1}{0-1}", "ok"),
    ("pipe:{0-1}{0-1}{0-1}{0-1}{0-1}", "refused"),   # (at most 4 ranges)
    ("unix:/" + "a" * 194, "ok"),           # (200 bytes)
    ("unix:/" + "a" * 195, "refused"),
]
IPC_ENDPOINTS = [(D + "0", "ok"), (D + "{0-9}", "refused"), ("pipe:discord-ipc-3", "ok"), ("unix:x", "refused")]
IPC_MATCHES = [
    (D + "{0-9}", D + "3", "1"),
    (D + "{0-9}", D + "10", "0"),
    (D + "{0-9}", D + "03", "0"),           # (written without a leading 0)
    (D + "{0-9}", D, "0"),
    (D + "{0-9}", "unix:$TMPDIR/discord-ipc-3", "0"),
    (D + "{0-9}", "unix:/run/user/1000/discord-ipc-3", "0"),   # (the variable as written, never its value)
    ("pipe:a{1-12}b", "pipe:a12b", "1"),
    ("pipe:a{1-12}b", "pipe:a13b", "0"),
    ("pipe:a{1-12}b", "pipe:a1b", "1"),
    ("pipe:x{0-9}{0-9}", "pipe:x12", "1"),  # (a range tries each length: backtracking)
    ("pipe:x{0-9}{0-9}", "pipe:x1", "0"),
    ("pipe:x{1-20}1", "pipe:x111", "1"),
    ("pipe:x{1-20}1", "pipe:x201", "1"),
    ("pipe:x{1-20}1", "pipe:x21", "1"),
    ("pipe:x{1-20}1", "pipe:x211", "0"),
    ("pipe:a", "pipe:a", "1"),
    ("pipe:a", "pipe:ab", "0"),
    ("bad", "pipe:a", "0"),
]
IPC_WHERE = [   # (endpoint, environment changes, what the engine reaches on Linux)
    ("unix:$XDG_RUNTIME_DIR/a", {"XDG_RUNTIME_DIR": "/run/user/1"}, "ok /run/user/1/a"),
    ("unix:$XDG_RUNTIME_DIR/a", {"XDG_RUNTIME_DIR": "/run/user/1/"}, "ok /run/user/1/a"),
    ("unix:$XDG_RUNTIME_DIR/a", {"XDG_RUNTIME_DIR": None}, "unavailable -"),
    ("unix:$XDG_RUNTIME_DIR/a", {"XDG_RUNTIME_DIR": ""}, "unavailable -"),
    ("unix:$XDG_RUNTIME_DIR/a", {"XDG_RUNTIME_DIR": "rel"}, "unavailable -"),
    ("unix:$TMPDIR/b/c", {"TMPDIR": "/t"}, "ok /t/b/c"),
    ("unix:$HOME/.s", {"HOME": "/home/p"}, "ok /home/p/.s"),
    ("unix:/tmp/a", {}, "ok /tmp/a"),
    ("unix:$XDG_RUNTIME_DIR/a", {"XDG_RUNTIME_DIR": "/" + "r" * 106}, "failed -"),   # (past a socket's 108 bytes)
    ("pipe:a", {}, "unavailable -"),        # (a Windows pipe)
    ("unix:/{0-1}", {}, "failed -"),        # (a pattern, not an endpoint)
]


def system_ipc_patterns():
    """Every system mod's declared "ipc" (assets/modding/system/*/mod.json): what the build's list must hold"""
    import json
    out = []
    for man in sorted((ROOT / "assets" / "modding" / "system").glob("*/mod.json")):
        out += json.loads(man.read_text(encoding="utf-8")).get("ipc", [])
    return out


def first_of(pattern):
    """The endpoint of a pattern with each range at its lower bound"""
    import re
    return re.sub(r"\{(\d+)-\d+\}", lambda m: m.group(1), pattern)


ORIGINS = [
    ("wss://ap.example.org:38281/x", "ok wss://ap.example.org:38281 /x"),
    ("https://API.Example.org:443/a?b", "ok https://api.example.org /a?b"),
    ("HTTPS://a.example", "ok https://a.example"),   # (no rest: the line ends at the origin)
    ("https://a.example#frag", "ok https://a.example #frag"),
    ("https://[::1]:8443/", "ok https://[::1]:8443 /"),
    ("https://xn--bcher-kva.example/", "ok https://xn--bcher-kva.example /"),
    ("ws://a.example", "refused"),                 # (only wss: and https:)
    ("http://a.example", "refused"),
    ("ftp://a.example", "refused"),
    ("https://user@a.example/", "refused"),        # (no userinfo)
    ("https://a.example@b.example/", "refused"),
    ("https://a.example:0/", "refused"),
    ("https://a.example:65536/", "refused"),
    ("https://a.example:/", "refused"),
    ("https://a.example:44x/", "refused"),
    ("https://a..example/", "refused"),
    ("https://-a.example/", "refused"),
    ("https://a.example./", "refused"),
    ("https://a_b.example/", "refused"),
    ("https:///x", "refused"),
    ("https://", "refused"),
    ("https://a.example/a b", "refused"),          # (no spaces or control characters anywhere)
    ("https://a.example\\x", "refused"),
    ("https://bücher.example/", "refused"),     # (an IDN host is written in punycode)
    ("https://[zz::1]/", "refused"),
    ("https://[::1/", "refused"),
]

GRANTED = [
    (["wss://a.example/x", "0", "wss://a.example:443"], "1"),      # (the default port is the same origin)
    (["wss://a.example:443/x", "0", "wss://a.example"], "1"),
    (["wss://A.EXAMPLE/x", "0", "wss://a.example"], "1"),
    (["https://a.example/", "0", "wss://a.example"], "0"),         # (the scheme is part of the origin)
    (["wss://a.example:8443/", "0", "wss://a.example"], "0"),
    (["wss://b.a.example/", "0", "wss://a.example"], "0"),         # (no subdomains)
    (["wss://a.example.evil/", "0", "wss://a.example"], "0"),
    (["wss://a.example/", "0", "wss://a.example/path"], "0"),      # (a granted origin has no path)
    (["wss://a.example/", "0", "not an origin", "wss://a.example"], "1"),
    (["https://anything.example/", "1"], "1"),                     # (net:*)
    (["http://anything.example/", "1"], "0"),                      # (net:* is still wss: and https: only)
    (["wss://a.example/", "0"], "0"),
]

LOCAL = [
    ("8.8.8.8", "0"), ("1.1.1.1", "0"), ("93.184.216.34", "0"),
    ("0.0.0.0", "1"), ("0.1.2.3", "1"), ("10.0.0.1", "1"), ("127.0.0.1", "1"), ("127.255.255.255", "1"),
    ("100.64.0.1", "1"), ("100.127.255.255", "1"), ("100.63.255.255", "0"), ("100.128.0.0", "0"),
    ("169.254.1.1", "1"), ("172.16.0.1", "1"), ("172.31.255.255", "1"), ("172.15.255.255", "0"), ("172.32.0.0", "0"),
    ("192.168.1.1", "1"), ("192.169.0.1", "0"), ("224.0.0.1", "1"), ("239.255.255.255", "1"), ("240.0.0.1", "1"),
    ("255.255.255.255", "1"),
    ("::", "1"), ("::1", "1"), ("fc00::1", "1"), ("fd12:3456::1", "1"), ("fe80::1", "1"), ("febf::1", "1"),
    ("fec0::1", "1"), ("ff02::1", "1"), ("2001:4860:4860::8888", "0"), ("2606:4700::1111", "0"),
    ("::ffff:10.0.0.1", "1"), ("::ffff:8.8.8.8", "0"), ("::ffff:127.0.0.1", "1"),
    ("64:ff9b::192.168.0.1", "1"), ("64:ff9b::8.8.4.4", "0"), ("::127.0.0.1", "1"),
    ("198.18.0.1", "1"), ("198.19.255.255", "1"), ("198.17.255.255", "0"), ("198.20.0.0", "0"),
    ("64:ff9b:1::8.8.8.8", "1"), ("64:ff9b:2::1", "0"),                # (64:ff9b:1::/48: a network's own NAT64)
    ("::ffff:0:10.0.0.1", "1"), ("::ffff:0:8.8.8.8", "0"),              # (IPv4-translated)
]

PEERS = [   # (the address WinHTTP connected to, as text, and net.lan)
    ("8.8.8.8", "0", "0"), ("127.0.0.1", "0", "1"), ("127.0.0.1", "1", "0"), ("[::1]", "0", "1"), ("::1", "1", "0"),
    ("fe80::1%3", "0", "1"), ("[2606:4700::1111]", "0", "0"), ("not an address", "1", "1"), ("", "1", "1"),
]

CLEAN = [   # (text, keep_newlines, what the engine sends: every byte below 0x20 or DEL a space, but \n when kept)
    ("a\\x7fb", "0", "a b"), ("a\\tb", "0", "a b"), ("a\\nb", "0", "a b"), ("a\\nb", "1", "a<0a>b"),
    ("a\\rb\\x01c", "1", "a b c"), ("h\u00e9", "0", "h\u00e9"),
]

HEADER_KEEP = [   # (a response's header line, what the engine keeps)
    ("Content-Type: text/plain\\r\\n", "content-type: text/plain<0a>"),
    ("X-A:\\tb \\t", "x-a: b<0a>"),
    ("X-A: b\\x7f", "x-a: b <0a>"),           # (DEL in a value: a space)
    ("X-A: a\\tb", "x-a: a b<0a>"),           # (a tab in a value: a space)
    ("X\\tA: b", "dropped"),                   # (a tab in a name)
    ("X\\x7fA: b", "dropped"),                 # (DEL in a name)
    ("X A: b", "dropped"),
    (": b", "dropped"),
    ("no colon", "dropped"),
]

RESOLVE = [   # (the pin: the entry is built from the address that was checked)
    (["api.example.org", "443", "93.184.216.34"], "api.example.org:443:93.184.216.34"),
    (["api.example.org", "8443", "2606:4700::1111"], "api.example.org:8443:[2606:4700::1111]"),
    (["127.0.0.1", "443", "127.0.0.1"], "none"),          # (an address already: nothing to pin)
    (["::1", "443", "::1"], "none"),
    (["api.example.org", "443", ""], "none"),
]

REDIRECTS = [   # (url, status, location, method, hop, any, origins...) -> the step
    (["https://a.example/x", "200", "https://a.example/y", "GET", "0", "0", "https://a.example"], "answer"),
    (["https://a.example/x", "302", "", "GET", "0", "0", "https://a.example"], "answer"),
    (["https://a.example/x", "302", "/y", "GET", "0", "0", "https://a.example"], "follow https://a.example/y GET 0"),
    (["https://a.example/x", "302", "/y", "POST", "0", "0", "https://a.example"], "follow https://a.example/y GET 0"),
    (["https://a.example/x", "303", "/y", "PUT", "0", "0", "https://a.example"], "follow https://a.example/y GET 0"),
    (["https://a.example/x", "307", "/y", "POST", "0", "0", "https://a.example"], "follow https://a.example/y POST 1"),
    (["https://a.example/x", "308", "/y", "PUT", "0", "0", "https://a.example"], "follow https://a.example/y PUT 1"),
    (["https://a.example/x", "301", "/y", "HEAD", "0", "0", "https://a.example"], "follow https://a.example/y HEAD 0"),
    (["https://a.example/x", "302", "https://b.example/", "GET", "0", "0", "https://a.example"], "refused"),   # (not granted)
    (["https://a.example/x", "302", "https://b.example/", "GET", "0", "0", "https://a.example", "https://b.example"],
     "follow https://b.example/ GET 0"),
    (["https://a.example/x", "302", "https://b.example/", "GET", "0", "1"], "follow https://b.example/ GET 0"),   # (net:*)
    (["https://a.example/x", "302", "http://a.example/", "GET", "0", "1"], "refused"),     # (never down to http)
    (["https://a.example/x", "302", "wss://a.example/", "GET", "0", "1"], "refused"),
    (["https://a.example/x", "302", "/y", "GET", "4", "0", "https://a.example"], "follow https://a.example/y GET 0"),
    (["https://a.example/x", "302", "/y", "GET", "5", "0", "https://a.example"], "refused"),   # (the sixth)
]

SENDCAP = [("0", str(2 << 20), "1"), ("0", str((2 << 20) + 1), "0"), (str(2 << 20), "1", "0"), (str((2 << 20) - 1), "1", "1")]
ROLL = [(["1000", "1999", "5", "6"], "1000 5 6"), (["1000", "2000", "5", "6"], "2000 0 0"), (["0", "5000", "1", "1"], "5000 0 0")]

HOPS = [   # (bnet_hop_check; nothing here reaches the network: refused before a lookup, or localhost)
    (["https://other.example/", "0", "0", "0", "https://a.example"], "refused -"),
    (["wss://a.example/", "0", "1", "0"], "refused -"),                 # (a fetch to a wss: URL)
    (["https://a.example/", "1", "1", "0"], "refused -"),               # (a WebSocket to an https: URL)
    (["https://localhost:8443/", "0", "0", "0", "https://localhost:8443"], "address -"),
    (["https://127.0.0.1:8443/", "0", "0", "0", "https://127.0.0.1:8443"], "address -"),
    (["https://127.0.0.1:8443/", "0", "0", "1", "https://127.0.0.1:8443"], "ok 127.0.0.1"),
    (["https://[::1]:8443/", "0", "1", "1"], "ok ::1"),
]

JOIN = [
    ("https://a.example/p/q?x", "/r", "https://a.example/r"),
    ("https://a.example/p/q?x", "s", "https://a.example/p/s"),
    ("https://a.example/p/q?x", "//b.example/t", "https://b.example/t"),
    ("https://a.example/p/q?x", "https://c.example/", "https://c.example/"),
    ("https://a.example/p/q?x", "?y", "https://a.example/p/q?y"),
    ("https://a.example", "r", "https://a.example/r"),
    ("https://a.example?z", "r", "https://a.example/r"),
    ("https://a.example/p/", "http://d.example/", "http://d.example/"),   # (joined; the engine refuses it after)
]

HEADERS = [
    ("x-a: 1\\nx-b: 2", "ok"),
    ("Accept: application/json\\n", "ok"),
    ("authorization: Bearer abc", "ok"),
    ("host: evil.example", "refused"),
    ("Content-Length: 3", "refused"),
    ("transfer-encoding: chunked", "refused"),
    ("connection: close", "refused"),
    ("upgrade: h2c", "refused"),
    ("sec-websocket-key: abc", "refused"),
    ("proxy-authorization: abc", "refused"),
    ("x-a 1", "refused"),
    ("bad name: 1", "refused"),
    (": 1", "refused"),
    ("x-a: 1\\r", "refused"),
]

METHODS = [("GET", "0", "1"), ("GET", "1", "0"), ("HEAD", "1", "0"), ("POST", "1", "1"), ("PUT", "0", "1"),
           ("PATCH", "1", "1"), ("DELETE", "0", "1"), ("get", "0", "0"), ("", "0", "1"), ("", "1", "0"),
           ("TRACE", "0", "0"), ("CONNECT", "0", "0")]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--cc", default=os.environ.get("CC", "cc"))
    args = ap.parse_args(argv)
    failures = []

    def check(what, got, want):
        if got != want:
            failures.append("%s: got %r, want %r" % (what, got, want))

    with tempfile.TemporaryDirectory() as tmp:
        exe = build(args.cc, Path(tmp))
        mods, system = mods_folders(Path(tmp))
        os.environ["BNET_TEST_MODS"], os.environ["BNET_TEST_SYSTEM"] = str(mods), str(system)
        out = run(exe, "codec")
        if not out.startswith("codec ok"):
            failures.append("codec:\n  " + out.replace("\n", "\n  "))
        for url, want in ORIGINS:
            check("origin %s" % url, run(exe, "origin", url), want)
        for a, want in GRANTED:
            check("granted %s" % " ".join(a), run(exe, "granted", *a), want)
        for addr, want in LOCAL:
            check("local %s" % addr, run(exe, "local", addr), want)
        for base, loc, want in JOIN:
            check("join %s + %s" % (base, loc), run(exe, "join", base, loc), want)
        for text, want in HEADERS:
            check("headers %s" % text, run(exe, "headers", text).split(" ")[0], want)
        for method, body, want in METHODS:
            check("method %r with body %s" % (method, body), run(exe, "method", method, body), want)
        for addr, lan, want in PEERS:
            check("peer %r lan %s" % (addr, lan), run(exe, "peer", addr, lan), want)
        for text, keep, want in CLEAN:
            check("clean %r" % text, run(exe, "clean", text, keep), want)
        for line, want in HEADER_KEEP:
            check("header %r" % line, run(exe, "header", line), want)
        for a, want in RESOLVE:
            check("resolve %s" % " ".join(a), run(exe, "resolve", *a), want)
        for a, want in REDIRECTS:
            check("redirect %s" % " ".join(a), run(exe, "redirect", *a), want)
        for used, n, want in SENDCAP:
            check("sendcap %s + %s" % (used, n), run(exe, "sendcap", used, n), want)
        for a, want in ROLL:
            check("roll %s" % " ".join(a), run(exe, "roll", *a), want)
        for a, want in HOPS:
            check("hop %s" % " ".join(a), run(exe, "hop", *a), want)

        for p, want in IPC_PATTERNS:
            check("ipc pattern %s" % p, run(exe, "pattern", p).split(" ")[0], want)
        for e, want in IPC_ENDPOINTS:
            check("ipc endpoint %s" % e, run(exe, "endpoint", e), want)
        for p, e, want in IPC_MATCHES:
            check("ipc match %s %s" % (p, e), run(exe, "match", p, e), want)
        if sys.platform.startswith("linux"):
            for e, changes, want in IPC_WHERE:
                env = dict(os.environ)
                for k, v in changes.items():
                    if v is None:
                        env.pop(k, None)
                    else:
                        env[k] = v
                check("ipc where %s %r" % (e, changes), run(exe, "where", e, env=env), want)
        declared = system_ipc_patterns()
        for p in declared:   # (the build's list is the system mods' own, and nothing else)
            check("ipc allowed %s" % p, run(exe, "allowed", first_of(p)), "1")
        for e in ("unix:/etc/passwd", "unix:$XDG_RUNTIME_DIR/bus", "unix:$HOME/.ssh/agent", "pipe:openssh-ssh-agent"):
            if not any(run(exe, "match", p, e) == "1" for p in declared):
                check("ipc allowed %s" % e, run(exe, "allowed", e), "0")

        if sys.platform.startswith("linux"):
            # The engine's local connections to a fake peer, in-process and through a "broker" child; the socket in a
            # short folder under /tmp (a socket's path is at most 108 bytes: the queue's TMPDIR is longer)
            for case in ("ipc", "ipcbroker"):
                short = tempfile.mkdtemp(prefix="lsi", dir="/tmp")
                try:
                    env = dict(os.environ, XDG_RUNTIME_DIR=short)
                    out = run(exe, case, short, env=env, timeout=120)
                    if not out.splitlines() or not out.splitlines()[-1].startswith("ipc ok"):
                        failures.append("%s:\n  %s" % (case, out.replace("\n", "\n  ")))
                finally:
                    import shutil
                    shutil.rmtree(short, ignore_errors=True)

            # The broker's engine keeps each grant within what the mod's own mod.json declares, which it reads itself
            # (host/broker_grants.c): a grant the game made up for an id no manifest has is refused, whatever it holds
            short = tempfile.mkdtemp(prefix="lsb", dir="/tmp")
            try:
                env = dict(os.environ, XDG_RUNTIME_DIR=short)
                got = dict(l.split(" ")[1:3] for l in run(exe, "bound", short, env=env, timeout=120).splitlines()
                           if l.startswith("bound ") and len(l.split(" ")) == 3)
                tls = run(exe, "link") != "unavailable"   # (no TLS library: a fetch is "unavailable" before any grant)
                tried = "failed" if tls else "unavailable"   # (let through: tried, and nobody answers)
                refused = "refused" if tls else "unavailable"
                want = {"made-up-any": refused, "made-up-ipc": "refused", "declared": tried, "wider": refused,
                        "package": tried, "misplaced": refused, "system-ipc": "failed", "player-ipc": "refused",
                        "late": tried, "optional-any": refused, "required-beside-optional": tried}
                for case, result in want.items():
                    if got.get(case) != result:
                        failures.append("bound %s: want %s, got %s" % (case, result, got.get(case)))
            finally:
                import shutil
                shutil.rmtree(short, ignore_errors=True)

        def link_answers(what, lines, available):
            refused = {10: "refused", 11: "refused", 12: "refused", 13: "refused", 14: "refused", 15: "address"}
            want = refused if available else {conn: "unavailable" for conn in refused}
            for conn, result in want.items():
                mine = [l for l in lines if " conn %d " % conn in l]
                kinds = [l.split(" ")[1] for l in mine]
                if kinds != ["1", "3"]:
                    failures.append("%s conn %d: want one OPENED then one CLOSED, got %r" % (what, conn, mine))
                for l in mine:
                    if " result %s " % result not in l:
                        failures.append("%s conn %d: want %s, got %r" % (what, conn, result, l))
            if "done 6" not in lines:
                failures.append("%s: not every open was answered: %r" % (what, lines))

        out = run(exe, "link")
        if out == "unavailable":
            print("broker_net: no engine on this system (no libcurl with wss): the link cases are skipped")
        else:
            link_answers("link", out.splitlines(), True)

        if sys.platform.startswith("linux"):
            # The engine in another process, reached the way the game reaches the broker's: bnet_use_broker routes every
            # link; with no broker running there is no link (never the in-process engine), and with one the engine in the
            # child answers each open, then ends with the link
            lines = run(exe, "broker").splitlines()
            available = "available 1" in lines
            if "no-broker none 0 0" not in lines:
                failures.append("broker: with no broker running, want no link, no engine and no channel asked: %r" % lines)
            if "child 1" not in lines:
                failures.append("broker: the link did not go to the child: %r" % lines)
            link_answers("broker", lines, available)
            if "child-ended yes" not in lines:
                failures.append("broker: the child's engine did not end with its link: %r" % lines)

            # The game's end never waits for a broker: kept up to 16 MiB, then the link dies; what was kept arrives
            lines = run(exe, "nowait").splitlines()
            first = lines[0].split() if lines else []
            if len(first) != 6 or not (10 <= int(first[1]) <= 17) or int(first[3]) > 3000 or first[5] != "-1":
                failures.append("nowait: want 10 to 17 messages of 1 MiB kept at once, then a dead link: %r" % lines)
            if lines[1:] != ["late sent 3 messages 4 whole 1"]:
                failures.append("nowait: what was kept must reach a broker that reads late, whole and in order: %r" % lines)

        if sys.platform.startswith("linux"):
            out = run(exe, "strict").splitlines()
            if len(out) != 2 or not out[0].startswith("hello 3 ") or out[1] != "closed":
                failures.append("strict: want a HELLO answered, then the channel closed at a bad frame: %r" % out)

            # One connection's unreadable message fails that connection, never the link
            out = run(exe, "lenient").splitlines()
            want = ["event 3 conn 5 result failed", "event 3 conn 6 result failed", "event 1 conn 7 result ok",
                    "event 1 conn 8 result ok", "then 0", "close-sent 5", "close-sent 6", "reason [a  b"]
            got = [" ".join(l.split(" ")[:6]) if l.startswith("event") else l for l in out]
            if got != want:
                failures.append("lenient: want %r, got %r" % (want, out))

            # A fetch stuck in its TLS handshake: a grant change closes it; closing the link does not wait for it
            out = run(exe, "blocked", timeout=60).splitlines()
            if out != ["unavailable"]:
                d = dict(l.split(" ", 1) for l in out if " " in l)
                if d.get("regrant") != "refused":
                    failures.append("blocked: a grant change must close a connection it no longer covers: %r" % out)
                if not d.get("close_ms", "").isdigit() or int(d["close_ms"]) > 100:
                    failures.append("blocked: bnet_link_close must return at once, not wait for a stuck connection: %r" % out)
                if d.get("reopen") != "ok":
                    failures.append("blocked: a link must open again after one was closed: %r" % out)
                if d.get("shutdown") not in ("0", "1"):
                    failures.append("blocked: bnet_shutdown did not answer: %r" % out)

    for f in failures:
        print("FAIL: " + f)
    if failures:
        return 1
    print("broker_net: %d origins, %d grants, %d addresses, %d joins, %d headers, %d methods, %d redirects, %d hops, %d ipc "
          "patterns, %d ipc matches, the codec, the link, the local connections" % (
              len(ORIGINS), len(GRANTED), len(LOCAL), len(JOIN), len(HEADERS), len(METHODS), len(REDIRECTS), len(HOPS),
              len(IPC_PATTERNS), len(IPC_MATCHES)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
