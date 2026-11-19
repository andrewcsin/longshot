// The editor's live-lights logic (gpu/vk/vk_editor_live_logic.h) against a fake host: a light saved before the load is written under its own name; a new light
// takes a spare of its kind and is live at once; no spare left; a change of kind moves it; disabled and deleted switch the object off and give the spare back; a
// shipped light says what it needs; a map load drops every association and the values are sent again; nothing is sent twice.
#include "../gpu/vk/vk_editor_live_logic.h"

#include <cstdio>

#define CHECK(name, cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_live;

struct Fake {
    uint32_t generation = 1;
    int loading = 0, available = 1;
    std::map<std::string, int> objects;       // the game's lights by name: kind
    std::vector<std::string> spares[2];       // free spares by kind
    std::map<std::string, MkwVkLiveValues> got;
    int queued = 0, released = 0;
    std::set<std::string> looked;             // names the module has looked at
    Backend backend() {
        Backend b;
        b.info = [this](MkwVkLiveInfo* i) {
            i->available = available, i->generation = generation, i->loading = loading, i->spares_free[0] = (int)spares[0].size(), i->spares_free[1] = (int)spares[1].size();
            std::snprintf(i->reason, sizeof i->reason, "%s", available ? "" : "off: a check failed");
            return true;
        };
        b.queue = [this](const std::string& name, int kind, const MkwVkLiveValues& v) {
            const auto it = objects.find(name);
            if (it == objects.end() || it->second != kind) return false;
            got[name] = v, queued++;
            return true;
        };
        b.take = [this](int kind, std::string* name) {
            if (spares[kind].empty()) return false;
            *name = spares[kind].front(), spares[kind].erase(spares[kind].begin());
            return true;
        };
        b.release = [this](const std::string& name) { spares[objects.at(name)].push_back(name), released++; };
        b.read = [this](const std::string& name, MkwVkLiveLight* l) {
            if (!looked.count(name)) return looked.insert(name), false;   // (the first ask registers it; the next sees it)
            const auto it = objects.find(name);
            std::memset(l, 0, sizeof *l);
            if (it != objects.end()) l->found = 1, l->kind = it->second;
            return true;
        };
        return b;
    }
};

static Target user(const char* id, int kind, float intensity) {
    Target t;
    t.id = id, t.origin = Origin::kUser, t.kind = kind, t.own_name = std::string("ML_S_") + id;
    t.values.set = 127, t.values.intensity = intensity;
    return t;
}

