// The invite code (coop_invite.h): the room's secret and its relay in one text, with a check. Pure functions on text.
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#if !defined(_WIN32) && !defined(_GNU_SOURCE) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L   /* (setenv, unsetenv) */
#endif
#include "coop_invite.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SYMBOLS = COOP_SECRET_LEN + COOP_INVITE_CHECK_LEN, BASE = 27 };

// The room secret's alphabet (host/coop_proto.c secret_alphabet: tests/test_coop_invite.py checks that the two are the same)
static const char alphabet[] = "23456789BCDFGHJKMNPRSTVWXYZ";

static int symbol(unsigned char c) {   // 0 to 26 for a symbol in either case, else -1
    if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
    const char *p = c ? strchr(alphabet, c) : NULL;
    return p ? (int)(p - alphabet) : -1;
}
static int is_space(unsigned char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static int is_digit(unsigned char c) { return c >= '0' && c <= '9'; }
static int is_alnum(unsigned char c) { return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int is_xdigit(unsigned char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static unsigned char lower(unsigned char c) { return c >= 'A' && c <= 'Z' ? (unsigned char)(c - 'A' + 'a') : c; }

// CRC-16/XMODEM: polynomial 0x1021, start value 0, no reflection, no final XOR (check value of "123456789": 0x31C3)
static unsigned crc16(const char *s, size_t n) {
    unsigned crc = 0;
    for (size_t i = 0; i < n; i++) {
        crc ^= (unsigned)(unsigned char)s[i] << 8;
        for (int k = 0; k < 8; k++) crc = (crc & 0x8000u ? (crc << 1) ^ 0x1021u : crc << 1) & 0xFFFFu;
    }
    return crc;
}
// The check's four digits, the most significant first (a CRC is below 65536, so the first is 2 to 5: 3 x 27^3 = 59049 < 65536)
static void check_digits(unsigned crc, int out[COOP_INVITE_CHECK_LEN]) {
    for (int i = COOP_INVITE_CHECK_LEN - 1; i >= 0; i--) out[i] = (int)(crc % BASE), crc /= BASE;
}

// ---- the relay: a name or an IPv4 address, or an IPv6 address in brackets, and a port

// "1.2.3.4": four numbers of up to three digits, none above 255, none with a leading zero (some resolvers read it as octal)
static int ipv4_ok(const char *s, size_t n) {
    int parts = 0;
    for (size_t i = 0; i < n;) {
        size_t j = i;
        unsigned v = 0;
        while (j < n && is_digit((unsigned char)s[j])) v = v * 10 + (unsigned)(s[j] - '0'), j++;
        if (j == i || j - i > 3 || v > 255 || (s[i] == '0' && j - i > 1)) return 0;
        parts++;
        if (j == n) break;
        if (s[j] != '.' || j + 1 == n) return 0;
        i = j + 1;
    }
    return parts == 4;
}
// The text between the brackets: groups of one to four hex digits and at most one "::" (for one group or more of zeros), eight
// groups in all, the last two of which may be an IPv4 address
static int ipv6_ok(const char *s, size_t n) {
    if (n < 2 || n > 45) return 0;
    size_t i = 0;
    int groups = 0, gap = 0;
    if (s[0] == ':') {
        if (s[1] != ':') return 0;
        gap = 1, i = 2;
        if (i == n) return 1;
    }
    for (;;) {
        size_t j = i;
        int dots = 0, hex = 1;
        while (j < n && s[j] != ':') {
            if (s[j] == '.') dots++;
            if (!is_xdigit((unsigned char)s[j])) hex = 0;
            j++;
        }
        const size_t len = j - i;
        if (!len) return 0;
        if (dots) {   // an IPv4 address: the last two groups
            if (j != n || !ipv4_ok(s + i, len)) return 0;
            groups += 2;
            break;
        }
        if (!hex || len > 4) return 0;
        groups++;
        if (groups > 8) return 0;
        if (j == n) break;
        if (j + 1 < n && s[j + 1] == ':') {
            if (gap) return 0;
            gap = 1;
            i = j + 2;
            if (i == n) break;
        } else {
            i = j + 1;
            if (i == n) return 0;   // a ':' at the end
        }
    }
    return gap ? groups <= 7 : groups == 8;
}
// A name: labels of one to 63 letters, digits and '-' (not at either end of a label) between dots, 253 characters at most; a name
// whose last label is only digits (a number: 12345, 1.2.3, 1.2.3.4.5) must be an IPv4 address
static int hostname_ok(const char *s, size_t n) {
    if (!n || n > 253) return 0;
    size_t label = 0, last = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i == n || s[i] == '.') {
            if (i == label || i - label > 63 || s[label] == '-' || s[i - 1] == '-') return 0;
            last = label;
            label = i + 1;
        } else if (!is_alnum((unsigned char)s[i]) && s[i] != '-') {
            return 0;
        }
    }
    int digits = 1;
    for (size_t i = last; i < n; i++) digits &= is_digit((unsigned char)s[i]);
    return !digits || ipv4_ok(s, n);
}
// t[0..n) (not ended by a NUL) as "host:port" or "[v6]:port" in small letters, the port as a number, into out. allow_default: a
// text without a port is the default port. 0 when it is no relay.
static int relay_canon(const char *t, size_t n, int allow_default, char out[COOP_INVITE_RELAY_MAX]) {
    char host[COOP_INVITE_RELAY_MAX];
    size_t hn, rest;   // the host's length, where the part after the host starts
    int bracket = 0;
    if (!n) return 0;
    if (t[0] == '[') {
        const char *close = memchr(t, ']', n);
        if (!close) return 0;
        hn = (size_t)(close - t) - 1, rest = (size_t)(close - t) + 1, bracket = 1;
        if (hn >= sizeof host || !ipv6_ok(t + 1, hn)) return 0;
        memcpy(host, t + 1, hn);
    } else {
        const char *colon = memchr(t, ':', n);
        hn = colon ? (size_t)(colon - t) : n, rest = hn;
        if (hn >= sizeof host) return 0;
        memcpy(host, t, hn);
    }
    for (size_t i = 0; i < hn; i++) host[i] = (char)lower((unsigned char)host[i]);
    if (!bracket && !hostname_ok(host, hn)) return 0;
    unsigned port = COOP_INVITE_DEFAULT_PORT;
    if (rest < n) {
        if (t[rest] != ':' || rest + 1 == n || n - rest - 1 > 5 || t[rest + 1] == '0') return 0;   // (a port is written without leading zeros: one text per port)
        port = 0;
        for (size_t i = rest + 1; i < n; i++) {
            if (!is_digit((unsigned char)t[i])) return 0;
            port = port * 10 + (unsigned)(t[i] - '0');
        }
        if (!port || port > 65535) return 0;
    } else if (!allow_default) {
        return 0;
    }
    const int w = snprintf(out, COOP_INVITE_RELAY_MAX, bracket ? "[%.*s]:%u" : "%.*s:%u", (int)hn, host, port);
    return w > 0 && w < COOP_INVITE_RELAY_MAX;
}

// What the check covers: the secret in capitals, '@', the relay as relay_canon makes it
static unsigned check_of(const char secret[COOP_SECRET_LEN], const char *relay) {
    char bytes[COOP_SECRET_LEN + 1 + COOP_INVITE_RELAY_MAX];
    memcpy(bytes, secret, COOP_SECRET_LEN);
    bytes[COOP_SECRET_LEN] = '@';
    const size_t rn = strlen(relay);
    memcpy(bytes + COOP_SECRET_LEN + 1, relay, rn);
    const unsigned crc = crc16(bytes, COOP_SECRET_LEN + 1 + rn);
    coop_invite_wipe(bytes, sizeof bytes);
    return crc;
}

// ---- reading a text

// The code around the '@' at at: the symbols before it (any '-' and white space between them skipped) and the relay after it
static CoopInviteStatus read_at(const char *text, const char *at, CoopInvite *out) {
    int sym[SYMBOLS];   // nearest to the '@' first
    int n = 0;
    for (const char *p = at; p > text && n < SYMBOLS; p--) {
        const unsigned char c = (unsigned char)p[-1];
        const int v = symbol(c);
        if (v >= 0) sym[n++] = v;
        else if (c != '-' && !is_space(c)) break;
    }
    if (n < COOP_SECRET_LEN) return COOP_INVITE_NONE;   // not a code: an address with an '@' in it, say
    const char *q = at + 1, *start;
    while (is_space((unsigned char)*q)) q++;
    start = q;
    if (*q == '[') {
        while (*q && *q != ']' && q - start < 50) q++;
        if (*q != ']') return COOP_INVITE_BAD_RELAY;
        q++;
    } else {
        while (is_alnum((unsigned char)*q) || *q == '.' || *q == '-') q++;
    }
    if (*q == ':') {
        q++;
        while (is_digit((unsigned char)*q)) q++;
    }
    char relay[COOP_INVITE_RELAY_MAX];
    CoopInviteStatus st = COOP_INVITE_BAD_RELAY;
    if (!is_alnum((unsigned char)*q) && (size_t)(q - start) < sizeof relay && relay_canon(start, (size_t)(q - start), 0, relay)) {
        if (n == COOP_SECRET_LEN) {
            st = COOP_INVITE_NO_CHECK;
        } else if (n < SYMBOLS) {
            st = COOP_INVITE_BAD_CHECK;
        } else {
            char secret[COOP_SECRET_LEN];
            for (int i = 0; i < COOP_SECRET_LEN; i++) secret[i] = alphabet[sym[SYMBOLS - 1 - i]];
            int want[COOP_INVITE_CHECK_LEN];
            check_digits(check_of(secret, relay), want);
            st = COOP_INVITE_OK;
            for (int i = 0; i < COOP_INVITE_CHECK_LEN; i++)
                if (want[i] != sym[COOP_INVITE_CHECK_LEN - 1 - i]) st = COOP_INVITE_BAD_CHECK;
            if (st == COOP_INVITE_OK) {
                memcpy(out->secret, secret, COOP_SECRET_LEN);
                out->secret[COOP_SECRET_LEN] = 0;
                snprintf(out->relay, sizeof out->relay, "%s", relay);
            }
            coop_invite_wipe(secret, sizeof secret);
        }
    }
    coop_invite_wipe(sym, sizeof sym);
    coop_invite_wipe(relay, sizeof relay);
    return st;
}

CoopInviteStatus coop_invite_parse(const char *text, CoopInvite *out) {
    CoopInviteStatus best = COOP_INVITE_NONE;
    memset(out, 0, sizeof *out);
    if (!text) return best;
    for (const char *at = strchr(text, '@'); at; at = strchr(at + 1, '@')) {
        const CoopInviteStatus st = read_at(text, at, out);
        if (st == COOP_INVITE_OK) return st;
        if (best == COOP_INVITE_NONE) best = st;
    }
    return best;
}

int coop_invite_make(const char *secret, const char *relay, char *out, size_t cap) {
    char s[COOP_SECRET_LEN + 1], r[COOP_INVITE_RELAY_MAX], grouped[COOP_SECRET_TEXT + 1];
    int made = 0;
    if (cap) out[0] = 0;
    if (!secret || !relay || cap < COOP_INVITE_TEXT_MAX || !coop_secret_normalize(secret, s)) goto done;
    const char *from = relay;
    while (is_space((unsigned char)*from)) from++;
    size_t n = strlen(from);
    while (n && is_space((unsigned char)from[n - 1])) n--;
    if (!relay_canon(from, n, 1, r)) goto done;
    int digits[COOP_INVITE_CHECK_LEN];
    check_digits(check_of(s, r), digits);
    coop_secret_format(s, grouped);
    char check[COOP_INVITE_CHECK_LEN + 1];
    for (int i = 0; i < COOP_INVITE_CHECK_LEN; i++) check[i] = alphabet[digits[i]];
    check[COOP_INVITE_CHECK_LEN] = 0;
    const int w = snprintf(out, cap, "%s-%s@%s", grouped, check, r);
    made = w > 0 && (size_t)w < cap;
    if (!made) out[0] = 0;
done:
    coop_invite_wipe(s, sizeof s);
    coop_invite_wipe(r, sizeof r);
    coop_invite_wipe(grouped, sizeof grouped);
    return made;
}

const char *coop_invite_words(CoopInviteStatus status) {
    switch (status) {
    case COOP_INVITE_OK: return "invite code taken: its room and its relay are used";
    case COOP_INVITE_NO_CHECK: return "the invite code has no check group before its @ (XXXXXX-XXXXXX-XXXXXX-CCCC@host:port); copy the whole code again";
    case COOP_INVITE_BAD_CHECK: return "the invite code's check does not match: a character is wrong or missing; copy the whole code again";
    case COOP_INVITE_BAD_RELAY: return "the part of the invite code after its @ is no relay address (host:port)";
    default: return "no invite code";
    }
}

void coop_invite_wipe(void *bytes, size_t n) {
    volatile unsigned char *v = (volatile unsigned char *)bytes;
    while (n--) *v++ = 0;
}

CoopInviteStatus coop_invite_env(void) {
    const char *text = getenv("HOS_COOP_INVITE");
    if (!text || !*text) return COOP_INVITE_NONE;
    CoopInvite code;
    const CoopInviteStatus st = coop_invite_parse(text, &code);   // (before the variable goes: text is the environment's)
#ifdef _WIN32
    _putenv("HOS_COOP_INVITE=");
#else
    unsetenv("HOS_COOP_INVITE");
#endif
    if (st == COOP_INVITE_OK) {
#ifdef _WIN32
        char line[8 + COOP_INVITE_RELAY_MAX + 16];
        snprintf(line, sizeof line, "HOS_COOP_ROOM=%s", code.secret);
        _putenv(line);
        snprintf(line, sizeof line, "HOS_COOP_SERVER=%s", code.relay);
        _putenv(line);
        coop_invite_wipe(line, sizeof line);
#else
        setenv("HOS_COOP_ROOM", code.secret, 1);
        setenv("HOS_COOP_SERVER", code.relay, 1);
#endif
    }
    coop_invite_wipe(&code, sizeof code);
    return st;
}

const char *coop_invite_env_note(void) {
    const CoopInviteStatus st = coop_invite_env();
    return st == COOP_INVITE_NONE ? NULL : coop_invite_words(st);
}
