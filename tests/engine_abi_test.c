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

    LINE("SIZE_EVENT", sizeof(MkwVkEngEvent));
    LINE("OFF_EVENT_ADDRESS", offsetof(MkwVkEngEvent, address));
    LINE("OFF_EVENT_VALUE", offsetof(MkwVkEngEvent, value));
    LINE("OFF_EVENT_MODE", offsetof(MkwVkEngEvent, mode));

    LINE("SIZE_ENGINE", sizeof(MkwVkEngine));
    LINE("OFF_ENGINE_VERSION", offsetof(MkwVkEngine, version));
    LINE("OFF_ENGINE_SIZE", offsetof(MkwVkEngine, size));
    LINE("OFF_ENGINE_LIST_BEGIN", offsetof(MkwVkEngine, list_begin));
    LINE("OFF_ENGINE_LIST_END", offsetof(MkwVkEngine, list_end));
    LINE("OFF_ENGINE_LIST_DISCARD", offsetof(MkwVkEngine, list_discard));
    LINE("OFF_ENGINE_BIND_BUFFERS", offsetof(MkwVkEngine, bind_buffers));
    LINE("OFF_ENGINE_BIND_HANDLES", offsetof(MkwVkEngine, bind_handles));
    LINE("OFF_ENGINE_BIND_PROGRAM", offsetof(MkwVkEngine, bind_program));
    LINE("OFF_ENGINE_DISPATCH", offsetof(MkwVkEngine, dispatch));
    LINE("OFF_ENGINE_DISPATCH_INDIRECT", offsetof(MkwVkEngine, dispatch_indirect));
    LINE("OFF_ENGINE_BARRIER", offsetof(MkwVkEngine, barrier));
    LINE("OFF_ENGINE_EVENT_SIGNAL", offsetof(MkwVkEngine, event_signal));
    LINE("OFF_ENGINE_EVENT_WAIT", offsetof(MkwVkEngine, event_wait));
    LINE("OFF_ENGINE_REPORT_COUNTER", offsetof(MkwVkEngine, report_counter));
    LINE("OFF_ENGINE_COPY_TEXTURE", offsetof(MkwVkEngine, copy_texture));
    LINE("OFF_ENGINE_LIST_SUBMIT", offsetof(MkwVkEngine, list_submit));
    LINE("OFF_ENGINE_WAIT", offsetof(MkwVkEngine, wait));
    return 0;
}
