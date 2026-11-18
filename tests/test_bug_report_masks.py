"""The Insert menu's Bug report names no address, hardware address, PC or secret (gpu/vk/vk_bug_report.cpp, Masks).

gpu/vk/vk_bug_report.cpp is compiled alone, with AddressSanitizer and UBSan where the compiler has them, with a driver that applies
Masks to lines and writes reports from a made-up game folder in a made-up home folder. Checked:

- every kind: IPv4 in loopback, lan, tailscale (100.64.0.0/10), hamachi (25/8), radmin (26/8) and public, with the edges of each range;
  IPv6 loopback, link-local, unique-local, tailscale, hamachi and public; an IPv4 address written as IPv6 has the IPv4 address's word;
  0.0.0.0, 255.255.255.255, "::", numbers over 255, versions (v1.2.3.4, 10.0.26200.0, 1.2.3.4.5), times and C++ scopes stay; the port after
  an address stays; the same address (in any case or form) is the same word and the words are numbered by first appearance per kind;
- hardware addresses in the three forms, and only when whole;
- a password, secret or token a line sets (as an option, on a command line, in an environment on one line) is "(removed)", one that sets
  nothing stays; a name that only has the word inside it (Item_Token_Gold, max_tokens: letters follow the word) keeps a plain count of up
  to three digits (the cheats inventory probe's `Item_Token_Gerudo=0 Item_Token_Gold=0`) and nothing else, and a name that ends in the word
  (token, access_token, coop_secret) never keeps its value; a bearer or basic credential after "Bearer " or "Basic " (an Authorization header)
  is removed and a plain sentence with the word is not touched; an invite code and a room's
  secret are removed by their shape, an e-mail address and the words that say what a secret looks like are not touched; the lines the
  co-op log really has are untouched;
- the user's name (five letters or more) and the PC's (four or more) as whole words, neither when it is a common word, the longer name first;
- against an independent implementation (the original regular expressions, in Python's re and ipaddress): 20,000 lines made of addresses
  in every notation, versions, times, hardware addresses, words and marks give the same text;
- 100,000 random lines and long ones under the sanitizers: no overrun;
- a report: both logs of a made-up run with a hosting game's lines in them hold no address, hardware address, PC name, user name or
  secret afterwards; the same address is the same word in both logs; the first sign of trouble named in report.txt is masked too;
  report.txt says how the addresses are written; 20 MB of address-dense log is copied in time;
- the switches: HOS_COOP_INVITE, the variable that holds a whole invite code, is listed by its name and never by its value.

python -I -B tests/test_bug_report_masks.py [--cxx g++]
"""
import argparse
import ipaddress
import os
import random
import re
import subprocess
import tempfile
import time
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

DRIVER = r'''#include "vk_bug_report.h"
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
using namespace mkwvk::bug_report;

static std::string unescape(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            const char c = s[++i];
            out += c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c == '0' ? '\0' : c;
        } else {
            out += s[i];
        }
    }
    return out;
}
static std::string escape(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c == 0) out += "\\0";
        else out += (char)c;
    }
    return out;
}
static void say(const char* line) { std::printf("LOG %s\n", line); }

// "masks": U <tab> user <tab> pc starts a Masks; M <tab> line gives the masked line (escaped as \n \r \t \0 \\)
// "report": a report from the folders on the command line
int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "masks") {
        Masks* masks = new Masks("", "");
        std::string line;
        while (std::getline(std::cin, line)) {
            if (line.size() > 1 && line[0] == 'U') {
                const size_t a = line.find('\t', 2);
                delete masks;
                masks = new Masks(unescape(line.substr(2, a - 2)), unescape(line.substr(a + 1)));
            } else if (line.size() > 1 && line[0] == 'M') {
                const std::string once = masks->apply(unescape(line.substr(2)));
                std::printf("%s\n", escape(once).c_str());
            } else {
                delete masks;
                return 2;
            }
        }
        delete masks;
        return 0;
    }
    if (argc < 8) return 2;
    Inputs in;
    in.version = "v2.1.0";
    in.gpu = "NVIDIA GeForce RTX 4090, NVIDIA 580.95.05";
    in.system = "13th Gen Intel(R) Core(TM) i9-13900K (32 threads), 94 GB, Arch Linux (Linux 7.2.15)";
    in.env = {"HOS_HEADLESS=1", "HOS_COOP_INVITE=H7K3WM-BCDFGH-234567-4477@relay.example.org:24680", "HOS_COOP_ROOM=H7K3WM-BCDFGH-234567",
              "HOS_COOP_STUN=stun.example.org:3478", "RX_VK_SCALE=1.5", "HOS_COOP_INVITE_SHORT=1"};
    in.game_dir = argv[2];
    in.current_log = argv[3];
    in.home = argv[4];
    in.user = argv[5];
    in.pc = argv[6];
    in.windows = std::string(argv[7]) == "1";
    in.now = 1789000000;
    in.log = say;
    in.picture_wait_ms = 100;
    std::printf("FOLDER %s\n", write(in).c_str());
    return 0;
}
'''

# ---- the original regular expressions (daurosk/oot-remake-multiplayer tools/release/kit/scripts/log-mask.ps1, a file with no notice of its
# own: his project is licensed under the GPL version 3 (its LICENSE file) and its other files are marked GPL-3.0-or-later; used with his
# permission), in Python's re, as the independent implementation the C++ scanners are compared with


def kind4(a):
    o = [int(x) for x in a.split(".")]
    if any(x > 255 for x in o) or a in ("0.0.0.0", "255.255.255.255"):
        return ""
    if o[0] == 127:
        return "loopback"
    if o[0] == 10 or (o[0] == 172 and 16 <= o[1] <= 31) or (o[0] == 192 and o[1] == 168) or (o[0] == 169 and o[1] == 254):
        return "lan"
    if o[0] == 100 and 64 <= o[1] <= 127:
        return "tailscale"
    if o[0] == 25:
        return "hamachi"
    if o[0] == 26:
        return "radmin"
    return "public"


