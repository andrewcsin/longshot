// The invite code (host/coop_invite.c): known answers, what a pasted text may look like, every one-character mistake of three codes,
// random and damaged texts (under the sanitizers the driver builds it with), the environment's HOS_COOP_INVITE, and what a code
// leaves behind. tests/test_coop_invite.py compiles and runs it, and also feeds it to compare with an independent implementation
// of the format ("stream" mode, one request a line).
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#if !defined(_WIN32) && !defined(_GNU_SOURCE) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_invite.h"

#ifdef _WIN32   /* (the test's own setenv/unsetenv: Windows has _putenv, which the game itself uses there) */
static int setenv(const char *name, const char *value, int overwrite) {
    char s[1024];
    (void)overwrite;
    snprintf(s, sizeof s, "%s=%s", name, value);
    return _putenv(s);
}
static int unsetenv(const char *name) { return setenv(name, "", 1); }
#endif

static int fails, checks;
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)
#define CHECKF(x, ...) do { checks++; if (!(x)) { fprintf(stderr, "FAIL line %d: %s: ", __LINE__, #x); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); fails++; } } while (0)

static const char ALPHABET[] = "23456789BCDFGHJKMNPRSTVWXYZ";

static CoopInviteStatus parse(const char *text, CoopInvite *c) { return coop_invite_parse(text, c); }
static int is_ok(const char *text) {
    CoopInvite c;
    return parse(text, &c) == COOP_INVITE_OK;
}

// code made by the independent oracle in tests/test_coop_invite.py (binascii.crc_hqx), not by this layer
static const struct { const char *secret, *relay, *code; } KNOWN[] = {
    {"H7K3WMBCDFGH234567", "relay.example.org:24680", "H7K3WM-BCDFGH-234567-4477@relay.example.org:24680"},
    {"23456789BCDFGHJKMN", "192.0.2.7:1", "234567-89BCDF-GHJKMN-44VX@192.0.2.7:1"},
    {"ZYXWVTSRPNMKJHGFDC", "[2001:db8::1]:65535", "ZYXWVT-SRPNMK-JHGFDC-3Y2G@[2001:db8::1]:65535"},
    {"PPPPPPPPPPPPPPPPPP", "a.b-c.example:24680", "PPPPPP-PPPPPP-PPPPPP-34G3@a.b-c.example:24680"},
    {"222222222222222222", "localhost:80", "222222-222222-222222-56H3@localhost:80"},
};
enum { KNOWN_N = sizeof KNOWN / sizeof *KNOWN };

