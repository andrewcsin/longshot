#ifndef PHYSICS_SUPPORT_H
#define PHYSICS_SUPPORT_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t padding_block, round_block; /* guest addresses */
    uint32_t first_label[4];
    int8_t three_way[8];
    uint32_t grouping_verified;
} PhysicsSupportTables;

typedef struct {
    uint64_t descriptor, direction, result;
    PhysicsSupportTables tables;
    uint32_t flush_to_zero, status_already_set;
    void *(*range)(uint64_t address, uint64_t length);
} PhysicsSupportCall;

enum PhysicsSupportAnswer {
    PHYSICS_SUPPORT_DONE = 1,
    PHYSICS_SUPPORT_RANGE = -1,
    PHYSICS_SUPPORT_COUNT = -2,
    PHYSICS_SUPPORT_FLOAT = -3,   /* required under FZ for a projection product in [2^-126 - 2^-150, 2^-126) */
    PHYSICS_SUPPORT_GROUPING = -4
};

int physics_support(const PhysicsSupportCall *call, uint32_t *raised);

#ifdef __cplusplus
}
#endif
#endif
