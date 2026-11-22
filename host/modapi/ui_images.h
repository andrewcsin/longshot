/* Script mods' UI: the images of a mod's own (an Image's src, a Canvas's image command), for host/modapi/ui.c. A PNG of the
   mod's folder, read and decoded by host/png_decode.c on a thread of the host's (one, made at the first image), capped by
   image and by mod, and handed to the renderer in the UI's snapshot (gpu/vk/modui_snapshot.h MkwVkUiImage), which uploads
   each image once as a texture (gpu/vk/vk_modui.cpp). assets/modding/docs/ui-channel.md, Images.

   An image is one file of one mod: the Image nodes and draw lists naming it share it. It has two kinds of holders, all on
   the game's main thread: the mod's tree (its nodes' props and its canvases' draw lists: "tree" references; while it has
   one, it is the mod's and counts against its bytes) and the snapshots that list it (their pixels: "snap" references). It
   is freed when it has neither, or, when the decoding thread has it at that moment, when the thread gives it back.

   The decoding thread only reads the image's root and path and writes its result under the lock; every state change the
   snapshot can see is made on the main thread (modui_images_frame), so a snapshot's view of an image never changes.

   With no mod showing an image nothing here runs: no thread, no allocation (docs/dev/reference/parity-gates.md, gate 5). */
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "../../gpu/vk/modui_snapshot.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The caps (spec 11.6's "16 MB of images"; host-enforced, assets/modding/docs/ui-channel.md) */
#define MODUI_IMAGES 64                       /* distinct image files a mod uses at once */
#define MODUI_IMAGE_FILE_BYTES (4u << 20)     /* one PNG file */
#define MODUI_IMAGE_SIDE 2048u                /* one image's width or height, pixels */
#define MODUI_IMAGE_BYTES (4u << 20)          /* one image decoded (RGBA8: 1024 x 1024, or 2048 x 512) */
#define MODUI_IMAGES_BYTES (16u << 20)        /* a mod's images decoded, all together */
#define MODUI_IMAGE_PATH 256                  /* a src's bytes */

typedef struct ModUiImage ModUiImage;

/* A mod's images (its ModUi's): the ones its tree holds, and the bytes of those decoded */
typedef struct ModUiImages {
    ModUiImage *list[MODUI_IMAGES];
    int n;
    size_t bytes;
    const char *root;         /* the mod's folder (its ModRt's root, which outlives this) */
    const char *mod_id;       /* (for the log) */
} ModUiImages;

/* Whether path names a PNG file of a mod's folder as a src may: 1 to 256 bytes of parts split by '/', each of a-z, A-Z,
   0-9, '.', '_' and '-' and neither "." nor "..", ending ".png" (any case). 0 with why */
int modui_image_path_ok(const char *path, char *why, size_t cap);
/* One more tree reference to the mod's image of path, made when the mod has none (its decoding starts at the next
   modui_images_frame). NULL with why: a path modui_image_path_ok refuses, or a new image past MODUI_IMAGES, or no memory */
ModUiImage *modui_image_get(ModUiImages *set, const char *path, char *why, size_t cap);
void modui_image_hold(ModUiImage *img);
/* One tree reference fewer: the last takes it out of its mod's images (and their bytes) */
void modui_image_drop(ModUiImage *img);
/* A snapshot's reference (its pixels kept for it) */
void modui_image_snap_hold(ModUiImage *img);
void modui_image_snap_drop(ModUiImage *img);
/* As the snapshot shows it now */
void modui_image_view(const ModUiImage *img, MkwVkUiImage *out);
uint32_t modui_image_id(const ModUiImage *img);
/* (the snapshot being built: the image's index in it, when mark is the build's) */
int *modui_image_snap_slot(ModUiImage *img, uint64_t mark);

/* Main thread, once a frame (modui_frame_end): the new images' decoding queued, the decoded ones taken (counted against
   their mod: past MODUI_IMAGES_BYTES one fails), the ones nothing holds freed. 1 when an image a snapshot may list changed */
int modui_images_frame(void);
/* The mod is gone: its images are no longer its (a snapshot may still hold them) */
void modui_images_gone(ModUiImages *set);
/* (tests) Until nothing is queued or being decoded; then modui_images_frame takes the results */
void modui_images_settle(void);

#ifdef __cplusplus
}
#endif
