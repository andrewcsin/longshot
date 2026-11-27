// Written by Longshot.exe mod types (and mod check --types) from its manifest's "requires" and "settings": do
// not edit; it is written again each time. The features the mod cannot run without (API 0.1): the types drop
// their null. Its settings: each id with its value's type.
export {};
declare module "longshot" {
  interface RequiredFeatures {
  }
  interface ModSettings {
    "fps_counter": 0 | 1 | 2 | 3 | 4 | 5;
    "fps_counter_position": 0 | 1 | 2 | 3;
    "fps_counter_size": 0 | 1 | 2 | 3;
    "version_and_hardware_at_every_level": boolean;
    "vram_line": boolean;
    "textures_line": boolean;
    "draws_line": boolean;
    "dispatches_line": boolean;
    "render_passes_line": boolean;
    "draws_skipped_line": boolean;
    "texture_uploads_line": boolean;
    "pipelines_built_line": boolean;
    "gpu_slot_waits_line": boolean;
    "queue_submits_line": boolean;
    "write-backs_line": boolean;
    "cpu_and_gpu_lines": boolean;
    "render_lines": boolean;
  }
}
