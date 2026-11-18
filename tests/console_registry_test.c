/* The developer console's core (gpu/vk/console_core.h) and its command table (gpu/vk/console_schema.h), run alone: the tokenizer, the
   number and argument checks, usage, help, completion, the hint, the gate and the status names. Plain C and C++ both (the renderer
   includes the header as C++): tests/test_console_registry.py builds this file with each and runs the cases by name.
   A failed check prints "FAIL:<line> <check>" and exits 1; a case ends with a line "PASS: ...". The gate's table is printed for the
   Python side, which holds the rules again in its own words, to compare. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gpu/vk/console_core.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
#define SAME(a, b) do { if (strcmp((a), (b))) { fprintf(stderr, "FAIL:%d %s is \"%s\", not \"%s\"\n", __LINE__, #a, (a), (b)); exit(1); } } while (0)

static ConLine tok_line;
static int tok(const char *line) { return con_tokenize(line, &tok_line); }

static void tokenizer(void) {
    CHECK(tok("pos 1 2 3") == CT_OK && !strcmp(tok_line.name, "pos") && tok_line.argc == 3 && !strcmp(tok_line.argv[2], "3") && !tok_line.bang);
    CHECK(tok("!pos 1 2 3") == CT_OK && tok_line.bang && !strcmp(tok_line.name, "pos") && tok_line.argc == 3);   /* the live file's marker */
    CHECK(tok("  !pos  1   2 3  ") == CT_OK && tok_line.argc == 3 && !strcmp(tok_line.argv[1], "2"));
    CHECK(tok("POS 1 2 3") == CT_OK && !strcmp(tok_line.name, "pos"));                                            /* case does not matter */
    CHECK(tok("Tele-Port_2 x") == CT_OK && !strcmp(tok_line.name, "tele-port_2"));
    CHECK(tok("pos\t1\t2\t3\r\n") == CT_OK && tok_line.argc == 3 && !strcmp(tok_line.argv[2], "3"));              /* tabs and a CRLF end */
    CHECK(tok("pos 1 2 3 # a comment") == CT_OK && tok_line.argc == 3);
    CHECK(tok("pos 1 2 3#x") == CT_OK && tok_line.argc == 3 && !strcmp(tok_line.argv[2], "3"));                    /* # ends a word too */
    CHECK(tok("pos # 1 2 3") == CT_OK && tok_line.argc == 0);
    CHECK(tok("say \"a b\" c") == CT_OK && tok_line.argc == 2 && !strcmp(tok_line.argv[0], "a b") && !strcmp(tok_line.argv[1], "c"));
    CHECK(tok("say \"\"") == CT_OK && tok_line.argc == 1 && !*tok_line.argv[0]);                                   /* an empty word */
    CHECK(tok("say \"a#b\" # c") == CT_OK && tok_line.argc == 1 && !strcmp(tok_line.argv[0], "a#b"));             /* # inside quotes is text */
    CHECK(tok("say \"a\"#c") == CT_OK && tok_line.argc == 1);
    CHECK(tok("say a\"b\"") == CT_BAD_QUOTE);                                                                       /* a quote inside a word */
    CHECK(tok("say \"ab") == CT_BAD_QUOTE);
    CHECK(tok("say \"a\"b") == CT_BAD_QUOTE);
    CHECK(tok("") == CT_EMPTY && tok("   ") == CT_EMPTY && tok("!") == CT_EMPTY && tok("# c") == CT_EMPTY && tok("!# c") == CT_EMPTY);
    CHECK(tok("\n") == CT_EMPTY && tok("\r\n") == CT_EMPTY);
    CHECK(tok("1pos") == CT_BAD_NAME && tok("pos,1") == CT_BAD_NAME && tok("-x") == CT_BAD_NAME && tok("! pos") == CT_BAD_NAME);
    CHECK(tok("pos\"x\"") == CT_BAD_NAME);
    {   /* the name's length: 31 bytes at most */
        char line[CON_MAX_LINE + 8];
        memset(line, 'a', 31), line[31] = 0;
        CHECK(tok(line) == CT_OK && strlen(tok_line.name) == 31);
        memset(line, 'a', 32), line[32] = 0;
        CHECK(tok(line) == CT_BAD_NAME);
    }
    {   /* the line's length: 255 bytes without its end */
        char line[CON_MAX_LINE + 8];
        memset(line, 'x', sizeof line), line[0] = 'p', line[1] = ' ', line[CON_MAX_LINE] = 0;
        CHECK(tok(line) == CT_OK);
        line[CON_MAX_LINE] = 'y', line[CON_MAX_LINE + 1] = 0;
        CHECK(tok(line) == CT_TOO_LONG);
        line[CON_MAX_LINE] = '\r', line[CON_MAX_LINE + 1] = '\n', line[CON_MAX_LINE + 2] = 0;   /* (the line end is not counted) */
        CHECK(tok(line) == CT_OK);
    }
    {   /* sixteen arguments, no more */
        char line[CON_MAX_LINE + 8];
        int i, n = 0;
        n += snprintf(line + n, sizeof line - (size_t)n, "x");
        for (i = 0; i < 16; i++) n += snprintf(line + n, sizeof line - (size_t)n, " %d", i);
        CHECK(tok(line) == CT_OK && tok_line.argc == 16 && !strcmp(tok_line.argv[15], "15"));
        snprintf(line + n, sizeof line - (size_t)n, " 16");
        CHECK(tok(line) == CT_TOO_MANY);
    }
    CHECK(tok("po\x01s 1") == CT_OK && !strcmp(tok_line.name, "pos"));                                            /* control characters are dropped */
    CHECK(tok("pos \xff" "1 \x7f" "2") == CT_OK && tok_line.argc == 2 && !strcmp(tok_line.argv[0], "1") && !strcmp(tok_line.argv[1], "2"));
    CHECK(tok("pos 1\n2") == CT_OK && tok_line.argc == 2);                                                          /* a line end inside is a blank */
    puts("PASS: tokenizer");
}

