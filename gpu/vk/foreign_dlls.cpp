// (longshot) DLLs that are not Longshot's, loaded into the game from its own folder (foreign_dlls.h)
#include "foreign_dlls.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#endif

namespace mkwvk {
namespace foreign_dlls {
namespace {
std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
bool ends_with(const std::string& s, const char* tail) {
    const size_t n = std::char_traits<char>::length(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}
std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) a++;
    while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}
}  // namespace

bool counts(const std::string& name, const std::string& product, bool shadows_windows) {
    if (shadows_windows) return true;
    if (ends_with(lower(name), ".asi")) return true;
    return lower(product).find("optiscaler") != std::string::npos;
}

bool is_optiscaler(const ForeignDll& d) { return lower(d.product).find("optiscaler") != std::string::npos; }

std::string line(const std::vector<ForeignDll>& dlls) {
    std::string out;
    for (const ForeignDll& d : dlls) {
        if (!out.empty()) out += "; ";
        out += d.name;
        std::string about = d.product;
        if (!d.version.empty()) about += (about.empty() ? "" : " ") + d.version;
        std::string sig = "signed by " + d.signer;
        if (d.signer.empty() && d.unchecked) {
            char b[64];
            std::snprintf(b, sizeof b, "signature not checked (error 0x%08lX)", (unsigned long)d.unchecked);
            sig = b;
        } else if (d.signer.empty()) {
            sig = "not signed";
        }
        about += (about.empty() ? "" : ", ") + sig;
        if (d.shadows_windows) about += about.empty() ? "in place of Windows' own" : ", in place of Windows' own";
        if (!about.empty()) out += " (" + about + ")";
    }
    return out;
}

int optiscaler_key(const std::string& ini_text) { return optiscaler_key_at(ini_text, 0); }

int optiscaler_key_at(const std::string& ini_text, int which) {
    const int fallback = kOptiScalerKeys[which].auto_key;
    const std::string wanted = lower(kOptiScalerKeys[which].name);
    bool in_menu = false;
    size_t at = 0;
    while (at <= ini_text.size()) {
        size_t end = ini_text.find('\n', at);
        if (end == std::string::npos) end = ini_text.size();
        std::string l = trim(ini_text.substr(at, end - at));
        at = end + 1;
        if (l.empty() || l[0] == ';' || l[0] == '#') continue;
        if (l[0] == '[') {
            in_menu = lower(l) == "[menu]";
            continue;
        }
        if (!in_menu) continue;
        const size_t eq = l.find('=');
        if (eq == std::string::npos || lower(trim(l.substr(0, eq))) != wanted) continue;
        std::string v = trim(l.substr(eq + 1));
        if (const size_t c = v.find(';'); c != std::string::npos) v = trim(v.substr(0, c));
        if (v.empty() || lower(v) == "auto") return fallback;
        char* stop = nullptr;
        const long k = std::strtol(v.c_str(), &stop, 0);   // (0x2D or 45)
        if (!stop || *stop) return fallback;
        if (k == -1) return -1;
        return k > 0 && k < 256 ? (int)k : fallback;
    }
    return fallback;
}
bool key_clashes(int vk) {
    switch (vk) {
    case 0x2D: case 0x70: case 0x1B: case 0x24: case 0x21: case 0x22: case 0x23: case 0x79: case 0x7A: return true;
    default: return false;
    }
}

std::string set_optiscaler_key(const std::string& ini_text, int key) { return set_optiscaler_key_at(ini_text, 0, key); }

std::string set_optiscaler_key_at(const std::string& ini_text, int which, int key) {
    const std::string wanted = lower(kOptiScalerKeys[which].name);
    char value[64];
    std::snprintf(value, sizeof value, "%s=0x%02X", kOptiScalerKeys[which].name, key & 0xFF);
    const std::string eol = ini_text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::string out;
    bool in_menu = false, done = false, menu_seen = false;
    size_t at = 0;
    while (at < ini_text.size()) {
        size_t end = ini_text.find('\n', at);
        const size_t next = end == std::string::npos ? ini_text.size() : end + 1;
        const std::string raw = ini_text.substr(at, next - at);   // (with its own line ending)
        const std::string l = trim(raw);
        at = next;
        if (!l.empty() && l[0] == '[') {
            if (in_menu && !done) out += value + eol, done = true;   // ([Menu] without the line: added at its end)
            in_menu = lower(l) == "[menu]";
            menu_seen |= in_menu;
        } else if (in_menu && !done && !l.empty() && l[0] != ';' && l[0] != '#') {
            const size_t eq = l.find('=');
            if (eq != std::string::npos && lower(trim(l.substr(0, eq))) == wanted) {
                const size_t ending = raw.find_last_not_of("\r\n");
                out += value + raw.substr(ending == std::string::npos ? 0 : ending + 1);
                done = true;
                continue;
            }
        }
        out += raw;
    }
    if (!done) {
        if (!out.empty() && out.back() != '\n') out += eol;
        if (!in_menu || !menu_seen) out += "[Menu]" + eol;
        out += value + eol;
    }
    return out;
}

bool optiscaler_takes_dlss(const std::string& ini_text) {
    bool in_inputs = false;
    size_t at = 0;
    while (at < ini_text.size()) {
        size_t end = ini_text.find('\n', at);
        if (end == std::string::npos) end = ini_text.size();
        std::string l = trim(ini_text.substr(at, end - at));
        at = end + 1;
        if (l.empty() || l[0] == ';' || l[0] == '#') continue;
        if (l[0] == '[') {
            in_inputs = lower(l) == "[inputs]";
            continue;
        }
        const size_t eq = l.find('=');
        if (!in_inputs || eq == std::string::npos || lower(trim(l.substr(0, eq))) != "enabledlssinputs") continue;
        std::string v = lower(trim(l.substr(eq + 1)));
        if (const size_t sc = v.find(';'); sc != std::string::npos) v = trim(v.substr(0, sc));
        return !(v == "false" || v == "0");
    }
    return true;   // (auto, or no line: OptiScaler's default, on)
}

std::string key_name(int vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, (char)vk);
    if (vk >= 0x70 && vk <= 0x87) return "F" + std::to_string(vk - 0x70 + 1);   // (VK_F1 to VK_F24)
    switch (vk) {
    case 0x2D: return "Insert";
    case 0x2E: return "Delete";
    case 0x24: return "Home";
    case 0x23: return "End";
    case 0x21: return "Page Up";
    case 0x22: return "Page Down";
    case 0x13: return "Pause";
    case 0x91: return "Scroll Lock";
    case 0x08: return "Backspace";
    default: break;
    }
    char b[16];
    std::snprintf(b, sizeof b, "key 0x%02X", vk & 0xFF);
    return b;
}
}  // namespace foreign_dlls