def kind6(ip):
    b = ip.packed
    if sum(b) == 0:
        return ""
    if ip.is_loopback:
        return "loopback"
    if b[0] == 0xfe and (b[1] & 0xc0) == 0x80:
        return "lan"
    if b[:6] == bytes([0xfd, 0x7a, 0x11, 0x5c, 0xa1, 0xe0]):
        return "tailscale"
    if (b[0] & 0xfe) == 0xfc:
        return "lan"
    if b[:4] == bytes([0x26, 0x20, 0x00, 0x9b]) and sum(b[4:12]) == 0:
        return "hamachi"
    return "public"


class Oracle:
    MAC1 = re.compile(r"(?<![0-9A-Fa-f:-])(?:[0-9A-Fa-f]{2}([:-]))(?:[0-9A-Fa-f]{2}\1){4}[0-9A-Fa-f]{2}(?![0-9A-Fa-f:-])")
    MAC2 = re.compile(r"(?<![\w.])[0-9A-Fa-f]{4}\.[0-9A-Fa-f]{4}\.[0-9A-Fa-f]{4}(?![\w.])")
    # (IPv6: the run of hex digits, ':' and '.' at a place, read by Python's ipaddress; the original's pattern cannot match seven groups
    # and a "::" at the end, which is an address)
    V6 = re.compile(r"(?<![\w:.])[0-9A-Fa-f:][0-9A-Fa-f:.]*")
    ZONE = re.compile(r"%[\w.-]+")
    V4 = re.compile(r"(?<![\d.vV])\d{1,3}(?:\.\d{1,3}){3}(?![\d]|\.\d)")

    def __init__(self):
        self.tags, self.counts = {}, {}

    def tag(self, kind, key):
        key = key.lower()
        if key not in self.tags:
            self.counts[kind] = self.counts.get(kind, 0) + 1
            self.tags[key] = "<%s-%d>" % (kind, self.counts[kind])
        return self.tags[key]

    def v6(self, text, i):
        """(the word or the text itself for an address that stays, where it ends), or None when there is no IPv6 address at i"""
        m = self.V6.match(text, i)
        if not m:
            return None
        run = m.group(0).rstrip(".")

        def parse(r):
            if r.count(":") < 2:
                return None
            try:
                return ipaddress.IPv6Address(r)
            except ValueError:
                return None
        ip = parse(run)
        if ip is None and run.endswith(":"):
            run = run.rstrip(":")
            ip = parse(run)
        if ip is None:
            return None
        end = i + len(run)
        z = self.ZONE.match(text, end)
        if z:
            end = z.end()
        if end < len(text) and re.match(r"\w", text[end]):
            return None
        kind = kind6(ip)
        if not kind:
            return text[i:end], end
        if ip.ipv4_mapped is not None:
            v4 = str(ip.ipv4_mapped)
            k4 = kind4(v4)
            return (self.tag(k4, v4) if k4 else text[i:end]), end
        return self.tag(kind, str(ip)), end

    def apply(self, text):
        """Hardware addresses first, then the line left to right: at each place an IPv6 address, else an IPv4 address (the original does
        all IPv6 and then all IPv4: the same words, numbered by their order in the line here)."""
        text = self.MAC1.sub("<mac>", text)
        text = self.MAC2.sub("<mac>", text)
        out, i = [], 0
        while i < len(text):
            hit = self.v6(text, i)
            if hit is not None:
                out.append(hit[0])
                i = hit[1]
                continue
            m = self.V4.match(text, i)
            if m:
                kind = kind4(m.group(0))
                out.append(self.tag(kind, ".".join(str(int(x)) for x in m.group(0).split("."))) if kind else m.group(0))
                i = m.end()
                continue
            out.append(text[i])
            i += 1
        return "".join(out)


def escape(text):
    return text.replace("\\", "\\\\").replace("\n", "\\n").replace("\r", "\\r").replace("\t", "\\t").replace("\0", "\\0")


def check(ok, why):
    if not ok:
        raise SystemExit("bug report masks: " + why)


def build(cxx, tmp):
    exe = tmp / "driver"
    src = tmp / "driver.cpp"
    src.write_text(DRIVER, encoding="utf-8")
    windows = os.name == "nt"
    common = [cxx, "-std=c++20", "-O1", "-g", *([] if windows else ["-pthread"]), "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
              "-I", str(ROOT / "gpu" / "vk"), str(src), str(ROOT / "gpu" / "vk" / "vk_bug_report.cpp"), "-o", str(exe)]
    for extra in ([] if windows else [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]]) + [[]]:
        r = subprocess.run(common + extra, capture_output=True, text=True)
        if r.returncode == 0:
            return exe, extra
        last = r
    print(last.stdout + last.stderr)
    raise SystemExit("bug report masks: the driver does not compile")


def run_lines(exe, mode, user, pc, lines, timeout=300):
    """Masks applied to lines, one Masks for all of them: the masked lines."""
    request = "U\t%s\t%s\n" % (escape(user), escape(pc)) + "".join("M\t%s\n" % escape(l) for l in lines)
    out = subprocess.run([str(exe), mode], input=request, capture_output=True, text=True, encoding="utf-8", timeout=timeout)
    if out.returncode:
        raise SystemExit("bug report masks: driver (%s) failed:\n%s%s" % (mode, out.stdout[-3000:], out.stderr[-3000:]))
    answers = out.stdout.split("\n")
    answers.pop()
    check(len(answers) == len(lines), "%d lines in, %d out" % (len(lines), len(answers)))
    return answers


