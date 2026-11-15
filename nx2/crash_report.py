"""A crash report from a game folder, for the game's crash window (host/hos_crash_dialog.c, docs/crash-report-window.md):
what its Report automatically button shows the player, and sends only when they press Send. No UI here: the Longshot Launcher
runs this file with the build's own Python (the game folder has none) for the window, and the tests import it.

The report is built from what is on disk, never from the crashed process:

- the crash record the game wrote (bug-reports/pending/crash-<UTC>.txt, host/hos_crash_record.c): its run_id names the run;
- that run's log (logs/longshot_log.txt or a rotated longshot_log.<n>.txt, found by its run_id: line), its first line (the
  version and its source fingerprint), its report: lines (the system, the CPU, the GPU, the renderer: the game logs them
  at startup), its last map: line (before any, "Preparing shaders" or "Title and intro") and its CRASH: lines;
- longshot_options.ini (the one the run's log names, in the user folder since #729; else the game folder's): every setting,
  defaults included; longshot_defaults.ini, when the game wrote it, says which differ;
- longshot_version.txt's source= line (a release's fingerprint, from its signed VERSION file) for the release flag.

What it never holds: the register and memory rows of the crash (the game's memory), the bindings, the microphone's name,
the hardware hashes, anything else from the game folder, and the user's name in paths (~, %USERPROFILE%, <user>).

    python -I nx2/crash_report.py <game folder> [--record <name>]   prints the report, sends nothing (the newest crash
                                                                    record without --record)

For the crash window (through the launcher's --crash-preview and --crash-send):
    python -I nx2/crash_report.py <game folder> --record <name> --preview <payload.json> <shown.txt> [--card <card.json>]
        writes the exact report that would be sent, and the text the window shows of it (with --card, its card as data,
        which the launcher's window says in the player's language); nothing sent. Exit 1, with the reason in <shown.txt>,
        when the record has no report to send (an unclean end, or a run whose log is gone)
    python -I nx2/crash_report.py <game folder> --record <name> --send-file <payload.json> --answer <answer.txt>
        posts <payload.json> as it is (what the player was shown) and writes the answer as the records' "key: value" lines:
        sent: yes|no, said: why (not sent) or the comment's link, link: where the window's Open it goes. Once sent, the
        answer is kept as bug-reports/sent/<name>, which is how the window knows not to offer Send again
"""
import json
import os
import platform
import re
import sys
import urllib.error
import urllib.request



sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from addresses import address  # noqa: E402

ENDPOINT = address("crash_reports")
ISSUE_URL = address("crash_issue")   # (where the reports are: comment_link)
PENDING = os.path.join("bug-reports", "pending")   # (the game's crash records: host/hos_crash_record.c)
SENT = os.path.join("bug-reports", "sent")   # (the answers of the reports sent, by record name: Send is offered once)
SENT_KEPT = 50
RECORD_NAME = re.compile(r"^crash-\d{8}T\d{6}Z(?:-\d+-\d+)?\.txt$")   # (host/hos_crash_dialog.h hos_crash_record_name)
# (the game's logs: logs/ since host/game_layout.c, beside the game before it; the four runs before as .1 to .4)
LOG_DIRS = ["logs", ""]
LOGS = ["longshot_log.txt"] + ["longshot_log.%d.txt" % k for k in range(1, 5)]
OPTIONS, DEFAULTS, VERSION_FILE = "longshot_options.ini", "longshot_defaults.ini", "longshot_version.txt"
# (host/options_path.c logs the file it chose: in the user folder since #729, "none (...)" when there is none)
OPTIONS_LINE = re.compile(r"options: the settings file is (none \(.*|.+?longshot_options\.ini)\s*$")

# The relay's limits (Longshot-api's telemetry/crash/report.go): a report past them is cut there anyway
FIELD_LIMITS = {"version": 40, "os": 200, "renderer": 120, "gpu": 200, "cpu": 200, "map": 120, "options": 4000}
LINE_LIMIT, CRASH_LINES, TAIL_LINES = 300, 80, 150
VERSION_OK = re.compile(r"[^0-9A-Za-z.+_-]")

