"""The control bridge's inputs (press, stick, sequence: host/control.c) can never answer the game's permission prompt or its
code-acceptance question. A tool that drives the game (a coding agent, `longshot mod`) must not be able to say yes for the
player: the prompt and the Mods tab take only the player's own keys, mouse and controller.

What holds it, read from the sources:

- The bridge's presses reach one place: hos_control_input, called by host/nn_hid.c read_input alone (the game's controller
  read), which adds them to the guest's buttons and stick. They never go into pad_raw_now, the gamepads' raw state that the
  Insert menu reads (hos_pad_raw), which pads_read alone writes from the real devices.
- The renderer and its menu (gpu/vk/, where the prompt is drawn and answered) never call the bridge.
- The permission prompt's answer (mod_prompt_answer) is fed by the menu's unscripted presses, its pad() (hos_pad_raw) and
  the mouse; nothing else calls modrt_prompt_answer but the host's table for the menu.
- The bridge names no prompt, grant or trust function, and its game (HosControlGame) has no member that answers, grants or
  accepts; the game glue of its mod commands calls only the listing, reload, log and job functions named here, and the
  jobs (host/modapi/control_mods.c: mod_restart, mod_test, mod_eval) call no prompt answer, grant or trust function.

python -I -B tests/test_control_prompts.py
"""
from pathlib import Path
import re
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
# (what the bridge's game glue may call of the mod runtime: listing, reload, the log and the jobs (mod_restart, mod_test,
#  mod_eval); host/modapi/control_mods.c)
MODRT_ALLOWED = {"modrt_control_start", "modrt_control_frame", "modrt_control_mods", "modrt_control_reload",
                 "modrt_control_logs", "modrt_dev_mode", "modrt_control_ask", "modrt_control_job", "modrt_control_drop",
                 "modrt_control_eval_on"}
# (what the jobs may never call: the prompt's answer, a grant, the trust file, the code's acceptance)
JOBS_FORBIDDEN = re.compile(r"\b(modrt_prompt_answer|modrt_permission_set|modrt_rows_granted|modrt_grants_hook|mods_trust_\w+|"
                            r"trust_keep|hos_broker_trust_set)\s*\(")


def code_only(text):
    """C or C++ without its comments and string literals (what calls what)"""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", " ", text)
    return re.sub(r'"(?:\\.|[^"\\\n])*"', '""', text)


def main():
    failures = []

    def check(name, ok, detail=""):
        if not ok:
            failures.append("%s%s" % (name, ": " + detail if detail else ""))

    read = lambda rel: (ROOT / rel).read_text(encoding="utf-8")
    sources = [p for p in (ROOT / "host").rglob("*.c")] + [p for p in (ROOT / "gpu").rglob("*.cpp")] + \
        [p for p in (ROOT / "gpu").rglob("*.c")]
    callers = sorted(str(p.relative_to(ROOT)) for p in sources
                     if p.name != "control.c" and "hos_control_input(" in code_only(p.read_text(encoding="utf-8", errors="replace")))
    check("the bridge's presses are read by host/nn_hid.c alone", callers == ["host/nn_hid.c"], " ".join(callers))
    hid = read("host/nn_hid.c")
    hid_code = code_only(hid)
    reader = code_only(block(hid, "static void read_input(uint64_t *buttons, uint64_t *taps, int32_t stick[4]) {"))
    check("read_input adds the bridge's presses to the guest's buttons and stick",
          "hos_control_input(buttons, stick)" in reader)
    check("only one call of hos_control_input in nn_hid.c", hid_code.count("hos_control_input(") == 1,
          "%d" % hid_code.count("hos_control_input("))
    pads = code_only(block(hid, "static void pads_read(uint64_t *buttons, int32_t stick[4], int *deck_builtin_input) {"))
    check("pads_read (the real devices) writes the menu's pad state", "&pad_raw_now" in pads)
    check("pads_read takes nothing of the bridge or a script", "hos_control" not in pads and "scripted_input" not in pads)
    writers = [m.start() for m in re.finditer(r"&pad_raw_now|pad_raw_now\s*=[^=]", hid_code)]
    check("pad_raw_now is written in pads_read alone", len(writers) == 1, "%d writers" % len(writers))
    check("read_input never writes the menu's pad state", not re.search(r"&pad_raw_now|pad_raw_now\s*=[^=]", reader))

    gpu = [p for p in (ROOT / "gpu").rglob("*") if p.suffix in (".c", ".cpp", ".h")]
    near = sorted(str(p.relative_to(ROOT)) for p in gpu
                  if re.search(r"hos_control_|control\.h\"", code_only(p.read_text(encoding="utf-8", errors="replace"))
                               + "".join(re.findall(r'#include\s*"[^"]*"', p.read_text(encoding="utf-8", errors="replace")))))
    check("the renderer and its menu never call the bridge", not near, " ".join(near))

    menu = read("gpu/vk/vk_menu.cpp")
    at = menu.find("host->mod_prompt_answer(pr.serial")
    check("the menu answers the permission prompt", at > 0)
    if at > 0:
        prompt = menu[menu.rfind("PromptKeys k{};", 0, at):at]
        check("the prompt's keys are the player's: unscripted presses, pad() and the mouse",
              "unscripted[" in prompt and "pad(" in prompt and "press[" not in code_only(prompt))
    check("the menu's pad() reads the gamepads' raw state (hos_pad_raw)", "host->pad_raw()" in menu)
    answers = sorted(str(p.relative_to(ROOT)) for p in sources
                     if re.search(r"\bmodrt_prompt_answer\b", code_only(p.read_text(encoding="utf-8", errors="replace")))
                     and p.name not in ("perms.c",))
    check("modrt_prompt_answer is the menu's alone (the host's table)", answers == ["host/rx_backend.c"], " ".join(answers))

    control = code_only(read("host/control.c"))
    sockets = {"accept", "accept4"}   # (the socket's own accept: a client connecting)
    for word in ("prompt", "trust", "accept", "grant", "permission"):
        named = sorted(set(re.findall(r"\b\w*%s\w*(?=\s*\()" % word, control, re.I)) - sockets)
        check("the bridge names no %s function" % word, not named, ", ".join(named))
    header = code_only(read("host/control.h"))
    game = header[header.find("typedef struct HosControlGame"):header.find("} HosControlGame;")]
    members = re.findall(r"\(\s*\*\s*(\w+)\s*\)", game)
    bad = [m for m in members if re.search(r"prompt|answer|trust|accept|grant|permission|allow", m, re.I)]
    check("the bridge's game has no member that answers, grants or accepts", not bad and members, " ".join(bad))
    called = set(re.findall(r"\b(modrt_\w+|mods_\w+|trust_\w+)\s*\(", control))
    check("the bridge's game glue calls only the mod runtime's listing, reload and log", called <= MODRT_ALLOWED,
          " ".join(sorted(called - MODRT_ALLOWED)))

    jobs = code_only(read("host/modapi/control_mods.c"))
    check("the bridge's mod jobs (restart, live tests, eval) answer no prompt and grant or accept nothing",
          not JOBS_FORBIDDEN.search(jobs), " ".join(sorted(set(m.group(1) for m in JOBS_FORBIDDEN.finditer(jobs)))))

    for f in failures:
        print("FAIL:", f)
    if failures:
        return 1
    print("PASS: the bridge's presses reach the guest's controller alone; the permission prompt and the Mods tab take the "
          "player's own keys, controller and mouse, and the bridge names no prompt, grant or trust")
    return 0


if __name__ == "__main__":
    sys.exit(main())
