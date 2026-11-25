// The Insert menu's Headset row (docs/dev/reference/headset.md): the Graphics tab's last section, after GPU device. Read at the
// start alone (vk_headset.cpp asked): the instance and the device are made with what the headset's runtime asks for.
#include "menu_module.h"

namespace mkwvk {

MENU_MODULE(headset) {
    menu::tab("graphics")
        .row({.key = "headset",
              .label = "Headset",
              .help = "The game in an OpenXR headset. Applies after a restart.",
              .kind = menu::Kind::Toggle,
              .value = &opts.headset,
              .lo = 0, .hi = 1,
              .restart = true,
              .preset_exempt = true}, menu::after("gpu_device"));
}

} // namespace mkwvk
