"""What a line of the logs leaves out, as the game writes its own (gpu/vk/compat/longshot_redact.h, the same rule and the
same output), on every line of every output: the home folder, as a whole, written ~ (%USERPROFILE% on Windows); the user's
name as a folder of any path <user>; a mount point's label <disk> (/mnt/<label>, /run/media/<user>/<label>); the host of a
UNC path <host> (\\\\HOST\\share, \\\\?\\UNC\\HOST\\share, //HOST/share); and a device's name <device> (controller "<name>",
audio: output on <name> (3 devices), audio in: <name> open (48000 Hz)). The rest of the line, the rest of each path too,
stays. make_game.py's --log file is written so: players attach it to build problems (the console, which the launcher reads,
is left as it is)."""
import os
import sys


def _sep(c):
    return c in "/\\"


def _name_char(c):
    return c.isascii() and c.isalnum() or c in "._-" or ord(c) >= 0x80


def _root_at(s, sep, lit):
    """the text ending at sep (a separator) is lit, a whole path's root"""
    rn = len(lit)
    if sep + 1 < rn or s[sep + 1 - rn:sep + 1] != lit:
        return False
    at = sep + 1 - rn
    return at == 0 or (not _name_char(s[at - 1]) and not _sep(s[at - 1]))


def _token_start(s, i):
    """i starts a token: the text before it is nothing, or a space or punctuation a path follows in a line; a share right
    after an arrow, a pipe or a colon is a path too, while a URL's "//" is not a UNC path"""
    if i == 0:
        return True
    c = s[i - 1]
    if c == ":":
        return not s.startswith("//", i)
    return c in " \t\"'([{=,;>|"


def _label_close(s, at):
    """the byte after a label's word keeps that word in the path: a separator, the line's end, or punctuation (a space before
    such punctuation too); a space before a separator is prose and keeps its word out"""
    if at >= len(s) or _sep(s[at]) or s[at] in "\r\n":
        return True
    if s[at] in "():,;.]}=":
        return True
    return s[at] == " " and at + 1 < len(s) and s[at + 1] in "():,;.]}="


def _label_end(s, i):
    """where a mount point's label ends: name characters (an apostrophe too) and, between words, a space that joins only when
    the word after it is part of the path (_label_close), so prose and punctuation after a label are left"""
    n = len(s)
    at = i
    while at < n and not _sep(s[at]):
        if _name_char(s[at]) or s[at] == "'":
            at += 1
            continue
        if s[at] == " " and at + 1 < n and (_name_char(s[at + 1]) or s[at + 1] == "'"):
            q = at + 1
            while q < n and (_name_char(s[q]) or s[q] == "'"):
                q += 1
            if _label_close(s, q):
                at = q
                continue
        break
    return at


def _mount_label(s, i):
    """i starts a path component (after its separator): whether it is a mount point's label"""
    if i < 5 or not _sep(s[i - 1]):
        return False
    k = i - 1
    n = 0
    while True:
        if n == 0 and _root_at(s, k, "/mnt/"):
            return True
        if n == 1 and (_root_at(s, k, "/media/") or _root_at(s, k, "/run/media/")):
            return True
        if n:
            return False
        p = k
        while p > 0 and not _sep(s[p - 1]):
            p -= 1
        if p == 0:
            return False
        k = p - 1
        n += 1


def _device_end(s, at, output):
    """where the name an audio line gives ends (None: no name here)"""
    n = len(s)
    if output:
        q = at
        while q + 2 < n:
            if s[q] == " " and s[q + 1] == "(":
                d = q + 2
                while d < n and "0" <= s[d] <= "9":
                    d += 1
                if d > q + 2 and s[d:d + 7] == " device":
                    return q
            q += 1
        return None
    q = s.find(" open (", at)                      # (the head's own shapes: open, is back at the line's end, why)
    if q >= 0:
        return q
    q = at
    while True:
        q = s.find(" is back", q)
        if q < 0:
            break
        if not s[q + 8:].strip("\r\n"):
            return q
        q += 1
    q = s.find(", tried again from time to time", at)
    if q < 0:
        return None
    c = s.find(": ", at)
    return c if 0 <= c < q else None


def _audio(s, at):
    """(the head's length, the name's end) when an audio line's name starts at at, else None"""
    for lit, output in (("audio: output on ", True), ("audio in: ", False)):
        if not s.startswith(lit, at):
            continue
        e = _device_end(s, at + len(lit), output)
        return None if e is None else (len(lit), e)
    return None


def _matches_at(s, at, what, windows):
    if not what or at + len(what) > len(s):
        return False
    for a, b in zip(s[at:at + len(what)], what):
        if _sep(a) and _sep(b):
            if not windows and a != b:
                return False
            continue
        if windows:
            # (ASCII letters only, as the C rule)
            a = a.lower() if "A" <= a <= "Z" else a
            b = b.lower() if "A" <= b <= "Z" else b
        if a != b:
            return False
    return True


