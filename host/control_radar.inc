/* ---- the debug radar (longshot): included by control.c after the commands it builds on.
   While the debug overlay is on (`debug on`) a round radar is drawn in a corner of the game's own overlay (gpu/vk/vk_menu.cpp
   draw_radar, bottom right by default, where the HUD's minimap is not known to sit; the FPS counter's top right and the debug
   text's bottom left stay clear): Link in the middle as an arrow, the markers set for his map as dots (vanilla enemies grey,
   placed ones green) and the live enemies the overlay finds red. The game side (hos_main.c oot_debug_overlay) gives Link's map,
   place and heading on each of his updates and the live enemies four times a second (hos_control_radar_live).

   {"cmd":"radar","op":"set","map":"<Sequence_CurrentBanc>","marks":"v x y z label\np x y z label\n..."}: the markers (at most
   RD_MAX; v vanilla, p placed; the label 15 characters at most, the rest of the line; V and P: a yaw in degrees follows z, forward (sin, cos); version 46: any
   line may carry a wire box "[x0 y0 z0 x1 y1 z1]" (min and max corners in the actor's own space, forward +z) before the label, drawn
   by draw_labels3d turned by the yaw: gpu/vk/radar_box.h), kept for that map until the next set or a
   clear and shown only while Link is in it. op "clear": none. op "options": radius (world units to the rim, 30), size (the rim's
   radius as a share of the window's height, 0.13), corner (br bl tr tl), up (north: world -z up, as seen from above; south: +z
   up; link: Link's heading up), labels, live (the red live dots), show (the radar at all). Any op (or none) replies with the
   state. A marks string is one text, not an array: the request's JSON nodes (CTL_NODES) would not hold 256 objects.
   Floating labels (labels3d, on by default): each marker's label drawn where it stands in the picture (gpu/vk/vk_menu.cpp
   draw_labels3d), through the gameplay view's matrix, which hos_main.c's hos_oot_free_view gives each frame while the overlay
   is on (hos_control_radar_view), with the gameplay camera's vertical angle (+0x13c, the one nx2/oot_fov.py's hook loads; 0
   when it does not read as one). Options fov (degrees; 0, the default, the game's angle, else RD_FOV_DEFAULT) and label_range
   (world units from the eye, 40). No occlusion: a label shows through walls.
   Map mode: the markers over the game's own minimap instead of the disc. op "fit" (map; a b c d: u = a x + c, v = b z + d, or
   ux uz u0 vx vz v0 for a whole affine; u and v shares of the picture's width and height, the picture fitted in the middle of the
   window; ylo yhi: the band of Link's height it holds for, a floor, default all; clip "u0 v0 u1 v1": the minimap's square; clear
   true: the map's fits gone) keeps at most RD_FITS, one per map and band. Option mode: auto (map mode where a fit holds for Link's
   map and height, the default), disc, map (as auto: no fit, the disc). ---- */
#include "../gpu/vk/vk_api.h"
#include "../gpu/vk/radar_box.h"   /* (version 46: the optional wire box on a mark line) */
#define RD_MAX 256
#define RD_LIVE 64
#define RD_STALE_NS 3000000000LL
#define RD_VIEW_STALE_NS 500000000LL
#define RD_FOV_DEFAULT 50.0f
#define RD_FITS 64
#define RD_BAND 1e30f
typedef struct {
    char map[80];
    float ylo, yhi, m[6], clip[4];
} RdFit;
static struct {
    ctl_mutex mu;
    char map[80], live_map[80];
    int n, nlive, corner, up, labels, live, hide, labels3d, view_ok;
    float radius, size, fov, range, view[12], game_fov;
    MkwVkRadarMark m[RD_MAX];
    float link[3], fx, fz, foe[RD_LIVE][3];
    int64_t live_ns, view_ns;
    int nfit, mode;
    RdFit fit[RD_FITS];
} rd = {.mu = CTL_MUTEX_INIT, .radius = 30.0f, .size = 0.13f, .labels = 0, .live = 1, .labels3d = 1, .range = 40.0f};

/* (hos_main.c, on Link's update) his map, place and heading; foes: the live enemies' places (nfoe < 0: not read this time, the
   last ones kept) */
