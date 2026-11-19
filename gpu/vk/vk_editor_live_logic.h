// The map editor's lights live in the game, as pure logic (tests/test_editor_live_logic.cpp): which game object stands for which light, when a value is sent,
// and what state each light is in. The host side is host/map_lights_live.h (the interface MkwVkHost version 39); this file knows it only through `Backend`, so a
// fake one tests it. No Vulkan, no ImGui.
//
//   - A user light that exists in the game under its own name (it was saved before the map was loaded) is written under that name on every change.
//   - A NEW user light takes a free spare of its kind and is live from the first moment; the spare stands in for it until the next map load, after which the saved
//     light exists under its own name and the spares are free again. No spare free: it shows after the next map reload. A change of kind moves it to a spare of the
//     other kind (the old object is switched off first).
//   - Disabled: intensity 0 live. Deleted: its object is switched off (a spare given back).
//   - A light the game ships: live only if an override exists and its object is found by its own name, else it says what it needs (a map reload for placed lights, a
//     restart for rig lights); baked lights, rectangles and amplifiers are not shown in the game.
//   - After every map load (the host's generation changes): every association is dropped and the values are sent again.
#pragma once

#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "vk_api.h"

namespace mkwvk::editor_live {

enum class State {
    kChecking,        // the module has not looked yet
    kLive,            // written into the game's light as it changes
    kOff,             // disabled: its object is switched off
    kAfterReload,     // shows after the next map reload
    kAfterRestart,    // shows after the game is restarted
    kNotShown,        // data only: the game has no way to show it
};
inline const char* state_word(State s) {
    switch (s) {
    case State::kChecking: return "checking";
    case State::kLive: return "live";
    case State::kOff: return "off (disabled)";
    case State::kAfterReload: return "after a map reload";
    case State::kAfterRestart: return "after a restart";
    default: return "not shown in the game";
    }
}

constexpr int kPoint = 0, kSpot = 1;

enum class Origin { kUser, kUserRig, kShippedPlaced, kShippedRig, kOther };   // kUserRig: a user's light fixed to a MOVING object (the feed makes it a rig light, which the game rewrites every frame); kOther: baked lights, rectangles, amplifiers

/// What the editor knows of one light of the merged list that matters here
struct Target {
    std::string id;           // the list's identity (a user's id, an override's key)
    Origin origin = Origin::kUser;
    int kind = -1;            // kPoint or kSpot; -1: a kind the game's manager does not have (a rectangle: data only)
    bool enabled = true;
    bool changed = false;     // a shipped light with an override of the user's
    std::string own_name;     // the name its object has in the game's search table, "" for none
    MkwVkLiveValues values;   // everything, in the editor's units
};

struct Backend {
    std::function<bool(MkwVkLiveInfo*)> info;
    std::function<bool(const std::string& name, int kind, const MkwVkLiveValues&)> queue;
    std::function<bool(int kind, std::string* name)> take;
    std::function<void(const std::string& name)> release;
    std::function<bool(const std::string& name, MkwVkLiveLight*)> read;
};

class Sync {
public:
    /// One frame. The values of a light are sent when they differ from what was sent last under this generation
    void run(const std::vector<Target>& targets, const Backend& b) {
        MkwVkLiveInfo info;
        std::memset(&info, 0, sizeof info);
        if (!b.info || !b.info(&info)) {
            available_ = false, reason_ = "the host has no live lights";
            return mark_all(targets, State::kNotShown);
        }
        reason_ = info.reason;
        available_ = info.available != 0;
        changing_ = info.loading != 0;   // (a map is loading, or the host is quiet for a map change: no reload is offered, nothing is sent)
        free_[0] = info.spares_free[0], free_[1] = info.spares_free[1];
        if (info.generation != generation_) {   // a map was loaded (or the module came back on): what was written is gone, the spares are free
            generation_ = info.generation;
            items_.clear();
            ++loads_;
        }
        if (!available_ || info.loading) return mark_all(targets, available_ ? State::kChecking : State::kNotShown);
        std::set<std::string> present;
        for (const Target& t : targets) {
            present.insert(t.id);
            one(t, b);
        }
        for (auto it = items_.begin(); it != items_.end();) {   // (a light that is gone: switched off, its spare given back)
            if (present.count(it->first)) {
                ++it;
                continue;
            }
            Item& item = it->second;
            if (!item.name.empty()) {
                MkwVkLiveValues zero;
                std::memset(&zero, 0, sizeof zero);
                zero.set = 1;   // MLL_SET_INTENSITY
                b.queue(item.name, item.kind, zero);
                if (item.spare) b.release(item.name);
            }
            states_.erase(it->first);
            it = items_.erase(it);
        }
    }

