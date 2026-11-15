/* The dense pose trace's file writer (host/coop_pose_trace.c) without the game: what each switch value arms, that nothing is
   made before the first record, every record kind, the size bound, and the failure paths. The program writes trace files
   into the folder it is given; tests/test_coop_pose_trace.py reads them back with an independent reader and checks every
   field. Exit status 0 when every check here passed. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_players.h"
#include "coop_pose_trace.h"

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); failures++; } } while (0)

static char dir[400];
static const char *at(const char *name) {
    static char path[8][512];
    static int k;
    char *p = path[k++ % 8];
    snprintf(p, 512, "%s/%s", dir, name);
    return p;
}
static long size_of(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fclose(f);
    return n;
}

static CoopPos pose(uint32_t pseq, uint32_t t_ms, const char *area, float x, float y, float z, float yaw, uint8_t flags) {
    CoopPos p = {.pseq = pseq, .t_ms = t_ms, .flags = flags, .pos = {x, y, z}, .yaw = yaw};
    snprintf(p.area, sizeof p.area, "%s", area);
    return p;
}

static void switches(void) {
    /* anything that is not a file name arms nothing, and nothing is ever made for it */
    static const char *const off[] = {NULL, "", "0", "off", "OFF", "false", "no"};
    for (unsigned i = 0; i < sizeof off / sizeof off[0]; i++) {
        static CoopPoseTrace t;
        memset(&t, 0, sizeof t);
        coop_pose_trace_arm(&t, off[i], 0);
        CHECK(!t.armed && !t.f);
        CoopPos me = pose(1, 1, "Forest", 1, 2, 3, 0.5f, COOP_POS_IN_WORLD);
        CHECK(!coop_pose_trace_begin(&t, 1000));
        coop_pose_trace_local(&t, 1000, &me);   /* (a no-op) */
        coop_pose_trace_close(&t);
        CHECK(!t.f && !t.records);
    }
    /* a file name arms it, and still makes nothing: the file is made by the first begin */
    static CoopPoseTrace t;
    memset(&t, 0, sizeof t);
    coop_pose_trace_arm(&t, at("lazy.bin"), 0);
    CHECK(t.armed && !t.f && size_of(at("lazy.bin")) < 0);
    CoopPos me = pose(1, 1, "Forest", 1, 2, 3, 0.5f, COOP_POS_IN_WORLD);
    coop_pose_trace_local(&t, 1000, &me);   /* (before begin: nothing is written, nothing is made) */
    CHECK(size_of(at("lazy.bin")) < 0 && !t.records);
    /* 1, on and true are switches that name no file: the caller's default file name, which is not made here */
    memset(&t, 0, sizeof t);
    coop_pose_trace_arm(&t, "1", 0);
    CHECK(t.armed && !strcmp(t.path, COOP_POSE_TRACE_DEFAULT_FILE) && !t.f);
    memset(&t, 0, sizeof t);
    coop_pose_trace_arm(&t, "on", 0);
    CHECK(t.armed && !strcmp(t.path, COOP_POSE_TRACE_DEFAULT_FILE));
}

