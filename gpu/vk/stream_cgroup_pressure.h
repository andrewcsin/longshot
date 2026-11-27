// Optional process-ancestry cgroup-v2 input. No allocator, Vulkan, writes or worker thread.
#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

namespace stream_cgroup_pressure {
constexpr uint64_t MiB = 1ull << 20, second = 1000000000ull;
inline uint64_t sub(uint64_t a, uint64_t b) {
    return a > b ? a - b : 0;
}
inline uint64_t add(uint64_t a, uint64_t b) {
    return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}
inline uint64_t clock_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
inline bool white(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}
inline std::string_view trim(std::string_view s) {
    while (!s.empty() && white(s.front()))
        s.remove_prefix(1);
    while (!s.empty() && white(s.back()))
        s.remove_suffix(1);
    return s;
}
inline bool number(std::string_view s, uint64_t &value) {
    s = trim(s);
    if (s.empty())
        return false;
    uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9' || v > (UINT64_MAX - uint64_t(c - '0')) / 10)
            return false;
        v = v * 10 + uint64_t(c - '0');
    }
    value = v;
    return true;
}
struct Limit {
    uint64_t bytes = 0;
    bool known = false, finite = false;
};
inline Limit limit(std::string_view s) {
    s = trim(s);
    if (s == "max")
        return {0, true, false};
    uint64_t n = 0;
    return number(s, n) ? Limit{n, true, true} : Limit{};
}
inline bool field(std::string_view text, std::string_view key, uint64_t &out) {
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = text.substr(0, end);
        if (line.size() > key.size() && line.substr(0, key.size()) == key && white(line[key.size()]))
            return number(line.substr(key.size()), out);
        if (end == text.npos)
            break;
        text.remove_prefix(end + 1);
    }
    return false;
}
inline uint64_t identity(std::string_view text) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : text)
        h = (h ^ c) * 1099511628211ull;
    return h ? h : 1;
}
struct Node {
    uint64_t id = 0, current = 0, file = 0, shmem = 0, dirty = 0, writeback = 0, inactive_file = 0, high_events = 0,
             max_events = 0;
    Limit high{}, max{};
    bool stats_known = false, events_known = false, local_events = false;
};
struct Snapshot {
    std::array<Node, 16> nodes{};
    size_t count = 0;
    uint64_t now = 0, id = 0, read_ns = 0;
    bool located = false, complete = false, swap_prohibited = false;
};
enum class Reason { none, headroom, high_event, max_event };
struct Decision {
    uint64_t now = 0, node = 0, limit = 0, current = 0, headroom = 0, raw_headroom = 0, clean_file = 0, shmem = 0,
             reserve = 0;
    uint64_t high_delta = 0, max_delta = 0, read_ns = 0;
    size_t ancestors = 0;
    Reason reason = Reason::none;
    bool valid = false, inhibited = false, swap_prohibited = false, complete = false, located = false;
};
inline uint64_t clean_file(const Node &n) {
    if (!n.stats_known)
        return 0;
    // file includes tmpfs/shmem. Neither that nor dirty/writeback pages is cheap
    // disk-file reclaim, especially when an ancestor prohibits swapping.
    return std::min({n.inactive_file, sub(sub(n.file, n.shmem), add(n.dirty, n.writeback)), n.current});
}
inline uint64_t binding_limit(const Node &n) {
    return n.high.finite && n.max.finite ? std::min(n.high.bytes, n.max.bytes)
           : n.high.finite               ? n.high.bytes
                                         : n.max.bytes;
}
inline uint64_t reserve(uint64_t bytes) {
    return std::min(bytes / 4, std::clamp<uint64_t>(bytes / 16, 128 * MiB, 512 * MiB));
}
class Policy {
    Snapshot previous_{};
    Decision last_{};
    uint64_t entered_ = 0;
    unsigned healthy_ = 0;

