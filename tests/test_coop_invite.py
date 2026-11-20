"""The invite code (host/coop_invite.c): a room's secret and its relay in one text, XXXXXX-XXXXXX-XXXXXX-CCCC@host:port.

tests/coop_invite_test.c is compiled with host/coop_invite.c, host/coop_proto.c and Monocypher, on Linux with AddressSanitizer
and UBSan when the compiler has them, and run: known answers, what a pasted text may look like (case, spaces, line breaks, a
chat line around it, two codes in one text), every one-character mistake and every two neighbouring characters swapped in five
codes (never a code), a character lost or added (never another room or relay), 400,000 random and 150,000 damaged texts, the
environment's HOS_COOP_INVITE, and what a code leaves behind (a wiped copy, words without a letter of it).

This driver also holds the checks a C fixture cannot make itself:

- an independent implementation of the format here (Python's binascii.crc_hqx for the CRC, its own canonical form of the secret
  and the relay) makes codes for 3,000 random secrets and relays (names, IPv4, IPv6, every port form) and the fixture answers
  the same text; 3,000 pasted lines with a code in them (random case, separators, spaces and line breaks, chat words and
  punctuation around it) are read to the same secret and relay; 3,000 codes each with one character changed are none;
- the check is what the header says (CRC-16/XMODEM of "SECRET@host:port", four digits of 27) and the room secret's alphabet is
  the alphabet of host/coop_proto.c;
- host/coop_invite.c holds no log call, no printing and no file access: a code never reaches a log or a file from here; its
  default port is host/coop.c's; hos_main.c reads HOS_COOP_INVITE once, before coop_init, and logs only a fixed note; no other file
  of the game names the code's functions or the variable (the Bug report's masks and switch list, which hide it, are the exception);
- --mutants: the fixture is run against a dozen damaged copies of host/coop_invite.c (the check ignored, the relay left out of
  it, a missing port guessed, leading zeros let through, the variable left in the environment, a bad code let into it ...); each
  must fail. Not part of the ordinary run (a dozen builds).

python -I -B tests/test_coop_invite.py [--cc gcc] [--mutants]
"""
import argparse
import binascii
import ipaddress
import os
import random
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / "host"
ALPHABET = "23456789BCDFGHJKMNPRSTVWXYZ"
DEFAULT_PORT = 24680
OK, NONE, NO_CHECK, BAD_CHECK, BAD_RELAY = range(5)


# ---- the independent implementation of the format

def secret_of(text):
    """What the room secret's rules take: capitals, '-' and spaces left out, 18 symbols of ALPHABET."""
    s = "".join(c for c in text.upper() if c not in "- ")
    return s if len(s) == 18 and all(c in ALPHABET for c in s) else None


def relay_of(text, default=True):
    """host:port in small letters, the port a number written without leading zeros, or None when it is no relay."""
    text = text.strip(" \t\r\n")
    m = re.fullmatch(r"(\[[0-9A-Fa-f:.]+\]|[A-Za-z0-9.-]+)(?::([0-9]+))?", text)
    if not m:
        return None
    host, port = m.group(1).lower(), m.group(2)
    if port is None:
        if not default:
            return None
        port = str(DEFAULT_PORT)
    elif not (1 <= len(port) <= 5 and port[0] != "0" and 1 <= int(port) <= 65535):
        return None
    if host.startswith("["):
        try:
            ipaddress.IPv6Address(host[1:-1])
        except ValueError:
            return None
    else:
        labels = host.split(".")
        if len(host) > 253 or any(not 1 <= len(label) <= 63 or label[0] == "-" or label[-1] == "-" for label in labels):
            return None
        if labels[-1].isdigit():   # a number: only a dotted IPv4 address with no leading zero
            if len(labels) != 4 or any(len(label) > 3 or int(label) > 255 or (len(label) > 1 and label[0] == "0") for label in labels):
                return None
    if len(host) + 1 + len(port) >= 160:
        return None
    return "%s:%s" % (host, port)


