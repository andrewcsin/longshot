/* (longshot) The pure part of the bridge's `aim` (host/control_aim.inc, hos_main.c oot_aim_cast): the ray from the gameplay view
   through a point of the picture, the collision layers by name, what a hit's normal says (floor, wall, ceiling) and which way a
   thing on that surface faces, the pad's nudge of a placed point, and the ring of place and nudge events the pad and F2 leave for a
   client to poll. No game in here: tests/oot_aim_test.c runs them in a second (tests/test_oot_aim.py).

   The layer names are the game's own, in the order its executable keeps them (a block of strings from "Object" to
   "CameraAlphaCtrlCheck" at 0x83f10210): 22 names, and the ray filters the game builds start with a mask of 0x3fffff (22 bits), clear
   bits 14 and 15 (NoHit, CustomReceiver) after taking a premade mask, and cast the generic node's ray in layer 14 (NoHit). That the
   bit of a name is its place in that block is read from the code (QueryPhysicsCastRayEntity's mask is built as 1 << layer for each
   of its LayerEntities, nx2 disasm 0x82ac5430), not seen in a game. */
#ifndef OOT_AIM_H
#define OOT_AIM_H
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define OOT_AIM_LAYERS 22
static const char *const oot_aim_layer_names[OOT_AIM_LAYERS] = {
    "Object", "SmallObject", "GroundObject", "Player", "Character", "Water", "GroundHighRes", "GroundHighResSmooth",
    "GroundHighResRough", "GroundStaticTree", "HitOnlyGround", "CharacterSight", "CameraSight", "CameraBody", "NoHit",
    "CustomReceiver", "Fluid", "Smoke", "Gas", "LowTree", "IK", "CameraAlphaCtrlCheck",
};
/* the presets: solid (the default: the ground and objects, no characters, sensors, sight or water), all (every layer but Player,
   NoHit and CustomReceiver: enemies and water too) */
#define OOT_AIM_SOLID ((1ull << 0) | (1ull << 1) | (1ull << 2) | (1ull << 6) | (1ull << 7) | (1ull << 8) | (1ull << 9) | (1ull << 10) | (1ull << 19))
#define OOT_AIM_ALL (0x3fffffull & ~((1ull << 3) | (1ull << 14) | (1ull << 15)))
#define OOT_AIM_RAY_LAYER 0   /* (the ray's own layer. The CastRay node's 14 (NoHit) never hit in a game, nor 5; 0, 1, 2, 10 and 20 hit correctly (tester, 23 Nov)) */

static inline int oot_aim_ieq(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x != y) return 0;
    }
    return b[n] == 0;
}
/* "solid", "all", or names (case ignored) and bit numbers 0..21 separated by commas or spaces, "+" between them as well; "" the
   default (solid). 1 with *mask, 0 a word that is none of these */
static inline int oot_aim_layers_parse(const char *s, uint64_t *mask) {
    uint64_t m = 0;
    int words = 0;
    while (s && *s) {
        while (*s == ',' || *s == ' ' || *s == '+' || *s == '|') s++;
        const char *e = s;
        while (*e && *e != ',' && *e != ' ' && *e != '+' && *e != '|') e++;
        const size_t n = (size_t)(e - s);
        if (!n) break;
        words++;
        int found = 0;
        if (oot_aim_ieq(s, "solid", n)) m |= OOT_AIM_SOLID, found = 1;
        else if (oot_aim_ieq(s, "all", n)) m |= OOT_AIM_ALL, found = 1;
        for (int i = 0; !found && i < OOT_AIM_LAYERS; i++)
            if (oot_aim_ieq(s, oot_aim_layer_names[i], n)) m |= 1ull << i, found = 1;
        if (!found && n <= 2 && s[0] >= '0' && s[0] <= '9' && (n == 1 || (s[1] >= '0' && s[1] <= '9'))) {
            const int b = n == 1 ? s[0] - '0' : (s[0] - '0') * 10 + s[1] - '0';
            if (b < OOT_AIM_LAYERS) m |= 1ull << b, found = 1;
        }
        if (!found) return 0;
        s = e;
    }
    *mask = words ? m : OOT_AIM_SOLID;
    return m != 0 || !words;
}
/* the mask's names, comma separated */
static inline void oot_aim_layers_text(uint64_t mask, char *out, size_t cap) {
    size_t used = 0;
    if (cap) out[0] = 0;
    for (int i = 0; i < OOT_AIM_LAYERS && cap; i++)
        if (mask >> i & 1) {
            const int w = snprintf(out + used, cap - used, "%s%s", used ? "," : "", oot_aim_layer_names[i]);
            if (w < 0 || (size_t)w >= cap - used) break;
            used += (size_t)w;
        }
}