static void numbers(void) {
    static const struct { const char *text; double value; } good[] = {
        {"0", 0}, {"1", 1}, {"-1", -1}, {"+1", 1}, {"1.5", 1.5}, {".5", .5}, {"5.", 5}, {"1e3", 1000}, {"1E-3", .001}, {"-2.5e+2", -250}, {"0.0", 0},
        {"007", 7}, {"-.5e1", -5}, {"1.7976931348623157e308", 1.7976931348623157e308}};
    static const char *const bad[] = {"", "+", "-", ".", "e3", "1e", "1e+", "nan", "NaN", "inf", "-inf", "infinity", "0x10", "1,5", "1 2", "1_0",
                                      "1.5f", "--1", "+-1", "1..5", "1.5.5", "1e999", "-1e999", "1e309", "\xd9\xa1", "1e3e3"};
    static const struct { const char *text; long long value; } good_int[] = {{"0", 0}, {"-0", 0}, {"+5", 5}, {"123", 123}, {"-123", -123},
        {"123456789012345678", 123456789012345678LL}};
    static const char *const bad_int[] = {"", "+", "-", "1.0", "1e3", "x", "12x", "1 2", "1234567890123456789", "--1", "0x10", "nan"};
    size_t i;
    double d;
    long long n;
    for (i = 0; i < sizeof good / sizeof good[0]; i++) CHECK(con_parse_num(good[i].text, &d) && d == good[i].value);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(!con_parse_num(bad[i], &d));
    for (i = 0; i < sizeof good_int / sizeof good_int[0]; i++) CHECK(con_parse_int(good_int[i].text, &n) && n == good_int[i].value);
    for (i = 0; i < sizeof bad_int / sizeof bad_int[0]; i++) CHECK(!con_parse_int(bad_int[i], &n));
    CHECK(con_choice_index("get|set", "SET") == 1 && con_choice_index("get|set", "get") == 0 && con_choice_index("get|set", "ge") < 0 &&
          con_choice_index("get|set", "gets") < 0 && con_choice_index("get|set", "") < 0 && con_choice_index("a-b|c", "A_B") == 0);
    CHECK(con_name_eq("Kokiri-Forest_Child", "kokiri_forest-child") && !con_name_eq("Kokiri", "Kokiri_") && con_name_prefix("kok", "Kokiri") &&
          !con_name_prefix("kokiri_", "Kokiri") && con_name_prefix("", "x"));
    puts("PASS: numbers and names");
}