def check_of(secret, relay):
    n = binascii.crc_hqx(("%s@%s" % (secret, relay)).encode(), 0)
    out = ""
    for _ in range(4):
        out = ALPHABET[n % 27] + out
        n //= 27
    assert n == 0
    return out


def make(secret_text, relay_text):
    secret, relay = secret_of(secret_text), relay_of(relay_text)
    if secret is None or relay is None:
        return None
    return "%s-%s-%s-%s@%s" % (secret[:6], secret[6:12], secret[12:], check_of(secret, relay), relay)


def random_secret(rng):
    return "".join(rng.choice(ALPHABET) for _ in range(18))


def random_relay(rng):
    kind = rng.choice(["name", "name", "v4", "v6", "short"])
    port = rng.choice([1, 80, 24680, 65535, rng.randint(1, 65535)])
    if kind == "name":
        labels = ["".join(rng.choice("abcdefghijklmnopqrstuvwxyz0123456789-") for _ in range(rng.randint(1, 12))).strip("-") or "a"
                  for _ in range(rng.randint(1, 4))]
        if labels[-1].isdigit():
            labels[-1] += "x"
        host = ".".join(labels)
    elif kind == "short":
        host = "localhost"
    elif kind == "v4":
        host = ".".join(str(rng.randint(1, 255)) for _ in range(4))
    else:
        host = "[" + str(ipaddress.IPv6Address(rng.getrandbits(128)).compressed) + "]"
    return host, port


def decorate(rng, secret, relay):
    """The code as a player may paste it: random case, separators, spaces and line breaks, words and marks around it."""
    chk = check_of(secret, relay)
    groups = [secret[:6], secret[6:12], secret[12:], chk]
    seps = ["-", " ", "-\n", " - ", "--", "\t", "\r\n", " -\n "]
    case = rng.choice([str.upper, str.lower, str.swapcase, lambda s: "".join(rng.choice([c.upper(), c.lower()]) for c in s)])
    left = ""
    for i, g in enumerate(groups):
        left += (rng.choice(seps) if i else "") + case(g)
    host, port = relay.rsplit(":", 1)
    relay_text = "".join(rng.choice([c.upper(), c.lower()]) for c in host) + ":" + port
    code = left + rng.choice(["", " ", "\n", "  "]) + "@" + rng.choice(["", " ", "\n"]) + relay_text
    pre = rng.choice(["", "join me: ", "try ", "my code is **", "see <", "(", "`", "\n", "bob@example.com wrote ", "Code:\n"])
    post = rng.choice(["", " thanks", ".", ",", ")", "`", "**", ">", " and bring snacks!", "\n\nbye", "!"])
    return pre + code + post


# ---- the fixture

def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=600, **kw)


def compile_fixture(cc, folder, source=None):
    """The fixture's path; with sanitizers on Linux when this compiler links them."""
    source = source or HOST / "coop_invite.c"
    mono_src = ROOT / "third_party" / "monocypher"
    exe = folder / ("coop_invite_test_%s.exe" % abs(hash(str(source)) % 10**8))
    tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" else \
        [["-D__USE_MINGW_ANSI_STDIO=1", "-D_CRT_SECURE_NO_WARNINGS"]]
    for i, extra in enumerate(tries):
        mono = folder / "monocypher.o"
        r = run([cc, "-std=c99", "-O2", "-w", "-c", str(mono_src / "monocypher.c"), "-o", str(mono)] + extra)
        if r.returncode == 0:
            r = run([cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I" + str(HOST), "-I" + str(mono_src),
                     str(ROOT / "tests" / "coop_invite_test.c"), str(source), str(HOST / "coop_proto.c"), str(mono), "-o", str(exe)] + extra)
        if r.returncode == 0:
            return exe, extra
        if i + 1 == len(tries):
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the fixture does not compile")
    raise AssertionError


def stream(exe, lines):
    """One request a line to the fixture, one answer a line back."""
    out = run([str(exe), "stream"], input="".join(l + "\n" for l in lines))
    if out.returncode:
        raise SystemExit("FAIL: the fixture's stream mode failed (%d):\n%s" % (out.returncode, out.stderr))
    answers = out.stdout.split("\n")
    if answers and answers[-1] == "":
        answers.pop()
    if len(answers) != len(lines):
        raise SystemExit("FAIL: %d requests, %d answers" % (len(lines), len(answers)))
    return answers


