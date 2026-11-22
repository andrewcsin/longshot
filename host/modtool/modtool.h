/* (longshot) `longshot mod <command>`: the game's command line for mod authors and their tools (host/modtool/;
   assets/modding/docs/tools.md). modtool.c runs mod-tools' JavaScript (<game>/sdk/tools/) in QuickJS-ng; natives.c is the small
   set of system calls under it, which shim.js makes into the node:* modules the tools import (fs, path, os, zlib, crypto,
   child_process, process, Buffer: a listed subset, docs/dev/reference/modtool.md) and longshot:host. */
#pragma once
#include "quickjs.h"

/* host/hos_main.c, first: `mod ...`, `--version [--json]` and `--help` run here and return the exit code; anything else
   -1 (the game starts) */
int hos_modtool_main(int argc, char **argv);

/* natives.c: the module "longshot:native" (its functions), and argv for it */
JSModuleDef *modtool_native_module(JSContext *cx, int argc, char **argv);
/* natives.c: the module "longshot:host": the game's own parts (its version, its folder, the TypeScript compiler, the
   manifest reader) */
JSModuleDef *modtool_host_module(JSContext *cx);
/* modtool.c: the tools' module loader set on rt (natives.c's link check sets its own while it runs, then this) */
void modtool_set_loader(JSRuntime *rt);
/* natives.c: the game's folder (UTF-8, no separator at its end), "" when unknown */
const char *modtool_game_dir(void);