void hos_control_radar_live(const char *map, const float link[3], float fx, float fz, const float (*foe)[3], int nfoe) {
    ctl_lock(&rd.mu);
    snprintf(rd.live_map, sizeof rd.live_map, "%s", map ? map : "");
    memcpy(rd.link, link, sizeof rd.link);
    rd.fx = fx, rd.fz = fz;
    if (nfoe >= 0) {
        rd.nlive = nfoe < RD_LIVE ? nfoe : RD_LIVE;
        if (rd.nlive) memcpy(rd.foe, foe, sizeof(float) * 3 * (size_t)rd.nlive);
    }
    rd.live_ns = ctl_now_ns();
    ctl_unlock(&rd.mu);
}
/* (hos_main.c hos_oot_free_view, each frame of the gameplay view while the overlay is on) its matrix (3x4, rows right, up and
   back with their translations; NULL: not one) and the camera's vertical angle in radians (0: not read) */
void hos_control_radar_view(const float m[12], float fov) {
    ctl_lock(&rd.mu);
    rd.view_ok = m != NULL;
    if (m) memcpy(rd.view, m, sizeof rd.view);
    rd.game_fov = fov;
    rd.view_ns = ctl_now_ns();
    ctl_unlock(&rd.mu);
}
/* the vertical angle the labels take, in radians */
static float rd_fov_used(void) {
    if (rd.fov > 0.0f) return rd.fov * 0.017453293f;
    return rd.game_fov > 0.0f ? rd.game_fov : RD_FOV_DEFAULT * 0.017453293f;
}
/* the fit for Link's map and height (the narrowest band that holds him), NULL none or the disc chosen */
static const RdFit *rd_fit_used(void) {
    if (rd.mode == 1) return NULL;
    const RdFit *best = NULL;
    for (int i = 0; i < rd.nfit; i++) {
        const RdFit *f = &rd.fit[i];
        if (strcmp(f->map, rd.live_map) || rd.link[1] < f->ylo || rd.link[1] > f->yhi) continue;
        if (!best || f->yhi - f->ylo < best->yhi - best->ylo) best = f;
    }
    return best;
}
/* (the renderer, gpu/vk/vk_menu.cpp, through MkwVkHost radar) what to draw: 0 nothing */
int hos_control_radar(MkwVkRadar *out) {
    if (!hos_control_debug_enabled) return 0;
    ctl_lock(&rd.mu);
    const int64_t now = ctl_now_ns();
    const int fresh = (!rd.hide || rd.labels3d) && rd.live_ns && now - rd.live_ns < RD_STALE_NS && rd.live_map[0];
    if (fresh) {
        out->show = !rd.hide, out->labels3d = rd.labels3d;
        out->view_ok = rd.view_ok && rd.view_ns && now - rd.view_ns < RD_VIEW_STALE_NS;
        memcpy(out->view, rd.view, sizeof out->view);
        out->fov = rd_fov_used(), out->range = rd.range;
        extern volatile float hos_wide_ratio;   /* (hos_main.c: the picture's ratio, 0 at the game's own 16:9) */
        out->aspect = hos_wide_ratio > 0.0f ? hos_wide_ratio : 16.0f / 9.0f;
        memcpy(out->link, rd.link, sizeof out->link);
        out->fx = rd.fx, out->fz = rd.fz;
        out->radius = rd.radius, out->size = rd.size, out->above = 3.0f;
        out->corner = rd.corner, out->up = rd.up, out->labels = rd.labels;
        const RdFit *fit = rd_fit_used();
        out->map_mode = fit != NULL;
        if (fit) memcpy(out->fit, fit->m, sizeof out->fit), memcpy(out->clip, fit->clip, sizeof out->clip);
        int n = 0;
        if (!strcmp(rd.map, rd.live_map))
            for (int i = 0; i < rd.n && n < MKWVK_RADAR_MAX; i++) out->m[n++] = rd.m[i];
        for (int i = 0; rd.live && i < rd.nlive && n < MKWVK_RADAR_MAX; i++) {
            MkwVkRadarMark *k = &out->m[n++];
            k->x = rd.foe[i][0], k->y = rd.foe[i][1], k->z = rd.foe[i][2], k->kind = MKWVK_RADAR_LIVE, k->label[0] = 0, k->has_yaw = 0, k->yaw = 0, k->has_box = 0;
        }
        out->n = n;
    }
    ctl_unlock(&rd.mu);
    return fresh;
}
/* one "k x y z label" line into *m; 0 a line that is not one */
static int rd_parse_line(const char *line, size_t len, MkwVkRadarMark *m) {
    char buf[256];
    if (len >= sizeof buf) len = sizeof buf - 1;
    memcpy(buf, line, len);
    buf[len] = 0;
    char kind = 0;
    int used = 0;
    if (sscanf(buf, " %c %f %f %f%n", &kind, &m->x, &m->y, &m->z, &used) != 4) return 0;
    if (!isfinite(m->x) || !isfinite(m->y) || !isfinite(m->z)) return 0;
    m->has_yaw = 0, m->yaw = 0, m->has_box = 0;
    if (kind == 'V' || kind == 'P') {   /* (an upper-case kind: the yaw in degrees follows z) */
        float deg = 0;
        int more = 0;
        if (sscanf(buf + used, " %f%n", &deg, &more) != 1 || !isfinite(deg)) return 0;
        used += more;
        m->has_yaw = 1, m->yaw = deg * 0.017453292519943295f;
    }
    if (kind == 'v' || kind == 'V') m->kind = MKWVK_RADAR_VANILLA;
    else if (kind == 'p' || kind == 'P') m->kind = MKWVK_RADAR_PLACED;
    else return 0;
    int box_used = 0;   /* (version 46: "[x0 y0 z0 x1 y1 z1]", the box, before the label; a bad one makes the line not one) */
    const int box = mkwvk_box_parse(buf + used, m->bmin, m->bmax, &box_used);
    if (box < 0) return 0;
    m->has_box = box;
    used += box_used;
    const char *l = buf + used;
    while (*l == ' ' || *l == '\t') l++;
    size_t k = 0;
    for (; l[k] && l[k] != '\r' && k + 1 < sizeof m->label; k++) m->label[k] = (unsigned char)l[k] >= 32 && (unsigned char)l[k] < 127 ? l[k] : '?';
    m->label[k] = 0;
    return 1;
}
static const char *const rd_corners[4] = {"br", "bl", "tr", "tl"};
static const char *const rd_ups[3] = {"north", "south", "link"};
static const char *const rd_modes[3] = {"auto", "disc", "map"};
/* op "fit": one map's fit (or clear: its fits gone); an error text, NULL done */
static const char *rd_fit_op(const JDoc *d, int req) {
    const char *map = str_arg(d, req, "map");
    if (!map || !*map || strlen(map) >= sizeof rd.fit[0].map) return "map: the map's name (status's game.map), at most 79 characters";
    int bad = 0;
    if (bool_arg(d, req, "clear", 0)) {
        ctl_lock(&rd.mu);
        int n = 0;
        for (int i = 0; i < rd.nfit; i++) if (strcmp(rd.fit[i].map, map)) rd.fit[n++] = rd.fit[i];
        rd.nfit = n;
        ctl_unlock(&rd.mu);
        return NULL;
    }
    RdFit f = {0};
    snprintf(f.map, sizeof f.map, "%s", map);
    if (j_get(d, req, "a")) {
        f.m[0] = (float)num_arg(d, req, "a", 0, &bad), f.m[2] = (float)num_arg(d, req, "c", 0, &bad);
        f.m[4] = (float)num_arg(d, req, "b", 0, &bad), f.m[5] = (float)num_arg(d, req, "d", 0, &bad);
    } else {
        static const char *const names[6] = {"ux", "uz", "u0", "vx", "vz", "v0"};
        for (int i = 0; i < 6; i++) f.m[i] = (float)num_arg(d, req, names[i], 0, &bad);
    }
    f.ylo = (float)num_arg(d, req, "ylo", -RD_BAND, &bad), f.yhi = (float)num_arg(d, req, "yhi", RD_BAND, &bad);
    const char *clip = str_arg(d, req, "clip");
    if (clip && *clip && sscanf(clip, " %f %f %f %f", &f.clip[0], &f.clip[1], &f.clip[2], &f.clip[3]) != 4) bad = 1;
    for (int i = 0; i < 6; i++) if (!isfinite(f.m[i]) || fabsf(f.m[i]) > 1e6f) bad = 1;
    for (int i = 0; i < 4; i++) if (!isfinite(f.clip[i]) || fabsf(f.clip[i]) > 10.0f) bad = 1;
    if (bad || !(f.ylo <= f.yhi) || (f.m[0] * f.m[4] - f.m[1] * f.m[3]) == 0.0f)
        return "fit: a b c d (u = a x + c, v = b z + d) or ux uz u0 vx vz v0, not singular; ylo <= yhi; clip \"u0 v0 u1 v1\"";
    ctl_lock(&rd.mu);
    int at = -1;
    for (int i = 0; i < rd.nfit && at < 0; i++)
        if (!strcmp(rd.fit[i].map, f.map) && rd.fit[i].ylo == f.ylo && rd.fit[i].yhi == f.yhi) at = i;
    if (at < 0 && rd.nfit < RD_FITS) at = rd.nfit++;
    if (at >= 0) rd.fit[at] = f;
    ctl_unlock(&rd.mu);
    return at < 0 ? "fit: no room (64 fits; clear a map's)" : NULL;
}
static void cmd_radar(int ci, const JDoc *d, int req, const char *id) {
    Conn *c = &G.conns[ci];
    const char *op = str_arg(d, req, "op");
    int bad = 0, skipped = 0;
    if (op && !strcmp(op, "set")) {
        const char *map = str_arg(d, req, "map"), *marks = str_arg(d, req, "marks");
        if (!map || !*map || strlen(map) >= sizeof rd.map) return reply_error(c, id, "bad_request", "map: the map's name (status's game.map), at most 79 characters");
        if (!marks) return reply_error(c, id, "bad_request", "marks: \"v|p x y z label\" lines");
        static MkwVkRadarMark parsed[RD_MAX];   /* (the bridge's thread only) */
        int n = 0;
        for (const char *p = marks; *p;) {
            const char *e = strchr(p, '\n');
            const size_t len = e ? (size_t)(e - p) : strlen(p);
            if (len && n < RD_MAX && rd_parse_line(p, len, &parsed[n])) n++;
            else if (len) skipped++;
            p += len + (e ? 1 : 0);
        }
        ctl_lock(&rd.mu);
        snprintf(rd.map, sizeof rd.map, "%s", map);
        memcpy(rd.m, parsed, sizeof(MkwVkRadarMark) * (size_t)n);
        rd.n = n;
        ctl_unlock(&rd.mu);
    } else if (op && !strcmp(op, "clear")) {
        ctl_lock(&rd.mu);
        rd.n = 0, rd.map[0] = 0;
        ctl_unlock(&rd.mu);
    } else if (op && !strcmp(op, "options")) {
        const double radius = num_arg(d, req, "radius", rd.radius, &bad), size = num_arg(d, req, "size", rd.size, &bad);
        const double fov = num_arg(d, req, "fov", rd.fov, &bad), range = num_arg(d, req, "label_range", rd.range, &bad);
        if (bad || !(radius >= 1 && radius <= 10000) || !(size >= 0.03 && size <= 0.5) || !(fov == 0 || (fov >= 10 && fov <= 150)) ||
            !(range >= 1 && range <= 10000))
            return reply_error(c, id, "bad_request", "radius 1 to 10000, size 0.03 to 0.5, fov 0 (the game's) or 10 to 150 degrees, label_range 1 to 10000");
        const char *corner = str_arg(d, req, "corner"), *up = str_arg(d, req, "up"), *mode = str_arg(d, req, "mode");
        int ck = -1, uk = -1, mk = -1;
        for (int i = 0; corner && i < 4; i++) if (!strcmp(corner, rd_corners[i])) ck = i;
        for (int i = 0; up && i < 3; i++) if (!strcmp(up, rd_ups[i])) uk = i;
        for (int i = 0; mode && i < 3; i++) if (!strcmp(mode, rd_modes[i])) mk = i;
        if ((corner && ck < 0) || (up && uk < 0) || (mode && mk < 0)) return reply_error(c, id, "bad_request", "corner: br bl tr tl; up: north south link; mode: auto disc map");
        ctl_lock(&rd.mu);
        rd.radius = (float)radius, rd.size = (float)size, rd.fov = (float)fov, rd.range = (float)range;
        rd.labels3d = bool_arg(d, req, "labels3d", rd.labels3d);
        if (ck >= 0) rd.corner = ck;
        if (uk >= 0) rd.up = uk;
        if (mk >= 0) rd.mode = mk;
        rd.labels = bool_arg(d, req, "labels", rd.labels);
        rd.live = bool_arg(d, req, "live", rd.live);
        rd.hide = !bool_arg(d, req, "show", !rd.hide);
        ctl_unlock(&rd.mu);
    } else if (op && !strcmp(op, "fit")) {
        const char *err = rd_fit_op(d, req);
        if (err) return reply_error(c, id, "bad_request", "%s", err);
    } else if (op && *op && strcmp(op, "get")) return reply_error(c, id, "bad_request", "op: set, clear, options, fit or get");
    Buf b = {0};
    reply_start(&b, id, 1);
    ctl_lock(&rd.mu);
    const int64_t now = ctl_now_ns();
    const int fresh = rd.live_ns && now - rd.live_ns < RD_STALE_NS;
    const int view_fresh = rd.view_ok && rd.view_ns && now - rd.view_ns < RD_VIEW_STALE_NS;
    buf_puts(&b, ",\"radar\":{\"map\":");
    buf_str(&b, rd.map);
    buf_puts(&b, ",\"link_map\":");
    if (fresh) buf_str(&b, rd.live_map);
    else buf_puts(&b, "null");
    buf_printf(&b, ",\"marks\":%d,\"skipped\":%d,\"live\":%d,\"radius\":%g,\"size\":%g,\"corner\":\"%s\",\"up\":\"%s\",\"labels\":%s,\"show_live\":%s,\"show\":%s,"
                   "\"debug\":%s,\"shown\":%s,\"labels3d\":%s,\"fov\":%g,\"label_range\":%g,\"view\":%s,",
               rd.n, skipped, fresh ? rd.nlive : 0, rd.radius, rd.size, rd_corners[rd.corner], rd_ups[rd.up], rd.labels ? "true" : "false",
               rd.live ? "true" : "false", rd.hide ? "false" : "true", hos_control_debug_enabled ? "true" : "false",
               hos_control_debug_enabled && !rd.hide && fresh ? "true" : "false", rd.labels3d ? "true" : "false", rd.fov, rd.range,
               view_fresh ? "true" : "false");
    if (view_fresh && rd.game_fov > 0.0f) buf_printf(&b, "\"game_fov\":%.2f,", rd.game_fov * 57.29578f);
    else buf_puts(&b, "\"game_fov\":null,");
    buf_printf(&b, "\"fov_used\":%.2f,\"mode\":\"%s\",\"fit\":", rd_fov_used() * 57.29578f, rd_modes[rd.mode]);
    const RdFit *used = fresh ? rd_fit_used() : NULL;
    if (used) buf_str(&b, used->map);
    else buf_puts(&b, "null");
    buf_puts(&b, ",\"fits\":[");
    for (int i = 0; i < rd.nfit; i++) {
        const RdFit *f = &rd.fit[i];
        buf_puts(&b, i ? ",{\"map\":" : "{\"map\":");
        buf_str(&b, f->map);
        if (f->ylo > -RD_BAND) buf_printf(&b, ",\"ylo\":%.9g", f->ylo);
        if (f->yhi < RD_BAND) buf_printf(&b, ",\"yhi\":%.9g", f->yhi);
        buf_printf(&b, ",\"m\":[%.9g,%.9g,%.9g,%.9g,%.9g,%.9g],\"clip\":[%.6g,%.6g,%.6g,%.6g]}", f->m[0], f->m[1], f->m[2], f->m[3], f->m[4], f->m[5],
                   f->clip[0], f->clip[1], f->clip[2], f->clip[3]);
    }
    buf_puts(&b, "]}");
    ctl_unlock(&rd.mu);
    reply_end(c, &b);
}

