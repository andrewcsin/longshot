// The Insert menu's Bug report: what is read and how it is written (vk_bug_report.h). No Vulkan and no menu here:
// tests/test_bug_report.py compiles this file alone.
#include "vk_bug_report.h"
#include "compat/longshot_redact.h"
#include "compat/longshot_coop_lines.h"   // (the log's co-op lines: no report holds one)

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <sys/stat.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <intrin.h>
#include <io.h>
#undef min
#undef max
#else
#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif
#include <pwd.h>
#include <sys/utsname.h>
#include <unistd.h>
extern char** environ;
#endif

namespace mkwvk::bug_report {
namespace {

// (a log is copied whole up to 10 MB, well within what the issue tracker takes; a longer one keeps its first MB, where the start, the
// device and the options are, and its last 9 MB, where the problem usually is: an hour of play logs about 10 MB)
constexpr uint64_t kLogCap = 10ull << 20, kLogHead = 1ull << 20;
constexpr const char* kIssues = "https://git.magicbean.dev/MagicBeanDev/Longshot/issues/new/choose";
constexpr const char* kForm = "https://git.magicbean.dev/MagicBeanDev/Longshot/issues/new?template=.forgejo/ISSUE_TEMPLATE/1-game-problem.yml";
// (the link's longest: a player who is not signed in is sent to the sign-in page, and the address waits for them in a cookie,
// about 4 KB at most; GitHub's sign-in page, where the form lived first, failed from links of 3500 characters of escaped text
// on. 2000 passes both, and every browser and chat program takes it)
constexpr size_t kLinkMax = 2000;

bool is_sep(char c) { return c == '/' || c == '\\'; }
bool same_char(char a, char b, bool windows) {
    if (is_sep(a) && is_sep(b)) return windows || a == b;
    return windows ? std::tolower((unsigned char)a) == std::tolower((unsigned char)b) : a == b;
}
bool matches_at(const std::string& s, size_t at, const std::string& what, bool windows) {
    if (what.empty() || at + what.size() > s.size()) return false;
    for (size_t i = 0; i < what.size(); i++)
        if (!same_char(s[at + i], what[i], windows)) return false;
    return true;
}
std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && s[i] == ' ') i++;
    return s.substr(i);
}
std::string megabytes(uint64_t n) {
    char b[32];
    if (n < (1u << 20)) snprintf(b, sizeof b, "%llu KB", (unsigned long long)((n + 1023) >> 10));
    else snprintf(b, sizeof b, "%.1f MB", n / 1048576.0);
    return b;
}
bool local_time(std::time_t t, std::tm* out) {
#ifdef _WIN32
    return localtime_s(out, &t) == 0;
#else
    return localtime_r(&t, out) != nullptr;
#endif
}
std::string when(std::time_t t, const char* format) {
    std::tm tm{};
    char b[64] = "";
    if (t && local_time(t, &tm)) strftime(b, sizeof b, format, &tm);
    return b;
}
bool exists(const std::string& path, std::time_t* written = nullptr) {
#ifdef _WIN32
    struct _stat64 st;
    if (_stat64(path.c_str(), &st)) return false;
#else
    struct stat st;
    if (stat(path.c_str(), &st)) return false;
#endif
    if (written) *written = st.st_mtime;
    return true;
}
/// Makes a folder, or finds it made; why: the system's reason when it cannot be made
bool make_dir(const std::string& path, std::string* why) {
#ifdef _WIN32
    if (CreateDirectoryA(path.c_str(), nullptr)) return true;
    const DWORD e = GetLastError();   // (CreateDirectoryA sets this, not errno)
    if (e == ERROR_ALREADY_EXISTS) return true;
    char text[256] = "";
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, text, sizeof text, nullptr);
    *why = "Windows error " + std::to_string(e) + (text[0] ? ": " + trimmed(text) : std::string());
    return false;
#else
    if (mkdir(path.c_str(), 0755) == 0 || errno == EEXIST) return true;
    *why = strerror(errno);
    return false;
#endif
}
uint64_t file_size(FILE* f) {
#ifdef _WIN32
    _fseeki64(f, 0, SEEK_END);
    const int64_t n = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
#else
    fseeko(f, 0, SEEK_END);
    const int64_t n = ftello(f);
    fseeko(f, 0, SEEK_SET);
#endif
    return n > 0 ? (uint64_t)n : 0;
}
/// Whether two paths name one file (the log this run writes, and longshot_log.txt in the game folder)
bool same_file(const std::string& a, const std::string& b, bool windows) {
    if (a.empty() || b.empty()) return false;
#ifndef _WIN32
    struct stat sa, sb;
    if (!windows && !stat(a.c_str(), &sa) && !stat(b.c_str(), &sb)) return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
#endif
    return a.size() == b.size() && matches_at(a, 0, b, windows);
}

// ---- the picture (Inputs::ask_picture: the renderer answers with picture_written once the PNG is written)
std::mutex pic_mu;
std::condition_variable pic_cv;
uint64_t pic_next = 0, pic_done = 0, pic_late = 0;   // (pic_late: the ticket of a picture the report stopped waiting for)
bool pic_ok = false;
std::string pic_late_path;

uint64_t picture_ticket() {
    std::lock_guard lk(pic_mu);
    return ++pic_next;
}
/// Whether the picture was written; one that has not come when the time is up is given up (picture_written removes it then)
bool wait_picture(uint64_t ticket, const std::string& path, int ms) {
    std::unique_lock lk(pic_mu);
    if (pic_cv.wait_for(lk, std::chrono::milliseconds(ms), [&] { return pic_done == ticket; })) return pic_ok;
    pic_late = ticket, pic_late_path = path;
    return false;
}

// ---- the report's state, for the menu
std::atomic<int> report_state{kIdle};
std::mutex report_mu;
std::string report_shown, report_why;

