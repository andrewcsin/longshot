/* ---- aim (OoT, longshot): included by control.c after control_radar.inc.
   Where the player is aiming, in the game's own collision: a ray from the gameplay camera through a point of the picture (the centre
   by default, where the first-person reticle sits) or between two given places, cast with the game's own ray query at Link's next
   update (hos_main.c oot_aim_cast: f_80e86730, the call the AI nodes QueryPhysicsRayCastEntity and QueryPhysicsCastRayEntity make;
   read from the code, not run).

   {"cmd":"aim"} (op "cast", the default): u v (shares of the picture, 0.5 0.5) or start [x,y,z] and end [x,y,z] (a line instead of
   the camera's ray), range (metres from the eye, 100; 0.5 to 2000), layers (host/oot_aim.h: "solid" the default, "all", or the game's
   layer names / bits 0 to 21, as one text or a list), ray_layer (the ray's own layer, 0: the CastRay node's 14 and 5 never hit in a game), actor (true: the
   nearest actor within 2 m of the hit is named; the query gives no body). Reply "aim": {game_frame, map, from (view or line), start,
   dir, range, layers, layer_mask, ray_layer, hit, and with a hit pos, normal, dist (from start), surface (floor, wall, ceiling,
   slope: host/oot_aim.h oot_aim_surface), yaw_out (radians, 0 toward +z, pi/2 toward +x: a thing on the surface facing away from it;
   null on a floor or ceiling), material and sub_material (the game's numbers), game_float (the query's +0x40), actor ({name, id,
   dist} or null); cast_us, walk_us}, and "marker" (below). A log line "aim: cast hit=..." each time.
   op "marker", on true|false (and layers, range, ray_layer, step for it, each kept when not given): the in-game aim marker. While it is on the game side casts
   from the picture's centre every 50 ms on Link's update, and the overlay (gpu/vk/vk_menu.cpp draw_aim, MkwVkHost aim_marker) draws
   a crosshair where the ray hits (yellow, with a cyan tick along the surface's normal and "wall 6.4 m"), a grey one at the centre
   with "no hit" otherwise. Needs no `debug on`.
   Place and nudge from the game itself (the placer's in-game controls): while the marker is on, hold ZL and ZR (Switch names: both
   triggers) and press A: a place request; B: undo (an event only: the client takes back its last place); the d-pad: a nudge of the
   last placed thing, step metres (0.25) across the ground relative to the camera (up forward, right right); R and L: up and down.
   The combo reads the presses of every source summed (the pad, the keys, a script and the bridge's press and sequence: nn_hid.c
   read_input), so a tester can drive it. While ZL and ZR are both held, A B L R ZL ZR and the d-pad do not reach the game (sticks, X, Y, + and - still do).
   op "nudge" with dir (forward, back, left, right, raise, lower: the pad's camera-relative steps; also up down for the d-pad's
   names) and optionally step (metres, this one only), or d [dx,dy,dz] (metres, each within 100, as given): an event of kind nudge
   via "bridge", as the pad's. op "undo": an undo event via "bridge". Both are events only (the client moves or takes back its thing).
   A dir nudge needs a fresh camera view (refused otherwise). F2 (the game in
   front, its menu closed) is a place request too, op "place" one from the bridge. A place request takes the next cast at once; with a
   hit it becomes an event (else a log line "aim: place via V: no hit" and a flash "Place at aim: no hit").
   op "events", since N: the events numbered above N, oldest first: {n, kind (place, nudge, undo), via (pad, f2, bridge), ms, and for a
   place map, pos, normal, surface, yaw_out, dist; for a nudge d [dx,dy,dz]}, next (the number the next one gets), lost (gone from
   the ring of 64 before they were asked for). Log lines "aim: place n=N via=V map=M pos=x y z normal=x y z surface=S yaw=Y",
   "aim: nudge n=N d=dx dy dz", "aim: undo n=N" for log --expect. Every reply has "marker": {on, fresh (a cast in the last second),
   hit, pos, normal, surface, dist, cast_us, layers, range, step, events_next}. ---- */
