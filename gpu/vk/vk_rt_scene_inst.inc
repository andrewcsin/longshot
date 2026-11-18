// Included by vk_rt_scene.cpp, inside its anonymous namespace, before scene_tlas: what the persistent instance store (vk_rt_inst.h) needs
// of the scene's own types (State, Note, Blas), which only that file sees. RX_VK_RT_PERSIST=check's comparison. Ours, not #727's.

/// A remembered model let go of for the kept set's bound (RX_VK_RT_KEEP_BOUND): its entry stays in the map, with no slot, until it is near again
constexpr uint32_t kDormant = 0xffffffffu;

/// The instance a kept note makes, as place() makes it (mask, custom index, flags without the opaque bit, reference), for the check's comparison
inst::Bytes inst_expected(const State& S, const Note& n, const float* m, uint64_t reference, bool shown) {
    VkAccelerationStructureInstanceKHR in{};
    std::memcpy(in.transform.matrix, m, 48);
    const auto material = S.geo_material.find(GeoHash{}(n.g));
    const auto tinted = n.object ? S.object_material.find(mix(GeoHash{}(n.g), n.object)) : S.object_material.end();
    in.instanceCustomIndex = tinted != S.object_material.end() ? tinted->second : material != S.geo_material.end() ? material->second.slot : 0;
    in.mask = n.late && n.mask == kOpaque ? (uint8_t)kLate : n.cascade && n.mask != kCutout ? (uint8_t)kBlocker : n.mask;
    if (in.mask == kBlocker && shown) in.mask = kCaster;
    in.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR | (n.ccw ? 0 : VK_GEOMETRY_INSTANCE_TRIANGLE_FRONT_COUNTERCLOCKWISE_BIT_KHR);
    in.accelerationStructureReference = reference;
    inst::Bytes b;
    std::memcpy(b.b.data(), &in, 64);
    return b;
}

/// The first field of a stored instance that is not what the rules give now, or null (the opaque bit of the flags is the bits' business: alone it is not compared)
const char* inst_field_differs(const inst::Bytes& a, const inst::Bytes& b) {
    if (std::memcmp(a.b.data(), b.b.data(), 48)) return "transform";
    uint32_t x, y;
    std::memcpy(&x, a.b.data() + 48, 4), std::memcpy(&y, b.b.data() + 48, 4);
    if ((x & 0xffffffu) != (y & 0xffffffu)) return "custom index";
    if ((x >> 24) != (y >> 24)) return "mask";
    if ((a.b[inst::kFlagsAt] & 3) != (b.b[inst::kFlagsAt] & 3)) return "flags";
    if (std::memcmp(a.b.data() + inst::kReferenceAt, b.b.data() + inst::kReferenceAt, 8)) return "reference";
    return nullptr;
}

