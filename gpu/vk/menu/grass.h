#pragma once

#include <cstdint>

namespace mkwvk {
void grass_settings_init();
void grass_settings_tick(int64_t now);
void grass_settings_flush();
}