static void records(void) {
    static CoopPoseTrace t;
    memset(&t, 0, sizeof t);
    coop_pose_trace_arm(&t, at("full.bin"), 0);
    CHECK(coop_pose_trace_begin(&t, 5000) && t.f && coop_pose_trace_begin(&t, 5000));   /* (a second begin is the same file) */
    coop_pose_trace_self(&t, 5000, 2, 3);
    CoopPos me = pose(0, 0, "Forest", 1.5f, 2.25f, -3.5f, 0.5f, COOP_POS_IN_WORLD | COOP_POS_LOADED | COOP_POS_ADULT);
    me.nslots = 2;
    snprintf(me.slot[0].node, sizeof me.slot[0].node, "Move"), me.slot[0].frame = 12.5f;
    snprintf(me.slot[1].node, sizeof me.slot[1].node, "Wait"), me.slot[1].frame = 0.25f;
    coop_pose_trace_local(&t, 5016, &me);
    me.pos[0] = 2.5f;
    coop_pose_trace_local(&t, 5033, &me);
    me.pseq = 7, me.t_ms = 5033;
    coop_pose_trace_sent(&t, 5033, &me);
    CoopPos they = pose(41, 4980, "Forest", 10.5f, 0.5f, 20.5f, -1.5f, COOP_POS_IN_WORLD);
    they.nslots = 4;
    for (int i = 0; i < 4; i++) {
        snprintf(they.slot[i].node, sizeof they.slot[i].node, i == 3 ? "Run" : "Move");
        they.slot[i].frame = (float)i + 0.5f;
    }
    coop_pose_trace_rx(&t, 5040, 2, 1, &they);
    they.pseq = 40;
    coop_pose_trace_rx(&t, 5041, 2, 0, &they);   /* an old one: refused, still traced */
    CoopPoseDrawn d = {.member = 2, .held = 0, .plays = 5, .at = pose(41, 4980, "Forest", 10.25f, 0.5f, 20.0f, -1.25f, COOP_POS_IN_WORLD)};
    d.at.nslots = 1;
    snprintf(d.at.slot[0].node, sizeof d.at.slot[0].node, "Move"), d.at.slot[0].frame = 3.75f;
    d.was[0] = 10.0f, d.was[1] = 0.5f, d.was[2] = 19.5f, d.was_valid = 1;
    d.info = (CoopPlaceInfo){.newest_pseq = 41, .newest_t_ms = 4980, .a_pseq = 40, .b_pseq = 41, .target_t_ms = 4960, .offset_ms = 12, .f = 0.25f, .n = 5, .at = COOP_PLACE_BETWEEN};
    coop_pose_trace_drawn(&t, 5050, &d);
    d.held = 1, d.was_valid = 0, d.info.at = COOP_PLACE_NEWEST;
    coop_pose_trace_drawn(&t, 5066, &d);
    CHECK(t.records == 8 && !t.dropped);
    coop_pose_trace_flush(&t, 5066);
    CHECK(size_of(at("full.bin")) > COOP_POSE_TRACE_HEADER);   /* (written without closing) */
    coop_pose_trace_close(&t);
    CHECK(!t.armed && !t.f);
    coop_pose_trace_local(&t, 6000, &me);   /* closed: a no-op */
}

static void bounded(void) {
    static CoopPoseTrace t;
    memset(&t, 0, sizeof t);
    coop_pose_trace_arm(&t, at("cap.bin"), 700);
    CHECK(coop_pose_trace_begin(&t, 100));
    CoopPos me = pose(1, 1, "Forest", 1, 2, 3, 0.5f, COOP_POS_IN_WORLD);
    me.nslots = 1;
    snprintf(me.slot[0].node, sizeof me.slot[0].node, "Wait");
    for (int i = 0; i < 1000 && t.armed; i++) coop_pose_trace_local(&t, 100 + (uint64_t)i * 16, &me);
    CHECK(!t.armed && !t.f && t.stop == COOP_POSE_TRACE_FULL);
    const long n = size_of(at("cap.bin"));
    CHECK(n > COOP_POSE_TRACE_HEADER && n <= 700);
    const uint64_t kept = t.records;
    coop_pose_trace_local(&t, 99999, &me);
    coop_pose_trace_close(&t);
    CHECK(t.records == kept && size_of(at("cap.bin")) == n);
}

static void failures_and_names(void) {
    static CoopPoseTrace t;
    memset(&t, 0, sizeof t);
    coop_pose_trace_arm(&t, at("no-such-folder/x.bin"), 0);
    CHECK(t.armed && !coop_pose_trace_begin(&t, 1) && !t.armed && t.stop == COOP_POSE_TRACE_OPEN_FAILED);
    CoopPos me = pose(1, 1, "Forest", 1, 2, 3, 0.5f, COOP_POS_IN_WORLD);
    coop_pose_trace_local(&t, 2, &me);
    CHECK(!t.records);
    /* more distinct names than the table holds: the later ones are 'other', nothing overflows, every record is still whole */
    memset(&t, 0, sizeof t);
    coop_pose_trace_arm(&t, at("names.bin"), 0);
    CHECK(coop_pose_trace_begin(&t, 1));
    for (int i = 0; i < 400; i++) {
        CoopPos p = pose(1, 1, "Forest", 1, 2, 3, 0.5f, COOP_POS_IN_WORLD);
        snprintf(p.area, sizeof p.area, "Map%03d", i);
        p.nslots = 1;
        snprintf(p.slot[0].node, sizeof p.slot[0].node, "Node%03d", i);
        coop_pose_trace_local(&t, 1 + (uint64_t)i, &p);
    }
    CHECK(t.armed && t.records >= 400);
    coop_pose_trace_close(&t);
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    snprintf(dir, sizeof dir, "%s", argv[1]);
    switches();
    records();
    bounded();
    failures_and_names();
    if (failures) {
        fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    puts("coop pose trace: writer checks passed");
    return 0;
}