/// RX_VK_RT_PERSIST=check, at the end of a frame's placing: what the store holds against what the rules say it should (the old loops' rules, run
/// over the kept sets without their side effects). A slot with no source, a source with no slot that nothing explains, a slot that differs in a
/// field, a slot hidden or not by the camera's draws against them. `own`: the frame's own placed instances (key, near cells)
void inst_check(State& S, uint64_t frame, const std::vector<std::pair<uint64_t, inst::Near>>& own, bool near_dedupe) {
    inst::Store& T = inst::store();
    uint32_t compared = 0;
    char text[400];
    const auto own_near = [&](const inst::Near& c) {
        for (const auto& o : own) {
            if (!near_dedupe) continue;
            if (std::llabs(o.second.cell[0] - c.cell[0]) > 1 || std::llabs(o.second.cell[1] - c.cell[1]) > 1 || std::llabs(o.second.cell[2] - c.cell[2]) > 1) continue;
            if (o.second.hrot == c.hrot || (o.second.gh == c.gh && inst::rot_close(o.second, c))) return true;
        }
        return false;
    };
    const auto own_key = [&](uint64_t key) {
        for (const auto& o : own)
            if (o.first == key) return true;
        return false;
    };
    std::unordered_set<size_t> gone(S.statics_gone.begin(), S.statics_gone.end());
    std::unordered_map<uint64_t, const Note*> statics;   // (non-terrain casters of the static shadow map, by the key keep_static gave them)
    for (size_t i = 0; i < S.statics.size(); i++) {
        const Note& n = S.statics[i];
        if (n.terrain || n.skinned || gone.count(i)) continue;
        uint64_t h = GeoHash{}(n.g);
        for (int k = 0; k < 12; k++) h = mix(h, (uint64_t)(int64_t)std::llround((double)n.m[k] * 1024.0));
        statics.emplace(h, &n);
    }
    const auto built = [&](const Geo& g) -> const Blas* {
        const auto b = S.blas.find(g);
        return b != S.blas.end() && b->second.as && b->second.built ? &b->second : nullptr;
    };
    for (uint32_t s = 0; s < T.high_water(); s++) {
        const inst::Kind kind = T.kind(s);
        if (kind == inst::kFree) continue;
        compared++;
        const uint64_t key = T.key_of(s);
        const Note* n = nullptr;
        bool shown = true;
        if (kind == inst::kStatic) {
            const auto f = statics.find(key);
            if (f != statics.end()) n = f->second;
        } else if (const auto f = S.remembered.find(key); f != S.remembered.end() && f->second.frames >= 8) {
            n = &f->second.n;
        }
        if (!n) {
            snprintf(text, sizeof text, "slot %u key %016llx (%s): no source: the %s it was made from is gone", s, (unsigned long long)key, kind == inst::kStatic ? "static" : "remembered",
                     kind == inst::kStatic ? "caster" : "model");
            inst::mismatch(inst::Why::kOrphan, text);
            continue;
        }
        const Blas* b = built(n->g);
        if (!b) {
            snprintf(text, sizeof text, "slot %u key %016llx (%s): its bottom level is gone or not built, the slot is live (%s)", s, (unsigned long long)key,
                     kind == inst::kStatic ? "static" : "remembered", T.urgent(s) ? "urgent: to be written" : "not urgent");
            inst::mismatch(inst::Why::kBottom, text);
            continue;
        }
        Note c = *n;
        if (kind == inst::kRemembered) c.cascade = true;
        else shown = b->shown;
        const inst::Bytes want = inst_expected(S, c, c.m, b->address, shown);
        if (const char* field = inst_field_differs(T.real(s), want); field && !T.urgent(s)) {
            uint32_t x, y;
            uint64_t ra, rb;
            std::memcpy(&x, T.real(s).b.data() + 48, 4), std::memcpy(&y, want.b.data() + 48, 4);
            std::memcpy(&ra, T.real(s).b.data() + inst::kReferenceAt, 8), std::memcpy(&rb, want.b.data() + inst::kReferenceAt, 8);
            snprintf(text, sizeof text, "slot %u key %016llx (%s): %s differs: custom index and mask %#x in the store, %#x by the rules, reference %#llx against %#llx", s,
                     (unsigned long long)key, kind == inst::kStatic ? "static" : "remembered", field, x, y, (unsigned long long)ra, (unsigned long long)rb);
            inst::mismatch(inst::Why::kField, text);
        }
        if (hrec::wanted() && !T.urgent(s)) {   // (the hit record of the slot against the one the old rules make now: a stale one is a wrong colour no picture shows)
            static const char* const names[52] = {"index (low)", "index (high)", "vertex (low)", "vertex (high)", "stride", "vertices", "prims", "base vertex", "flags (kind, indices, format)", "slot",
                                                  "matrix 0", "matrix 1", "matrix 2", "matrix 3", "matrix 4", "matrix 5", "program (low)", "program (high)", "xflags", "spare", "vertex colour (low)",
                                                  "vertex colour (high)", "vertex colour stride", "vertex colour vertices", "residual", "recipe flags", "stream formats", "slots 4 and 5", "stream 0 (low)",
                                                  "stream 0 (high)", "stream 1 (low)", "stream 1 (high)", "stream 2 (low)", "stream 2 (high)", "stream 3 (low)", "stream 3 (high)", "stream 0 stride",
                                                  "stream 1 stride", "stream 2 stride", "stream 3 stride", "stream 0 count", "stream 1 count", "stream 2 count", "stream 3 count", "texture slot 0",
                                                  "texture slot 1", "texture slot 2", "texture slot 3", "alpha slot", "alpha info", "alpha ref", "alpha descriptor"};
            static_assert(sizeof(rt_hitrec::Rec) == 52 * 4, "the names are the record's words");
            const uint8_t mask = T.real(s).b[inst::kMaskAt];
            const hrec::Draw d{c.tex_uv, c.g.ibuf, c.g.count, c.g.base_vertex, c.g.itype, c.skinned ? hrec::kSkinned : c.terrain ? hrec::kTerrain : hrec::kStatic,
                               c.c.format && c.c.format != kHoles && !c.skinned ? c.c.m : nullptr, census::colour_of(S.geo_material, S.slot_mean, GeoHash{}(c.g)), c.program, GeoHash{}(c.g), mask};
            rt_hitrec::Rec have, wanted = hrec::expected(d);
            if (hrec::row_of(s, &have)) {
                uint32_t a[52], b[52];
                std::memcpy(a, &have, sizeof a), std::memcpy(b, &wanted, sizeof b);
                int shown_fields = 0;
                for (int w = 0; w < 52; w++)
                    if (a[w] != b[w] && shown_fields++ < 4) {
                        snprintf(text, sizeof text, "slot %u key %016llx (%s): its hit record differs from the one the old rules make now in %s: stored %#x, now %#x (the record's kind %u, recipe state %u, residual %u)", s,
                                 (unsigned long long)key, kind == inst::kStatic ? "static" : "remembered", names[w], a[w], b[w], have.flags & 15u, have.rflags & 15u, have.resid);
                        inst::mismatch(inst::Why::kRecord, text);
                    }
            }
        }
        const bool should_hide = own_key(key) || own_near(T.cells(s));
        if (should_hide != T.hidden(s)) {
            snprintf(text, sizeof text, "slot %u key %016llx (%s): %s (last hidden in store frame %llu, this one %llu)", s, (unsigned long long)key,
                     kind == inst::kStatic ? "static" : "remembered",
                     should_hide ? "a camera instance stands at its place and it is not hidden" : "it is hidden and no camera instance stands at its place",
                     (unsigned long long)T.hidden_in(s), (unsigned long long)T.frame());
            inst::mismatch(should_hide ? inst::Why::kShown : inst::Why::kHidden, text);
        }
    }
    const auto missing = [&](uint64_t key, const Note& n, const char* what) {
        if (T.find(key) != inst::kNoSlot || !built(n.g)) return;
        const inst::Near nr = inst::near_of(GeoHash{}(n.g), n.m);
        if (own_key(key) || own_near(nr) || T.near_dup(nr)) return;   // (the old rules leave it out: a camera instance or a stored one is at its place)
        if (!T.room()) {   // (the frame's rows are all taken: this one is made the next frame, as the old loops would have placed it this one)
            inst::check_deferred(1);
            return;
        }
        snprintf(text, sizeof text, "%s key %016llx has no slot, and the old rules would place it (program %016llx, %d indices; no camera instance or stored one stands at its place, "
                 "%u rows free)", what, (unsigned long long)key, (unsigned long long)n.program, n.g.count, T.room());
        inst::mismatch(inst::Why::kMissing, text);
    };
    for (const auto& [key, n] : statics) missing(key, *n, "static");
    for (const auto& [key, r] : S.remembered)
        if (r.frames >= 8 && r.seen != frame && r.inst != kDormant) missing(key, r.n, "remembered");
    inst::check_done(compared);
}