/* The ray through a point of the picture (u across, w down, shares of it, 0.5 0.5 its centre) from the gameplay view (3x4, rows
   right, up and back with their translations, world to camera, the camera looking down -z, as the labels take it), vertical
   field of view fov (radians) and aspect (width over height): *eye the camera's place in the world, *dir a unit direction. 0 when
   the view is not usable */
static inline int oot_aim_view_ray(const float v[12], float fov, float aspect, float u, float w, float eye[3], float dir[3]) {
    if (!(fov > 0.01f && fov < 3.0f) || !(aspect > 0.1f) || !(u >= 0.0f && u <= 1.0f) || !(w >= 0.0f && w <= 1.0f)) return 0;
    for (int i = 0; i < 3; i++) eye[i] = -(v[i] * v[3] + v[4 + i] * v[7] + v[8 + i] * v[11]);
    const float ty = tanf(fov * 0.5f), tx = ty * aspect;
    const float cx = (2.0f * u - 1.0f) * tx, cy = (1.0f - 2.0f * w) * ty, cz = -1.0f;
    float n = 0;
    for (int i = 0; i < 3; i++) dir[i] = v[i] * cx + v[4 + i] * cy + v[8 + i] * cz, n += dir[i] * dir[i];
    n = sqrtf(n);
    if (!(n > 1e-6f) || !isfinite(n) || !isfinite(eye[0]) || !isfinite(eye[1]) || !isfinite(eye[2])) return 0;
    for (int i = 0; i < 3; i++) dir[i] /= n;
    return 1;
}

/* What a hit's normal says: floor (pointing up, y above 0.7), ceiling (y below -0.7), wall (|y| below 0.3), slope otherwise;
   "none" for a normal that is not one (length far from 1) */
static inline const char *oot_aim_surface(const float n[3]) {
    const float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (!(l > 0.5f && l < 1.5f)) return "none";
    const float y = n[1] / l;
    return y > 0.7f ? "floor" : y < -0.7f ? "ceiling" : fabsf(y) < 0.3f ? "wall" : "slope";
}
/* The yaw (radians; 0 toward +z, pi/2 toward +x, as the bridge's spawn --yaw takes it) of a thing standing on the surface facing
   away from it: the normal across the ground. *ok 0 for a floor or ceiling (|y| of the unit normal above 0.7, as oot_aim_surface
   says: no facing; a vaulted ceiling's slope used to give one), and for a normal that is not one: 0 given */
static inline float oot_aim_yaw_out(const float n[3], int *ok) {
    const float h = sqrtf(n[0] * n[0] + n[2] * n[2]), l = sqrtf(h * h + n[1] * n[1]);
    *ok = h > 0.05f && l > 0.5f && l < 1.5f && fabsf(n[1] / l) <= 0.7f;
    return *ok ? atan2f(n[0], n[2]) : 0.0f;
}

/* Which way a thing placed at a hit faces (the user, hands-on 17: enemies must face Link, not the way he faces): on a wall (|ny| below
   0.3) away from the wall, as oot_aim_yaw_out (*how "out"); on a floor, a slope or a ceiling toward Link (*how "link"): the yaw
   from the hit to link (same convention, 0 toward +z, pi/2 toward +x). *ok 0 (and 0 given) when there is none: a wall with no usable
   normal, or Link standing within 5 cm (across the ground) of the hit, or link_ok 0 */