/* ---- labels (longshot): a floating label over each actor in view, "Name  0x<placement hash>", for telling which placed actor
   is which (a mod's placements by their Hash). Off by default; needs no `debug on`.
   {"cmd":"labels","op":"on"|"off"|"get", "prefixes":["Enemy_","Obj_"] (or "Enemy_,Obj_"; none or [] every actor), "range":25
   (metres from Link, 1 to 200), "max":40 (labels, 1 to MKWVK_LABELS_MAX, the nearest kept), "hash":true (the hash in the text),
   "placed":true (only actors with a placement hash: Link's own attachments, cameras and other run-time actors left out; false:
   every actor), "spawned":["Enemy_"] (with placed true: run-time actors whose name starts with one of these are labelled too, e.g.
   a bridge spawn; [] none, the default)}: the options apply with any op. The game side (hos_main.c oot_labels_tick) walks the actor list (oot_actor_walk, no heap scan)
   four times a second while they are on, keeps the actors the filter takes (not Link, not those going away: state 7 to 11) within
   range, nearest first, and gives them here (hos_control_labels_live) with the walk's cost; the renderer (gpu/vk/vk_menu.cpp
   draw_actor_labels, MkwVkHost actor_labels) projects them through the gameplay view the radar's floating labels use
   (hos_control_radar_view, fed while either is on). Reply: {"labels":{on, prefixes, range, max, hash, fresh (the game gave rows
   in the last second), view (the gameplay view is known: labels can be drawn), shown (rows), found (actors the filter took within
   range), walked, walk_us, game_frame, rows [{name, hash, hash_id, dist, x, y, z}]}} (the rows the labels are made of, nearest
   first, each with `screen` ("in", "edge": clamped to the picture's edge, "off": not drawn) and `u` `v` (where its dot is drawn, shares
   of the game's picture fitted in the middle of the window, 0,0 its top left; null when off) and `lift` (metres above the actor's
   place the point was taken: host/oot_actor_labels.h oot_al_anchor, the numbers the renderer draws from), worked out from the
   gameplay view at the reply. A log line "labels: on|off prefixes=..." at each change of on. ---- */
