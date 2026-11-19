/* Author-written loopback gateway driver. Production mapper/session/menu, no guest game or real router. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#define main session_fixture_main
#include "coop_session_test.c"
#undef main
#include "coop_portmap.h"
#include "coop_state.h"
#include "../gpu/vk/vk_api.h"

int64_t hos_now_ns(void) { return (int64_t)coop_now_ns(); }
int hos_oot_coop_offer(CoopOffer *out) { memset(out, 0, sizeof *out); return 0; }   /* (no offer: and no stack garbage for the Co-op tab to read as its refusal) */
int hos_oot_coop_accept(uint32_t token) { (void)token; return 0; }
int hos_oot_coop_is_maker(void) { return 0; }
int hos_oot_coop_reset_pools(void) { return 0; }
int hos_oot_coop_remove_key(const char *key) { (void)key; return 0; }
int hos_oot_coop_contributors(CoopContributor *out, int cap) { (void)out; (void)cap; return 0; }
/* (what coop_menu.c reaches beyond the session: the game's co-op layers, none of them present in this fixture) */
const CoopFeatureRule *coop_feature_at(int index) { (void)index; return NULL; }
int coop_feature_present(const CoopRules *rules, int id, int *value) { (void)rules; (void)id; (void)value; return 0; }
int coop_profile_active(void) { return 0; }
const char *coop_profile_note(void) { return ""; }
void hos_coop_duel_menu_view(MkwVkCoopView *out, const CoopView *view, const CoopOffer *offer) { (void)out; (void)view; (void)offer; }
int hos_coop_duel_menu_ready(const char *digest, uint32_t epoch) { (void)digest; (void)epoch; return 0; }
int hos_oot_coop_kit_accept(const char *stamp, uint32_t token) { (void)stamp; (void)token; return 0; }
int hos_oot_coop_kit_token(char *out, size_t cap) { (void)out; (void)cap; return 0; }
int hos_oot_coop_players_mismatch(int member, uint64_t session) { (void)member; (void)session; return 0; }
int hos_oot_coop_players_snapshot(int id, CoopPos *out, uint64_t *age_ms) { (void)id; (void)out; (void)age_ms; return 0; }
int hos_oot_coop_downed_member(int id, uint8_t *state, uint32_t *left_s) { (void)id; *state = 0, *left_s = 0; return 0; }
int hos_oot_coop_presence_accept(uint32_t token) { (void)token; return 0; }
int hos_oot_coop_presentation(CoopRules *rules, uint32_t *members) { (void)rules; (void)members; return 0; }
int hos_oot_coop_rules_changed(void) { return 0; }
int hos_oot_coop_warp_ask(int member, const char *key) { (void)member; (void)key; return 0; }
void hos_oot_coop_warp_note(char *out, size_t cap) { if (cap) out[0] = 0; }
int hos_oot_destination(int index, const char **child, const char **adult) { (void)index; (void)child; (void)adult; return 0; }
int hos_save_profile_ask(int returning) { (void)returning; return 0; }
void hos_coop_menu_view(MkwVkCoopView *out);
void hos_coop_menu_status(char *out, size_t cap);

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    coop_lock_init(&log_lock);
    setvbuf(stdout, NULL, _IOLBF, 0);
    thread_join(thread_new(no_work, NULL));
    coop_sleep_ms(20);
    const int joining = !strcmp(argv[1], "join");   /* a session that Joins: coop_host and coop_portmap on, and no relay of its own */
    const int host = joining || !strcmp(argv[1], "host");
    const int ice = !strcmp(argv[1], "ice");        /* the mapper alone, as the direct paths' socket has it (coop_portmap_new_direct) */
    ini_set("coop_portmap", argv[2]);
    int before_files = files(), before_tasks = tasks();
    CoopPortmap *p = NULL;
    if (host) {
        /* This is a numeric loopback relay. The mapper's separate destination is set by the Python driver. */
        char server[64];
        snprintf(server, sizeof server, "127.0.0.1:%u", free_port());
        set_env("HOS_COOP", "1");
        set_env("HOS_COOP_HOST", "1");
        set_env("HOS_COOP_SERVER", server);
        set_env("HOS_COOP_AUTO", joining ? "join" : "create");
        set_env("HOS_COOP_ROOM", ROOM_SECRET);
        coop_init();
    } else p = ice ? coop_portmap_new_direct(24690) : coop_portmap_new(24680);
    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        unsigned long long now;
        if (sscanf(line, "step %llu", &now) == 1) {
            if (!host) coop_portmap_step(p, (uint64_t)now);
        } else if (sscanf(line, "release %llu", &now) == 1 && !host) {
            const uint64_t began = coop_now_ms();   /* what a release costs the thread that makes it */
            coop_portmap_release(p, (uint64_t)now);
            printf("ELAPSED %llu\n", (unsigned long long)(coop_now_ms() - began));
        } else if (!strcmp(line, "leave\n") && host) coop_command(COOP_CMD_LEAVE, NULL);
        else if (!strcmp(line, "make\n") && host) coop_command(COOP_CMD_CREATE, NULL);
        else if (!strcmp(line, "off\n") && host) coop_configure(0, "Maker", NULL);
        else if (!strcmp(line, "on\n") && host) coop_configure(1, "Maker", NULL);
        else if (!strcmp(line, "finish\n")) break;
        char status[96];
        if (host) {
            MkwVkCoopView view;
            int same = 0;
            for (int attempt = 0; attempt < 50 && !same; attempt++) {   /* (the relay's thread may change the status between the two reads: they are read again) */
                hos_coop_menu_view(&view);
                hos_coop_menu_status(status, sizeof status);
                same = !strcmp(view.status, status);
            }
            CHECK(same, "bridge status is the Co-op tab's exact text");
            printf("STATE %d\n", view.state);
        } else {
            uint8_t ip[4];
            uint16_t port;
            coop_portmap_status(p, status, sizeof status);
            if (coop_portmap_external(p, ip, &port)) printf("EXTERNAL %u.%u.%u.%u:%u\n", ip[0], ip[1], ip[2], ip[3], (unsigned)port);
            else printf("EXTERNAL none\n");
            printf("RELEASED %d\n", coop_portmap_done(p));
        }
        printf("STATUS %s\nDONE\n", status);
        fflush(stdout);   /* (the C runtime of Windows treats _IOLBF as fully buffered: the driver waits for this reply on a pipe) */
    }
    if (host) coop_shutdown();
    else { coop_portmap_finish(p); coop_portmap_free(p); }
    CHECK(WAIT_FOR(files() == before_files && tasks() == before_tasks, 3000), "mapping/session threads and sockets ended");
    CHECK(!log_count(ROOM_SECRET), "room secret absent from gateway log");
    if (log_text) fprintf(stderr, "%s", log_text);
    return fails != 0;
}