static inline float oot_aim_yaw_face(const float n[3], const float pos[3], const float link[3], int link_ok, int *ok, const char **how) {
    const char *surf = oot_aim_surface(n);
    *ok = 0, *how = "none";
    if (!strcmp(surf, "wall")) {
        int o = 0;
        const float y = oot_aim_yaw_out(n, &o);
        if (o) return *ok = 1, *how = "out", y;
        return 0.0f;
    }
    if (!strcmp(surf, "none") || !link_ok) return 0.0f;
    const float dx = link[0] - pos[0], dz = link[2] - pos[2];
    if (!(sqrtf(dx * dx + dz * dz) > 0.05f) || !isfinite(dx) || !isfinite(dz)) return 0.0f;
    return *ok = 1, *how = "link", atan2f(dx, dz);
}

/* The aim's buttons (the user's hands-on 17: ZL is the target button and the ZL+ZR+A combo did not fire). The game's own name
   for B on this layout is "put away" (the in-game prompt with a bomb out; the daurosk notes' bindings: ZL target, ZR item, A dash,
   B put away, X jump, Y attack; read from those notes and the prompts, not seen with the aim on). While the marker is on and the
   game is in play, the place button (default B) places at the crosshair and the remove button (default B again: then a tap
   places, a hold of OOT_AIM_HOLD_NS removes) removes the nearest marker; the button is kept from the game so it does not put the
   weapon away. Names: A B X Y L R ZL ZR PLUS MINUS LS RS UP DOWN LEFT RIGHT, or none. */
#define OOT_AIM_HOLD_NS 600000000LL
static inline int oot_aim_button_parse(const char *s, uint64_t *mask) {
    static const struct { const char *n; int bit; } t[] = {{"A", 0}, {"B", 1}, {"X", 2}, {"Y", 3}, {"LS", 4}, {"RS", 5}, {"L", 6}, {"R", 7}, {"ZL", 8}, {"ZR", 9},
                                                          {"PLUS", 10}, {"MINUS", 11}, {"LEFT", 12}, {"UP", 13}, {"RIGHT", 14}, {"DOWN", 15}};
    if (!s) return 0;
    const size_t n = strlen(s);
    if (oot_aim_ieq(s, "none", n)) return *mask = 0, 1;
    for (size_t i = 0; i < sizeof t / sizeof *t; i++)
        if (oot_aim_ieq(s, t[i].n, n) && n) return *mask = 1ull << t[i].bit, 1;
    return 0;
}
enum { OOT_AIM_BTN_NONE = 0, OOT_AIM_BTN_PLACE = 1, OOT_AIM_BTN_REMOVE = 2 };
typedef struct {
    uint64_t was;
    int64_t down_ns;
    int fired;   /* (the hold's remove was already made for this press) */
} OotAimBtn;
/* One read of the pad's buttons: the action it makes (OOT_AIM_BTN_*) and *swallow, the bits to keep from the game. place and remove
   the masks (0 none). The same mask for both: a press shorter than hold_ns places when it is let go, held that long it removes (once,
   at that moment). Different masks: a press places, the other removes, at once */
static inline int oot_aim_btn_step(OotAimBtn *s, uint64_t buttons, int64_t now, uint64_t place, uint64_t remove, int64_t hold_ns, uint64_t *swallow) {
    int act = OOT_AIM_BTN_NONE;
    *swallow = (place | remove) & buttons;
    if (place && place == remove) {
        const int down = (buttons & place) != 0, was = (s->was & place) != 0;
        if (down && !was) s->down_ns = now, s->fired = 0;
        else if (down && !s->fired && now - s->down_ns >= hold_ns) s->fired = 1, act = OOT_AIM_BTN_REMOVE;
        else if (!down && was && !s->fired) act = OOT_AIM_BTN_PLACE;
        if (!down && was) *swallow = 0;
    } else {
        const uint64_t fresh = buttons & ~s->was;
        if (place && (fresh & place)) act = OOT_AIM_BTN_PLACE;
        else if (remove && (fresh & remove)) act = OOT_AIM_BTN_REMOVE;
    }
    s->was = buttons;
    return act;
}

/* The pad's nudge (while the aim pad is held, host/control_aim.inc): the d-pad moves across the ground relative to the camera (right
   and forward from the view's right and back rows, flattened and made unit; up the screen is forward), X and Y up and down, by
   step metres. dpad: 1 left, 2 up, 4 right, 8 down, 16 raise, 32 lower. *d the move; 0 none (no button, or a view looking straight
   down with no right row across the ground) */
