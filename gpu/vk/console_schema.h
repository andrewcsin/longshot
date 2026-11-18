/* (longshot) The developer console's command table: DATA ONLY, no function pointers, so the renderer can include it to validate,
   complete and describe a line without asking the host (gpu/vk/console_core.h does that), and the host binds each row's handler
   by its id (host/console.c). docs/dev/reference/console.md is made from it (tests/test_console_docs.py checks that it is).

   One row is one FORM of a command: a command whose forms differ in what they may touch has a row for each, told apart by the
   arguments ("pos" and "pos X Y Z"; later "flag get" and "flag set": a choice argument first). A line takes the first row of its
   name whose arguments it satisfies.

   Plain C and C++ (no designated initialisers); the table lives inside con_commands() so that a file that includes this header
   and never asks for it has nothing to warn about. */
#ifndef LONGSHOT_CONSOLE_SCHEMA_H
#define LONGSHOT_CONSOLE_SCHEMA_H

#include <stddef.h>

#define CON_MAX_LINE 255     /* a line is at most this many bytes (without its line end) */
#define CON_MAX_ARGS 16
#define CON_NAME_MAX 32
#define CON_TEXT_MAX 4096    /* a reply's text, lines separated by \n (help --all of a table of twenty rows fits) */
#define CON_JSON_MAX 1024    /* a reply's typed answer (an object) */

/* What a command may touch (docs/dev/reference/console.md "Who may run what"): READ changes nothing; LOCAL changes this PC's game only (Link's
   position and age, the view, the log); WORLD is what a co-op room's sync would carry to the other players (the shared clock, the
   save), so a room refuses it */
typedef enum { CON_READ, CON_LOCAL, CON_WORLD } ConClass;
/* what has to be so for it to run: Link in control (no event, no load); a save loaded */
enum { CON_NEEDS_PLAY = 1, CON_NEEDS_SAVE = 2 };

/* an argument's kind: CA_NUM a finite number (lo..hi when lo < hi), CA_INT a whole number (the same), CA_WORD any one word,
   CA_TEXT_REST every word left (a quoted one keeps its blanks), CA_CHOICE one of choices ("get|set"), and four kinds of name the
   renderer does not know and the host resolves (a map by index or name, an inventory item, a flag by name or 0xHASH, a save
   slot): the checks accept any word for them and completion asks a data source for the names */
typedef enum { CA_NUM, CA_INT, CA_WORD, CA_TEXT_REST, CA_CHOICE, CA_MAP, CA_ITEM, CA_FLAG, CA_SLOT } ConArgKind;

typedef struct ConArg {
    const char *name;        /* as the usage line shows it: "X", "INDEX|MAP", "child|adult|toggle" */
    unsigned char kind;      /* ConArgKind */
    unsigned char optional;
    unsigned char repeat;    /* takes one or more words (none when optional) */
    const char *choices;     /* CA_CHOICE: "child|adult|toggle"; else NULL */
    double lo, hi;           /* CA_NUM, CA_INT: the range when lo < hi */
} ConArg;

typedef struct ConCommand {
    const char *id;          /* unique: the handler is bound to it */
    const char *name;        /* lower case: "teleport" */
    const char *alias;       /* "tp", or NULL */
    const char *summary;     /* one line, shown by help */
    const ConArg *args;
    int nargs;
    unsigned char cls;       /* ConClass */
    unsigned char needs;     /* CON_NEEDS_* */
    const char *room_why;    /* CON_WORLD: why a room refuses it (the sync layer that would carry it, and the way out) */
    unsigned char journey;   /* a position writer: refused while a Go to friend journey runs */
    unsigned char hidden;    /* a legacy form: parsed, not listed by help (help --all lists it) */
    const char *legacy;      /* the live-file line it replaces ("!cheat 2"), or NULL */
} ConCommand;

/* why a room refuses a world command, per kind (room_why); the sentence ends with the way out */
#define CON_WHY_TIME "this sets the clock of the whole room: shared day and night would hand it to every player in the same map. Leave the room (Co-op tab) first."
#define CON_WHY_SAVE "this changes the save and you are in a co-op room: progress sync would hand the change to the other players. Leave the room (Co-op tab) first."
#define CON_WHY_LOAD "a save loaded in a room is a new offer to the room. Leave the room (Co-op tab) first."
#define CON_WHY_ACTORS "the shared world tells breaks and kills by placement and hands enemies to the nearest game, and a game that left an actor out would break that. Leave the room (Co-op tab) first."