/* a table of its own: every kind of argument, and two forms of one name */
static const ConArg t_range[] = {{"A", CA_NUM, 0, 0, NULL, -2, 2}, {"B", CA_INT, 1, 0, NULL, 0, 9}};
static const ConArg t_pair[] = {{"get", CA_CHOICE, 0, 0, "get", 0, 0}, {"NAME", CA_WORD, 0, 1, NULL, 0, 0}};
static const ConArg t_set[] = {{"set", CA_CHOICE, 0, 0, "set", 0, 0}, {"NAME", CA_WORD, 0, 0, NULL, 0, 0}, {"VALUE", CA_INT, 0, 0, NULL, 0, 0}};
static const ConArg t_rest[] = {{"WORD", CA_WORD, 0, 0, NULL, 0, 0}, {"TEXT", CA_TEXT_REST, 0, 0, NULL, 0, 0}};
static const ConArg t_none_or[] = {{"X", CA_NUM, 1, 0, NULL, 0, 0}};
static const ConArg t_two[] = {{"on|off", CA_CHOICE, 0, 0, "on|off", 0, 0}, {"now|later", CA_CHOICE, 0, 0, "now|later", 0, 0}};
static const ConCommand t_rows[] = {
    {"range", "range", "rg", "s", t_range, 2, CON_LOCAL, 0, NULL, 0, 0, NULL},
    {"flag.get", "flag", NULL, "s", t_pair, 2, CON_READ, 0, NULL, 0, 0, NULL},
    {"flag.set", "flag", NULL, "s", t_set, 3, CON_WORLD, CON_NEEDS_SAVE, "why", 0, 0, NULL},
    {"say", "say", NULL, "s", t_rest, 2, CON_READ, 0, NULL, 0, 0, NULL},
    {"pos.read", "pos", NULL, "s", NULL, 0, CON_READ, 0, NULL, 0, 0, NULL},
    {"pos.set", "pos", NULL, "s", t_range, 1, CON_LOCAL, 0, NULL, 1, 0, NULL},
    {"opt", "opt", NULL, "s", t_none_or, 1, CON_READ, 0, NULL, 0, 1, NULL},
    {"two", "two", NULL, "s", t_two, 2, CON_READ, 0, NULL, 0, 0, NULL},
};
#define T_N ((int)(sizeof t_rows / sizeof t_rows[0]))

static int find(const char *line, ConParsed *p, char *why) {
    ConLine l;
    why[0] = 0;
    if (con_tokenize(line, &l) != CT_OK) return -3;
    return con_find(t_rows, T_N, &l, p, why, 400);
}

