/* (longshot) HOS_RX_TRACE's recorder (host/rx_trace.c), as host/rx_backend.c calls it: one call beside each call the
   host makes to the renderer, in the same place and with the same arguments, made only while rx_trace_on is set. A run
   that does not record pays the test of that one variable per call and nothing else.

   rx_trace_on is 1 from rx_start (rx_trace_init) until the trace is written when HOS_RX_TRACE and HOS_RX_TRACE_AT are
   set, and 0 for good otherwise. */
#ifndef RX_TRACE_H
#define RX_TRACE_H
#include <stddef.h>
#include <stdint.h>

#include "../gpu/render/rx_nvn.h"
#include "../gpu/vk/vk_api.h"

extern int rx_trace_on;
void rx_trace_init(void);

void rx_trace_submit(const uint64_t *handles, int n, uint64_t queue, int with_queue);
void rx_trace_present(const nvn_tex *t, const int crop[4]);
void rx_trace_presented(void);   /* (after the renderer made that present: the snapshot is taken here) */
void rx_trace_finish(void);
void rx_trace_event_signal(uint64_t gpu, uint32_t value);
void rx_trace_register_texture(int id, const nvn_tex *t, const nvn_view *v);
void rx_trace_register_sampler(int id, const nvn_samp_par *p);
void rx_trace_texture_created(const nvn_tex *t);
void rx_trace_texture_released(const nvn_tex *t);
void rx_trace_program_created(const nvn_prog *p);
void rx_trace_program_released(const nvn_prog *p);
void rx_trace_read_texels(const nvn_tex *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *dst,
                          uint64_t row, uint64_t img);
void rx_trace_write_texels(const nvn_tex *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *src,
                           uint64_t row, uint64_t img);
void rx_trace_invalidate(uint64_t gpu, uint64_t size);
void rx_trace_pool_created(uint64_t gpu, uint64_t size);
void rx_trace_vmap_changing(uint64_t gpu, uint64_t size);
void rx_trace_guest_freed(uint64_t lo, uint64_t hi);

/* (host/rx_backend.c, for the recorder) the write marks of every GPU-visible range, read and cleared, as the
   renderer's own collection takes them; ranges is the caller's room for max of them. -1: a build without the marks */
int64_t rx_trace_collect(uint64_t (*ranges)[2], int max, uint32_t **pages);
/* (host/rx_backend.c, for the recorder) MkwVkRenderer.trace_images_capture of the renderer in use: the images the GPU
   wrote, each handed to take. -1: no Vulkan back end, or it cannot now (it says why in the log) */
int rx_trace_images(int (*take)(void *ctx, const MkwVkTraceImage *image, const void *texels), void *ctx);
#endif
