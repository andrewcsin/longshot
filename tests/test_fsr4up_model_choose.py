"""fsr4up-vk's FSR 4 network is chosen once, before any thread runs (host/hos_main.c fsr4up_model_choose).

On Linux the FSR 4 library beside the game can be fsr4up-vk's, whose only selector is the environment's FSR4UP_INT8, read
each time it makes a context. Writing the environment while the game's threads read it is a race (setenv against getenv),
so the renderer never writes it: the Linux main sets it once from the FSR 4 model row, and a change of the row applies
after a restart. This cuts fsr4up_model_choose out of hos_main.c and runs it:
 - the row's Lite (fsr4_model=1) sets FSR4UP_INT8=lite and names it in LONGSHOT_DRIVER_ENV_SET, after what is named there;
 - the row's Auto sets nothing (the library's own pick);
 - RX_VK_FSR4_MODEL goes over the row, read as the renderer reads it (lite or 1; anything else is Auto);
 - a FSR4UP_INT8 the player set, an empty one too, is left as it is and is not named;
and checks that it runs after longshot_env.txt and the settings file's choice and before the window and the game's thread,
that setenv's result is looked at, that gpu/vk/vk_fsr4.cpp writes no environment, and that the row takes a restart on Linux.
python -I -B tests/test_fsr4up_model_choose.py [--cxx c++]
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
RUN_ALL_SKIP = {"windows": "the Linux main's code (setenv, unsetenv)"}

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r"""
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
int hos_ini_option(const char *key, int otherwise) {   // (the settings file's line, as the test gives it)
    const char *saved = getenv("TEST_SAVED_FSR4_MODEL");
    return !strcmp(key, "fsr4_model") && saved ? atoi(saved) : otherwise;
}
%s
int main() {
    fsr4up_model_choose();
    for (const char *name : {"FSR4UP_INT8", "LONGSHOT_DRIVER_ENV_SET"}) {
        const char *v = getenv(name);
        printf("%%s=%%s\n", name, v ? (*v ? v : "(empty)") : "(unset)");
    }
    return 0;
}
"""


def function(source, signature):
    start = source.index(signature)
    first = source.index("{", start)
    depth, at = 1, first + 1
    while depth:
        depth += {"{": 1, "}": -1}.get(source[at], 0)
        at += 1
    return source[start:at]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    src = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    signature = "static void fsr4up_model_choose(void) {"
    if signature not in src:
        raise SystemExit("FAIL: host/hos_main.c has no fsr4up_model_choose: nothing chooses fsr4up-vk's network before the threads")
    problems = []
    fn = function(src, signature)
    main_fn = src[src.rindex("int main(int argc, char **argv) {"):]
    if "fsr4up_model_choose();" not in main_fn:
        problems.append("the Linux main does not call fsr4up_model_choose")
    elif not (max(main_fn.index("load_longshot_env();"), main_fn.index("hos_options_choose();"))
              < main_fn.index("fsr4up_model_choose();") < min(main_fn.index("hos_display_init()"), main_fn.index("game_thread"))):
        problems.append("fsr4up_model_choose runs before longshot_env.txt and the settings file are read, or after the window "
                        "or the game's thread started")
    if len(re.findall(r"\bsetenv\(", fn)) != len(re.findall(r"if \(setenv\(", fn)):
        problems.append("fsr4up_model_choose does not look at a setenv's result")
    renderer = (ROOT / "gpu" / "vk" / "vk_fsr4.cpp").read_text(encoding="utf-8")
    code = re.sub(r"//[^\n]*", "", renderer)
    if re.search(r"\b(unsetenv|setenv|putenv|_putenv|_putenv_s)\s*\(", code):
        problems.append("gpu/vk/vk_fsr4.cpp writes the environment: a race with the game's threads' getenv")
    menu = (ROOT / "gpu" / "vk" / "menu" / "upscaler.cpp").read_text(encoding="utf-8")
    row = menu[menu.index('.row({.key = "fsr4_model"'):]
    row = row[:row.index(".on_change")]
    rows_h = (ROOT / "gpu" / "vk" / "upscaler_rows.h").read_text(encoding="utf-8")
    if ".restart = ur::kFsr4ModelRestart," not in row or (
            "#ifdef _WIN32\ninline constexpr bool kFsr4ModelRestart = false;\n#else\n"
            "inline constexpr bool kFsr4ModelRestart = true;\n#endif") not in rows_h:
        problems.append("the FSR 4 model row does not take a restart on Linux: its change would do nothing until the next start, unsaid")
    with tempfile.TemporaryDirectory(prefix="longshot-fsr4up-") as folder:
        tmp = Path(folder)
        (tmp / "t.cpp").write_text(HARNESS % fn, encoding="utf-8")
        r = subprocess.run([cxx, "-std=c++17", "-O0", "-Wall", "-Wextra", "-Werror", str(tmp / "t.cpp"), "-o", str(tmp / "t")],
                           capture_output=True, text=True, timeout=120)
        if r.returncode:
            raise SystemExit("FAIL: fsr4up_model_choose does not compile\n" + r.stdout + r.stderr)

        def run(**env):
            base = {k: v for k, v in os.environ.items()
                    if k not in ("FSR4UP_INT8", "LONGSHOT_DRIVER_ENV_SET", "RX_VK_FSR4_MODEL", "TEST_SAVED_FSR4_MODEL")}
            out = subprocess.run([str(tmp / "t")], env=dict(base, **env), capture_output=True, text=True, timeout=30)
            if out.returncode or out.stderr:
                raise SystemExit("FAIL: the harness ended with %d\n%s" % (out.returncode, out.stderr))
            got = dict(line.split("=", 1) for line in out.stdout.splitlines())
            return got["FSR4UP_INT8"], got["LONGSHOT_DRIVER_ENV_SET"]

        cases = (
            ("no settings file", {}, ("(unset)", "(unset)")),
            ("the row on Auto", {"TEST_SAVED_FSR4_MODEL": "0"}, ("(unset)", "(unset)")),
            ("the row on Lite", {"TEST_SAVED_FSR4_MODEL": "1"}, ("lite", "FSR4UP_INT8")),
            ("the row on Lite, another variable named already",
             {"TEST_SAVED_FSR4_MODEL": "1", "LONGSHOT_DRIVER_ENV_SET": "RADV_FORCE_VRS_CONFIG_FILE"},
             ("lite", "RADV_FORCE_VRS_CONFIG_FILE,FSR4UP_INT8")),
            ("RX_VK_FSR4_MODEL=lite over Auto", {"TEST_SAVED_FSR4_MODEL": "0", "RX_VK_FSR4_MODEL": "lite"}, ("lite", "FSR4UP_INT8")),
            ("RX_VK_FSR4_MODEL=1 over Auto", {"TEST_SAVED_FSR4_MODEL": "0", "RX_VK_FSR4_MODEL": "1"}, ("lite", "FSR4UP_INT8")),
            ("RX_VK_FSR4_MODEL=auto over Lite", {"TEST_SAVED_FSR4_MODEL": "1", "RX_VK_FSR4_MODEL": "auto"}, ("(unset)", "(unset)")),
            ("RX_VK_FSR4_MODEL not auto|lite (the renderer's Auto) over Lite",
             {"TEST_SAVED_FSR4_MODEL": "1", "RX_VK_FSR4_MODEL": "LITE"}, ("(unset)", "(unset)")),
            ("an empty RX_VK_FSR4_MODEL leaves the row's", {"TEST_SAVED_FSR4_MODEL": "1", "RX_VK_FSR4_MODEL": ""}, ("lite", "FSR4UP_INT8")),
            ("the player's FSR4UP_INT8", {"TEST_SAVED_FSR4_MODEL": "1", "FSR4UP_INT8": "full"}, ("full", "(unset)")),
            ("the player's FSR4UP_INT8 over the switch", {"RX_VK_FSR4_MODEL": "lite", "FSR4UP_INT8": "0"}, ("0", "(unset)")),
            ("the player's empty FSR4UP_INT8", {"TEST_SAVED_FSR4_MODEL": "1", "FSR4UP_INT8": ""}, ("(empty)", "(unset)")),
        )
        for name, env, want in cases:
            got = run(**env)
            if got != want:
                problems.append("%s: FSR4UP_INT8 and LONGSHOT_DRIVER_ENV_SET are %r, not %r" % (name, got, want))
    if problems:
        raise SystemExit("FAIL:\n  " + "\n  ".join(problems))
    print("PASS: fsr4up-vk's network is chosen once before the threads, from the FSR 4 model row or RX_VK_FSR4_MODEL; the "
          "player's FSR4UP_INT8 is left as it is; the renderer writes no environment")


if __name__ == "__main__":
    main()
