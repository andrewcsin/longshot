/* For a check that cuts a reader of a store switch (gpu/vk/switches_live.def) out of the host's source: the store's header
   (host/switch_store.h) and a stand-in for its one call, the switch's text from the environment, as the game reads it until
   an apply gives it another. Included once by the fixture, after its own getenv if it has one. */
#pragma once
#include "../host/switch_store.h"

unsigned hos_sw_gen = 1;
const char *hos_sw_env(const char *name) { return getenv(name); }
