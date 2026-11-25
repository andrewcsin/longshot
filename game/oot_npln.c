/* (longshot) Zelda Notes: NPLN's gRPC channels without TLS, for the server the player sets (LONGSHOT_PORTER_HOST,
   host/nn_porter_net.c).

   NPLN's channel config takes its "use TLS" byte from one global (main 0x84D52761, 1 as shipped), which the endpoint
   config (0x82137740) reads through the pointer at 0x84CDB368. At 0 the channel builder (0x82133140) takes
   InsecureChannelCredentials: plain HTTP/2. Porter's start (0x83C559B0) calls nn::ssl::Initialize just before it builds
   the client, and the host calls game_online_start from there. */
#include "game_host.h"   /* (what the host gives the game: host/game_host.h) */

#define NPLN_USE_TLS 0x4D32761ULL       /* (from main's base) */
#define NPLN_USE_TLS_PTR 0x4CBB368ULL

void game_online_start(void) {
    const uint64_t flag = hos_main_base + NPLN_USE_TLS, ptr = hos_main_base + NPLN_USE_TLS_PTR;
    if (!hos_guest_range(flag, 1) || !hos_guest_range(ptr, 8) || G64(ptr) != flag) {
        hos_log_at(HOS_LOG_WARN, "porter: NPLN's TLS switch is not where this build has it: gRPC stays on TLS and will fail");
        return;
    }
    if (*(uint8_t *)GP(flag)) {
        *(uint8_t *)GP(flag) = 0;
        hos_log("porter: gRPC without TLS (NPLN's TLS switch cleared)");
    }
}
