"""scripts/coop_relay.py's own main(), unchanged, with two additions for the soak (tests/soak_coop.py): SIGUSR1 prints a line
"relay-stat {json}" with the sizes of every table the Relay keeps, and SOAK_JOIN_RATE / SOAK_JOIN_BURST in the environment
replace the network's join budget (the script has no switch for it: a soak of hundreds of joins a minute from one address
would otherwise be refused after twenty). Every other argument is the script's.

    python -I tests/soak_relay.py --host 127.0.0.1 --port 24680 [the script's other options]
"""
import importlib.util
import json
import os
import signal
import sys
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "coop_relay.py"
spec = importlib.util.spec_from_file_location("coop_relay", SCRIPT)
cr = importlib.util.module_from_spec(spec)
sys.modules["coop_relay"] = cr
spec.loader.exec_module(cr)

RELAYS = []


class SoakRelay(cr.Relay):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        rate = os.environ.get("SOAK_JOIN_RATE")
        if rate:
            self.join_limit = (float(rate), float(os.environ.get("SOAK_JOIN_BURST", rate)))
        RELAYS.append(self)


def proc_status():
    out = {}
    with open("/proc/self/status") as f:
        for line in f:
            if line.startswith(("VmRSS:", "Threads:")):
                key, value = line.split(":")
                out[key] = int(value.split()[0])
    return out


def dump(_signum, _frame):
    r = RELAYS[0]
    rooms = list(r.rooms.values())
    status = proc_status()
    print("relay-stat " + json.dumps({
        "rooms": len(rooms), "locators": len(r.locators), "by_addr": len(r.by_addr), "prefix_rooms": len(r.prefix_rooms),
        "join_buckets": len(r.join_buckets), "challenge_buckets": len(r.challenge_buckets), "reply_buckets": len(r.reply_buckets),
        "failed": len(r.failed), "members_total": sum(len(x.members) for x in rooms), "members_live": sum(len(x.live()) for x in rooms),
        "sessions": sum(len(x.sessions) for x in rooms), "removals": sum(x.removals for x in rooms), "blocks": sys.getallocatedblocks(),
        "rss_kb": status.get("VmRSS"), "threads": status.get("Threads"), "fds": len(os.listdir("/proc/self/fd")),
        "stats": r.stats}), flush=True)


cr.Relay = SoakRelay
signal.signal(signal.SIGUSR1, dump)
sys.argv[0] = str(SCRIPT)
sys.exit(cr.main())