  public:
    Decision step(const Snapshot &s) {
        if (!s.located || !s.count || !s.now) {
            previous_ = {};
            last_ = {};
            healthy_ = 0;
            return {};
        }
        if (previous_.now && s.now <= previous_.now)
            return last_;
        if (previous_.now && s.now - previous_.now < second / 2)
            return last_;
        if (s.id != previous_.id || (previous_.now && s.now - previous_.now > 4 * second)) {
            last_ = {};
            healthy_ = 0;
            previous_ = {};
        }
        Decision worst{};
        bool near_any = false, event_any = false, healthy_all = true;
        unsigned worst_rank = 0;
        uint64_t worst_margin = UINT64_MAX;
        for (size_t i = 0; i < s.count && i < s.nodes.size(); ++i) {
            const auto &n = s.nodes[i];
            if (!n.high.finite && !n.max.finite)
                continue;
            Decision d{};
            d.valid = true;
            d.now = s.now;
            d.node = n.id;
            d.limit = binding_limit(n);
            d.current = n.current;
            d.clean_file = clean_file(n);
            d.shmem = n.shmem;
            d.reserve = reserve(d.limit);
            d.raw_headroom = sub(d.limit, d.current);
            d.headroom = sub(d.limit, sub(d.current, d.clean_file));
            for (size_t j = 0; j < previous_.count && j < previous_.nodes.size(); ++j) {
                const auto &p = previous_.nodes[j];
                if (p.id != n.id || p.high.bytes != n.high.bytes || p.high.finite != n.high.finite ||
                    p.max.bytes != n.max.bytes || p.max.finite != n.max.finite)
                    continue;
                if (n.events_known && p.events_known && n.local_events == p.local_events) {
                    if (n.high_events >= p.high_events)
                        d.high_delta = n.high_events - p.high_events;
                    if (n.max_events >= p.max_events)
                        d.max_delta = n.max_events - p.max_events;
                }
            }
            // Hierarchical events may belong to a sibling's tighter child. Only
            // local events, or events near this ancestor's own cap, override credit.
            const bool own_event = n.local_events || d.raw_headroom <= add(d.reserve, d.reserve);
            const bool high = n.high.finite && d.high_delta && own_event;
            const bool hard = n.max.finite && d.max_delta && own_event;
            const bool near = d.headroom <= d.reserve;
            near_any |= near;
            event_any |= high || hard;
            healthy_all &= d.headroom >= add(d.reserve, std::min<uint64_t>(128 * MiB, d.limit / 8)) && !high && !hard;
            const unsigned rank = hard ? 4 : high ? 3 : near ? 2 : 1;
            const uint64_t margin = near ? sub(d.reserve, d.headroom) : sub(d.headroom, d.reserve);
            if (!worst.valid || rank > worst_rank ||
                (rank == worst_rank && (near ? margin > worst_margin : margin < worst_margin))) {
                worst = d;
                worst_rank = rank;
                worst_margin = margin;
                worst.reason = hard ? Reason::max_event : high ? Reason::high_event : Reason::headroom;
            }
        }
        if (!worst.valid) {
            previous_ = s;
            last_ = {};
            return {};
        }
        if (near_any || event_any) {
            if (!last_.inhibited)
                entered_ = s.now;
            worst.inhibited = true;
            healthy_ = 0;
        } else {
            if (!healthy_all)
                healthy_ = 0;
            else if (healthy_ < 3)
                ++healthy_;
            worst.inhibited = last_.inhibited && !(healthy_ >= 3 && s.now - entered_ >= 4 * second);
            if (worst.inhibited)
                worst.reason = last_.reason;
        }
        if (!worst.inhibited)
            worst.reason = Reason::none;
        worst.swap_prohibited = s.swap_prohibited;
        worst.complete = s.complete;
        worst.ancestors = s.count;
        worst.read_ns = s.read_ns;
        previous_ = s;
        last_ = worst;
        return worst;
    }
};

template <size_t N> inline bool read_text(const std::string &path, std::array<char, N> &text) {
    FILE *file = std::fopen(path.c_str(), "rb");
    if (!file)
        return false;
    const size_t n = std::fread(text.data(), 1, N - 1, file);
    const bool ok = !std::ferror(file) && (n < N - 1 || std::fgetc(file) == EOF);
    std::fclose(file);
    text[n] = 0;
    return ok;
}
inline bool safe_path(std::string_view p) {
    return !p.empty() && p.front() == '/' && p.size() <= 2048 && p.find("/../") == p.npos && p != "/.." &&
           !(p.size() >= 3 && p.substr(p.size() - 3) == "/..");
}
inline bool unescape(std::string_view s, std::string &out) {
    out.clear();
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\') {
            out += s[i];
            continue;
        }
        if (i + 3 >= s.size())
            return false;
        unsigned v = 0;
        for (unsigned j = 1; j <= 3; ++j) {
            char c = s[i + j];
            if (c < '0' || c > '7')
                return false;
            v = v * 8 + unsigned(c - '0');
        }
        if (!v)
            return false;
        out += char(v);
        i += 3;
    }
    return safe_path(out);
}
// At most16 visible ancestors, fixed-size file reads, and a4ms cooperative read
// budget. No procfs I/O is introduced on the render thread. Kernel read latency
// itself cannot be preempted here; the deadline is checked between reads.
class Reader {
    std::string membership_, mountinfo_, cached_group_, mountpoint_;
    std::array<std::string, 16> paths_{};
    size_t depth_ = 0;
    bool full_ = false;
    bool locate(std::string_view group) {
        std::array<char, 65536> text{};
        if (!read_text(mountinfo_, text))
            return false;
        std::string best, relative;
        size_t shortest = SIZE_MAX;
        std::string_view rows(text.data());
        while (!rows.empty()) {
            const auto end = rows.find('\n');
            const auto line = rows.substr(0, end);
            if (line.find(" - cgroup2 ") != line.npos) {
                std::array<std::string_view, 5> words{};
                auto rest = line;
                unsigned count = 0;
                while (count < words.size() && !rest.empty()) {
                    rest = trim(rest);
                    auto at = rest.find(' ');
                    words[count++] = rest.substr(0, at);
                    if (at == rest.npos)
                        break;
                    rest.remove_prefix(at + 1);
                }
                std::string root, mount;
                if (count == words.size() && unescape(words[3], root) && unescape(words[4], mount)) {
                    const bool prefix = root == "/" || (group.substr(0, root.size()) == root &&
                                                        (group.size() == root.size() || group[root.size()] == '/'));
                    // Prefer the broadest visible subtree: a convenient bind
                    // mount at the leaf must not hide a binding parent limit.
                    if (prefix && root.size() < shortest) {
                        shortest = root.size();
                        best = mount;
                        relative = root == "/" ? std::string(group) : std::string(group.substr(root.size()));
                    }
                }
            }
            if (end == rows.npos)
                break;
            rows.remove_prefix(end + 1);
        }
        if (best.empty())
            return false;
        mountpoint_ = best;
        std::string path = best + (relative == "/" ? "" : relative);
        if (!safe_path(path))
            return false;
        depth_ = 0;
        full_ = false;
        while (depth_ < paths_.size()) {
            paths_[depth_++] = path;
            if (path == best) {
                full_ = true;
                break;
            }
            const auto slash = path.rfind('/');
            if (slash == std::string::npos || slash < best.size())
                return false;
            path.resize(slash);
        }
        cached_group_ = std::string(group);
        return true;
    }

