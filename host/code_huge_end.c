/* (longshot) The end of the game's code that runs in play: the Linux link puts this object after the lifted units the
   guest profile saw run and the host's, before the units of the functions it saw never run (build-compile's
   game_link_order); its call-graph sort puts the functions it orders before all of them. host/code_huge.c moves the
   text from its start to this function to huge pages. Kept (used) though nothing calls it; never inlined, so it has
   its own address. */
__attribute__((used, noinline)) void longshot_code_ran_end(void) {
    __asm__ volatile("");
}
