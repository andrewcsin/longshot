"""longshot/audio below the API, game-free: host/modapi/audio_mix.c (decoding WAV and, by stb_vorbis, Ogg Vorbis; the voices;
the mods' bus and its limiter; the limits; a sound's release) compiled alone with a stub host by tests/modaudio_test.c and
run over the example mod's two files (assets/modding/examples/sound-cues/sounds) and WAV files it writes; and, read as text, where it
sits in the game: host/nn_audio.c mixes it after the game's frame and before the player's Volume, its gate is one load
while no mod's voice plays (docs/dev/reference/parity-gates.md, gate 5), host/modapi/loader.c places the voices after the
frame's writes, a stopped mod's sounds go with its runtime, and nx2/build.py compiles the decoder.

The API's half in the real runtime (host/modapi/audio.c: handles, options, the camera's place, the permission) is
tests/test_modrt.py check_audio; the fake game's, the example's own tests (assets/modding/examples/sound-cues/test).

    python -I tests/test_mod_audio.py [--cc gcc]
"""
import argparse
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]


def read(rel):
    return (ROOT / rel).read_text(encoding="utf-8")


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    audio = read("host/nn_audio.c")
    loop = block(audio, "static DWORD WINAPI renderer_main(void *p) {")
    at = [loop.find(x) for x in ("render_frame(pcm, out_channels);", "au_unlock();", "modaudio_mix(pcm, FRAME, out_channels);",
                                 "audio_apply_gain(", "audio_mono(", "output_frame(pcm);")]
    check(all(x >= 0 for x in at) and at == sorted(at),
          "host/nn_audio.c renderer_main: the mods' bus is not mixed after the game's frame (outside its lock) and before "
          "the player's Volume, Mono and the output")
    mix = read("host/modapi/audio_mix.c")
    body = block(mix, "void modaudio_mix(int16_t *pcm, int frames, int channels) {")
    first = body.split("{", 1)[1].strip().splitlines()
    gate = next(l for l in first if not l.strip().startswith("/*"))
    check(gate.strip() == "if (!__atomic_load_n(&live, __ATOMIC_ACQUIRE) && lim_env >= 1.0f) return;",
          "host/modapi/audio_mix.c modaudio_mix: with no voice and the limiter at rest it is not one load and a return (gate 5)")
    check("AcquireSRWLockExclusive(&lock);" in body and body.index("AcquireSRWLockExclusive(&lock);") > body.index(gate.strip()),
          "host/modapi/audio_mix.c modaudio_mix: the lock is taken before the gate")
    on_mixer = body + block(mix, "static void mix_voice(Voice *v, int frames) {")
    check(not re.search(r"\b(malloc|calloc|realloc|free)\(", on_mixer),
          "host/modapi/audio_mix.c: the mixer thread allocates or frees")
    decode = block(mix, "static DWORD WINAPI decode_main(void *arg) {")
    unlocked = decode[decode.index("ReleaseSRWLockExclusive(&lock);"):decode.rindex("AcquireSRWLockExclusive(&lock);")]
    check("modrt_read_file(" in unlocked and "modaudio_decode(" in unlocked,
          "host/modapi/audio_mix.c decode_main: a file is not read and decoded with the lock let go")
    loader = read("host/modapi/loader.c")
    update = block(loader, "static void on_update(void *user, uint64_t frame) {")
    check(0 <= update.index("modrt_writes_apply();") < update.index("modrt_audio_frame();") < update.index("modrt_frame_end();"),
          "host/modapi/loader.c on_update: the voices' places are not set after the frame's writes, before its end")
    destroy = block(read("host/modapi/runtime.c"), "void modrt_destroy(ModRt *m) {")
    check(0 <= destroy.index("modrt_audio_gone(m);") < destroy.index("JS_FreeContext(m->cx);"),
          "host/modapi/runtime.c: modrt_destroy does not give the mod's sounds back")
    settle = block(read("host/modapi/input.c"), "void modrt_input_settle(void) {")
    check("LSAPI_PERM_AUDIO" in settle, "host/modapi/input.c: the camera is not watched for a mod with audio (placed sounds)")
    build = read("nx2/build.py")
    check('"stb_vorbis.c"' in build and 'STB_VORBIS_FLAGS = ["-DSTB_VORBIS_NO_STDIO", "-DSTB_VORBIS_NO_PUSHDATA_API"]' in build,
          "nx2/build.py does not compile third_party/stb_vorbis with its flags")
    check("#define STB_VORBIS_NO_STDIO" in mix and "#define STB_VORBIS_NO_PUSHDATA_API" in mix and
          "#define STB_VORBIS_HEADER_ONLY" in mix, "host/modapi/audio_mix.c includes stb_vorbis with other flags than the build's")
    check("third_party/stb_vorbis" in read("scripts/linux/appimage.sh"), "the AppImage does not carry third_party/stb_vorbis")
    check('"third_party/stb_vorbis/"' in read("nx2/third_party_objects.py"), "nx2/third_party_objects.py leaves stb_vorbis out")
    settings = read("host/modapi/settings.c")
    check('.id = "$soundVolume"' in settings and ".scope = MOD_SCOPE_GLOBAL" in settings,
          "host/modapi/settings.c: the Sound volume row is not the host's own global key")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    if os.name == "nt" or not shutil.which(a.cc):
        print("PASS (source checks only: no %s, or Windows): longshot/audio's place in the mixer" % a.cc)
        return 0
    with tempfile.TemporaryDirectory(prefix="longshot-modaudio-") as t:
        tmp = Path(t)
        objs = []
        for name, src, flags in (("stb_vorbis.o", "third_party/stb_vorbis/stb_vorbis.c",
                                  ["-w", "-DSTB_VORBIS_NO_STDIO", "-DSTB_VORBIS_NO_PUSHDATA_API"]),
                                 ("win32_posix.o", "host/posix/win32_posix.c", ["-w", "-D_GNU_SOURCE", "-I", str(ROOT / "host/posix")])):
            obj = tmp / name
            subprocess.run([a.cc, "-std=gnu11", "-O1", "-c"] + flags + [str(ROOT / src), "-o", str(obj)], check=True)
            objs.append(str(obj))
        exe = tmp / "modaudio_test"
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-g", "-D_GNU_SOURCE", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT / "host/posix"), "-I", str(ROOT / "host"), "-I", str(ROOT / "host/modapi"),
                        "-I", str(ROOT / "third_party/stb_vorbis"),
                        str(ROOT / "tests/modaudio_test.c"), str(ROOT / "host/modapi/audio_mix.c")] + objs +
                       ["-lm", "-lpthread", "-ldl", "-o", str(exe)], check=True)
        scratch = tmp / "scratch"
        scratch.mkdir()
        r = subprocess.run([str(exe), str(ROOT / "assets/modding/examples/sound-cues/sounds"), str(scratch)], capture_output=True,
                           text=True, timeout=120)
        if r.returncode:
            raise SystemExit("FAIL: modaudio_test exited %d:\n%s%s" % (r.returncode, r.stdout[-4000:], r.stderr[-2000:]))
        print(r.stdout.strip().splitlines()[-1])
    print("PASS: longshot/audio's decoding, mixer, limiter, limits and release, and its place in the game's mixer")
    return 0


if __name__ == "__main__":
    sys.exit(main())