#ifdef _WIN32
namespace {
std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
std::wstring module_path(HMODULE m) {
    std::wstring p(32768, L'\0');
    const DWORD n = GetModuleFileNameW(m, p.data(), (DWORD)p.size());
    p.resize(n < p.size() ? n : 0);
    return p;
}
std::wstring folder_of(const std::wstring& p) {
    const size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? std::wstring() : p.substr(0, s);
}
std::wstring lower_w(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}
/// (a version resource's string, in its first language and code page: ProductName, FileDescription, ...)
struct VersionReader {
    using Size = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
    using Info = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
    using Query = BOOL(WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);
    HMODULE lib = nullptr;
    Size size = nullptr;
    Info info = nullptr;
    Query query = nullptr;
    VersionReader() {
        // (System32's, by its full path: a version.dll beside the game may be the very mod being looked at)
        wchar_t sys[MAX_PATH];
        const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
        if (n && n < MAX_PATH) lib = LoadLibraryExW((std::wstring(sys, n) + L"\\version.dll").c_str(), nullptr, 0);
        if (!lib) return;
        size = (Size)(void*)GetProcAddress(lib, "GetFileVersionInfoSizeW");
        info = (Info)(void*)GetProcAddress(lib, "GetFileVersionInfoW");
        query = (Query)(void*)GetProcAddress(lib, "VerQueryValueW");
    }
    ~VersionReader() {
        if (lib) FreeLibrary(lib);
    }
    void read(const std::wstring& file, std::string* product, std::string* version) const {
        if (!size || !info || !query) return;
        DWORD unused = 0;
        const DWORD bytes = size(file.c_str(), &unused);
        if (!bytes || bytes > 16u * 1024 * 1024) return;
        std::vector<unsigned char> data(bytes);
        if (!info(file.c_str(), 0, bytes, data.data())) return;
        struct Lang { WORD language, codepage; }* langs = nullptr;
        UINT length = 0;
        if (!query(data.data(), L"\\VarFileInfo\\Translation", (void**)&langs, &length) || length < sizeof(Lang)) return;
        wchar_t base[64];
        swprintf(base, 64, L"\\StringFileInfo\\%04x%04x\\", langs[0].language, langs[0].codepage);
        auto field = [&](const wchar_t* name) -> std::string {
            wchar_t* v = nullptr;
            UINT n = 0;
            if (!query(data.data(), (std::wstring(base) + name).c_str(), (void**)&v, &n) || !v || !n) return {};
            std::wstring w(v);
            return narrow(w);
        };
        *product = field(L"ProductName");
        if (product->empty()) *product = field(L"FileDescription");
        *version = field(L"ProductVersion");
        if (version->empty()) *version = field(L"FileVersion");
    }
};
/// (the signer of a file whose Authenticode signature Windows trusts, checked offline: no revocation check, no download;
/// "" when it is unsigned or the signature does not hold. wintrust.dll and crypt32.dll from System32, loaded here only)
struct SignatureReader {
    using Verify = LONG(WINAPI*)(HWND, GUID*, LPVOID);
    using ProvData = CRYPT_PROVIDER_DATA*(WINAPI*)(HANDLE);
    using ProvSigner = CRYPT_PROVIDER_SGNR*(WINAPI*)(CRYPT_PROVIDER_DATA*, DWORD, BOOL, DWORD);
    using NameOf = DWORD(WINAPI*)(PCCERT_CONTEXT, DWORD, DWORD, void*, LPWSTR, DWORD);
    HMODULE trust = nullptr, crypt = nullptr;
    Verify verify = nullptr;
    ProvData prov_data = nullptr;
    ProvSigner prov_signer = nullptr;
    NameOf name_of = nullptr;
    SignatureReader() {
        trust = LoadLibraryExW(L"wintrust.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        crypt = LoadLibraryExW(L"crypt32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!trust || !crypt) return;
        verify = (Verify)(void*)GetProcAddress(trust, "WinVerifyTrust");
        prov_data = (ProvData)(void*)GetProcAddress(trust, "WTHelperProvDataFromStateData");
        prov_signer = (ProvSigner)(void*)GetProcAddress(trust, "WTHelperGetProvSignerFromChain");
        name_of = (NameOf)(void*)GetProcAddress(crypt, "CertGetNameStringW");
    }
    ~SignatureReader() {
        if (trust) FreeLibrary(trust);
        if (crypt) FreeLibrary(crypt);
    }
    std::string signer(const std::wstring& file, long* unchecked) const {
        if (!verify || !prov_data || !prov_signer || !name_of) return {};
        WINTRUST_FILE_INFO fi{};
        fi.cbStruct = sizeof fi;
        fi.pcwszFilePath = file.c_str();
        WINTRUST_DATA wd{};
        wd.cbStruct = sizeof wd;
        wd.dwUIChoice = WTD_UI_NONE;
        wd.fdwRevocationChecks = WTD_REVOKE_NONE;
        wd.dwUnionChoice = WTD_CHOICE_FILE;
        wd.pFile = &fi;
        wd.dwStateAction = WTD_STATEACTION_VERIFY;
        wd.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE;
        GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
        const LONG r = verify((HWND)INVALID_HANDLE_VALUE, &action, &wd);
        // (no signature, or one that is there and fails: not signed; anything else (the check could not run): unchecked)
        const bool decided = r == ERROR_SUCCESS || r == TRUST_E_NOSIGNATURE || r == (LONG)TRUST_E_SUBJECT_FORM_UNKNOWN ||
                             r == (LONG)TRUST_E_BAD_DIGEST || r == (LONG)CERT_E_UNTRUSTEDROOT || r == (LONG)CERT_E_CHAINING ||
                             r == (LONG)TRUST_E_EXPLICIT_DISTRUST || r == (LONG)CERT_E_REVOKED || r == (LONG)CERT_E_EXPIRED ||
                             r == (LONG)TRUST_E_SUBJECT_NOT_TRUSTED;
        if (!decided && unchecked) *unchecked = r;
        std::string who;
        if (r == ERROR_SUCCESS)
            if (CRYPT_PROVIDER_DATA* pd = prov_data(wd.hWVTStateData))
                if (CRYPT_PROVIDER_SGNR* sg = prov_signer(pd, 0, FALSE, 0); sg && sg->csCertChain && sg->pasCertChain) {
                    wchar_t name[256] = {};
                    if (name_of(sg->pasCertChain[0].pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, 256) > 1)
                        who = narrow(name);
                }
        wd.dwStateAction = WTD_STATEACTION_CLOSE;
        verify((HWND)INVALID_HANDLE_VALUE, &action, &wd);
        return who;
    }
};
}  // namespace