static void arguments(void) {
    ConParsed p;
    char why[400];
    CHECK(find("range 1.5", &p, why) == 0 && p.num[0] == 1.5 && p.arg[0] == 0);
    CHECK(find("rg -2 9", &p, why) == 0 && p.num[0] == -2 && p.ival[1] == 9 && p.arg[1] == 1);          /* the alias; the range's ends are in */
    CHECK(find("range 2.5", &p, why) == -2 && strstr(why, "A: out of range: 2.5") && strstr(why, "usage: range A [B]"));
    CHECK(find("range 1 10", &p, why) == -2 && strstr(why, "B: out of range (0 to 9): 10"));
    CHECK(find("range 1 1.5", &p, why) == -2 && strstr(why, "B: not a whole number: 1.5"));
    CHECK(find("range", &p, why) == -2 && strstr(why, "missing argument A"));
    CHECK(find("range nan", &p, why) == -2 && strstr(why, "A: not a finite number: nan"));
    CHECK(find("range 1 2 3", &p, why) == -2 && strstr(why, "too many arguments"));
    CHECK(find("range \"\"", &p, why) == -2 && strstr(why, "A: empty"));
    CHECK(find("nothing 1", &p, why) == -1);
    /* a repeat takes one or more; a choice picks the form */
    CHECK(find("flag get a", &p, why) == 1 && p.choice[0] == 0);
    CHECK(find("flag GET a b c", &p, why) == 1 && p.arg[3] == 1 && p.argc == 4);
    CHECK(find("flag get", &p, why) == -2 && strstr(why, "missing argument NAME"));
    CHECK(find("flag set a 3", &p, why) == 2 && p.choice[0] == 0 && p.ival[2] == 3);
    CHECK(find("flag set a", &p, why) == -2 && strstr(why, "missing argument VALUE"));                    /* the form that got furthest says why */
    CHECK(find("flag set a x", &p, why) == -2 && strstr(why, "VALUE: not a whole number: x"));
    CHECK(find("flag put a", &p, why) == -2 && strstr(why, "expected get, not put") && strstr(why, "usage: flag get NAME...") &&
          strstr(why, "usage: flag set NAME VALUE"));                                                      /* both forms are named */
    /* a rest takes every word left */
    CHECK(find("say a b c d", &p, why) == 3 && p.argc == 4 && p.arg[3] == 1);
    CHECK(find("say \"a b\" \"c d\"", &p, why) == 3);
    CHECK(find("say a", &p, why) == -2 && strstr(why, "missing argument TEXT"));
    /* two forms of one name told apart by what follows it: none, or a number */
    CHECK(find("pos", &p, why) == 4);
    CHECK(find("pos 1", &p, why) == 5 && p.num[0] == 1);
    CHECK(find("pos 3", &p, why) == -2 && strstr(why, "A: out of range") && strstr(why, "usage: pos\n") && strstr(why, "usage: pos A"));   /* (the form that took the word says why) */
    CHECK(find("pos 1 2", &p, why) == -2);
    CHECK(find("opt", &p, why) == 6 && p.argc == 0);
    CHECK(find("opt 4", &p, why) == 6);
    /* a failed check says which word, through con_check */
    {
        ConLine l;
        ConParsed q;
        char reason[100];
        CHECK(con_tokenize("range 1 x", &l) == CT_OK && con_check(&t_rows[0], &l, &q, reason, sizeof reason) == 1);
        CHECK(con_tokenize("range", &l) == CT_OK && con_check(&t_rows[0], &l, &q, reason, sizeof reason) == 0);
        CHECK(con_tokenize("range 1", &l) == CT_OK && con_check(&t_rows[0], &l, &q, reason, sizeof reason) == -1);
    }
    puts("PASS: argument checks");
}