def redact_line(line, home, user, windows):
    """line with home and user taken out (either may be empty), and a mount point's label, a UNC host and a device's name
    (a controller's, an audio device's) written <disk>, <host> and <device>"""
    home = home or ""
    while len(home) > 1 and _sep(home[-1]):
        home = home[:-1]
    with_home = len(home) > 1
    out, i, n = [], 0, len(line)
    while i < n:
        if (with_home and (i == 0 or (not _name_char(line[i - 1]) and not _sep(line[i - 1])))
                and _matches_at(line, i, home, windows) and (i + len(home) >= n or not _name_char(line[i + len(home)]))):
            out.append("%USERPROFILE%" if windows else "~")
            i += len(home)
            continue
        # (a mount point's label, before the user's name: /mnt/<label> is a label even when it is spelt as the user; a label
        # may hold spaces, so it runs to its end (_label_end))
        if not _sep(line[i]) and _mount_label(line, i):
            le = _label_end(line, i)
            if le > i:
                out.append("<disk>")
                i = le
                continue
        if (user and i > 0 and _sep(line[i - 1]) and _matches_at(line, i, user, windows)
                and (i + len(user) >= n or not _name_char(line[i + len(user)]))):
            out.append("<user>")
            i += len(user)
            continue
        # (the host of a UNC path: \\HOST\share, \\?\UNC\HOST\share (Windows's long-path form, host/nn_fs.c) and
        # //HOST/share; \\?\ alone is Windows's long-path prefix and names no host)
        if line[i] in "\\/" and _token_start(line, i):
            pn = 0
            if i + 2 < n and line[i] == "\\" and line[i + 1] == "\\":
                if line[i + 2] == "?" and i + 8 <= n and line[i + 4:i + 8].replace("/", "\\").upper() == "UNC\\":
                    pn = 8
                elif line[i + 2] != "." and _name_char(line[i + 2]):
                    pn = 2
            elif (i + 2 < n and line[i] == "/" and line[i + 1] == "/" and line[i + 2] != "."
                  and _name_char(line[i + 2])):
                pn = 2
            if pn:
                out.append(line[i:i + pn])
                out.append("<host>")
                i += pn
                while i < n and not _sep(line[i]):
                    i += 1
                continue
        # (the name a player gave their controller: hid: controller "<name>" ...)
        if line[i] == "c" and line.startswith('controller "', i):
            close = line.find('"', i + 12)
            if close >= 0:
                out.append('controller "<device>"')
                i = close + 1
                continue
        # (the name of a sound device: audio: output on <name> (3 devices), audio in: <name> open (48000 Hz))
        audio = _audio(line, i) if line[i] == "a" else None
        if audio:
            head, end = audio
            out.append(line[i:i + head])
            out.append("<device>")
            i = end
            continue
        out.append(line[i])
        i += 1
    return "".join(out)


def who(environ=None, windows=None):
    """(home, user, the home folder's own name when it differs from user, windows) for this PC"""
    environ = os.environ if environ is None else environ
    windows = sys.platform == "win32" if windows is None else windows
    if windows:
        home, user = environ.get("USERPROFILE", ""), environ.get("USERNAME", "")
    else:
        home, user = environ.get("HOME", ""), environ.get("USER", "")
        if not home or not user:
            try:
                import pwd
                pw = pwd.getpwuid(os.getuid())
                home, user = home or pw.pw_dir, user or pw.pw_name
            except (ImportError, KeyError, OSError):
                pass
    leaf = home.rstrip("/\\")
    leaf = leaf[max(leaf.rfind("/"), leaf.rfind("\\")) + 1:]
    folder = leaf if len(leaf) >= 2 and leaf != user else ""
    return home, user, folder, windows


def redact(line, here=None):
    """line without this PC's home folder and user name (here: who()'s answer, to reuse it)"""
    home, user, folder, windows = here or who()
    line = redact_line(line, home, user, windows)
    return redact_line(line, "", folder, windows) if folder else line


class RedactedLines:
    """A text file's write() that writes whole lines, each redacted; what is left without its line break goes out at close"""

    def __init__(self, f, here=None):
        self.f, self.here, self.rest = f, here or who(), ""

    def write(self, text):
        given = len(text)
        text = self.rest + text
        cut = text.rfind("\n") + 1
        if cut:
            self.f.write("".join(redact(l + "\n", self.here) for l in text[:cut - 1].split("\n")))
        self.rest = text[cut:]
        return given

    def flush(self):
        self.f.flush()

    def close(self):
        if self.rest:
            self.f.write(redact(self.rest, self.here))
            self.rest = ""
        self.f.flush()
