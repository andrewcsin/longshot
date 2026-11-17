"""The world engines (owner election and ledgers) over real sealed session datagrams and a simulated relay clock.

The real session sender, envelope, replay window and receiver carry the engines' messages (tests/coop_world_loopback_test.c): one
owner and one epoch over 30 percent loss, duplicates and reordering; a hand-over (ask, answer, claim) across real events; a break, a
kill and two hits at once; a recorded datagram sent again after the receiver's window was cleared; and a member's own session sealing
a made-up claim, an ask and a total in another member's name. As test_coop_events.py, Linux runs use ASan/UBSan.

python -I -B tests/test_coop_world_loopback.py [--cc gcc] [--source-root path/to/other/source]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]


def compile_fixture(cc, source, folder):
    exe = folder / "world-loopback.exe"
    if os.name == "nt":
        flags, libs = ["-D__USE_MINGW_ANSI_STDIO=1", "-D_CRT_SECURE_NO_WARNINGS"], ["-lws2_32", "-lbcrypt", "-liphlpapi"]
    else:
        flags, libs = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], ["-pthread"]
    mono = folder / "mono.o"
    commands = [
        [cc, "-std=c99", "-O2", "-w", "-c", str(source / "third_party/monocypher/monocypher.c"), "-o", str(mono)] + flags,
        [cc, "-std=c11", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I" + str(source / "host"),
         str(ROOT / "tests/coop_world_loopback_test.c"), str(source / "host/coop_net.c"), str(source / "host/coop_proto.c"),
         str(source / "host/coop_relay.c"), str(source / "host/coop_portmap.c"), str(source / "host/coop_upnp.c"), str(source / "host/coop_owner.c"),
         str(source / "host/coop_ledger.c"), str(mono), "-o", str(exe)] + flags + libs + ["-lm"] if os.name != "nt" else
        [cc, "-std=c11", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I" + str(source / "host"),
         str(ROOT / "tests/coop_world_loopback_test.c"), str(source / "host/coop_net.c"), str(source / "host/coop_proto.c"),
         str(source / "host/coop_relay.c"), str(source / "host/coop_portmap.c"), str(source / "host/coop_upnp.c"), str(source / "host/coop_owner.c"),
         str(source / "host/coop_ledger.c"), str(mono), "-o", str(exe)] + flags + libs,
    ]
    for command in commands:
        r = subprocess.run(command, capture_output=True, text=True, timeout=300)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the world loopback fixture does not compile")
    print("compiled " + " ".join(flags))
    return exe


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or "clang")
    parser.add_argument("--source-root", type=Path, default=ROOT)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="longshot-coop-world-") as temp:
        exe = compile_fixture(args.cc, args.source_root, Path(temp))
        subprocess.run([str(exe)], check=True, timeout=300)
    print("PASS: the world engines over real sealed sessions: loss, reordering, duplicates, replay and forged senders")


if __name__ == "__main__":
    main()