#include "oot_aim.h"
#define AM_FRESH_NS 1000000000LL
volatile int hos_control_aim_enabled;
static struct {
    ctl_mutex mu;
    uint64_t layers;
    float range, step;
    int ray_layer;
    char place_via[8], remove_via[8];
    uint64_t place_btn, remove_btn;   /* (the single-button path: HOS_AIM_PLACE_BTN and HOS_AIM_REMOVE_BTN, read once) */
    int cfg;
    OotAimBtn btn;
    OotAimHit live;
    int64_t live_ns;
    OotAimRing ring;
} am = {.mu = CTL_MUTEX_INIT, .layers = OOT_AIM_SOLID, .range = 100.0f, .step = 0.25f, .ray_layer = OOT_AIM_RAY_LAYER};

static long long am_ms(void) { return (long long)time(NULL) * 1000LL; }
/* (the game side, on Link's update) cast now? 1 while the marker is on or a place is asked, with the marker's options; a place
   request asked is handed over (place_via its source) and taken */
int hos_control_aim_want(uint64_t *layers, float *range, int *ray_layer, char *place_via, char *remove_via, size_t cap) {
    ctl_lock(&am.mu);
    const int want = __atomic_load_n(&hos_control_aim_enabled, __ATOMIC_RELAXED) || am.place_via[0] || am.remove_via[0];
    *layers = am.layers, *range = am.range, *ray_layer = am.ray_layer;
    snprintf(place_via, cap, "%s", am.place_via);
    snprintf(remove_via, cap, "%s", am.remove_via);
    am.place_via[0] = am.remove_via[0] = 0;
    ctl_unlock(&am.mu);
    return want;
}
static void am_ask_remove(const char *via) {
    ctl_lock(&am.mu);
    snprintf(am.remove_via, sizeof am.remove_via, "%s", via);
    ctl_unlock(&am.mu);
}
static void am_ask_place(const char *via) {
    ctl_lock(&am.mu);
    snprintf(am.place_via, sizeof am.place_via, "%s", via);
    ctl_unlock(&am.mu);
}
/* (the game side) the cast (h->ok 0: none could be made) and, for a place or remove request, its source: the event is kept, with
   where Link stood and the facing a placed thing should have (oot_aim_yaw_face: toward Link, out of a wall) */
void hos_control_aim_live(const OotAimHit *h, const char *place_via, const char *remove_via) {
    char flash[96] = "";
    ctl_lock(&am.mu);
    am.live = *h;
    am.live_ns = ctl_now_ns();
    const char *via = place_via ? place_via : remove_via;
    const int kind = place_via ? OOT_AIM_PLACE : OOT_AIM_REMOVE;
    const char *verb = place_via ? "place" : "remove";
    if (via && h->ok && h->hit) {
        OotAimEvent e;
        memset(&e, 0, sizeof e);
        e.kind = kind, e.hit = 1, e.dist = h->dist, e.ms = am_ms();
        memcpy(e.pos, h->pos, sizeof e.pos), memcpy(e.normal, h->normal, sizeof e.normal);
        e.yaw = oot_aim_yaw_out(h->normal, &e.yaw_ok);
        e.link_ok = h->link_ok;
        if (h->link_ok) memcpy(e.link, h->link, sizeof e.link);
        const char *how;
        e.yaw_face = oot_aim_yaw_face(h->normal, h->pos, h->link, h->link_ok, &e.face_ok, &how);
        snprintf(e.face_how, sizeof e.face_how, "%s", how);
        snprintf(e.map, sizeof e.map, "%s", h->map);
        snprintf(e.surface, sizeof e.surface, "%s", oot_aim_surface(h->normal));
        snprintf(e.via, sizeof e.via, "%s", via);
        const unsigned n = oot_aim_push(&am.ring, &e);
        ctl_log("aim: %s n=%u via=%s map=%s pos=%.3f %.3f %.3f normal=%.3f %.3f %.3f surface=%s yaw=%s%.4f face=%s%.4f (%s)", verb, n, e.via, e.map, e.pos[0],
                e.pos[1], e.pos[2], e.normal[0], e.normal[1], e.normal[2], e.surface, e.yaw_ok ? "" : "none ", e.yaw, e.face_ok ? "" : "none ", e.yaw_face,
                e.face_how);
        snprintf(flash, sizeof flash, "%s at aim #%u: %s %.1f m", place_via ? "Place" : "Remove", n, e.surface, e.dist);
    } else if (via) {
        ctl_log("aim: %s via %s: no hit", verb, via);
        snprintf(flash, sizeof flash, "%s at aim: no hit", place_via ? "Place" : "Remove");
    }
    ctl_unlock(&am.mu);
    if (flash[0]) caption_flash_for(flash, 1500);
}
static void am_push(int kind, const float d[3], const char *via) {
    OotAimEvent e;
    memset(&e, 0, sizeof e);
    e.kind = kind, e.ms = am_ms();
    if (d) memcpy(e.d, d, sizeof e.d);
    snprintf(e.via, sizeof e.via, "%s", via);
    ctl_lock(&am.mu);
    const unsigned n = oot_aim_push(&am.ring, &e);
    ctl_unlock(&am.mu);
    if (kind == OOT_AIM_NUDGE) ctl_log("aim: nudge n=%u d=%.3f %.3f %.3f", n, e.d[0], e.d[1], e.d[2]);
    else ctl_log("aim: undo n=%u", n);
}
/* the pad, from the game's input read (host/nn_hid.c): while the marker is on and ZL and ZR are held it is
   the aim's. Returns 1 while it is */
