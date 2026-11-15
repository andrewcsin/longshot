// An invite code: a room's secret and its relay in one text a player can paste, with a check, so that a letter lost or changed on
// the way (a chat that wrapped the line, a font that confuses 8 and B) is found before any network is tried:
//
//     XXXXXX-XXXXXX-XXXXXX-CCCC@host:port         H7K3WM-BCDFGH-234567-4477@relay.example.org:24680
//
// The first three groups are the room's secret (coop_proto.h: 18 characters of 27 symbols, shown XXXXXX-XXXXXX-XXXXXX), CCCC is
// the check (4 symbols of the same 27), host:port the relay ([v6]:port for an IPv6 address; the port is always there, and is not
// guessed). The check is the CRC-16/XMODEM (polynomial 0x1021, start 0) of the bytes "<secret in capitals>@<host in small
// letters>:<port as a decimal number>", as a number from 0 to 65535 in four base-27 digits, the first the most significant. A
// CRC of 16 bits finds every one wrong character anywhere in the code (secret, relay or check) and every two neighbouring
// characters swapped, and a text broken or garbled in any other way passes with the chance 2^-16 (tests/test_coop_invite.py
// tries every such change of two codes). A code that has no check (secret@relay) is not an invite: it names the relay and the
// secret without a way to tell a typing mistake, and the room's secret and the relay's name have their own fields for that.
//
// What this layer is not: it opens no socket, reads no file, writes no file and calls no log. An invite code holds the room's
// secret, which never reaches the log, the options file or a bug report (docs/coop.md, "Invite codes"): nothing here keeps a copy
// of what it was given, and a caller wipes what it made (coop_invite_wipe) when it is done.
#pragma once
#include <stddef.h>

#include "coop_proto.h"

enum {
    COOP_INVITE_CHECK_LEN = 4,        // symbols of the check
    COOP_INVITE_RELAY_MAX = 160,      // the relay text with its end, "host:port": what the session's and the menu's relay fields hold
    COOP_INVITE_TEXT_MAX = COOP_SECRET_TEXT + 1 + COOP_INVITE_CHECK_LEN + 1 + COOP_INVITE_RELAY_MAX,   // a made code with its end
    COOP_INVITE_DEFAULT_PORT = 24680, // coop_invite_make's port when the relay text has none: host/coop.c's DEFAULT_PORT
};

typedef enum {
    COOP_INVITE_OK = 0,        // an invite code, its check right: the room's secret and the relay are in CoopInvite
    COOP_INVITE_NONE,          // no invite code in the text: it may be a secret, or a relay, or neither (the caller's other rules)
    COOP_INVITE_NO_CHECK,      // secret@relay, without the check group: it is not taken
    COOP_INVITE_BAD_CHECK,     // the shape of a code, the check wrong or part of it lost: a character is wrong or missing
    COOP_INVITE_BAD_RELAY,     // the shape of a code, the part after the @ is no host:port (no port, a bad name, a port over 65535)
} CoopInviteStatus;

typedef struct {
    char secret[COOP_SECRET_LEN + 1];    // capitals, no '-': what coop_secret_normalize makes
    char relay[COOP_INVITE_RELAY_MAX];   // "host:port" or "[v6]:port", the host in small letters, the port as a number: coop_server_parse takes it
} CoopInvite;

// Finds an invite code in text, which may be a whole chat line (any case; spaces, tabs and line breaks between the symbols and
// around the '@'; punctuation, quotes and markdown around the code): the first code that is whole, else why the first that
// looked like one is not. On COOP_INVITE_OK *out is filled in; in any other case it is cleared. Text is read only.
CoopInviteStatus coop_invite_parse(const char *text, CoopInvite *out);

// The code for secret (any case, with or without '-', as coop_secret_normalize takes it) and relay ("host", "host:port",
// "[v6]" or "[v6]:port"; no port is COOP_INVITE_DEFAULT_PORT), into out (cap at least COOP_INVITE_TEXT_MAX). 1 when made, 0 when
// the secret is no secret, the relay is no relay (a name that is not one, a port of 0 or over 65535, longer than the relay
// fields hold) or cap is short; out is then "".
int coop_invite_make(const char *secret, const char *relay, char *out, size_t cap);

// What to tell the player, in words that hold no part of the code (never an address or a symbol of it).
const char *coop_invite_words(CoopInviteStatus status);

// Writes zeros over n bytes that held a code, a secret or a relay, in a way the compiler does not drop.
void coop_invite_wipe(void *bytes, size_t n);

// HOS_COOP_INVITE=<code>, for a game started with HOS_COOP_AUTO (host/hos_main.c, before coop_init): a whole code is the room
// (HOS_COOP_ROOM) and the relay (HOS_COOP_SERVER) this run, over what those two held, and HOS_COOP_INVITE is removed from the
// environment at once. HOS_COOP_* names are never taken from longshot_env.txt (hos_main.c env_line_allowed), so a shared file cannot
// name a relay or a room. Returns COOP_INVITE_NONE when the variable is not set or is empty, else how the text read; a text that
// is no whole code leaves HOS_COOP_ROOM and HOS_COOP_SERVER as they were (and is removed as well). Log coop_invite_words of it.
CoopInviteStatus coop_invite_env(void);
// coop_invite_env for a caller that only logs what happened (host/hos_main.c, which declares its prototypes where it uses them, as it does
// for coop_init): NULL when HOS_COOP_INVITE was not set, else coop_invite_words of how it read, a fixed text with no part of the code.
const char *coop_invite_env_note(void);