static void usage_and_help(void) {
    char usage[200], text[CON_TEXT_MAX], small[40];
    int n, i;
    const ConCommand *rows = con_commands(&n);
    ConEnv env;
    long w;
    con_usage(&t_rows[0], usage, sizeof usage);
    SAME(usage, "range A [B]");
    con_usage(&t_rows[1], usage, sizeof usage);
    SAME(usage, "flag get NAME...");
    con_usage(&t_rows[3], usage, sizeof usage);
    SAME(usage, "say WORD TEXT...");
    con_usage(&t_rows[4], usage, sizeof usage);
    SAME(usage, "pos");
    memset(&env, 0, sizeof env);
    env.door = CON_DOOR_LIVE;
    CHECK(n >= 10);
    /* the schema's own consistency: unique ids, lower-case names, no empty summary, every choice list matches its argument */
    for (i = 0; i < n; i++) {
        int j, k;
        for (j = i + 1; j < n; j++) CHECK(strcmp(rows[i].id, rows[j].id));
        for (k = 0; rows[i].name[k]; k++) CHECK((rows[i].name[k] >= 'a' && rows[i].name[k] <= 'z') || rows[i].name[k] == '-' || rows[i].name[k] == '_' ||
                                               (k && rows[i].name[k] >= '0' && rows[i].name[k] <= '9'));
        CHECK(*rows[i].summary && strlen(rows[i].name) < CON_NAME_MAX);
        for (j = 0; j < rows[i].nargs; j++) {
            const ConArg *a = &rows[i].args[j];
            CHECK((a->kind == CA_CHOICE) == (a->choices != NULL));
            CHECK(!a->repeat || j == rows[i].nargs - 1);
            CHECK(!(a->optional && j + 1 < rows[i].nargs && !rows[i].args[j + 1].optional));
        }
        CHECK(rows[i].cls != CON_WORLD || (rows[i].room_why && *rows[i].room_why));
        CHECK(rows[i].cls == CON_WORLD || !rows[i].room_why);
    }
    w = con_help(rows, n, &env, NULL, text, sizeof text);
    CHECK(w > 0 && (size_t)w == strlen(text) && !strncmp(text, "commands (help NAME describes one", 33));
    CHECK(strstr(text, "pos X Y Z") && strstr(text, "teleport INDEX|MAP") && !strstr(text, "(legacy)") && !strstr(text, "bind BUTTON"));   /* hidden rows are not listed */
    w = con_help(rows, n, &env, "--all", text, sizeof text);
    CHECK(w > 0 && strstr(text, "bind BUTTON PAD") && strstr(text, "(legacy)") && strstr(text, "cheat N"));
    w = con_help(rows, n, &env, "tp", text, sizeof text);                                                  /* an alias finds its command */
    CHECK(w > 0 && !strncmp(text, "teleport\n", 9) && strstr(text, "\nteleport INDEX|MAP\n") && strstr(text, "alias: tp") && strstr(text, "class: read") &&
          strstr(text, "class: local; needs: Link in control") && strstr(text, "the live file's line: !cheat 1000+INDEX"));   /* (every form of the name) */
    w = con_help(rows, n, &env, "cheat", text, sizeof text);                                               /* a hidden row is described by name */
    CHECK(w > 0 && strstr(text, "cheat N"));
    w = con_help(rows, n, &env, "nonesuch", text, sizeof text);
    CHECK(w > 0 && strstr(text, "no command nonesuch"));
    w = con_help(rows, n, &env, NULL, small, sizeof small);                                                 /* cut: a negative length */
    CHECK(w < 0 && strlen(small) == (size_t)-w && strlen(small) == sizeof small - 1);
    {   /* the world tag follows the room: a table with a world row */
        char list[600];
        env.room = CON_ROOM_IN;
        w = con_help(t_rows, T_N, &env, NULL, list, sizeof list);
        CHECK(w > 0 && strstr(list, "[world: refused in a co-op room]"));
        env.room_override = 1;
        w = con_help(t_rows, T_N, &env, NULL, list, sizeof list);
        CHECK(w > 0 && strstr(list, "[world]") && !strstr(list, "refused in a co-op room"));
        env.door = CON_DOOR_UI;   /* (no override at the console) */
        w = con_help(t_rows, T_N, &env, NULL, list, sizeof list);
        CHECK(w > 0 && strstr(list, "refused in a co-op room"));
    }
    puts("PASS: usage and help");
}

static void json(void) {
    int n;
    const ConCommand *rows = con_commands(&n);
    static char out[40000];
    const long w = con_help(rows, n, NULL, "--json", out, sizeof out);
    CHECK(w > 0 && (size_t)w == strlen(out));
    puts(out);   /* (the Python side parses it and compares it with the table) */
    fprintf(stderr, "rows %d\n", n);
}