static inline int oot_aim_nudge(const float v[12], unsigned dpad, float step, float d[3]) {
    d[0] = d[1] = d[2] = 0;
    float rx = v[0], rz = v[2], fx = -v[8], fz = -v[10];
    float rl = sqrtf(rx * rx + rz * rz), fl = sqrtf(fx * fx + fz * fz);
    if (!(rl > 1e-3f)) return 0;
    rx /= rl, rz /= rl;
    if (fl > 1e-3f) fx /= fl, fz /= fl;
    else fx = -rz, fz = rx;   /* (looking straight down: forward is the right row turned a quarter) */
    const float right = (float)((dpad & 4 ? 1 : 0) - (dpad & 1 ? 1 : 0)), fwd = (float)((dpad & 2 ? 1 : 0) - (dpad & 8 ? 1 : 0));
    const float up = (float)((dpad & 16 ? 1 : 0) - (dpad & 32 ? 1 : 0));
    d[0] = step * (right * rx + fwd * fx), d[1] = step * up, d[2] = step * (right * rz + fwd * fz);
    return right != 0 || fwd != 0 || up != 0;
}

/* One cast, from the game side (hos_main.c oot_aim_cast) to the bridge (host/control_aim.inc): the ray (eye or start, unit dir,
   range), whether it hit, where, the surface's normal there, the distance along the ray, the game's material numbers of the hit
   (the query's +0x48 and +0x4c, the generic CastRay node's HitMaterial and HitSubMaterial) and the float the RayCastEntity node
   hands out beside them (+0x40), what it cost, the map, and the layers it was cast against */
typedef struct {
    int ok, hit;
    float start[3], dir[3], range, pos[3], normal[3], dist, game_float, cast_us;
    unsigned material, sub_material;
    unsigned long long layers;
    int ray_layer;
    long long game_frame;
    char map[64];
    float link[3];   /* Link's place when it was cast (the facing of what is placed is toward him) */
    int link_ok;
} OotAimHit;

/* The events the pad and F2 leave (host/control_aim.inc): a place (the aim's hit when it was asked) or a nudge (a move for the last
   placed thing), numbered from 1, the newest OOT_AIM_EVENTS kept; a client asks for those after the last number it saw */
#define OOT_AIM_EVENTS 64
enum { OOT_AIM_PLACE = 1, OOT_AIM_NUDGE = 2, OOT_AIM_UNDO = 3, OOT_AIM_REMOVE = 4 };
typedef struct {
    unsigned seq;
    int kind, hit, yaw_ok, link_ok, face_ok;
    float pos[3], normal[3], d[3], dist, yaw, link[3], yaw_face;   /* (a remove event: the hit it was made at; face: oot_aim_yaw_face) */
    char face_how[8];
    char map[64], surface[12], via[8];
    long long ms;   /* (the time it was made, ms since the epoch) */
} OotAimEvent;
typedef struct {
    unsigned next;   /* (the number the next one gets, from 1) */
    OotAimEvent e[OOT_AIM_EVENTS];
} OotAimRing;
static inline unsigned oot_aim_push(OotAimRing *r, const OotAimEvent *ev) {
    if (!r->next) r->next = 1;
    OotAimEvent *slot = &r->e[r->next % OOT_AIM_EVENTS];
    *slot = *ev;
    slot->seq = r->next++;
    return slot->seq;
}
/* the events numbered above since, oldest first, into out (at most cap): their count; *lost those already gone from the ring */
static inline int oot_aim_since(const OotAimRing *r, unsigned since, OotAimEvent *out, int cap, unsigned *lost) {
    *lost = 0;
    if (!r->next) return 0;
    const unsigned last = r->next - 1, first = r->next > OOT_AIM_EVENTS ? r->next - OOT_AIM_EVENTS : 1;
    unsigned from = since + 1;
    if (from < first) *lost = first - from, from = first;
    int n = 0;
    for (unsigned s = from; s <= last && n < cap; s++) out[n++] = r->e[s % OOT_AIM_EVENTS];
    return n;
}
#endif
