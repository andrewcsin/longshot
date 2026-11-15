"""host/options_read.h reads the player's longshot_options.ini (the path host/options_path.c gives) as the host's startup readers
always have: a key's last line winning, \\r\\n cut, a line longer than the buffer read in pieces
(each piece a line), a key that is only the start of another key not matching, nothing said by a missing file or an empty path.
One thing is new: a value ends at a \\r that no \\n follows too, for every reader (the ones that took a number read past it).

python -I -B tests/test_options_file.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    process_flags = (subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS) if os.name == "nt" else 0
    failures = []

    with tempfile.TemporaryDirectory(prefix="options-file-") as temporary:
        folder = Path(temporary).resolve()
        executable = folder / "fixture.exe"
        build = subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "host"),
                                str(ROOT / "tests/options_file_test.c"), "-o", str(executable)],
                               creationflags=process_flags, capture_output=True, text=True, encoding="utf-8",
                               errors="replace")
        if build.returncode:
            print(build.stdout + build.stderr, file=sys.stderr)
            raise SystemExit(1)

        ini = folder / "longshot_options.ini"
        exe = str(ini)

        def run(game_path, *command):
            result = subprocess.run([str(executable), game_path, *command], creationflags=process_flags,
                                    capture_output=True, text=True, encoding="utf-8", errors="replace")
            if result.returncode:
                failures.append("%s %s exited %d: %s" % (game_path, command, result.returncode, result.stderr))
            return result.stdout.splitlines()

        def check(name, got, want):
            if got != want:
                failures.append("%s: got %r, want %r" % (name, got, want))

        # (the file's text, the key, what hos_options_text says, what hos_options_int says with 7 as the default;
        # the line buffer holds 79 characters)
        texts = [
            ("key absent", b"other=1\n", "output_res", ["not found"], "7"),
            ("empty file", b"", "output_res", ["not found"], "7"),
            ("one line", b"output_res=3\n", "output_res", ["found: 3"], "3"),
            ("no line end", b"output_res=3", "output_res", ["found: 3"], "3"),
            ("repeated: the last wins", b"output_res=1\noutput_res=2\noutput_res=4\n", "output_res", ["found: 4"], "4"),
            ("repeated, other keys after", b"a=1\na=2\nb=9\n", "a", ["found: 2"], "2"),
            ("crlf", b"output_res=1920x1080\r\nhandheld_profile=1\r\n", "output_res", ["found: 1920x1080"], "1920"),
            ("crlf on the last line", b"handheld_profile=1\r\n", "handheld_profile", ["found: 1"], "1"),
            ("a bare cr", b"a=5\rb=6\n", "a", ["found: 5"], "5"),
            ("empty value", b"output_res=\n", "output_res", ["found: "], "0"),
            ("a value with an =", b"key=a=b\n", "key", ["found: a=b"], "0"),
            ("not a number", b"a=xyz\n", "a", ["found: xyz"], "0"),
            ("negative", b"a=-4\n", "a", ["found: -4"], "-4"),
            ("the key is the start of another", b"output_res_x=5\n", "output_res", ["not found"], "7"),
            ("another key is the start of the key", b"output_re=5\n", "output_res", ["not found"], "7"),
            ("a longer key does not hide the key", b"output_res_x=5\noutput_res=2\noutput_res_x=6\n", "output_res",
             ["found: 2"], "2"),
            ("the key in a value", b"x=output_res=5\n", "output_res", ["not found"], "7"),
            ("no = on the line", b"output_res\n", "output_res", ["not found"], "7"),
            ("a line past the buffer is cut", b"a=" + b"x" * 100 + b"\n", "a", ["found: " + "x" * 77], "0"),
            ("the first piece of a long line", b"a=1" + b"z" * 100 + b"\n", "a", ["found: 1" + "z" * 76], "1"),
            ("the rest of a long line is a line", b"z" * 79 + b"output_res=6\n", "output_res", ["found: 6"], "6"),
            ("a line that just fits", b"a=" + b"5" * 76 + b"\nb=2\n", "b", ["found: 2"], "2"),
        ]
        for name, content, key, want_text, want_int in texts:
            ini.write_bytes(content)
            check("text, " + name, run(exe, "text", key), want_text)
            check("int, " + name, run(exe, "int", key, "7"), [want_int])

        ini.unlink()
        check("text, no file", run(exe, "text", "output_res"), ["not found"])
        check("int, no file", run(exe, "int", "output_res", "7"), ["7"])
        check("each, no file", run(exe, "each", "80"), ["no file"])
        check("text, empty path", run("", "text", "output_res"), ["not found"])
        check("int, empty path", run("", "int", "output_res", "7"), ["7"])
        check("each, empty path", run("", "each", "80"), ["no file"])

        # (a visit's key is what is before the first =, its value up to the line end; a line without an = is skipped)
        ini.write_bytes(b"a=1\r\n\r\nno equals\n=bare\npad_a=3,4\nb=\nc=d=e\n")
        check("each", run(exe, "each", "80"), ["a|1", "|bare", "pad_a|3,4", "b|", "c|d=e"])

        # (the line buffer is the caller's: 128 holds a line of 100 characters whole, 80 reads it in pieces)
        ini.write_bytes(b"discord_app_id=" + b"1" * 85 + b"\nafter=1\n")
        check("each, 128", run(exe, "each", "128"), ["discord_app_id|" + "1" * 85, "after|1"])
        check("each, 80", run(exe, "each", "80"), ["discord_app_id|" + "1" * 64, "after|1"])
        ini.write_bytes(b"a=1\n" + b"x" * 80 + b"\nb=2\n")
        check("each, a piece without an =", run(exe, "each", "80"), ["a|1", "b|2"])
        ini.write_bytes(b"x" * 79 + b"b=2\n")
        check("each, a line end past the buffer", run(exe, "each", "80"), ["b|2"])

    if failures:
        print("\n".join("FAIL: " + f for f in failures), file=sys.stderr)
        raise SystemExit(1)
    print("options file reader ok")


if __name__ == "__main__":
    main()
