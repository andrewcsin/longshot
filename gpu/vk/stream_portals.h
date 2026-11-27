// Learn repeated physical approaches to scene transitions. Predictions are hints
// for already registered textures. This table never initiates a scene change.
#pragma once
#include "stream_cache_file.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace mkwvk::stream_portals {
struct Pose {
    uint64_t map{};
    double time{};
    float x{}, y{}, z{};
};
struct Asset {
    uint64_t sig{}, cost{};
};
struct Edge {
    uint64_t from{}, to{};
    float x{}, y{}, z{}, dx{}, dz{};
    unsigned visits{};
    std::vector<Asset> assets;
};
// One learned approach owns one quota. A loading transition may outlast the
// approach's motion, but cannot renew this window or its quota indefinitely.
class Warmup {
    uint64_t from_ = 0, to_ = 0, until_ = 0, bytes_ = 0, generation_ = 0;
    bool loading_ = false, arrived_ = false;

  public:
    static constexpr uint64_t capacity = 32ull << 20;
    bool active(uint64_t now) const {
        return to_ && now < until_;
    }
    bool arm(uint64_t from, uint64_t to, uint64_t now) {
        if (!from || !to || from == to)
            return false;
        if (active(now) && from_ == from && to_ == to) {
            if (!loading_ && !arrived_)
                until_ = now + 8000000000ull;
            return false;
        }
        if (generation_ == UINT64_MAX)
            return false;
        ++generation_;
        from_ = from;
        to_ = to;
        until_ = now + 8000000000ull;
        bytes_ = 0;
        loading_ = arrived_ = false;
        return true;
    }
    void update(uint64_t scene, bool valid, bool loading, uint64_t now) {
        if (!active(now))
            return;
        if (valid && scene != from_ && scene != to_) {
            until_ = 0;
            return;
        }
        if (loading && !loading_ && !arrived_) {
            loading_ = true;
            until_ = now + 20000000000ull;
        }
        if (valid && scene == to_ && !arrived_) {
            arrived_ = true;
            until_ = std::min<uint64_t>(until_, now + 4000000000ull);
        }
    }
    bool charge(uint64_t bytes, uint64_t now) {
        if (!active(now) || !bytes || bytes > capacity - bytes_)
            return false;
        bytes_ += bytes;
        return true;
    }
    uint64_t until() const {
        return until_;
    }
    uint64_t bytes() const {
        return bytes_;
    }
    uint64_t generation() const {
        return generation_;
    }
    bool refund(uint64_t bytes, uint64_t generation) {
        if (!generation || generation != generation_ || bytes > bytes_)
            return false;
        bytes_ -= bytes;
        return true;
    }
};
class Book {
    std::vector<Edge> edges_;
    Pose last_{}, moving_{};
    float vx_ = 0, vz_ = 0, mx_ = 0, mz_ = 0;
    int arrival_ = -1;
    double collect_until_ = 0;
    bool dirty_ = false;
    static constexpr size_t max_edges = 24, max_assets = 128;
    static float dist(float x, float z) {
        return std::hypot(x, z);
    }
    static void mix(uint64_t &h, uint64_t word) {
        h = (h ^ word) * 1099511628211ull;
    }
    static uint32_t float_word(float f) {
        uint32_t v;
        std::memcpy(&v, &f, 4);
        return v;
    }
    static float word_float(uint64_t v) {
        auto k = uint32_t(v);
        float f;
        std::memcpy(&f, &k, 4);
        return f;
    }