def escape(text):
    return text.replace("\\", "\\\\").replace("\n", "\\n").replace("\r", "\\r").replace("\t", "\\t")


def differential(exe):
    rng = random.Random(20261115)
    # 1. the codes: the fixture makes the oracle's code for secrets and relays as a player may type them
    asks, wants = [], []
    for _ in range(3000):
        secret, (host, port) = random_secret(rng), random_relay(rng)
        typed_secret = rng.choice([lambda s: s, str.lower, lambda s: "-".join([s[:6], s[6:12], s[12:]]),
                                   lambda s: " ".join([s[:3], s[3:9], s[9:]]).lower()])(secret)
        typed_relay = rng.choice([host, host.upper()]) + (":%d" % port if rng.random() < .8 else "")
        typed_relay = rng.choice(["", "  "]) + typed_relay + rng.choice(["", "  "])
        asks.append("M\t%s\t%s" % (typed_secret, typed_relay))
        wants.append(make(typed_secret, typed_relay))
    for secret, relay in [("H7K3WM-BCDFGH-23456", "r.example:1"), ("H7K3WM-BCDFGH-23456A", "r.example:1"), (random_secret(rng), "r.example:0"),
                          (random_secret(rng), "r.example:65536"), (random_secret(rng), "r.example:00080"), (random_secret(rng), "1.2.3:80"),
                          (random_secret(rng), "[::1"), (random_secret(rng), "[fe80::1%eth0]:1"), (random_secret(rng), "a b:1"),
                          (random_secret(rng), "-a.example:1"), (random_secret(rng), "a" * 64 + ".example:1"), (random_secret(rng), "::1")]:
        asks.append("M\t%s\t%s" % (secret, relay))
        wants.append(make(secret, relay))
    got = stream(exe, asks)
    for ask, want, answer in zip(asks, wants, got):
        expected = "NO" if want is None else "OK\t" + want
        if answer != expected:
            raise SystemExit("FAIL: %r: the fixture made %r, the independent implementation %r" % (ask, answer, expected))
    print("codes: %d requests, the fixture and the independent implementation make the same (%d refused)" % (len(asks), wants.count(None)))

    # 2. pasted lines: the same secret and relay out of any decoration
    asks, wants = [], []
    for _ in range(3000):
        secret, (host, port) = random_secret(rng), random_relay(rng)
        relay = relay_of("%s:%d" % (host, port))
        asks.append("P\t" + escape(decorate(rng, secret, relay)))
        wants.append("%d\t%s\t%s" % (OK, secret, relay))
    got = stream(exe, asks)
    for ask, want, answer in zip(asks, wants, got):
        if answer != want:
            raise SystemExit("FAIL: pasted %r read as %r, wanted %r" % (ask, answer, want))
    print("pasted: %d lines with a code in them read to the code's secret and relay" % len(asks))

    # 3. one character changed in the code: never a code
    damage = ALPHABET + "abcdefghijklmnopqrstuvwxyz01AEILOQU.-_:@ []!"
    asks = []
    for _ in range(3000):
        secret, (host, port) = random_secret(rng), random_relay(rng)
        code = make(secret, "%s:%d" % (host, port))
        keep = [i for i, c in enumerate(code) if c.isalnum()]
        i = rng.choice(keep)
        if rng.random() < .2 and i + 1 < len(code) and code[i + 1].isalnum() and code[i].lower() != code[i + 1].lower():
            bad = code[:i] + code[i + 1] + code[i] + code[i + 2:]   # two neighbours swapped
        else:
            d = rng.choice([c for c in damage if c.lower() != code[i].lower()])
            bad = code[:i] + d + code[i + 1:]
        asks.append("P\t" + escape(bad))
    for ask, answer in zip(asks, stream(exe, asks)):
        if answer.split("\t")[0] == str(OK):
            raise SystemExit("FAIL: a code with one character changed was taken: %r -> %r" % (ask, answer))
    print("damaged: %d codes with one character changed or two swapped: none taken" % len(asks))