FIRST_LINE = re.compile(r"\blongshot (\S+)(?: \(source ([0-9a-f]+)\))?")
REPORT_LINE = re.compile(r"\breport: (os|cpu|gpu|renderer) (.+)")
MAP_LINE = re.compile(r"\bmap: (.+)")
# (before the first map: the shaders' preparation, from its first progress line to "the shaders took", then the title and
# intro; the same names as the performance summary's, #206)
PREPARING_SHADERS, TITLE_AND_INTRO = "Preparing shaders", "Title and intro"
PREP_LINE = re.compile(r"\bvk: (?:start-up: |preparation: |preparing program |shader preparation )")
PREP_END = re.compile(r"\bvk: (?:start-up: the shaders took |preparation: done|shader preparation stopped )")
CRASH_START = re.compile(r"CRASH: exception 0x[0-9a-fA-F]+ ")
CRASH_LINE = re.compile(r"(?:^|\] )(CRASH: .*)")
# (a place in a library is logged with its path on Linux, "at /usr/lib/libc.so.6+0xb5a22": the relay takes the module's name)
PLACE_PATH = re.compile(r"(?<= at )\S*[/\\](?=[^/\\\s]+\+0x)")
# (and a place in no module, "at ?+0x10" (a jump to a bad address): the relay takes [A-Za-z0-9_.-] names, so "unknown")
PLACE_MODULE = re.compile(r"(?<= at )([^\s+]*)(?=\+0x[0-9a-fA-F]+(?:\s|$))")


def place_module(m):
    name = re.sub(r"[^A-Za-z0-9_.-]", "", m.group(1))[:64]
    return name or "unknown"
# (the rows that hold the game's memory: the registers, and the memory x0, x1 and x19 point to)
MEMORY_ROWS = re.compile(r"CRASH: +x\d|CRASH: \[x\d+\+")
# A release's version (docs/versioning.md): a stable, a release candidate, a nightly. Anything else is not a release
RELEASE_VERSION = re.compile(r"^v?\d+\.\d+\.\d+(?:-rc\.\d+)?$|^nightly-\d+-[0-9a-f]{8}$")
# The settings a report holds: the menu's rows (a number or a size) and these four; never the bindings, the microphone's
# name or the hardware hashes (auto_for, auto_tuned)
SETTING = re.compile(r"^([a-z0-9_]+)=(-?\d+|\d+x\d+|\d+,\d+)$")
NOT_SENT = re.compile(r"^(key_|pad_)|^(microphone_device|auto_for|auto_tuned)$")

# (most specific first: /var/home/<name> before /home/<name>, and a drive's \home\<name> before either matches its tail)
HOMES = [  # (Wine and Proton: the Linux side through a drive, Z:\home\<name>\Games\Longshot, while the prefix's own home
         # is C:\users\steamuser)
         # (a drive is a letter on its own: file:///home/<name> is a URL's path, not a drive e:)
         (re.compile(r"(?<![A-Za-z0-9])[A-Za-z]:[\\/]+(?:var[\\/]+)?home[\\/]+[^\\/\s]+", re.I), "~"),
         (re.compile(r"(?<![A-Za-z0-9])[A-Za-z]:[\\/]+Users[\\/]+[^\\/\s]+", re.I), "%USERPROFILE%"),
         (re.compile(r"/var/home/[^/\s]+"), "~"), (re.compile(r"/home/[^/\s]+"), "~"), (re.compile(r"/Users/[^/\s]+"), "~")]
CONTROL = re.compile(r"[\x00-\x08\x0b-\x1f\x7f]")


# Words of the report's own lines (the system, the CPU, the GPU, the renderer) that are also user names
COMMON_WORDS = {"deck", "steam", "arch", "linux", "ubuntu", "fedora", "debian", "mint", "manjaro", "bazzite", "nobara",
                "cachyos", "windows", "wine", "vulkan", "intel", "amd", "nvidia", "radeon", "game", "games", "gamer",
                "user", "admin", "player"}


