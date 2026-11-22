// (longshot) The renderer's side of the switches that change during a run (host/switch_store.h, gpu/vk/switches_live.def).
// The host keeps every listed switch's text; the renderer reads it through MkwVkHost (version 45: sw_env, sw_gen), as the
// host's readers do: a reader keeps its value with its own rule, default and clamps, and works it out again when the store's
// generation has moved:
//
//     static int v;
//     static unsigned seen;
//     if (const unsigned g = vk_sw_due(&seen)) {   (0: the kept value is the current one)
//         v = vk_sw_int("RX_VK_BATCH_MAX", 32);
//         vk_sw_seen(&seen, g);
//     }
//
// A use costs two loads, and no read takes a lock. A changed value reaches each reader at its next use, wherever in a frame
// that is: the renderer's listed switches are those whose every use stands alone (a draw's bind, a poll, a budget compared at a
// pass), so a frame whose draws see both values is a frame that ran with both. With a host older than 45 (or none yet), the
// text is the environment's and the generation never moves: the switch is read once, as before.
#pragma once

#include <cstdlib>

#include "compat/longshot_env.h"
#include "vk_api.h"

namespace mkwvk {
extern const MkwVkHost* host;   // (vk_internal.h: the host's table, copied at the start)
}

/// The text the game reads now for a listed switch; nullptr: unset
inline const char* vk_sw_env(const char* name) {
    const MkwVkHost* h = mkwvk::host;
    return h && h->version >= 45 && h->sw_env ? h->sw_env(name) : getenv(name);   // (unqualified: a check's own getenv applies)
}
inline unsigned vk_sw_generation() {
    const MkwVkHost* h = mkwvk::host;
    return h && h->version >= 45 && h->sw_gen ? __atomic_load_n(h->sw_gen, __ATOMIC_ACQUIRE) : 1u;
}
/// The generation to work a kept value out at, when it is not the one the value was worked out at; 0 when it is
inline unsigned vk_sw_due(const unsigned* seen) {
    const unsigned g = vk_sw_generation();
    return __atomic_load_n(seen, __ATOMIC_ACQUIRE) == g ? 0 : g;
}
inline void vk_sw_seen(unsigned* seen, unsigned g) { __atomic_store_n(seen, g, __ATOMIC_RELEASE); }
/// The switches' rules (longshot_env.h) on that text
inline bool vk_sw_on(const char* name) {
    const char* v = vk_sw_env(name);
    return v && !env_value_off(v);
}
inline int vk_sw_int(const char* name, int def) {
    const char* v = vk_sw_env(name);
    if (!v || !*v) return def;
    char* end;
    const long n = std::strtol(v, &end, 0);
    return end == v ? def : (int)n;
}