def source_checks():
    src = (HOST / "coop_invite.c").read_text(encoding="utf-8")
    code = re.sub(r"//[^\n]*|/\*.*?\*/", "", src, flags=re.S)
    for word in ("hos_log", "printf(", "fprintf", "fopen", "fwrite", "fputs", "puts(", "perror", "ini_", "hos_ini", "write(", "stderr", "stdout"):
        bare = code.replace("snprintf(", "")
        if word in bare:
            raise SystemExit("FAIL: host/coop_invite.c uses %s: an invite code must never reach a log or a file from here" % word)
    coop = (HOST / "coop.c").read_text(encoding="utf-8")
    port = re.search(r"DEFAULT_PORT = (\d+)", coop)
    header = (HOST / "coop_invite.h").read_text(encoding="utf-8")
    ours = re.search(r"COOP_INVITE_DEFAULT_PORT = (\d+)", header)
    if not port or not ours or port.group(1) != ours.group(1) or int(port.group(1)) != DEFAULT_PORT:
        raise SystemExit("FAIL: the invite code's default port is not host/coop.c's DEFAULT_PORT")
    proto = (HOST / "coop_proto.c").read_text(encoding="utf-8")
    alpha = re.search(r'secret_alphabet\[\] = "([^"]+)"', proto).group(1)
    ours = re.search(r'alphabet\[\] = "([^"]+)"', src).group(1)
    if not (alpha == ours == ALPHABET):
        raise SystemExit("FAIL: the room secret's alphabet is not the invite code's (%s, %s)" % (alpha, ours))
    # the vectors of the header: the CRC's check value and the example code
    if binascii.crc_hqx(b"123456789", 0) != 0x31C3:
        raise SystemExit("FAIL: binascii.crc_hqx is not CRC-16/XMODEM here")
    if make("H7K3WM-BCDFGH-234567", "relay.example.org:24680") != "H7K3WM-BCDFGH-234567-4477@relay.example.org:24680":
        raise SystemExit("FAIL: the header's example code")
    for text in ("H7K3WM-BCDFGH-234567-4477@relay.example.org:24680", "XXXXXX-XXXXXX-XXXXXX-CCCC@host:port"):
        if text not in header:
            raise SystemExit("FAIL: the header does not show %s" % text)
    # wired: the game reads HOS_COOP_INVITE once, before co-op starts, and logs only the note (a fixed text); nothing else in the game
    # names the code's functions or its variable, so nothing keeps or writes one (the options file is written only by the menu)
    main_c = (HOST / "hos_main.c").read_text(encoding="utf-8")
    call = main_c.index("coop_invite_env_note();")
    init = main_c.index("coop_init();   /* only after the native profile choice is settled */")
    if not call < init or 'hos_log("coop: HOS_COOP_INVITE: %s", invite_note);' not in main_c:
        raise SystemExit("FAIL: hos_main.c does not read HOS_COOP_INVITE before coop_init and log only its note")
    # (gpu/vk/switches.h names the variable once, in the list of switches whose value the start-up line says as <private>: that is the reason it is there, not a use of the code)
    users = sorted(p.name for p in list(HOST.glob("*.c")) + list(HOST.glob("*.h")) + list((ROOT / "gpu").rglob("*.cpp")) + list((ROOT / "gpu").rglob("*.h"))
                   if re.search(r"coop_invite|HOS_COOP_INVITE", p.read_text(encoding="utf-8", errors="replace")))
    if users != ["coop_invite.c", "coop_invite.h", "hos_main.c", "switches.h", "vk_bug_report.cpp", "vk_bug_report.h"]:
        raise SystemExit("FAIL: files that name the invite code's functions or variable: %s" % users)
    private = (ROOT / "gpu" / "vk" / "switches.h").read_text(encoding="utf-8")
    if not re.search(r'"HOS_COOP_INVITE",\s*"HOS_COOP_PROFILE_TICKET"', private) or private.count("HOS_COOP_INVITE") != 1:
        raise SystemExit("FAIL: gpu/vk/switches.h names the invite code's variable other than in its list of private switches")
    for name in ("coop.md", "dev/reference/switches.md"):
        if "HOS_COOP_INVITE" not in (ROOT / "docs" / name).read_text(encoding="utf-8"):
            raise SystemExit("FAIL: docs/%s does not document HOS_COOP_INVITE" % name)
    print("source: no log, print or file call in coop_invite.c; the alphabet and the default port are the session's; hos_main.c reads the variable once")


