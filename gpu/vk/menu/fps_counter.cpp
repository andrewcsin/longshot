// The Insert menu's FPS counter rows (#1633): on the Gameplay tab, first (before Menu size), the counter's level, corner and size
// and the row that opens its details page; on that page, the version at every level and each of the Dev level's lines
// (opts.fps_dev_show, in fps_stats.h's DevLine order, then the footer's CPU, GPU and driver, and render lines).
#include "menu_module.h"

#include "fps_stats.h"
#include <string>

#ifndef MENU_LAYOUT_ONLY
#include "menu/settings_apply.h"   // (#2434 f: MENU_SETTINGS)
#endif

namespace mkwvk {



#ifndef MENU_LAYOUT_ONLY
// (#2434 f: these rows' values from the game's snapshot; they have no effect of their own, the renderer reads them where it uses them)
MENU_SETTINGS(fps_counter_rows, "fps_counter", "fps_counter_position", "fps_counter_size", "version_and_hardware_at_every_level", "vram_line", "textures_line", "draws_line", "dispatches_line", "render_passes_line", "draws_skipped_line", "texture_uploads_line", "pipelines_built_line", "gpu_slot_waits_line", "queue_submits_line", "write-backs_line", "cpu_and_gpu_lines", "render_lines") {
    take_setting(opts.show_fps, now.fps_counter, 0, fps_stats::kLevels - 1);
    take_setting(opts.fps_corner, now.fps_counter_position, 0, 3);
    take_setting(opts.fps_size, now.fps_counter_size, 0, 3);
    take_setting(opts.fps_version_always, now.version_and_hardware_at_every_level, 0, 1);
    take_setting(opts.fps_dev_show[0], now.vram_line, 0, 1);
    take_setting(opts.fps_dev_show[1], now.textures_line, 0, 1);
    take_setting(opts.fps_dev_show[2], now.draws_line, 0, 1);
    take_setting(opts.fps_dev_show[3], now.dispatches_line, 0, 1);
    take_setting(opts.fps_dev_show[4], now.render_passes_line, 0, 1);
    take_setting(opts.fps_dev_show[5], now.draws_skipped_line, 0, 1);
    take_setting(opts.fps_dev_show[6], now.texture_uploads_line, 0, 1);
    take_setting(opts.fps_dev_show[7], now.pipelines_built_line, 0, 1);
    take_setting(opts.fps_dev_show[8], now.gpu_slot_waits_line, 0, 1);
    take_setting(opts.fps_dev_show[9], now.queue_submits_line, 0, 1);
    take_setting(opts.fps_dev_show[10], now.write_backs_line, 0, 1);
    take_setting(opts.fps_dev_show[11], now.cpu_and_gpu_lines, 0, 1);
    take_setting(opts.fps_dev_show[12], now.render_lines, 0, 1);
}
#endif

} // namespace mkwvk