#define AL_FRESH_NS 1000000000LL
#define AL_NAMES_FILE_MAX (2 * 1024 * 1024)
volatile int hos_control_labels_enabled;
static struct {
    ctl_mutex mu;
    int max, hash, n, found, walked, placed, fmt, colors, named_only;
    OotAlNames *names;   /* (malloc'd at the first `labels names`; NULL: none) */
    char names_file[260];
    float range, walk_us;
    long long game_frame;
    OotAlPrefixes pf, spawned;
    OotAlRow row[MKWVK_LABELS_MAX];
    int64_t live_ns;
} al = {.mu = CTL_MUTEX_INIT, .max = 40, .hash = 1, .range = 25.0f, .placed = 1, .fmt = OOT_AL_FMT_HEX, .colors = OOT_AL_COLORS_KIND};

/* (hos_main.c oot_labels_tick, on Link's update) what to label: 0 off, else 1 with the filter, range, most, placed only and the
   run-time prefixes labelled too */
int hos_control_labels_want(OotAlPrefixes *pf, float *range, int *max, int *placed, OotAlPrefixes *spawned, int *named_only) {
    if (!__atomic_load_n(&hos_control_labels_enabled, __ATOMIC_RELAXED)) return 0;
    ctl_lock(&al.mu);
    *pf = al.pf, *range = al.range, *max = al.max, *placed = al.placed, *spawned = al.spawned, *named_only = al.named_only;
    ctl_unlock(&al.mu);
    return 1;
}
/* (hos_main.c oot_labels_tick, named_only) whether a placement hash is in the names table */
int hos_control_labels_named(unsigned long long hash) {
    ctl_lock(&al.mu);
    const int r = oot_al_is_named(al.names, 1, hash);
    ctl_unlock(&al.mu);
    return r;
}
/* (hos_main.c oot_labels_tick) the rows, nearest first, and the walk's numbers */
void hos_control_labels_live(const OotAlRow *row, int n, int found, int walked, float walk_us, long long game_frame) {
    ctl_lock(&al.mu);
    al.n = n < 0 ? 0 : n > MKWVK_LABELS_MAX ? MKWVK_LABELS_MAX : n;
    if (al.n) memcpy(al.row, row, sizeof(OotAlRow) * (size_t)al.n);
    al.found = found, al.walked = walked, al.walk_us = walk_us, al.game_frame = game_frame;
    al.live_ns = ctl_now_ns();
    ctl_unlock(&al.mu);
}
/* (the renderer, through MkwVkHost actor_labels) what to draw: 0 nothing */
/* the gameplay view as the labels take it (the radar's floating labels' view): 0 not known now */
static int al_view(int64_t now, float view[12], float *fov, float *aspect) {
    ctl_lock(&rd.mu);
    const int ok = rd.view_ok && rd.view_ns && now - rd.view_ns < RD_VIEW_STALE_NS;
    memcpy(view, rd.view, sizeof rd.view);
    *fov = rd_fov_used();
    ctl_unlock(&rd.mu);
    extern volatile float hos_wide_ratio;
    *aspect = hos_wide_ratio > 0.0f ? hos_wide_ratio : 16.0f / 9.0f;
    return ok;
}
/* the labels' range from the eye: the game side already kept those within range of Link, the camera stands a few metres off */
#define AL_EYE_RANGE(r) ((r) + 40.0f)
int hos_control_labels(MkwVkLabels *out) {
    if (!__atomic_load_n(&hos_control_labels_enabled, __ATOMIC_RELAXED)) return 0;
    const int64_t now = ctl_now_ns();
    float view[12], fov, aspect;
    if (!al_view(now, view, &fov, &aspect)) return 0;
    ctl_lock(&al.mu);
    int n = 0;
    if (al.live_ns && now - al.live_ns < AL_FRESH_NS)
        for (int i = 0; i < al.n; i++) {
            const OotAlRow *r = &al.row[i];
            MkwVkActorLabel *l = &out->l[n];
            float lift;
            const int kind = oot_al_anchor(view, fov, aspect, r->x, r->y, r->z, AL_EYE_RANGE(al.range), &l->u, &l->v, &lift);
            if (kind == OOT_AL_OFF) continue;
            l->edge = kind == OOT_AL_EDGE, l->dist = r->dist;
            l->color = oot_al_label_color(r->name, r->have, r->hash, al.colors, al.names);
            oot_al_label_text2(r->name, r->have, r->hash, al.hash, al.fmt, al.names, l->text, sizeof l->text);
            n++;
        }
    ctl_unlock(&al.mu);
    out->n = n, out->aspect = aspect;
    return n > 0;
}
static void cmd_labels(int ci, const JDoc *d, int req, const char *id) {
    Conn *c = &G.conns[ci];
    const char *op = str_arg(d, req, "op");
    if (op && *op && strcmp(op, "on") && strcmp(op, "off") && strcmp(op, "get") && strcmp(op, "names"))
        return reply_error(c, id, "bad_request", "op: on, off, get or names");
    const char *fmt_text = str_arg(d, req, "format");
    const int fmt_new = fmt_text ? oot_al_format_parse(fmt_text) : -2;
    if (fmt_text && fmt_new < 0) return reply_error(c, id, "bad_request", "format: hex, dec or both");
    const char *names_arg = str_arg(d, req, "names");   /* (the panel's way: "names": path, "" clears) */
    const char *file = str_arg(d, req, "file");
    const int names_op = (op && !strcmp(op, "names")) || names_arg;
    int names_loaded = -1;
    if (names_op) {   /* (the table: `names` or `file` a path the host reads, JSON {"<hash>": "text"} or TSV "<id>TAB<text>" lines; `clear` true or an empty path clears; applied before the other options are checked) */
        OotAlNames *t = NULL;
        if (names_arg) file = names_arg;
        if (bool_arg(d, req, "clear", 0) || (names_arg && !*names_arg)) {
            file = NULL;
            names_loaded = 0;
        } else if (file && *file) {
            FILE *f = fopen(file, "rb");
            if (!f) return reply_error(c, id, "bad_request", "names: cannot open %s", file);
            char *buf = (char *)malloc(AL_NAMES_FILE_MAX + 1);
            const size_t got = buf ? fread(buf, 1, AL_NAMES_FILE_MAX + 1, f) : 0;
            fclose(f);
            if (!buf || got > AL_NAMES_FILE_MAX) {
                free(buf);
                return reply_error(c, id, "bad_request", "names: the file is over %d bytes", AL_NAMES_FILE_MAX);
            }
            buf[got] = 0;
            char err[96];
            t = (OotAlNames *)malloc(sizeof *t);
            const int ok = t && oot_al_names_load(buf, t, err);
            free(buf);
            if (!ok) {
                const int oom = !t;
                free(t);
                return reply_error(c, id, "bad_request", "names: %s", oom ? "out of memory" : err);
            }
            names_loaded = t->n;
        } else return reply_error(c, id, "bad_request", "names: give a path (JSON {\"<hash>\": \"text\"} or TSV <id>TAB<text> lines) or clear true");
        ctl_lock(&al.mu);
        free(al.names);
        al.names = t;
        snprintf(al.names_file, sizeof al.names_file, "%s", t && file ? file : "");
        ctl_unlock(&al.mu);
        ctl_log("labels: names %s (%d entries)", t ? "loaded" : "cleared", names_loaded);
    }
    const char *colors_text = str_arg(d, req, "colors");
    const int colors_new = colors_text ? oot_al_colors_parse(colors_text) : -2;
    if (colors_text && colors_new < 0) return reply_error(c, id, "bad_request", "colors: kind or off");
    int bad = 0;
    const double range = num_arg(d, req, "range", al.range, &bad), max = num_arg(d, req, "max", al.max, &bad);
    if (bad || !(range >= 1 && range <= 200) || !(max >= 1 && max <= MKWVK_LABELS_MAX))
        return reply_error(c, id, "bad_request", "range 1 to 200 metres, max 1 to %d labels", MKWVK_LABELS_MAX);
    char pfx[300], spx[300];
    OotAlPrefixes pf, sp;
    if (!prefixes_arg(d, req, "prefixes", pfx, sizeof pfx) || !oot_al_prefixes_parse(pfx, &pf) ||
        !prefixes_arg(d, req, "spawned", spx, sizeof spx) || !oot_al_prefixes_parse(spx, &sp))
        return reply_error(c, id, "bad_request", "prefixes, spawned: lists of name prefixes (at most 8, each under 32 characters: letters, digits, _)");
    const int was = __atomic_load_n(&hos_control_labels_enabled, __ATOMIC_RELAXED);
    ctl_lock(&al.mu);
    al.range = (float)range, al.max = (int)max;
    al.hash = bool_arg(d, req, "hash", al.hash);
    if (fmt_new >= 0) al.fmt = fmt_new;
    if (colors_new >= 0) al.colors = colors_new;
    al.named_only = bool_arg(d, req, "named_only", al.named_only);
    if (j_get(d, req, "prefixes")) al.pf = pf;
    if (j_get(d, req, "spawned")) al.spawned = sp;
    al.placed = bool_arg(d, req, "placed", al.placed);
    if (op && !strcmp(op, "on") && !was) al.n = 0, al.live_ns = 0;   /* (no rows of an earlier time on) */
    char ptext[OOT_AL_PREFIXES * OOT_AL_PREFIX_LEN + 16], stext[OOT_AL_PREFIXES * OOT_AL_PREFIX_LEN + 16];
    oot_al_prefixes_text(&al.pf, ptext, sizeof ptext);
    oot_al_prefixes_text(&al.spawned, stext, sizeof stext);
    const int placed = al.placed;
    ctl_unlock(&al.mu);
    const int on = op && !strcmp(op, "on") ? 1 : op && !strcmp(op, "off") ? 0 : was;   /* (names, get: unchanged) */
    __atomic_store_n(&hos_control_labels_enabled, on, __ATOMIC_RELAXED);
    if (on != was)
        ctl_log("labels: %s prefixes=%s placed=%d spawned=%s range=%g max=%d", on ? "on" : "off", ptext[0] ? ptext : "(all)", placed,
                stext[0] ? stext : "(none)", range, (int)max);
    Buf b = {0};
    reply_start(&b, id, 1);
    const int64_t now = ctl_now_ns();
    float vm[12], fov, aspect;
    const int view = al_view(now, vm, &fov, &aspect);
    ctl_lock(&al.mu);
    const int fresh = on && al.live_ns && now - al.live_ns < AL_FRESH_NS;
    buf_printf(&b, ",\"labels\":{\"on\":%s,\"prefixes\":", on ? "true" : "false");
    buf_str(&b, ptext);
    buf_printf(&b, ",\"placed\":%s,\"spawned\":", al.placed ? "true" : "false");
    buf_str(&b, stext);
    buf_printf(&b, ",\"aspect\":%.4f,\"fov_used\":%.2f", aspect, fov * 57.29578f);
    buf_printf(&b, ",\"range\":%g,\"max\":%d,\"hash\":%s,\"format\":\"%s\",\"colors\":\"%s\",\"named_only\":%s,\"names_count\":%d,\"names\":", al.range, al.max, al.hash ? "true" : "false",
               oot_al_format_name(al.fmt), oot_al_colors_name(al.colors), al.named_only ? "true" : "false", al.names ? al.names->n : 0);
    if (al.names && al.names_file[0]) buf_str(&b, al.names_file);
    else buf_puts(&b, al.names ? "\"\"" : "null");
    buf_printf(&b, ",\"fresh\":%s,\"view\":%s,\"shown\":%d,\"found\":%d,\"walked\":%d,\"walk_us\":%.1f,\"game_frame\":%lld,\"rows\":[",
               fresh ? "true" : "false", view ? "true" : "false", fresh ? al.n : 0, fresh ? al.found : 0, fresh ? al.walked : 0,
               fresh ? al.walk_us : 0.0f, fresh ? al.game_frame : 0LL);
    for (int i = 0; fresh && i < al.n; i++) {
        const OotAlRow *r = &al.row[i];
        char hex[24], dec[24];
        oot_al_hash_json(r->have, r->hash, hex, dec);
        buf_puts(&b, i ? ",{\"name\":" : "{\"name\":");
        buf_str(&b, r->name);
        char label[MKWVK_LABEL_LEN];
        oot_al_label_text2(r->name, r->have, r->hash, al.hash, al.fmt, al.names, label, sizeof label);
        buf_printf(&b, ",\"label\":");
        buf_str(&b, label);
        const unsigned col = oot_al_label_color(r->name, r->have, r->hash, al.colors, al.names);
        if (col) buf_printf(&b, ",\"kind\":\"%s\",\"color\":\"#%06x\"", oot_al_kind_name(oot_al_kind(r->name)), col & 0xffffffu);
        else buf_printf(&b, ",\"kind\":\"%s\",\"color\":null", oot_al_kind_name(oot_al_kind(r->name)));
        buf_printf(&b, ",\"hash\":%s,\"hash_id\":%s,\"dist\":%.2f,\"x\":%.3f,\"y\":%.3f,\"z\":%.3f", hex, dec, r->dist, r->x, r->y, r->z);
        float u = 0, w = 0, lift = 0;
        const int kind = view ? oot_al_anchor(vm, fov, aspect, r->x, r->y, r->z, AL_EYE_RANGE(al.range), &u, &w, &lift) : OOT_AL_OFF;
        if (kind == OOT_AL_OFF) buf_puts(&b, ",\"screen\":\"off\",\"u\":null,\"v\":null,\"lift\":null}");
        else buf_printf(&b, ",\"screen\":\"%s\",\"u\":%.4f,\"v\":%.4f,\"lift\":%.1f}", kind == OOT_AL_IN ? "in" : "edge", u, w, lift);
    }
    buf_puts(&b, "]}");
    ctl_unlock(&al.mu);
    reply_end(c, &b);
}
