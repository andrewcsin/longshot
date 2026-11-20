/* (longshot) HOS_BOOT_SAVE's change to the title's script graph, Sequence/NormalTitle.module.ainb (oot_title_graph.c).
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
   exactly once, nothing is changed. 1: changed, 2: it came changed (a mod's file; nothing done), 0: not, with the reason
   in why. title_node (when not NULL) is set, on 1 only, to the node the save branch went to before, for
   hos_oot_title_graph_unpatch. */
int hos_oot_title_graph_patch(uint8_t *data, size_t size, char *why, size_t why_size, uint32_t *title_node);

/* The patch undone, for a change that lost the race with the start's refusal (the title must then show): the save branch
   back on the title screen's node title_node (as hos_oot_title_graph_patch gave it). Only when the bytes are still that
   graph with the patch in it (both nodes found exactly once, "True" on the load's Sequential, title_node a Sequential):
   1 undone, 0 left as they are. Never once the graph has run: its live selector would turn to the title screen. */
int hos_oot_title_graph_unpatch(uint8_t *data, size_t size, uint32_t title_node);