# (line, masked), each line its own Masks: a word's number is the order of first appearance in the line
KINDS = [
    ("172.16.0.1 172.31.255.255 172.15.0.1 172.32.0.1", "<lan-1> <lan-2> <public-1> <public-2>"),
    ("127.0.0.1 127.255.255.254 192.168.1.5:24680 192.168.1.5 192.168.1.6", "<loopback-1> <loopback-2> <lan-1>:24680 <lan-1> <lan-2>"),
    ("10.0.0.1 169.254.1.1 192.169.0.1", "<lan-1> <lan-2> <public-1>"),
    ("100.64.0.1 100.127.255.255 100.63.255.255 100.128.0.1", "<tailscale-1> <tailscale-2> <public-1> <public-2>"),
    ("25.1.2.3 26.1.2.3 24.1.2.3 27.1.2.3", "<hamachi-1> <radmin-1> <public-1> <public-2>"),
    ("8.8.8.8 1.1.1.1 8.8.8.8", "<public-1> <public-2> <public-1>"),
    ("0.0.0.0 255.255.255.255 256.1.1.1 1.2.3 1.2.3.256 v1.2.3.4 V1.2.3.4 10.0.26200.0 1.2.3.4.5 1.2.3.4567 1.2.3.4.",
     "0.0.0.0 255.255.255.255 256.1.1.1 1.2.3 1.2.3.256 v1.2.3.4 V1.2.3.4 10.0.26200.0 1.2.3.4.5 1.2.3.4567 <public-1>."),
    ("010.1.1.1 10.1.1.1 x10.1.1.1 192.168.1.5x", "<lan-1> <lan-1> x<lan-1> <lan-2>x"),
    ("::1 [::1]:24680 fe80::1 fe80::1%eth0 fd7a:115c:a1e0::1 fd12:3456::1 fc00::1",
     "<loopback-1> [<loopback-1>]:24680 <lan-1> <lan-1> <tailscale-1> <lan-2> <lan-3>"),
    ("2620:9b::1 2001:db8::1 [2001:DB8::1]:24680 2001:db8:0:0:0:0:0:1 ::ffff:192.168.1.5 ::ffff:8.8.8.8 :: ::2",
     "<hamachi-1> <public-1> [<public-1>]:24680 <public-1> <lan-1> <public-2> :: <public-3>"),
    ("12:34:56 10:20:30.123 std::vector Foo::bar 1:2:3 12:34:56:78:9a:bc:de:f0:11", "12:34:56 10:20:30.123 std::vector Foo::bar 1:2:3 12:34:56:78:9a:bc:de:f0:11"),
    ("aa:bb:cc:dd:ee:ff AA-BB-CC-DD-EE-FF aabb.ccdd.eeff aa:bb:cc:dd:ee:ff:00 aa:bb:cc:dd:ee 123e4567-e89b-12d3-a456-426614174000",
     "<mac> <mac> <mac> aa:bb:cc:dd:ee:ff:00 aa:bb:cc:dd:ee 123e4567-e89b-12d3-a456-426614174000"),
]
SECRETS = [
    ("password = hunter2", "password = (removed)"),
    ("server_password=abc def", "server_password=(removed)"),
    ("[hos host] secret: ABC DEF", "[hos host] secret: (removed)"),
    ("  Token : xyz", "  Token : (removed)"),
    ("password =", "password ="),
    ("password=\r\n", "password=\r\n"),
    ("launch --password x --seed 3", "launch --password (removed) --seed 3"),
    ("launch --password=x --seed 3", "launch --password=(removed) --seed 3"),
    ("env: HOS_FOO_TOKEN=abc HOS_BAR=2", "env: HOS_FOO_TOKEN=(removed) HOS_BAR=2"),
    ("x PASSWORD=\"two words\" next", "x PASSWORD=(removed) next"),
    ("PASSWORD=\"two words\" next", "PASSWORD=(removed)"),   # (at the start of a line: an options file's, the rest of the line)
    ("a token of thanks, a secret place, the password is long", "a token of thanks, a secret place, the password is long"),
    ("[hos x] a room with this secret is already open on the relay: join it", "[hos x] a room with this secret is already open on the relay: join it"),
    ("coop: HOS_COOP_ROOM is not a room secret (18 characters, XXXXXX-XXXXXX-XXXXXX)", "coop: HOS_COOP_ROOM is not a room secret (18 characters, XXXXXX-XXXXXX-XXXXXX)"),
    ("join H7K3WM-BCDFGH-234567-4477@relay.example.org:24680 now", "join (invite code removed) now"),
    ("join h7k3wm-bcdfgh-234567-4477@[2001:db8::1]:24680.", "join (invite code removed)."),
    ("H7K3WMBCDFGH234567@relay.example.org", "(invite code removed)"),
    ("room H7K3WM-BCDFGH-234567 here", "room (secret removed) here"),
    ("HOS_COOP_ROOM=h7k3wm-bcdfgh-234567", "HOS_COOP_ROOM=(secret removed)"),
    ("bob@example.com wrote to alice@example.org", "bob@example.com wrote to alice@example.org"),
    ("coop: room H7K… created (member 1)", "coop: room H7K… created (member 1)"),
    ("map: Hyrule_Field-Day BCDFGH-234567", "map: Hyrule_Field-Day BCDFGH-234567"),
]
COUNTS = [   # (a count in a name that has "token" in it is no token: what the cheats inventory probe logs, host/hos_main.c, stays)
    ("[hos host] cheats: inventory probe: Item_Token_Gerudo=0 Item_Token_Gold=0 Item_DekuSeed=30",
     "[hos host] cheats: inventory probe: Item_Token_Gerudo=0 Item_Token_Gold=0 Item_DekuSeed=30"),
    ("cheats: inventory probe: Item_Token_Gold=-1 Item_Token_Gold=100 Item_Token_Gold = 7", "cheats: inventory probe: Item_Token_Gold=-1 Item_Token_Gold=100 Item_Token_Gold = 7"),
    ("Item_Token_Gold=5", "Item_Token_Gold=5"),   # (the first word of an options file's line takes the rest of the line: a count is all of it)
    ("Gold Skulltula Tokens=12 max_tokens=512 --max-tokens 256", "Gold Skulltula Tokens=12 max_tokens=512 --max-tokens 256"),
    ("cheats: inventory probe: Item_Token_Gold=0 password=hunter2 Item_Token_Gerudo=1", "cheats: inventory probe: Item_Token_Gold=0 password=(removed) Item_Token_Gerudo=1"),
    ("cheats: inventory probe: Item_Token_Gold=0 Item_Token_Gerudo=0 join H7K3WM-BCDFGH-234567-4477@relay.example.org:24680",
     "cheats: inventory probe: Item_Token_Gold=0 Item_Token_Gerudo=0 join (invite code removed)"),
]
CREDENTIALS = [   # (what is a credential all the same: the value goes, whatever it looks like)
    ("token=abc123", "token=(removed)"),
    ("[hos net] token = abc123 retry", "[hos net] token = (removed)"),   # (a line that starts with it: the rest of the line)
    ("[hos net] retry with token=abc123 now", "[hos net] retry with token=(removed) now"),
    ("[hos coop] coop_secret=H7K3WM-BCDFGH-234567 relay up", "[hos coop] coop_secret=(removed)"),   # (a line that starts with it: the rest of the line)
    ("[hos coop] coop: room set, coop_secret=H7K3WM-BCDFGH-234567 relay up", "[hos coop] coop: room set, coop_secret=(removed) relay up"),
    ("x access_token=abc123 refresh_token=def456 authToken=ghi789 y", "x access_token=(removed) refresh_token=(removed) authToken=(removed) y"),
    ("x token=0 Token=7 secret=1 password=0 y", "x token=(removed) Token=(removed) secret=(removed) password=(removed) y"),   # (a name that is one: no count is kept)
    ("x token2=abc secret_1=5 server_password=12 y", "x token2=(removed) secret_1=(removed) server_password=(removed) y"),
    ("x --password 123 --token 5 y", "x --password (removed) --token (removed) y"),
    ("x Item_Token_Gold=abc123 Item_Token_Gerudo=1234 Item_Token_Gold=0x10 Item_Token_Gold=-1234 Item_Token_Gold=\"7\" y",
     "x Item_Token_Gold=(removed) Item_Token_Gerudo=(removed) Item_Token_Gold=(removed) Item_Token_Gold=(removed) Item_Token_Gold=(removed) y"),
    ("x secret_key=abc123 token_value=xyz password_hash=ab12 tokenizer=bpe max_tokens=lots y",
     "x secret_key=(removed) token_value=(removed) password_hash=(removed) tokenizer=(removed) max_tokens=(removed) y"),
    ("Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.e30.Zm9vYmFy", "Authorization: Bearer (removed)"),
    ("[hos net] GET /api HTTP/1.1 authorization: bearer eyJhbGciOiJIUzI1NiJ9.e30.Zm9vYmFy Host: x", "[hos net] GET /api HTTP/1.1 authorization: bearer (removed) Host: x"),
    ("curl -H \"Authorization: Bearer abc123def456\" https://x", "curl -H \"Authorization: Bearer (removed)\" https://x"),
    ("Authorization: Bearer abcdefghijklmnopqrstuvwxyz", "Authorization: Bearer (removed)"),
    ("the bearer of bad tidings, a Bearer token, Bearer, bearer-of and Bearer 12", "the bearer of bad tidings, a Bearer token, Bearer, bearer-of and Bearer 12"),   # (not credentials)
    ("xbearer eyJhbGciOiJIUzI1NiJ9.e30 and pallbearer abc123def456", "xbearer eyJhbGciOiJIUzI1NiJ9.e30 and pallbearer abc123def456"),   # (Bearer is a whole word)
    ("Authorization: Basic dXNlcjpwYXNzd29yZA==", "Authorization: Basic (removed)"),
    ("[hos net] GET /api HTTP/1.1 authorization: basic dXNlcjpwYXNzd29yZA== Host: x", "[hos net] GET /api HTTP/1.1 authorization: basic (removed) Host: x"),
    ("curl -H \"Authorization: Basic YWxpY2U6c2VjcmV0\" https://x", "curl -H \"Authorization: Basic (removed)\" https://x"),
    ("Authorization: Basic dXNlcjpwYXNz", "Authorization: Basic (removed)"),   # (twelve letters in mixed case, no digit, no padding: the base64 of user:pass)
    ("Authorization: Bearer AbCdEfGhIjKl", "Authorization: Bearer (removed)"),   # (the same rule for both words: a mixed-case run is no plain word)
    ("Authorization: Basic abcdefghijklmnopqrstuvwxyz", "Authorization: Basic (removed)"),
    ("a basic setup, a Basic Authentication page, basic initialization, Basic, basic-of and Basic 12", "a basic setup, a Basic Authentication page, basic initialization, Basic, basic-of and Basic 12"),   # (not credentials)
    ("BASIC AUTHENTICATION failed, BEARER UNAUTHORIZED and Basic Unauthorized", "BASIC AUTHENTICATION failed, BEARER UNAUTHORIZED and Basic Unauthorized"),   # (UPPER CASE and Capitalized words are plain)
    ("xbasic dXNlcjpwYXNzd29yZA== and basicdXNlcjpwYXNzd29yZA== and basic: dXNlcjpwYXNzd29yZA==", "xbasic dXNlcjpwYXNzd29yZA== and basicdXNlcjpwYXNzd29yZA== and basic: dXNlcjpwYXNzd29yZA=="),   # (Basic is a whole word with a blank after it)
    ("H7K3WM-BCDFGH-234567-4477@relay.example.org:24680", "(invite code removed)"),
    ("HOS_COOP_ROOM=h7k3wm-bcdfgh-234567 Item_Token_Gold=0", "HOS_COOP_ROOM=(secret removed) Item_Token_Gold=0"),
]
REAL_LINES = [   # (lines the co-op code and docs/coop.md's tables have: nothing to mask, unchanged)
    "coop: on, as Link; the relay from HOS_COOP_SERVER",
    "coop: connecting to the relay", "coop: the relay answered in 41 ms", "coop: room H7K… created (member 1)",
    "coop: joined room H7K… as member 2", "coop: Alice (member 2) joined the room",
    "coop: stats: sent 812, accepted 790, thrown away 0 (tag, sender, not co-op, replay), dropped by the test 0, outbox full 0, reliable retries 3, events given up 0, round trip 38 ms; paths: member 2 direct (sent 812, taken 790, duplicates 14, thrown away 0)",
    "coop: relay: room 0a1b2c3d: Alice joined as member 2 (2/8)", "coop: relay: room 0a1b2c3d closed",
    "coop: direct paths: router UDP port 45678 is mapped to this game; offered to accepted members",
    "coop: hosting on this PC, UDP port 24680; the room ends when this game leaves or closes",
    "coop: no room: the room is full", "coop: left room (leave requested)",
    "[hos host] longshot v2.1.0-rc.3-39-gbdfe09c (source 763271ad)", "[hos Main] map: HyruleField_Child (child)",
    "[hos MainThread] vk: pipeline cache /run/media/<user>/SD/Longshot/mkw_vk_pipelines.bin (1 KB)",
    "[hos host] vk: device NVIDIA GeForce RTX 4090, driver 580.95.05, Vulkan 1.4.312", "[hos host] 12:34:56.789 fs: mounted content -> ~/Games/Longshot/romfs",
    "[hos host] CRASH: exception 0xc0000005 (read 0x0, guest 0x0) at longshot+0x1234",
    "[hos host] cheats: inventory probe: Item_Token_Gerudo=0 Item_Token_Gold=0 Item_DekuSeed=30 Item_Bottle=-1",
]
HOSTING = [   # (lines that name addresses: the real forms, then what they become)
    ("coop: hosting: players on this network can try 192.168.1.5:24680", "coop: hosting: players on this network can try <lan-1>:24680"),
    ("coop: hosting: players on this network can try [fe80::1]:24680", "coop: hosting: players on this network can try [<lan-2>]:24680"),
    ("coop: hosting: players on the internet can try 203.0.113.9:45678", "coop: hosting: players on the internet can try <public-1>:45678"),
    ("coop: hosting: 100.72.1.9:45678 is private/shared/non-public; internet forwarding will not work", "coop: hosting: <tailscale-1>:45678 is private/shared/non-public; internet forwarding will not work"),
    ("coop: the relay is 203.0.113.9:24680", "coop: the relay is <public-1>:24680"),
    ("coop: the relay is at 203.0.113.9:24680", "coop: the relay is at <public-1>:24680"),
    ("coop: tx CONNECT to 0, 96 bytes", "coop: tx CONNECT to 0, 96 bytes"),
]
NAMES = [
    ("alice1", "mooki-desktop", "hello alice1, ALICE1 and Alice1; malice1 and alice12 stay, alice1_x too", "hello <user>, <user> and <user>; malice1 and alice12 stay, alice1_x too"),
    ("alice", "", "alice at /home/alice/x and alice.", "<user> at /home/<user>/x and <user>."),
    ("al", "ab", "al and ab stay", "al and ab stay"),
    ("Link", "host", "Link and host stay; link too", "Link and host stay; link too"),
    ("John Smith", "", "John Smith, john smith and John  Smith", "<user>, <user> and John  Smith"),
    ("", "mooki-desktop", "from mooki-desktop.local and MOOKI-DESKTOP", "from <pc>.local and <pc>"),
    ("mooki", "mooki-desktop", "mooki-desktop and mooki and mookie", "<pc> and <user> and mookie"),
    ("mooki", "mookipc", "mookipc, mooki-pc and mooki", "<pc>, <user>-pc and <user>"),
    ("desktop", "linux", "desktop and linux stay", "desktop and linux stay"),
    ("José Núñez", "", "hola José Núñez!", "hola <user>!"),
    ("José", "", "Joséphine and José.", "Joséphine and <user>."),
]