def redact(text, home=None, user=None):
    """The user's home and name out of a line, as the game's bug report does (gpu/vk/vk_bug_report.cpp redact), then any
    home folder by its shape"""
    home = (os.path.expanduser("~") if home is None else home).rstrip("/\\")
    if user is None:
        user = os.path.basename(home)
    if len(home) > 1:
        text = re.sub(r"(?<![\w/\\])" + re.escape(home) + r"(?![\w])", "~", text)
    if user:
        text = re.sub(r"(?<=[/\\])" + re.escape(user) + r"(?![\w])", "<user>", text)
    if user and len(user) >= 3:   # (and as a word of its own anywhere, in any case, as in a folder named -home-alice- or
        # "Alice's PC": not inside a longer word, and not a name so short it is a common one. A user name that is also a
        # word the report's own lines use (a Steam Deck's user is deck) is matched in its own case only, so the system
        # line keeps its "Steam Deck" and "Arch Linux")
        flags = 0 if user.lower() in COMMON_WORDS else re.I
        text = re.sub(r"(?<![A-Za-z0-9])" + re.escape(user) + r"(?![A-Za-z0-9])", "<user>", text, flags=flags)
    for pattern, replacement in HOMES:
        text = pattern.sub(replacement, text)
    return text


# The names of the player's devices in the log (host/nn_audio.c: "audio: output on Jane's AirPods (3 devices), stereo"): a
# name the player gave them, so never sent. The microphone's is the options file's microphone_device (devices())
DEVICE_LINES = [(re.compile(r"(audio: output on ).*?( \(\d+ devices?\))"), r"\1<device>\2"),
                # (host/nn_audio_in.c: the microphone by name, "audio in: <name> open (48000 Hz, ...)", "... is back", "...
                # <why>: ..., tried again": a microphone picked earlier in the session is not the options file's now)
                (re.compile(r"(audio in: ).+?( open \(\d+ Hz)"), r"\1<device>\2"),
                (re.compile(r"(audio in: ).+?( is back)$"), r"\1<device>\2"),
                (re.compile(r"(audio in: ).+?(: .*, tried again from time to time)$"), r"\1<device>\2")]


def clean(text, limit, home=None, user=None, devices=()):
    text = CONTROL.sub("", text)
    for pattern, replacement in DEVICE_LINES:
        text = pattern.sub(replacement, text)
    for name in devices:
        text = text.replace(name, "<device>")
    return redact(text, home, user).strip()[:limit]


def options_file(folder, lines=()):
    """The settings file the crashed run played with: the one its log names (host/options_path.c: in the user folder when the
    launcher gave --user), None when it says there was none, else the game folder's, where a build from before kept it"""
    for line in reversed(list(lines)):
        m = OPTIONS_LINE.search(line)
        if m:
            return None if m.group(1).startswith("none (") else m.group(1)
    return os.path.join(folder, OPTIONS)


def devices(folder, lines=()):
    """The device names the options file holds (microphone_device=<name>), to leave out of every line"""
    names = []
    for line in read_lines(options_file(folder, lines)) or []:
        if line.startswith("microphone_device="):
            name = line.split("=", 1)[1].strip()
            if len(name) >= 3:
                names.append(name)
    return names


def read_lines(path):
    if not path:
        return None
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read().splitlines()
    except OSError:
        return None


class NoReport(Exception):
    """A record with nothing to send: the reason, for the window"""


def record(folder, name):
    """A crash record's "key: value" lines, as a dict; None when it isn't a crash record (an unclean end has no crash to
    report: the window still shows it, without Send)"""
    if not RECORD_NAME.match(name or ""):
        return None
    lines = read_lines(os.path.join(folder, PENDING, name))
    if not lines or lines[0] != "Longshot crash record 1":
        return None
    return dict(line.split(": ", 1) for line in lines[1:] if ": " in line)


def newest_record(folder):
    """The newest crash record's name, None without one"""
    try:
        names = sorted(n for n in os.listdir(os.path.join(folder, PENDING)) if RECORD_NAME.match(n))
    except OSError:
        return None
    return names[-1] if names else None


def run_log(folder, run_id):
    """The log of the run: (path, lines) of the one whose run_id: line (the second) is this run's, newest first; (None,
    None) when none is (the four runs since moved it out)"""
    if not re.fullmatch(r"[0-9a-f]{32}", run_id or ""):
        return None, None
    want = "run_id: " + run_id
    for sub in LOG_DIRS:
        for name in LOGS:
            path = os.path.join(folder, sub, name)
            lines = read_lines(path)
            if lines and any(line.endswith(want) for line in lines[:5]):
                return path, lines
    return None, None


