/* Runtime ownership of the native shortcut adapter. No script runs at its sites. */
#include "modrt.h"
#include "modrt_internal.h"
#include "../game/equipment.h"
#include "../game/items.h"
#include <string.h>

static int own_item(lsapi_ctx *ctx, lsapi_str ref, char name[GAME_ITEM_NAME]) {
    const char *colon = memchr(ref.ptr, ':', ref.len);
    if (!colon) return 0;
    size_t owner = (size_t)(colon - ref.ptr);
    if (owner && (strlen(ctx->mod->id) != owner || memcmp(ctx->mod->id, ref.ptr, owner))) return 0;
    return modrt_content_resolve(ctx->mod->id, ref.ptr, ref.len, name, GAME_ITEM_NAME) &&
        !strncmp(name, "Item_", 5);
}

lsapi_status lsapi_impl_items_register_usable(lsapi_ctx *ctx, lsapi_str item) {
    char name[GAME_ITEM_NAME];
    if (!own_item(ctx, item, name)) {
        modrt_message(ctx, "registerUsable needs this mod's content item reference, such as :Beacon");
        return LSAPI_E_UNKNOWN_NAME;
    }
    if (!game_equipment_bind((uint64_t)(uintptr_t)ctx->mod, name)) {
        modrt_message(ctx, "custom equipment is unavailable in this build, or its registration table is full");
        return LSAPI_E_LIMIT;
    }
    return LSAPI_OK;
}

lsapi_status lsapi_impl_items_is_selected(lsapi_ctx *ctx, lsapi_str item, bool *out) {
    char name[GAME_ITEM_NAME];
    if (!own_item(ctx, item, name)) return LSAPI_E_UNKNOWN_NAME;
    *out = game_equipment_selected((uint64_t)(uintptr_t)ctx->mod, name) != 0;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_items_set_usable_count(lsapi_ctx *ctx, lsapi_str item, int64_t count) {
    if (count < -1 || count > 99) {
        modrt_message(ctx, "setUsableCount: use -1 to hide the number, or 0 to 99");
        return LSAPI_E_ARGUMENT;
    }
    char name[GAME_ITEM_NAME];
    if (!own_item(ctx, item, name) || !game_equipment_count((uint64_t)(uintptr_t)ctx->mod, name, (int)count)) {
        modrt_message(ctx, "setUsableCount: register this mod's usable item first");
        return LSAPI_E_UNKNOWN_NAME;
    }
    return LSAPI_OK;
}

void modrt_equipment_gone(ModRt *m) { game_equipment_drop((uint64_t)(uintptr_t)m); }