# a damaged copy of host/coop_invite.c each: (name, what is there, what replaces it). The fixture must fail on every one.
MUTANTS = [
    ("check ignored", "if (want[i] != sym[COOP_INVITE_CHECK_LEN - 1 - i]) st = COOP_INVITE_BAD_CHECK;", ""),
    ("relay left out of the check", "check_digits(check_of(secret, relay), want);", "check_digits(check_of(secret, \"\"), want);"),
    ("another polynomial", "(crc << 1) ^ 0x1021u", "(crc << 1) ^ 0x8005u"),
    ("secret case-sensitive", "if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');\n    const char *p", "const char *p"),
    ("no check group taken as a code", "st = COOP_INVITE_NO_CHECK;", "st = COOP_INVITE_BAD_CHECK;"),
    ("a missing port guessed", "relay_canon(start, (size_t)(q - start), 0, relay)", "relay_canon(start, (size_t)(q - start), 1, relay)"),
    ("leading zeros let through", " || t[rest + 1] == '0'", ""),
    ("the farthest 22 symbols", "secret[i] = alphabet[sym[SYMBOLS - 1 - i]];", "secret[i] = alphabet[sym[SYMBOLS - 1 - (i % 17)]];"),
    ("variable left in the environment", "    unsetenv(\"HOS_COOP_INVITE\");", ""),
    ("a bad code let into the environment", "if (st == COOP_INVITE_OK) {\n#ifdef _WIN32\n        char line", "if (st != COOP_INVITE_NONE) {\n#ifdef _WIN32\n        char line"),
    ("wipe does nothing", "while (n--) *v++ = 0;", "(void)v; (void)n;"),
    ("a result not cleared first", "    memset(out, 0, sizeof *out);\n    if (!text) return best;", "    if (!text) return best;"),
    ("a relay without a name", "if (!bracket && !hostname_ok(host, hn)) return 0;", "if (!bracket && !hostname_ok(host, hn) && 0) return 0;"),
]


def mutants(cc, folder):
    src = (HOST / "coop_invite.c").read_text(encoding="utf-8")
    survived = []
    for i, (name, old, new) in enumerate(MUTANTS):
        if src.count(old) != 1:
            raise SystemExit("FAIL: mutant %r: the text it damages is no longer in host/coop_invite.c exactly once" % name)
        mutant = folder / ("mutant%d" % i)
        mutant.mkdir()
        path = mutant / "coop_invite.c"
        path.write_text(src.replace(old, new), encoding="utf-8")
        exe, _ = compile_fixture(cc, mutant, path)
        r = run([str(exe)])
        print("mutant %-42s %s" % (name, "fails (killed)" if r.returncode else "PASSES (survived)"))
        if not r.returncode:
            survived.append(name)
    if survived:
        raise SystemExit("FAIL: the fixture does not notice: " + ", ".join(survived))
    print("mutants: %d of %d killed" % (len(MUTANTS), len(MUTANTS)))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--mutants", action="store_true", help="also run the fixture against damaged copies of host/coop_invite.c")
    a = p.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory(prefix="coop-invite-") as tmp:
        folder = Path(tmp)
        exe, extra = compile_fixture(a.cc, folder)
        print("compiled%s" % (" with " + " ".join(extra) if extra else ""))
        r = run([str(exe)])
        sys.stdout.write(r.stdout)
        if r.returncode:
            sys.stderr.write(r.stderr[-6000:])
            raise SystemExit("FAIL: the fixture failed (%d)" % r.returncode)
        differential(exe)
        if a.mutants:
            mutants(a.cc, folder)
    print("coop_invite: ok")


if __name__ == "__main__":
    main()
