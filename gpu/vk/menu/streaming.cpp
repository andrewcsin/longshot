// Player control for the optional learned texture prefetch path.
#include "menu_module.h"

namespace mkwvk {
namespace {
const char* predictive_streaming_hint(int, int variant) {
    return variant <= 0 && getenv("RX_VK_PREDICT_STREAM")
        ? "RX_VK_PREDICT_STREAM chooses this for the current run. Remove it from longshot_env.txt or the environment to use the saved setting."
        : nullptr;
}
} // namespace

MENU_MODULE(streaming) {
    menu::tab("graphics")
        .row({.key = "predictive_streaming",
              .label = "Predictive texture streaming",
              .help = "Prepares likely next textures as Link moves or the camera turns, using a small local history. Applies after a restart.",
              .kind = menu::Kind::Toggle,
              .value = &opts.predictive_streaming,
              .lo = 0, .hi = 1,
              .restart = true,
              .preset_exempt = true,
              .locked = []() -> const char* { return predictive_streaming_hint(0, -1); },
              .hint = predictive_streaming_hint}, menu::after("gpu_device").order(10));
}
} // namespace mkwvk
