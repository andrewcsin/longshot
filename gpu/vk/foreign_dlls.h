// (longshot) DLLs that are not Longshot's, loaded into the game from its own folder: OptiScaler, and any other mod that
// goes in as a copy of one of Windows' DLLs (winmm.dll, version.dll, dxgi.dll, ...) beside longshot.exe, which Windows loads
// in place of its own. Logged once as the crash report's "report: foreign" line (builder/crates/crash/src/facts.rs), so
// a report says which mod was in, and asked by the Graphics tab's OptiScaler row (menu/optiscaler.cpp).
//
// The rules are plain functions of names and text (no Windows), so tests/test_foreign_dlls.py runs them anywhere; the
// scan of the process's modules (foreign_dlls_scan) is Windows only.
#pragma once

#include <string>
#include <vector>

namespace mkwvk {

/// One DLL of the game's folder that is not Longshot's
struct ForeignDll {
    std::string name;      // (its file name as loaded: "winmm.dll")
    std::string product;   // (its version resource's ProductName, else FileDescription: "OptiScaler"; "" when none)
    std::string version;   // (its ProductVersion, else FileVersion: "0.9.5-final (90d9568)"; "" when none)
    bool shadows_windows = false;   // (System32 has a DLL of the same name: this one is loaded in its place)
    std::string signer;    // (its Authenticode signer when Windows trusts the signature, offline: "SignPath Foundation"
                           // for OptiScaler's releases; "" when unsigned or the signature does not hold)
    std::string folder;    // (the folder it was loaded from, for the OptiScaler row's ini; never logged)
    long unchecked = 0;    // (WinVerifyTrust's error when it could neither trust nor reject the signature: "signature not
                           // checked" in the log, never "not signed" (a confined game, mod-api's sandbox, may not reach
                           // what the check needs); 0 otherwise)
};

namespace foreign_dlls {
/// (the menu key OptiScaler uses when its ini says auto or nothing: Insert, VK_INSERT)
constexpr int kOptiScalerDefaultKey = 0x2D;

/// Whether a module loaded from the game's folder counts as foreign: it stands in for one of Windows' DLLs, it is an ASI
/// plugin, or its version resource names OptiScaler. Longshot's own DLLs (longshot_vk.dll, SDL3.dll, the vendors' runtimes)
/// are none of those
bool counts(const std::string& name, const std::string& product, bool shadows_windows);
/// Whether this DLL is OptiScaler (its version resource's ProductName or FileDescription says so, whatever its file name)
bool is_optiscaler(const ForeignDll& d);
/// The log's text for them, after "report: foreign ": "winmm.dll (OptiScaler 0.9.5-final (90d9568), signed by SignPath
/// Foundation, in place of Windows' own); x.asi (not signed)". Names, versions and signers only: no folder, so nothing
/// private. "" when there are none
std::string line(const std::vector<ForeignDll>& dlls);
/// OptiScaler's menu key from its OptiScaler.ini's text: [Menu]'s ShortcutKey, a Windows key code in hex (0x2D) or
/// decimal; auto, empty, a missing line or a value that does not read gives Insert (OptiScaler's own default); -1 (none)
/// when the ini turns the key off
int optiscaler_key(const std::string& ini_text);
/// OptiScaler's shortcut keys, each a line of its ini's [Menu]: its name there, what it does, the key "auto" means
/// (OptiScaler's own default) and the one the builder writes when it places OptiScaler (the user's choice: F5 its menu; its
/// frame generation's off, -1, as that is (Longshot's own FSR 3.1 FG and DLSS FG do it); its FPS overlay's two off:
/// Longshot has its own FPS counter). The Controls tab has a row for each with a placed key: the menu's
struct OptiScalerKey {
    const char* name;
    const char* what;
    int auto_key;
    int placed_key;
};
constexpr int kOptiScalerKeyCount = 4;
inline constexpr OptiScalerKey kOptiScalerKeys[kOptiScalerKeyCount] = {
    {"ShortcutKey", "menu", 0x2D, 0x74},                    // (Insert; F5)
    {"FGShortcutKey", "frame generation", 0x23, -1},        // (End; off)
    {"FpsShortcutKey", "FPS overlay", 0x21, -1},            // (Page Up; off)
    {"FpsCycleShortcutKey", "FPS overlay style", 0x22, -1},     // (Page Down; off)
};
/// One of those keys from the ini's text (kOptiScalerKeys[which]): as optiscaler_key reads ShortcutKey, its own auto_key for
/// auto, an empty or missing line or a value that does not read; -1 when the ini turns it off
int optiscaler_key_at(const std::string& ini_text, int which);
/// Whether one of OptiScaler's keys would clash with Longshot's own: Insert and F1 (this menu), Esc (Menu shortcut's
/// third choice), Home (the Debug tab), Page Up, Page Down and End (this menu's long lists), F10, F11 (full screen). No key
/// (-1) is no clash; auto is OptiScaler's default, which for every one of its keys is one of these
bool key_clashes(int vk);
/// The menu key the builder gives OptiScaler: F5 (VK_F5), kOptiScalerKeys[0].placed_key
constexpr int kOptiScalerKey = 0x74;
/// The keys the Controls tab's OptiScaler rows offer: none of Longshot's (key_clashes), not F12 (Steam's
/// screenshot key): F2 to F9, Pause, Scroll Lock. A key bound to one of the game's controls is skipped there too
constexpr int kOfferedKeyCount = 10;
inline const std::vector<int>& offered_keys() {
    static const std::vector<int> keys = {0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x13, 0x91};
    return keys;
}
/// ini_text with [Menu]'s ShortcutKey set to key (hex): only that line changed, or added under [Menu] (a [Menu] section
/// added at the end when there is none); every other byte as it was, the file's own line endings kept
std::string set_optiscaler_key(const std::string& ini_text, int key);
/// The same for kOptiScalerKeys[which]'s line
std::string set_optiscaler_key_at(const std::string& ini_text, int which, int key);
/// Whether OptiScaler takes NVIDIA DLSS's inputs, by its ini's text: [Inputs] EnableDlssInputs, on unless false (or 0)
bool optiscaler_takes_dlss(const std::string& ini_text);
/// A Windows key code's name for the menu's lines: "F7", "Insert", "Home", "A"; "key 0x.." for one without a short name
std::string key_name(int vk);
}  // namespace foreign_dlls

/// The foreign DLLs loaded now from the folder of the game's executable (and below it), in load order. Windows only;
/// empty elsewhere
std::vector<ForeignDll> foreign_dlls_scan();
/// The scan once, on a thread of its own (a signature check reads the whole DLL: ~145 ms for OptiScaler's 26 MB, which the
/// renderer's start does not wait for); log is given the "report: foreign" text when there are any. Once a run
void foreign_dlls_start(void (*log)(const std::string& line));
/// OptiScaler as that scan found it (it is loaded at the start and stays), or nullptr: not in the game, or the scan not
/// done yet
const ForeignDll* optiscaler_loaded();
/// OptiScaler loaded and taking NVIDIA DLSS's inputs, by its OptiScaler.ini (read again at most every 2 seconds: the
/// player may change it in OptiScaler's own menu)
bool optiscaler_takes_dlss_now();
/// Whether this process may write the existing file at path (UTF-8): opened for writing and closed at once, nothing written,
/// its contents and times as they were. False where the game may not write its own folder (mod-api's sandbox refuses it),
/// for a read-only file, or one that is not there. Windows only; false elsewhere
bool file_writable(const std::string& path);

}  // namespace mkwvk