def tables(exe):
    for line, want in KINDS:   # (one Masks for each: the words are numbered from 1)
        (answer,) = run_lines(exe, "masks", "", "", [line])
        check(answer == escape(want), "kinds: %r became %r, not %r" % (line, answer, want))
    got = run_lines(exe, "masks", "", "", [r[0] for r in SECRETS])
    for (line, want), answer in zip(SECRETS, got):
        check(answer == escape(want), "secrets: %r became %r, not %r" % (line, answer, want))
    wrong = []   # (all of these at once: one run tells which of the rules is off)
    for what, table in (("counts", COUNTS), ("credentials", CREDENTIALS)):
        got = run_lines(exe, "masks", "", "", [r[0] for r in table])
        wrong += ["%s: %r became %r, not %r" % (what, line, answer, escape(want)) for (line, want), answer in zip(table, got) if answer != escape(want)]
    check(not wrong, "%d lines of the counts and credentials tables are off:\n  %s" % (len(wrong), "\n  ".join(wrong)))
    got = run_lines(exe, "masks", "alice1", "mooki-desktop", REAL_LINES)
    for line, answer in zip(REAL_LINES, got):
        check(answer == escape(line), "a line of the co-op log was changed: %r -> %r" % (line, answer))
    got = run_lines(exe, "masks", "", "", [r[0] for r in HOSTING])
    for (line, want), answer in zip(HOSTING, got):
        check(answer == escape(want), "hosting: %r became %r, not %r" % (line, answer, want))
    for user, pc, line, want in NAMES:
        (answer,) = run_lines(exe, "masks", user, pc, [line])
        check(answer == escape(want), "names (%r, %r): %r became %r, not %r" % (user, pc, line, answer, want))
    print("tables: %d address lines, %d secret lines, %d counts, %d credentials, %d lines of the co-op log, %d hosting lines, %d name lines: as expected" %
          (len(KINDS), len(SECRETS), len(COUNTS), len(CREDENTIALS), len(REAL_LINES), len(HOSTING), len(NAMES)))


