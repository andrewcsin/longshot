"""A network an earlier session left out on this card is left out again without its translation (RX_VK_REMEMBER_LEFT_OUT).

A compute program that uses cooperative matrices is left out where the card runs them in software (translate_into,
gpu/vk/vk_shader.cpp: "a network left out on this card"). A failure is kept nowhere, so every session translated each
of them whole at its first dispatch, on the replay thread, only to leave it out again: 11 of them on a GTX 1070, 2-60 ms
each, ~200 ms a session, most during the opening movie. Their keys now go to longshot_networks_left_out.txt beside the
program cache, under the program cache's stamp and the device's f16 support, and program_pick leaves a listed one out at
once, as its translation would.

python -I -B tests/test_networks_left_out_remembered.py
"""
from pathlib import Path
import re
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SHADER = ROOT / "gpu" / "vk" / "vk_shader.cpp"
SWITCHES = ROOT / "gpu" / "vk" / "switches.def"


def need(text, what, why):
    if what not in text:
        raise SystemExit(why)


def main():
    src = SHADER.read_text(encoding="utf-8")
    # the list: its file, under the program cache's stamp and the f16 support, and the switch that turns it off
    need(src, 'cache_path("longshot_networks_left_out.txt")', "the left-out networks are kept in no file beside the program cache")
    stamp = block(src, "uint64_t left_out_stamp() {")
    need(stamp, "program_cache_stamp()", "the list is not tied to the translator and its settings: a change would keep stale keys")
    need(stamp, "dev.vk12.shaderFloat16", "the list is not tied to the device's f16 support, which leaves networks out by itself")
    load = block(src, "void left_out_load_locked() {")
    if not re.search(r"stamp == left_out_stamp\(\)", load):
        raise SystemExit("a list made under another stamp is read as this one's")
    need(src, 'getenv("RX_VK_REMEMBER_LEFT_OUT")', "RX_VK_REMEMBER_LEFT_OUT cannot turn the list off")
    if "RX_VK_NETWORK" in "RX_VK_REMEMBER_LEFT_OUT":
        raise SystemExit("the switch's name starts with a prefix the translator's stamp takes: setting it would drop the program cache")
    need(SWITCHES.read_text(encoding="utf-8"), "SW(RX_VK_REMEMBER_LEFT_OUT,", "RX_VK_REMEMBER_LEFT_OUT has no row in the switch table")

    # a network left out is noted, but not an answer seed_compute only tries
    translate = block(src, "void translate_into(Program& p, const NvnState& s, const Code* vsc, const Code* fsc, const Code* csc,")
    caught = translate[translate.index("} catch (const std::exception& e) {"):]
    network = block(caught, "if (!strcmp(e.what(), network_left_out)) {")
    need(network, "if (!trial) left_out_note(p.key);", "a network left out is not remembered for the next session (or a trial is)")

    # a listed one is left out before the translation, failed and ready, and no program is picked
    pick = block(src, "const Program* program_pick(const NvnState& s, ProgramKind kind,")
    check = pick.find("if (compute && left_out_known(key)) {")
    if check < 0:
        raise SystemExit("program_pick does not look for the key among the networks left out before")
    if not pick.index("program_cache_load(key, variants);") < check < pick.index("translate_into(*raw"):
        raise SystemExit("the list is asked after the translation, or before the kept variants")
    shortcut = block(pick[check:], "if (compute && left_out_known(key)) {")
    for want in ("p->failed = true;", "p->ready.store(true, std::memory_order_release);", "variants.push_back(std::move(p));",
                 "return nullptr;"):
        need(shortcut, want, "a listed network is not left out as its translation would leave it: missing " + want)
    print("a network an earlier session left out is left out again without its translation: ok")


if __name__ == "__main__":
    main()