def crash_lines(folder, name):
    """The crashed run's log lines, for build(): raises NoReport with the reason the window shows"""
    r = record(folder, name)
    if r is None:
        raise NoReport("This is not a crash record, so there is no crash report to send.")
    _path, lines = run_log(folder, r.get("run_id", ""))
    if not lines:
        raise NoReport("The log of the run that crashed is gone (four runs since), so there is no report to send.")
    if not any(CRASH_START.search(line) for line in lines):
        raise NoReport("The log of the run that crashed has no crash in it, so there is no report to send.")
    return lines


def sent_answer(folder, name):
    """The answer kept when this record's report was sent ("key: value" lines), None when it wasn't"""
    if not RECORD_NAME.match(name or ""):
        return None
    lines = read_lines(os.path.join(folder, SENT, name))
    return "\n".join(lines) if lines else None


def read_settings(path):
    lines = read_lines(path) or []
    out = []
    for line in lines:
        m = SETTING.match(line.strip())
        if m and not NOT_SENT.search(m.group(1)):
            out.append((m.group(1), m.group(2)))
    return out


def settings(folder, lines=()):
    """Every setting, defaults included: [(key, value, changed)], the changed ones first. Without an options file yet (a
    crash before the first save) the defaults are the settings. lines: the crashed run's log, which names its file"""
    current = read_settings(options_file(folder, lines))
    defaults = dict(read_settings(os.path.join(folder, DEFAULTS)))
    if not current:
        current = sorted(defaults.items())
    rows = [(k, v, k in defaults and defaults[k] != v) for k, v in current]
    return sorted(rows, key=lambda r: (not r[2], r[0]))


def this_os():
    """The system, as the game's report: line words it (gpu/vk/vk_bug_report.cpp os_text), for a run whose log has none (the
    Vulkan renderer never started: no driver, or WebGPU). The window runs on the PC that crashed"""
    if sys.platform == "win32":
        v = sys.getwindowsversion()
        name = ("Windows 11" if v.build >= 22000 else "Windows 10") if v.major == 10 else "Windows %d.%d" % (v.major, v.minor)
        text = "%s (build %d)" % (name, v.build)
        try:   # (", Wine x", as os_text says it)
            import ctypes
            wine = ctypes.WinDLL("ntdll").wine_get_version
            wine.restype = ctypes.c_char_p
            text += ", Wine " + wine().decode()
        except (AttributeError, OSError, ImportError):
            pass
        return text
    name = "Linux"
    for path in ("/etc/os-release", "/usr/lib/os-release"):
        for line in read_lines(path) or []:
            if line.startswith("PRETTY_NAME="):
                name = line[12:].strip().strip("\"'") or name
        if name != "Linux":
            break
    text = "%s (Linux %s)" % (name, platform.release())
    desktop, session = os.environ.get("XDG_CURRENT_DESKTOP"), os.environ.get("XDG_SESSION_TYPE")
    if desktop:   # (the desktop and its display protocol, then the AppImage, as os_text)
        text += ", %s%s" % (desktop, " (%s)" % session if session else "")
    if os.environ.get("APPIMAGE"):
        text += ", the AppImage"
    return text


def this_cpu():
    """The processor's name, threads and RAM, as the report: line words it (cpu_text), for a run whose log has none"""
    name = ""
    if sys.platform == "win32":
        try:
            import winreg
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"HARDWARE\DESCRIPTION\System\CentralProcessor\0") as k:
                name = winreg.QueryValueEx(k, "ProcessorNameString")[0]
        except OSError:
            pass
    else:
        for line in read_lines("/proc/cpuinfo") or []:
            if line.startswith("model name"):
                name = line.split(":", 1)[1]
                break
    name = " ".join(name.split()) or "an unknown CPU"
    ram = ram_bytes()
    return "%s (%d threads)%s" % (name, os.cpu_count() or 1, ", %d GB" % ((ram + (1 << 29)) >> 30) if ram else "")


