/* longshot/world (Modding API spec 9): questions about the game's world itself. docs/dev/reference/world.md has where each
   one stands in the game.

     world.ray(from, to)   absent in this build (has() says false): the game's own synchronous collision query is known
                           from a read of the lifted code, but it takes the physics world's lock, and whether the main
                           thread may take that lock at the acquire phase (while the physics step may hold it) has not
                           been shown by a run. A mod written against it gets NotAvailableError (the bindings' feature
                           check, before this) and works on the first build that answers.

   modrt_game_has (services_game.c) says false for both features, so the bindings never call this. Called all the same
   (a test's stand-in game that says the feature is there), it answers null: no world to ask. */
#include <string.h>

#include "modrt_internal.h"

lsapi_status lsapi_impl_world_ray(lsapi_ctx *ctx, const lsapi_vec3 *from, const lsapi_vec3 *to, bool *present,
                                  lsapi_ray_hit *out) {
    (void)ctx, (void)from, (void)to;
    memset(out, 0, sizeof *out);
    *present = false;
    return LSAPI_OK;
}