def random_line(rng):
    def v4():
        pick = rng.random()
        if pick < .5:
            return ".".join(str(rng.choice([rng.randint(0, 255), rng.choice([0, 10, 25, 26, 100, 127, 169, 172, 192, 255])])) for _ in range(4))
        if pick < .6:
            return ".".join(str(rng.randint(0, 999)) for _ in range(4))
        if pick < .7:
            return ".".join(str(rng.randint(0, 255)) for _ in range(rng.choice([2, 3, 5, 6])))
        return ".".join("%03d" % rng.randint(0, 255) for _ in range(4))

    def v6():
        pick = rng.random()
        if pick < .3:
            return str(ipaddress.IPv6Address(rng.getrandbits(128)).compressed)
        if pick < .5:
            return rng.choice(["::1", "fe80::1", "fd7a:115c:a1e0::5", "fc00::2", "2620:9b::7", "2001:db8::1", "::", "::ffff:192.168.1.5", "::ffff:8.8.8.8",
                               "fe80::1%eth0", "FE80::ABCD", "2001:DB8:0:0:0:0:0:1", "::ffff:1.2.3.4", "1::", "1:2:3:4:5:6:7:8"])
        groups = [("%x" % rng.getrandbits(rng.choice([4, 8, 12, 16]))) for _ in range(rng.randint(2, 9))]
        if rng.random() < .5:
            at = rng.randint(0, len(groups))
            return ":".join(groups[:at]) + "::" + ":".join(groups[at:])
        return ":".join(groups) + rng.choice(["", ":", "::"])

    def mac():
        sep = rng.choice([":", "-"])
        return sep.join("%02x" % rng.getrandbits(8) for _ in range(rng.choice([6, 6, 6, 5, 7]))) if rng.random() < .8 else \
            ".".join("%04x" % rng.getrandbits(16) for _ in range(3))
    tokens = []
    for _ in range(rng.randint(1, 8)):
        pick = rng.random()
        if pick < .22:
            tok = v4()
        elif pick < .30:
            tok = v4() + ":" + str(rng.randint(1, 65535))
        elif pick < .42:
            tok = v6()
        elif pick < .48:
            tok = "[" + v6() + "]:" + str(rng.randint(1, 65535))
        elif pick < .58:
            tok = mac()
        elif pick < .66:
            tok = rng.choice(["v1.2.3.4", "10.0.26200.0", "1.3.280", "580.95.05", "12:34:56", "10:20:30.123", "std::vector", "a::b", "x:y", "2026-11-15",
                              "0x1234", "7.2.15", "3.4.5.6.7"])
        elif pick < .75:
            tok = rng.choice(["connect", "to", "from", "the", "relay", "hosting:", "room", "H7K…", "member", "Alice", "bytes", "ms", "fe80", "dead", "beef", "face"])
        else:
            tok = str(rng.randint(0, 99999))
        tokens.append(rng.choice(["", rng.choice("([<'\"x")]) + tok + rng.choice(["", "", "", rng.choice([")", "]", ">", "'", "\"", ".", ",", ";", "!", "x", "z"])]))
    return rng.choice([" ", " ", " ", ", ", "  "]).join(tokens)