// ---- the store's hard bounds (rt_inst_bound.h) ----------------------------------------------------------------------------------------------------
/// The limits: RX_VK_RT_INST_BOUND=0 turns every one off; RX_VK_RT_INST_MAX=<n> remembered slots at most (0: no cap), RX_VK_RT_INST_AGE=<ticks> the age past which a slot is let go (0: none); the
/// fractions of the budget, the video memory and the tables are rt_inst_bound.h's
const inst::bound::Limits& inst_limits() {
    static const inst::bound::Limits L = [] {
        inst::bound::Limits l;
        l.near_m = static_cast<float>(std::clamp(env_int("RX_VK_RT_KEEP_NEAR", 80), 0, 100000));   // (ours, not #727's: remembered casters within this many metres of the camera are never let go for the memory)
        const char* e = getenv("RX_VK_RT_INST_MAX");
        if (e && *e) l.max_slots = (uint32_t)std::max(atoi(e), 0);
        e = getenv("RX_VK_RT_INST_AGE");
        if (e && *e) l.max_age = (uint64_t)std::max(atoll(e), 0ll);
        // (the store's video-memory rule lets go of REMEMBERED casters: where a Market run sat at 87 to 94 % all the time it fired constantly (2,960 slots in an interval) and the owner lost shadows. RX_VK_RT_VRAM_HIGH (percent, 93) and _LOW (89))
        l.vram_high = std::clamp(atoi(getenv("RX_VK_RT_VRAM_HIGH") ? getenv("RX_VK_RT_VRAM_HIGH") : "93"), 50, 99) / 100.0;
        l.vram_low = std::clamp(atoi(getenv("RX_VK_RT_VRAM_LOW") ? getenv("RX_VK_RT_VRAM_LOW") : "89"), 40, 98) / 100.0;
        if (const char* off = getenv("RX_VK_RT_INST_BOUND"); off && *off && atoi(off) == 0) l.max_slots = 0, l.max_age = 0, l.blas_high = l.vram_high = l.table_high = 1e9;
        e = getenv("RX_VK_RT_PRELOAD_MAX");
        if (e && *e) l.max_preload = (uint32_t)std::max(atoi(e), 0);
        if (!l.max_slots) l.max_slots = 0x7fffffffu;
        if (!l.max_age) l.max_age = ~0ull >> 1;
        logf("vk: rt inst: the store's bounds: at most %u remembered slots, none left undrawn for %llu ticks, the least recently drawn let go over %.0f %% of the bottom levels' budget, %.0f %% of the video memory the "
             "driver allows or %.0f %% of the bindless table or the residuals' (RX_VK_RT_INST_MAX, RX_VK_RT_INST_AGE, RX_VK_RT_INST_BOUND=0 for none)",
             l.max_slots, (unsigned long long)l.max_age, l.blas_high * 100.0, l.vram_high * 100.0, l.table_high * 100.0);
        return l;
    }();
    return L;
}

/// keepall=1: every model now remembered (the camera has drawn it for 8 frames) is marked as the preload set (it is not aged, not sent dormant for the distance, has its own cap and is let go first for the memory);
/// keepall=0: they are put back among the ordinary ones. The capture will mark what it sees the same way, by key. Returns how many are marked
uint32_t preload_mark(State& S, bool on) {
    uint32_t n = 0;
    for (auto& kv : S.remembered) {
        Remembered& r = kv.second;
        if (r.frames < 8) continue;
        r.preload = on;
        if (on && r.inst == kDormant) r.inst = 0, inst::store().pending.push_back(kv.first);   // (a dormant one wakes: the preload set is not sent away by the distance)
        n++;
    }
    S.preloaded = on ? n : 0;
    static std::atomic<int> told{0};
    if (told++ < 40)
        logf("vk: rt inst: keepall=%d: %u remembered models %s the preload set (its cap %u; %u remembered in all, the ordinary cap %u)", on ? 1 : 0, n, on ? "marked as" : "put back from", inst_limits().max_preload,
             inst::store().live_of(inst::kRemembered), inst_limits().max_slots);
    return n;
}

/// (ours, not #727's) Every 64 presents, with the store or without it: over `RX_VK_RT_IDLE_FREE_AT` (88 %) of what the driver allows, the bottom levels that NOTHING refers to are freed at once, the oldest first, down to 3 points under it. Nothing
/// refers to a bottom level that no store slot pins and that no remembered copy, no static shadow map caster, no carried draw, no late draw and no note of this frame names by its geometry; a bottom level any of those names is a caster in use (its shadow
/// is somebody's) and stays whatever the memory: counted as spared. The bottom levels are about 3 % of the memory in use (the Market: 300 to 400 MB of 12 GB), so this cannot bring the memory under a bound by itself; it takes the orphans a street left behind
/// out of the 300 frames RX_VK_RT_KEEP gives them. No build is ever held back: a caster the rays need this frame is built
/// (ours, not #727's) A geometry our passes freed: remembered (bounded) so that a build of it later is counted as a thrash
void note_freed(State& S, const Geo& g, uint64_t now) {
    if (S.freed_at.size() > 200000) S.freed_at.clear();
    S.freed_at[g] = now, S.tot_freed_by_us++;
}

