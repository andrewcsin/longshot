"""The process sandbox's decisions (host/sandbox_plan.h, applied by host/sandbox_linux.c; docs/dev/reference/sandbox.md), with no kernel call:

- HOS_SANDBOX's values (unset and 1 on, 0/off/false/no off, strict);
- what each Landlock ABI number lets the game restrict (the rights handled, TCP, the scopes, TSYNC) and what it says stays
  open on it (the session bus and X11 below ABI 9, abstract sockets below 6, device ioctls below 5);
- the rules for made-up folders: the game folder read and run but not written (its cache/, logs/, bug-reports/, user/
  written), the user folder written, nothing else of the home folder (not ~/.ssh, not ~/Documents, not the home itself), the
  drivers' caches, the Wayland and PipeWire sockets but never the session bus or Discord's, every right masked to the ABI's;
- the seccomp filter, run here by a BPF interpreter of this test's own on x86-64's and aarch64's call numbers: socket() with
  AF_UNIX and AF_NETLINK allowed, AF_INET, AF_INET6, AF_PACKET and an unknown family refused with EACCES, io_uring_setup
  and x32 calls and another architecture's calls refused with ENOSYS, every other call allowed;
- in the source: the broker before the crash helper in main(), and the sandbox before SDL's first thread (hos_display_init);
  HOS_SANDBOX's row in gpu/vk/switches.def.

    python -I -B tests/test_sandbox_linux.py [--cc gcc]
"""
import argparse
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the sandbox is Linux's (Landlock, seccomp); Windows' is a stub (host/sandbox_windows.c)"}

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between  # noqa: E402

DRIVER = r"""
#include "sandbox_plan.h"
#include <stdio.h>
#include <string.h>

static void rules(int abi, int beside, int nvidia) {
    SbxInput in;
    memset(&in, 0, sizeof in);
    in.home = "/home/p";
    in.xdg_cache_home = "/home/p/.cache";
    in.xdg_data_home = "/home/p/.local/share";
    in.xdg_config_home = "/home/p/.config";
    in.xdg_runtime_dir = "/run/user/1000";
    in.game_dir = "/home/p/Games/Longshot";
    in.exe_dir = "/home/p/Games/Longshot";
    in.user_dirs[0] = "/home/p/.local/share/longshot-user";
    in.options_beside_game = beside;
    in.read_only[0] = "/home/p/Games/Longshot/romfs";
    in.read_only[1] = "relative/ignored";
    in.nvidia = nvidia;
    in.vk_paths = "/home/p/icd/a.json:/opt/vk";
    in.ld_preload = "/home/p/.local/share/Steam/ubuntu12_64/gameoverlayrenderer.so";
    in.layer_lib_dirs[0] = "/home/p/.local/share/Steam/ubuntu12_64";
    in.wayland_display = "wayland-1";
    static const char *names[] = {"bus", "wayland-0", "wayland-0.lock", "wayland-1", "pipewire-0", "pipewire-0-manager", "pulse",
                                  "discord-ipc-0", "gamescope-0", NULL};
    for (int i = 0; names[i]; i++) in.runtime_entries[i] = names[i];
    static SbxRule out[200];
    int dropped = -1;
    const SbxAbiPlan p = sbx_abi_plan(abi);
    const int n = sbx_rules_build(&in, p.fs, out, 200, &dropped);
    printf("dropped %d\n", dropped);
    for (int i = 0; i < n; i++) printf("rule %llu %s\n", (unsigned long long)out[i].access, out[i].path);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    if (!strcmp(argv[1], "abi")) {
        for (int abi = -1; abi <= 11; abi++) {
            const SbxAbiPlan p = sbx_abi_plan(abi);
            printf("abi %d %d %llu %llu %llu %u\n", abi, p.abi, (unsigned long long)p.fs, (unsigned long long)p.net,
                   (unsigned long long)p.scoped, p.restrict_flags);
            for (int i = 0; sbx_abi_open(&p, i); i++) printf("open %d %s\n", abi, sbx_abi_open(&p, i));
        }
    } else if (!strcmp(argv[1], "rules")) {
        rules(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]));
    } else if (!strcmp(argv[1], "bpf")) {
        SbxBpf prog[64];
        const unsigned arch = (unsigned)strtoul(argv[2], NULL, 0);
        const int n = sbx_seccomp_build(arch, prog, 64);
        printf("n %d\n", n);
        for (int i = 0; i < n; i++) printf("insn %u %u %u %u\n", prog[i].code, prog[i].jt, prog[i].jf, prog[i].k);
        printf("small %d\n", sbx_seccomp_build(arch, prog, 4));
    } else if (!strcmp(argv[1], "mode")) {
        static const char *vals[] = {"", "1", "0", "off", "OFF", "false", "no", "strict", "STRICT", "yes", "2",
                                     "a-very-long-value-indeed", NULL};
        printf("mode null %d\n", sbx_mode_of(NULL));
        for (int i = 0; vals[i]; i++) printf("mode [%s] %d\n", vals[i], sbx_mode_of(vals[i]));
    }
    return 0;
}
"""