std::vector<ForeignDll> foreign_dlls_scan() {
    std::vector<ForeignDll> out;
    using Enum = BOOL(WINAPI*)(HANDLE, HMODULE*, DWORD, LPDWORD);
    const auto enum_modules = (Enum)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "K32EnumProcessModules");
    if (!enum_modules) return out;
    std::vector<HMODULE> mods(512);
    DWORD need = 0;
    if (!enum_modules(GetCurrentProcess(), mods.data(), (DWORD)(mods.size() * sizeof(HMODULE)), &need)) return out;
    if (need > mods.size() * sizeof(HMODULE)) {
        mods.resize(need / sizeof(HMODULE) + 16);
        if (!enum_modules(GetCurrentProcess(), mods.data(), (DWORD)(mods.size() * sizeof(HMODULE)), &need)) return out;
    }
    mods.resize(need / sizeof(HMODULE));
    const std::wstring game = lower_w(folder_of(module_path(nullptr)));
    if (game.empty()) return out;
    wchar_t sys[MAX_PATH];
    const UINT sn = GetSystemDirectoryW(sys, MAX_PATH);
    const std::wstring system = sn && sn < MAX_PATH ? std::wstring(sys, sn) : std::wstring();
    const VersionReader versions;
    const SignatureReader signatures;
    for (HMODULE m : mods) {
        const std::wstring path = module_path(m);
        if (path.empty() || m == GetModuleHandleW(nullptr)) continue;
        const std::wstring folder = folder_of(path);
        const std::wstring lf = lower_w(folder);
        if (lf.compare(0, game.size(), game) != 0 || (lf.size() > game.size() && lf[game.size()] != L'\\')) continue;
        const std::wstring file = path.substr(folder.size() + 1);
        ForeignDll d;
        d.name = narrow(file);
        d.folder = narrow(folder);
        d.shadows_windows = !system.empty() && GetFileAttributesW((system + L"\\" + file).c_str()) != INVALID_FILE_ATTRIBUTES;
        versions.read(path, &d.product, &d.version);
        if (!foreign_dlls::counts(d.name, d.product, d.shadows_windows)) continue;
        d.signer = signatures.signer(path, &d.unchecked);
        out.push_back(std::move(d));
    }
    return out;
}