static void known_answers(void) {
    for (int i = 0; i < KNOWN_N; i++) {
        char out[COOP_INVITE_TEXT_MAX];
        CoopInvite c;
        CHECK(coop_invite_make(KNOWN[i].secret, KNOWN[i].relay, out, sizeof out));
        CHECKF(!strcmp(out, KNOWN[i].code), "made %s, wanted %s", out, KNOWN[i].code);
        CHECK(parse(KNOWN[i].code, &c) == COOP_INVITE_OK && !strcmp(c.secret, KNOWN[i].secret) && !strcmp(c.relay, KNOWN[i].relay));
    }
    // (the secret and the relay as a player types them: any case, spaces, dashes; the relay's port by default, its name in capitals)
    char out[COOP_INVITE_TEXT_MAX];
    CHECK(coop_invite_make("h7k3wm bcdfgh 234567", "Relay.Example.ORG", out, sizeof out));
    CHECK(!strcmp(out, "H7K3WM-BCDFGH-234567-4477@relay.example.org:24680"));
    CHECK(coop_invite_make(" H7K3WM-BCDFGH-234567 ", "  relay.example.org:24680 ", out, sizeof out));
    CHECK(!strcmp(out, "H7K3WM-BCDFGH-234567-4477@relay.example.org:24680"));
    CHECK(coop_invite_make("23456789BCDFGHJKMN", "192.0.2.7:1", out, sizeof out) && strlen(out) < COOP_INVITE_TEXT_MAX);
    // (what is no code to make: a secret that is not one, a relay that is not one, a port of 0 or over 65535, no room to write)
    const char *good = "H7K3WM-BCDFGH-234567";
    CHECK(!coop_invite_make("H7K3WM-BCDFGH-23456", "r.example:1", out, sizeof out) && !out[0]);
    CHECK(!coop_invite_make("H7K3WM-BCDFGH-2345678", "r.example:1", out, sizeof out));
    CHECK(!coop_invite_make("H7K3WM-BCDFGH-23456A", "r.example:1", out, sizeof out));   // (an A is not a symbol)
    CHECK(!coop_invite_make(good, "", out, sizeof out) && !coop_invite_make(good, "   ", out, sizeof out));
    CHECK(!coop_invite_make(good, "r.example:0", out, sizeof out) && !coop_invite_make(good, "r.example:65536", out, sizeof out));
    CHECK(!coop_invite_make(good, "r.example:", out, sizeof out) && !coop_invite_make(good, "r.example:12x", out, sizeof out));
    CHECK(!coop_invite_make(good, "r.example:024680", out, sizeof out) && !coop_invite_make(good, "r.example:0080", out, sizeof out));
    CHECK(!coop_invite_make(good, "re lay.example:1", out, sizeof out) && !coop_invite_make(good, "-r.example:1", out, sizeof out));
    CHECK(!coop_invite_make(good, "1.2.3:1", out, sizeof out) && !coop_invite_make(good, "256.1.1.1:1", out, sizeof out));
    CHECK(!coop_invite_make(good, "::1", out, sizeof out) && !coop_invite_make(good, "[::1", out, sizeof out));   // (IPv6 in brackets)
    CHECK(!coop_invite_make(NULL, "r.example:1", out, sizeof out) && !coop_invite_make(good, NULL, out, sizeof out));
    CHECK(!coop_invite_make(good, "r.example:1", out, COOP_INVITE_TEXT_MAX - 1));
    char longname[200];
    memset(longname, 'a', sizeof longname);
    snprintf(longname + 150, 20, ".example:1");
    CHECK(!coop_invite_make(good, longname, out, sizeof out));   // (longer than the relay fields hold)
    CHECK(coop_invite_make(good, "[::1]", out, sizeof out) && !strcmp(strchr(out, '@'), "@[::1]:24680"));
    CHECK(coop_invite_make(good, "[::ffff:192.0.2.1]:7", out, sizeof out));
}

