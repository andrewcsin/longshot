/* (longshot) The map-lights feed's reading of the editor's values as the game's files' (host/map_lights.h). PROVEN by the study's live round
   (docs/development.md; the figures are from runs and fit within 0.2 percent), each in one named function:

   The record the lit programs read, with e = the light block's exposure scale (0.00534 at the test place, 0.003916 at another: it differs by place) and
   luma(c) = 0.29891 R + 0.58661 G + 0.11448 B:
     colour of a spot    Intensity x e x c / luma(c)          (a point: the same divided by SourceRadius^2)
     1 / range           range = sqrt(Intensity x e / 0.3)     DERIVED: the file does not say it, and a write of it is read as the derived value again
     cosines             cos(InnerAngle), cos(OuterAngle)      (half angles in degrees as the file says them)
     near fade           SourceAttenuationDistance
     direction of a spot (sin(lat) sin(lon), -cos(lat), sin(lat) cos(lon)), degrees as written; (0, 0) is (0, -1, 0)
   Checked on a spot at 500, colour (1, 0, 0), angles 37 and 53 (record colour 8.9331, range 2.983, cosines 0.79864 and 0.60181), a spot at 125 and 6500 K,
   a point at 200 with a source radius of 0.22 and a rig point at 150 and 0.17. Plain RGB (`Color`, IsUseColorTemperature false) gave records in exactly
   its ratios.

   So the editor's intensity IS the file's Intensity, its range is not written for the range (the editor's `range` of a spot is the near fade distance, as the
   editor shows a shipped light), and the angles are the files'. The editor's own fields map one to one. */
#pragma once
#include <math.h>

/* PROVEN: plain RGB in `Color` with IsUseColorTemperature false; the game divides it by its luma itself */
static inline void ml_units_color(const float rgb[3], float out[4]) {
    for (int i = 0; i < 3; i++) out[i] = rgb[i] > 0.0f ? rgb[i] : 0.0f;
    out[3] = 1.0f;
}

/* PROVEN: the file's Intensity is the editor's intensity (0 and below: 0, the game's off form) */
static inline float ml_units_intensity(float intensity) { return intensity > 0.0f ? intensity : 0.0f; }

/* PROVEN (the placed spot; a rig spot is read the same way, [inferred]): Latitude and Longitude of an axis. The inverse of
   (sin(lat) sin(lon), -cos(lat), sin(lat) cos(lon)): lat = acos(-y) in 0..180, lon = atan2(x, z); an axis straight down is (0, 0). *lost is 0 (every
   direction can be said) */
static inline void ml_units_angles(const float dir[3], float *latitude, float *longitude, float *lost) {
    const float len = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    float x = dir[0], y = dir[1], z = dir[2];
    if (!(len > 1e-6f)) x = 0.0f, y = -1.0f, z = 0.0f;   /* (no direction: straight down) */
    else x /= len, y /= len, z /= len;
    const float cy = y < -1.0f ? -1.0f : y > 1.0f ? 1.0f : y;
    *latitude = acosf(-cy) * 57.29577951f;
    *longitude = (x * x + z * z) > 1e-12f ? atan2f(x, z) * 57.29577951f : 0.0f;
    *lost = 0.0f;
}

/* PROVEN: the cone's half angles as the file says them; the game wants an outer angle above the inner and below 90 */
static inline void ml_units_cone(float inner, float outer, float *i, float *o) {
    float a = inner > 0.0f ? inner : 0.0f, b = outer > 0.0f ? outer : 0.0f;
    if (b > 89.0f) b = 89.0f;
    if (a > b) a = b;
    *i = a, *o = b;
}