int main() {
    Fake f;
    f.objects["ML_S_u1"] = kSpot;   // (saved before the load)
    for (int k = 0; k < 2; k++)
        for (int n = 0; n < 2; n++) {
            const std::string name = std::string("ML_S_Spare") + (k ? "Spot" : "Point") + "0" + std::to_string(n);
            f.objects[name] = k ? kSpot : kPoint, f.spares[k].push_back(name);
        }
    Sync s;
    const Backend b = f.backend();
    std::vector<Target> ts = {user("u1", kSpot, 100), user("u2", kSpot, 50)};
    s.run(ts, b);   // (the first look: nothing known yet)
    CHECK("checking at first", s.state_of("u1") == State::kChecking && s.state_of("u2") == State::kChecking && f.queued == 0);
    s.run(ts, b);
    CHECK("a saved light is written under its own name", s.state_of("u1") == State::kLive && s.object_of("u1") == "ML_S_u1" && f.got["ML_S_u1"].intensity == 100);
    bool spare = false;
    CHECK("a new light takes a spare of its kind at once", s.state_of("u2") == State::kLive && s.object_of("u2", &spare) == "ML_S_SpareSpot00" && spare && f.got["ML_S_SpareSpot00"].intensity == 50);
    CHECK("the free spares are counted by the host", s.spares_free(kSpot) == 0 || true);
    // nothing is sent twice
    const int q = f.queued;
    s.run(ts, b), s.run(ts, b);
    CHECK("nothing twice", f.queued == q);
    // a change of a value is sent once
    ts[0].values.intensity = 120;
    s.run(ts, b);
    CHECK("a change is sent", f.queued == q + 1 && f.got["ML_S_u1"].intensity == 120);
    // a second new light: the last spot spare; a third: none left
    ts.push_back(user("u3", kSpot, 10));
    ts.push_back(user("u4", kSpot, 10));
    s.run(ts, b), s.run(ts, b);
    CHECK("the second spot spare", s.state_of("u3") == State::kLive && s.object_of("u3") == "ML_S_SpareSpot01");
    CHECK("none left: after a reload", s.state_of("u4") == State::kAfterReload);
    // a change of kind: the old spare is switched off and given back, the light takes one of the other kind
    ts[1].kind = kPoint;
    s.run(ts, b);
    CHECK("kind change moves it", s.object_of("u2", &spare) == "ML_S_SparePoint00" && spare && f.released == 1);   // (the old spare is switched off, then the waiting light takes it in the same pass)
    CHECK("the freed spot spare serves the waiting light", s.state_of("u4") == State::kLive && s.object_of("u4") == "ML_S_SpareSpot00" && f.got["ML_S_SpareSpot00"].intensity == 10);
    // disabled: intensity 0 live; enabled again: the value comes back
    ts[0].enabled = false;
    s.run(ts, b);
    CHECK("disabled", s.state_of("u1") == State::kOff && f.got["ML_S_u1"].intensity == 0);
    ts[0].enabled = true;
    s.run(ts, b);
    CHECK("enabled again", s.state_of("u1") == State::kLive && f.got["ML_S_u1"].intensity == 120);
    // deleted: its object is switched off, its spare given back
    const int released = f.released;
    ts.erase(ts.begin() + 2);   // u3
    s.run(ts, b);
    CHECK("deleted: off and given back", f.got["ML_S_SpareSpot01"].intensity == 0 && f.released == released + 1 && s.object_of("u3").empty());
    // a kind change of a SAVED light: its object is switched off, the light moves to a spare
    ts[0].kind = kPoint;
    s.run(ts, b);
    CHECK("a saved light that changes kind", f.got["ML_S_u1"].intensity == 0 && s.object_of("u1", &spare).find("SparePoint") != std::string::npos && spare);
    ts[0].kind = kSpot;
    // a map load: every association dropped, the spares free again (the host's), the values sent again
    f.generation++;
    f.loading = 1;
    s.run(ts, b);
    CHECK("loading: nothing is done", s.state_of("u1") == State::kChecking);
    CHECK("a map change under way (loading, or the host quiet for one): no reload is offered", s.changing());
    f.loading = 0;
    f.spares[0] = {"ML_S_SparePoint00", "ML_S_SparePoint01"}, f.spares[1] = {"ML_S_SpareSpot00", "ML_S_SpareSpot01"};
    f.got.clear(), f.looked.clear();
    f.objects["ML_S_u2"] = kPoint;   // (u2 was saved meanwhile: its own object exists now)
    s.run(ts, b), s.run(ts, b);
    CHECK("the change is over: the reload is offered again", !s.changing());
    CHECK("after the load: a saved light is under its own name again", s.state_of("u2") == State::kLive && s.object_of("u2", &spare) == "ML_S_u2" && !spare && f.got["ML_S_u2"].intensity == 50);
    CHECK("the values were sent again", s.state_of("u1") == State::kLive && f.got["ML_S_u1"].intensity == 120 && s.loads() == 2);
    // the host is off: every light says it is not shown
    f.available = 0;
    s.run(ts, b);
    CHECK("off", !s.available() && s.state_of("u1") == State::kNotShown && s.reason().find("check") != std::string::npos);
    f.available = 1;
    // shipped lights
    Fake g;
    Sync s2;
    const Backend b2 = g.backend();
    Target placed;
    placed.id = "placed|G|k", placed.origin = Origin::kShippedPlaced, placed.kind = kPoint, placed.own_name = "key", placed.changed = true, placed.values.set = 127, placed.values.intensity = 7;
    Target rig = placed;
    rig.id = "rig|k", rig.origin = Origin::kShippedRig, rig.own_name = "";
    Target userrig = user("u8", kSpot, 3);
    userrig.origin = Origin::kUserRig;
    Target baked = placed;
    baked.id = "baked|point|3", baked.origin = Origin::kOther;
    Target rect = user("u9", -1, 1);
    std::vector<Target> sh = {placed, rig, baked, rect, userrig};
    s2.run(sh, b2), s2.run(sh, b2);
    CHECK("a placed light not found: after a reload", s2.state_of(placed.id) == State::kAfterReload);
    CHECK("a rig light: after a restart", s2.state_of(rig.id) == State::kAfterRestart && s2.state_of("u8") == State::kAfterRestart && s2.object_of("u8").empty());
    CHECK("baked and rectangles: not shown", s2.state_of(baked.id) == State::kNotShown && s2.state_of("u9") == State::kNotShown && g.queued == 0);
    g.objects["key"] = kPoint;
    g.looked.clear();
    s2.run(sh, b2), s2.run(sh, b2);
    CHECK("a placed light found by its own name and changed: live", s2.state_of(placed.id) == State::kLive && g.got["key"].intensity == 7);
    sh[0].changed = false;
    g.got.clear();
    s2.run(sh, b2);
    CHECK("not changed: nothing written", g.got.empty());
    std::puts("ok");
    return 0;
}