/* the single button (ZL+ZR+A did not fire in a hands-on test, ZL being the target button): while the marker is on and the
   game is in play (a cast in the last 300 ms: Link's update does not run in the pause menu, so its B still closes it), the place
   button (HOS_AIM_PLACE_BTN, default B: the game's "put away") places at the crosshair and the remove button (HOS_AIM_REMOVE_BTN,
   default B: a hold of 0.6 s removes, a tap places, when it is let go) removes the marker nearest the hit. The button is cleared so the
   game does not act on it. Names: host/oot_aim.h oot_aim_button_parse. 1 while a button was taken */
static int am_single(uint64_t *buttons) {
    if (!am.cfg) {
        const char *p = getenv("HOS_AIM_PLACE_BTN"), *r = getenv("HOS_AIM_REMOVE_BTN");
        uint64_t m;
        am.place_btn = oot_aim_button_parse(p && *p ? p : "B", &m) ? m : (1ULL << 1);
        am.remove_btn = oot_aim_button_parse(r && *r ? r : "B", &m) ? m : (1ULL << 1);
        am.cfg = 1;
        ctl_log("aim: place button mask %#llx, remove button mask %#llx (HOS_AIM_PLACE_BTN, HOS_AIM_REMOVE_BTN)", (unsigned long long)am.place_btn,
                (unsigned long long)am.remove_btn);
    }
    const int64_t now = ctl_now_ns();
    ctl_lock(&am.mu);
    const int play = am.live_ns && now - am.live_ns < 300000000LL;
    ctl_unlock(&am.mu);
    if (!play) {
        am.btn.was = 0;
        return 0;
    }
    uint64_t swallow;
    const int act = oot_aim_btn_step(&am.btn, *buttons, now, am.place_btn, am.remove_btn, OOT_AIM_HOLD_NS, &swallow);
    if (act == OOT_AIM_BTN_PLACE) am_ask_place("pad");
    else if (act == OOT_AIM_BTN_REMOVE) am_ask_remove("pad");
    *buttons &= ~swallow;
    return swallow != 0;
}
int hos_control_aim_pad(uint64_t *buttons, int32_t stick[4]) {
    (void)stick;
    static uint64_t was;
    static int64_t next_repeat;
    const uint64_t Z2 = (1ULL << 8) | (1ULL << 9);
    if (!__atomic_load_n(&hos_control_aim_enabled, __ATOMIC_RELAXED)) {
        was = 0;
        am.btn.was = 0;
        return 0;
    }
    if ((*buttons & Z2) != Z2) {
        was = 0;
        return am_single(buttons);
    }
    am.btn.was = 0;
    const uint64_t A = 1ULL << 0, B = 1ULL << 1, L = 1ULL << 6, R = 1ULL << 7;
    const uint64_t moves = (1ULL << 12) | (1ULL << 13) | (1ULL << 14) | (1ULL << 15) | L | R;
    const uint64_t now_b = *buttons, fresh = now_b & ~was;
    const int64_t now = ctl_now_ns();
    if (fresh & A) am_ask_place("pad");
    if (fresh & B) am_push(OOT_AIM_UNDO, NULL, "pad");
    int nudge = (fresh & moves) != 0;
    if (fresh & moves) next_repeat = now + 400000000LL;
    else if ((now_b & moves) && now >= next_repeat) nudge = 1, next_repeat = now + 150000000LL;
    if (nudge) {
        const unsigned dpad = (now_b >> 12 & 1 ? 1u : 0u) | (now_b >> 13 & 1 ? 2u : 0u) | (now_b >> 14 & 1 ? 4u : 0u) | (now_b >> 15 & 1 ? 8u : 0u) |
                              (now_b & R ? 16u : 0u) | (now_b & L ? 32u : 0u);
        float v[12], d[3];
        int view_ok;
        ctl_lock(&rd.mu);
        view_ok = rd.view_ok && rd.view_ns && now - rd.view_ns < RD_VIEW_STALE_NS;
        memcpy(v, rd.view, sizeof v);
        ctl_unlock(&rd.mu);
        ctl_lock(&am.mu);
        const float step = am.step;
        ctl_unlock(&am.mu);
        (void)view_ok;
        if (view_ok && oot_aim_nudge(v, dpad, step, d)) am_push(OOT_AIM_NUDGE, d, "pad");
    }
    was = now_b;
    *buttons &= ~(A | B | moves | Z2);
    return 1;
}
#ifdef _WIN32
static void am_keys_tick(void) {
    static int was;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    int rx_option(int id, int otherwise);
    const int down = __atomic_load_n(&hos_control_aim_enabled, __ATOMIC_RELAXED) && pid == GetCurrentProcessId() && !rx_option(1, 0) &&
                     (GetAsyncKeyState(VK_F2) & 0x8000) != 0;
    if (down && !was) am_ask_place("f2");
    was = down;
}
#else
static void am_keys_tick(void) {}
#endif
/* (the renderer, through MkwVkHost aim_marker) the crosshair: 0 nothing (the marker off, no fresh cast, the view not known) */
int hos_control_aim_marker(MkwVkAim *out) {
    if (!__atomic_load_n(&hos_control_aim_enabled, __ATOMIC_RELAXED)) return 0;
    const int64_t now = ctl_now_ns();
    float view[12], fov, aspect;
    if (!al_view(now, view, &fov, &aspect)) return 0;
    ctl_lock(&am.mu);
    const OotAimHit h = am.live;
    const int fresh = am.live_ns && now - am.live_ns < AM_FRESH_NS;
    ctl_unlock(&am.mu);
    memset(out, 0, sizeof *out);
    out->aspect = aspect;
    if (!fresh || !h.ok || !h.hit) {
        out->state = 2, out->u = 0.5f, out->v = 0.5f;
        snprintf(out->text, sizeof out->text, "%s", fresh && h.ok ? "no hit" : "aim: no cast");
        return 1;
    }
    float depth, dist;
    if (!oot_al_project(view, fov, aspect, h.pos[0], h.pos[1], h.pos[2], &out->u, &out->v, &depth, &dist)) {
        out->state = 2, out->u = 0.5f, out->v = 0.5f;
        snprintf(out->text, sizeof out->text, "behind the camera");
        return 1;
    }
    out->state = 1, out->dist = h.dist;
    const float tip = fmaxf(0.3f, fminf(1.0f, h.dist * 0.06f));
    out->has_tip = oot_al_project(view, fov, aspect, h.pos[0] + h.normal[0] * tip, h.pos[1] + h.normal[1] * tip, h.pos[2] + h.normal[2] * tip,
                                  &out->tu, &out->tv, &depth, &dist);
    const char *s = oot_aim_surface(h.normal);
    out->kind = !strcmp(s, "floor") ? 0 : !strcmp(s, "wall") ? 1 : !strcmp(s, "ceiling") ? 2 : 3;
    snprintf(out->text, sizeof out->text, "%s %.1f m", s, h.dist);
    return 1;
}
static void am_marker_json(Buf *b) {
    const int64_t now = ctl_now_ns();
    ctl_lock(&am.mu);
    const OotAimHit h = am.live;
    const int fresh = am.live_ns && now - am.live_ns < AM_FRESH_NS;
    char lt[400];
    oot_aim_layers_text(am.layers, lt, sizeof lt);
    buf_printf(b, ",\"marker\":{\"on\":%s,\"fresh\":%s,\"hit\":%s", __atomic_load_n(&hos_control_aim_enabled, __ATOMIC_RELAXED) ? "true" : "false",
               fresh ? "true" : "false", fresh && h.ok && h.hit ? "true" : "false");
    if (fresh && h.ok && h.hit)
        buf_printf(b, ",\"pos\":[%.3f,%.3f,%.3f],\"normal\":[%.4f,%.4f,%.4f],\"surface\":\"%s\",\"dist\":%.3f", h.pos[0], h.pos[1], h.pos[2], h.normal[0],
                   h.normal[1], h.normal[2], oot_aim_surface(h.normal), h.dist);
    buf_printf(b, ",\"cast_us\":%.1f,\"layers\":", fresh ? h.cast_us : 0.0f);
    buf_str(b, lt);
    buf_printf(b, ",\"range\":%g,\"ray_layer\":%d,\"step\":%g,\"events_next\":%u}", am.range, am.ray_layer, am.step, am.ring.next ? am.ring.next : 1);
    ctl_unlock(&am.mu);
}
/* layers as one text or a list of names into out; 0 refused */
static int am_layers_arg(const JDoc *d, int req, char *out, size_t cap) {
    out[0] = 0;
    const JNode *n = j_get(d, req, "layers");
    if (!n || n->type == J_NULL) return 1;
    size_t used = 0;
    if (n->type == J_STR) used = (size_t)snprintf(out, cap, "%s", n->s);
    else if (n->type == J_ARR) {
        for (int k = n->first; k >= 0; k = d->n[k].next) {
            if (d->n[k].type != J_STR || used + strlen(d->n[k].s) + 2 >= cap) return 0;
            used += (size_t)snprintf(out + used, cap - used, "%s%s", used ? "," : "", d->n[k].s);
        }
    } else return 0;
    if (used >= cap || strchr(out, '|')) return 0;
    uint64_t m;
    return oot_aim_layers_parse(out, &m);
}
static int am_vec_arg(const JDoc *d, int req, const char *key, float v[3]) {
    const JNode *n = j_get(d, req, key);
    if (!n || n->type != J_ARR) return 0;
    int i = 0;
    for (int k = n->first; k >= 0; k = d->n[k].next) {
        if (i >= 3 || d->n[k].type != J_NUM || !isfinite(d->n[k].num) || fabs(d->n[k].num) > 1e6) return -1;
        v[i++] = (float)d->n[k].num;
    }
    return i == 3 ? 1 : -1;
}
size_t hos_oot_aim_json(char *out, size_t cap);
static void cmd_aim(int ci, const JDoc *d, int req, const char *id) {
    Conn *c = &G.conns[ci];
    if (!G.game->extra) return reply_error(c, id, "unavailable", "this game has no aim");
    const char *op = str_arg(d, req, "op");
    if (!op || !*op) op = "cast";
    char layers[300];
    if (!am_layers_arg(d, req, layers, sizeof layers))
        return reply_error(c, id, "bad_request", "layers: \"solid\", \"all\", or the game's layer names or bits 0 to 21 (a text or a list; host/oot_aim.h)");
    int bad = 0;
    const double range = num_arg(d, req, "range", op[0] == 'm' ? am.range : 100.0, &bad), ray_layer = num_arg(d, req, "ray_layer", op[0] == 'm' ? am.ray_layer : OOT_AIM_RAY_LAYER, &bad);
    const double u = num_arg(d, req, "u", 0.5, &bad), v = num_arg(d, req, "v", 0.5, &bad), step = num_arg(d, req, "step", am.step, &bad);
    if (bad || !(range >= 0.5 && range <= 2000) || !(ray_layer >= 0 && ray_layer <= 21) || !(u >= 0 && u <= 1) || !(v >= 0 && v <= 1) || !(step >= 0.01 && step <= 5))
        return reply_error(c, id, "bad_request", "range 0.5 to 2000 metres, ray_layer 0 to 21, u v 0 to 1, step 0.01 to 5 metres");
    Buf b = {0};
    if (!strcmp(op, "cast")) {
        float s[3], e[3];
        const int hs = am_vec_arg(d, req, "start", s), he = am_vec_arg(d, req, "end", e);
        if (hs < 0 || he < 0 || hs != he) return reply_error(c, id, "bad_request", "start and end: both, each [x,y,z] in metres");
        char arg[420];
        if (hs) snprintf(arg, sizeof arg, "line||%.4f %.4f %.4f %.4f %.4f %.4f|%g|%s|%d|%d", s[0], s[1], s[2], e[0], e[1], e[2], range, layers, (int)ray_layer,
                         bool_arg(d, req, "actor", 1));
        else snprintf(arg, sizeof arg, "view|%.4f %.4f||%g|%s|%d|%d", u, v, range, layers, (int)ray_layer, bool_arg(d, req, "actor", 1));
        static char text[2048];
        char msg[200];
        if (!G.game->extra("aim", arg, 0, msg, sizeof msg)) return reply_error(c, id, "refused", "%s", msg[0] ? msg : "not taken");
        hos_oot_aim_json(text, sizeof text);
        reply_start(&b, id, 1);
        buf_puts(&b, ",\"aim\":{");
        buf_puts(&b, text);
        buf_puts(&b, "},\"done\":");
        buf_str(&b, msg);
    } else if (!strcmp(op, "marker")) {
        const JNode *on = j_get(d, req, "on");
        if (!on || (on->type != J_TRUE && on->type != J_FALSE)) return reply_error(c, id, "bad_request", "on: true or false");
        ctl_lock(&am.mu);
        if (layers[0]) oot_aim_layers_parse(layers, &am.layers);
        am.range = (float)range, am.ray_layer = (int)ray_layer, am.step = (float)step;
        if (on->type == J_TRUE && !hos_control_aim_enabled) am.live_ns = 0;
        ctl_unlock(&am.mu);
        const int was = __atomic_exchange_n(&hos_control_aim_enabled, on->type == J_TRUE, __ATOMIC_RELAXED);
        if (was != (on->type == J_TRUE)) ctl_log("aim: marker %s", on->type == J_TRUE ? "on" : "off");
        reply_start(&b, id, 1);
    } else if (!strcmp(op, "nudge")) {
        float dv[3] = {0, 0, 0};
        const int hd = am_vec_arg(d, req, "d", dv);
        const char *dir = str_arg(d, req, "dir");
        if (hd < 0 || (hd > 0) == (dir && *dir)) return reply_error(c, id, "bad_request", "nudge: dir (forward, back, left, right, raise, lower) or d [dx,dy,dz], one of them");
        for (int i = 0; i < 3; i++)
            if (fabsf(dv[i]) > 100.0f) return reply_error(c, id, "bad_request", "d: each within 100 metres");
        if (dir && *dir) {
            static const struct { const char *name; unsigned bit; } dirs[] = {{"forward", 2}, {"up", 2}, {"back", 8}, {"down", 8}, {"left", 1}, {"right", 4}, {"raise", 16}, {"lower", 32}};
            unsigned bit = 0;
            for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++)
                if (!strcmp(dir, dirs[i].name)) bit = dirs[i].bit;
            if (!bit) return reply_error(c, id, "bad_request", "dir: forward, back, left, right, raise or lower");
            float v[12];
            ctl_lock(&rd.mu);
            const int view_ok = rd.view_ok && rd.view_ns && ctl_now_ns() - rd.view_ns < RD_VIEW_STALE_NS;
            memcpy(v, rd.view, sizeof v);
            ctl_unlock(&rd.mu);
            if (!view_ok || !oot_aim_nudge(v, bit, (float)step, dv)) return reply_error(c, id, "refused", "no fresh camera view to move relative to (is the game in play?)");
        }
        am_push(OOT_AIM_NUDGE, dv, "bridge");
        reply_start(&b, id, 1);
        buf_printf(&b, ",\"d\":[%.3f,%.3f,%.3f]", dv[0], dv[1], dv[2]);
    } else if (!strcmp(op, "undo")) {
        am_push(OOT_AIM_UNDO, NULL, "bridge");
        reply_start(&b, id, 1);
    } else if (!strcmp(op, "place")) {
        am_ask_place("bridge");
        reply_start(&b, id, 1);
        buf_puts(&b, ",\"asked\":true");
    } else if (!strcmp(op, "remove")) {
        am_ask_remove("bridge");
        reply_start(&b, id, 1);
        buf_puts(&b, ",\"asked\":true");
    } else if (!strcmp(op, "events")) {
        const double since = num_arg(d, req, "since", 0, &bad);
        if (bad || !(since >= 0 && since < 4e9)) return reply_error(c, id, "bad_request", "since: the last event number seen (0: all kept)");
        static OotAimEvent ev[OOT_AIM_EVENTS];
        unsigned lost = 0;
        ctl_lock(&am.mu);
        const int n = oot_aim_since(&am.ring, (unsigned)since, ev, OOT_AIM_EVENTS, &lost);
        const unsigned next = am.ring.next ? am.ring.next : 1;
        ctl_unlock(&am.mu);
        reply_start(&b, id, 1);
        buf_printf(&b, ",\"next\":%u,\"lost\":%u,\"events\":[", next, lost);
        static const char *const kinds[5] = {"?", "place", "nudge", "undo", "remove"};
        for (int i = 0; i < n; i++) {
            const OotAimEvent *e = &ev[i];
            buf_printf(&b, "%s{\"n\":%u,\"kind\":\"%s\",\"via\":", i ? "," : "", e->seq, kinds[e->kind >= 1 && e->kind <= 4 ? e->kind : 0]);
            buf_str(&b, e->via);
            buf_printf(&b, ",\"ms\":%lld", e->ms);
            if (e->kind == OOT_AIM_PLACE || e->kind == OOT_AIM_REMOVE) {
                buf_puts(&b, ",\"map\":");
                buf_str(&b, e->map);
                buf_printf(&b, ",\"pos\":[%.3f,%.3f,%.3f],\"normal\":[%.4f,%.4f,%.4f],\"surface\":\"%s\",\"dist\":%.3f,", e->pos[0], e->pos[1], e->pos[2],
                           e->normal[0], e->normal[1], e->normal[2], e->surface, e->dist);
                if (e->yaw_ok) buf_printf(&b, "\"yaw_out\":%.4f", e->yaw);
                else buf_puts(&b, "\"yaw_out\":null");
                if (e->face_ok) buf_printf(&b, ",\"yaw_face\":%.4f,\"face\":\"%s\"", e->yaw_face, e->face_how);
                else buf_puts(&b, ",\"yaw_face\":null,\"face\":null");
                if (e->link_ok) buf_printf(&b, ",\"link\":[%.3f,%.3f,%.3f]}", e->link[0], e->link[1], e->link[2]);
                else buf_puts(&b, ",\"link\":null}");
            } else if (e->kind == OOT_AIM_NUDGE) buf_printf(&b, ",\"d\":[%.3f,%.3f,%.3f]}", e->d[0], e->d[1], e->d[2]);
            else buf_puts(&b, "}");
        }
        buf_puts(&b, "]");
    } else return reply_error(c, id, "bad_request", "op: cast (the default), marker, place, remove, nudge, undo or events");
    am_marker_json(&b);
    reply_end(c, &b);
}