def ram_bytes():
    """The PC's RAM, 0 when it can't be read"""
    if sys.platform == "win32":
        try:
            import ctypes

            class Status(ctypes.Structure):
                _fields_ = [("length", ctypes.c_ulong), ("load", ctypes.c_ulong), ("total", ctypes.c_ulonglong),
                            ("avail", ctypes.c_ulonglong), ("page_total", ctypes.c_ulonglong),
                            ("page_avail", ctypes.c_ulonglong), ("virtual_total", ctypes.c_ulonglong),
                            ("virtual_avail", ctypes.c_ulonglong), ("extended", ctypes.c_ulonglong)]
            s = Status()
            s.length = ctypes.sizeof(s)
            return s.total if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(s)) else 0
        except (AttributeError, OSError):
            return 0
    try:
        return os.sysconf("SC_PHYS_PAGES") * os.sysconf("SC_PAGE_SIZE")
    except (ValueError, OSError, AttributeError):
        return 0


def release_source(folder):
    for line in read_lines(os.path.join(folder, VERSION_FILE)) or []:
        if line.startswith("source="):
            return line[7:].strip()
    return ""


def build(folder, lines, home=None, user=None):
    """The report, as the relay takes it, from the crashed run's log lines and the game folder"""
    names = devices(folder, lines)
    version, source = "", ""
    for line in lines[:5]:
        m = FIRST_LINE.search(line)
        if m:
            version, source = m.group(1), m.group(2) or ""
            break
    start = next(i for i, line in enumerate(lines) if CRASH_START.search(line))
    found = {}
    place = TITLE_AND_INTRO
    for line in lines[:start]:
        m = REPORT_LINE.search(line)
        if m:
            found[m.group(1)] = m.group(2)
        m = MAP_LINE.search(line)
        if m:
            place = m.group(1)
        elif PREP_END.search(line):
            place = TITLE_AND_INTRO
        elif PREP_LINE.search(line) and place == TITLE_AND_INTRO:
            place = PREPARING_SHADERS
    crash = []
    for line in lines[start:]:
        m = CRASH_LINE.search(line)
        if m and not MEMORY_ROWS.search(m.group(1)):
            line = PLACE_PATH.sub("", m.group(1))
            if CRASH_START.search(line):
                line = PLACE_MODULE.sub(place_module, line, count=1)
            crash.append(clean(line, LINE_LIMIT, home, user, names))
    rows = settings(folder, lines)
    options = ""
    for key, value, _changed in rows:
        if len(options) + len(key) + len(value) + 2 > FIELD_LIMITS["options"]:
            break
        options += "%s=%s\n" % (key, value)
    expected = release_source(folder)
    report = {
        "version": (VERSION_OK.sub("_", version) or "unknown")[:FIELD_LIMITS["version"]],
        # (a release's version, and the sources it was built from are the release's own: an edit changes the fingerprint)
        "release": bool(RELEASE_VERSION.match(version) and expected and source == expected),
        "os": clean(found.get("os") or this_os(), FIELD_LIMITS["os"], home, user),
        "renderer": clean(found.get("renderer", ""), FIELD_LIMITS["renderer"], home, user),
        "gpu": clean(found.get("gpu", ""), FIELD_LIMITS["gpu"], home, user),
        "cpu": clean(found.get("cpu") or this_cpu(), FIELD_LIMITS["cpu"], home, user),
        "map": clean(place, FIELD_LIMITS["map"], home, user),
        "crash": crash[:CRASH_LINES],
        "log_tail": [clean(line, LINE_LIMIT, home, user, names) for line in lines[max(0, start - TAIL_LINES):start]],
        "options": options.rstrip("\n"),
    }
    return report


def summary(report):
    """The crash in one line, as the window's Crash row and the relay's heading say it"""
    m = re.search(r"CRASH: exception (0x[0-9a-fA-F]+) \((read|write) [^)]*\) at (\S+)", report["crash"][0] if report["crash"] else "")
    return "%s (%s) at %s" % m.groups() if m else "unknown"