def differential(exe):
    rng = random.Random(20261115)
    lines = [random_line(rng) for _ in range(20000)]
    oracle = Oracle()
    want = [oracle.apply(l) for l in lines]
    got = run_lines(exe, "masks", "", "", lines)
    bad = [(l, w, g) for l, w, g in zip(lines, want, got) if escape(w) != g]
    if bad:
        for l, w, g in bad[:6]:
            print("  line   %r\n  want   %r\n  got    %r" % (l, w, g))
        raise SystemExit("bug report masks: %d of %d lines differ from the original regular expressions" % (len(bad), len(lines)))
    changed = sum(1 for l, w in zip(lines, want) if l != w)
    print("differential: %d lines (%d with an address or a hardware address) give the text of the original expressions" % (len(lines), changed))


def fuzz(exe):
    rng = random.Random(7)
    pieces = ["alicer", "bobsbox", "password", "secret", "token", "=", ":", "-", "--", " ", "\t", "\\", "@", "[", "]", "(", ")", ".", "::", "%", "H7K3WM", "BCDFGH",
              "234567", "4477", "relay.example.org", ":24680", "192.168.1.5", "fe80::1", "aa:bb:cc:dd:ee:ff", "x", "<user>", "<lan-1>", "(removed)", "é", "\x80",
              "\0", "1", "99", "255", "v", "XXXXXX-XXXXXX-XXXXXX", "Item_Token_Gold", "Bearer ", "bearer\t", "eyJhbGciOiJIUzI1NiJ9.e30", "token_", "-1", "123", "1234",
              "Basic ", "basic\t", "dXNlcjpwYXNzd29yZA==", "AbCdEfGh"]
    lines = ["".join(rng.choice(pieces) for _ in range(rng.randint(0, 60))) for _ in range(100000)]
    lines += ["".join(rng.choice(pieces) for _ in range(rng.randint(2000, 6000))) for _ in range(40)]
    lines.append("@" * 100000)
    lines.append("1." * 50000)
    lines.append(":" * 100000)
    lines.append("password " * 20000)
    lines.append("Item_Token_Gold=1 " * 20000)
    lines.append("Bearer " * 20000)
    lines.append("Bearer " + "a1" * 150000)
    lines.append("Basic " * 20000)
    lines.append("Basic " + "aB" * 150000)
    lines.append("token" * 60000 + "=1")
    lines.append("a_Token_" * 40000 + "=12")
    lines.append("A" * 300000 + "@x")
    out = subprocess.run([str(exe), "masks"], input="U\talicer\tbobsbox\n" + "".join("M\t%s\n" % escape(l) for l in lines),
                         capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=900)
    if out.returncode:
        raise SystemExit("bug report masks: the fuzz run failed:\n%s%s" % (out.stdout[-1000:], out.stderr[-3000:]))
    answers = out.stdout.split("\n")
    answers.pop()
    check(len(answers) == len(lines), "the fuzz run answered %d of %d lines" % (len(answers), len(lines)))
    for line, answer in zip(lines[:100000], answers):   # (what the input has none of, the output has none of)
        if "<" not in line and "(" not in line and "secret" not in line.lower():
            check("<user>" not in answer or "alicer" in line.lower(), "a name out of nowhere: %r -> %r" % (line, answer))
    print("fuzz: %d random lines and long ones: no overrun (sanitizers on where this compiler has them)" % len(lines))


