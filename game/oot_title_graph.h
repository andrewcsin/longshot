/* The Skip title screen row's temporary change to Sequence/NormalTitle.module.ainb (oot_title_graph.c).

   The title's save branch still runs its setup and UI teardown, but its waits for the title, save list and confirmation
   are replaced by the normal saved-game load. The exact graph shape and names are verified before either link changes. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* 1: changed, old_nodes receives the two original targets. 2: already changed. 0: refused, with why when given. */
int hos_oot_title_graph_patch(uint8_t *data, size_t size, char *why, size_t why_size, uint32_t old_nodes[2]);

/* Put back a graph changed by patch, only while its complete verified shape and both changed links still match. */
int hos_oot_title_graph_unpatch(uint8_t *data, size_t size, const uint32_t old_nodes[2]);