FS_EXECUTE, FS_WRITE_FILE, FS_READ_FILE, FS_READ_DIR = 1 << 0, 1 << 1, 1 << 2, 1 << 3
FS_MAKE_REG, FS_MAKE_DIR, FS_REFER, FS_TRUNCATE, FS_IOCTL_DEV, FS_RESOLVE_UNIX = 1 << 8, 1 << 7, 1 << 13, 1 << 14, 1 << 15, 1 << 16
X86_64, AARCH64, I386 = 0xC000003E, 0xC00000B7, 0x40000003
SOCKET = {X86_64: 41, AARCH64: 198}
ALLOW, ERRNO = 0x7FFF0000, 0x00050000
EACCES, ENOSYS = 13, 38


def run(exe, *args):
    return subprocess.run([str(exe), *map(str, args)], capture_output=True, text=True, check=True, timeout=60).stdout.splitlines()


def check(cond, why):
    if not cond:
        raise SystemExit("FAIL: " + why)


def bpf_run(prog, arch, nr, arg0=0):
    """Classic BPF as seccomp runs it: struct seccomp_data {int nr; u32 arch; u64 ip; u64 args[6]}, little-endian"""
    data = struct.pack("<iIQ6Q", nr, arch, 0, arg0, 0, 0, 0, 0, 0)
    a, pc, steps = 0, 0, 0
    while True:
        steps += 1
        check(steps < 1000 and 0 <= pc < len(prog), "the filter runs off its end or loops")
        code, jt, jf, k = prog[pc]
        if code == 0x20:
            check(k + 4 <= len(data) and k % 4 == 0, "a load outside seccomp_data")
            a = struct.unpack_from("<I", data, k)[0]
            pc += 1
        elif code == 0x15:
            pc += 1 + (jt if a == k else jf)
        elif code == 0x35:
            pc += 1 + (jt if a >= k else jf)
        elif code == 0x06:
            return k
        else:
            raise SystemExit("FAIL: an instruction this filter should not have: %#x" % code)


def test_mode(exe):
    out = dict(line.rsplit(" ", 1) for line in run(exe, "mode"))
    want = {"mode null": "1", "mode []": "1", "mode [1]": "1", "mode [0]": "0", "mode [off]": "0", "mode [OFF]": "0",
            "mode [false]": "0", "mode [no]": "0", "mode [strict]": "2", "mode [STRICT]": "2", "mode [yes]": "1", "mode [2]": "1",
            "mode [a-very-long-value-indeed]": "1"}
    check(out == want, "HOS_SANDBOX's values: %s" % out)


