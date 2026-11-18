/* (longshot) HOS_OOT_BOOT_SAVE's change to the title's script graph, Sequence/NormalTitle.module.ainb (oot_title_graph.c).
   No game state and no I/O: the bytes of the file in, the bytes changed in place. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* The title's save branch made to load the save at once. In the graph, the selector that asks SeqQueryIsExistSave sends a
   game that has a save (its child "True") to the title screen, which waits for a button; Continue, a save card and Yes
   end in the Sequential that runs TitleToMainWithLoadSave.module. This points "True" at that Sequential instead, so a
   game with a save goes from the title's setup to the save's load, and one without keeps its title (the "False" child is
   left alone).
   Both nodes are found by what they are (their kinds, names and links), not by their numbers; when either is not found
   exactly once, nothing is changed. 1: changed (or already changed), 0: not, with the reason in why. */
int hos_oot_title_graph_patch(uint8_t *data, size_t size, char *why, size_t why_size);