/* the stand-in data source: maps by their names, 100 slots */
static int data_name(void *ctx, int kind, int index, char *out, size_t cap) {
    static const char *const maps[] = {"KokiriForest_Child", "Market_Child", "Market_Adult", "hyrule-field"};
    (void)ctx;
    if (kind == CA_MAP) {
        if (index >= (int)(sizeof maps / sizeof maps[0])) return 0;
        snprintf(out, cap, "%s", maps[index]);
        return 1;
    }
    if (kind == CA_ITEM) {
        if (index >= 100) return 0;
        snprintf(out, cap, "Item_%03d", index);
        return 1;
    }
    return 0;
}

static ConCompletion cc;
static void complete(const ConCommand *rows, int n, const char *line) {
    ConData data;
    data.ctx = NULL, data.name = data_name;
    con_complete(rows, n, line, strlen(line), &data, &cc);
}

static void completion(void) {
    int n;
    const ConCommand *rows = con_commands(&n);
    int i;
    complete(rows, n, "");                                              /* every visible name, and the alias, sorted */
    CHECK(cc.n >= 7 && cc.start == 0);
    for (i = 1; i < cc.n; i++) CHECK(strcmp(cc.cand[i - 1], cc.cand[i]) < 0);
    for (i = 0; i < cc.n; i++) CHECK(strcmp(cc.cand[i], "cheat") && strcmp(cc.cand[i], "bind") && strcmp(cc.cand[i], "dump"));   /* (hidden: never offered) */
    complete(rows, n, "te");
    CHECK(cc.n == 1 && !strcmp(cc.cand[0], "teleport") && !strcmp(cc.common, "teleport"));
    complete(rows, n, "t");                                             /* the alias counts */
    CHECK(cc.n == 4 && !strcmp(cc.cand[0], "take") && !strcmp(cc.cand[1], "teleport") && !strcmp(cc.cand[2], "time") && !strcmp(cc.cand[3], "tp") && !strcmp(cc.common, "t"));
    complete(rows, n, "!AG");                                           /* the live marker and the case are ignored */
    CHECK(cc.n == 1 && !strcmp(cc.cand[0], "age") && cc.start == 1);
    complete(rows, n, "bi");
    CHECK(cc.n == 0);
    complete(rows, n, "age ");                                          /* a choice's words, sorted */
    CHECK(cc.n == 3 && !strcmp(cc.cand[0], "adult") && !strcmp(cc.cand[1], "child") && !strcmp(cc.cand[2], "toggle") && cc.start == 4 && !cc.common[0]);
    complete(rows, n, "age C");
    CHECK(cc.n == 1 && !strcmp(cc.cand[0], "child") && cc.start == 4);
    complete(rows, n, "age child ");                                    /* past the last argument: nothing */
    CHECK(cc.n == 0);
    complete(rows, n, "teleport m");                                    /* names from the data source */
    CHECK(cc.n == 2 && !strcmp(cc.cand[0], "Market_Adult") && !strcmp(cc.cand[1], "Market_Child") && !strcmp(cc.common, "Market_"));
    complete(rows, n, "tp mar");
    CHECK(cc.n == 2 && !strcmp(cc.common, "Market_") && cc.start == 3);
    complete(rows, n, "tp hyrule_f");                                   /* '-' and '_' are one character */
    CHECK(cc.n == 1 && !strcmp(cc.cand[0], "hyrule-field"));
    complete(rows, n, "teleport zz");
    CHECK(cc.n == 0);
    complete(rows, n, "pos 1 ");                                        /* a number: nothing to offer */
    CHECK(cc.n == 0);
    complete(rows, n, "help ");
    CHECK(cc.n == 0);
    complete(rows, n, "say \"te");                                      /* inside a quote: nothing */
    CHECK(cc.n == 0);
    complete(rows, n, "nosuch ");
    CHECK(cc.n == 0);
    complete(rows, n, "pos 1 2 3 4 ");                                  /* too many words already */
    CHECK(cc.n == 0);
    /* a name with more candidates than fit; the line cut at the caret */
    {
        static const ConArg items[] = {{"ITEM", CA_ITEM, 0, 0, NULL, 0, 0}};
        static const ConCommand rows2[] = {{"give", "give", NULL, "s", items, 1, CON_WORLD, 0, "why", 0, 0, NULL}};
        ConData data;
        data.ctx = NULL, data.name = data_name;
        complete(rows2, 1, "give i");
        CHECK(cc.n == CON_CAND_MAX && cc.more == 100 - CON_CAND_MAX && cc.matches == 100 && !strcmp(cc.common, "Item_0"));
        con_complete(rows2, 1, "give Item_09", strlen("give Item_0"), &data, &cc);   /* (the caret is before the rest of the line) */
        CHECK(cc.n == CON_CAND_MAX && cc.matches == 100 && cc.start == 5);
        complete(rows2, 1, "give Item_09");
        CHECK(cc.n == 10 && !strcmp(cc.common, "Item_09") && !strcmp(cc.cand[0], "Item_090") && !strcmp(cc.cand[9], "Item_099"));
        complete(rows2, 1, "give Item_0505");
        CHECK(cc.n == 0 && !cc.common[0]);
    }
    /* the forms of one name: the choice picks which arguments follow */
    complete(t_rows, T_N, "flag ");
    CHECK(cc.n == 2 && !strcmp(cc.cand[0], "get") && !strcmp(cc.cand[1], "set"));
    complete(t_rows, T_N, "flag set a ");
    CHECK(cc.n == 0);
    complete(t_rows, T_N, "two ON ");                                    /* a choice typed in any case still picks the form's next argument */
    CHECK(cc.n == 2 && !strcmp(cc.cand[0], "later") && !strcmp(cc.cand[1], "now"));
    complete(t_rows, T_N, "two off n");
    CHECK(cc.n == 1 && !strcmp(cc.cand[0], "now"));
    complete(t_rows, T_N, "two maybe ");                                 /* not one of its choices: no form fits, nothing is offered */
    CHECK(cc.n == 0);
    puts("PASS: completion");
}