def card(report, rows):
    """The window's "What the report holds" rows: (name, value, what Show opens: None,
    "settings" or "log"). rows are settings()'s."""
    changed = sum(1 for _k, _v, c in rows if c)
    return [("Version", report["version"], None),
            ("Release build", "Yes" if report["release"] else "No (a local or modified build)", None),
            ("Operating system", report["os"] or "not known", None),
            ("Renderer", report["renderer"] or "not known", None),
            ("Graphics card", report["gpu"] or "not known", None),
            ("CPU and RAM", report["cpu"] or "not known", None),
            ("Map", report["map"] or "not known", None),
            ("Settings", "%d, %d changed from the defaults" % (len(rows), changed), "settings"),
            ("Crash", summary(report), "log"),
            ("Log", "%d lines before the crash" % len(report["log_tail"]), "log")]


def settings_text(rows):
    """The settings' Show: one key=value a line, the changed ones marked"""
    return "\n".join("%s=%s%s" % (k, v, "    (changed)" if changed else "") for k, v, changed in rows) or "(none)"


def log_text(report):
    """The crash's and the log's Show: the crash lines, then the log lines before it"""
    return "\n".join(report["crash"] + ["", "--- the %d log lines before it ---" % len(report["log_tail"])] +
                     report["log_tail"])


def issue_place():
    """Where the reports are posted, for the windows' text: "git.magicbean.dev, on issue #81" from crash_issue, "" without
    one"""
    m = re.match(r"https?://([^/]+)/.*/issues/(\d+)$", ISSUE_URL)
    return "%s, on issue #%s" % m.groups() if m else ""


def issue_number():
    """crash_issue's number, as the Sent page's link says it ("See it on #81"); "" without one"""
    m = re.search(r"/issues/(\d+)$", ISSUE_URL)
    return m.group(1) if m else ""


def comment_link(link):
    """Where the Sent page's link goes: the report's own comment on #81 (the relay's answer, the comment it posted or added
    this crash to), else #81 itself; never anywhere else, whatever the answer says"""
    if ISSUE_URL and link and link.startswith(ISSUE_URL + "#issuecomment-") and link[len(ISSUE_URL) + 14:].isdigit():
        return link
    return ISSUE_URL


