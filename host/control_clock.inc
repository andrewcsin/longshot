/* ---- the game clock (longshot): included by control.c after control_placeholders.inc.
   {"cmd":"clock","log":"on|off","since":FRAME}: the world clock the game keeps in its time object (rules and offsets in host/oot_clock.h,
   the reading in host/oot_state_tap.c hos_oot_clock): seconds, hh:mm:ss, days, the flag word, the clock's rate, the flags that gate the
   clock, the map and the last events (a change of the flag word, a jump of the clock). It reads what Link's updates kept, so it needs
   no guest read here and never waits; `fresh` is false when Link has not been updated for half a second (a pause, a load). */
static void cmd_clock(int ci, const JDoc *d, int req, const char *id) {
    Conn *c = &G.conns[ci];
    if (!G.game->oot_clock) return reply_error(c, id, "unavailable", "this game has no clock");
    const char *lg = str_arg(d, req, "log");
    int bad = 0;
    const double since = num_arg(d, req, "since", -1, &bad);
    if (bad || (lg && *lg && strcmp(lg, "on") && strcmp(lg, "off")) || since != floor(since) || since < -1 || since > 9e15)
        return reply_error(c, id, "bad_request", "log: on or off; since: a game frame");
    char body[8192];
    body[0] = 0;
    G.game->oot_clock(lg && !strcmp(lg, "on") ? 1 : lg && !strcmp(lg, "off") ? 0 : -1, (long long)since, body, sizeof body);
    body[sizeof body - 1] = 0;
    Buf b = {0};
    reply_start(&b, id, 1);
    buf_puts(&b, ",\"clock\":{");
    buf_puts(&b, body);
    buf_puts(&b, "}");
    reply_end(c, &b);
}