static void hint(void) {
    int n;
    const ConCommand *rows = con_commands(&n);
    ConHint h;
    con_hint(rows, n, "pos 1 ", &h);
    CHECK(h.found && h.arg == 1 && !strcmp(h.usage, "pos X Y Z") && h.cls == CON_LOCAL && (h.needs & CON_NEEDS_PLAY) && !h.hidden);
    con_hint(rows, n, "pos 1 2", &h);
    CHECK(h.found && h.arg == 1);
    con_hint(rows, n, "pos", &h);
    CHECK(h.found && h.arg == 0);
    con_hint(rows, n, "tp 3", &h);
    CHECK(h.found && !strcmp(h.usage, "teleport INDEX|MAP") && h.arg == 0);
    con_hint(rows, n, "cheat 3", &h);
    CHECK(h.found && h.hidden);
    con_hint(rows, n, "nosuch 1", &h);
    CHECK(!h.found);
    con_hint(rows, n, "", &h);
    CHECK(!h.found);
    con_hint(t_rows, T_N, "flag set a", &h);                              /* the form that fits so far */
    CHECK(h.found && !strcmp(h.usage, "flag set NAME VALUE") && h.cls == CON_WORLD);
    puts("PASS: hint");
}

static void status(void) {
    CHECK(!strcmp(con_status_name(CS_OK), "ok") && !strcmp(con_status_name(CS_PENDING), "pending") && !strcmp(con_status_name(CS_USAGE), "usage") &&
          !strcmp(con_status_name(CS_UNKNOWN), "unknown") && !strcmp(con_status_name(CS_REFUSED), "refused") &&
          !strcmp(con_status_name(CS_UNAVAILABLE), "unavailable") && !strcmp(con_status_name(CS_FAILED), "failed") &&
          !strcmp(con_status_name(CS_TIMEOUT), "timeout") && !strcmp(con_status_name(CS_CANCELLED), "cancelled"));
    CHECK(!con_status_bridge_error(CS_OK) && !con_status_bridge_error(CS_PENDING));
    CHECK(!strcmp(con_status_bridge_error(CS_USAGE), "bad_request") && !strcmp(con_status_bridge_error(CS_UNKNOWN), "unknown_cmd") &&
          !strcmp(con_status_bridge_error(CS_REFUSED), "refused") && !strcmp(con_status_bridge_error(CS_UNAVAILABLE), "unavailable") &&
          !strcmp(con_status_bridge_error(CS_FAILED), "failed") && !strcmp(con_status_bridge_error(CS_TIMEOUT), "timeout") &&
          !strcmp(con_status_bridge_error(CS_CANCELLED), "cancelled"));
    puts("PASS: status names");
}