def send(report, url=ENDPOINT, timeout=10):
    """Posts the report: (True, the comment's link, False), or (False, why, for the player, whether trying again could
    help: yes when the server could not be reached or was busy, no when it refused the report)"""
    if not url:   # (no crash_reports in nx2/addresses.ini)
        return False, "No crash server is set (nx2/addresses.ini), so nothing was sent.", True
    req = urllib.request.Request(url, data=json.dumps(report).encode(), method="POST",
                                 headers={"Content-Type": "application/json", "User-Agent": "longshot-crash-report"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            try:   # (2xx: the relay posted it. An answer cut short or not its JSON still means sent: no link, never again)
                answer = json.loads(resp.read() or "{}")
                return True, answer.get("comment", "") if isinstance(answer, dict) else "", False
            except Exception:
                return True, "", False
    except urllib.error.HTTPError as e:
        try:
            why = json.loads(e.read() or "{}").get("error", "")
        except ValueError:
            why = ""
        if e.code == 429:
            return False, "The crash server is busy. Nothing was sent: try again in a minute.", True
        return False, "The crash server refused the report (%d%s)." % (e.code, ": " + why if why else ""), False
    except (urllib.error.URLError, OSError) as e:
        return False, "Couldn't reach the crash server (%s). Nothing was sent." % (
            getattr(e, "reason", e)), True
    except Exception as e:   # (before any answer, anything else that went wrong: the windows wait for an answer, never a
        # thread that ends without saying)
        return False, "The report could not be sent (%s)." % (
            type(e).__name__), True


def shown_text(report, rows):
    """What the window shows of the report before Send: the card's rows, the crash's lines (the first ones), and how many
    log lines go with it. The whole report is the payload file, which "Show all of it" opens"""
    out = ["%s: %s" % (name, value) for name, value, _show in card(report, rows)]
    crash = report["crash"][:12]
    out += ["", "The crash:"] + crash
    if len(report["crash"]) > len(crash):
        out.append("(and %d more lines of it)" % (len(report["crash"]) - len(crash)))
    out += ["", "and the %d log lines before it, and every setting (Show all of it)." % len(report["log_tail"])]
    return "\n".join(out) + "\n"


def write_text(path, text):
    """Written whole or not at all: a window reads it the moment this process ends"""
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    os.replace(tmp, path)


def one_line(text):
    return " ".join(str(text).split())


def card_data(report, rows):
    """--card: what the card shows, as data, for a window that says it in the player's language (the Longshot Launcher's):
    the report's own fields, the counts card() makes text of, and what each Show opens"""
    return {"version": report["version"], "release": report["release"], "os": report["os"], "renderer": report["renderer"],
            "gpu": report["gpu"], "cpu": report["cpu"], "map": report["map"], "settings": len(rows),
            "changed": sum(1 for _k, _v, c in rows if c), "crash": summary(report), "log_lines": len(report["log_tail"]),
            "settings_text": settings_text(rows), "log_text": log_text(report), "issue_place": issue_place(),
            "issue_number": issue_number()}


def preview(folder, name, payload_path, shown_path, card_path=None):
    """--preview: the report, exactly as it would be sent, and the window's text of it (and, with --card, its card as data);
    nothing sent. False (the reason in shown_path) when there's nothing to send"""
    try:
        lines = crash_lines(folder, name)
        report = build(folder, lines)
    except NoReport as e:
        write_text(shown_path, str(e) + "\n")
        return False
    rows = settings(folder, lines)
    write_text(payload_path, json.dumps(report, indent=1) + "\n")
    write_text(shown_path, shown_text(report, rows))
    if card_path:
        write_text(card_path, json.dumps(card_data(report, rows), indent=1) + "\n")
    return True


def send_file(folder, name, payload_path, answer_path):
    """--send-file: posts the payload the player was shown, as it is, and writes the answer; once sent, kept in
    bug-reports/sent/ (the newest SENT_KEPT). True when it was sent"""
    if sent_answer(folder, name) is not None:
        ok, said = False, "This report was sent already."
    else:
        try:
            with open(payload_path, encoding="utf-8") as f:
                report = json.load(f)
        except (OSError, ValueError) as e:
            report, ok, said = None, False, "The report to send could not be read (%s)." % type(e).__name__
        if report is not None:
            ok, said, _keep = send(report)
    answer = "sent: %s\nsaid: %s\nlink: %s\n" % ("yes" if ok else "no", one_line(said), comment_link(said) if ok else "")
    write_text(answer_path, answer)
    if ok:
        sent = os.path.join(folder, SENT)
        try:
            os.makedirs(sent, exist_ok=True)
            write_text(os.path.join(sent, name), answer)
            old = sorted(n for n in os.listdir(sent) if RECORD_NAME.match(n))
            for n in old[:-SENT_KEPT]:
                os.remove(os.path.join(sent, n))
        except OSError:
            pass
    return ok


def option(args, key, count=1):
    """The count values after --key, None when it isn't there (or is cut short)"""
    if key not in args:
        return None
    i = args.index(key)
    values = args[i + 1:i + 1 + count]
    return values if len(values) == count and not any(v.startswith("--") for v in values) else None


def main():
    args = sys.argv[1:]
    if not args or args[0].startswith("--"):
        sys.exit(__doc__)
    folder = args[0]
    name = (option(args, "--record") or [None])[0]
    if "--preview" in args:
        out = option(args, "--preview", 2)
        if not out or not name:
            sys.exit(__doc__)
        card = option(args, "--card")
        try:
            ok = preview(folder, name, *out, card_path=card[0] if card else None)
        except Exception as e:   # (an answer the window can show, never a traceback)
            write_text(out[1], "The crash report could not be made (%s: %s).\n" % (type(e).__name__, e))
            ok = False
        sys.exit(0 if ok else 1)
    if "--send-file" in args:
        payload, answer = option(args, "--send-file"), option(args, "--answer")
        if not payload or not answer or not name:
            sys.exit(__doc__)
        sys.exit(0 if send_file(folder, name, payload[0], answer[0]) else 1)
    name = name or newest_record(folder)
    try:
        report = build(folder, crash_lines(folder, name))
    except NoReport as e:
        sys.exit("%s: %s" % (name or "no crash record", e))
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