  public:
    explicit Reader(const char *membership = "/proc/self/cgroup", const char *mounts = "/proc/self/mountinfo")
        : membership_(membership), mountinfo_(mounts) {}
    Snapshot read(uint64_t now, uint64_t budget_ns = 4000000) {
        Snapshot s;
        s.now = now;
        const auto start = clock_ns();
        const auto finish = [&] {
            s.read_ns = clock_ns() - start;
            return s;
        };
#if defined(__linux__)
        const auto expired = [&] { return clock_ns() - start >= budget_ns; };
        std::array<char, 8192> text{};
        if (!budget_ns || !read_text(membership_, text))
            return finish();
        std::string_view rows(text.data()), group;
        while (!rows.empty()) {
            auto end = rows.find('\n');
            auto line = rows.substr(0, end);
            if (line.substr(0, 3) == "0::") {
                group = line.substr(3);
                break;
            }
            if (end == rows.npos)
                break;
            rows.remove_prefix(end + 1);
        }
        if (!safe_path(group) || expired() || (cached_group_ != group && !locate(group)))
            return finish();
        s.located = true;
        s.id = identity(group);
        s.complete = full_;
        std::array<size_t, 16> source{};
        // Discover every visible limit before spending time on optional reclaim
        // statistics, so a loose leaf does not hide a tighter parent behind I/O.
        for (size_t i = 0; i < depth_; ++i) {
            if (expired()) {
                s.complete = false;
                break;
            }
            const auto &path = paths_[i];
            Node n;
            n.id = identity(path);
            if (read_text(path + "/memory.high", text))
                n.high = limit(text.data());
            if (expired()) {
                s.complete = false;
                break;
            }
            if (read_text(path + "/memory.max", text))
                n.max = limit(text.data());
            if (expired()) {
                s.complete = false;
                break;
            }
            if (read_text(path + "/memory.swap.max", text)) {
                const auto swap = limit(text.data());
                s.swap_prohibited |= swap.finite && swap.bytes == 0;
            }
            if (!n.high.finite && !n.max.finite)
                continue;
            if (expired()) {
                s.complete = false;
                break;
            }
            if (!read_text(path + "/memory.current", text) || !number(text.data(), n.current))
                continue;
            source[s.count] = i;
            s.nodes[s.count++] = n;
        }
        for (size_t i = 0; i < s.count; ++i) {
            if (expired()) {
                s.complete = false;
                break;
            }
            auto &n = s.nodes[i];
            const auto &path = paths_[source[i]];
            n.local_events = read_text(path + "/memory.events.local", text);
            if (n.local_events || read_text(path + "/memory.events", text))
                n.events_known = field(text.data(), "high", n.high_events) && field(text.data(), "max", n.max_events);
            if (!expired() && read_text(path + "/memory.stat", text)) {
                const std::string_view stats(text.data());
                n.stats_known = field(stats, "file", n.file) && field(stats, "shmem", n.shmem) &&
                                field(stats, "file_dirty", n.dirty) && field(stats, "file_writeback", n.writeback) &&
                                field(stats, "inactive_file", n.inactive_file);
            }
            uint64_t after = 0;
            if (!expired() && read_text(path + "/memory.current", text) && number(text.data(), after))
                n.current = std::max(n.current, after);
            if (expired())
                s.complete = false;
        }
#else
        (void)budget_ns;
#endif
        return finish();
    }
};
} // namespace stream_cgroup_pressure