/// (ours, not #727's) The bottom levels nothing refers to: not a remembered copy's, a static shadow caster's, a carried, late or noted draw's geometry, not pinned by an instance, not used for 2 frames, not built or queued this frame. A caster the rays need is never in it
void blas_orphans(State& S, uint64_t now, uint64_t keep, std::vector<std::pair<uint64_t, Geo>>& orphans, uint64_t& spared, uint64_t& spared_bytes) {
    std::unordered_set<Geo, GeoHash> referred;
    for (const auto& kv : S.remembered) referred.insert(kv.second.n.g);
    for (const Note& x : S.statics) referred.insert(x.g);
    for (const Note& x : S.carried) referred.insert(x.g);
    for (const Note& x : S.late) referred.insert(x.g);
    for (const Note& x : S.notes) referred.insert(x.g);
    for (const auto& kv : S.blas) {
        if (!kv.second.as || now - kv.second.used <= keep || inst::store().pinned(&kv.second)) continue;
        if (referred.count(kv.first) || kv.second.built == now || kv.second.queued == now) spared++, spared_bytes += kv.second.bytes;
        else orphans.push_back({kv.second.used, kv.first});
    }
    std::sort(orphans.begin(), orphans.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
}

/// (ours, not #727's) warpfree=0|1, RX_VK_RT_WARP_FREE (default OFF since full6: 528 freed after loading screens, 474 built again, 249 within 1800 frames): RX_VK_RT_WARP_WAIT frames (120) after the camera jumped (a warp from a dungeon: the old area's remembered models are let go, and their bottom levels are nothing's now) every bottom level nothing refers to is freed, whatever the video
/// memory says: the new area's are being built at that moment, and the watchdog closes the game at 90 %. Counted in the memory line
void warp_free_pass(State& S, uint64_t now) {
    static const bool env = env_int("RX_VK_RT_WARP_FREE", 0) != 0;
    const int word = casters::warpfree_word();
    static const uint64_t wait = static_cast<uint64_t>(std::clamp(env_int("RX_VK_RT_WARP_WAIT", 120), 3, 3600));   // (frames after the loading screen: what the new area draws first is used since it, and kept below)
    if (!S.warp_pending || now < S.warp_frame + wait) return;
    S.warp_pending = false;
    if (!(word >= 0 ? word != 0 : env)) return;
    std::vector<std::pair<uint64_t, Geo>> orphans;
    uint64_t spared = 0, spared_bytes = 0;
    blas_orphans(S, now, now - S.warp_frame, orphans, spared, spared_bytes);   // (what was used since the loading screen is the new area's)
    uint64_t freed = 0, n = 0;
    for (const auto& [u, geo] : orphans) {
        const auto it = S.blas.find(geo);
        if (it == S.blas.end()) continue;
        freed += it->second.bytes, n++;
        note_freed(S, geo, now);
        drop_blas(S, it->second);
        S.blas.erase(it);
        S.st_evicted++;
    }
    S.st_warp_freed += n, S.st_warp_bytes += freed;
    uint64_t used = 0, allowed = 0;
    const bool have = vram_usage(&used, &allowed) && allowed;
    logf("vk: rt scene: the camera jumped: %llu bottom levels nothing refers to freed (%llu MB), %llu in use by a caster, a remembered copy or a note spared (%llu MB); the video memory is %.1f %% now (warpfree=0 leaves them to the over-%d %% rule)", (unsigned long long)n, (unsigned long long)(freed >> 20),
         (unsigned long long)spared, (unsigned long long)(spared_bytes >> 20), have ? 100.0 * static_cast<double>(used) / static_cast<double>(allowed) : 0.0, 88);
}

void vram_idle_pass(State& S, uint64_t now) {
    uint64_t used = 0, allowed = 0;
    if (!vram_usage(&used, &allowed) || !allowed) return void(S.vram_hot = false);
    static const double at = std::clamp(env_int("RX_VK_RT_IDLE_FREE_AT", 88), 50, 99) / 100.0;
    const double low = at - 0.03;
    S.vram_hot = static_cast<double>(used) > at * static_cast<double>(allowed);
    if (!S.vram_hot) return;
    const int64_t need = static_cast<int64_t>(used) - static_cast<int64_t>(low * static_cast<double>(allowed));
    std::vector<std::pair<uint64_t, Geo>> orphans;
    uint64_t spared = 0, spared_bytes = 0;
    static const uint64_t keep_env = static_cast<uint64_t>(std::clamp(env_int("RX_VK_RT_IDLE_KEEP", 600), 2, 100000));
    blas_orphans(S, now, casters::idlekeep_word() >= 0 ? std::max<uint64_t>(2, static_cast<uint64_t>(casters::idlekeep_word())) : keep_env, orphans, spared, spared_bytes);
    S.st_idle_spared += spared, S.st_idle_spared_bytes += spared_bytes;
    int64_t freed = 0;
    for (const auto& [u, geo] : orphans) {
        if (freed >= need) break;
        const auto it = S.blas.find(geo);
        if (it == S.blas.end()) continue;
        freed += static_cast<int64_t>(it->second.bytes);
        note_freed(S, geo, now);
        S.st_idle_bytes += it->second.bytes, S.st_idle_freed++, S.st_idle_bytes_seen += it->second.bytes, S.st_idle_freed_seen++;
        drop_blas(S, it->second);
        S.blas.erase(it);
        S.st_evicted++;
    }
    static std::atomic<int> told{0};
    if (S.st_idle_freed && told++ < 12)
        logf("vk: rt scene: the video memory is over %.0f %% of what the driver allows (%llu of %llu MB): bottom levels nothing refers to freed, the oldest first (%llu so far, %llu MB); %llu idle ones that a kept caster, a remembered copy or a note refers to were spared (%llu MB); the bottom levels are %llu MB in all",
             at * 100.0, (unsigned long long)(used >> 20), (unsigned long long)(allowed >> 20), (unsigned long long)S.st_idle_freed, (unsigned long long)(S.st_idle_bytes >> 20), (unsigned long long)spared, (unsigned long long)(spared_bytes >> 20),
             (unsigned long long)(S.blas_bytes >> 20));
}

/// (ours, not #727's) Every 600 presents: what our parts hold of the video memory, counted at their allocation sites (rt_memory_by_file: the files vk_rt_*.cpp), by kind, against what the driver counts in all. The bottom levels are the scene's own number
void memory_report(State& S) {
    uint64_t used = 0, allowed = 0;
    const bool have = vram_usage(&used, &allowed) && allowed;
    uint64_t kinds[9] = {};
    static const char* const names[9] = {"the scene's arenas, top level and tables (vk_rt_scene)", "the path mode's images and histories (vk_rt_path, pd)", "the denoiser (vk_rt_nrd)", "the guides (vk_rt_guides)",
                                         "global illumination (vk_rt_gi, gi_hit)", "reflections (vk_rt_refl, refl_buf)", "the hit tables and bindless table (vk_rt_hit*, alphax, bindless)", "the sun mask and the lights (vk_rt_mask, lights, lamps, di, show)", "the rest"};
    uint64_t all = 0;
    for (const auto& [file, bytes] : rt_memory_by_file()) {
        all += bytes;
        const auto has = [&](const char* w) { return file.find(w) != std::string::npos; };
        kinds[has("vk_rt_scene") ? 0 : has("vk_rt_path") || has("vk_rt_pd") ? 1 : has("vk_rt_nrd") ? 2 : has("vk_rt_guides") ? 3 : has("vk_rt_gi") ? 4 : has("vk_rt_refl") ? 5
              : has("vk_rt_hit") || has("vk_rt_alphax") || has("vk_rt_bindless") ? 6 : has("vk_rt_mask") || has("vk_rt_lights") || has("vk_rt_lamps") || has("vk_rt_di") || has("vk_rt_show") ? 7 : 8] += bytes;
    }
    std::string parts;
    for (int i = 0; i < 9; i++) {
        if (!kinds[i]) continue;
        char one[200];
        std::snprintf(one, sizeof one, "%s%s %llu MB", parts.empty() ? "" : "; ", names[i], (unsigned long long)(kinds[i] >> 20));
        parts += one;
    }
    logf("vk: rt memory: ours %llu MB counted at our allocation sites, of the driver's %llu of %llu MB in use (%.1f %%): the bottom levels %llu MB (inside the scene's number when the scene made them); %s; idle bottom levels freed over the bound since the last line: %llu (%llu MB), "
         "%llu idle ones spared as in use (%llu MB); the video memory is %s %.0f %% now; freed after a camera jump %llu bottom levels (%llu MB, warpfree=0|1)",
         (unsigned long long)(all >> 20), (unsigned long long)(have ? used >> 20 : 0), (unsigned long long)(have ? allowed >> 20 : 0), have ? 100.0 * (double)used / (double)allowed : 0.0, (unsigned long long)(S.blas_bytes >> 20),
         parts.empty() ? "nothing counted" : parts.c_str(), (unsigned long long)S.st_idle_freed_seen, (unsigned long long)(S.st_idle_bytes_seen >> 20), (unsigned long long)S.st_idle_spared, (unsigned long long)(S.st_idle_spared_bytes >> 20),
         S.vram_hot ? "over" : "under", 88.0, (unsigned long long)S.st_warp_freed, (unsigned long long)(S.st_warp_bytes >> 20));
    {   // (ours, not #727's: the scene's own number by part, from the sizes it holds: the bottom levels of the draws it keeps, of the swaying and mesh draws it captures, each arena, the top level and the scratch; the rest is the instance buffers, the tables and what these sizes do not name)
        uint64_t mesh_blas = 0, mesh_n = 0;
        for (const auto& kv : S.meshes)
            if (kv.second.b.as) mesh_blas += kv.second.b.bytes, mesh_n++;
        const uint64_t named = S.blas_bytes + mesh_blas + S.arena_bytes + S.mesh_arena_bytes + S.omm_arena_bytes + S.omm_scratch_bytes + S.leaf_arena_bytes + S.xfb_bytes + S.pool_bytes + S.scratch_bytes + S.tlas_bytes + S.tlas_scratch;
        logf("vk: rt memory: the scene's %llu MB by part: bottom levels of the kept draws %llu MB (%zu entries), of the %llu captured swaying and mesh draws %llu MB, the skinned draws' vertices %llu MB, the mesh arena %llu MB, the static shadow map's pool %llu MB, the transform-feedback arena %llu MB, the leaves' arena %llu MB, the cut-outs' arenas %llu MB, the build scratch %llu MB, the top level %llu MB, not named by these sizes %lld MB (the instance buffers, the tables)",
             (unsigned long long)(kinds[0] >> 20), (unsigned long long)(S.blas_bytes >> 20), S.blas.size(), (unsigned long long)mesh_n, (unsigned long long)(mesh_blas >> 20), (unsigned long long)(S.arena_bytes >> 20), (unsigned long long)(S.mesh_arena_bytes >> 20), (unsigned long long)(S.pool_bytes >> 20),
             (unsigned long long)(S.xfb_bytes >> 20), (unsigned long long)(S.leaf_arena_bytes >> 20), (unsigned long long)((S.omm_arena_bytes + S.omm_scratch_bytes) >> 20), (unsigned long long)(S.scratch_bytes >> 20), (unsigned long long)((S.tlas_bytes + S.tlas_scratch) >> 20),
             static_cast<long long>((static_cast<int64_t>(kinds[0]) - static_cast<int64_t>(named)) >> 20));
    }
    // (what holds the driver's number, by kind, from VMA's own counts and the image pools': the driver's count = the image pools' blocks + the buffers' blocks + what the driver holds outside VMA (pipelines' code, FSR's own memory, sparse texture chunks, its tables). Ours (above) is inside the buffers' and the pools')
    if (have) {
        const VmaSplit v = vma_memory_split();
        const uint64_t images = v.pool_blocks[0] + v.pool_blocks[1] + v.pool_blocks[2];
        const uint64_t image_alloc = v.pool_allocations[0] + v.pool_allocations[1] + v.pool_allocations[2];
        const uint64_t buffers_blocks = v.blocks > images ? v.blocks - images : 0, buffers = v.allocations > image_alloc ? v.allocations - image_alloc : 0;
        const int64_t outside = static_cast<int64_t>(v.used) - static_cast<int64_t>(v.blocks);
        size_t cloth_made = 0, cloth_let_go = 0;
        const size_t pipes = vk_graphics_pipelines_made(&cloth_made, &cloth_let_go);
        logf("vk: rt memory: the driver's %llu MB = textures' blocks %llu MB (%llu in use), render targets' blocks %llu MB (%llu in use), other images' blocks %llu MB (%llu in use), buffers' blocks %llu MB (%llu in use: ours %llu MB counted at our sites, the rest the mirrors, the capture buffers, uploads), "
             "held outside VMA %lld MB (the graphics pipelines' code, %zu alive of which %zu the cloth's capture and %zu more built into the cache and let go at once; FSR's own memory; the sparse texture chunks, %lld alive of 64 MB at least each; the driver's tables); free in VMA's blocks %llu MB",
             (unsigned long long)(v.used >> 20), (unsigned long long)(v.pool_blocks[0] >> 20), (unsigned long long)(v.pool_allocations[0] >> 20), (unsigned long long)(v.pool_blocks[1] >> 20), (unsigned long long)(v.pool_allocations[1] >> 20),
             (unsigned long long)(v.pool_blocks[2] >> 20), (unsigned long long)(v.pool_allocations[2] >> 20), (unsigned long long)(buffers_blocks >> 20), (unsigned long long)(buffers >> 20), (unsigned long long)(all >> 20), static_cast<long long>(outside >> 20),
             pipes, cloth_made, cloth_let_go, static_cast<long long>(vk_sparse_chunks_alive()), (unsigned long long)((v.blocks - std::min(v.blocks, v.allocations)) >> 20));
    }
    {
        uint64_t passes = 0, excess = 0;
        rt_vram_line_stats(&passes, &excess);
        logf("vk: rt memory: the textures' squeeze line is the replay's %d %% of what the driver allows, lowered in this mode to RX_VK_RT_VRAM_LINE 86 %% (vramline=<pct>, 0 the replay's): %llu passes asked for by the lower line alone since the start, %llu MB over it in all", 97, (unsigned long long)passes, (unsigned long long)excess);
    }
    {
        uint64_t asked = 0, changed = 0;
        rt_room_stats(&asked, &changed);
        logf("vk: rt memory: the squeeze's room test (roomrule=0|1, RX_VK_RT_ROOM_RULE, off): counted over the image pools' free space alone in %llu passes, which changed the answer (room, and not squeezed, by the replay's own count: our buffers' free space) %llu times", (unsigned long long)asked, (unsigned long long)changed);
    }
    {
        const blas_compact::Counters& cc = S.compactor.counters;
        logf("vk: rt memory: bottom-level compaction (blascompact=0|1, RX_VK_RT_BLAS_COMPACT, off): %s; %llu structures registered, %llu sizes asked, %llu copies recorded, %llu compacted, %llu MB saved; skipped: %llu not smaller by enough, %llu size never returned, %llu let go while pending, %llu word switched off, %llu rebuilt while pending, %llu no room, %llu size 0; %zu pending, %u query slots in use, %u in quarantine",
             S.compactor.enabled() ? "ON" : "off", (unsigned long long)cc.added, (unsigned long long)cc.queried, (unsigned long long)cc.copies, (unsigned long long)cc.compacted, (unsigned long long)(cc.saved >> 20),
             (unsigned long long)cc.skipped[0], (unsigned long long)cc.skipped[1], (unsigned long long)cc.skipped[2], (unsigned long long)cc.skipped[3], (unsigned long long)cc.skipped[4], (unsigned long long)cc.skipped[5], (unsigned long long)cc.skipped[6],
             S.compactor.pending(), S.compactor.slots_in_use(), S.compactor.slots_quarantined());
    }
    S.st_idle_spared = S.st_idle_spared_bytes = 0;
}

/// Every 64 presents (scene_present): remembered models let go where an age, the cap, the bottom levels' budget, the video memory or a table the records keep in use says. The slot is released, the model is
/// taken out of the map of remembered ones (it comes again only when the camera draws it for 8 frames) and its bottom level dropped when nothing holds it or draws it
void inst_bound_pass(State& S, uint64_t now, uint64_t budget) {
    if (!inst::active()) return;
    inst::Store& T = inst::store();
    uint64_t used = 0, allowed = 0;
    inst::bound::Pressure p;
    p.remembered = T.live_of(inst::kRemembered);
    {   // (the preload set's size: the marked entries that hold a slot)
        uint32_t pre = 0;
        for (const auto& kv : S.remembered) pre += kv.second.preload && kv.second.inst && kv.second.inst != kDormant;
        S.preloaded = pre;
        p.preloaded = pre;
    }
    p.blas_bytes = S.blas_bytes, p.blas_budget = budget;
    if (vram_usage(&used, &allowed)) p.vram_used = used, p.vram_allowed = allowed;
    const bindless::Stats bs = bindless::stats(now);
    const hrec::Residuals rs = hrec::residuals_state(now);
    p.bindless_held = bs.held_by_records, p.bindless_capacity = bindless::capacity();
    p.resid_held = rs.held_by_records, p.resid_capacity = rs.capacity;
    p.table_starved = bs.full + rs.refused > S.tables_refused_seen;   // (a table said no since the last pass)
    S.tables_refused_seen = bs.full + rs.refused;
    const bool was_fired = S.table_guard.fired;
    p.table_blocked = !S.table_guard.allowed(inst_limits(), T.tick(), p.resid_held, p.bindless_held);
    if (p.table_blocked && was_fired)
        logf("vk: rt inst: bounds: the tables are held by what the camera draws, not by kept records: letting some go did not lower them (the residuals' %u of %u, the bindless table's %u of %u held by records alone); "
             "the table rule is silent for %llu ticks", p.resid_held, p.resid_capacity, p.bindless_held, p.bindless_capacity, (unsigned long long)inst_limits().table_pause);
    std::vector<std::pair<uint32_t, uint64_t>> slots;
    T.slots_of(inst::kRemembered, slots);
    std::vector<inst::bound::Cand> cands;
    cands.reserve(slots.size());
    for (const auto& [slot, drawn] : slots) {
        uint64_t bytes = 0;
        bool pre = false;
        if (const auto r = S.remembered.find(T.key_of(slot)); r != S.remembered.end()) {
            pre = r->second.preload;
            if (const auto b = S.blas.find(r->second.n.g); b != S.blas.end() && b->second.as) bytes = b->second.bytes / std::max<uint32_t>(1, T.slots_on(&b->second));
        }
        float dist = 1e9f;
        if (S.cam.valid)
            if (const auto r = S.remembered.find(T.key_of(slot)); r != S.remembered.end()) {
                float d2 = 0;
                for (int i = 0; i < 3; i++) d2 += (r->second.n.m[i * 4 + 3] - S.cam.eye[i]) * (r->second.n.m[i * 4 + 3] - S.cam.eye[i]);
                dist = std::sqrt(d2);
            }
        cands.push_back({slot, T.tick() - drawn, bytes, pre, dist});
    }
    const inst::bound::Pick pick = inst::bound::victims(inst_limits(), p, std::move(cands));
    if (pick.by[inst::bound::kTable]) S.table_guard.fire(p.resid_held, p.bindless_held);
    for (const uint32_t slot : pick.slots) {
        Geo g{};
        bool known = false;
        if (const auto r = S.remembered.find(T.key_of(slot)); r != S.remembered.end()) g = r->second.n.g, known = true, S.remembered.erase(r);   // (a preloaded one too: it comes again when the camera draws it for 8 frames)
        T.release(slot);
        if (!known) continue;
        const auto b = S.blas.find(g);
        if (b != S.blas.end() && !T.pinned(&b->second) && now - b->second.used > 2) {
            drop_blas(S, b->second);
            S.blas.erase(b);
            S.st_evicted++;
        }
    }
    for (int i = 0; i < inst::bound::kReasons; i++) S.st_bound[i] += pick.by[i];
    S.st_near_spared += pick.near_spared, S.tot_near_spared += pick.near_spared;
    if (pick.by[inst::bound::kBlas] || pick.by[inst::bound::kVram]) S.bound_hold = T.tick() + 300;   // (no remembered model takes a slot for 300 ticks: it would be built again at once)
    static std::atomic<int> told{0};
    if (!pick.slots.empty() && told++ < 40)
        logf("vk: rt inst: bounds: %zu remembered slots let go (%u too old, %u over the cap, %u for the bottom levels, %u for the video memory, %u for a table the records alone hold), freeing about %llu MB; "
             "%u remembered slots left, bottom levels %llu of %llu MB, video memory %llu of %llu MB",
             pick.slots.size(), pick.by[0], pick.by[1], pick.by[2], pick.by[3], pick.by[4], (unsigned long long)(pick.freed >> 20), T.live_of(inst::kRemembered), (unsigned long long)(S.blas_bytes >> 20),
             (unsigned long long)(budget >> 20), (unsigned long long)(p.vram_used >> 20), (unsigned long long)(p.vram_allowed >> 20));
}

/// Every 600 presents: one line that shows the growth in a minute, and a WARNING where the bottom levels pass 90 % of their budget or the video memory 90 % of what is allowed
void inst_bound_report(State& S, uint64_t now) {
    uint64_t used = 0, allowed = 0;
    const bool vram = vram_usage(&used, &allowed) && allowed;
    uint32_t built = 0, held_by_nothing = 0;
    const inst::Store& T = inst::store();
    for (const auto& kv : S.blas) {
        if (!kv.second.as) continue;
        built++;
        if (!T.pinned(&kv.second) && now - kv.second.used > 2) held_by_nothing++;
    }
    const bindless::Stats bs = bindless::stats(now);
    const hrec::Residuals rs = hrec::residuals_state(now);
    logf("vk: rt scene bound: the bindless table %u of %u slots in use (%u held by kept records alone), the residuals' table %u of %u entries given out (%u held within 2 frames, %u of them by kept records alone); "
         "refused for room since the start: %llu slots, %llu entries", bs.used, bindless::capacity(), bs.held_by_records, rs.entries, rs.capacity, rs.held, rs.held_by_records, (unsigned long long)bs.full,
         (unsigned long long)rs.refused);
    logf("vk: rt scene bound: %u stored slots (%u static shadow map casters, %u remembered models; the oldest remembered was drawn %llu ticks ago), bottom levels %zu entries, %u built, %llu of %llu MB, %u pinned by "
         "slots, %u held by nothing (idle, not yet let go); video memory %llu of %llu MB allowed; let go by the bounds since the last line: %llu too old, %llu over the cap, %llu for the bottom levels, "
         "%llu for the video memory, %llu for a table", T.live(), T.live_of(inst::kStatic), T.live_of(inst::kRemembered), (unsigned long long)T.oldest_age(inst::kRemembered), S.blas.size(), built,
         (unsigned long long)(S.blas_bytes >> 20), (unsigned long long)(S.blas_budget >> 20), T.pins(), held_by_nothing, (unsigned long long)(used >> 20), (unsigned long long)(allowed >> 20),
         (unsigned long long)S.st_bound[0], (unsigned long long)S.st_bound[1], (unsigned long long)S.st_bound[2], (unsigned long long)S.st_bound[3], (unsigned long long)S.st_bound[4]);
    for (int i = 0; i < inst::bound::kReasons; i++) S.tot_bound[i] += S.st_bound[i];
    logf("vk: rt scene: the swaying cloth's captures: %zu entries alive (%u of %u mesh slots in use, %zu given back and waiting); this line: %llu given up as unseen past RX_VK_RT_CLOTH_KEEP, %llu given up for room, %llu piece swaps under one key (clothkey=1 separates them by their index stream), %llu captures REFUSED for want of a slot (must stay 0: the run before had 11 of 52 draws a frame refused); since the start: %llu expired, %llu for room, %llu swaps, %llu refused",
         S.cloth_mesh_keys.size(), S.mesh_pool.in_use(), S.mesh_pool.capacity, S.mesh_pool.freed.size(), (unsigned long long)S.st_cloth_expired, (unsigned long long)S.st_cloth_evicted, (unsigned long long)S.st_cloth_swapped, (unsigned long long)S.st_noslot,
         (unsigned long long)S.tot_cloth_expired, (unsigned long long)S.tot_cloth_evicted, (unsigned long long)S.tot_cloth_swapped, (unsigned long long)S.tot_noslot);
    S.st_cloth_expired = S.st_cloth_evicted = S.st_cloth_swapped = S.st_noslot = 0;
    logf("vk: rt scene: the order of giving up under memory pressure, with what each step took since the start: 1 bottom levels nothing refers to (over RX_VK_RT_IDLE_FREE_AT 88 %%, after a loading screen): %llu idle, %llu after a loading screen; 2 the textures' squeeze line (RX_VK_RT_VRAM_LINE 86 %%, the replay's own rule); "
         "3 the FAR remembered casters, the farthest first (over RX_VK_RT_VRAM_HIGH %u %%): %llu, and %llu casters within RX_VK_RT_KEEP_NEAR %.0f m spared this interval (%llu since the start); a caster near the camera is never given up for memory",
         (unsigned long long)S.st_idle_freed_seen, (unsigned long long)S.st_warp_freed, static_cast<unsigned>(inst_limits().vram_high * 100.0 + 0.5), (unsigned long long)S.tot_bound[inst::bound::kVram], (unsigned long long)S.st_near_spared, static_cast<double>(inst_limits().near_m), (unsigned long long)S.tot_near_spared);
    S.st_near_spared = 0;
    logf("vk: rt scene: shadow casters (remembered copies) taken away since the start, by rule and its switch: too old %llu (RX_VK_RT_INST_AGE: the store's age bound, 9000 ticks; not RX_VK_RT_KEEP, which ages the bottom levels of no slot), over the cap %llu (the store's cap), for the bottom levels' budget %llu, for the video memory %llu (RX_VK_RT_VRAM_HIGH, 93 %%), for a table %llu; "
         "replaced by a level of detail %llu (keptswap, off unless 1 or 2); the game's replacement %llu (keptgone, off unless 1); the swaying cloth's copies %llu (cloth=0 keeps them: the draw is captured each frame instead); "
         "bottom levels nothing refers to freed, not casters: %llu idle (unused for RX_VK_RT_IDLE_KEEP 600 frames, idlekeep=<n>), %llu after a loading screen (warpfree), and built again after we freed them: %llu (%llu within 1800 frames: a thrash; since the last line %llu, %llu); "
         "pre-pass hulls of cut-out objects left out of the rays %llu placements in all (one a frame each), %llu this line, of %zu different geometries (hulls=0, RX_VK_RT_HULLS); cascade mesh draws whose cut was not baked made blockers %llu in all, %llu this line (cascut=0, RX_VK_RT_CASCADE_CUT); bottom levels a kept caster or a draw refers to freed for the bottom levels' budget (only past a quarter over it; budgetkeep=0, RX_VK_RT_BUDGET_KEEP): %llu in all, %llu this line, and %llu with nothing referring to them; camera jumps of 30 m with no loading screen: remembered models kept %llu times (%llu models; jumpclear=1 lets them go as before), cleared %llu times; unseen swaying draws placed from their last capture %llu this line (on by default, RX_VK_RT_CLOTH_KEEP 3600 frames; clothkeep=0 turns it off), and swaying draws with no capture of their own whose rest shape stayed %llu", (unsigned long long)S.tot_bound[0], (unsigned long long)S.tot_bound[1], (unsigned long long)S.tot_bound[2], (unsigned long long)S.tot_bound[3],
         (unsigned long long)S.tot_bound[4], (unsigned long long)S.tot_swap, (unsigned long long)S.tot_gone, (unsigned long long)S.tot_cloth_copies, (unsigned long long)S.st_idle_freed_seen, (unsigned long long)S.st_warp_freed, (unsigned long long)S.tot_thrash, (unsigned long long)S.tot_thrash_quick, (unsigned long long)S.st_thrash, (unsigned long long)S.st_thrash_quick,
         (unsigned long long)S.tot_hull, (unsigned long long)S.st_hull, S.hull_geos.size(), (unsigned long long)S.tot_cas_cut, (unsigned long long)S.st_cas_cut,
         (unsigned long long)S.tot_budget_referred, (unsigned long long)S.st_budget_referred, (unsigned long long)S.st_budget_orphans,
         (unsigned long long)S.st_jump_kept, (unsigned long long)S.tot_jump_kept, (unsigned long long)S.st_jump_cleared, (unsigned long long)S.st_cloth_kept, (unsigned long long)S.st_cloth_rest_kept);
    S.st_budget_referred = S.st_budget_orphans = S.st_hull = S.st_cas_cut = 0;
    S.st_thrash = S.st_thrash_quick = S.st_jump_kept = S.st_jump_cleared = S.st_cloth_kept = S.st_cloth_rest_kept = 0;
    logf("vk: rt scene: window panes: %llu lit draws of window programs taken as ordinary camera instances (%llu carried to the next frame: the top level was built; since the start %llu, %llu carried), %llu of their geometries already had the pre-pass's instance (%llu); glassintake=0 leaves them to the pre-pass. "
         "Cut-outs given by a lit draw to instances the pre-pass made solid: %llu (%llu in all), lit cut-out draws whose geometry had no note this frame %llu, and whose notes were cut-outs already %llu; preupgrade=0 turns it off",
         (unsigned long long)S.st_pane, (unsigned long long)S.st_pane_late, (unsigned long long)S.tot_pane, (unsigned long long)S.tot_pane_late, (unsigned long long)S.st_pane_had, (unsigned long long)S.tot_pane_had, (unsigned long long)S.st_upgraded, (unsigned long long)S.tot_upgraded,
         (unsigned long long)S.st_upgrade_misses, (unsigned long long)S.st_upgrade_already);
    S.st_pane = S.st_pane_late = S.st_pane_had = S.st_upgraded = S.st_upgrade_misses = S.st_upgrade_already = 0;
    std::memset(S.st_bound, 0, sizeof S.st_bound);
    const bool blas_hot = S.blas_budget && (double)S.blas_bytes > 0.9 * (double)S.blas_budget, vram_hot = vram && (double)used > 0.9 * (double)allowed;
    if ((blas_hot || vram_hot) && now - S.bound_warned >= 600) {
        S.bound_warned = now;
        if (blas_hot)
            logf("vk: rt scene: WARNING: the bottom levels use %llu MB, over 90 %% of their budget (%llu MB): the store lets the least recently drawn kept models go", (unsigned long long)(S.blas_bytes >> 20),
                 (unsigned long long)(S.blas_budget >> 20));
        if (vram_hot)
            logf("vk: rt scene: WARNING: video memory is %llu of %llu MB allowed, over 90 %%: past it the machine may stop responding; the store lets kept models go at 93 %% (RX_VK_RT_VRAM_HIGH)", (unsigned long long)(used >> 20),
                 (unsigned long long)(allowed >> 20));
    }
}
