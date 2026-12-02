# SPDX-License-Identifier: GPL-3.0-or-later
"""DLLs beside the game that are not Longshot's (gpu/vk/foreign_dlls.h): OptiScaler, which players put beside longshot.exe as
winmm.dll, and any other mod that goes in as a copy of one of Windows' DLLs. Before this, nothing in the log or the crash
report said such a DLL was in the game, and a crash in OptiScaler read "winmm.dll+0x..." as if it were Windows' own.

Checked without a game or a GPU, by compiling gpu/vk/foreign_dlls.cpp:
- which modules count (one that stands in for a System32 DLL, an ASI plugin, OptiScaler under any name) and which don't
  (Longshot's own DLLs, the vendors' runtimes);
- the log's "report: foreign" text: names, versions and signers, never a folder;
- OptiScaler's menu key from its OptiScaler.ini ([Menu] ShortcutKey: auto, hex, decimal, -1, comments, other sections);
- the key's name for the menu row; which keys clash with Longshot's; the ini's ShortcutKey set to F7, that line only;
- on Windows, the scan itself: a DLL named version.dll beside the test program, loaded, is found as foreign, in place of
  Windows' own and not signed; the program's own folder is the game's, and a DLL elsewhere is not listed;
- the crash report reads the line (builder/crates/crash: facts.rs "report: foreign", report.rs's section).

python -I -B tests/test_foreign_dlls.py [--cc clang] [--cxx clang++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compiler_command import parse_compiler  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

RULES = r"""
#include "foreign_dlls.h"
#include <cstdio>
#include <cstring>
#include <atomic>
#include <string>
#ifdef _WIN32
#include <windows.h>
#endif
using namespace mkwvk;
static int failed = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); failed++; } else std::printf("ok   %s\n", #c); } while (0)
int main(int argc, char** argv) {
    using namespace mkwvk::foreign_dlls;
    CHECK(counts("winmm.dll", "OptiScaler", true));
    CHECK(counts("winmm.dll", "", true));                 // (any DLL in place of Windows' own)
    CHECK(counts("ReShade.ASI", "", false));              // (an ASI plugin, whatever its case)
    CHECK(counts("nvngx.dll", "OptiScaler", false));      // (OptiScaler under another name)
    CHECK(!counts("longshot_vk.dll", "", false));
    CHECK(!counts("libxess.dll", "XeSS SDK", false));
    CHECK(!counts("amd_fidelityfx_upscaler_vk.dll", "AMD FidelityFX Upscaler", false));
    ForeignDll opti{"winmm.dll", "OptiScaler", "0.9.5-final (90d9568)", true, "SignPath Foundation", "C:\\Users\\someone\\game"};
    ForeignDll asi{"x.asi", "", "", false, "", "C:\\Users\\someone\\game\\plugins"};
    CHECK(is_optiscaler(opti) && !is_optiscaler(asi));
    const std::string l = line({opti, asi});
    std::printf("line: %s\n", l.c_str());
    CHECK(l == "winmm.dll (OptiScaler 0.9.5-final (90d9568), signed by SignPath Foundation, in place of Windows' own); "
               "x.asi (not signed)");
    CHECK(l.find("someone") == std::string::npos);        // (no folder: nothing private)
    CHECK(line({}).empty());
    ForeignDll odd{"dxgi.dll", "", "", true, "", "x", (long)0x80096001UL};   // (the check could not run: never "not signed")
    CHECK(line({odd}) == "dxgi.dll (signature not checked (error 0x80096001), in place of Windows' own)");
    CHECK(optiscaler_key("") == 0x2D);
    CHECK(optiscaler_key("[Menu]\nShortcutKey=auto\n") == 0x2D);
    CHECK(optiscaler_key("[Menu]\r\n; a comment\r\nShortcutKey=0x76\r\n") == 0x76);
    CHECK(optiscaler_key("[menu]\nshortcutkey = 118 ; F7\n") == 118);
    CHECK(optiscaler_key("[Menu]\nShortcutKey=-1\n") == -1);
    CHECK(optiscaler_key("[FrameGen]\nShortcutKey=0x24\n[Menu]\nScale=auto\n") == 0x2D);   // (another section's key)
    CHECK(optiscaler_key("[Menu]\nShortcutKey=banana\n") == 0x2D);
    CHECK(optiscaler_key("[Menu]\nShortcutKey=0x1234\n") == 0x2D);
    CHECK(key_name(0x76) == "F7" && key_name(0x2D) == "Insert" && key_name(0x24) == "Home" && key_name('K') == "K");
    CHECK(key_name(0xBA) == "key 0xBA");
    // (whether OptiScaler takes DLSS's inputs: [Inputs] EnableDlssInputs, on unless false or 0; another section's not)
    CHECK(optiscaler_takes_dlss("") && optiscaler_takes_dlss("[Inputs]\nEnableDlssInputs=auto\n"));
    CHECK(optiscaler_takes_dlss("[Inputs]\r\nEnableDlssInputs=true\r\n"));
    CHECK(!optiscaler_takes_dlss("[Inputs]\nEnableXeSSInputs=true\nEnableDlssInputs=false ; off\n"));
    CHECK(!optiscaler_takes_dlss("[inputs]\nenabledlssinputs = 0\n"));
    CHECK(optiscaler_takes_dlss("[Menu]\nEnableDlssInputs=false\n[Inputs]\nEnableDlssInputs=auto\n"));
    CHECK(key_clashes(0x2D) && key_clashes(0x70) && key_clashes(0x1B) && key_clashes(0x24) && key_clashes(0x23));
    CHECK(key_clashes(0x21) && key_clashes(0x22) && key_clashes(0x79) && key_clashes(0x7A));   // (Page Up, Page Down, F10, F11)
    // (OptiScaler's four keys: each read from its own line, its own default for auto; the placed ones offered, apart and
    // clear of Longshot's, F5 the menu; the FPS overlay's off)
    const std::string four = "[Menu]\nShortcutKey=0x74\nFGShortcutKey=auto\nFpsShortcutKey=-1\n";
    CHECK(optiscaler_key_at(four, 0) == 0x74 && optiscaler_key_at(four, 1) == 0x23 && optiscaler_key_at(four, 2) == -1 &&
          optiscaler_key_at(four, 3) == 0x22);
    CHECK(optiscaler_key_at(set_optiscaler_key_at(four, 1, 0x75), 1) == 0x75 && optiscaler_key_at(set_optiscaler_key_at(four, 1, 0x75), 0) == 0x74);
    CHECK(set_optiscaler_key_at(four, 1, 0x75) == "[Menu]\nShortcutKey=0x74\nFGShortcutKey=0x75\nFpsShortcutKey=-1\n");
    CHECK(kOptiScalerKey == 0x74 && kOptiScalerKeys[0].placed_key == 0x74 && kOptiScalerKeys[1].placed_key == -1);   // (its FG off)
    CHECK(kOptiScalerKeys[2].placed_key == -1 && kOptiScalerKeys[3].placed_key == -1);
    for (const auto& k : kOptiScalerKeys) CHECK(key_clashes(k.auto_key));   // (every default of OptiScaler's is one of Longshot's)
    CHECK(!key_clashes(0x76) && !key_clashes(-1) && !key_clashes(0x77));
    {   // (the Controls row's keys: as many as its range, F7 among them, none of Longshot's, no F12, no repeats)
        const auto& keys = offered_keys();
        bool ok = (int)keys.size() == kOfferedKeyCount, f5 = false, f6 = false;
        for (size_t i = 0; i < keys.size(); i++) {
            ok = ok && !key_clashes(keys[i]) && keys[i] != 0x7B && key_name(keys[i]).rfind("key 0x", 0) != 0;
            for (size_t j = 0; j < i; j++) ok = ok && keys[j] != keys[i];
            f5 = f5 || keys[i] == 0x74, f6 = f6 || keys[i] == 0x75;
        }
        CHECK(ok && f5 && f6);
    }
    // (the ini: only ShortcutKey's line changes, its comment dropped, everything else byte for byte, CRLF kept)
    const std::string crlf = "; OptiScaler\r\n[Menu]\r\nOverlayMenu=auto\r\nShortcutKey=auto ; Insert\r\nScale=1.0\r\n[Log]\r\nLogToFile=true\r\n";
    CHECK(set_optiscaler_key(crlf, 0x76) == "; OptiScaler\r\n[Menu]\r\nOverlayMenu=auto\r\nShortcutKey=0x76\r\nScale=1.0\r\n[Log]\r\nLogToFile=true\r\n");
    CHECK(optiscaler_key(set_optiscaler_key(crlf, 0x76)) == 0x76);
    CHECK(set_optiscaler_key("[Menu]\nScale=1\n[Log]\nx=1\n", 0x76) == "[Menu]\nScale=1\nShortcutKey=0x76\n[Log]\nx=1\n");
    CHECK(set_optiscaler_key("[Log]\nx=1", 0x76) == "[Log]\nx=1\n[Menu]\nShortcutKey=0x76\n");
    CHECK(set_optiscaler_key("[Menu]\nScale=1\n", 0x76) == "[Menu]\nScale=1\nShortcutKey=0x76\n");
    CHECK(set_optiscaler_key("", 0x76) == "[Menu]\nShortcutKey=0x76\n");
    CHECK(set_optiscaler_key("[FrameGen]\nShortcutKey=0x24\n", 0x76) == "[FrameGen]\nShortcutKey=0x24\n[Menu]\nShortcutKey=0x76\n");
#ifdef _WIN32
    if (argc > 1) {   // (the scan: argv[1] is the version.dll beside this program, argv[2] one in another folder)
        const bool beside = LoadLibraryA(argv[1]) != nullptr, elsewhere = LoadLibraryA(argv[2]) != nullptr;
        CHECK(beside && elsewhere);
        const auto found = foreign_dlls_scan();
        std::printf("scan: %s\n", line(found).c_str());
        int mine = 0, other = 0;
        for (const ForeignDll& d : found) {
            if (_stricmp(d.name.c_str(), "version.dll") == 0) {
                mine++;
                CHECK(d.shadows_windows && d.signer.empty());
            }
            if (_stricmp(d.name.c_str(), "elsewhere_winmm.dll") == 0 || _stricmp(d.name.c_str(), "winmm.dll") == 0) other++;
        }
        CHECK(mine == 1);
        CHECK(other == 0);   // (a DLL outside the program's folder, and Windows' own winmm.dll, are not listed)
        // (the scan on its own thread: its line given to the log, once; no OptiScaler here)
        static std::atomic<int> lines{0};
        static std::string said;
        foreign_dlls_start([](const std::string& l) { said = l; lines++; });
        foreign_dlls_start([](const std::string&) { lines += 100; });   // (a second start does nothing)
        for (int i = 0; i < 500 && !lines; i++) Sleep(10);
        CHECK(lines == 1 && said.find("version.dll (not signed, in place of Windows' own)") != std::string::npos);
        CHECK(optiscaler_loaded() == nullptr);
        // (whether the game may write OptiScaler.ini: a file it may, unchanged by asking; a read-only one, as a folder the
        // game may not write (mod-api's sandbox) refuses it, and a missing one, it may not)
        std::string ini = argv[1];
        ini = ini.substr(0, ini.find_last_of("\\/") + 1) + "OptiScaler.ini";
        if (FILE* f = std::fopen(ini.c_str(), "wb")) std::fputs("[Menu]\nShortcutKey=0x74\n", f), std::fclose(f);
        WIN32_FILE_ATTRIBUTE_DATA before{}, after{};
        GetFileAttributesExA(ini.c_str(), GetFileExInfoStandard, &before);
        CHECK(file_writable(ini));
        GetFileAttributesExA(ini.c_str(), GetFileExInfoStandard, &after);
        CHECK(before.nFileSizeLow == after.nFileSizeLow &&
              CompareFileTime(&before.ftLastWriteTime, &after.ftLastWriteTime) == 0);   // (nothing written)
        SetFileAttributesA(ini.c_str(), FILE_ATTRIBUTE_READONLY);
        CHECK(!file_writable(ini));
        SetFileAttributesA(ini.c_str(), FILE_ATTRIBUTE_NORMAL);
        CHECK(!file_writable(ini + ".missing") && !file_writable(""));
    }
#else
    (void)argc, (void)argv;
#endif
    std::printf(failed ? "%d failed\n" : "all passed\n", failed);
    return failed ? 1 : 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "clang"))   # (the C compiler: the Windows check's DLLs)
    parser.add_argument("--cxx", default="clang++")
    args = parser.parse_args()
    failures = 0
    windows = os.name == "nt"
    with tempfile.TemporaryDirectory(prefix="foreign-dlls-") as tmp:
        t = Path(tmp)
        (t / "game").mkdir()
        (t / "other").mkdir()
        cpp, exe = t / "rules.cpp", t / "game" / ("rules.exe" if windows else "rules")
        cpp.write_text(RULES, encoding="utf-8")
        libs = ["-luser32"] if windows else []
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(VK), str(cpp),
                        str(VK / "foreign_dlls.cpp"), "-o", str(exe)] + libs, check=True)
        run = [str(exe)]
        if windows:
            # (two empty DLLs: one named as Windows' version.dll beside the program, one in another folder)
            dll = t / "empty.c"
            dll.write_text("int longshot_foreign_dll_test(void) { return 1; }\n", encoding="utf-8")
            cc = parse_compiler(args.cc)
            for out in (t / "game" / "version.dll", t / "other" / "elsewhere_winmm.dll"):
                subprocess.run(cc + ["-shared", "-x", "c", str(dll), "-o", str(out)], check=True)
            run += [str(t / "game" / "version.dll"), str(t / "other" / "elsewhere_winmm.dll")]
        r = subprocess.run(run, capture_output=True, text=True)
        print(r.stdout, end="")
        failures += r.returncode != 0
    # (the crash report: facts.rs reads the line, report.rs gives it its own section)
    facts = (ROOT / "builder" / "crates" / "crash" / "src" / "facts.rs").read_text(encoding="utf-8")
    report = (ROOT / "builder" / "crates" / "crash" / "src" / "report.rs").read_text(encoding="utf-8")
    main_cpp = (VK / "vk_main.cpp").read_text(encoding="utf-8")
    for ok, what in (('"] report: foreign "' in facts and "self.foreign = take(" in facts, "facts.rs reads report: foreign"),
                     ("DLLs beside the game that are not Longshot's" in report and "f.foreign" in report,
                      "report.rs has the foreign DLLs' section"),
                     ('logf("report: foreign %s"' in main_cpp, "vk_main.cpp logs report: foreign")):
        print(("ok   " if ok else "FAIL ") + what)
        failures += not ok
    print("%d failed" % failures if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