// a text, what it reads as, and the secret and relay when it is a code
static const struct { const char *text; CoopInviteStatus status; const char *secret, *relay; } TEXTS[] = {
    // the code as it is made, and typed or pasted otherwise
    {"H7K3WM-BCDFGH-234567-4477@relay.example.org:24680", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"h7k3wm-bcdfgh-234567-4477@relay.example.org:24680", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"h7k3wmbcdfgh2345674477@relay.example.org:24680", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"H7K3WM BCDFGH 234567 4477@relay.example.org:24680", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"  H7K3WM - BCDFGH - 234567 - 4477  @  Relay.Example.ORG:24680  ", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"H7K3WM-BCDFGH-\n234567-4477@\nrelay.example.org:24680\n", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"H7K3WM-BCDF\r\nGH-234567-44\t77@relay.example.org:24680", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"H7K3WM--BCDFGH---234567-4477@relay.example.org:24680", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    // inside a chat line
    {"join me: H7K3WM-BCDFGH-234567-4477@relay.example.org:24680, see you there!", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"Join H7K3WM-BCDFGH-234567-4477@relay.example.org:24680.", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"my code: `H7K3WM-BCDFGH-234567-4477@relay.example.org:24680`", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"<H7K3WM-BCDFGH-234567-4477@relay.example.org:24680>", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"**H7K3WM-BCDFGH-234567-4477@relay.example.org:24680**", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"(H7K3WM-BCDFGH-234567-4477@relay.example.org:24680)", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"try H7K3WM-BCDFGH-234567-4477@relay.example.org:24680", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},   // ("try" has no vowel: it is symbols too)
    {"my BCDFGH H7K3WM-BCDFGH-234567-4477@relay.example.org:24680", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},   // (the 22 nearest)
    {"bob@example.com wrote: H7K3WM-BCDFGH-234567-4477@relay.example.org:24680", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    // two codes: the first that is whole
    {"old 222222-222222-222222-XXXX@localhost:80 new H7K3WM-BCDFGH-234567-4477@relay.example.org:24680", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    {"H7K3WM-BCDFGH-234567-4477@relay.example.org:24680 222222-222222-222222-56H3@localhost:80", COOP_INVITE_OK, "H7K3WMBCDFGH234567", "relay.example.org:24680"},
    // the other known codes
    {"234567-89BCDF-GHJKMN-44VX@192.0.2.7:1", COOP_INVITE_OK, "23456789BCDFGHJKMN", "192.0.2.7:1"},
    {"ZYXWVT-SRPNMK-JHGFDC-3Y2G@[2001:db8::1]:65535", COOP_INVITE_OK, "ZYXWVTSRPNMKJHGFDC", "[2001:db8::1]:65535"},
    {"zyxwvt-srpnmk-jhgfdc-3y2g@[2001:DB8::1]:65535", COOP_INVITE_OK, "ZYXWVTSRPNMKJHGFDC", "[2001:db8::1]:65535"},
    // the check: wrong, partly lost, absent
    {"H7K3WM-BCDFGH-234567-4478@relay.example.org:24680", COOP_INVITE_BAD_CHECK, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-447@relay.example.org:24680", COOP_INVITE_BAD_CHECK, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4@relay.example.org:24680", COOP_INVITE_BAD_CHECK, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-44777@relay.example.org:24680", COOP_INVITE_BAD_CHECK, NULL, NULL},   // (a symbol too many: the 22 nearest are the wrong ones)
    {"H7K3WM-BCDFGH-234567@relay.example.org:24680", COOP_INVITE_NO_CHECK, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@relay.example.org:24681", COOP_INVITE_BAD_CHECK, NULL, NULL},   // (the relay is covered)
    {"H7K3WM-BCDFGH-234567-4477@relay.example.net:24680", COOP_INVITE_BAD_CHECK, NULL, NULL},
    {"H7K3WM-BCDFGH-23456A-4477@relay.example.org:24680", COOP_INVITE_NONE, NULL, NULL},   // (an A is no symbol: only the check, 4 before the @)
    // the relay
    {"H7K3WM-BCDFGH-234567-4477@relay.example.org", COOP_INVITE_BAD_RELAY, NULL, NULL},   // (no port: not guessed)
    {"H7K3WM-BCDFGH-234567-4477@relay.example.org:", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@relay.example.org:0", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@relay.example.org:65536", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@relay.example.org:246800", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@relay.example.org:024680", COOP_INVITE_BAD_RELAY, NULL, NULL},   // (a port is written without leading zeros)
    {"H7K3WM-BCDFGH-234567-4477@relay.example.org:24680x", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@relay_example.org:24680", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@-relay.example.org:24680", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@relay..example.org:24680", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@1.2.3:24680", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@999.1.1.1:24680", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@01.2.3.4:24680", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@[::1:24680", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@[fe80::1%eth0]:24680", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@[1:2:3:4:5:6:7:8:9]:24680", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@[1::2::3]:24680", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@[]:24680", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@", COOP_INVITE_BAD_RELAY, NULL, NULL},
    {"H7K3WM-BCDFGH-234567-4477@ ", COOP_INVITE_BAD_RELAY, NULL, NULL},
    // not an invite code at all: the caller's other rules (a bare secret, a relay) apply
    {"", COOP_INVITE_NONE, NULL, NULL},
    {"H7K3WM-BCDFGH-234567", COOP_INVITE_NONE, NULL, NULL},
    {"relay.example.org:24680", COOP_INVITE_NONE, NULL, NULL},
    {"bob@example.com", COOP_INVITE_NONE, NULL, NULL},
    {"hello @ world", COOP_INVITE_NONE, NULL, NULL},
    {"@", COOP_INVITE_NONE, NULL, NULL},
    {"@@@@", COOP_INVITE_NONE, NULL, NULL},
    {"H7K3WM-BCDFGH-23456@relay.example.org:24680", COOP_INVITE_NONE, NULL, NULL},   // (17 symbols)
    {"H7K3WM-BCDFGH-23456A@relay.example.org:24680", COOP_INVITE_NONE, NULL, NULL},   // (the A ends the symbols: 5 before the @)
};

static void texts(void) {
    for (size_t i = 0; i < sizeof TEXTS / sizeof *TEXTS; i++) {
        CoopInvite c;
        memset(&c, 0xA5, sizeof c);
        const CoopInviteStatus st = parse(TEXTS[i].text, &c);
        CHECKF(st == TEXTS[i].status, "%zu: [%s] read as %d, wanted %d", i, TEXTS[i].text, st, TEXTS[i].status);
        if (st == COOP_INVITE_OK && TEXTS[i].secret)
            CHECKF(!strcmp(c.secret, TEXTS[i].secret) && !strcmp(c.relay, TEXTS[i].relay), "%zu: read %s %s", i, c.secret, c.relay);
        if (st != COOP_INVITE_OK) {   // (cleared)
            char zero[sizeof c];
            memset(zero, 0, sizeof zero);
            CHECKF(!memcmp(&c, zero, sizeof c), "%zu: a text that is no code leaves bytes in the result", i);
        }
    }
    CoopInvite c;
    CHECK(parse(NULL, &c) == COOP_INVITE_NONE);
    // (long texts: a thousand '@' signs, symbols without end, a relay without end)
    char *big = malloc(300000);
    memset(big, '@', 1000);
    big[1000] = 0;
    CHECK(parse(big, &c) == COOP_INVITE_NONE);
    memset(big, 'B', 200000);
    strcpy(big + 200000, "@relay.example.org:24680");
    CHECK(parse(big, &c) == COOP_INVITE_BAD_CHECK);   // (the 22 nearest are not a code's)
    strcpy(big, "H7K3WM-BCDFGH-234567-4477@");
    memset(big + 26, 'a', 250000);
    big[26 + 250000] = 0;
    CHECK(parse(big, &c) == COOP_INVITE_BAD_RELAY);
    free(big);
}

// the secret's alphabet is the room secret's (host/coop_proto.c): every byte
static void alphabet_is_the_secrets(void) {
    for (int b = 1; b < 256; b++) {
        char secret[COOP_SECRET_LEN + 1], norm[COOP_SECRET_LEN + 1], out[COOP_INVITE_TEXT_MAX];
        memset(secret, b, COOP_SECRET_LEN);
        secret[COOP_SECRET_LEN] = 0;
        const int theirs = coop_secret_normalize(secret, norm);
        CHECKF(coop_invite_make(secret, "r.example:1", out, sizeof out) == theirs, "byte %d", b);
        // (and as the symbols before an '@': a symbol is read, any other byte ends them)
        char text[64];
        memset(text, b, 22);
        strcpy(text + 22, "@r.example:1");
        CoopInvite c;
        const CoopInviteStatus st = parse(text, &c);
        const int sep = b == '-' || b == ' ' || b == '\t' || b == '\r' || b == '\n';
        CHECKF((st == COOP_INVITE_BAD_CHECK) == theirs && (theirs || st == COOP_INVITE_NONE) && !(sep && st != COOP_INVITE_NONE),
               "byte %d read as %d", b, st);
    }
    for (const char *p = ALPHABET; *p; p++) {   // (the room secret's own symbols)
        char secret[COOP_SECRET_LEN + 1], norm[COOP_SECRET_LEN + 1];
        memset(secret, *p, COOP_SECRET_LEN);
        secret[COOP_SECRET_LEN] = 0;
        CHECK(coop_secret_normalize(secret, norm));
    }
}

// the characters a code may be damaged with: symbols, the characters of a host name, the ones around them
static const char DAMAGE[] = "23456789BCDFGHJKMNPRSTVWXYZabcdefghijklmnopqrstuvwxyz01AEILOQU.-_:@ []!";

static int payload(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int lower_of(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

// Whether t is a code that is not code (same secret, same relay): a damaged text must never be another room or another relay
static int is_other(const char *t, const char *code) {
    CoopInvite c, d;
    if (parse(t, &c) != COOP_INVITE_OK) return 0;
    CHECK(parse(code, &d) == COOP_INVITE_OK);
    return strcmp(c.secret, d.secret) || strcmp(c.relay, d.relay);
}

// Every wrong character and every two neighbouring characters swapped, in the secret, the check, the host and the port, of every
// code: never a code at all (always, by the CRC's burst guarantee). A character lost or added: never another room or relay (the
// chance 2^-16 each, which these codes do not meet; a character added to a run of the same symbol gives the code itself again).
static void every_mistake(const char *code) {
    const size_t n = strlen(code);
    char t[COOP_INVITE_TEXT_MAX + 8];
    CHECK(is_ok(code));
    unsigned substitutions = 0, swaps = 0, deletions = 0, insertions = 0;
    for (size_t i = 0; i < n; i++) {
        const int group_dash = code[i] == '-' && i < COOP_SECRET_TEXT + 1 + COOP_INVITE_CHECK_LEN;   // (between the symbols: free)
        for (const char *d = DAMAGE; *d; d++) {
            if (lower_of(code[i]) == lower_of(*d) || (group_dash && *d == ' ')) continue;   // (the other case, or the other separator: no mistake)
            memcpy(t, code, n + 1);
            t[i] = *d;
            substitutions++;
            if (group_dash && payload(*d))   // (a symbol in place of a '-': one too many, the code itself again when the symbols are a run of one)
                CHECKF(!is_other(t, code), "substituting %c at %zu of %s gave another code: %s", *d, i, code, t);
            else
                CHECKF(!is_ok(t), "substituting %c at %zu of %s gave a code: %s", *d, i, code, t);
        }
        if (i + 1 < n && payload(code[i]) && payload(code[i + 1]) && lower_of(code[i]) != lower_of(code[i + 1])) {
            memcpy(t, code, n + 1);
            t[i] = code[i + 1], t[i + 1] = code[i];
            swaps++;
            CHECKF(!is_ok(t), "swapping %zu and %zu of %s gave a code: %s", i, i + 1, code, t);
        }
        if (payload(code[i])) {
            memcpy(t, code, i);
            memcpy(t + i, code + i + 1, n - i);
            deletions++;
            CHECKF(!is_other(t, code), "deleting %zu of %s gave another code: %s", i, code, t);
        }
        for (const char *d = "2B.9x"; *d; d++) {
            memcpy(t, code, i);
            t[i] = *d;
            memcpy(t + i + 1, code + i, n - i + 1);
            insertions++;
            CHECKF(!is_other(t, code), "inserting %c at %zu of %s gave another code: %s", *d, i, code, t);
        }
    }
    CHECK(substitutions > 2000 && swaps > 10 && deletions > 25 && insertions > 100);
}

static unsigned rng_state = 20261115u;
static unsigned rnd(void) {
    rng_state = rng_state * 1664525u + 1013904223u;
    return rng_state >> 8;
}

// random and damaged texts: nothing reads past its end or writes past the result, and whatever is taken for a code, made again, is that code
static void fuzz(void) {
    static const char PIECES[] = "23456789BCDFGHJKMNPRSTVWXYZbcdfghjkmnprstvwxyz AEIOULQaeioulq01-@:.[]%/ \t\n_!";
    char text[512];
    unsigned taken = 0;
    for (unsigned it = 0; it < 400000; it++) {
        size_t len = rnd() % (it % 7 ? 80 : 300);
        size_t at = 0, code_len = 0;
        const char *code = NULL;
        if (it % 5 == 0) {   // (a known code somewhere in it)
            code = KNOWN[rnd() % KNOWN_N].code;
            code_len = strlen(code);
            at = rnd() % (len + 1);
        }
        size_t w = 0;
        for (size_t i = 0; i < len + code_len; i++) {
            if (code && i == at) {
                memcpy(text + w, code, code_len);
                w += code_len;
            }
            if (i < len) text[w++] = it % 11 ? PIECES[rnd() % (sizeof PIECES - 1)] : (char)(1 + rnd() % 255);
        }
        if (code && at == len) memcpy(text + w, code, code_len), w += code_len;
        text[w] = 0;
        CoopInvite c;
        const CoopInviteStatus st = parse(text, &c);
        CHECK(strlen(c.secret) <= COOP_SECRET_LEN && strlen(c.relay) < COOP_INVITE_RELAY_MAX);
        if (st == COOP_INVITE_OK) {
            char again[COOP_INVITE_TEXT_MAX];
            CoopInvite d;
            taken++;
            CHECK(coop_invite_make(c.secret, c.relay, again, sizeof again));
            CHECK(parse(again, &d) == COOP_INVITE_OK && !strcmp(d.secret, c.secret) && !strcmp(d.relay, c.relay));
        } else {
            char zero[sizeof c];
            memset(zero, 0, sizeof zero);
            CHECK(!memcmp(&c, zero, sizeof c));
        }
    }
    // (a code with up to three characters changed: when it is still a code, it is a whole one made again)
    for (int k = 0; k < KNOWN_N; k++) {
        for (unsigned it = 0; it < 30000; it++) {
            char t[COOP_INVITE_TEXT_MAX + 4];
            snprintf(t, sizeof t, "%s", KNOWN[k].code);
            size_t n = strlen(t);
            for (int e = 0, edits = 1 + (int)(rnd() % 3); e < edits && n > 4; e++) {
                const size_t i = rnd() % n;
                switch (rnd() % 3) {
                case 0: t[i] = DAMAGE[rnd() % (sizeof DAMAGE - 1)]; break;
                case 1: memmove(t + i, t + i + 1, n - i), n--; break;
                default: memmove(t + i + 1, t + i, n - i + 1), t[i] = DAMAGE[rnd() % (sizeof DAMAGE - 1)], n++; break;
                }
            }
            CoopInvite c, d;
            char made[COOP_INVITE_TEXT_MAX];
            if (parse(t, &c) == COOP_INVITE_OK)
                CHECK(coop_invite_make(c.secret, c.relay, made, sizeof made) && parse(made, &d) == COOP_INVITE_OK &&
                      !strcmp(c.secret, d.secret) && !strcmp(c.relay, d.relay));
        }
    }
    CHECK(taken > 1000);
}

// HOS_COOP_INVITE: a whole code is the room and the relay of the run; any other text leaves them; the variable is gone either way
static const char *env(const char *name) {
    const char *v = getenv(name);
    return v ? v : "(unset)";
}
static void environment(void) {
    unsetenv("HOS_COOP_ROOM"), unsetenv("HOS_COOP_SERVER"), unsetenv("HOS_COOP_INVITE");
    CHECK(coop_invite_env() == COOP_INVITE_NONE && !strcmp(env("HOS_COOP_ROOM"), "(unset)"));   // (not set: nothing done)
    setenv("HOS_COOP_INVITE", "", 1);
    CHECK(coop_invite_env() == COOP_INVITE_NONE);
    unsetenv("HOS_COOP_INVITE");
    setenv("HOS_COOP_INVITE", "come on: h7k3wm-bcdfgh-234567-4477@Relay.Example.org:24680 !", 1);
    CHECK(coop_invite_env() == COOP_INVITE_OK);
    CHECKF(!strcmp(env("HOS_COOP_ROOM"), "H7K3WMBCDFGH234567") && !strcmp(env("HOS_COOP_SERVER"), "relay.example.org:24680"), "%s %s",
           env("HOS_COOP_ROOM"), env("HOS_COOP_SERVER"));
    CHECK(!strcmp(env("HOS_COOP_INVITE"), "(unset)"));   // (the code is not left in the environment)
    // a text that is no whole code: the room and relay stay as they were, the variable goes
    const char *bad[] = {"H7K3WM-BCDFGH-234567-4478@relay.other.example:1", "H7K3WM-BCDFGH-234567@relay.other.example:1",
                         "H7K3WM-BCDFGH-234567-4477@relay.other.example", "just a room", "H7K3WM-BCDFGH-234567"};
    CoopInviteStatus want[] = {COOP_INVITE_BAD_CHECK, COOP_INVITE_NO_CHECK, COOP_INVITE_BAD_RELAY, COOP_INVITE_NONE, COOP_INVITE_NONE};
    for (int i = 0; i < 5; i++) {
        setenv("HOS_COOP_INVITE", bad[i], 1);
        CHECKF(coop_invite_env() == want[i], "%d", i);
        CHECK(!strcmp(env("HOS_COOP_INVITE"), "(unset)"));
        CHECK(!strcmp(env("HOS_COOP_ROOM"), "H7K3WMBCDFGH234567") && !strcmp(env("HOS_COOP_SERVER"), "relay.example.org:24680"));
    }
    // (a whole code over what the two held)
    setenv("HOS_COOP_ROOM", "222222-222222-222222", 1);
    setenv("HOS_COOP_SERVER", "other.example:7", 1);
    setenv("HOS_COOP_INVITE", "234567-89BCDF-GHJKMN-44VX@192.0.2.7:1", 1);
    CHECK(coop_invite_env() == COOP_INVITE_OK && !strcmp(env("HOS_COOP_ROOM"), "23456789BCDFGHJKMN") &&
          !strcmp(env("HOS_COOP_SERVER"), "192.0.2.7:1"));
    unsetenv("HOS_COOP_ROOM"), unsetenv("HOS_COOP_SERVER");
}

// the note a caller logs: nothing when the variable is not set, else a fixed text that holds no part of the code
static void note(void) {
    unsetenv("HOS_COOP_INVITE");
    CHECK(coop_invite_env_note() == NULL);
    setenv("HOS_COOP_INVITE", KNOWN[0].code, 1);
    const char *ok = coop_invite_env_note();
    CHECK(ok && !strcmp(ok, coop_invite_words(COOP_INVITE_OK)) && !getenv("HOS_COOP_INVITE"));
    setenv("HOS_COOP_INVITE", "H7K3WM-BCDFGH-234567-4478@relay.example.org:24680", 1);
    const char *bad = coop_invite_env_note();
    CHECK(bad && !strcmp(bad, coop_invite_words(COOP_INVITE_BAD_CHECK)) && !strstr(bad, "H7K3WM") && !strstr(bad, "relay.example") && !getenv("HOS_COOP_INVITE"));
    unsetenv("HOS_COOP_ROOM"), unsetenv("HOS_COOP_SERVER");
}

static void wiping(void) {
    char b[64];
    memset(b, 'S', sizeof b);
    coop_invite_wipe(b, sizeof b);
    for (size_t i = 0; i < sizeof b; i++) CHECK(!b[i]);
    coop_invite_wipe(b, 0);
    CoopInvite c;
    CHECK(parse(KNOWN[0].code, &c) == COOP_INVITE_OK);
    coop_invite_wipe(&c, sizeof c);
    CHECK(!c.secret[0] && !c.relay[0]);
    // (the words say nothing of the code: no letter of a code, no host)
    for (int st = COOP_INVITE_OK; st <= COOP_INVITE_BAD_RELAY; st++) {
        const char *w = coop_invite_words((CoopInviteStatus)st);
        CHECK(w && *w);
        CHECK(!strstr(w, "relay.example") && !strstr(w, "H7K3WM"));
    }
}

// "stream": one request a line, answered one a line, for the driver's comparison with its own implementation.
//   M <tab> secret <tab> relay   ->  "OK <tab> code" or "NO"
//   P <tab> text (\n, \r and \t written as two characters)   ->  "status <tab> secret <tab> relay"
static void unescape(char *s) {
    char *w = s;
    for (; *s; s++) {
        if (s[0] == '\\' && s[1] == 'n') *w++ = '\n', s++;
        else if (s[0] == '\\' && s[1] == 't') *w++ = '\t', s++;
        else if (s[0] == '\\' && s[1] == 'r') *w++ = '\r', s++;
        else if (s[0] == '\\' && s[1] == '\\') *w++ = '\\', s++;
        else *w++ = *s;
    }
    *w = 0;
}
static int stream(void) {
    char line[4096];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == 'M' && line[1] == '\t') {
            char *secret = line + 2, *relay = strchr(secret, '\t');
            if (!relay) return 2;
            *relay++ = 0;
            char out[COOP_INVITE_TEXT_MAX];
            if (coop_invite_make(secret, relay, out, sizeof out)) printf("OK\t%s\n", out);
            else printf("NO\n");
        } else if (line[0] == 'P' && line[1] == '\t') {
            unescape(line + 2);
            CoopInvite c;
            const CoopInviteStatus st = parse(line + 2, &c);
            printf("%d\t%s\t%s\n", (int)st, c.secret, c.relay);
        } else {
            return 2;
        }
        fflush(stdout);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "stream")) return stream();
    known_answers();
    texts();
    alphabet_is_the_secrets();
    for (int i = 0; i < KNOWN_N; i++) every_mistake(KNOWN[i].code);
    fuzz();
    environment();
    note();
    wiping();
    printf("coop_invite: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