/// A log as it was copied: what the report says of it
struct LogFacts {
    bool copied = false, cut = false;
    uint64_t size = 0;
    std::time_t written = 0;
    std::string version, map, trouble;   // (its first line's version, the last map it names, its first sign of trouble)
    unsigned coop = 0;   // (its lines about the co-op room, left out of the copy: compat/longshot_coop_lines.h)
};
void take_facts(const std::string& line, LogFacts& f) {
    size_t at;
    if (f.version.empty() && (at = line.find("] longshot ")) != std::string::npos) f.version = trimmed(line.substr(at + 11));
    if ((at = line.find("] map: ")) != std::string::npos) f.map = trimmed(line.substr(at + 7));   // (host/hos_main.c, on Link's update)
    if (f.trouble.empty() && (line.find("FATAL:") != std::string::npos || line.find("CRASH:") != std::string::npos ||
                              line.find("device lost") != std::string::npos))
        f.trouble = trimmed(line).substr(0, 300);
}
/// Copies a log, its paths redacted, as much of it as there was when the copy began (the game goes on writing this run's).
/// Read by length, not as C strings: a log a power cut or a kill ended can hold NUL bytes, and they are copied as they are
LogFacts copy_log(const std::string& from, const std::string& to, const Inputs& in, Masks& masks) {
    LogFacts f;
    FILE* src = fopen(from.c_str(), "rb");
    if (!src) return f;
    exists(from, &f.written);
    f.size = file_size(src);
    FILE* dst = fopen(to.c_str(), "wb");
    if (!dst) {
        fclose(src);
        return f;
    }
    f.cut = f.size > kLogCap;
    const uint64_t gap_from = f.cut ? kLogHead : f.size, gap_to = f.cut ? f.size - (kLogCap - kLogHead) : f.size;
    std::string line;
    std::vector<char> buf(1 << 16);
    uint64_t read = 0, start = 0;   // (bytes read; where the line being gathered starts in the log)
    bool said_gap = false;
    char last_byte = '\n';   // (what the copy's last byte is: the note below starts a line of its own)
    const auto put = [&] {   // (a whole line, its '\n' kept, or the last part of the log)
        const bool kept = start < gap_from || start >= gap_to;
        if (longshot_coop_line(line.data(), line.size())) {   // (names, keys, a room and addresses: not copied, not masked, not read for a fact)
            if (kept) f.coop++;   // (a line the cut's gap leaves out anyway is not counted)
        } else {
            const std::string clean = masks.apply(redact(line, in.home, in.user, in.windows));
            take_facts(clean, f);
            if (kept) {
                fwrite(clean.data(), 1, clean.size(), dst);
                if (!clean.empty()) last_byte = clean.back();
            } else if (!said_gap) {
                said_gap = true;
                fprintf(dst, "[bug report: %s of this log's middle left out here: the copy keeps its first and its last part]\n",
                        megabytes(gap_to - gap_from).c_str());
            }
        }
        start += line.size();
        line.clear();
    };
    while (read < f.size) {
        const size_t n = fread(buf.data(), 1, (size_t)std::min<uint64_t>(buf.size(), f.size - read), src);
        if (!n) break;
        read += n;
        for (size_t i = 0; i < n;) {
            const char* nl = (const char*)memchr(buf.data() + i, '\n', n - i);
            const size_t end = nl ? (size_t)(nl - buf.data()) + 1 : n;
            line.append(buf.data() + i, end - i);
            i = end;
            if (nl || line.size() >= (1u << 20)) put();   // (a line, or a MB of one that has no end)
        }
    }
    if (!line.empty()) put();
    if (f.coop) {   // (the copy's last line: one note for all of them)
        char note[160];
        longshot_coop_note(note, sizeof note, f.coop);
        fprintf(dst, "%s%s\n", last_byte == '\n' ? "" : "\n", note);
    }
    fclose(src);
    f.copied = fclose(dst) == 0;
    return f;
}

/// Whether a switch's value goes into the report. CONTRIBUTING.md lists longshot_env.txt among the files never to share, so
/// only a value that cannot hold anything private is written: a number of at most 12 characters (60, -1, 1.5), a size
/// (1920x1080), or on/off, true/false, yes/no; and never for a name that may hold a secret, a place or a person (TOKEN, KEY,
/// ROOM, SECRET, PASS, SERVER, INVITE, USER, COOP_NAME or COOP_STUN in it: a nickname or a STUN server can be digits only). Every other value is left out, paths and addresses with them
bool value_shown(const std::string& name, const std::string& value) {
    std::string upper = name, lower = value;
    for (char& ch : upper) ch = (char)std::toupper((unsigned char)ch);
    for (char& ch : lower) ch = (char)std::tolower((unsigned char)ch);
    for (const char* word : {"TOKEN", "KEY", "ROOM", "SECRET", "PASS", "SERVER", "INVITE", "USER", "COOP_NAME", "COOP_STUN"})
        if (upper.find(word) != std::string::npos) return false;
    for (const char* word : {"", "on", "off", "true", "false", "yes", "no"})
        if (lower == word) return true;
    if (value.size() > 12) return false;
    const auto digits = [&](size_t& at) {
        const size_t from = at;
        while (at < value.size() && std::isdigit((unsigned char)value[at])) at++;
        return at > from;
    };
    const bool minus = value[0] == '-';
    size_t at = minus ? 1 : 0;
    if (!digits(at)) return false;
    if (at == value.size()) return true;   // (a whole number)
    const char mid = value[at++];
    return (mid == '.' || (mid == 'x' && !minus)) && digits(at) && at == value.size();   // (1.5, 1920x1080)
}
/// The switches set: the game's own (host/hos_main.c env_line_allowed's names) and what loads other code into it (the form
/// asks about software hooked in), a NAME=VALUE line each, the value as value_shown allows; names: the names alone
std::string switches(const std::vector<std::string>& env, std::string* names) {
    static const char* const prefixes[] = {"RX_", "HOS_", "LONGSHOT_", "EDEN_", "NVN_", "SDL_"};
    static const char* const hooks[] = {"VK_INSTANCE_LAYERS", "VK_LOADER_LAYERS_ENABLE", "VK_DRIVER_FILES", "VK_ICD_FILENAMES",
                                        "ENABLE_VKBASALT", "MANGOHUD", "LD_PRELOAD"};
    std::vector<std::pair<std::string, std::string>> out;
    for (const std::string& kv : env) {
        const size_t eq = kv.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        const std::string name = kv.substr(0, eq), value = kv.substr(eq + 1);
        bool take = false;
        for (const char* p : prefixes) take |= name.compare(0, strlen(p), p) == 0;
        for (const char* h : hooks) take |= name == h;
        if (take) out.emplace_back(name, value_shown(name, value) ? value : "(value left out)");
    }
    std::sort(out.begin(), out.end());
    std::string text;
    names->clear();
    for (const auto& [name, value] : out) {
        text += name + "=" + value + "\n";
        *names += (names->empty() ? "" : ", ") + name;
    }
    return text;
}

std::string url_part(const std::string& s) {
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += (char)c;
        else out += '%', out += hex[c >> 4], out += hex[c & 15];
    }
    return out;
}

}  // namespace

std::string redact(const std::string& line, const std::string& home, const std::string& user, bool windows) {
    // (one implementation with the host's log and crash window: compat/longshot_redact.h)
    std::string out(line.size() * 7 + 1, '\0');
    out.resize(longshot_redact_line(out.data(), out.size(), line.data(), line.size(), home.c_str(), user.c_str(), windows));
    return out;
}