def test_abi(exe):
    plans, opened = {}, {}
    for line in run(exe, "abi"):
        word, rest = line.split(" ", 1)
        if word == "abi":
            abi, eff, fs, net, scoped, flags = map(int, rest.split())
            plans[abi] = (eff, fs, net, scoped, flags)
        else:
            abi, text = rest.split(" ", 1)
            opened.setdefault(int(abi), []).append(text)
    check(plans[-1] == (0, 0, 0, 0, 0) and plans[0] == (0, 0, 0, 0, 0), "no Landlock: nothing handled")
    check(plans[1][1] == (1 << 13) - 1, "ABI 1: EXECUTE to MAKE_SYM")
    for abi in range(1, 12):
        eff, fs, net, scoped, flags = plans[abi]
        check(eff == min(abi, 9), "ABI %d is capped at the newest known, 9" % abi)
        check(bool(fs & FS_REFER) == (abi >= 2), "REFER from ABI 2 (%d)" % abi)
        check(bool(fs & FS_TRUNCATE) == (abi >= 3), "TRUNCATE from ABI 3 (%d)" % abi)
        check((net == 3) == (abi >= 4) and (net == 0) == (abi < 4), "TCP bind and connect from ABI 4 (%d)" % abi)
        check(bool(fs & FS_IOCTL_DEV) == (abi >= 5), "IOCTL_DEV from ABI 5 (%d)" % abi)
        check((scoped == 3) == (abi >= 6) and (scoped == 0) == (abi < 6), "abstract sockets and signals scoped from ABI 6 (%d)" % abi)
        check((flags == 8) == (abi >= 8) and (flags == 0) == (abi < 8), "TSYNC from ABI 8 (%d)" % abi)
        check(bool(fs & FS_RESOLVE_UNIX) == (abi >= 9), "RESOLVE_UNIX from ABI 9 (%d)" % abi)
        texts = " | ".join(opened.get(abi, []))
        check(("session bus" in texts) == (abi < 9), "the session bus is said open below ABI 9 only (%d)" % abi)
        check(("abstract UNIX" in texts) == (abi < 6), "abstract sockets said open below ABI 6 only (%d)" % abi)
        check(("ioctls" in texts) == (abi < 5), "device ioctls said open below ABI 5 only (%d)" % abi)
        check(("TCP" in texts) == (abi < 4), "inherited TCP said open below ABI 4 only (%d)" % abi)
    check(not opened.get(9) and not opened.get(11), "nothing left open on ABI 9")
    check(any("Landlock is not in this kernel" in t for t in opened[0]), "no Landlock is said")
    check(plans[7] == (7, plans[7][1], 3, 3, 0), "SteamOS 3.8's ABI 7: TCP and scopes, no TSYNC")


def allowed(rules, path):
    have = 0
    for acc, p in rules:
        if path == p or path.startswith(p.rstrip("/") + "/") or p == "/":
            have |= acc
    return have


