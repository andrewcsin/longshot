"""The translator's stamp (nx2/translator_files.py, gpu/vk/vk_shader.cpp translator_stamp) must not move with a change of the path-traced mode's.

The program cache and the pipeline cache are good only for the stamp they were made with: another one throws every player's caches away (the full1 build of 2026-11-17: 0 program keys
kept, a 7.5 GB cache lost, because a water member was added to NvnState in vk_state.h). The stamp is the hash of gpu/vk/eden, sirit, compat, vk_shader.cpp, vk_bank.cpp and vk_state.h, and
sizeof(Program) (so vk_shader.h's Program, Stage and Shader::Info are held still too). The mode's state lives in tables of its own beside a program, with a marked hook line at the draw.

When #727's code moves these on purpose (a merge of its head), update the two values below in the same commit and say so.

python -I -B tests/test_rt_translator_stamp.py
"""
import hashlib
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import translator_files  # noqa: E402

STAMP = "bbd38284a7d7416b"        # (the stamp of a4f5a646, next16, before the water patch moved it, and of #727's files)
SHADER_H = "47531a3ee4d94c90"     # (vk_shader.h, byte for byte, LF endings: Program's size is in the stamp)


def main():
    got = translator_files.stamp(str(ROOT / "gpu" / "vk"))
    if got != STAMP:
        print("FAIL: the translator's stamp is %s, not %s: a file of the stamp (eden/, sirit/, compat/, vk_shader.cpp, vk_bank.cpp, vk_state.h) changed; every cache of the players would be thrown away. "
              "Keep the mode's state beside the program (vk_rt_path.cpp's tables), not in NvnState" % (got, STAMP))
        return 1
    h = hashlib.sha1((ROOT / "gpu" / "vk" / "vk_shader.h").read_bytes().replace(b"\r\n", b"\n")).hexdigest()[:16]
    if h != SHADER_H:
        print("FAIL: vk_shader.h changed (%s, not %s): a member of Program, Stage or Shader::Info moves sizeof(Program), which is in the stamp" % (h, SHADER_H))
        return 1
    print("ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