  public:
    bool observe_pose(Pose p) {
        if (!p.map || !std::isfinite(p.time) || !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
            return false;
        bool learnt = false;
        if (last_.map && last_.map != p.map) {
            arrival_ = -1;
            // A departure needs recent, measured movement near the transition. A
            // stationary debug warp or a stale pose contributes no portal evidence.
            if (moving_.map == last_.map && p.time - moving_.time >= 0 && p.time - moving_.time <= 12 &&
                dist(moving_.x - last_.x, moving_.z - last_.z) < 8 && dist(mx_, mz_) >= .8f) {
                const float len = dist(mx_, mz_);
                const float ux = mx_ / len, uz = mz_ / len;
                for (size_t i = 0; i < edges_.size(); ++i) {
                    const auto &e = edges_[i];
                    if (e.from == last_.map && e.to == p.map && std::abs(e.y - last_.y) < 9 &&
                        dist(e.x - last_.x, e.z - last_.z) < 10 && e.dx * ux + e.dz * uz > .25f) {
                        arrival_ = int(i);
                        break;
                    }
                }
                if (arrival_ < 0 && edges_.size() < max_edges) {
                    arrival_ = int(edges_.size());
                    edges_.push_back({last_.map, p.map, last_.x, last_.y, last_.z, ux, uz, 0, {}});
                }
                if (arrival_ >= 0) {
                    auto &e = edges_[arrival_];
                    const float step = 1.f / std::min(8u, e.visits + 1);
                    e.x += (last_.x - e.x) * step;
                    e.y += (last_.y - e.y) * step;
                    e.z += (last_.z - e.z) * step;
                    e.dx += (ux - e.dx) * step;
                    e.dz += (uz - e.dz) * step;
                    const float n = dist(e.dx, e.dz);
                    if (n > .1f) {
                        e.dx /= n;
                        e.dz /= n;
                    }
                    e.visits = std::min(255u, e.visits + 1);
                    collect_until_ = p.time + 4;
                    dirty_ = true;
                    learnt = true;
                }
            }
            moving_ = {};
            vx_ = vz_ = 0;
        } else if (last_.map) {
            const double dt = p.time - last_.time;
            const float delta = dist(p.x - last_.x, p.z - last_.z);
            if (dt > .025 && dt < 1.5 && delta < 20 && delta / dt < 26) {
                const float alpha = std::min(1.f, float(dt / .45));
                vx_ += (float((p.x - last_.x) / dt) - vx_) * alpha;
                vz_ += (float((p.z - last_.z) / dt) - vz_) * alpha;
                if (dist(vx_, vz_) >= .8f) {
                    moving_ = p;
                    mx_ = vx_;
                    mz_ = vz_;
                }
            } else {
                moving_ = {};
                vx_ = vz_ = 0;
                arrival_ = -1;
            }
        }
        last_ = p;
        return learnt;
    }
    void observe_asset(uint64_t sig, uint64_t cost, double now) {
        if (!sig || arrival_ < 0 || now > collect_until_)
            return;
        auto &list = edges_[arrival_].assets;
        auto it = std::find_if(list.begin(), list.end(), [&](const auto &a) { return a.sig == sig; });
        cost = std::clamp<uint64_t>(cost, 1, 1000000000);
        if (it != list.end()) {
            if (cost > it->cost) {
                it->cost = cost;
                dirty_ = true;
            }
            return;
        }
        if (list.size() == max_assets) {
            it = std::min_element(list.begin(), list.end(), [](auto a, auto b) { return a.cost < b.cost; });
            if (cost <= it->cost)
                return;
            *it = {sig, cost};
        } else
            list.push_back({sig, cost});
        dirty_ = true;
    }
    const Edge *next() const {
        const float speed = dist(vx_, vz_);
        if (speed < .8f)
            return nullptr;
        const float ux = vx_ / speed, uz = vz_ / speed;
        const Edge *best = nullptr;
        float soon = 4.f;
        for (const auto &e : edges_) {
            if (e.from != last_.map || e.visits < 2 || e.assets.empty() || std::abs(e.y - last_.y) > 9 ||
                ux * e.dx + uz * e.dz < .35f)
                continue;
            const float x = e.x - last_.x, z = e.z - last_.z;
            const float along = x * ux + z * uz, across = std::abs(x * uz - z * ux);
            if (along < -1.f || along > 18 || across > 6.f)
                continue;
            const float eta = std::max(0.f, along) / speed;
            if (eta < soon) {
                soon = eta;
                best = &e;
            }
        }
        return best;
    }
    size_t size() const {
        return edges_.size();
    }
    bool collecting(double now) const {
        return arrival_ >= 0 && now <= collect_until_;
    }
    bool save(const std::string &path) {
        if (!dirty_)
            return true;
        std::vector<uint64_t> v{0x334754504c5355ULL, 1, edges_.size()};
        for (const auto &e : edges_) {
            v.insert(v.end(), {e.from, e.to, float_word(e.x), float_word(e.y), float_word(e.z), float_word(e.dx),
                               float_word(e.dz), e.visits, e.assets.size()});
            for (const auto &a : e.assets) {
                v.push_back(a.sig);
                v.push_back(a.cost);
            }
        }
        uint64_t h = 1469598103934665603ull;
        for (auto n : v)
            mix(h, n);
        v.push_back(h);
        if (!stream_cache_file::replace(
                path, [&](FILE *f) { return std::fwrite(v.data(), sizeof(uint64_t), v.size(), f) == v.size(); }))
            return false;
        dirty_ = false;
        return true;
    }
    bool load(const std::string &path) {
        FILE *f = std::fopen(path.c_str(), "rb");
        if (!f)
            return false;
        if (std::fseek(f, 0, SEEK_END)) {
            std::fclose(f);
            return false;
        }
        const long n = std::ftell(f);
        if (n < 32 || n > long((4 + max_edges * (9 + 2 * max_assets)) * 8) || n % 8 || std::fseek(f, 0, SEEK_SET)) {
            std::fclose(f);
            return false;
        }
        std::vector<uint64_t> v(size_t(n) / 8);
        const bool ok = std::fread(v.data(), 8, v.size(), f) == v.size() && std::fgetc(f) == EOF;
        std::fclose(f);
        if (!ok || v[0] != 0x334754504c5355ULL || v[1] != 1 || v[2] > max_edges)
            return false;
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i < v.size() - 1; ++i)
            mix(h, v[i]);
        if (h != v.back())
            return false;
        size_t k = 3;
        std::vector<Edge> loaded;
        for (size_t i = 0; i < v[2]; ++i) {
            if (v.size() - 1 - k < 9)
                return false;
            Edge e{};
            e.from = v[k++];
            e.to = v[k++];
            e.x = word_float(v[k++]);
            e.y = word_float(v[k++]);
            e.z = word_float(v[k++]);
            e.dx = word_float(v[k++]);
            e.dz = word_float(v[k++]);
            const auto visits = v[k++], cnt = v[k++];
            if (!e.from || !e.to || e.from == e.to || !visits || visits > 255 || cnt > max_assets ||
                cnt > (v.size() - 1 - k) / 2 || !std::isfinite(e.x) || !std::isfinite(e.y) || !std::isfinite(e.z) ||
                !std::isfinite(e.dx) || !std::isfinite(e.dz) || dist(e.dx, e.dz) > 1.01f)
                return false;
            e.visits = unsigned(visits);
            for (size_t j = 0; j < cnt; ++j) {
                const auto sig = v[k++], cost = v[k++];
                if (!sig || !cost || cost > 1000000000)
                    return false;
                e.assets.push_back({sig, cost});
            }
            loaded.push_back(std::move(e));
        }
        if (k != v.size() - 1)
            return false;
        edges_.swap(loaded);
        last_ = {};
        moving_ = {};
        vx_ = vz_ = 0;
        arrival_ = -1;
        dirty_ = false;
        return true;
    }
};
} // namespace mkwvk::stream_portals
