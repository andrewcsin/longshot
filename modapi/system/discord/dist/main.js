// Built from src/main.ts by longshot-mod build (typescript 6.0.3). Do not edit: change the source and build again.
// The Discord status: Longshot's built-in mod that says what the player is doing in their Discord status ("Playing
// Longshot", the time played, and under it the place Link is and his age over his hearts; the version on the title).
// A system mod (docs/modding/system-mods.md#the-discord-status), and the whole of it: the engine has no Discord code.
// It talks to the Discord client on this PC itself, over longshot/ipc (Discord's local socket, or its pipe on Windows,
// which the sandbox's broker opens when the game is confined), in Discord's own protocol (discord.ts).
//
// It starts in every game ("always"), so what it does while Discord is not running is kept to a timer: every 15 s it
// tries Discord's endpoints once, and nothing else; no look at the game. Once a Discord client answers the handshake it
// looks every 2 s and at each map loaded (status.ts says what), and sends a change at once, but never sooner than 15 s
// after the last send (then when those 15 s are up), and the last one again every 60 s (the keep-alive). Its switch and its texts are its settings
// (mod.json), the Insert menu's Discord status row and longshot_options.ini's discord_*= lines before it: each setting's
// legacyOption carries a player's old line over once.
import { version } from "longshot";
import game from "longshot/game";
import ipc from "longshot/ipc";
import log from "longshot/log";
import player from "longshot/player";
import settings from "longshot/settings";
import { after, every, gameStarted } from "longshot/time";
import { Frames, OP_CLOSE, OP_FRAME, OP_HANDSHAKE, OP_PING, OP_PONG, appIdOk, frame, handshake, setActivity } from "./discord.js";
import { activity, IN_MAP_MS } from "./status.js";
/** Seconds between sweeps of Discord's endpoints while none answers, and the least between two activities sent */
const RETRY_S = 15;
/** Seconds between two sends of the same activity: the keep-alive */
const KEEP_ALIVE_S = 60;
/** Seconds a handshake waits for Discord's Ready */
const HANDSHAKE_S = 2;
const LOOK_EVERY = 2; // seconds between looks at the game, as the engine's own status looked
// Where Discord's IPC is, in the order discord_rpc.c tried them: the first of $XDG_RUNTIME_DIR, $TMPDIR and /tmp that
// is set (Flatpak's and Snap's one folder down), then Windows' pipe
const UNIX_BASES = ["$XDG_RUNTIME_DIR", "$TMPDIR", "/tmp"];
const SUBS = ["", "app/com.discordapp.Discord/", "snap.discord/"];
/** The endpoints of one base ("pipe": Windows'), discord-ipc-0 to 9 */
function endpoints(base) {
    const out = [];
    for (let i = 0; i < 10; i++) {
        if (base === "pipe")
            out.push(`pipe:discord-ipc-${i}`);
        else
            for (const sub of SUBS)
                out.push(`unix:${base}/${sub}discord-ipc-${i}`);
    }
    return out;
}
// ---- what the game is doing (looked at only while Discord is connected) ----
let clock = 0; // ms the mod has counted while connected (its looks, as the engine's status counted)
let map = null; // the map Link was last in, and his age there
let age = null;
let seenAt = null; // when player.state() last had Link
let stats = { life: null, maxLife: null, rupees: null, skulltulas: null, heartPieces: null };
let current = null;
function look() {
    const s = game.state();
    if (s.map)
        map = s.map, age = s.age;
    const p = player.state();
    if (p) {
        seenAt = clock;
        stats = { life: p.life, maxLife: p.maxLife, rupees: p.rupees, skulltulas: p.skulltulas, heartPieces: p.heartPieces };
    }
    const inMap = map !== null && seenAt !== null && clock - seenAt < IN_MAP_MS;
    current = activity({ map, inMap, age, ...stats, version: version.longshot,
        options: { text: settings.get("text"), image: settings.get("image"), imageText: settings.get("imageText"),
            gameStarted: gameStarted() } });
}
// ---- the connection ----
let conn = null;
let frames = new Frames();
let nonce = 0;
let sent = ""; // the activity last sent, as JSON
let holding = false; // a send went less than 15 s ago: a change waits for hold
let hold = null, keepAlive = null;
let pending = []; // what runs only while connected
let sweepTimer = null;
let sweeping = false;
const unavailable = new Set(); // bases this system does not have (a variable unset; pipe: on Linux)
let unixBase = null; // the first unix base set here (as discord_rpc.c, the only one tried after)
let saidNoClient = false, saidRefused = false, saidSet = false, saidNoApp = false;
function stopPending() {
    for (const p of pending.splice(0))
        p.off();
    hold?.off(), keepAlive?.off();
    hold = keepAlive = null, holding = false;
}
function appId() {
    const id = settings.get("appId");
    if (appIdOk(id))
        return id;
    if (!saidNoApp)
        log.warn(`Discord: no application id (the setting is "${id}", not 1 to 20 digits): the status stays off`);
    saidNoApp = true;
    return null;
}
/** The next sweep, RETRY_S on (none while the status is off, or one is under way) */
function schedule() {
    if (sweepTimer || sweeping || conn || !settings.get("enabled"))
        return;
    sweepTimer = after(RETRY_S, () => {
        sweepTimer = null;
        sweep();
    });
}
/** Disconnected: nothing runs but the next sweep */
function disconnected(why) {
    if (conn)
        conn.close();
    conn = null, frames = new Frames();
    stopPending();
    log.info(`Discord: ${why}; connecting again`);
    schedule();
}
/** The endpoints of a sweep, in order */
function candidates() {
    const out = [];
    for (const b of unixBase ? [unixBase] : UNIX_BASES.filter((x) => !unavailable.has(x)))
        out.push(...endpoints(b));
    if (!unavailable.has("pipe"))
        out.push(...endpoints("pipe"));
    return out;
}
const baseOf = (endpoint) => endpoint.startsWith("pipe:") ? "pipe" : UNIX_BASES.find((b) => endpoint.startsWith(`unix:${b}/`)) ?? "";
/** Tries Discord's endpoints one after another until one answers the handshake with a frame (Ready) */
function sweep() {
    if (conn || sweeping || !settings.get("enabled"))
        return;
    const id = appId();
    if (!id)
        return;
    sweeping = true;
    const list = candidates();
    let at = 0;
    const next = () => {
        if (!settings.get("enabled")) {
            sweeping = false;
            return;
        }
        while (at < list.length) { // (a base found missing, or another unix base chosen, since the list was made)
            const b = baseOf(list[at]);
            if (!unavailable.has(b) && (b === "pipe" || unixBase === null || b === unixBase))
                break;
            at++;
        }
        if (at >= list.length) {
            sweeping = false;
            if (!saidNoClient)
                log.info(`Discord: no Discord client is running; trying again every ${RETRY_S} s`);
            saidNoClient = true;
            schedule();
            return;
        }
        const endpoint = list[at++];
        const base = baseOf(endpoint);
        let c;
        try {
            c = ipc.connect(endpoint);
        }
        catch (e) { // (LimitError: too many attempts; this sweep ends, the next is 15 s on)
            log.warn(`Discord: ${String(e)}`);
            sweeping = false;
            schedule();
            return;
        }
        let done = false;
        const give_up = () => {
            if (done)
                return;
            done = true;
            wait.off();
            c.close();
            next();
        };
        const wait = after(HANDSHAKE_S, give_up); // (no Ready within 2 s: not Discord, or not answering)
        c.closed.on((e) => {
            if (done)
                return;
            done = true;
            wait.off();
            if (e.error === "unavailable")
                unavailable.add(base); // (not on this system: none of its endpoints again)
            else if (base !== "pipe" && unixBase === null)
                unixBase = base;
            next();
        });
        const f = new Frames();
        c.data.on((bytes) => {
            if (done)
                return;
            const got = f.push(bytes);
            if (got === null)
                return give_up();
            for (const fr of got) {
                if (fr.op === OP_PING) {
                    c.send(frame(OP_PONG, fr.json));
                    continue;
                }
                if (fr.op !== OP_FRAME)
                    return give_up(); // (a Close: not this one)
                done = true;
                wait.off();
                if (base !== "pipe")
                    unixBase = base;
                sweeping = false;
                connected(c, id);
                return;
            }
        });
        c.send(frame(OP_HANDSHAKE, handshake(id)));
    };
    next();
}
function connected(c, id) {
    conn = c, frames = new Frames();
    saidNoClient = false;
    log.info(`Discord: connected (application ${id})`);
    sent = "", holding = false;
    clock = 0, seenAt = null;
    c.closed.on((e) => {
        if (conn !== c)
            return;
        conn = null;
        disconnected(e.error ? `the connection broke (${e.reason})` : "Discord closed the connection");
    });
    c.data.on((bytes) => answer(c, bytes));
    const lookAndOffer = () => {
        look();
        offer();
    };
    pending.push(every(LOOK_EVERY, () => {
        clock += LOOK_EVERY * 1000;
        lookAndOffer();
    }), game.mapLoaded.on(lookAndOffer));
    lookAndOffer();
}
/** What Discord says: a Ping answered, a Close ends it, the first answer and an ERROR said once in the log */
function answer(c, bytes) {
    if (conn !== c)
        return;
    const got = frames.push(bytes);
    if (got === null)
        return disconnected("Discord sent a frame too big to read");
    for (const fr of got) {
        if (fr.op === OP_PING)
            c.send(frame(OP_PONG, fr.json));
        else if (fr.op === OP_CLOSE)
            return disconnected("Discord closed the connection");
        else if (fr.op === OP_FRAME && fr.json.includes('"evt":"ERROR"')) {
            if (!saidRefused)
                log.warn(`Discord: the status was refused: ${fr.json.slice(0, 300)}`);
            saidRefused = true;
        }
        else if (fr.op === OP_FRAME && !saidSet) {
            saidSet = true;
            log.info("Discord: status set");
        }
    }
}
/** The activity now, to Discord when it changed and the last send was 15 s ago or more (else when those 15 s are
 *  up), and the last one again 60 s after each send (the keep-alive). A send that fails ends the connection */