def test_rules(exe):
    def rules_for(abi, beside=0, nvidia=0):
        out = run(exe, "rules", abi, beside, nvidia)
        check(out[0] == "dropped 0", "no rule dropped")
        rules = []
        for line in out[1:]:
            _, acc, path = line.split(" ", 2)
            rules.append((int(acc), path))
        return rules
    full = (1 << 17) - 1
    r9 = rules_for(9)
    paths = [p for _, p in r9]
    check(len(paths) == len(set(paths)), "one rule a path (merged)")
    check(all(p.startswith("/") for p in paths), "whole paths only (a relative one is left out)")
    check("relative/ignored" not in paths, "a relative path is no rule")
    W = FS_WRITE_FILE
    game = "/home/p/Games/Longshot"
    check(allowed(r9, game + "/image.bin") & FS_READ_FILE and allowed(r9, game + "/longshot") & FS_EXECUTE, "the game folder read and run")
    check(not allowed(r9, game + "/image.bin") & W and not allowed(r9, game + "/romfs/x") & W, "the game folder not written")
    for sub in ("cache", "logs", "bug-reports", "modcache", "user"):
        check(allowed(r9, game + "/" + sub + "/f") & W and allowed(r9, game + "/" + sub + "/f") & FS_MAKE_REG, "the game folder's %s/ written" % sub)
    check(allowed(r9, "/home/p/.local/share/longshot-user/save.dat") & W, "the user folder written")
    check(allowed(r9, "/home/p/.local/share/longshot/nfc/tag.bin") & W, "Longshot's data folder written")
    for secret in ("/home/p/.ssh/id_ed25519", "/home/p/Documents/a.txt", "/home/p/.bashrc", "/home/p/.config/discord/x",
                   "/home/p/.local/share/Steam/config/loginusers.vdf", "/home/p/.mozilla/x"):
        check(not allowed(r9, secret) & (FS_READ_FILE | W), "nothing of the home folder but what is named: %s" % secret)
    check("/home/p" not in paths and "/home" not in paths and "/" not in paths, "neither the home nor the root as a rule")
    check(allowed(r9, "/home/p/.cache/mesa_shader_cache_db/x") & W and allowed(r9, "/home/p/.cache/mesa_shader_cache/x") & W, "Mesa's cache written")
    check(not allowed(r9, "/home/p/.cache/nvidia/x") & W, "NVIDIA's cache only on NVIDIA")
    check(allowed(rules_for(9, nvidia=1), "/home/p/.cache/nvidia/GLCache/x") & W, "NVIDIA's cache on NVIDIA")
    check(not allowed(r9, "/home/p/.cache/thumbnails/x") & FS_READ_FILE, "not the rest of ~/.cache")
    check(allowed(r9, "/dev/dri/renderD128") & FS_IOCTL_DEV and allowed(r9, "/dev/hidraw3") & W, "devices, with their ioctls")
    check(allowed(r9, "/dev/shm/x") & FS_MAKE_REG, "/dev/shm written")
    check(allowed(r9, "/sys/class/drm") & FS_READ_FILE and not allowed(r9, "/sys/class/drm") & W, "/sys read only")
    check(allowed(r9, "/usr/lib/libvulkan.so.1") & FS_EXECUTE and not allowed(r9, "/usr/lib/x") & W, "the system read and run, not written")
    check(not allowed(r9, "/etc/passwd") & W, "/etc not written")
    check(allowed(r9, "/home/p/.local/share/Steam/ubuntu12_64/steamoverlayvulkanlayer.so") & FS_READ_FILE, "a layer's library read")
    check(allowed(r9, "/home/p/icd/a.json") & FS_READ_FILE, "a Vulkan file the environment names")
    rt = "/run/user/1000/"
    for sock in ("wayland-0", "wayland-1", "pipewire-0", "pulse/native", "gamescope-0"):
        check(allowed(r9, rt + sock) & FS_RESOLVE_UNIX, "the socket %s reachable on ABI 9" % sock)
    for sock in ("bus", "discord-ipc-0", "pipewire-0-manager", "wayland-0.lock", "systemd/private"):
        check(not allowed(r9, rt + sock) & FS_RESOLVE_UNIX, "the socket %s not reachable" % sock)
    check(allowed(r9, "/tmp/.X11-unix/X0") & FS_RESOLVE_UNIX, "X11's socket reachable")
    check(not allowed(r9, "/tmp/x") & (FS_READ_FILE | W), "/tmp neither read nor written")
    beside = rules_for(9, beside=1)
    check(allowed(beside, game + "/longshot_options.ini") & W, "the settings beside the game: the game folder written (said in the log)")
    r1 = rules_for(1)
    abi1 = (1 << 13) - 1
    check(all(acc & ~abi1 == 0 for acc, _ in r1), "ABI 1: no right it does not know")
    check(not any(acc & FS_RESOLVE_UNIX for acc, _ in rules_for(8)), "no RESOLVE_UNIX before ABI 9")
    check(not any(acc & FS_IOCTL_DEV for acc, _ in rules_for(4)), "no IOCTL_DEV before ABI 5")
    check(all(acc & ~full == 0 for acc, _ in r9), "no unknown right")
    # (a socket-only rule vanishes on an ABI that cannot carry it, rather than becoming an empty rule)
    check(rt + "bus" not in [p for _, p in rules_for(7)] and rt + "wayland-0" not in [p for _, p in rules_for(7)], "no empty rule")