/* the whole table (n: how many rows); the first form of a name is the one help shows first */
static inline const ConCommand *con_commands(int *n) {
#define CON_A(nm, kind, opt, rep, choices, lo, hi) {nm, kind, opt, rep, choices, lo, hi}
#define CON_FLT 3.4028234663852886e38   /* the largest finite float: a position is stored as one */
    static const ConArg help_args[] = {CON_A("TOPIC", CA_WORD, 1, 0, NULL, 0, 0)};
    static const ConArg pos_args[] = {CON_A("X", CA_NUM, 0, 0, NULL, -CON_FLT, CON_FLT), CON_A("Y", CA_NUM, 0, 0, NULL, -CON_FLT, CON_FLT),
                                      CON_A("Z", CA_NUM, 0, 0, NULL, -CON_FLT, CON_FLT)};
    static const ConArg teleport_args[] = {CON_A("INDEX|MAP", CA_MAP, 0, 0, NULL, 0, 0)};
    static const ConArg age_args[] = {CON_A("child|adult|toggle", CA_CHOICE, 0, 0, "child|adult|toggle", 0, 0)};
    static const ConArg time_args[] = {CON_A("H[:MM]|noon|midnight", CA_WORD, 0, 0, NULL, 0, 0)};
    static const ConArg give_args[] = {CON_A("ITEM", CA_ITEM, 0, 0, NULL, 0, 0), CON_A("N", CA_INT, 1, 0, NULL, 1, 63)};
    static const ConArg take_args[] = {CON_A("ITEM", CA_ITEM, 0, 0, NULL, 0, 0), CON_A("N", CA_INT, 1, 0, NULL, 1, 64)};
    static const ConArg items_args[] = {CON_A("FILTER", CA_WORD, 1, 0, NULL, 0, 0)};
    static const ConArg cheat_args[] = {CON_A("N", CA_INT, 0, 0, NULL, -2147483648.0, 2147483647.0)};
    static const ConArg bind_args[] = {CON_A("BUTTON", CA_INT, 0, 0, NULL, 0, 15), CON_A("PAD", CA_INT, 0, 0, NULL, -2147483648.0, 2147483647.0)};
    static const ConArg prompts_args[] = {CON_A("ROW", CA_INT, 0, 0, NULL, -2147483648.0, 2147483647.0)};
    static const ConArg shots_args[] = {CON_A("MS", CA_INT, 0, 0, NULL, -9007199254740991.0, 9007199254740991.0)};
    static const ConArg rdoc_args[] = {CON_A("FRAMES", CA_INT, 1, 0, NULL, -2147483648.0, 2147483647.0)};
    static const ConArg rest_args[] = {CON_A("TEXT", CA_TEXT_REST, 1, 0, NULL, 0, 0)};
    /* id, name, alias, summary, args, nargs, class, needs, room_why, journey, hidden, legacy */
    static const ConCommand rows[] = {
        {"help", "help", NULL, "list the commands, or describe one (help --all: the legacy forms too, help --json: the table)",
         help_args, 1, CON_READ, 0, NULL, 0, 0, NULL},
        {"status", "status", NULL, "the map, Link's age and whether he is in play, where he is, the clock, and whether this game is in a co-op room",
         NULL, 0, CON_READ, 0, NULL, 0, 0, NULL},
        {"pos.get", "pos", NULL, "where Link is: a pos line you can paste back (metres, the control bridge's frame), then # the map and his age",
         NULL, 0, CON_READ, 0, NULL, 0, 0, NULL},
        {"pos.set", "pos", NULL, "put Link at X Y Z (metres, the control bridge's frame) in the map he is in",
         pos_args, 3, CON_LOCAL, CON_NEEDS_PLAY, NULL, 1, 0, "!pos X Y Z"},
        {"mark", "mark", NULL, "remember where Link stands (the Debug tab's Mark position)",
         NULL, 0, CON_LOCAL, CON_NEEDS_PLAY, NULL, 0, 0, "!cheat 2"},
        {"return", "return", NULL, "put Link back at the mark (the Debug tab's Return to mark)",
         NULL, 0, CON_LOCAL, CON_NEEDS_PLAY, NULL, 1, 0, "!cheat 3"},
        {"teleport.list", "teleport", "tp", "the destinations of the Debug tab's Teleport: index, the child's map, the adult's",
         NULL, 0, CON_READ, 0, NULL, 0, 0, NULL},
        {"teleport.go", "teleport", "tp", "go to a destination of the Debug tab's Teleport, by index or map name (the map of Link's age)",
         teleport_args, 1, CON_LOCAL, CON_NEEDS_PLAY, NULL, 1, 0, "!cheat 1000+INDEX"},
        {"age.get", "age", NULL, "Link's age",
         NULL, 0, CON_READ, 0, NULL, 0, 0, NULL},
        {"age.set", "age", NULL, "switch Link's age (the Debug tab's Switch age: the map reloads as the other age)",
         age_args, 1, CON_LOCAL, CON_NEEDS_PLAY, NULL, 0, 0, "!cheat 999"},
        {"time.get", "time", NULL, "the game's clock, HH:MM (it runs 120 game seconds to a real second)",
         NULL, 0, CON_READ, 0, NULL, 0, 0, NULL},
        {"time.set", "time", NULL, "set the game's clock to an hour and minute (19:30), an hour (19), noon or midnight; a world command",
         time_args, 1, CON_WORLD, CON_NEEDS_PLAY, CON_WHY_TIME, 0, 0, "!cheat 100+HOUR"},
        {"give", "give", NULL, "add N (1 to 63, 1 if left out) of an Inventory page item by its pouch name or label; equipment and songs are unlocked; a world command",
         give_args, 2, CON_WORLD, CON_NEEDS_PLAY | CON_NEEDS_SAVE, CON_WHY_SAVE, 0, 0, "!cheat 3000+ITEM*256+64+N"},
        {"take", "take", NULL, "remove N (1 to 64, 1 if left out) of an Inventory page item; equipment and songs are relocked; a world command",
         take_args, 2, CON_WORLD, CON_NEEDS_PLAY | CON_NEEDS_SAVE, CON_WHY_SAVE, 0, 0, "!cheat 3000+ITEM*256+64-N"},
        {"items", "items", NULL, "the items give and take know, by pouch name and label (items FILTER narrows them)",
         items_args, 1, CON_READ, 0, NULL, 0, 0, NULL},
        /* the old live-file forms, kept working and not listed */
        {"cheat", "cheat", NULL, "a Debug tab action by its number (mark, return, time, pouch, inventory, age, teleport)",
         cheat_args, 1, CON_LOCAL, CON_NEEDS_PLAY, NULL, 0, 1, "!cheat N"},
        {"bind", "bind", NULL, "bind a Switch button (0 to 15) to a pad input, as the Controls page does",
         bind_args, 2, CON_LOCAL, 0, NULL, 0, 1, "!bind BUTTON PAD"},
        {"prompts", "prompts", NULL, "the Button prompts row (0 Auto, else a face + 1)",
         prompts_args, 1, CON_LOCAL, 0, NULL, 0, 1, "!prompts ROW"},
        {"shots", "shots", NULL, "take a picture every MS milliseconds",
         shots_args, 1, CON_LOCAL, 0, NULL, 0, 1, "!shots MS"},
        {"rdoc", "rdoc", NULL, "a RenderDoc capture (the build has none: it only logs)",
         rdoc_args, 1, CON_LOCAL, 0, NULL, 0, 1, "!rdoc [FRAMES]"},
        {"dump", "dump", NULL, "a frame dump (the WebGPU renderer's: the build has none, it only logs)",
         rest_args, 1, CON_LOCAL, 0, NULL, 0, 1, "!dump"},
        {"synclog", "synclog", NULL, "log the NVN syncs",
         rest_args, 1, CON_LOCAL, 0, NULL, 0, 1, "!synclog"},
        {"flasharm", "flasharm", NULL, "arm the flash dump (the WebGPU renderer's: the build has none, it only logs)",
         rest_args, 1, CON_LOCAL, 0, NULL, 0, 1, "!flasharm"},
    };
#undef CON_A
#undef CON_FLT
    *n = (int)(sizeof rows / sizeof rows[0]);
    return rows;
}

#endif