// ---- Masks: addresses by kind, hardware addresses, names, secrets
//
// Adapted from daurosk/oot-remake-multiplayer tools/release/kit/scripts/log-mask.ps1 and tools/release/tests/log_mask_test.ps1 at
// 866b2b86, used with the author's permission. Neither file has a notice of its own: they come from his project, which is licensed under
// the GPL version 3 (its LICENSE file) and whose other files are marked GPL-3.0-or-later. Taken: the kinds of address (their tags, the ranges
// each kind has there, which addresses stay), the same address the same tag in every file of one report, a port staying where it is,
// MAC addresses, the user's and the PC's name as whole words and a set password, secret or token removed. Translated from PowerShell
// regular expressions to scanners over a line (a log is up to 10 MB and the report is written on a thread of its own: no
// std::regex), with these changes: an invite code (host/coop_invite.h) and a room's secret are removed by their shape whatever
// follows; the credential of an Authorization header is removed after "Bearer " and "Basic "; a name that only has "token", "secret" or "password" inside it (an item's, a
// limit's: Item_Token_Gold, max_tokens) keeps a plain count, as the log's inventory probe writes them; the names a line may not be mangled
// by are listed; IPv6 is read by a parser and not by a pattern.
namespace {

bool is_word(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }
bool is_digit(unsigned char c) { return c >= '0' && c <= '9'; }
bool is_hex(unsigned char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
unsigned char lower(unsigned char c) { return c >= 'A' && c <= 'Z' ? (unsigned char)(c + 32) : c; }
unsigned char upper(unsigned char c) { return c >= 'a' && c <= 'z' ? (unsigned char)(c - 32) : c; }

// the room secret's alphabet (host/coop_proto.c): tests/test_bug_report_masks.py checks that it is the same
bool is_symbol(unsigned char c) {
    static const char alphabet[] = "23456789BCDFGHJKMNPRSTVWXYZ";
    c = upper(c);
    return c && std::strchr(alphabet, c) != nullptr;
}

// An IPv4 address at s[i]: four numbers of one to three digits, none above 255. Not part of a longer dotted number or a version:
// nothing before it that is a digit, '.', 'v' or 'V' (v1.2.3.4); no digit and no '.' and digit after it (1.2.3.4.5, 1.2.3.456).
// The length, 0 when there is none; o: the four numbers.
size_t ipv4_at(const std::string& s, size_t i, int o[4]) {
    if (i > 0 && (is_digit(s[i - 1]) || s[i - 1] == '.' || s[i - 1] == 'v' || s[i - 1] == 'V')) return 0;
    size_t p = i;
    for (int k = 0; k < 4; k++) {
        const size_t from = p;
        int v = 0;
        while (p < s.size() && is_digit(s[p]) && p - from < 3) v = v * 10 + (s[p] - '0'), p++;
        if (p == from || v > 255 || (p < s.size() && is_digit(s[p]))) return 0;
        o[k] = v;
        if (k < 3) {
            if (p >= s.size() || s[p] != '.') return 0;
            p++;
        }
    }
    if (p + 1 < s.size() && s[p] == '.' && is_digit(s[p + 1])) return 0;
    return p - i;
}
// The kind of an IPv4 address, nullptr for the ones that stay (0.0.0.0 and 255.255.255.255)
const char* kind4(const int o[4]) {
    if ((!o[0] && !o[1] && !o[2] && !o[3]) || (o[0] == 255 && o[1] == 255 && o[2] == 255 && o[3] == 255)) return nullptr;
    if (o[0] == 127) return "loopback";
    if (o[0] == 10 || (o[0] == 172 && o[1] >= 16 && o[1] <= 31) || (o[0] == 192 && o[1] == 168) || (o[0] == 169 && o[1] == 254)) return "lan";
    if (o[0] == 100 && o[1] >= 64 && o[1] <= 127) return "tailscale";   // (100.64.0.0/10, the shared address space Tailscale uses)
    if (o[0] == 25) return "hamachi";
    if (o[0] == 26) return "radmin";
    return "public";
}
std::string key4(const int o[4]) { return std::to_string(o[0]) + "." + std::to_string(o[1]) + "." + std::to_string(o[2]) + "." + std::to_string(o[3]); }

// An IPv6 address as text (without a zone) into its 16 bytes: groups of one to four hex digits, one "::" at most (for one group of
// zeros or more), eight groups in all, the last two of which may be an IPv4 address
bool ipv6_parse(const std::string& t, unsigned char out[16]) {
    std::vector<unsigned> head, tail;
    std::vector<unsigned>* cur = &head;
    bool gap = false;
    size_t i = 0;
    const size_t n = t.size();
    if (n < 2) return false;
    if (t[0] == ':') {
        if (t[1] != ':') return false;
        gap = true, i = 2, cur = &tail;
    }
    while (i < n) {
        size_t j = i;
        while (j < n && t[j] != ':') j++;
        const std::string tok = t.substr(i, j - i);
        if (tok.empty()) return false;
        if (tok.find('.') != std::string::npos) {   // the IPv4 tail: the last two groups
            int o[4];
            if (j != n || tok.size() > 15 || ipv4_at(tok, 0, o) != tok.size()) return false;
            cur->push_back((unsigned)(o[0] << 8 | o[1]));
            cur->push_back((unsigned)(o[2] << 8 | o[3]));
            break;
        }
        if (tok.size() > 4) return false;
        unsigned v = 0;
        for (const char c : tok) {
            if (!is_hex((unsigned char)c)) return false;
            v = v * 16 + (unsigned)(is_digit((unsigned char)c) ? c - '0' : lower((unsigned char)c) - 'a' + 10);
        }
        cur->push_back(v);
        if (head.size() + tail.size() > 8) return false;
        i = j;
        if (i == n) break;
        if (i + 1 < n && t[i + 1] == ':') {
            if (gap) return false;
            gap = true, cur = &tail, i += 2;
        } else if (++i == n) {
            return false;   // a ':' at the end
        }
    }
    const size_t total = head.size() + tail.size();
    if (gap ? total > 7 : total != 8) return false;
    std::vector<unsigned> groups = head;
    groups.resize(8 - tail.size(), 0);
    groups.insert(groups.end(), tail.begin(), tail.end());
    for (size_t g = 0; g < 8; g++) out[g * 2] = (unsigned char)(groups[g] >> 8), out[g * 2 + 1] = (unsigned char)groups[g];
    return true;
}

// An IPv6 address at s[i], with its zone when it has one: a run of hex digits, ':' and '.' (a '.' or ':' of the sentence at its end left
// out) that parses as one, not part of a longer word. The length, 0 when there is none; b: its bytes.
size_t ipv6_at(const std::string& s, size_t i, unsigned char b[16]) {
    if (!(is_hex(s[i]) || s[i] == ':') || (i > 0 && (is_word(s[i - 1]) || s[i - 1] == ':' || s[i - 1] == '.'))) return 0;
    size_t j = i;
    while (j < s.size() && (is_hex(s[j]) || s[j] == ':' || s[j] == '.')) j++;
    std::string text = s.substr(i, j - i);
    while (!text.empty() && text.back() == '.') text.pop_back();
    if (std::count(text.begin(), text.end(), ':') < 2) return 0;
    if (!ipv6_parse(text, b)) {
        while (!text.empty() && text.back() == ':') text.pop_back();   // (an address and the ':' of a sentence)
        if (std::count(text.begin(), text.end(), ':') < 2 || !ipv6_parse(text, b)) return 0;
    }
    size_t k = i + text.size();
    if (k < s.size() && s[k] == '%') {   // (a zone: fe80::1%eth0)
        k++;
        while (k < s.size() && (is_word(s[k]) || s[k] == '.' || s[k] == '-')) k++;
    }
    return k < s.size() && is_word(s[k]) ? 0 : k - i;
}
bool all_zero(const unsigned char* b, size_t n) { return std::all_of(b, b + n, [](unsigned char v) { return v == 0; }); }

// ---- the places in a line

// A hardware address at s[i]: six pairs of hex digits with ':' or '-' between (the same one throughout), or aabb.ccdd.eeff; not part of
// a longer run of such characters. The length, 0 when there is none.
size_t mac_at(const std::string& s, size_t i) {
    const size_t n = s.size();
    if (i + 4 <= n && is_hex(s[i]) && is_hex(s[i + 1]) && i + 2 < n && (s[i + 2] == ':' || s[i + 2] == '-')) {
        if (i > 0 && (is_hex(s[i - 1]) || s[i - 1] == ':' || s[i - 1] == '-')) return 0;
        const char sep = s[i + 2];
        if (i + 17 > n) return 0;
        for (size_t k = 0; k < 6; k++) {
            const size_t at = i + k * 3;
            if (!is_hex(s[at]) || !is_hex(s[at + 1]) || (k < 5 && s[at + 2] != sep)) return 0;
        }
        if (i + 17 < n && (is_hex(s[i + 17]) || s[i + 17] == ':' || s[i + 17] == '-')) return 0;
        return 17;
    }
    if (i + 14 <= n && is_hex(s[i]) && (i == 0 || (!is_word(s[i - 1]) && s[i - 1] != '.'))) {
        for (size_t k = 0; k < 14; k++) {
            if (k == 4 || k == 9 ? s[i + k] != '.' : !is_hex(s[i + k])) return 0;
        }
        if (i + 14 < n && (is_word(s[i + 14]) || s[i + 14] == '.')) return 0;
        return 14;
    }
    return 0;
}

// An invite code or a room secret at s[i]: 18 or more symbols (in any case, with '-' between any of them) before a '@' and a relay after
// it (host, host:port, [v6]:port): from the first symbol to the end of the relay; the '@' is at at. Returns the end, 0 when there is none.
size_t invite_end(const std::string& s, size_t at, size_t* start) {
    size_t q = at;
    int symbols = 0;
    size_t first = at;
    while (q > 0 && (is_symbol(s[q - 1]) || s[q - 1] == '-')) {
        q--;
        if (s[q] != '-') symbols++, first = q;
    }
    if (symbols < 18) return 0;
    size_t p = at + 1;
    if (p < s.size() && s[p] == '[') {
        while (p < s.size() && s[p] != ']' && p - at < 60) p++;
        if (p < s.size() && s[p] == ']') p++;
    } else {
        while (p < s.size() && (std::isalnum((unsigned char)s[p]) || s[p] == '.' || s[p] == '-')) p++;
    }
    if (p < s.size() && s[p] == ':' && p + 1 < s.size() && is_digit(s[p + 1])) {
        p++;
        while (p < s.size() && is_digit(s[p])) p++;
    }
    *start = first;
    return p;
}

bool contains_word(const std::string& lowered, const char* word, size_t at) { return lowered.compare(at, std::strlen(word), word) == 0; }

// The end of a line's text (before its \r and \n)
size_t text_end(const std::string& s) {
    size_t e = s.size();
    while (e > 0 && (s[e - 1] == '\n' || s[e - 1] == '\r')) e--;
    return e;
}

// A count is not a secret: "Item_Token_Gold=0" is how many gold skulltula tokens the game has, which the cheats inventory probe logs
// for every item (host/hos_main.c: -1 for one it does not find). Only a plain whole number is a count: an optional minus sign and one to
// three digits, blanks around it apart. Nobody's password or token has that shape, and only a name that does not end in password, secret
// or token (name_ends_in_secret_word) may keep a count for its value.
bool is_count(const std::string& s, size_t from, size_t to) {
    while (from < to && (s[from] == ' ' || s[from] == '\t')) from++;
    while (to > from && (s[to - 1] == ' ' || s[to - 1] == '\t')) to--;
    if (from < to && s[from] == '-') from++;
    if (to - from < 1 || to - from > 3) return false;
    for (; from < to; from++)
        if (!is_digit(s[from])) return false;
    return true;
}

// Whether the name low[a, b) (lower case) ends in password, secret or token, so that the name says what its value is: token, access_token,
// coop_secret, authToken, server_password, token2, secret_1 (numbers and marks after the word do not matter). A name with letters after
// the word only has it as a qualifier of something else (Item_Token_Gold, max_tokens, tokenizer, secret_key, password_hash): its value is
// removed all the same, except that a count stays (is_count). The value of a name that ends in the word is removed whatever it is.
bool name_ends_in_secret_word(const std::string& low, size_t a, size_t b) {
    while (b > a && !(low[b - 1] >= 'a' && low[b - 1] <= 'z')) b--;
    for (const char* word : {"password", "secret", "token"}) {
        const size_t n = std::strlen(word);
        if (b - a >= n && low.compare(b - n, n, word) == 0) return true;
    }
    return false;
}

// The credential of an Authorization header, a curl line or a dumped request: "Bearer <token>" (RFC 6750) and "Basic <base64 of user:password>"
// (RFC 7617). The whole word Bearer or Basic (any case), a blank, then eight or more characters of the alphabet both use (letters, digits
// and - . _ ~ + / =) that are not a plain word: a digit or a mark in them, twenty letters or more, or letters in mixed case. A word in lower
// case, Capitalized or UPPER CASE is plain: "the bearer of bad tidings" and "a Basic Authentication page" stay. The scheme word stays, the
// credential becomes (removed).
std::string remove_scheme_credentials(const std::string& s) {
    std::string low = s;
    for (char& c : low) c = (char)lower((unsigned char)c);
    size_t bearer = low.find("bearer"), basic = low.find("basic");
    if (bearer == std::string::npos && basic == std::string::npos) return s;
    const size_t end = text_end(s);
    std::string out;
    size_t copied = 0, from = 0;
    for (;;) {
        if (bearer != std::string::npos && bearer < from) bearer = low.find("bearer", from);
        if (basic != std::string::npos && basic < from) basic = low.find("basic", from);
        const bool is_bearer = basic == std::string::npos || (bearer != std::string::npos && bearer < basic);
        const size_t i = is_bearer ? bearer : basic;
        if (i == std::string::npos || i >= end) break;
        const size_t after = i + (is_bearer ? 6 : 5);
        size_t v = after;
        while (v < end && (s[v] == ' ' || s[v] == '\t')) v++;
        if ((i > 0 && is_word(s[i - 1])) || v == after) {   // (a whole word with a blank after it)
            from = after;
            continue;
        }
        size_t e = v;
        bool letters = true, lower_case = false, upper_inside = false;
        for (; e < end; e++) {
            const unsigned char c = s[e];
            if (!c || !(std::isalnum(c) || std::strchr("-._~+/=", c))) break;
            letters = letters && std::isalpha(c);
            lower_case = lower_case || std::islower(c);
            upper_inside = upper_inside || (e > v && std::isupper(c));
        }
        const bool mixed = lower_case && upper_inside;   // (dXNlcjpwYXNz: letters only, but no word)
        if (e - v < 8 || (letters && e - v < 20 && !mixed)) {
            from = after;
            continue;
        }
        out.append(s, copied, v - copied);
        out += "(removed)";
        copied = e;
        from = e;
    }
    out.append(s, copied, std::string::npos);
    return out;
}

// A secret, password or token a line sets: "password = x", "--password x", "PASS_TOKEN=x" ... the value becomes (removed); a name with
// nothing after it stays (a reader sees that none was set). A name set at the start of the line (or after the log's "[thread] ") takes
// the rest of the line, as an options file's does; anywhere else only the word after the '=' (an environment on one line). A name that
// does not end in the word keeps a count for its value (is_count): "inventory probe: Item_Token_Gerudo=0 Item_Token_Gold=0".
std::string remove_named_secrets(const std::string& s) {
    std::string low = s;
    for (char& c : low) c = (char)lower((unsigned char)c);
    if (low.find("password") == std::string::npos && low.find("secret") == std::string::npos && low.find("token") == std::string::npos) return s;
    const auto ident = [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '.' || c == '-'; };
    const auto line_start = [&](size_t a) {   // (only blanks before, or the log's "[thread] ")
        size_t k = 0;
        while (k < a && (s[k] == ' ' || s[k] == '\t')) k++;
        if (k == a) return true;
        if (s[k] != '[') return false;
        const size_t close = s.find("] ", k);
        return close != std::string::npos && close + 2 <= a && s.find_first_not_of(" \t", close + 1) == a;
    };
    std::string out;
    size_t copied = 0;
    const size_t end = text_end(s);
    for (size_t i = 0; i < end;) {
        const bool hit = contains_word(low, "password", i) || contains_word(low, "secret", i) || contains_word(low, "token", i);
        if (!hit) {
            i++;
            continue;
        }
        size_t a = i, b = i;
        while (a > 0 && ident((unsigned char)s[a - 1])) a--;
        while (b < end && ident((unsigned char)s[b])) b++;
        size_t c = b;
        while (c < end && (s[c] == ' ' || s[c] == '\t')) c++;
        const bool start = line_start(a);
        size_t v = std::string::npos;   // where the value starts
        bool rest_of_line = false;
        if (c < end && s[c] == '=') {
            v = c + 1, rest_of_line = start;
        } else if (c < end && s[c] == ':' && start) {
            v = c + 1, rest_of_line = true;
        } else if (c > b && s[a] == '-' && (a == 0 || !is_word(s[a - 1])) && c < end && s[c] != '-') {   // --password x
            v = c;
        }
        if (v == std::string::npos) {
            i = b > i ? b : i + 1;
            continue;
        }
        while (v < end && (s[v] == ' ' || s[v] == '\t')) v++;
        if (v >= end) {   // nothing set
            i = b;
            continue;
        }
        size_t e = v;
        if (rest_of_line) {
            e = end;
        } else if (s[v] == '"' || s[v] == '\'') {
            e = s.find(s[v], v + 1);
            e = e == std::string::npos || e >= end ? end : e + 1;
        } else {
            while (e < end && s[e] != ' ' && s[e] != '\t') e++;
        }
        if (!name_ends_in_secret_word(low, a, b) && is_count(s, v, e)) {   // (Item_Token_Gold=0: an item's count, no token)
            i = e;
            continue;
        }
        out.append(s, copied, v - copied);
        out += "(removed)";
        copied = e;
        i = e;
    }
    out.append(s, copied, std::string::npos);
    return out;
}

// Everything a line sets or carries that is a credential: an Authorization header's, and the value of a name that says password, secret or token.
std::string remove_set_secrets(const std::string& s) { return remove_named_secrets(remove_scheme_credentials(s)); }

// An invite code or a room's secret, by its shape. The secret alone is three groups of six symbols, XXXXXX-XXXXXX-XXXXXX in the
// words that say how it looks (all X: not a secret).
std::string remove_invites(const std::string& s) {
    if (s.find('-') == std::string::npos && s.find('@') == std::string::npos) return s;
    std::string out;
    size_t copied = 0;
    for (size_t at = s.find('@'); at != std::string::npos; at = s.find('@', at + 1)) {
        size_t start = 0;
        const size_t end = invite_end(s, at, &start);
        if (!end || start < copied) continue;
        out.append(s, copied, start - copied);
        out += "(invite code removed)";
        copied = end;
        at = end - 1 > at ? end - 1 : at;
    }
    out.append(s, copied, std::string::npos);
    const std::string& t = copied ? out : s;
    std::string done;
    size_t from = 0;
    for (size_t i = 0; i + 20 <= t.size();) {   // the secret: S{6}-S{6}-S{6}, a whole word
        bool shape = i == 0 || !is_word(t[i - 1]);
        for (size_t k = 0; shape && k < 20; k++) shape = k == 6 || k == 13 ? t[i + k] == '-' : is_symbol(t[i + k]);
        shape = shape && (i + 20 == t.size() || !is_word(t[i + 20]));
        if (shape) {
            bool x = true;
            for (size_t k = 0; k < 20; k++) x &= k == 6 || k == 13 || upper(t[i + k]) == 'X';
            shape = !x;
        }
        if (!shape) {
            i++;
            continue;
        }
        done.append(t, from, i - from);
        done += "(secret removed)";
        i += 20;
        from = i;
    }
    if (!from) return t;
    done.append(t, from, std::string::npos);
    return done;
}

// Words that are not a person's or a PC's name here: a name that is one would mangle every line it is in
bool common_word(const std::string& name) {
    static const char* const words[] = {
        "admin", "administrator", "user", "users", "owner", "player", "guest", "link", "zelda", "navi", "default", "public", "root", "home", "host",
        "hos", "main", "game", "games", "coop", "server", "client", "relay", "room", "localhost", "longshot", "hookshot", "ocarina", "steam",
        "steamdeck", "deck", "desktop", "laptop", "linux", "windows", "archlinux", "ubuntu", "debian", "fedora", "manjaro", "nixos", "gentoo",
        "bazzite", "cachyos", "endeavouros", "opensuse", "nvidia", "vulkan", "intel", "radeon", "device", "thread", "false", "true", "none", "null"};
    std::string l = name;
    for (char& c : l) c = (char)lower((unsigned char)c);
    for (const char* w : words)
        if (l == w) return true;
    return false;
}
// name as a whole word (case ignored) written as repl
std::string mask_name(const std::string& s, const std::string& name, const char* repl) {
    if (name.empty()) return s;
    std::string out;
    size_t copied = 0;
    for (size_t i = 0; i + name.size() <= s.size();) {
        bool same = (i == 0 || !is_word(s[i - 1])) && (i + name.size() == s.size() || !is_word(s[i + name.size()]));
        for (size_t k = 0; same && k < name.size(); k++) same = lower(s[i + k]) == lower(name[k]);
        if (!same) {
            i++;
            continue;
        }
        out.append(s, copied, i - copied);
        out += repl;
        i += name.size();
        copied = i;
    }
    if (!copied) return s;
    out.append(s, copied, std::string::npos);
    return out;
}

}  // namespace

Masks::Masks(std::string user, std::string pc) : user_(std::move(user)), pc_(std::move(pc)) {
    if (user_.size() < 5 || common_word(user_)) user_.clear();
    if (pc_.size() < 4 || common_word(pc_)) pc_.clear();
}

std::string Masks::tag(const char* kind, const std::string& key) {
    const auto at = tags_.find(key);
    if (at != tags_.end()) return at->second;
    const std::string t = "<" + std::string(kind) + "-" + std::to_string(++counts_[kind]) + ">";
    tags_[key] = t;
    return t;
}

std::string Masks::apply(const std::string& line) {
    std::string s = remove_invites(remove_set_secrets(line));
    // hardware addresses first: their colon form would read as IPv6 groups
    std::string out;
    bool changed = false;
    for (size_t i = 0; i < s.size();) {
        const size_t m = is_hex(s[i]) ? mac_at(s, i) : 0;
        if (m) {
            out += "<mac>";
            i += m;
            changed = true;
        } else {
            out += s[i++];
        }
    }
    if (changed) s = out;
    // addresses
    out.clear();
    changed = false;
    for (size_t i = 0; i < s.size();) {
        unsigned char b[16];
        if (const size_t n6 = ipv6_at(s, i, b)) {
            std::string t;
            if (all_zero(b, 16)) {   // ("::" stays)
            } else if (all_zero(b, 10) && b[10] == 0xff && b[11] == 0xff) {   // (an IPv4 address as IPv6: that address's word)
                const int o[4] = {b[12], b[13], b[14], b[15]};
                if (const char* kind = kind4(o)) t = tag(kind, key4(o));
            } else {
                const char* kind = "public";
                if (all_zero(b, 15) && b[15] == 1) kind = "loopback";
                else if (b[0] == 0xfe && (b[1] & 0xc0) == 0x80) kind = "lan";
                else if (b[0] == 0xfd && b[1] == 0x7a && b[2] == 0x11 && b[3] == 0x5c && b[4] == 0xa1 && b[5] == 0xe0) kind = "tailscale";
                else if ((b[0] & 0xfe) == 0xfc) kind = "lan";
                else if (b[0] == 0x26 && b[1] == 0x20 && b[2] == 0x00 && b[3] == 0x9b && all_zero(b + 4, 8)) kind = "hamachi";
                char hex[33];
                for (int g = 0; g < 16; g++) std::snprintf(hex + g * 2, 3, "%02x", b[g]);
                t = tag(kind, hex);
            }
            if (t.empty()) out.append(s, i, n6);
            else out += t, changed = true;
            i += n6;
            continue;
        }
        int o[4];
        const size_t n4 = is_digit((unsigned char)s[i]) ? ipv4_at(s, i, o) : 0;
        if (const char* kind = n4 ? kind4(o) : nullptr) {
            out += tag(kind, key4(o));
            i += n4;
            changed = true;
        } else if (n4) {   // (0.0.0.0 and 255.255.255.255 stay)
            out.append(s, i, n4);
            i += n4;
        } else {
            out += s[i++];
        }
    }
    if (changed) s = out;
    // the PC's name before the user's when it is the longer: "alice-desktop" is one name, and "alice" in it must not be taken first
    if (pc_.size() > user_.size()) return mask_name(mask_name(s, pc_, "<pc>"), user_, "<user>");
    return mask_name(mask_name(s, user_, "<user>"), pc_, "<pc>");
}

std::string cpu_name() {
    std::string cpu;
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)
    {   // (the processor's own name, the same on every system)
        unsigned r[12] = {};
#ifdef _WIN32
        int v[4];
        __cpuid(v, (int)0x80000000);
        const unsigned top = (unsigned)v[0];
        for (unsigned k = 0; k < 3 && top >= 0x80000004u; k++) {
            __cpuid(v, (int)(0x80000002u + k));
            for (int j = 0; j < 4; j++) r[k * 4 + j] = (unsigned)v[j];
        }
#else
        unsigned a, b, c, d;
        if (__get_cpuid(0x80000000u, &a, &b, &c, &d) && a >= 0x80000004u)
            for (unsigned k = 0; k < 3; k++) __get_cpuid(0x80000002u + k, &r[k * 4], &r[k * 4 + 1], &r[k * 4 + 2], &r[k * 4 + 3]);
#endif
        char name[49] = {};
        memcpy(name, r, 48);
        cpu = trimmed(name);
    }
#endif
    return cpu;
}

