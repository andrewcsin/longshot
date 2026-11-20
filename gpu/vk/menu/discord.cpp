// The Insert menu's Discord row (#1633), on the Gameplay tab: whether Discord shows what you are playing. It is the
// switch of the Discord status's system mod (system/discord, docs/modding/system-mods.md#the-discord-status): the host's
// transport (host/discord_rpc.c) reads it (HOS_OPT_DISCORD), tries no connection while it is off, and starts the mod only
// while it is on and a Discord client answers. The key stays discord_status=, the mod having no switch of its own.
#include "menu_module.h"

#include <string>

namespace mkwvk {

MENU_MODULE(discord) {
    menu::tab("gameplay")
        .row({.key = "discord_status",
              .label = "Discord status",
              .help = "Shows \"Playing Longshot\" and the time played in your Discord status, while Discord runs on this PC.",
              .kind = menu::Kind::Toggle,
              .value = &opts.discord,
              .lo = 0, .hi = 1,
              .preset_exempt = true}, menu::before("bug_report").order(500));
}

} // namespace mkwvk
