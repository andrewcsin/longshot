// (longshot) The draw-tuple census (census.h)
#include "census.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "longshot_env.h"
#include "vk_direct_ctx.h"

namespace mkwvk {
void logf(const char* fmt, ...);   // (vk_main.cpp)

namespace {

constexpr uint64_t kWindow = 300;   // (presents a window)

/// RX_VK_CENSUS's file (null: off, unset or a value that says off: "", 0, off, ...)
const char* census_path() {
    const char* p = std::getenv("RX_VK_CENSUS");
    return p && !env_value_off(p) ? p : nullptr;
}

/// The contexts, the counts of those that ended since the last window and the presents: never freed (a context may end
/// at exit after it)
struct Registry {
    std::mutex mu;
    std::vector<CensusCtx*> ctxs;
    std::unordered_map<CensusKey, uint64_t, CensusKeyHash> left;
    uint64_t presents = 0;
};
Registry& reg() {
    static Registry* const r = new Registry;
    return *r;
}

void merge(std::unordered_map<CensusKey, uint64_t, CensusKeyHash>& into,
           std::unordered_map<CensusKey, uint64_t, CensusKeyHash>& from) {
    for (const auto& [k, n] : from) into[k] += n;
    from.clear();
}

void write_window(uint64_t window, const std::unordered_map<CensusKey, uint64_t, CensusKeyHash>& counts) {
    std::vector<std::pair<CensusKey, uint64_t>> rows(counts.begin(), counts.end());
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        const CensusKey &x = a.first, &y = b.first;
        if (x.depth != y.depth) return x.depth < y.depth;
        for (int i = 0; i < 4; i++)
            if (x.path[i] != y.path[i]) return x.path[i] < y.path[i];
        return x.hash < y.hash;
    });
    std::string out;
    char b[64];
    for (const auto& [k, n] : rows) {
        out.append(b, (size_t)std::snprintf(b, sizeof b, "%" PRIu64 " ", window));
        if (!k.depth) out += '-';
        for (int i = 0; i < k.depth; i++) {
            if (i) out += '<';
            out.append(b, (size_t)std::snprintf(b, sizeof b, "%" PRIx64, k.path[i]));
        }
        out.append(b, (size_t)std::snprintf(b, sizeof b, " %016" PRIx64 " %" PRIu64 "\n", k.hash, n));
    }
    FILE* f = std::fopen(census_path(), "ab");
    if (!f) {
        static bool told;
        if (!told) told = true, logf("vk: census: cannot write %s", census_path());
        return;
    }
    std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
}

} // namespace

extern const bool census_enabled = census_path() != nullptr;

bool CensusKey::operator==(const CensusKey& o) const {
    return depth == o.depth && hash == o.hash && std::equal(path, path + 4, o.path);
}
size_t CensusKeyHash::operator()(const CensusKey& k) const {
    uint64_t h = k.hash ^ k.depth;
    for (uint64_t p : k.path) h = (h ^ p) * 0x9E3779B97F4A7C15ull;
    return (size_t)(h ^ h >> 29);
}

CensusCtx::CensusCtx() {
    Registry& r = reg();
    std::lock_guard lk(r.mu);
    r.ctxs.push_back(this);
}
CensusCtx::~CensusCtx() {
    Registry& r = reg();
    std::lock_guard lk(r.mu);
    std::erase(r.ctxs, this);
    merge(r.left, window);
}

// (the slot's accessor is the file's own: ccx() is the one the other files call)
TLS_OBJECT(ccx_tls, CensusCtx)
CensusCtx& ccx() { return ccx_tls(); }
CensusCtx* ccx_made() { return ccx_tls_made(); }

/// s's path into the context's (the one there put aside): with make, an empty one for a state never seen; without, only
/// when s has one aside
static void take_path(CensusCtx& c, const void* s, bool make) {
    if (c.owner == s) return;
    size_t i = 0;
    while (i < c.aside.size() && c.aside[i].owner != s) i++;
    if (i == c.aside.size() && !make) return;
    CensusCtx::Aside mine{c.owner, {}, c.depth};
    std::copy(c.path, c.path + 4, mine.path);
    if (i < c.aside.size()) {
        std::copy(c.aside[i].path, c.aside[i].path + 4, c.path);
        c.depth = c.aside[i].depth;
        c.aside[i] = c.aside.back();
        c.aside.pop_back();
    } else {
        std::fill(c.path, c.path + 4, 0);
        c.depth = 0;
    }
    if (mine.owner) c.aside.push_back(mine);   // (a path set directly is not kept)
    c.owner = s;
}

void census_note(const NvnState& s, const tuple::Args& a, uint64_t prog) {
    CensusCtx& c = ccx();
    take_path(c, &s, false);
    CensusKey k{};
    k.depth = std::min<uint8_t>(c.depth, 4);
    std::copy(c.path, c.path + k.depth, k.path);
    k.hash = tuple::op_hash(s, a, prog);
    std::lock_guard lk(c.mu);
    c.window[k]++;
}

void census_site(const NvnState& s, uint64_t site) {
    if (!census_on()) return;
    CensusCtx& c = ccx();
    take_path(c, &s, true);
    if (site) {
        if (c.depth < 4) c.path[c.depth] = site;
        if (c.depth < UINT8_MAX) c.depth++;
    } else if (c.depth) {
        c.depth--;
        if (c.depth < 4) c.path[c.depth] = 0;
    }
}

void census_present() {
    if (!census_on()) return;
    Registry& r = reg();
    std::lock_guard lk(r.mu);
    if (++r.presents % kWindow) return;
    std::unordered_map<CensusKey, uint64_t, CensusKeyHash> all = std::move(r.left);
    r.left.clear();
    for (CensusCtx* c : r.ctxs) {
        std::lock_guard ck(c->mu);
        merge(all, c->window);
    }
    write_window(r.presents / kWindow, all);
}

} // namespace mkwvk