std::string cpu_text() {
    std::string cpu = cpu_name();
    if (cpu.empty()) cpu = "an unknown CPU";
    if (const unsigned n = std::thread::hardware_concurrency()) cpu += " (" + std::to_string(n) + " threads)";
    uint64_t ram = 0;
#ifdef _WIN32
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof m;
    if (GlobalMemoryStatusEx(&m)) ram = m.ullTotalPhys;
#else
    {
        const long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGE_SIZE);
        if (pages > 0 && page > 0) ram = (uint64_t)pages * (uint64_t)page;
    }
#endif
    char gb[32] = "";
    if (ram) snprintf(gb, sizeof gb, ", %llu GB", (unsigned long long)((ram + (1ull << 29)) >> 30));
    return cpu + gb;
}

std::string os_text() {
    std::string os;
#ifdef _WIN32
    {   // (RtlGetVersion: GetVersionEx answers as the program's manifest allows)
        typedef LONG(WINAPI * GetVersionFn)(OSVERSIONINFOW*);
        typedef const char*(__cdecl * WineFn)(void);
        const HMODULE nt = GetModuleHandleA("ntdll.dll");
        const GetVersionFn get = nt ? (GetVersionFn)(void*)GetProcAddress(nt, "RtlGetVersion") : nullptr;
        OSVERSIONINFOW v{};
        v.dwOSVersionInfoSize = sizeof v;
        if (get && get(&v) == 0) {
            const bool eleven = v.dwMajorVersion == 10 && v.dwBuildNumber >= 22000;
            os = v.dwMajorVersion == 10 ? (eleven ? "Windows 11" : "Windows 10")
                                        : "Windows " + std::to_string(v.dwMajorVersion) + "." + std::to_string(v.dwMinorVersion);
            os += " (build " + std::to_string(v.dwBuildNumber) + ")";
        } else {
            os = "Windows";
        }
        if (const WineFn wine = nt ? (WineFn)(void*)GetProcAddress(nt, "wine_get_version") : nullptr) os += ", Wine " + std::string(wine());
    }
#else
    for (const char* file : {"/etc/os-release", "/usr/lib/os-release"}) {
        FILE* f = fopen(file, "r");
        if (!f) continue;
        char line[256];
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, "PRETTY_NAME=", 12)) {
                std::string v = trimmed(line + 12);
                if (v.size() >= 2 && (v[0] == '"' || v[0] == '\'')) v = v.substr(1, v.size() - 2);
                os = v;
            }
        fclose(f);
        if (!os.empty()) break;
    }
    if (os.empty()) os = "Linux";
    struct utsname u;
    if (!uname(&u)) os += std::string(" (") + u.sysname + " " + u.release + ")";
    {   // (the desktop and its display protocol: what a window problem depends on; gamescope is a Steam Deck's Game Mode)
        const char* desktop = getenv("XDG_CURRENT_DESKTOP");
        const char* session = getenv("XDG_SESSION_TYPE");
        if (desktop && *desktop) os += std::string(", ") + desktop + (session && *session ? std::string(" (") + session + ")" : "");
    }
    if (getenv("APPIMAGE")) os += ", the AppImage";
