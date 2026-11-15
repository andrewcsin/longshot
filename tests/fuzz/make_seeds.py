"""The seed corpora of the co-op fuzz harnesses (tests/fuzz/corpus/<name>/), made from tests/coop_vectors.txt (the byte vectors of every
wire message, which the relay's Python and the C codec are checked against) and by hand for what a vector does not hold: a complete
checkpoint transfer, a reliable event with its parts, a direct path coming up, a STUN request, a chat line.

    python -I -B tests/fuzz/make_seeds.py [--check]

Writes the same files every time (names say what they are). --check writes nothing and fails when a file on disk differs, so that
the test can tell a seed that was edited by hand from one that was generated. Inputs that once crashed a harness are not generated:
they are kept in the corpus by hand under crash-<what>-<n>.bin, and this script leaves them alone.

Each harness reads its input as fields (tests/fuzz/fuzz_common.h): a byte of settings, then operations that each consume the bytes
their comment in the harness lists. The builders below write exactly those bytes.
"""
import argparse
from pathlib import Path
import struct
import sys

ROOT = Path(__file__).resolve().parents[2]
CORPUS = ROOT / "tests" / "fuzz" / "corpus"
VECTORS = ROOT / "tests" / "coop_vectors.txt"

TYPES = {"connect": 1, "challenge": 2, "joined": 3, "error": 5, "roster": 6, "kick": 11}


def u8(x): return bytes([x & 255])
def u16(x): return struct.pack("<H", x)
def u32(x): return struct.pack("<I", x)
def u64(x): return struct.pack("<Q", x)
def blob(b): return u16(len(b)) + b   # (fz_blob: a u16 length, then the bytes)


def hexb(text):
    return b"" if text == "-" else bytes.fromhex(text)


def datagram(type_, payload, room=0x1234, src=1, dst=0xFF, seq=7, tag=bytes(8), ver=2):
    return b"NC" + u8(ver) + u8(type_) + u32(room) + u8(src) + u8(dst) + u16(len(payload)) + u32(seq) + tag + payload


def vectors():
    rows = []
    for line in VECTORS.read_text().splitlines():
        if line and not line.startswith("#"):
            rows.append(line.split(" "))
    return rows


# ---- proto