    State state_of(const std::string& id) const {
        const auto it = states_.find(id);
        return it == states_.end() ? State::kNotShown : it->second;
    }
    /// The name of the game object that stands for a light now ("" none), and whether it is a spare
    std::string object_of(const std::string& id, bool* spare = nullptr) const {
        const auto it = items_.find(id);
        if (it == items_.end()) return "";
        if (spare) *spare = it->second.spare;
        return it->second.name;
    }
    bool available() const { return available_; }
    /// A map change is under way (the host says so: loading, or quiet since one was asked for or began)
    bool changing() const { return changing_; }
    const std::string& reason() const { return reason_; }
    int spares_free(int kind) const { return free_[kind ? 1 : 0]; }
    uint32_t generation() const { return generation_; }
    int loads() const { return loads_; }
    int sent() const { return sent_; }

private:
    struct Item {
        std::string name;
        int kind = -1;
        bool spare = false;
        bool have_sent = false;
        MkwVkLiveValues sent;
    };

    void mark_all(const std::vector<Target>& targets, State s) {
        for (const Target& t : targets) states_[t.id] = t.kind < 0 ? State::kNotShown : s;
    }

    static MkwVkLiveValues zeroed() {
        MkwVkLiveValues z;
        std::memset(&z, 0, sizeof z);
        z.set = 1;
        return z;
    }

    // send `v` under the item's name when it differs from what was sent
    bool send(Item& item, const MkwVkLiveValues& v, const Backend& b) {
        if (item.have_sent && std::memcmp(&item.sent, &v, sizeof v) == 0) return true;
        if (!b.queue(item.name, item.kind, v)) return false;
        item.sent = v, item.have_sent = true, ++sent_;
        return true;
    }

    void one(const Target& t, const Backend& b) {
        if (t.kind < 0 || t.origin == Origin::kOther) return void(states_[t.id] = State::kNotShown);
        Item& item = items_[t.id];
        if (t.origin == Origin::kShippedRig || t.origin == Origin::kUserRig) return void(states_[t.id] = State::kAfterRestart);
        MkwVkLiveValues v = t.values;
        if (!t.enabled) v.intensity = 0, v.set |= 1;
        // (the light's object under its own name, when the game has it)
        MkwVkLiveLight own;
        std::memset(&own, 0, sizeof own);
        bool looked = false, found = false;
        if (!t.own_name.empty() && b.read) looked = b.read(t.own_name, &own), found = looked && own.found;
        if (t.origin == Origin::kShippedPlaced) {
            if (!found) return void(states_[t.id] = looked ? State::kAfterReload : State::kChecking);
            if (!t.changed) return void(states_[t.id] = State::kLive);
        }
        if (found && !item.spare) {
            if (own.kind == t.kind) {   // (saved before the load: written under its own name)
                item.name = t.own_name, item.kind = own.kind;
                return void(states_[t.id] = send(item, v, b) ? (t.enabled ? State::kLive : State::kOff) : State::kChecking);
            }
            // (its kind changed: the object under its own name is switched off, and the light moves to a spare of its kind)
            if (item.name != t.own_name || item.kind != own.kind) {
                item.name = t.own_name, item.kind = own.kind, item.have_sent = false;
            }
            send(item, zeroed(), b);
            item.name.clear(), item.kind = -1, item.have_sent = false;
        }
        if (t.origin != Origin::kUser) return void(states_[t.id] = State::kAfterReload);
        if (!t.own_name.empty() && !looked && !item.spare) return void(states_[t.id] = State::kChecking);
        // (a light the game does not have yet: a spare stands in for it)
        if (item.spare && item.kind != t.kind) {   // (its kind changed: the old spare is switched off and given back)
            send(item, zeroed(), b);
            b.release(item.name);
            item = Item();
        }
        if (!item.spare) {
            if (!t.enabled) return void(states_[t.id] = State::kOff);
            std::string name;
            if (!b.take(t.kind, &name)) return void(states_[t.id] = State::kAfterReload);
            item.name = name, item.kind = t.kind, item.spare = true, item.have_sent = false;
        }
        states_[t.id] = send(item, v, b) ? (t.enabled ? State::kLive : State::kOff) : State::kChecking;
    }

    std::map<std::string, Item> items_;
    std::map<std::string, State> states_;
    uint32_t generation_ = 0;
    bool available_ = false;
    bool changing_ = false;
    std::string reason_;
    int free_[2] = {0, 0};
    int loads_ = 0;
    int sent_ = 0;
};

}  // namespace mkwvk::editor_live
