/* (longshot) The game's write marks on a page of their own (builder/rt a64_rt.c's a64_dirty, a byte a guest page).

   The renderer's own process shares the table with the game: the game maps the control arena's copy over it at the
   module's load (host/rp_game.c rp_game_map_dirty), which takes whole pages. a64_rt.c defines the table as a plain
   tentative definition, and builder/rt is part of the lifter's key: aligning it there would make every player's lift
   run again. So build-compile places it instead. a64_rt.c is compiled with -fcommon (Linux), its table a common
   symbol, and this file defines the same common symbol aligned to a page. The linker merges commons at their largest
   alignment, so the module's one table starts on a page. Only build-compile's flags and this unit change: a64_rt.c's
   object and this one are compiled again and the module linked again, and no lifted unit is touched. */
#include "a64_config.h"

__attribute__((common, aligned(4096))) unsigned char a64_dirty[A64_DIRTY_PAGES];