/* the gate, every combination: "gate <door> <debug> <room> <override> <class> <journey> <status> <why>" (the Python side holds the
   rules in its own words and compares every line) */
static void gate(void) {
    int door, debug, room, over, cls, journey;
    for (door = 0; door < 3; door++)
        for (debug = 0; debug < 2; debug++)
            for (room = 0; room < 4; room++)
                for (over = 0; over < 2; over++)
                    for (cls = 0; cls < 3; cls++)
                        for (journey = 0; journey < 2; journey++) {
                            ConCommand c;
                            ConEnv e;
                            const char *why;
                            ConStatus st;
                            memset(&c, 0, sizeof c);
                            c.cls = (unsigned char)cls, c.journey = (unsigned char)journey, c.room_why = cls == CON_WORLD ? "THE-ROOM-WHY" : NULL;
                            e.door = (ConDoor)door, e.debug_tools = debug, e.room = (unsigned)room, e.room_override = over;
                            st = con_gate(&c, &e, &why);
                            printf("gate %d %d %d %d %d %d %s %s\n", door, debug, room, over, cls, journey, con_status_name(st), st == CS_OK ? "-" : why);
                        }
}

static void usage_text_of_the_schema(void) {
    /* the live file's old numbers and the new commands' usage lines, as the console and the log show them, by row id */
    int n, i;
    const ConCommand *rows = con_commands(&n);
    char usage[200];
    static const char *const want[][2] = {{"help", "help [TOPIC]"}, {"status", "status"}, {"pos.get", "pos"}, {"pos.set", "pos X Y Z"}, {"mark", "mark"}, {"return", "return"},
        {"teleport.list", "teleport"}, {"teleport.go", "teleport INDEX|MAP"}, {"age.get", "age"}, {"age.set", "age child|adult|toggle"},
        {"time.get", "time"}, {"time.set", "time H[:MM]|noon|midnight"}, {"give", "give ITEM [N]"}, {"take", "take ITEM [N]"}, {"items", "items [FILTER]"},
        {"cheat", "cheat N"}, {"bind", "bind BUTTON PAD"},
        {"prompts", "prompts ROW"}, {"shots", "shots MS"}, {"rdoc", "rdoc [FRAMES]"}, {"dump", "dump [TEXT...]"}, {"synclog", "synclog [TEXT...]"},
        {"flasharm", "flasharm [TEXT...]"}};
    for (i = 0; i < (int)(sizeof want / sizeof want[0]); i++) {
        int j, found = 0;
        for (j = 0; j < n; j++)
            if (!strcmp(rows[j].id, want[i][0])) {
                con_usage(&rows[j], usage, sizeof usage);
                SAME(usage, want[i][1]);
                found++;
            }
        CHECK(found == 1);
    }
    puts("PASS: the table's usage lines");
}

int main(int argc, char **argv) {
    const char *name = argc > 1 ? argv[1] : "all";
    if (!strcmp(name, "gate")) { gate(); return 0; }
    if (!strcmp(name, "json")) { json(); return 0; }
    tokenizer();
    numbers();
    arguments();
    usage_and_help();
    completion();
    hint();
    status();
    usage_text_of_the_schema();
    return 0;
}