def source_checks():
    src = (ROOT / "gpu" / "vk" / "vk_bug_report.cpp").read_text(encoding="utf-8")
    proto = (ROOT / "host" / "coop_proto.c").read_text(encoding="utf-8")
    ours = re.search(r'bool is_symbol\(unsigned char c\) \{\s*static const char alphabet\[\] = "([^"]+)"', src).group(1)
    theirs = re.search(r'secret_alphabet\[\] = "([^"]+)"', proto).group(1)
    check(ours == theirs, "the secret's alphabet in the bug report is %s, host/coop_proto.c's is %s" % (ours, theirs))
    head = src[src.index("// ---- Masks:"):src.index("namespace {", src.index("// ---- Masks:"))]
    flat = " ".join(line[2:].strip() for line in head.splitlines())   # (the comment's own words, its line breaks gone)
    check("Adapted from daurosk/oot-remake-multiplayer tools/release/kit/scripts/log-mask.ps1" in flat and
          "used with the author's permission. Neither file has a notice of its own: they come from his project, which is licensed under "
          "the GPL version 3 (its LICENSE file) and whose other files are marked GPL-3.0-or-later." in flat and
          "confirmation pending" not in flat, "the adapted code has lost its notice")
    coop = (ROOT / "docs" / "coop.md").read_text(encoding="utf-8")
    check(re.search(r"^\| `gpu/vk/vk_bug_report\.cpp` .*\| `tools/release/kit/scripts/log-mask\.ps1`.*\| used with the author's permission \|$", coop, re.M),
          "docs/coop.md's credits have no row for the masks")
    for word in ("TOKEN", "KEY", "ROOM", "SECRET", "PASS", "SERVER", "INVITE", "USER"):
        check('"%s"' % word in src, "the switches' value list lost " + word)
    # the report copies a log through redact and then Masks, one Masks for both
    check("masks.apply(redact(line, in.home, in.user, in.windows))" in src and src.count("Masks masks(in.user, in.pc);") == 1, "copy_log does not mask")
    check("in.pc" in src[src.index("void fill_here"):], "fill_here does not find this PC's name")
    print("source: the alphabet is the room secret's, the notice and the credits row are there, copy_log masks with one Masks for both logs")