def test_bpf(exe):
    for arch in (X86_64, AARCH64):
        out = run(exe, "bpf", arch)
        n = int(out[0].split()[1])
        prog = [tuple(map(int, line.split()[1:])) for line in out[1:1 + n]]
        check(n == len(prog) and n > 6, "the filter for %#x" % arch)
        check(out[-1] == "small 0", "a filter that does not fit is not built")
        sock = SOCKET[arch]
        for family, want in ((1, ALLOW), (16, ALLOW), (2, ERRNO | EACCES), (10, ERRNO | EACCES), (17, ERRNO | EACCES),
                             (31, ERRNO | EACCES), (40, ERRNO | EACCES), (0, ERRNO | EACCES)):
            check(bpf_run(prog, arch, sock, family) == want, "socket(%d) on %#x" % (family, arch))
        # (only the low 32 bits are the family the kernel takes: AF_INET with high bits set is still refused)
        check(bpf_run(prog, arch, sock, (1 << 32) | 2) == ERRNO | EACCES, "AF_INET with high bits set")
        check(bpf_run(prog, arch, 425) == ERRNO | ENOSYS, "io_uring_setup refused")
        for nr in (0, 1, 3, 42, 60, 202, 435):
            check(bpf_run(prog, arch, nr, 2) == ALLOW, "call %d allowed on %#x" % (nr, arch))
        check(bpf_run(prog, I386, 102, 2) == ERRNO | ENOSYS and bpf_run(prog, I386, 359, 2) == ERRNO | ENOSYS,
              "another architecture's socketcall and socket refused")
        if arch == X86_64:
            check(bpf_run(prog, arch, 0x40000000 | 41, 2) == ERRNO | ENOSYS, "x32's socket refused")
    check(run(exe, "bpf", I386)[0] == "n 0", "no filter for an architecture the game is not built for")


def test_source():
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    linux_main = main[main.rindex("int main(int argc, char **argv) {"):]
    check(linux_main.index("hos_broker_main(argc, argv)") < linux_main.index("hos_crash_helper_main(argc, argv)"),
          "the broker's main is main()'s first call")
    start = linux_main.index("hos_sandbox_start(argc, argv) < 0")
    check(start < linux_main.index("hos_display_init();") and start < linux_main.index("hos_discord_start();") and
          start < linux_main.index("CreateThread("), "the sandbox before SDL, the Discord thread and the game's thread")
    check(linux_main.index("load_longshot_env();") < start and linux_main.index("hos_options_choose(argc, argv);") < start,
          "the sandbox after longshot_env.txt and the settings file are chosen")
    banner = between(main, '    hos_log("run_id: %s", hos_report_run_id());', "    removed_switch_notes();")
    check("hos_sandbox_log();" in banner, "what the sandbox did, in the log's banner")
    plan = (ROOT / "host/sandbox_linux.c").read_text(encoding="utf-8")
    check(plan.index("hos_broker_launch(game)") < plan.index("apply_landlock(&plan, &in, threads)") < plan.index("apply_seccomp()"),
          "the broker is started before the process is confined")
    table = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    check("SW(HOS_SANDBOX, kill, enum," in table, "HOS_SANDBOX has its row")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / "driver.c", Path(tmp) / "driver"
        src.write_text(DRIVER.replace("#include <stdio.h>", "#include <stdio.h>\n#include <stdlib.h>", 1), encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(src), "-o", str(exe)],
                       check=True, timeout=120)
        test_mode(exe)
        test_abi(exe)
        test_rules(exe)
        test_bpf(exe)
    test_source()
    print("PASS: HOS_SANDBOX's values, the Landlock plan per ABI, the rules for made-up folders, the seccomp filter, the order in main()")


if __name__ == "__main__":
    main()