def proto_seeds():
    out = {}
    n = 0
    for t in vectors():
        kind = t[0]
        if kind == "dgram":
            out["dgram-%s" % t[1]] = u8(0) + hexb(t[-1])
        elif kind == "badtag":
            out["badtag-%s" % t[1]] = u8(0) + hexb(t[-1])
        elif kind in TYPES:
            payload = hexb(t[-1] if kind == "connect" else t[2])
            out["%s-%s" % (kind, t[1])] = u8(0) + datagram(TYPES[kind], payload)
        elif kind == "sealed":
            _, name, secret, src, dst, session, counter, k, message, envelope = t[:10]
            out["sealed-%s" % name] = u8(1) + u8(int(src)) + u8(int(dst)) + u64(int(session, 16)) + u32(int(counter)) + u8(int(k)) + blob(hexb(message))
            out["envelope-%s" % name] = u8(2) + u8(int(src)) + u8(int(dst)) + hexb(envelope)
        elif kind == "pos":
            out["pos-%s" % t[1]] = u8(3) + hexb(t[2])
        elif kind == "reject":
            what, name, data = t[1], t[2], t[3] if len(t) > 3 else "-"
            if what == "dgram":
                out["reject-dgram-%s" % name] = u8(0) + hexb(data)
            elif what == "pos":
                out["reject-pos-%s" % name] = u8(3) + hexb(data)
            elif what in TYPES:
                out["reject-%s-%s" % (what, name)] = u8(0) + datagram(TYPES[what], hexb(data))
            elif what == "sealed":
                out["reject-sealed-%s" % name] = u8(2) + u8(1) + u8(2) + hexb(data)
    # reliable events: a part, the last part of a longer event, an empty event, an acknowledgement
    def part(kind, rs, ident, total, idx, data):
        return u8(1) + u8(kind) + u64(rs) + u64(ident) + u16(total) + u8(idx) + data
    out["event-part"] = u8(4) + part(0xF0, 0x1111, 1, 5, 0, b"hello")
    out["event-part-1024"] = u8(4) + part(0xF0, 0x1111, 2, 3000, 0, bytes(range(256)) * 4)
    out["event-part-last"] = u8(4) + part(0xF0, 0x1111, 2, 3000, 2, bytes(952))
    out["event-empty"] = u8(4) + part(15, 0x1111, 3, 0, 0, b"")
    out["event-ack"] = u8(4) + u8(2) + u64(0x1111) + u64(1) + u16(1) + u64(0)
    # PATH messages (kind 21)
    def head(op, sender=0x2222, receiver=0x3333):
        return u8(1) + u8(op) + u64(sender) + u64(receiver)
    cand = lambda typ, fam, ip, port, prio: u8(typ) + u8(fam) + ip.ljust(16, b"\0") + u16(port) + u32(prio)
    out["path-hello"] = u8(5) + head(1) + u8(1) + u8(1)
    out["path-hello-relay"] = u8(5) + head(1) + u8(3) + u8(2)
    out["path-candidates"] = u8(5) + head(2) + u8(1) + b"abcd" + b"efghijklmnopqrstuvwxyz"[:22].ljust(22, b"A") + u8(1) + u8(2) + \
        cand(1, 4, bytes([192, 168, 1, 20]), 24690, 2130706431) + cand(2, 6, bytes.fromhex("20010db8000000000000000000000001"), 24691, 1694498815)
    out["path-probe"] = u8(5) + head(3) + u32(0xDEADBEEF) + u8(1)
    out["path-echo"] = u8(5) + head(4) + u32(0xDEADBEEF) + u8(1)
    out["path-close"] = u8(5) + head(5) + u8(3)
    # BUILD (kind 22): the co-op version and label, then the mods digest (docs/coop.md, "Mods"): none, a game with no mods, two mods, a block cut short
    build = u8(1) + u16(2) + u8(3) + b"r19"
    block = lambda count, shown, whole, entries: u8(1) + u8(count) + u8(shown) + u64(whole) + b"".join(u8(len(n)) + n + u32(h) for n, h in entries)
    other = build + block(1, 1, 0x55, [(b"Zeta", 3)])   # (the second BUILD of the input: the digest the words are made against)
    out["build-plain"] = u8(8) + blob(build) + other
    out["build-no-mods"] = u8(8) + blob(build + block(0, 0, 0x2108CFECF94ED8E6, [])) + other
    out["build-two-mods"] = u8(8) + blob(build + block(2, 2, 0x1122334455667788, [(b"ab", 0xA1B2C3D4), (b"Clawshot-seed-16", 1)])) + other
    out["build-twelve-mods"] = u8(8) + blob(build + block(40, 12, 0x8877665544332211, [(("mod%02d" % i).encode(), i) for i in range(12)])) + other
    out["build-mods-cut"] = u8(8) + blob((build + block(2, 2, 0x1122334455667788, [(b"ab", 0xA1B2C3D4), (b"Clawshot-seed-16", 1)]))[:-6]) + other
    out["build-odd-name"] = u8(8) + blob(build + block(1, 1, 7, [(b"a\n\"\xc3\xa9z", 9)])) + other
    # names and secrets
    for name, raw in {"plain": b"Alice", "utf8": "Zeldä 世界".encode(), "bidi": b"a\xe2\x80\xaeb", "control": b"x\x1b[31my\x00z", "overlong": b"\xc0\xaf",
                      "surrogate": b"\xed\xa0\x80", "long": b"n" * 40, "cut": b"\xe2\x82"}.items():
        out["name-%s" % name] = u8(6) + raw
    out["secret-shown"] = u8(6) + b"H7K3WM-BCDFGH-234567"
    out["secret-spaced"] = u8(6) + b" h7k 3wm bcd fgh 234 567 "
    # a datagram made from fields
    out["pack"] = u8(7) + u8(2) + u8(0x10) + u8(1) + u8(0xFF) + u32(0x1234) + u32(5) + blob(b"payload") + u8(1)
    return out


# ---- relay