def report(exe, tmp):
    windows = os.name == "nt"
    user, pc = "alice1", "mooki-desktop"
    home = str(tmp / "home" / user)
    game_path = Path(home) / "Games" / "Longshot"
    (game_path / "logs").mkdir(parents=True)
    game = str(game_path) + os.sep
    now_log, last_log = game_path / "logs" / "longshot_log.txt", game_path / "logs" / "longshot_log.1.txt"
    now_log.write_text(
        "[hos host] longshot v2.1.0\n"
        "[hos net] on, as alice1; the relay from HOS_COOP_SERVER\n"
        "[hos net] hosting on this PC, UDP port 24680; the room ends when this game leaves or closes\n"
        "[hos net] hosting: players on this network can try 192.168.1.5:24680\n"
        "[hos net] hosting: players on this network can try [fe80::1ff:fe23:4567:890a]:24680\n"
        "[hos net] hosting: players on the internet can try 203.0.113.9:45678\n"
        "[hos net] the relay is 203.0.113.9:24680\n"
        "[hos host] net: adapter aa:bb:cc:dd:ee:ff on mooki-desktop for alice1 at 192.168.1.5\n"
        "[hos net] join H7K3WM-BCDFGH-234567-4477@relay.example.org:24680 password = hunter2\n"
        "[hos Main] map: KokiriForest_Child (child)\n"
        "[hos host] FATAL: connect to 203.0.113.9:24680 failed for alice1\n"
        "[hos host] cheats: inventory probe: Item_Token_Gerudo=0 Item_Token_Gold=0 Item_DekuSeed=30\n"
        "[hos net] api Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.e30.Zm9vYmFy token=tk4f9z\n"
        "[hos net] proxy Authorization: Basic dXNlcjpwYXNzd29yZA== retry\n"
        # (the co-op room's own lines are not copied at all, and the copy's last line says how many: below)
        "[hos coop] coop: on, as alice1; the relay from HOS_COOP_SERVER\n"
        "[hos coop] coop: hosting: players on the internet can try 203.0.113.9:45678\n", encoding="utf-8")
    last_log.write_text(
        "[hos host] longshot v2.0.14\n"
        "[hos net] the relay is 198.51.100.7:24680\n"
        "[hos net] hosting: players on this network can try 192.168.1.5:24680 and 192.168.1.9:24680\n"
        "[hos host] net: peer 203.0.113.9:45678 mac AA-BB-CC-DD-EE-FF host mooki-desktop\n"
        "[hos Main] map: Market_Child (child)\n", encoding="utf-8")
    out = subprocess.run([str(exe), "report", game, str(now_log), home, user, pc, "1" if windows else "0"], capture_output=True, text=True, timeout=120)
    check(out.returncode == 0, "the report driver failed: %s%s" % (out.stdout, out.stderr))
    folder = game_path / next(l[7:] for l in out.stdout.splitlines() if l.startswith("FOLDER "))
    files = {p.name: p.read_text(encoding="utf-8", errors="replace") for p in folder.iterdir()}
    check({"report.txt", "longshot_log.txt", "longshot_log.1.txt"} <= set(files), "the folder holds %s" % sorted(files))
    private = [r"\b\d{1,3}\.\d{1,3}\.\d{1,3}\.\d{1,3}\b", r"fe80", r"(?i)\b[0-9a-f]{2}([:-])[0-9a-f]{2}(\1[0-9a-f]{2}){4}\b", "(?i)mooki-desktop", r"(?i)\balice1\b",
               r"hunter2", r"H7K3WM", r"BCDFGH", r"relay\.example", r"198\.51", r"203\.0", r"eyJhbGci", r"tk4f9z", r"dXNlcjpw"]
    for name, text in files.items():
        for pattern in private:
            hit = next((l for l in text.splitlines() if re.search(pattern, l)), None)
            check(hit is None, "%s still holds %s: %s" % (name, pattern, hit))
    now, last = files["longshot_log.txt"].splitlines(), files["longshot_log.1.txt"].splitlines()
    # (the same address is the same word in both logs; the words are numbered from the first log read: this run's)
    check("hosting: players on this network can try <lan-1>:24680" in now[3] and "[<lan-2>]:24680" in now[4], "lan words in this run's log: %s" % now[3:5])
    check("players on the internet can try <public-1>:45678" in now[5] and "the relay is <public-1>:24680" in now[6], "the public word: %s" % now[5:7])
    check("adapter <mac> on <pc> for <user> at <lan-1>" in now[7], "the adapter line: " + now[7])
    check("join (invite code removed) password = (removed)" in now[8], "the join line: " + now[8])
    check("cheats: inventory probe: Item_Token_Gerudo=0 Item_Token_Gold=0 Item_DekuSeed=30" in now[11], "the item counts were taken out: " + now[11])
    check("api Authorization: Bearer (removed) token=(removed)" in now[12], "the bearer and the token are not removed: " + now[12])
    check("proxy Authorization: Basic (removed) retry" in now[13], "the basic credential is not removed: " + now[13])
    check(len(now) == 15 and now[14] == "coop: on; 2 log lines left out of this report (player names, room codes and addresses)" and
          not any("coop:" in l for l in now[:14] + last), "the co-op lines are in the copy, or the note is not its last line: %s" % now[13:])
    check("the relay is <public-2>:24680" in last[1], "a second public address is the second word: " + last[1])
    check("try <lan-1>:24680 and <lan-3>:24680" in last[2], "the same lan address, and another: " + last[2])
    check("peer <public-1>:45678 mac <mac> host <pc>" in last[3], "the other log's peer is the same public word: " + last[3])
    report_txt = files["report.txt"]
    check("FATAL: connect to <public-1>:24680 failed for <user>" in report_txt, "the first sign of trouble is not masked: " + report_txt[report_txt.find("trouble"):][:200])
    check("every ip address in them is written by its kind" in report_txt.lower().replace("\n", " ") and "<public-1>" in report_txt and "(removed)" in report_txt,
          "report.txt does not say how the addresses are written")
    check("this PC's name <pc>" in report_txt, "report.txt does not name <pc>")
    settings = report_txt[report_txt.index("### Changes from the defaults"):report_txt.index("### longshot_log.txt")]
    for name in ("HOS_COOP_INVITE", "HOS_COOP_ROOM", "HOS_COOP_STUN", "HOS_COOP_INVITE_SHORT"):
        check(name + "=(value left out)" in settings, "the settings do not leave out the value of " + name)
    check("RX_VK_SCALE=1.5" in settings and "HOS_HEADLESS=1" in settings, "the settings lost an ordinary value")
    check("H7K3WM" not in report_txt and "relay.example" not in report_txt and "stun.example" not in report_txt, "report.txt holds a code, a relay or a STUN server")
    print("report: both logs and report.txt hold no address, hardware address, PC or user name or secret; the same address is the same word in both logs")

    # 20 MB of address-dense log: copied in time, every address a word
    big = tmp / "big.log"
    line = "[hos net] the relay is 203.0.113.9:24680 from 192.168.1.5 and fe80::1 for alice1 on mooki-desktop aa:bb:cc:dd:ee:ff pad pad pad pad pad\n"
    with open(big, "w", encoding="utf-8", newline="\n") as f:
        for i in range(10 * 1024 * 1024 * 2 // len(line)):
            f.write(line)
    began = time.monotonic()
    out = subprocess.run([str(exe), "report", game, str(big), home, user, pc, "1" if windows else "0"], capture_output=True, text=True, timeout=600)
    took = time.monotonic() - began
    check(out.returncode == 0, "the big report failed: " + out.stderr[-500:])
    folder = game_path / next(l[7:] for l in out.stdout.splitlines() if l.startswith("FOLDER "))
    copy = (folder / "longshot_log.txt").read_text(encoding="utf-8")
    check("203.0.113.9" not in copy and "192.168.1.5" not in copy and "alice1" not in copy.replace("<user>", "") and copy.count("<public-1>:24680") > 10000,
          "the big log's copy still names an address or a person")
    check(took < 120, "20 MB of log took %.1f s" % took)
    print("big log: 20 MB copied and masked in %.1f s" % took)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory(prefix="bug-report-masks-") as tmp:
        tmp = Path(tmp)
        exe, extra = build(a.cxx, tmp)
        print("compiled%s" % (" with " + " ".join(extra) if extra else ""))
        tables(exe)
        differential(exe)
        fuzz(exe)
        report(exe, tmp)
    print("bug report masks: ok")


if __name__ == "__main__":
    main()