#endif
    return os;
}

std::string system_text() { return cpu_text() + ", " + os_text(); }

void fill_here(Inputs& in) {
    in.system = system_text();
    in.now = std::time(nullptr);
    in.env.clear();
#ifdef _WIN32
    in.windows = true;
    if (char* block = GetEnvironmentStringsA()) {   // (NAME=VALUE\0 ... \0\0; the host's _putenv of longshot_env.txt reaches it)
        for (const char* e = block; *e; e += strlen(e) + 1) in.env.push_back(e);
        FreeEnvironmentStringsA(block);
    }
    if (const char* h = getenv("USERPROFILE")) in.home = h;
    if (const char* u = getenv("USERNAME")) in.user = u;
    char pc[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD pc_size = (DWORD)sizeof pc;
    if (GetComputerNameA(pc, &pc_size)) in.pc.assign(pc, pc_size);
    const HANDLE err = (HANDLE)_get_osfhandle(_fileno(stderr));   // (the game freopens stderr as longshot_log.txt)
    char path[MAX_PATH * 3 + 16];
    if (err != INVALID_HANDLE_VALUE && GetFileType(err) == FILE_TYPE_DISK) {
        const DWORD n = GetFinalPathNameByHandleA(err, path, (DWORD)sizeof path, FILE_NAME_NORMALIZED);
        if (n && n < sizeof path) {
            in.current_log = path;
            if (!in.current_log.compare(0, 8, "\\\\?\\UNC\\")) in.current_log = "\\\\" + in.current_log.substr(8);
            else if (!in.current_log.compare(0, 4, "\\\\?\\")) in.current_log = in.current_log.substr(4);
        }
    }
#else
    in.windows = false;
    for (char** e = environ; e && *e; e++) in.env.push_back(*e);
    const passwd* pw = getpwuid(getuid());
    const char* h = getenv("HOME");
    const char* u = getenv("USER");
    in.home = h && *h ? h : pw && pw->pw_dir ? pw->pw_dir : "";
    in.user = u && *u ? u : pw && pw->pw_name ? pw->pw_name : "";
    char pc[256];
    if (!gethostname(pc, sizeof pc - 1)) pc[sizeof pc - 1] = 0, in.pc = pc;
    struct stat st;
    char path[4096];
    if (!fstat(2, &st) && S_ISREG(st.st_mode)) {   // (a terminal or a pipe: the log is not in a file)
        const ssize_t n = readlink("/proc/self/fd/2", path, sizeof path - 1);
        if (n > 0) in.current_log.assign(path, (size_t)n);
    }
#endif
}

std::string write(const Inputs& in) {
    const char sep = in.windows ? '\\' : '/';
    const std::string stamp = when(in.now, "%Y-%m-%d_%H-%M-%S");
    std::string rel, dir, why;
    if (make_dir(in.game_dir + "bug-reports", &why)) {
        for (int k = 1; k < 100 && dir.empty() && why.empty(); k++) {
            const std::string r = std::string("bug-reports") + sep + stamp + (k > 1 ? "-" + std::to_string(k) : "");
            if (!exists(in.game_dir + r) && make_dir(in.game_dir + r, &why)) rel = r, dir = in.game_dir + r + sep;
        }
    }
    if (dir.empty()) {
        std::lock_guard lk(report_mu);
        report_why = "the folder bug-reports could not be made in the game folder (" +
                     (why.empty() ? std::string("99 reports made in this second already") : why) + ")";
        if (in.log) in.log(("menu: bug report not written: " + report_why).c_str());
        return "";
    }
    // (first: the frame on screen when the report was asked for)
    const uint64_t ticket = picture_ticket();
    const std::string picture_path = dir + "picture.png";
    const bool asked = in.ask_picture && in.ask_picture(picture_path.c_str(), ticket);

    // the logs: this run's, and the run before's (its own after a start from the icon, which moves the last one to .1)
    const std::string log_dir = in.game_dir + "logs" + sep;   // (the game folder's logs/: host/game_layout.c)
    const std::string g0 = log_dir + "longshot_log.txt", g1 = log_dir + "longshot_log.1.txt";
    const std::string before = same_file(in.current_log, g0, in.windows) ? g1 : exists(g0) ? g0 : g1;
    LogFacts now, last;
    Masks masks(in.user, in.pc);   // (one for the report: the same address is the same word in both logs)
    if (!in.current_log.empty()) now = copy_log(in.current_log, dir + "longshot_log.txt", in, masks);
    if (!same_file(before, in.current_log, in.windows)) last = copy_log(before, dir + "longshot_log.1.txt", in, masks);
    const bool picture = asked && wait_picture(ticket, picture_path, in.picture_wait_ms);

    // (the first line answers the form's one-line field, as the link fills it in; the second says where it comes from)
    std::string where;
    if (!now.map.empty()) where = now.map + "\n(The map this run's log names last: add what you were doing there.";
    else if (in.current_log.empty()) where = "Not known\n(This run's log is not in a file: the game was started from a terminal, or by a program that reads its output.";
    else where = "Not known\n(This run's log names no map yet: no save loaded since the start.";
    where += last.copied && !last.map.empty() ? " The run before was last in " + last.map + ".)" : std::string(")");
    const std::string options = in.options.empty() ? (in.pc_options.empty() ? "Every Insert menu option is at its default.\n" :
        "Every Insert menu option with a fixed default is at its default.\n") : in.options;
    // (the rows whose defaults depend on this PC: in the same answer, the form's "Changes from the defaults", under a line of
    // their own, so they reach the issue whichever way it is filed; the form has no field of their own)
    const std::string pc = in.pc_options.empty() ? std::string()
                                                 : "Depends on this PC (the values now, not counted as changes):\n" + in.pc_options;
    std::string settings = options + pc;
    std::string names;
    const std::string sw = switches(in.env, &names);
    settings += sw.empty() ? "Switches set: none.\n"
                           : "Switches set (the environment, longshot_env.txt; a value only when it is a number or on/off, and never for "
                             "a name with TOKEN, KEY, ROOM, SECRET, PASS, SERVER, INVITE or USER in it):\n" + sw;
    std::string logs;
    if (now.copied) {
        logs += "longshot_log.txt: this run's log as it was when the report was made, " + megabytes(now.size) + ".\n";
        if (now.cut) logs += "  Only its first and its last part are in the copy: it is longer than " + megabytes(kLogCap) + ".\n";
    } else {
        logs += in.current_log.empty() ? "This run's log is not here: it is not in a file (the game was started from a terminal, or by a "
                                         "program that reads its output).\n"
                                       : "This run's log could not be read.\n";
    }
    if (last.copied) {
        logs += "longshot_log.1.txt: the run before's log";
        if (!last.version.empty() || last.written)
            logs += " (" + (last.version.empty() ? std::string() : "longshot " + last.version) +
                    (!last.version.empty() && last.written ? ", " : "") +
                    (last.written ? "last written " + when(last.written, "%Y-%m-%d %H:%M") : std::string()) + ")";
        logs += ", " + megabytes(last.size) + ".\n";
        if (last.cut) logs += "  Only its first and its last part are in the copy: it is longer than " + megabytes(kLogCap) + ".\n";
    } else {
        logs += "No log of an earlier run was found in the game folder.\n";
    }
    if (!now.trouble.empty()) logs += "This run's first sign of trouble: " + now.trouble + "\n";
    if (!last.trouble.empty()) logs += "The run before's first sign of trouble: " + last.trouble + "\n";
    logs += in.windows ? "In both, the home folder is written %USERPROFILE%, the user's name <user> and this PC's name <pc>.\n"
                       : "In both, the home folder is written ~, the user's name <user> and this PC's name <pc>.\n";
    logs += "Every IP address in them is written by its kind and its number in this report (<lan-1>, <tailscale-1>, <hamachi-1>, <radmin-1>, "
            "<loopback-1>, <public-1>: the same address is the same word in both logs, a port stays), hardware addresses <mac>, and a "
            "password, secret, token or invite code \"(removed)\".\n";
    if (now.coop || last.coop)
        logs += "Lines about the co-op room are left out of the copies, as they name players, rooms, keys and addresses: " +
                std::to_string(now.coop) + " in this run's log, " + std::to_string(last.coop) +
                " in the run before's. Each copy ends with one line that says how many. A co-op problem needs your own longshot_log.txt "
                "(the game folder's logs folder), which holds those lines: read it before you post it.\n";
    std::string files = "report.txt (this file)";
    for (const auto& [here, name] : {std::pair{now.copied, "longshot_log.txt"}, std::pair{last.copied, "longshot_log.1.txt"},
                                     std::pair{picture, "picture.png"}})
        if (here) files += std::string(", ") + name;
    const std::string gpu = in.gpu.empty() ? "Not known: the game has no Vulkan device." : in.gpu;
    // (the link fills in the form's one-line answers and, while the whole link stays within kLinkMax, the options changed, the
    // rows that depend on this PC and the switches' names: never a switch's value, which only report.txt has. When they do not
    // fit, the options, those rows and how many switches there are; then the options and how many of each; else only the counts)
    // (Forgejo fills a form's field from the query's field:<its id>: routers/web/repo/issue.go, setTemplateIfExists)
    std::string link = std::string(kForm) + "&field:version=" + url_part(in.version) +
                       (now.map.empty() ? "" : "&field:where=" + url_part(now.map)) + "&field:gpu=" + url_part(gpu) +
                       "&field:system=" + url_part(in.system);
    const auto count = [](const std::string& s) { return std::to_string(std::count(s.begin(), s.end(), '\n')); };
    const std::string named = sw.empty() ? "Switches set: none.\n" : "Switches set (their values are in the attached report.txt): " + names + ".\n";
    const std::string listed = sw.empty() ? "" : "Switches set: " + count(sw) + ", listed in the attached report.txt.\n";
    // (the rows that depend on this PC after the changes, and the first to go short: then only how many)
    const std::string pc_count = in.pc_options.empty() ? std::string()
                                                       : "Depends on this PC: " + count(in.pc_options) + ", listed in the attached report.txt.\n";
    bool link_short = false;
    for (const std::string& s : {options + pc + named, options + pc + listed, options + pc_count + listed,
                                 count(in.options) + (in.pc_options.empty() ? " Insert menu options changed and " :
                                     " Insert menu options with fixed defaults changed, " + count(in.pc_options) +
                                     " whose defaults depend on this PC and ") + count(sw) +
                                     " switches set, listed in the attached report.txt.\n"}) {
        const std::string part = "&field:settings=" + url_part(s);
        if (link.size() + part.size() <= kLinkMax) {
            link += part;
            break;
        }
        link_short = true;
    }

    std::string text;
    text += "Longshot bug report, made by the Insert menu's Bug report on " + when(in.now, "%Y-%m-%d at %H:%M") + ".\n\n";
    text += std::string("To send it: open ") + kIssues + " and choose Game problem (or the link at the end of this file, which "
            "fills in the answers below), copy the answers below into the fields of the same names, say what happened, and drag "
            "the files of this folder, this one too, into the issue.\n\n";
    text += "### Longshot version\n\n" + in.version + "\n\n";
    text += "### Where in the game\n\n" + where + "\n\n";
    text += "### Graphics card and driver version\n\n" + gpu + "\n\n";
    text += "### CPU, RAM and operating system\n\n" + in.system + "\n\n";
    text += "### Changes from the defaults\n\n" + settings + "\n";
    text += "### longshot_log.txt\n\n" + logs + "\n";
    text += std::string("### Screenshots or video\n\n") +
            (picture ? "picture.png: the game's picture when the report was made, without the menu.\n\n"
                     : "No picture: the game showed no new frame while the report was made, or its picture could not be written.\n\n");
    text += "### What this folder holds\n\n" + files + ". Nothing else from this PC: no saves, no game files, not the options file "
            "itself.\n\nThe link with the answers filled in" +
            (link_short ? std::string(in.pc_options.empty() ? " (the changes from the defaults in short: the switches' names did not fit in a link)"
                                                              : " (the changes from the defaults in short: not all of them fit in a link)") : "") +
            ":\n" + link + "\n";
    FILE* f = fopen((dir + "report.txt").c_str(), "wb");
    const bool written = f && fwrite(text.data(), 1, text.size(), f) == text.size();
    if (f) fclose(f);
    if (!written) {
        std::lock_guard lk(report_mu);
        report_why = "report.txt could not be written in " + rel;
        if (in.log) in.log(("menu: bug report not written: " + report_why).c_str());
        return "";
    }
    if (in.log) {
        std::string line = "menu: bug report written to " + rel + ": report.txt";
        if (now.copied) line += ", longshot_log.txt (" + megabytes(now.size) + ")";
        if (last.copied) line += ", longshot_log.1.txt (" + megabytes(last.size) + ")";
        line += picture ? ", picture.png" : ", no picture";
        in.log(line.c_str());
    }
    return rel;
}

bool start(Inputs in) {
    int was = report_state.load();
    if (was == kSaving || !report_state.compare_exchange_strong(was, kSaving)) return false;
    std::thread([in = std::move(in)] {
        const std::string rel = write(in);
        {
            std::lock_guard lk(report_mu);
            report_shown = rel.empty() ? report_why : rel;
        }
        report_state.store(rel.empty() ? kFailed : kSaved);
    }).detach();
    return true;
}

State state() { return (State)report_state.load(); }

std::string shown() {
    std::lock_guard lk(report_mu);
    return report_shown;
}

void picture_written(uint64_t ticket, bool ok) {
    std::string late;
    {
        std::lock_guard lk(pic_mu);
        if (ticket == pic_late) late = std::move(pic_late_path), pic_late = 0;   // (the report went without it, and says so)
        else pic_done = ticket, pic_ok = ok;
    }
    if (!late.empty()) std::remove(late.c_str());
    pic_cv.notify_all();
}

}  // namespace mkwvk::bug_report