def relay_seeds():
    out = {}
    stun = lambda attrs: u8(0x07) + bytes(range(1, 13)) + u8(len(attrs)) + b"".join(u8(len(v)) + u8(t >> 8) + u8(t & 255) + v.ljust((len(v) + 3) // 4 * 4, b"\0") for t, v in attrs) + u8(0)
    for cfg in (1, 3):
        out["stun-bare-%d" % cfg] = u8(cfg) + u8(1) + stun([])
        out["stun-software-%d" % cfg] = u8(cfg) + u8(1) + stun([(0x8022, b"seed-agent")])
        out["stun-two-attrs-%d" % cfg] = u8(cfg) + u8(1) + stun([(0x8022, b"x" * 12), (0x0006, b"user:name")])
    # a CONNECT (fuzz_relay.c's op_connect, field by field): sel says which fields are made up and which are the right ones
    def connect(sel, frm, flags=0, cid=0, session=1, nonce=1, name=b"", cookie_minute=0, seq=0):
        b = u8(2) + u8(sel) + u8(frm)
        if not sel & 3: b += u8(1)               # the intent byte
        b += u8(flags)
        if not sel & 4: b += bytes(16)           # a locator made up
        if not sel & 8: b += u8(cid)             # a client id made up (else the maker's)
        b += u8(session) + u64(nonce) + u8(len(name)) + name
        if sel & 16: b += u8(cookie_minute)      # a cookie the relay made for the address
        return b + u8(seq) + (u8(0) if sel & 4 else b"")
    create = connect(0x1D, 0, name=b"Alice", session=7, nonce=0x99)        # the maker's own CONNECT: create, the room's locator, the maker's id
    join = connect(0x16, 1, cid=5, session=8, nonce=0x55, name=b"Bob")      # another player's, from another address
    plain = connect(0x0D, 0, name=b"Alice")                                 # no cookie: a CHALLENGE
    # a member's datagram (op_member): sel, the type's byte, which member, [from], the seq, a payload
    member = lambda sel, typ, mid, extra=b"", payload=b"": u8(3) + u8(sel) + (b"" if sel & 1 else u8(typ)) + u8(mid) + extra + u32(1) + blob(payload)
    out["connect-challenge"] = u8(2) + plain
    out["connect-create"] = u8(2) + create
    out["connect-two-members"] = u8(2) + create + join
    out["member-ping"] = u8(2) + create + member(0x00, 6, 0, payload=u32(1234))                       # PING (type 1 + 6 % 12 = 7), as member 1
    out["member-kick"] = u8(2) + create + join + member(0x20, 10, 0, payload=b"") + u8(1)     # KICK (11) of member 2 by member 1, who made the room
    out["member-data"] = u8(2) + create + join + member(0x01, 0, 0, payload=b"x" * 60)         # DATA from member 1
    out["member-leave"] = u8(2) + create + join + member(0x00, 8, 1)                          # LEAVE (type 1 + 8 % 12 = 9), as member 2
    return out


# ---- path

def path_seeds():
    out = {}
    run = lambda ms: u8(0) + u8(ms) + u8(0)
    out["step"] = u8(1) + run(10) + run(100)
    # HELLO from member 2 (session 0x1002) naming this player's session, then candidates: through op 2 (a message made right)
    hello = u8(2) + u8(1) + u8(1) + u8(0) + u8(1) + u8(0) + u8(0) + u8(0) + u8(0) + u8(0)    # (a PATH message made from fields; see fuzz_path.c's op_message)
    out["hello"] = u8(1) + hello + run(50) + hello + run(100)
    out["library"] = u8(0x11) + run(30) + u8(3) + u8(0) + u8(0) + u8(0) + u8(1) + u8(2) + u8(3) + u8(4) + u8(5) + u8(6) + u8(7) + u8(8) + run(200)
    out["consent"] = u8(1) + u8(4) + u8(0) + u8(0x0F) + u8(5) + u8(0) + run(50)
    return out


# ---- session and events

def run_ms(ms):    # session: op 0 (the milliseconds are a * 1 or a * 16)
    return u8(0) + u8(ms) + u8(1)


def session_seeds():
    out = {}
    hdr = lambda cfg: u8(cfg) + u32(1)
    out["idle"] = hdr(0) + run_ms(200) + run_ms(200)
    out["direct-auto"] = hdr(5) + run_ms(250) + run_ms(250) + run_ms(250) + run_ms(250)
    # a reliable event part from member 3 (op 11: node, sel, flags, counter step, then the bytes and the parameters)
    def part_op(sel=1, id_=0, total=2, kind=0, idx=0, data=b"hello"):
        return u8(11) + u8(0) + u8(sel) + u8(0) + u8(0) + data.ljust(1024, b"\xAB")[:1024] + u8(id_) + u8(total) + u8(kind) + u8(idx)
    out["event-forged-part"] = hdr(0) + part_op() + run_ms(100) + part_op(id_=1, total=3, idx=1) + run_ms(100)
    out["event-forged-ack"] = hdr(0) + u8(12) + u8(0) + u8(1) + u8(0) + u8(0) + u8(0) + u8(1) + u16(1) + u8(0) + run_ms(100)
    # a roster that changes a session, then the heartbeat puts it back
    out["roster-flap"] = hdr(0) + u8(4) + u8(0) + u8(0x13) + u8(0x04) + u64(0x777) + u8(0) + u8(0x08) + u8(0) + u8(0x08) + u8(0) + run_ms(250)
    out["send-event"] = hdr(0) + u8(7) + u8(0) + u8(0) + u8(0) + u8(1) + u8(3) + u8(7) + run_ms(250) + run_ms(250)
    return out


def events_seeds():
    out = {}
    hdr = lambda cfg: u8(cfg) + u32(1)
    send = lambda node, sel, size_class, pattern: u8(0) + u8(node) + u8(sel) + u8(size_class) + u8(pattern)
    run = lambda ms, scale=1: u8(1) + u8(ms) + u8(scale)
    out["one-event"] = hdr(0) + send(0, 0, 3, 1) + run(100) + run(100) + run(100)
    out["both-ways"] = hdr(0) + send(0, 0, 1, 1) + send(1, 2, 4, 2) + run(200, 12)
    out["direct"] = hdr(5) + send(0, 0, 5, 3) + run(250, 12) + run(250, 12) + send(1, 6, 2, 4) + run(250, 12)
    out["lossy"] = hdr(0) + u8(2) + u8(30) + u8(30) + u8(40) + u8(0) + send(0, 0, 4, 5) + send(0, 2, 2, 6) + run(250, 12) + run(250, 12) + run(250, 12)
    return out


# ---- state

def state_seeds():
    out = {}
    tick = lambda a=10: u8(4) + u8(a) + u8(0) + u8(0)
    # real signatures: the engines exchange what they send (the maker's identity and rules first), L accepts, a flag crosses
    pass_r = lambda k: u8(5) + u8(0) + u8(k)   # R -> L, message k of R's outbox
    out["real-exchange"] = u8(0) + tick(200) + tick(200) + pass_r(0) + pass_r(1) + pass_r(2) + u8(6) + u8(0) + tick(200) + u8(7) + u8(1 | 2) + u8(1) + u8(3) + \
        tick(200) + tick(200) + pass_r(0) + pass_r(1) + pass_r(2) + pass_r(3) + u8(9) + u8(0)
    out["accept-all-exchange"] = u8(1) + tick(200) + tick(200) + pass_r(0) + pass_r(1) + u8(6) + u8(0) + tick(200) + pass_r(0) + pass_r(1) + pass_r(2)
    # a digest made from fields (op 2): member 2, version 5, key 1 (R's), name "R", a charter that names that key as the maker's, the sums
    digest = u8(2) + u8(0) + u8(0x10) + u8(1) + u8(1) + b"R" + u8(0x55) + u8(4) + u8(1) + u8(0) + u8(0) + u8(0) + u8(1) + u8(0x66) + u8(0x02)
    room = u8(8) + u8(0x10)                               # only members 1 and 2 are in the room
    wait = tick(0x80 | 60)                                # six seconds: nobody is waited for any more
    accept = u8(6) + u8(0)
    section = u8(3) + u8(0) + u8(0) + u8(1) + u8(0x28) + u8(1) + u8(1) + u8(1) + u8(0x77)   # member 2: one flag of category 0, hash 1, value 1
    out["digest-fields"] = u8(1) + digest + tick(100)
    out["accepted-section"] = u8(1) + digest + room + wait + accept + section + u8(9) + u8(0) + tick(100)
    # real signatures the whole way, with a room of two: R's identity and charter cross, L accepts, R's game reports item 1 (category 1, hash 1)
    # with a value, it crosses in a section and L's game is handed it (op 9). Value 1 is within the table's limit of 4 for an item; value 5
    # is over it and must be refused by L's engine (stats.rejected) and never handed: an engine that did not check would be caught by the
    # harness's "the game was handed" requirement, and only a seed like this reaches it by a few bytes.
    def exchange(value):
        return u8(0) + tick(200) + tick(200) + pass_r(0) + pass_r(1) + pass_r(2) + room + wait + accept + tick(200) + u8(7) + u8(1 | 2) + u8(1) + u8(value) + \
            tick(200) + tick(200) + tick(200) + pass_r(0) + pass_r(1) + pass_r(2) + pass_r(3) + pass_r(4) + pass_r(5) + u8(9) + u8(0)
    out["exchange-flag"] = exchange(1)
    out["exchange-over-limit"] = exchange(5)
    return out


# ---- save: a whole transfer in both signature modes, then a cancelled one

def save_seeds():
    out = {}
    offer = u8(0) + u8(0x05) + u16(4096) + u16(2048) + u8(0)
    for cfg, name in ((0, "real"), (1, "accept")):
        out["transfer-%s" % name] = u8(cfg) + offer + u8(1) + u8(10) + u8(0) + u8(3) + u8(0) + u8(1) + u8(79) + u8(0)
    out["transfer-lossy"] = u8(1) + offer + u8(1) + u8(10) + u8(0) + u8(3) + u8(0) + u8(1) + u8(79) + u8(5) + u8(1) + u8(79) + u8(0)
    out["transfer-cancelled"] = u8(1) + offer + u8(1) + u8(10) + u8(0) + u8(3) + u8(0) + u8(1) + u8(8) + u8(0) + u8(4) + u8(1) + u8(1) + u8(20) + u8(0)
    out["transfer-large"] = u8(1) + u8(0) + u8(0x02) + u8(7) + u8(0) + u8(0) + u8(1) + u8(79) + u8(0) + u8(3) + u8(0) + u8(1) + u8(79) + u8(0)
    return out


# ---- chat

def chat_seeds():
    out = {}
    room = u8(0) + u8(0x89 | 0x08) + u8(0) + blob(b"") + u8(1) + u8(0) + u8(0) + b""   # (see fuzz_chat.c's op_room: many fields; the fuzzer fills the rest)
    out["room-only"] = u8(1) + room
    def receive(text, seq=1):
        return u8(1) + u8(0x00) + blob(text) + u64(seq)
    out["receive"] = u8(1) + room + receive(b"hello") + u8(7)
    out["text-utf8"] = u8(1) + u8(8) + blob("héllo 世界 \x1b\u202e".encode())
    out["send"] = u8(5) + room + u8(2) + u8(2) + blob(b"hi there")
    return out

# ---- world (the owner election and the ledgers: tests/fuzz/fuzz_world.c's operations, one byte of opcode each)

def world_seeds():
    out = {}
    tick = lambda n: u8(0) + u8(n)                      # op 0: 10 ms * (1 + n % 64)
    lst = lambda node, key, flags=0: u8(1) + u8(node) + u8(key) + u8(flags)
    net = lambda loss, dup, delay, room=1: u8(8) + u8(loss) + u8(dup) + u8(delay) + u8(0) + u8(room)
    out["election"] = u8(0) + lst(0, 0) + lst(1, 0) + tick(63) * 6 + tick(63) * 6
    out["three-games"] = u8(1) + lst(0, 1) + lst(1, 1) + lst(2, 1) + lst(0, 2) + tick(63) * 12
    out["handover"] = u8(0) + lst(0, 0) + lst(1, 0) + tick(63) * 12 + (u8(6) + u8(1) + u8(0) + u8(20) + u8(180) + tick(15)) * 40
    out["lossy"] = u8(1) + net(30, 20, 60) + lst(0, 0) + lst(1, 0) + lst(2, 0) + tick(63) * 20
    out["made"] = u8(0) + lst(0, 2) + lst(1, 2) + u8(5) + u8(0) + u8(0) + tick(63) * 8
    out["leaves"] = u8(0) + lst(0, 0) + lst(1, 0) + tick(63) * 8 + u8(3) + u8(0) + u8(2) + u8(1) + tick(63) * 8 + u8(3) + u8(0) + u8(1) + u8(1) + tick(63) * 8
    out["ledger"] = u8(0) + (u8(11) + u8(0) + u8(1) + u8(3)) + (u8(11) + u8(1) + u8(1) + u8(4)) + (u8(11) + u8(0) + u8(2) + u8(2)) + (u8(11) + u8(1) + u8(0) + u8(1) + u8(3)) * 3 + tick(63) * 6
    ctl = b"\x01\x02" + u64(0xA11CE) + u64(0) + u64(1) + u32(1) + u8(0)     # a CLAIM of object 1 at epoch 1, as bytes
    out["raw-owner"] = u8(0) + u8(9) + u8(0) + u8(1) + blob(ctl) + tick(63) * 4
    out["raw-ledger"] = u8(0) + u8(10) + u8(0) + u8(1) + blob(b"\x01\x11" + u64(0xA11CE) + u8(1) + u8(1) + u64(0) + u64(5) + u32(1)) + tick(63) * 4
    out["field-messages"] = u8(0) + (u8(12) + u8(0) + u8(1) + u8(2) + u8(0) + u8(0) + u8(3)) + (u8(13) + u8(0) + u8(1) + u8(1) + u8(2) + u8(0) + u8(1) + u8(1) + u8(2)) + tick(63) * 4
    return out


def clock_seeds():
    """The shared clock (fuzz_clock.c): a settings byte (1: on), then operations of the fields its comment lists."""
    def look(dt, sec, day=1, bits=3, area=b"Field"):   # op 2: ms, bits (1 readable, 2 played, 4 event), map, time of day, day
        return u8(2) + u16(dt) + u8(bits) + blob(area) + u32(sec) + u8(day)
    def message(member, session, flags, seq, total, sec, day=1, area=b"Field"):   # op 1: made from fields
        return u8(1) + u8(member - 1) + u8(session - 1) + u8(flags) + u32(seq) + u64(total) + u8(0) + u32(sec) + u8(day) + blob(area)
    out = {}
    out["on-looks"] = u8(1) + b"".join(look(390, 28800 + 47 * i) for i in range(20)) + u8(4) + u8(40)
    follow = u8(1) + b"".join(look(390, 28800 + 47 * i) for i in range(18))
    follow += message(2, 1, 1, 1, 5000000, 50000) + look(390, 29700) + message(2, 1, 1, 2, 5000120, 50120) + look(390, 29750)
    follow += u8(3) + u16(0x04) + u8(0) + look(300, 29800) + u8(4) + u8(60)
    out["lead-and-set"] = follow
    out["message-only"] = u8(1) + message(3, 2, 3, 7, 123456789, 86399, 7, b"HyruleField_Adult") + u8(0) + u8(2) + u8(0) + bytes(20)
    out["off-on"] = u8(0) + u8(5) + u8(1) + look(390, 100) + u8(5) + u8(0) + u8(5) + u8(1)
    out["raw-version-1"] = u8(1) + u8(0) + u8(2) + u8(1) + blob(bytes([1, 1]) + u32(1) + u64(10) + u32(100) + bytes([0, 5]) + b"Field")
    return out


BUILDERS = {"proto": proto_seeds, "relay": relay_seeds, "path": path_seeds, "session": session_seeds, "events": events_seeds,
            "state": state_seeds, "save": save_seeds, "chat": chat_seeds, "clock": clock_seeds, "world": world_seeds}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--check", action="store_true")
    a = p.parse_args()
    bad = []
    for name, build in BUILDERS.items():
        folder = CORPUS / name
        seeds = build()
        if not a.check:
            folder.mkdir(parents=True, exist_ok=True)
            for old in folder.glob("seed-*.bin"):
                if old.name[5:-4] not in seeds:
                    old.unlink()
        for label, data in seeds.items():
            path = folder / ("seed-%s.bin" % label)
            if a.check:
                if not path.exists() or path.read_bytes() != data:
                    bad.append(str(path.relative_to(ROOT)))
            else:
                path.write_bytes(data)
        print("%-8s %d seeds" % (name, len(seeds)))
    if bad:
        print("FAIL: seeds that differ from what make_seeds.py writes:\n  " + "\n  ".join(bad))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