function offer() {
    if (!conn || !current)
        return;
    if (JSON.stringify(current) !== sent && !holding)
        send();
}
function send() {
    if (!conn || !current)
        return;
    const json = JSON.stringify(current);
    if (!conn.send(frame(OP_FRAME, setActivity(current, ++nonce, ipc.pid))))
        return disconnected("the connection broke");
    if (json !== sent)
        log.info(`Discord: the status: ${current.details || "-"} / ${current.state || "-"}`);
    sent = json;
    holding = true;
    hold?.off();
    keepAlive?.off();
    hold = after(RETRY_S, () => {
        hold = null;
        holding = false;
        offer();
    });
    keepAlive = after(KEEP_ALIVE_S, () => {
        keepAlive = null;
        send();
    });
}
// ---- the switch, and the texts ----
settings.changed.on((e) => {
    if (e.id === "enabled") {
        if (sweepTimer)
            sweepTimer.off(), sweepTimer = null;
        if (settings.get("enabled")) {
            saidNoClient = false;
            sweep();
        }
        else {
            if (conn)
                conn.close();
            conn = null;
            stopPending();
            log.info("Discord: the status is off (its setting)");
        }
    }
    else if (e.id === "appId") {
        saidNoApp = false;
        if (conn)
            disconnected("another application id");
        else if (!sweeping && !sweepTimer)
            sweep();
    }
    else if (conn) {
        look(); // (a text or the picture changed: sent now, or 15 s after the last send)
        offer();
    }
});
sweep();
