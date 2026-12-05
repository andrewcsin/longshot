/* Compile the gated kernel once. The frame contains the last *individual* projected sphere. */
#include "bounds_bsphere.c"

int bounds_project_frame_sphere(const uint8_t *sphere, const uint8_t *matrix, int fz, uint8_t *out) {
    Centre centre;
    float radius;
    if (!place_sphere(sphere, matrix, fz, &centre, &radius))
        return 0;
    store_centre(out, centre);
    memcpy(out + 16, &radius, sizeof radius);
    return 1;
}
