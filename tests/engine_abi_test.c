/* The engine API's C layout (gpu/vk/engine_api.h), one "NAME value" line each: its constants, every struct's size and
   every member's offset. tests/test_engine_abi.py compares the lines with the constants of
   game/crates/host-sys/src/gfx_engine.rs, whose own compile-time checks hold the Rust mirror to them. */
#include <stddef.h>
#include <stdio.h>

#include "engine_api.h"

#define LINE(name, value) printf("%s %llu\n", name, (unsigned long long)(value))

int main(void) {
    LINE("MKWVK_ENGINE_VERSION", MKWVK_ENGINE_VERSION);
    LINE("MKWVK_ENG_STAGES", MKWVK_ENG_STAGES);
    LINE("MKWVK_ENG_UNIFORM", MKWVK_ENG_UNIFORM);
    LINE("MKWVK_ENG_STORAGE", MKWVK_ENG_STORAGE);
    LINE("MKWVK_ENG_TEXTURE", MKWVK_ENG_TEXTURE);
    LINE("MKWVK_ENG_IMAGE", MKWVK_ENG_IMAGE);
    LINE("MKWVK_ENG_SAMPLER", MKWVK_ENG_SAMPLER);

    LINE("SIZE_RANGE", sizeof(MkwVkEngRange));
    LINE("OFF_RANGE_ADDRESS", offsetof(MkwVkEngRange, address));
    LINE("OFF_RANGE_SIZE", offsetof(MkwVkEngRange, size));

    LINE("SIZE_LIST_DESC", sizeof(MkwVkEngListDesc));
    LINE("OFF_LIST_DESC_CENSUS_SITE", offsetof(MkwVkEngListDesc, census_site));
    LINE("OFF_LIST_DESC_SECONDARY", offsetof(MkwVkEngListDesc, secondary));
    LINE("OFF_LIST_DESC_RESERVED", offsetof(MkwVkEngListDesc, reserved));

    LINE("SIZE_ENGINE", sizeof(MkwVkEngine));
    LINE("OFF_ENGINE_VERSION", offsetof(MkwVkEngine, version));
    LINE("OFF_ENGINE_SIZE", offsetof(MkwVkEngine, size));
    LINE("OFF_ENGINE_LIST_BEGIN", offsetof(MkwVkEngine, list_begin));
    LINE("OFF_ENGINE_LIST_END", offsetof(MkwVkEngine, list_end));
    LINE("OFF_ENGINE_LIST_DISCARD", offsetof(MkwVkEngine, list_discard));
    LINE("OFF_ENGINE_BIND_BUFFERS", offsetof(MkwVkEngine, bind_buffers));
    LINE("OFF_ENGINE_BIND_HANDLES", offsetof(MkwVkEngine, bind_handles));
    return 0;
}
