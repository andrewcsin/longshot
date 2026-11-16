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