#else
std::vector<ForeignDll> foreign_dlls_scan() { return {}; }
#endif

namespace {
std::atomic<bool> scanned{false};
std::vector<ForeignDll> found;   // (written once, before scanned: read only after it)
}  // namespace

void foreign_dlls_start(void (*log)(const std::string& line)) {
    static std::once_flag once;
    std::call_once(once, [log] {
        std::thread([log] {
            found = foreign_dlls_scan();
            scanned.store(true, std::memory_order_release);
            if (log && !found.empty()) log(foreign_dlls::line(found));
        }).detach();
    });
}

bool optiscaler_takes_dlss_now() {
    const ForeignDll* d = optiscaler_loaded();
    if (!d) return false;
    static std::mutex m;
    static bool takes = true;
    static std::chrono::steady_clock::time_point read{};
    std::lock_guard<std::mutex> lock(m);
    const auto now = std::chrono::steady_clock::now();
    if (!read.time_since_epoch().count() || now - read >= std::chrono::seconds(2)) {
        read = now;
        std::ifstream ini(d->folder + "\\OptiScaler.ini", std::ios::binary);
        std::stringstream text;
        if (ini) text << ini.rdbuf();
        takes = foreign_dlls::optiscaler_takes_dlss(text.str());   // (no ini: OptiScaler's default, on)
    }
    return takes;
}

bool file_writable(const std::string& path) {
#ifdef _WIN32
    if (path.empty()) return false;
    const int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), (int)path.size(), nullptr, 0);
    std::wstring w((size_t)(n > 0 ? n : 0), L'\0');
    if (n <= 0 || !MultiByteToWideChar(CP_UTF8, 0, path.c_str(), (int)path.size(), w.data(), n)) return false;
    // (OPEN_EXISTING: never made, never cut short; closed with nothing written, so its time stays too)
    const HANDLE h = CreateFileW(w.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
#else
    (void)path;
    return false;
#endif
}

const ForeignDll* optiscaler_loaded() {
    if (!scanned.load(std::memory_order_acquire)) return nullptr;
    for (const ForeignDll& d : found)
        if (foreign_dlls::is_optiscaler(d)) return &d;
    return nullptr;
}

}  // namespace mkwvk
