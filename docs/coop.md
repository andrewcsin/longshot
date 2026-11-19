# Co-op

Each player runs their own game and their own save; co-op connects the games of up to 8 players through a relay. The
game has no multiplayer of its own and its `nn::socket` stays offline: co-op is the runtime's own, a UDP socket of its
own on a thread of its own.

What exists so far: the relay (`scripts/coop_relay.py`), the wire format both ends speak (`host/coop_proto.c`: rooms
named by a secret, the datagrams between a game and the relay, the sealed messages between the players), and the
game's session (`host/coop.c`, `host/coop_net.c`): the game makes or joins a room from the Insert menu's Co-op tab, or
at start from its settings, and stays in it; and progress sync (`host/oot_coop.c`, [below](#progress-sync)): what one
player's game gains, the others' games get.

## Build compatibility

Two matching Longshot builds can play together: use the same co-op protocol and progress schema, with the same
supported game build. Hookshot builds using the `hookshot-coop/...` domains cannot play with Longshot builds using
`longshot-coop/...`, even with the same room secret and relay. The domains produce different room locators,
datagram authentication tags, message keys and signature contexts; progress sync also has its own
`longshot-coop-sync/1 ` schema domain (including the final space). Matching Hookshot builds retain their own
compatibility; changing only the displayed project name does not make different protocols compatible.

The Longshot domains are now wire-protocol constants, not branding text. A later project rename must leave them
unchanged. The byte vectors and exact-domain tests pin this boundary; do not regenerate them just for a rename.

Two Longshot builds whose **co-op version** differs refuse each other and say so in words, so that nobody is left with a room
that does not work: see [Co-op version](#co-op-version).

## Co-op version

Two players on builds that do not match cannot always play together: a message one build sends is not the one the other reads
(r16's pose and r17's, which carries the outfit, refuse each other, and the body is not shown; so do r21's and r22's, which carries the cutscene flag), and an older build cannot tell
its player why nothing shows. The **co-op version** is a number every build says to the others in the room,
with the name of the test build it belongs to; a game whose number is not the other's refuses the pair, tells its player who
has to update, and sends and takes nothing of that player's but the number itself. Nothing crosses between two games either until
each has the other's number and it matches its own, which takes the round trip of the first message.

| Version | Build | What changed |
|---|---|---|
| 0 | r17 and earlier | Builds that send no number (the builds before the gate: r14 to r17). Another game takes one for older than itself once it has heard it for five seconds and no number came. |
| 1 | r18 | The number itself, and the first build that sends it. Its messages are r17's: the POS message is version 4, which carries the outfit (r16's is version 3: the two refuse each other's poses, which the tab showed as `Different build; body not shown.`); no other message of the layers changed. |
| 2 | r19 | BUILD carries the digest of the RomFS mods the game plays with, after the label (a build of version 1 reads the number and the label and ignores the rest), and two games of this version with other mods refuse each other ([Mods](#mods)). A game of version 1 and one of version 2 refuse each other as the older and the newer. |
| 3 | r20 | The shared day and night: message kind 13 (CLOCK) and room rule 57 (`coop_clock`; [Shared day and night](#shared-day-and-night)). A game of version 2 (r19) knows neither the kind nor the rule, so a game of version 2 and one of version 3 refuse each other as the older and the newer: no CLOCK message and no charter with rule 57 reaches a build that cannot read it, and the refused game's player is told who has to update. The rule itself is still off unless the room's maker signs it. |
| 4 | r21 | The flags the room shares: `unshared_flags` grew by 60 flags each game keeps to itself, the fight flags of the eight bosses are kept by each game and a beaten boss's end set is given whole ([A beaten boss](#a-beaten-boss)), and Game Over's Try Again keeps the room's acceptance ([Progress sync](#progress-sync)). No message changed, but the table is part of the schema the games compare: a build with another table drops this one's progress digests without a word, so a game of version 3 (r20) and one of version 4 refuse each other as the older and the newer, in words, and nothing crosses between them. |
| 5 | r22 | The POS message, still version 4, gains the flag `COOP_POS_EVENT` (16): a pose sent while the sender's game plays an event (a cutscene or a conversation) with the place and the animation where it began, which the receiver shows still and labels (see [While a player is in a cutscene](#while-a-player-is-in-a-cutscene)). A pose with the flag needs a place (in the world, not slow), and a flag bit above it is no flag: the sender does not make such a pose and the parser refuses it (it took any bit before). r21 and r22 refuse each other (an r21 game would read the flag as nothing and show a held pose as a walking one), and each tells its player who has to update; no other message of the layers changed. |
| 6 | r23 | The progress schema (the u32 in every DIGEST and SECTION) carries each flag's story-scene bit, and rule 66 `coop_story_scenes` is registered (see [Story scenes](#story-scenes)): a build without the feature makes another table and merges nothing with this one, so r22 and r23 refuse each other in words instead of staying silent. No message's layout changed. The same schema also carries the markers of the hints, tutorials and first talks ([Hints, tutorials and first talks](#hints-tutorials-and-first-talks)), which raises no number of its own: the schema hash changes with them (a build before them makes another table and merges nothing with this one, without a word), and the version stays 6 because no r23 build has left the maker's PC. |
| 7 | r24 | What a game says to the room changes in two ways. A pool record gains a field, `chest`: the flag of the chest that gave its owner's latest gift (0 when none), signed with the rest, so that a chest two players opened counts once in a pool ([Known limits of progress sync](#known-limits-of-progress-sync)); the record is four bytes longer and its signed bytes change. And the shared world speaks: kind 11 `WORLD` (the owner election's PRESENT and OWNERS, and the owner's **batch**, every 250 ms to the members in the area: each enemy the sender owns with its epoch and flags) and kind 12 `WORLD_EVENT` (the ledgers' break sets and totals, the owner's claims and the hand-over events ASK, STATE, ACK, CLAIM and RELEASE, the DAMAGE totals and kill DELTAs for enemies). What they carry: a pot or a crate that one game broke (signed rule 48 bit 1) and a Deku Baba, one life, one owner and one kill for everyone in the area, its life scaled by the players there (signed rule 48 bit 2, difficulty rule 51). A game of version 6 (r23) cannot read the record and does not know the kinds, so the two refuse each other in words, as every other change of a message does, instead of dropping what it does not understand. Kind 13 (CLOCK) is version 3's and does not change. |
| 8 | r25 | The shared world's ledger gains a message: a **SEED** (type 21, a reliable event of kind 12). The owner of an enemy or a boss tells a game that lists it, the first time it sees that game list it, every player's total of the life and the life's percentage: a DAMAGE message cannot carry other players' totals (it takes a player's total from that player alone, so the total of a player that has left reaches a late lister only from the owner's ledger) and no message carried the percentage (a late lister started the life at its own count of the players: a hole for the Deku Baba since round 2). A hand-over's state is the same bytes, so a hand-over carries the percentage too. Its second change is a **RESET**, a DELTA of kind 4 carrying the generation of a boss's life that ended without a death (a boss that only unready games have listed for 20 s: the ready ones are gone); the kill set keeps it flagged beside the kills, so a newcomer's SET and the five-second comparison carry it. A game of version 7 (r24) does not know the type and reads a hand-over's state as a DAMAGE message, which r25 does not send, so r24 and r25 refuse each other in words. Its third change is in the table the games compare: `unshared_flags` grows by the eight flags a visit to a Great Fairy fountain sets, which each game now keeps to itself ([What is shared](#what-is-shared)), so the schema moves and a build with the old table drops this one's progress digests without a word. It is folded into this number, not a new one: no build of version 8 had been released when it was made. See [Bosses in the layer](#the-shared-world-owners-and-ledgers). |
| 9 | r26 | Down but not out: message kind 23 (DOWNED: a player's state, a revive hold, a threat; see [Down but not out](#down-but-not-out-engine-only)) and the signed rules 56 `coop_downed`, 58 and 59 (the bleed-out seconds and the revive hold), 61 `coop_downed_spectate` and 62 (the hearts of a revive). A game of version 8 (r25) does not know kind 23 and the two refuse each other in words, so a room never has one player down and another not seeing it. The version moves because the kind is new, not folded into 8, whose row says no build of it had been released: the line that carries this one is the unmerged pull request, and the number is its own so that a test build of r25 is told apart. |

**When the number goes up.** By one, in the commit that changes a message of any layer or the way a layer reads one (a new
version of POS, a new field in a charter, a new kind a layer needs the other to have): `COOP_VERSION` in `host/coop_proto.h`,
a new `COOP_BUILD_LABEL` (the name of the test build players know the build by, `r26` for the next one, at most 15 characters of letters,
digits and `. - _ +`), and a row of the table above, in that commit. A build that changes nothing the players say to each
other keeps its number and may keep its label. `tests/test_coop_version.py` fails when the table does not end with the number and
label the header sends, when two versions have the same label, and when the words below are not the ones the game says.

**Where the number travels.** In a sealed player message of its own, `COOP_K_BUILD` (22; `host/coop_proto.h`): `u8 format (1), u16
version, u8 label length, label`, little endian, and nothing the older builds have to read. A build before the gate takes a message
of a kind it does not know and drops it, so the number reaches no one that cannot use it (r14, r14b, r15, r16 and the r17 builds pre3 and
rc1 were read for this:
`host/coop.c` hands a message to the layer registered for its kind and to none otherwise). Later builds only append fields after the
label; the prefix stays, so that a build of any version can read what any newer one says about itself. The label is shown to the
other player, so it is checked as it is read: any other character than the allowed ones drops the label and keeps the number.
It is not in CONNECT (the relay would have to forward it) or in the roster (the relay would have to know it): the relay forwards the
message as it forwards every other, sealed, and neither `scripts/coop_relay.py` nor `host/coop_relay.c` reads or knows the number, so
a relay needs no update when the number goes up, and a relay of any version serves games of any version. It is not authenticated
beyond the room's key, like every message of the session: whoever holds the secret can say another number in a member's name, which
can make a game refuse that member until its own message is heard again, and nothing else; the relay, which does not hold the
secret, cannot.

**When it is sent.** To everyone as soon as a game has joined a room or a member joins it (a member the roster lists with another
session is a new one), 0.3, 1 and 2 seconds later, and then every 2 seconds, so that a message that was lost is made good at once and
a game that comes back is heard again.

**How a game judges the other.** Each of the others, by member id and the session the roster lists for it:

| What this game has of the member | Verdict | What it does |
|---|---|---|
| its number is this game's | same | nothing: the games talk |
| its number is lower than this game's | older | refuses the pair |
| its number is higher than this game's | newer | refuses the pair |
| no number, and nothing of the member has opened with the room's key yet, or less than five seconds ago | no verdict yet | nothing crosses yet (below) and progress sync does not know the member yet; the round trip of the first BUILD ends it |
| no number five seconds after its first message opened with the room's key | older: **a build before the gate** | refuses the pair; a number that comes later replaces the verdict |

A member the relay lists and that has never shown it knows the secret is not judged at all. A member who comes back in another session
(another start of its game, a rejoin the relay gave a new session) is judged again from nothing.

**What holds a pair back, and what refusing it is.** Until a member's number matches this game's, and for as long as it does not,
in both games: no message of the member reaches any layer (the session drops everything but the number itself, and its goodbye, before a
layer's handler or the reliable events or the paths see it, counted as thrown away in the stats line); nothing is sent to it but those two (a message for everyone, which the relay copies, becomes one message for each of the others;
a message to one member goes nowhere; no direct path is offered or used); and progress sync does not know the member (it is not waited for
to identify itself, offered, accepted or merged, and the room can be accepted without it; the member is the engine's from the moment its
number matches, so that the digest a new member is sent at once is the first thing it gets). Two games of the same version lose only the
round trip of the first BUILD. A game before the gate in a pair that does not match is never sent a word of what this game says: what it
sees of the newer game is a member that never says who it is (`not identified yet`), a room it cannot accept, and the status box tells
nothing, which is how it sees the room refused; the newer game's Co-op tab, notice and log tell its player who has to update. Two games that
are both from the gate or after it tell it in both directions: the maker's refuses the joiner and the joiner's refuses the maker with the
same words, each in its own. Refusing a member does not end the room: the relay knows nothing of it, the other players in it go on, and the
member's name stays in the room's list, which counts it.

**The words.** The older game of a pair (this game's version is the higher) says:

> PlayerX uses an older co-op version (r17 or earlier). Both players need the same Longshot test build: ask PlayerX to update to the newest one.

and the newer one (this game's version is the lower; the other's label is the other's own), when this game can tell:

> PlayerX uses a newer co-op version (r19). Both players need the same Longshot test build: update your game to the newest one.

A build before the gate has no label of its own: it is `r17 or earlier` (the newest build that sends no number; `COOP_BUILD_LAST_UNVERSIONED`), and
a number whose label could not be read says `PlayerX uses a newer co-op version.` with no brackets. The Co-op tab's status box is
the width of about 72 characters, so the words are two lines of at most 72 characters each, for any name of 24 bytes and any label
(`tests/coop_proto_test.c` checks the widest): the status line holds the first sentence (`PlayerX uses an older co-op version (r17 or earlier).`),
the line under it (the one the save's own note uses: a temporary copy's note keeps it when there is one) holds `Both players need the
same Longshot test build; ask them to update.` or, for a newer game, `...; update your game.`; the same two lines come up on the
screen as notices (below), and the log has both sentences in one line. The name is the one the relay's roster gives for the member,
cleaned as every name is. A removal's own refusal still shows in the status for its 15 seconds.

**On screen.** Notices (**Notices** is not Off) show the two lines for 8 seconds, once for each session of the member and
verdict, in the feed above the dialogue, even though no room was accepted: the feed kind `HOS_COOP_FEED_VERSION` (renderer API 40)
carries the host's own words, drawn without a name before them; a scene or a cutscene hides them like the other lines, and leaving
the room takes them away.

**In the log.** `member <n> (<name>) uses co-op version <k> (<label>), this game's is <m> (<label>): the pair is refused, nothing
crosses it. <both sentences>`; for a build before the gate `member <n> (<name>) sends no co-op version, so it is a build from before the
gate; ...`; and when a later number makes the pair match again `member <n> (<name>) uses co-op version <k> (<label>) now, as this game does: the pair is no longer refused`.

**Tests.** `tests/coop_proto_test.c` (the message, the verdict of two numbers, the words and their widths),
`tests/coop_version_test.c` with `tests/test_coop_version.py` (real sessions: the same version, a newer maker and a newer joiner, a
game that sends no number as maker and as joiner, a number that arrives late, junk, a member that is never heard, a member that
comes back in another session, three in a room; and the docs' table), `tests/coop_chat_test.c` (the notice),
`tests/test_menu_coop_tab.py` (the tab's two lines and the interface's version 40) and `tests/coop_join_publication_test.c` (progress sync
does not wait for a refused member). Checked against real games: the build with the gate against r16's, in both directions.

### Mods

Two players with other RomFS mods do not play the same game: a chest that gives one item in one game gives another in the other (a Clawshot seed is exactly
such a mod), a text or a model differs, and progress one game shares means something else to the other. A room therefore refuses a pair whose loaded mods differ,
in words that say who has which, as it refuses a pair on another co-op version: nothing crosses between the two games, progress sync does not know the other player,
and the Co-op tab, a notice and the log say why. Two players with no mods at all, or with the same ones, notice nothing.

**What is compared.** The mods the game loaded from its `mods` folder (`host/mods.c`: a folder with a `romfs` below it, not one whose name starts with `-` or `_`),
each by its name and a hash of its files: for each file below the mod's `romfs` folder in the order of its path (lower case, `/`) the path, the size and a
hash of the bytes (BLAKE2b, 128 bits, Monocypher). A mod with no RomFS file is not one, and neither is one whose `romfs` folder is itself a link (the loader leaves it out, since the walk would cover the link's whole target); a folder below `romfs` that is a link is not followed. The puppet pack the game makes for itself is not a mod, and an `exefs` folder
is left out here as it is in the loader. What a file manager leaves in a folder and no game asks for is left out of the hash, so that the same mod on another system is the same mod: `Thumbs.db`,
`ehthumbs.db`, `desktop.ini`, `.DS_Store`, files whose name starts with `._` and a `__MACOSX` folder. Nothing of a file's bytes or of a path of this PC leaves the game: only names (the folder's name: its last folder below
`mods`, at most 23 characters; a run of bytes a screen should not be given, such as a letter that is not ASCII, becomes one `?`, so that a folder named in UTF-8 on one PC and in a code page on another is one name, and a
double quote becomes `'`), a 32-bit piece of each mod's hash and one 64-bit number for the whole. That number is the first eight bytes of BLAKE2b-128 over the domain
`longshot co-op mods 1` and, for each mod by its full name (cleaned as above, in lower case, at most 255 characters), the name and the mod's 128-bit hash: **two games play with the same mods when it is the same**. The
order of the folders does not matter beyond their names (the loader orders mods by name, so the names fix it), and a folder's case is not a difference.

**When it is hashed.** Once, on a thread of its own, after the loader has found the mods (`host/coop_mods.c`), so that the game does not wait for it: a seed of 139 files takes a
fraction of a second, a texture pack of several gigabytes takes as long as reading it does. The game's log says what was hashed:
`mods: co-op digest: <n> mods, <f> files, <b> bytes hashed in <s> s, whole <16 hex digits>` (and `mods: co-op digest: 0 mods, whole ...` with no mods). Until then this game's mods
are not known: its BUILD says the co-op version and no digest, the other game does not refuse it and does not take it for a build from before the gate, and nothing crosses either way
until the digest is here (`coop_set_mods_pending`, set before co-op starts; `coop_set_mods`, when the thread is done). A game with no mods layer at all (a test, a build without
`host/coop_mods.c`) is a game with no mods.

**Where it travels.** After the label in BUILD (`host/coop_proto.h`): `u8 format (1), u8 count of mods, u8 mods listed, u64 whole`, and for each of the first twelve mods (by name) `u8 name
length, name, u32 hash`; a BUILD that ends after the label has no digest (a game still hashing, or a malformed block, which is none), and what a later build appends after the block is ignored. It
is sent as BUILD is: when the game joins or a member does, again 0.3, 1 and 2 seconds later, every 2 seconds, and at once when this game's digest changes. The relay forwards it sealed and does not read it.

**The verdict.** Between two games of the same co-op version: the same `whole` is the same; another is `mods` (a refusal); a digest that is not known on either side is pending (nothing crosses, no words). Another co-op
version is judged first and said as a version. A digest that changes while the room is open (the mods layer sets it again) opens or closes the pair at once, with a line in the log each way.

**The words.** The first line says who has what, from the player's own side, and the second what to do:

> Bob has "Clawshot-seed-17"; you have "Clawshot-seed-16". Both players need exactly the same mods, files included.

The other shapes: `Bob has other files in "Clawshot-seed-16".` (the same mod, other files; `Bob has other files in 3 mods, such as "A".`), `Bob has "A", which you do not have.` (`Bob has 2 mods you do not have, such as "A".`),
`Bob does not have your mod "A".` (`Bob does not have 2 of your mods, such as "A".`) and, when the lists the two games say agree and the digests do not (more than twelve mods, one of them
beyond the listed ones), `Bob's mods are not the same as yours.` A mod is said to be missing from a game only when that game's whole list is listed. Each of the two lines is at most 72 characters for any names (a mod's name is cut to fit,
with two dots); `tests/coop_proto_test.c` checks the widest. The Co-op tab shows the same two lines as for another version, the notice (Notices not Off) shows them for 8 seconds, and the log has
`member <n> (<name>) has other mods than this game: the pair is refused, nothing crosses it. <both sentences>` and, when the mods match again, `member <n> (<name>) has the same mods as this game now: the pair is no longer refused`.

**Other mods, other players.** The comparison is of this game's mods against each other player's, so in a room of three, two with the same seed go on and each refuses the third, naming its mod. Refusing does not end the room.

**Credit.** Comparing each player's mods by a list of names and hashes follows the idea of daurosk's "Mods in co-op" (oot-remake-multiplayer 0.11.2, `lichii/hook/coop_mod_share.*`); no code was taken from it.
Their game tells the player and plays on; Longshot refuses, because a shared chest or a shared text that means two things is worse than a room that does not start.

**Tests.** `tests/coop_proto_test.c` (the digest's bytes, malformed and reduced blocks, the verdict, the words and their widths, a fuzz), `tests/coop_version_test.c` (real sessions: the same mods, two seeds, the same seed
with other files, a game still hashing, the process's digest changing, another version with other mods, three in a room), `tests/coop_chat_test.c` (the notice), `tests/test_menu_coop_tab.py` (the tab) and
`tests/test_coop_mods.py` (the hash of a real mods folder against an independent computation, and that it changes with every kind of change).

## Running a relay

```
python -I scripts/coop_relay.py [--host 0.0.0.0] [--port 24680] [--log-addrs] [--log-joins] [--max-rooms 1000] [--rooms-per-network 8] [--member-copies 480] [--member-bytes 262144] [--network-replies 20] [--room-removals 4096] [--no-stun]
```

Python 3, standard library only. A player who can reach it by UDP (forward the port on the router, open it in the
firewall) is all it takes; the others give its address to their games. The relay forwards the sealed datagrams of a
room and can read none of what the players send each other. It keeps only who is in which room, writes nothing to
disk, and loses its rooms when it stops: the room's maker makes it again under the same secret. Its log has one line
per room made, join, leave and removal, with names, member ids and a random room id (never the secret or the locator);
addresses only with `--log-addrs`; a line when a network's joins ran out or its answers ran out, or when a room's list
of removed players is full (each at most every 10 s); and with `--log-joins`, where each network's joins went.

- A room holds up to 8 players, is closed 10 minutes after the last one left (a minute, if nobody but its maker was ever
  in it), and a player the relay has not heard from for 15 s is dropped (the member id is kept for a minute so that the
  same game, with its rejoin token, joins again as the same member).
- The roster (who is in the room, each one's session, which one made it) goes out at a change, again 0.25 s and 0.75 s
  later, and every 5 s: a datagram is lost now and then, and roster updates are not acknowledged.
  A repeated unchanged roster refreshes the receive sequence/time without publishing a new view. Otherwise
  a game-thread context read between publication and the consent callback could briefly revoke body permission
  and delete/recreate a friend who never left. Member IDs, sessions, flags, names, count and order still publish
  real changes immediately. A context read in that gap never revokes anybody either: the members a read takes are
  the engine's accepted members listed by the live roster in the session the engine accepted them in, so a roster the
  engine has not heard yet changes only who is in the mask (a newcomer is not, a member that left is not, the others
  are); only this player's own room, a state other than joined, or lost terms close the permission there
  ([Presentation consent, member by member](#presentation-consent-member-by-member)).
  The consent consumer acknowledges a view only after applying it to its engine. If JOINED arrives before the
  native engine exists, the next session tick applies the current view once it does; no changed roster or
  periodic republication is needed to initialize identity and the signed charter.
- Limits: a source address answers a cookie challenge before the relay sends it anything larger than it sent; each
  member is limited to 480 forwarded copies and 256 KiB per second, a datagram forwarded to seven counted seven times
  in both budgets (bursts 960 copies and 512 KiB). `--member-copies` and `--member-bytes` change the rates; each burst
  is twice its rate. A control datagram or one sent to nobody still costs one packet and its bytes. Each
  network (an IPv4 /24, an IPv6 /48) gets 20 challenges a second, a join every 3 s after a burst of 20, and 8 open rooms;
  each room that forwarded to someone in the last 2 s to an equal share of the forwarding (rooms that send nothing, or
  send to nobody, take nothing); the relay as a whole to 5000 challenges a second and 8 MB/s of forwarding. A join
  attempt costs its network one join whatever the answer, and the same attempt sent again (its answer was lost, or it
  asks again for a room that is not there yet) is answered from memory without a charge while the answer is the same
  refusal. A sender that has shown its address (it answered a challenge, or it is a member rejoining with its token from
  its own address) still gets an answer to every CONNECT it sends: an error for a bad tag or a refusal, the joined
  answer again for a CONNECT sent again. Those answers, and the answers to STUN requests (below), are paid from one budget
  for the sender's network, 20 a second after a burst of 100 (`--network-replies` sets the rate; the burst is five times it),
  and a CONNECT over the budget is not answered at all. A game's CONNECT burst is four, 250 ms apart, so eight games
  behind one address that lose every answer use 32 of the 100. The relay keeps the budgets of at most 4096 networks, all
  three kinds together, and forgets a budget that is full again, and checks its own challenge budget first, so a flood
  from spoofed addresses leaves no
  state behind. The log says when a network's answers ran out (at most every 10 s), and the relay counts them
  (`replies_limited`).
- STUN: the relay answers a STUN Binding request (RFC 8489) on the port it already listens on, so that a game can learn its
  public address and port from the relay it uses. The answer is a Binding success response with the sender's
  XOR-MAPPED-ADDRESS and nothing else (an IPv4 sender on a dual-stack socket is answered as IPv4), without authentication
  and without making a room or a member: the only thing kept is the network's budget of answers. A relay datagram starts
  with the byte 0x4E and a STUN message with two zero bits and the magic cookie, so the two are never mistaken for each
  other. A request that is not a well-formed Binding request gets no answer,
  and neither does one smaller than its answer would be, because a forged source address must gain nothing: the answer is
  32 bytes (IPv4) or 44 (IPv6) and needs a request of 30 or 40 bytes (a common client sends 40). Each answer takes a token
  from the network's budget of answers, the one above, and from the relay's own budget for strangers (the 5000 a second of
  the challenges), so a flood of forged requests leaves no state behind. `--no-stun` turns the answers off: a STUN message
  is then dropped like any datagram that is not the relay's. The relay counts the answers (`stun`) and the requests that
  were too small (`stun_small`).
- A member that rejoins with its token from its own address and in its own session needs no challenge; from another
  address, or with a new session, it answers one first, so someone who saw its CONNECT cannot take its place. The
  challenges for a CONNECT with a member's valid token come from that member's own challenges (2 a second, 8 at once,
  kept apart for its own network and for the others), never from its packets, and from a share set aside for rejoins:
  1000 a second split equally among the open rooms for CONNECTs from other networks than the member's, and 1000 a second
  split among the rooms and then among the eight member numbers of each for CONNECTs from the member's own network. So
  a flood of CONNECTs with a member's token, someone else's or seen on the way, from another network neither drops the
  member's messages nor keeps its rejoin from its own network out of the room. A session that was in the room before is
  refused (the last 4096 of each room are kept). A flood from many networks can still use up the relay's 5000
  challenges a second for newcomers: a relay has finite capacity, and its operator's firewall is the place for more.
- A room remembers every player its maker removed (the client id and the address), for as long as the room lasts, so
  that none comes back as itself. That list has an end: after `--room-removals` removals (4096) the maker's further
  removals are ignored and the room takes no new member (`room full`); the players in it, and the ones already
  removed, are treated as before. The log says so when the list fills and, at most every 10 s, when it turns something
  away; the relay counts those (`removals_limited`). Four thousand removals is one every 3 s, the pace of one network's
  joins, for three and a half hours: far more than any room makes.
- `--host ::` listens for IPv6 as well as IPv4.

A full room can sustain 30 broadcasts per second from each of eight players: 210 forwarded copies per sender,
1,680 for the room. Even at the 1,100-byte ceiling of what a game sends that is 231,000 bytes/s per sender and 1,848,000 for the
room. Design for one body update at 15 Hz and one batch of all enemies a game leads at 10–15 Hz, not one packet per
enemy. Smaller state messages leave room for events and progress; 30 maximum-sized broadcasts leave only 31,144
bytes/s of each sender's byte budget, not room for another full-rate stream. Progress sections and pushes still pace
themselves at 32 KiB/s before relay fan-out (8 KiB burst); the periodic and on-join digests are separate. This is a
ceiling, not bandwidth reserved in addition to gameplay. The relay's unchanged
8 MiB/s total and equal shares support four such full rooms by bytes alone; more active rooms share less. Room shares
and the relay's total can limit traffic before a member's own ceiling. None of these rates promises delivery.

### Hosting a room on your own PC

Set `coop_host=1` in `longshot_options.ini`, or `HOS_COOP_HOST=1` in your own environment, then **Make a room**.
Nothing else needs starting. This is off by default and applies only to Make, not Join. Leave **Relay** empty for UDP
port 24680, or use `127.0.0.1:<port>` to choose another. An address in `coop_server` must be `localhost`, loopback or a
numeric address of this PC; a different host is refused with a clear log line, not silently replaced. `coop_port`
still selects the game's own client socket, not the relay port: normally leave it at 0. With **Relay** empty and
`coop_host` off, **Make a room** and **Join a room** end in `no relay: type its address in Relay (or coop_host=1 to host here)`
(a join leaves out the part in brackets: a game never hosts to join).

On one home network, give friends one of the addresses printed as `hosting: players on this network can try ...`,
and the room secret separately. They put that address in **Relay** and join with the secret. The maker's own game
connects over loopback; the relay listens for IPv4 and IPv6 on its own UDP socket and thread, forwards the sealed
messages without reading them, and never touches game memory.

Across the internet, forward that **one UDP port** on the router to the maker's PC, allow it through the PC's firewall,
and give friends the router's public address and port, or opt in to automatic mapping below. A router behind
carrier-grade NAT may not accept a port forward; use a reachable relay elsewhere or a VPN mesh in that case. Without
that opt-in the game does not discover a public address or change a router or firewall.
Windows may ask whether to allow Longshot on a network: allow the network you intend to host on, not every network
indiscriminately. A Windows PC hosting from its own game, with a Linux PC on the same home network joining its address
with the room secret, has been run once, on an earlier build of this co-op code: the Linux game joined, both players
accepted the room's signed terms, each saw the other's body walk, a chat line went each way, and Leave removed both
bodies. On that PC Windows had asked when that copy first hosted, and the answer was Allow, for private and public
networks (the prompt's own wording was not looked at). Not tested: internet play through a router forward, IPv6, other
Windows setups. In the other direction (Linux hosting, Windows joining) the Linux PC's own firewall dropped the game's
inbound UDP port, so the port has to be allowed on whichever PC hosts.

**Automatic port mapping (off by default):** set `coop_portmap=1` in `longshot_options.ini`, or
`HOS_COOP_PORTMAP=1` in your own environment, as well as `coop_host=1`, before making a room. This asks your router
to open **one UDP port to this PC while you host**, using PCP or NAT-PMP and, only when the router answers neither of them,
**UPnP IGD** (a search, the router's description of a few kilobytes, and three SOAP requests). A router that answers PCP or
NAT-PMP and says no (not authorized, no resources) is not asked again in UPnP: it has decided. No PC firewall rule is changed. The
mapper talks only to the numeric IPv4 default gateway, never a third-party service: PCP and NAT-PMP on UDP 5351; the UPnP search to the
gateway on UDP 1900 and, only when the gateway stayed silent, once to the multicast group `239.255.255.250`. An answer counts only when the
gateway sent it, and its `LOCATION` must be the gateway's own numeric `http://` address: no name lookup, no redirect, no other host (nor a
control URL on another host, a `URLBase`, a document type in the XML or a reply over 64 KiB). It sends no room secret. Linux reads the default
route from `/proc/net/route`; Windows uses IP Helper. Policy routing, multiple gateways and IPv6-only mapping are not covered. UPnP runs
as a state machine on the thread that already steps the mapper (the relay's, or the session's for the direct paths): never the game's thread,
and no step waits for the router.

The Co-op tab (and the control bridge's `coop_status`) says `hosting: players on the internet can try <address>:<port>` using the gateway's
**returned** address and port; the log says only `hosting: a public address was granted; the Co-op tab shows it`, and has the address too
only with `HOS_COOP_TRACE=1`. Give those to friends, and the secret separately. This is not an internet reachability
test: another NAT or a firewall can still block it. A private address or the shared carrier-grade range
`100.64.0.0/10` instead gets a warning that internet forwarding will not work. This mapping of the relay's port is never made when
joining or using somebody else's relay (the same switch maps [the direct paths' port](#direct-connections) of a player with
`coop_direct` on, and never in the same game as the relay's). It requests a 300-second lease from PCP or NAT-PMP and a 600-second one from UPnP, and
renews around halfway while hosting. A PCP or NAT-PMP gateway that grants more than 300 seconds gets a removal request, not a success message.
UPnP's answer to a mapping carries no lease: a router that answers error 725 (it keeps only permanent mappings) is asked for one that stays until
it is removed, and the log says `UPnP UDP mapping with no lease; it stays until it is removed`; Leave removes it, a crash does not (remove it in
the router's page). A router that says the external port is taken (error 718) is asked for another one from 49152 up, and the Co-op tab shows the
port it granted. A UPnP gateway whose own address is private or shared gets nothing asked of it, and the same warning as above. Leave, co-op off and
graceful game exit request removal and wait for the answer at most 100 ms; the log distinguishes confirmation from a lost/unanswered removal. A crash
leaves the last granted lease until the router expires it. Router bugs, an overlong grant or implicit traffic-created state
can last longer; the game cannot force a router to delete it. A refusal or timeout leaves LAN hosting working: use
manual forwarding, or leave and make a room again after fixing the network.

A VPN mesh such as **Tailscale or ZeroTier** also works with hosting as it is: friends on the same mesh put the
host's mesh address (and relay port) in **Relay**, then join with the room secret. No router port forward is needed;
leave automatic mapping off, and permit the mesh's traffic in the PC firewall if necessary. These meshes have not
been tested here.

The maker pays for forwarding: each member has 480 forwarded copies and 256 KiB per second, with a two-second burst;
a broadcast to seven costs seven copies and seven times its bytes. With eight members this bounds DATA forwarding at
2 MiB/s sustained, a 4 MiB burst, plus the rate-limited connection and roster traffic. The relay's outer forwarding
cap remains 8 MiB/s. Playing below the limits uses less. This is not a bandwidth measurement from a game run.

Unlike a relay elsewhere, this room ends when the maker leaves, turns co-op off or closes the game. The other games
can keep playing their own saves, but cannot exchange messages until the maker hosts again. No room state is saved.

The hosted relay uses the same datagrams, cookie challenge, roster repeats, rejoin tokens, silence/drop times and
network budgets as the script. It accepts only the room and local maker socket authorized by Make; remote CREATEs
cannot start another room. Multiple-room fairness and per-network room counts therefore reduce to one room. Its
opaque cookies use keyed BLAKE2b rather than HMAC-SHA256, still bound to the address, port and current/previous minute.
It remembers 4096 sessions and refusals, and at most 4096 network budgets. Like the script's removal bound
(`--room-removals`), it keeps at most 4096 removals; once full, it refuses new members rather than forgetting a removed
player. Like the script it has the budget of answers per network (20 a second after a burst of 100, shared by the answers
to CONNECTs and to STUN requests) and answers STUN requests on its port; `HOS_COOP_RELAY_STUN=0` turns the STUN answers
off on this PC (read when the room is made).
Only the latest refusal of a join attempt is remembered: when the reason changes, the attempt pays the network's
join budget again, even if the reason later changes back.

`tests/test_coop_host_relay.py` runs the applicable hostile-client and fake-clock cases from the Python relay tests
against both relays, using real loopback UDP for the C fixture. It also runs the session fixture through the C relay
at 0% and 30% simulated receive loss, and counts threads and sockets across starts, stops and hosted settings.

`tests/test_coop_portmap.py` uses authored PCP/NAT-PMP gateways on loopback, not a router: success, refusal, timeout,
non-public addresses, renewal/removal, malformed or oversized replies, off-by-default silence, a Join that sends
nothing even with `coop_host` and `coop_portmap` on, and the real hosted session's Leave/off/exit paths and Co-op tab
status. For a controlled test only, `HOS_COOP_PORTMAP_TEST_GATEWAY=127.0.0.1:<port>` redirects mapping to that
loopback responder. Any other or malformed value fails closed without contacting the default gateway. It does not
enable mapping by itself. UPnP is not tried under that override unless `HOS_COOP_PORTMAP_TEST_UPNP=127.0.0.1:<port>` names the
loopback fake IGD's SSDP port too (never the multicast group, never the real gateway; a malformed value, or one without the gateway override, sends nothing).

`tests/test_coop_upnp.py` runs the UPnP mapper (`host/coop_upnp.c`) against an authored fake IGD on loopback (SSDP, the description, the three SOAP
calls, a mapping table, leases, the faults 725, 718, 714, 606 and 402, every request kept): the exact requests, renewal at half the lease, removal,
the permanent lease after 725, another port after 718, a gateway behind CGNAT asked nothing, locations and control URLs on another host never
contacted, a redirect not followed, hostile or oversized descriptions, a router that never answers (no step waits; no thread is made), and
the mapper as `host/coop_portmap.c` has it: the fallback only when the gateway speaks neither PCP nor NAT-PMP, never after a refusal, the
words of the Co-op tab and of the direct paths, and a hosted game's relay thread mapping and removing. `tests/test_coop_upnp_ns.py` (Linux, no
root, skips itself where namespaces are refused) hosts a room in a network namespace whose default route leads to a fake router in
another: no test override, the gateway read from the route table, the game's own LAN address as the internal client, a router that answers
the unicast search and one that answers only the multicast group, and Leave removing the mapping. Neither is a real router, and the Windows
build of the mapper was only compiled for syntax.

`tests/test_coop_portmap_ice.py` runs the same gateway against the game's direct paths: sessions with an ICE backend (a fake whose wire the test
controls, and libjuice over loopback) in a room, with `coop_direct` probe and on. Nothing is asked of the gateway before a member is accepted; then
one mapping for exactly the port each player's agents are bound to (one for all of a player's agents on libjuice), renewed with the same nonce,
asked removed with the closing of that player's last agent, again for the next agents' port, and removed when the sessions end or the game's own
session is switched off (its thread waits for the answer); the router's public answer offered to the other player as a candidate, with no packet
sent to it; no mapping with the switch off or `coop_direct` off, and only the relay's port for a maker who hosts; no address in any log line.

## Rooms and secrets

A room is its secret: 18 characters of `23456789BCDFGHJKMNPRSTVWXYZ` (no vowels, no 0/1/O/I/L, no Q or E), typed in
any case, with or without `-` and spaces, shown `XXXXXX-XXXXXX-XXXXXX`. The game makes a new random one for each room it
makes, and the maker passes it on to the others (by voice, a chat message). The relay never learns it. A create of a
secret whose room is open on the relay is refused (it is not a join), so nobody can be put into a room they did not
mean to join.

### Invite codes

The room's secret and its relay in one text, with a check: `XXXXXX-XXXXXX-XXXXXX-CCCC@host:port`, for example
`H7K3WM-BCDFGH-234567-4477@relay.example.org:24680` (`host/coop_invite.c`). The first three groups are the secret, `host:port`
(`[IPv6]:port`) the relay, always with its port, and `CCCC` the check: the CRC-16/XMODEM (polynomial 0x1021, start 0) of
`SECRET@host:port`, the secret in capitals, the host in small letters, the port as a number, written as four digits of the secret's
own 27 symbols, the first the most significant. It finds every one wrong character in the code and every two neighbouring
characters swapped before any network is tried; other damage passes with the chance 1 in 65,536. A code is read out of a whole chat
line: any case, spaces, tabs and line breaks between its symbols and around the `@`, and punctuation, quotes and markdown around
it (the 22 symbols nearest the `@` are the code; the first whole code of a text is taken). A text with no check group
(`secret@relay`) is not a code, a port is never guessed, and a port is written without leading zeros, so that one relay has one
text. The secret and the relay keep their own fields; a code does not replace them.

A code holds the room's secret, so it is kept as the secret is: it is never logged, never written to the options file (nothing in
`host/coop_invite.c` logs or writes a file, and the game never saves what it was given), and a bug report removes it (the Bug
report's masks take an invite code and a bare secret out of both logs by their shape; the report's switch list never shows the value of
`HOS_COOP_INVITE`). A code that names a hosting PC shows that PC's address to whoever receives it: pass it on as you pass on the
secret, to the players of the room. `HOS_COOP_INVITE=<code>` (below) is the way a game takes one today; the Co-op tab's Join field and
a Copy-invite row come with the Co-op tab's own change.

## Switching it on: the game's settings

Co-op is off unless switched on. Off, the game opens no socket and starts no thread (`coop_init` in
`host/hos_main.c` returns at once). The settings are read once, when the game starts: `longshot_options.ini` (beside the
game, or in the launcher's user folder when it starts the game with `--user`), and the environment over it (a variable that is set wins over the file's line). The Insert menu's Co-op tab
(below) changes them while the game runs.

| `longshot_options.ini` | Environment | What it does | Default |
|---|---|---|---|
| `coop=1` | `HOS_COOP=1` | co-op on | off |
| `coop_name=` | `HOS_COOP_NAME` | the player's name in the room: at most 24 bytes of UTF-8 (a control or text-direction character, or a byte that is not UTF-8, shows as `?`) | `Player-` and four random hex digits, new at each start |
| `coop_server=` | `HOS_COOP_SERVER` | the relay: `host`, `host:port`, `[IPv6]:port` or a bare IPv6 address | none (the players run one); port 24680 |
| `coop_port=` | `HOS_COOP_PORT` | the game's own UDP port (one forwarded on the router, say) | 0: any free one |
| `coop_host=1` | `HOS_COOP_HOST=1` | Make a room hosts the relay on this PC; `coop_server` selects its local address/port, as above | off |
| `coop_portmap=1` | `HOS_COOP_PORTMAP=1` | ask the local IPv4 gateway for a short PCP/NAT-PMP UDP lease (UPnP IGD when it answers neither): for the hosted relay's port while hosting on this PC, and, with `coop_direct` probe or on, for the direct paths' port while a pair is looked for | off |
| | `HOS_COOP_AUTO=create\|join` with `HOS_COOP_ROOM=<secret>` | make or join that room at start, and stay: a room the relay lost (a restart) is made again by its maker and waited for by the others, for as long as the game runs (a room made on the Co-op tab comes back the same way but is waited for two minutes: [A relay that restarts](#a-relay-that-restarts)). `create` without a room makes a new one. For tests; with `HOS_COOP_ROOM` alone, the tab's Make a room makes the room of that secret | off |
| | `HOS_COOP_INVITE=<invite code>` | for a game started with `HOS_COOP_AUTO`: a whole [invite code](#invite-codes) is the room (`HOS_COOP_ROOM`) and the relay (`HOS_COOP_SERVER`) of this run, over what those held; the variable is removed from the environment at once, and the log says only `coop: HOS_COOP_INVITE: <how it read>` (no part of the code). A text that is no whole code (no check group, a wrong check, no port) changes nothing and says which. Like every `HOS_COOP*` name it is never taken from `longshot_env.txt`. For tests and parties | unset |
| | `HOS_COOP_DROP=<percent>` | a test's loss: that share of the received datagrams is thrown away | 0 |
| | `HOS_COOP_TRACE=1` | a log line for every datagram sent and received, and the relay's address | off |
| | `HOS_COOP_RELAY_STUN=0` | the relay this PC hosts does not answer STUN requests: by default a game can learn its public address from the relay it uses. Unset is on; set, the switches' rule (empty, 0, false, off and no are off). Read when the room is made | on |
| `coop_direct=` | `HOS_COOP_DIRECT` | `off`, `probe` or `on`. `probe` looks for a direct UDP path to each member this player accepted and reports it; every game message still goes through the relay. `on` does that and sends the game's messages to a member over the path once one is proven, through the relay otherwise ([Direct connections](#direct-connections)). Anything else is off, and says so. The Co-op tab's **Direct connections** row sets it too, in a running game ([The Co-op tab](#the-co-op-tab)): it writes this line, and a `HOS_COOP_DIRECT` that is set (even empty) holds the setting for the run | off |
| `coop_stun=` | `HOS_COOP_STUN` | the STUN server the direct paths ask for this game's public address: `host`, `host:port` (port 3478 when none) or `[IPv6]:port`; empty: the relay's own address and port | empty |
| `coop_stun_public=` | `HOS_COOP_STUN_PUBLIC` | the public STUN servers the direct paths also ask, one after the other until one answers, when the STUN server above reports a private address as this PC's own (the relay is on this PC's own network, or across a VPN): `host` or `host:port` (port 3478 when none; IPv4 servers; at most four, separated by commas, semicolons or spaces), or `off` (also `0`, `false`, `no`) for none; empty: `stun.l.google.com:19302`, then `stun.cloudflare.com:3478`. Used only while `HOS_COOP_DIRECT` is `probe` or `on`; the server it asks sees this PC's public address ([Direct connections](#direct-connections), "What a public STUN server learns") | empty |
| `coop_direct_port=` | `HOS_COOP_DIRECT_PORT` | the first of ten local UDP ports the direct paths use (one is taken, shared by every pair of this game) | 24690 |
| `coop_direct_lan=0` | `HOS_COOP_DIRECT_LAN=0` | keep this PC's own (LAN, VPN) addresses out of what the members are told; what a STUN server reports still is offered: the public address, and, when the STUN server is on this PC's own network, the private one it reports (a LAN address too, which no player outside that network can use: `coop_stun_public` asks a public server for the address that can be) | 1 |
| | `HOS_COOP_DIRECT_DROP=<percent>` | a test's loss: that share of the datagrams that arrive over a direct path is thrown away | 0 |

None of these variables is taken from `longshot_env.txt`: the game leaves out every line of it whose name begins
`HOS_COOP`. That file is passed around between players and comes with packs; one that could set them would switch
co-op on, name its author's relay and put whoever uses it into its author's room. Co-op is switched on in
`longshot_options.ini` and on the menu's Co-op tab; the variables are for the player's own environment and for
tests (the file `HOS_ENV_FILE` names, a test run's own, sets them like anything else).

In a room the game sends the relay a PING every 2 s (the keep-alive that also holds a home router's mapping open; the
PONG gives the round trip), and takes 8 s without any datagram from the relay as the relay lost: it joins the same room
again as the same member (`relay lost; rejoining`). Reaching the relay is a burst of four CONNECTs 250 ms apart, then a
wait of 1, 2, 4, 8 and 15 s between bursts. When the player leaves the room, switches co-op off or closes the game's
window, the game says BYE to the others and LEAVE to the relay (twice each, in under half a second), so the others see
the player go at once. One host thread does all of it, as the Discord status's does; it never touches the game's
memory. The thread exists only while co-op is switched on: switching co-op off, or closing the game, asks it to end
and waits for it (at most 0.4 s), with the socket closed; switching co-op on starts it again.

### A relay that restarts

A relay that was stopped and started again has no rooms. The players' games notice it after 8 s without a datagram
(`relay lost; rejoining`) and the relay answers their rejoin `no such room`. Every game then gets its room back by itself,
whether the room was made and joined on the Co-op tab or came from `HOS_COOP_AUTO`, with nothing to press:

- The game whose own Make a room made the room makes it again, under the same secret (`room XXX… is gone from the relay`,
  `creating room XXX… again`), and the relay marks it the room's maker again.
- The others ask for it. Until the maker's game has made it again (it noticed the loss when they did, give or take a
  keep-alive) they are told `no such room`; right after the loss they ask again after 1, 2 and 4 s (the next one 10 s after the fourth, then every 15 s), so
  that a joiner that was a moment early is in the room again a second or so after the maker. A room that is really gone
  is asked for every 15 s once those are over, not in a storm: the same attempt asked again costs the relay none of the network's joins.
- A game started with `HOS_COOP_AUTO` waits for the room for as long as it runs. A game whose room came from the Co-op
  tab waits two minutes from the relay's first `no such room`, then leaves (`room XXX… did not come back in 120 s`): the
  tab says `the room is closed` and the players Make and Join again.
- If another game made the room first, the maker's game joins it as an ordinary member (`room XXX… is open already;
  joining it`), as for `HOS_COOP_AUTO`.
- What each player accepted is as ever ([What joining a room means for your save](#what-joining-a-room-means-for-your-save)):
  a room that comes back under the same secret is not a new offer when the same players with the same keys and the same
  rules from the same maker key are in it; a different maker key, other rules, a new player and a game that started again
  are each a new offer. Every join is a new session, so what the session layer bound to the old sessions does not carry
  over by itself: the layer above binds an accepted key to its member's new session once that member says who it is.

### A game that ends without a goodbye

The goodbye is said on the game's own ways out only: each ends in `hos_close_finish` in `host/hos_relaunch.c`, which says it
(the window's close, the control bridge's `quit` in `host/control.c`, and on Windows a windowless game's stop route in
`host/windows_stop.c`: a plain `taskkill`, Ctrl+C). Co-op installs no signal handler. With a window, SIGTERM and SIGINT close the
window (SDL turns them into its quit event), so the goodbye is said. A game that is killed (SIGKILL; SIGTERM or SIGINT
for a game without a window, as `HOS_HEADLESS` test runs are), crashes, or loses its network says nothing, and the
relay goes by silence:

- **0 to 8 s:** nothing changes for the others. The player is still in their roster; what they send still goes to its
  address and is lost there. State messages continue; reliable events for that member wait for an acknowledgement.
- **after 8 s** without a datagram from the member, the relay's roster marks it away: the others' logs say
  `<name> (member <n>) is away`, and the Co-op tab shows the member as away. A game whose network
  only stalled sends again, and is `is back`.
- **after 15 s** the relay drops the member: its log says `<name> (member <n>) dropped, silent 15 s`, and the others'
  `<name> (member <n>) left the room`, as after a goodbye. The relay keeps the member id for a minute, so the same game,
  still running, joins again as the same member (`rejoined room`); a game started again is a new member.

So a killed game shows as present for 8 s and as away for 7 s more. Its progress up to its last message is with the
others already; nothing is taken from anyone when it goes.

### The Co-op tab

The word **Experimental** stays above the tab's status box on every visit, even while co-op is off. It is a label,
not a setting or a first-use notice; the tab name and the existing rows are unchanged. Use a copy of your save for
playtesting, and expect behaviour to change between builds.

The Insert menu's last tab does the same from the game, with no setting written by hand. **Your name** and **Relay**
are `coop_name` and `coop_server`. **Make a room** and **Join a room** (the secret typed or pasted) switch co-op on for
this run and make or join the room. In a room the tab shows its state and the relay's round trip, the **Room secret**
(masked until Enter shows it), and a line per player with the fingerprint of the key their game signed; **Accept the
room** shows while the room waits for your acceptance (see "What joining a room means for your save"), **Leave the
room** always. The game that holds the maker's key also gets **Remove a player** and **Reset the pools**, once it has
accepted the room. **Remove a player** drops the player's key in every game and asks the relay to drop the member, which the
relay does only for the member it names the maker: a game that made the room again after its maker's game ended joined as an
ordinary member, the relay has no maker for the room, and the tab says `the relay has no maker for this room, so it cannot
remove players; make a new room` for a few seconds (the relay keeps the player in the room; the games no longer take what the
player sends). **Room rules**, outside a room and for that game, opens a page with the rules of a room this game
makes (`coop_progress` .. `coop_ammo`, see "What is shared") and **Co-op at start** (`coop`); its first row, **Preset**, sets the page from a
named set of rules ([Room presets](#room-presets)). Accept, the remedies and
Leave take a second press. `HOS_COOP_DEMO=1` runs the tab on a made-up room, for screenshots: no session starts and
nothing is sent.

**Direct connections** is the tab's last row, under an **Advanced** heading (the relay is how every message goes unless you choose
otherwise, and it shows nobody this PC's addresses). It is the `coop_direct` setting of [Direct connections](#direct-connections) as a choice of three: **Off** (the
default), **Try direct (probe)** and **Direct (on)**. It is shown once co-op is on, in a room or not, and not while the tab says "Co-op is
off" (there is no session to follow it then). Left and Right, or Enter, step through the three, and the choice takes effect at once: the
session in its room ends or starts its path layer (a change between probe and on starts the pairs again), nothing else restarts and the room
is not left. The choice is saved as `coop_direct=off`, `probe`
or `on` in `longshot_options.ini`, which the next start reads. The environment wins, as for every other setting: with `HOS_COOP_DIRECT` set,
even empty, the row shows the variable's value for this run, without arrows, the file keeps the player's own line, and nothing in the game
changes it. While the row is not Off, a line under it says that accepted friends see this PC's addresses (LAN, VPN and the public one;
`coop_direct_lan=0` keeps the first two out) while direct connections are on.

While the row is not Off, the list of players says in brackets, after "you", "maker" and "away", how each friend this PC accepted is
reached: **relay** (through the relay: no pair yet, none needed because the member's relay runs on its PC, or the last attempt failed and
the game waits to try again), **direct** (a direct path was found and proven; with **Try direct (probe)** the game's messages still go through
the relay, with **Direct (on)** they go over the path) or **checking** (a path is being looked for, its addresses are being tried, or a
direct path that heard nothing for 1.5 s is being looked at again). They are the states of the pair in the [log](#log-lines): relay and
waiting show **relay**, gathering, checking and suspect show **checking**, direct shows **direct**. A player this PC has not accepted, and you,
get no word; none shows while the row is Off. (Renderer API 40: `MkwVkCoopMember.path` and the host command `HOS_COOP_CMD_DIRECT`,
`gpu/vk/vk_api.h`.)

**A player whose game is another co-op version** ([Co-op version](#co-op-version)) is named in the status box's two lines, in words:
`PlayerX uses an older co-op version (r17 or earlier).` and, under it, `Both players need the same Longshot test build; ask them to update.` (a
newer game's: `...; update your game.`). The first of such players, by member number, is the one named; a removal's own refusal
(`the relay has no maker for this room ...`) shows in its place for its 15 seconds, and a temporary copy's note keeps the second line.
The player stays in the list of the room and in its count, with no key and no accept: the room is for the others.
A refused make or join says what to do next, in the status line, within its first 44 characters (the line holds about 45 at the Large
menu size): `no such room: check its secret`, `the room is full: ask its maker`, `removed by the room's maker: ask them`,
`relay and game versions differ: update one`, `the relay is full: use another relay`, `room already open on the relay: join it`,
`too many joins from here: try in a minute`, `too many rooms here: join one or wait 10 min`, `relay saw this session before: join again`,
`the relay refused: try again later`, `the room is closed: make or join one`; and `cannot open a UDP socket: check the firewall` and
`cannot find the relay's address: check Relay` for the two failures before any answer. The [log](#log-lines) keeps the longer reason
alone (`no room: no such room`). The selection comes back to the row that was pressed, **Make a room** or **Join a room**, and the
secret typed in **Join a room** stays in its field until the room is joined, so a typing mistake is corrected and sent again.

The tab's list runs on from its last row to the players of the room (**In the room**). The keys and a controller bring them into view
when the last row is selected (Up from the first row wraps to it): the list scrolls to its foot as far as the selected row stays in
view, so at the Large size the first players show and the mouse wheel scrolls on. A row chosen with the mouse never moves the list.
The **Room rules** page has a title above its rows: `Room rules for rooms you make`, or, in a room, `Room rules, signed by the maker`.
While the room plays down but not out ([Down but not out](#down-but-not-out-engine-only)), a player who is not up has a word in the brackets beside its name, yours
included: `down 0:41` (the bleed-out time its own game last said, counting down), `watching` or `out`. The host gives the tab the state and the seconds
(`MkwVkCoopMember.downed`, `downed_left_s`, from `hos_oot_coop_downed_member`); a player who is up has no word.

The text fields take keyboard input or a paste. With a controller, Left and Right move the caret, the left shoulder
removes a character, and Paste, Done and Cancel work as in Custom output size. Unlike that numeric field, the name,
relay and room-secret fields have no character picker, so they do not show Character or Add prompts.
The Controls page's hold-to-toggle applies to gameplay, not these text actions. Editing uses physical pad presses
and the keyboard's editing keys; saving a name or relay keeps the controls' saved Toggle flags, and changing a Toggle
keeps the name and relay.
The text-field fixture composes the actual raw-pad edge/repeat path with text release in one host callback table.
It retains the combined Mono/custom-size restart and gameplay-latch isolation cases; chat shortcut dispatch is
exercised separately by the chat fixture, not replaced by a dummy implementation in the raw-pad test.

## Direct connections

With `coop_direct=probe` or `coop_direct=on` the game looks, for each other member of the room it has accepted ([Accepted members](#accepted-members);
a member only present, as for chat, is not accepted), for a UDP path between the two PCs that does not go through the relay, and says
what it found. With `probe` **every message of the game still goes through the relay**, as with `coop_direct=off`, which is the default and
opens no extra socket, no thread and sends nothing. With `on` a message to a member goes over such a path once it is proven, and through the
relay in every other case; the relay stays the fallback and what carries a pair that finds nothing.

What happens, for a pair of players who accepted each other: each says HELLO to the other through the relay; then each
opens an ICE agent ([libjuice](https://github.com/paullouisageneau/libjuice), `third_party/libjuice`, built into the
game; the lower member's agent is the controlling one) and tells the other its credentials and the addresses it can be
reached at (this PC's own, the one the STUN server reported and, when that is a private address, the public one a public STUN server reported) in a PATH message (kind 21, `host/coop_proto.h`),
sealed with the room's key like any other message, through the relay; the agents check the pairs; when one works, each
side sends a PROBE over it and waits for the ECHO. Then the pair is direct, and the log says so. ICE reporting a pair is not
enough for `on`: a message uses the pair only after a sealed PROBE has come back over it.

- **Who is told what.** Only a member this player accepted is sent a HELLO or an address, and the acceptance is asked
  again at every send: withdrawing it, the member leaving, a new session of the member (it joined again) or of this player
  closes the agent at once. The addresses are in sealed messages: the relay forwards them and cannot read them (it already
  sees where each player's datagrams come from). A member sees this PC's addresses, which is why only accepted members do.
  `coop_direct_lan=0` keeps this PC's own LAN and VPN addresses (the host candidates) out. What a STUN server reported is offered all the same,
  and when the STUN server is on this PC's own network that is a LAN address too: the game cannot tell which member could use it, because the
  relay never says where a member reaches it from (the roster has names, sessions and flags, no address), so it stays among the candidates, and
  the public address a public STUN server reported (below) is offered beside it.
- **What is refused.** Loopback, link-local, unspecified and multicast addresses are never taken from a member nor
  offered; more than eight candidates, a message of another session or attempt, one from a member that is not accepted,
  and one on the wrong route (a PROBE through the relay) are thrown away and counted. A member's datagrams over a pair
  have a budget, the relay's own for each member (480 a second, 256 KiB a second, a burst of twice that), and so do its PATH
  messages (16 a second): the relay's limit does not reach a pair, so the receiver applies it, and what is over it is thrown
  away and counted (`thrown away` in the stats line). A datagram over a pair must be a sealed message of that member to this
  player, in this room and session, not seen before; anything else is thrown away.
- **STUN.** The relays answer STUN ([RFC 8489](https://www.rfc-editor.org/rfc/rfc8489)) on their own port, so by default no
  other server learns that the game is played; `coop_stun=` names another. With no STUN server, or one that does not
  answer, only this PC's own addresses are offered: two PCs on one LAN still find each other. Through two routers only a
  public address helps, and only if each router keeps one outside port for the game (the common "easy" kind).
- **A public STUN server, when the relay's answer is private.** A game that reaches its relay over its own network (a maker on the
  relay host's LAN, whose relay is reached at its LAN address) or through a VPN is told a private address as its own (10/8, 172.16/12,
  192.168/16, 100.64/10 of a carrier's NAT, link-local, loopback): no player outside that network can send a check to it, so without a
  public address nothing but the relay can carry such a game to a player on the internet, whatever the routers do. When an agent reports one
  and `coop_stun_public` is not `off`, the game opens one more agent on the same UDP socket (so the answer is what the internet sees of that
  port), asks the first of the public servers (by default `stun.l.google.com:19302`, then `stun.cloudflare.com:3478`) and offers the public
  IPv4 address and port it reports to the accepted members as one more `srflx` candidate, beside the private one, which stays (a member on that
  network needs it). A server that says nothing for 4 s, whose name is not found, or that answers an address that is private or not IPv4 is
  followed by the next; when all have failed the log says so once and the pair goes on with what it has. It is asked once for each socket
  (a new socket, after the last agent closed, asks again), only IPv4 servers are used, and the names are looked up on a thread of their own,
  so the co-op thread never waits for the resolver. Two PCs still need each other's routers to let the first checks through (each side's first
  check opens its own router for the other's address and port, the common "easy" kind of router); a carrier's NAT that gives every destination
  its own port, or one that refuses what it has not seen go out, leaves the pair on the relay as before.
- **What a public STUN server learns.** Only while direct connections are on (`probe` or `on`, never with the default `off`, which opens no
  socket) and only when the STUN server above reported a private address: it sees this PC's public IP address and the port its router gave
  the game, and that something asked, as with any STUN request, which carries no room, name or key and is answered with that address. It
  learns nothing of the room or the other players. `coop_stun_public=off` never asks, `coop_stun_public=` with your own servers asks those.
- **Ports.** The game uses one UDP port from `coop_direct_port` to that plus nine for all its pairs. A firewall that
  blocks it, a router that does not map it and carrier-grade NAT leave the pair on the relay; nothing is lost.
  The game's agents share one UDP socket, on whichever of those ten ports is free (not always the first); every pair uses it until the last agent closes.
- **Automatic port mapping of that port.** With `coop_portmap=1` or `HOS_COOP_PORTMAP=1` (the switch of [the relay's mapping](#hosting-a-room-on-your-own-pc);
  no `coop_host` needed) and `coop_direct` probe or on, the game asks the router (PCP, then NAT-PMP, then UPnP when it answers neither; the numeric IPv4 default gateway only) for a
  300-second mapping (UPnP: 600) of the port the agents are bound to, once the first agent has told which it is (so only after a member was accepted), renews it
  around halfway, and asks for its removal when the last agent closes, the room is left, co-op or Direct connections go off or the game closes; agents that
  come back on another port get a mapping of that one. A public address in the answer is offered to the members this player accepted as one more
  candidate (`srflx`, an address a member can send a check to before this PC has sent it anything); the STUN server's answer is the same address when the
  router maps the game's outgoing datagrams as it mapped the port, and then there is still one candidate. A private, shared or non-public answer is logged
  and not offered, and a refusal or no answer leaves the pair to the relay. Never both mappings in one game: a maker who hosts the relay opens no agent
  and maps the relay's port only. It does not open the PC's firewall and covers IPv4 and one default gateway.
- **Ends and tries again.** A pair that finds nothing in 20 s, that ICE reports failed, or that hears nothing from the
  member for 4 s, is closed (`no direct path`) and tried again after 10, 30, 60, 120 and 120 s, then not until the roster
  changes or the game joins again; a pair that then stays direct for a minute (not suspect in between) forgets the failed
  attempts before it (`direct for 60 s: the failed attempts before are forgotten`), so five blips of the network over a long
  session do not end the direct path for good, and five failures in a row still do. A room whose relay runs on the maker's PC makes no pair with the maker: the relay is that
  hop already.

### Mode on: where each message goes

A message to a member takes the route its pair allows at that moment:

| The pair is | A message to the member goes |
|---|---|
| not there, still being looked for, not proven yet, waiting to try again, or the member is no longer accepted | through the relay, as with `off` |
| direct: a PROBE came back, and the member has been heard from over it in the last 1.5 s | over the pair only: the relay carries none of it |
| suspect: nothing came from the member over the pair for 1.5 s, or it is heard but has not answered a PROBE of this player's for 1.5 s (the way from this PC is broken and the other works: the member, hearing nothing of it, is suspect as well) | over the pair **and** through the relay: the receiver takes the first copy and counts the second as a path duplicate (`duplicates` in the stats line), not as a lost datagram |
| down: nothing heard from the member for 4 s (one that is heard but never answers stays suspect: the member, hearing nothing, closes the pair and says so) | through the relay alone; the agent is closed, the member told, and a new agent tries again after the waits above |

A suspect pair is direct again when it works both ways: something came from the member over it and an ECHO of a PROBE of this player's came, each within 1.5 s.
An idle pair sends a PROBE every 0.5 s and the member answers each with an ECHO, so a quiet pair is not mistaken for a broken one, a pair broken in one
direction is found within about 1.5 s by the side whose way is broken (no ECHO comes back) and by the other (nothing comes), and the router's mapping stays open. The two ends choose
their route independently: one may send over the pair while the other still sends through the relay, and both receive either.

What sends a message over a pair is the same sealed datagram the relay would forward (24-byte header, sealed message), so a receiver
needs no new parser, no new key and no new counter; the message layers, events, sync, consent and chat do not know that a pair exists.
A message that loses 1.5 s on a pair that went quiet is covered by what is above it: the pose is replaced 15 times a second, the digests
repeat every 2 s, and a reliable event is sent again every 250 ms with a new seal, so the first copy that reaches the member by either
route is the one it takes, once. The pair that refuses a datagram (its socket failed) leaves it to the relay. A message for everyone is
one datagram for the relay to copy while no pair carries any member's messages; as soon as one does it is sealed once for each member and
each copy takes its own member's route, so a member without a pair costs the relay one copy as before. Each pair is judged alone: a room
needs no particular pair to work. While a pair carries messages the game thread waits 2 ms, not 8 ms, for the relay's socket between steps, so a
datagram that arrives over a pair (and a message queued to be sent) waits 2 ms at most; with no such pair the step is 8 ms as before, and the thread
sleeps between steps (its CPU time with and without a pair is measured in `tests/coop_direct_test.c --cpu`).

- **On is a choice, not the default.** `coop_direct=on` is set in the options file, in the environment (`HOS_COOP_DIRECT=on`) or with the Co-op tab's
  **Direct connections** row, **Direct (on)** ([The Co-op tab](#the-co-op-tab)), which also changes the running game, room and all, at once.

### Log lines

| Log line | When |
|---|---|
| `coop_direct=probe (from <where>): a direct path is looked for to each member you accept, from local UDP ports <a> to <b>, with <the STUN server of coop_stun \| the relay's own address as the STUN server>[, without this PC's LAN addresses]; every message of the game still goes through the relay` | at start, with the setting `probe`; and when the Co-op tab's row is set to Try direct (`<where>` is then `the Co-op tab`) |
| `coop_direct=on (from <where>): a direct path is looked for to each member you accept, ...; a message goes over a direct path to a member once one is proven, and through the relay otherwise` | at start, with the setting `on`; and when the Co-op tab's row is set to Direct |
| `coop_direct=<text> is not off, probe or on: direct paths stay off` | the setting is something else |
| `coop_direct=off (from the Co-op tab): direct paths are closed; every message of the game goes through the relay` | the Co-op tab's row was set to Off while the setting was probe or on |
| `coop: when the STUN server of the direct paths reports a private address, a public STUN server is asked (stun.l.google.com, then stun.cloudflare.com); coop_stun_public=off turns that off` | with `coop_direct` probe or on, after the `coop_direct=` line, with the built-in servers |
| `coop: coop_stun_public: when the STUN server of the direct paths reports a private address, the <n> public STUN servers of coop_stun_public are asked, in order, until one answers` | the same, with a list of the player's own |
| `coop: coop_stun_public is off: no public STUN server is asked, whatever the STUN server of the direct paths reports`, `coop: coop_stun_public: no usable server: no public STUN server is asked` | `coop_stun_public=off`, or a list none of whose entries can be used |
| `coop: coop_stun_public: <n> entries are not a host or host:port of an IPv4 server, or come after the fourth, and are not used` | a list with such entries (the names are not echoed) |
| `direct paths: probing; every message of the game still goes through the relay`, `direct paths: on; a message goes over a direct path to a member once one is proven, and through the relay otherwise` | each time the game is in a room with the setting on |
| `path to member <n>: looking for a direct path`, `path to member <n>: checking addresses` | both HELLOs are through; the other's credentials arrived and the agent is checking |
| `path to member <n>: direct (<pair>) in <s> s` | a pair works; `<pair>` is the kinds of the two addresses, `host/host`, `srflx/host`, `host/prflx`, `srflx/srflx` ... |
| `path to member <n>: nothing over the direct path for 1.5 s[; messages go both ways]`, `path to member <n>: the member has not answered over the direct path for 1.5 s[; ...]`, `path to member <n>: direct again` | the pair went suspect (with `on`, messages go over the pair and the relay), and came back. A pair that does this over and over has six such lines in a minute and then `it keeps going quiet and coming back; that is not logged again for a minute` |
| `path to member <n>: no direct path (<why>); the relay carries it` | nothing found in `<k>` s, `ICE failed`, `the direct path went silent` (4 s), `the other player gave up`, `cannot start ICE` |
| `path to member <n>: trying again (attempt <k>)` | the wait after a failure is over |
| `path to member <n>: closed, the member is no longer accepted or is not there; the relay carries it`, `... closed, the member joined again; ...` | the acceptance was withdrawn, the member left or joined again |
| `path to member <n>: its relay runs on its PC; no direct path is needed` | the member hosts the room's relay |
| `direct paths are not available in this build`, `direct paths could not start` | the setting is on and no backend is linked, or the agents' memory ran out |
| `direct paths: the STUN server of coop_stun could not be found; only this PC's own addresses are offered` | `coop_stun` names a host that does not resolve |
| `direct paths: the STUN server saw a private address of this PC; asking a public STUN server for the one the internet sees` | an agent's server-reflexive address is private (10/8, 172.16/12, 192.168/16, 100.64/10, link-local, loopback) and `coop_stun_public` lists servers: once for each socket |
| `direct paths: public STUN server <name> answered; its answer is offered to the members this player accepted` | the first public server that gave a public IPv4 address; `<name>` is its name in the list (`number <n> of coop_stun_public` for one given as an address), never an address |
| `direct paths: no public STUN server answered; only the addresses already offered are` | every listed server was silent for 4 s, not found, or gave no public IPv4 address |
| `direct paths: asking the local gateway for a UDP mapping` | `coop_portmap` is on and the first agent has told its port |
| `direct paths: router UDP port <n> is mapped to this game; offered to accepted members` | the router granted the mapping; `<n>` is the port it returned, the address is not logged |
| `direct paths: PCP and NAT-PMP are not available; trying UPnP on the same gateway`, `direct paths: asking the local gateway for a UPnP mapping` | the gateway speaks neither, and `coop_portmap` is on: [UPnP](#hosting-a-room-on-your-own-pc) is tried |
| `direct paths: <PCP\|NAT-PMP\|UPnP> UDP mapping, lease <n> seconds; renewed while the direct paths are open` | a grant or a renewal |
| `direct paths: UPnP: the gateway answered the search`, `... the gateway's answer names another host; ignored`, `... the router refused the mapping (error <n>)`, `... the router already forwards that port; asking for another`, `... the router only keeps mappings until they are removed; asking for one of those`, `... UPnP UDP mapping with no lease; it stays until it is removed` | UPnP's steps; numbers only, never a router's text or an address |
| `direct paths: the router's answer is private/shared/non-public; not offered` | the router's address cannot be reached from the internet |
| `direct paths: gateway refused automatic mapping; the relay carries the game`, `... gateway mapping timed out ...`, `... no IPv4 default gateway found ...` | the router has none of PCP, NAT-PMP and UPnP, refused, or did not answer: nothing is offered (the UPnP words: `no gateway answered PCP, NAT-PMP or UPnP`, `gateway has no UPnP port-mapping service`, `gateway has no internet address to map`) |
| `direct paths: the router's mapping expired; no mapped address is offered` | the lease ran out without a renewal |
| `direct paths: UDP mapping removal confirmed by the gateway`, or `... requested; no confirmation, ...` | the last agent closed, the room was left, co-op or Direct connections went off, or the game closed |
| `a datagram over a direct path that is not a message of its member to this player was thrown away` | at most every 30 s |

No line has an address in it, the mapping's lines too: they name the port the router returned. The stats line of every minute (below) ends with each member's path state: `; paths: member 2 direct (sent 812,
taken 790, duplicates 14, thrown away 0), member 3 relay`, where `sent` and `taken` are the datagrams over the pair, `duplicates` the copies that
came by both routes, `thrown away` what the member's budget refused, and a pair that failed shows `failed <k>` and its state (`gathering`,
`checking`, `suspect`, `waiting`). It prints when anything changed, and counts the pairs' datagrams.

### Tests

`tests/test_coop_path.py` runs the path layer (`host/coop_path.c`) against a scripted ICE backend on a clock the test moves, with every
state and where a message goes in each, and the public STUN fallback (which addresses count as private, the servers in order, one that is silent,
not found or answers a private or IPv6 address, the answer forgotten with the socket, no address in the log, the names looked up without holding
a step up); `tests/test_coop_events.py` has the case that feeds the session a message that came by the relay
and over a pair; `tests/test_coop_direct.py` runs sessions through `scripts/coop_relay.py` with a stand-in ICE backend whose wire the test
can block (one way or both), lose or reopen (`tests/coop_ice_fake.c`) and, with libjuice, over loopback, in `probe` and `on` mode, under
AddressSanitizer, UBSan and ThreadSanitizer, with a room whose relay runs on the maker's PC, with the setting read from the environment and with it changed in a room as the Co-op tab's row does (`coop_set_direct_mode`).
The driver runs at most as many of its 17 runs at once as it has cores divided by four (`--jobs N` or `COOP_DIRECT_JOBS` set it): the runs wait on the product's own timers (a pair is suspect after 1.5 s without a datagram), which a PC with more threads than cores fires by chance. In the runs that throw 30 % of the relay's datagrams away, a count of messages is bounded by the binomial distribution so that a correct product fails the check less than once in a million runs (`binom_at_least` in `tests/coop_direct_test.c` has the formula), and the sessions take a relay silence time of 5.4 s instead of 1.5 s so that the relay-lost rule (a session that hears nothing from the relay rejoins as a new session, which nobody accepted) cannot fire by chance in a run;
`tests/test_menu_coop_tab.py` checks the row, its warning, the players' words and the host's side of both (the options file's words, `coop_direct=off|probe|on`, are in `tests/test_menu_feature_rules.py` and `tests/test_menu_env_overrides.py`);
`tests/test_libjuice_ice.py` runs the library alone. `tests/test_coop_ice_nat.py` (Linux, no root: it makes its own user and network
namespaces with `unshare -Urn`, and skips itself where that is refused) runs three real sessions and the relay behind simulated routers:
two port-restricted NATs find a direct path through the relay's STUN answers (`srflx/srflx`), the third, which picks a new outside port for
every destination, stays on the relay, and nothing is lost. They need no game, no network and no second PC. Real routers, a real WAN and
Windows were not tried.

## The log

Every line of the session starts with `coop: `. The room's secret never reaches the log: a room is named by its first
three characters and `…` (`room H7K…`). A remote relay's address is logged only with `HOS_COOP_TRACE` on (`=1`; `=0`
is off, as for every on/off switch: `env_on`). Hosting deliberately logs this PC's candidate LAN addresses and port
so that the maker can give one to friends (the log is where they are listed); the hosted relay's automatic mapping logs its
lease, and the gateway's returned address and port only with `HOS_COOP_TRACE` (the Co-op tab says them; the direct paths' mapping logs no address).
It never logs the room secret. The log still holds names (yours and the other players'), keys and the room's first characters:
[what leaves your PC](#what-leaves-your-pc) says which of it a report takes.

| Line | When |
|---|---|
| `on, as <name>; the relay from HOS_COOP_SERVER` (or `longshot_options.ini`), or `...; no relay given (...)` | at start, co-op on |
| `HOS_COOP_AUTO=<create\|join>: room XXX… at start` (or `a new room at start`) | the room the game makes or joins at start |
| `HOS_COOP_INVITE: <words>` | at start, when `HOS_COOP_INVITE` is set: `invite code taken: its room and its relay are used`, or why it was not (no check group, a wrong check, no relay port); never a symbol of the code or its relay |
| `connecting to the relay`, `the relay answered in <n> ms` | each attempt; the first answer of one |
| `room XXX… created (member 1)`, `joined room XXX… as member <n>`, `rejoined room XXX… as member <n>` | in the room |
| `<name> (member <n>) joined the room`, `... left the room`, `... is away`, `... is back`, `member <n> is now <name>` | the others, from the relay's roster |
| `stats: sent <n>, accepted <n>, thrown away <n> (tag, sender, not co-op, replay), dropped by the test <n>, outbox full <n>, reliable retries <n>, events given up <n>, round trip <n> ms, bytes sent <n>, bytes accepted <n>, direct bytes sent <n>, direct bytes taken <n>[; paths: member <n> <state> (sent, taken, duplicates, thrown away), ...]` | every minute in a room when counters change (keep-alives count); `sent` counts datagrams to the relay, a message sent over a direct pair is in `paths`; the byte counts are of the whole UDP datagrams (header, sealing and all) the relay's route and the direct paths carried since the game started (the datagrams' sizes, not the game's messages; the direct paths' own ICE traffic is not in them) |
| `coop_direct=probe`, `coop_direct=on`: the lines of [Direct connections](#direct-connections) | when the setting is on |
| `relay lost; rejoining`, `room XXX… is gone from the relay`, `creating room XXX… again`, `room XXX… is open already; joining it`, `room XXX… did not come back in <n> s` | the relay went silent or restarted ([A relay that restarts](#a-relay-that-restarts)) |
| `left room (<why>)` | leaving: `leave requested`, `the game is closing`, `co-op turned off`, `the server changed`, `the room's maker removed this player`, ... |
| `hosting: a public address was granted; the Co-op tab shows it (HOS_COOP_TRACE=1 logs it)` | a short automatic mapping was granted; the tab's status (and `coop_status`) has `hosting: players on the internet can try <address>:<port>`, a candidate, not a reachability test; with `HOS_COOP_TRACE=1` the log has that line |
| `hosting: the router's answer is private/shared/non-public; internet forwarding will not work (the Co-op tab shows it)` | the gateway's answer cannot be used as a public internet address; the tab's status has `hosting: <address>:<port> is private/shared/non-public; ...` |
| `hosting: <PCP\|NAT-PMP\|UPnP> UDP mapping, lease <n> seconds; renewed while hosting`, `hosting: UPnP UDP mapping with no lease; it stays until it is removed` | a grant or renewal; the second: the router keeps only permanent mappings (error 725) |
| `hosting: PCP and NAT-PMP are not available; trying UPnP on the same gateway`, `hosting: asking the local gateway for a UPnP mapping`, `hosting: UPnP: the gateway answered the search` | the gateway speaks neither: UPnP is tried at the same gateway |
| `hosting: UPnP: the router refused the mapping (error <n>)`, `... (HTTP <n>)`, `hosting: UPnP: the router already forwards that port; asking for another`, `hosting: UPnP: the gateway's answer names another host; ignored`, `hosting: UPnP gateway's own address is private/shared/non-public; nothing was mapped`, `hosting: that mapping has no lease: remove it in the router's page` | what UPnP met; the lines carry numbers only, never a router's text |
| `hosting: UDP mapping removal confirmed by the gateway`, or `... requested; no confirmation, ...` | leaving, co-op off or graceful exit; an unanswered request can leave the lease until expiry |
| `no room: <why>` | an attempt refused: `no such room`, `the room is full`, `a room with this secret is already open on the relay: join it`, `update required: the relay speaks another protocol version`, `the relay cannot take another room`, `the room is closed` (a room the relay lost did not come back), ... (the Co-op tab's status says it shorter and ends with what to do next, `no such room: check its secret`; the log keeps the reason) |
| `member <n> (<name>) uses co-op version <k> (<label>), this game's is <m> (<label>): the pair is refused, nothing crosses it. <words>`, `member <n> (<name>) sends no co-op version, so it is a build from before the gate; ...`, `... uses co-op version <k> (<label>) now, as this game does: the pair is no longer refused` | the co-op version gate judged a member ([Co-op version](#co-op-version)); once for each change of the verdict |
| `removing <name> (member <n>) from the room`, `removal refused: <why>` | the room's maker removed a member; the relay would ignore a removal from a game it does not name the maker (the same words are the tab's status) |
| `a datagram that is not a co-op datagram was thrown away`, `... from an address that is not the relay ...`, `a message that does not open with the room's key ...`, `a message of member <n> that is not of its present session, or seen before, ...` | at most every 30 s each; the stats line has the counts |
| `cannot open a UDP socket`, `cannot resolve the relay's name`, `the system's random source failed; co-op stays off`, `cannot start the co-op thread`, `HOS_COOP_AUTO must be off, create or join`, `HOS_COOP_ROOM is not a room secret ...` | what went wrong |
| with `HOS_COOP_TRACE`: `the relay is <address>`, `tx <TYPE> to <member>, <n> bytes`, `rx <TYPE>, <n> bytes`, `rx message kind <k> from member <n>, <n> bytes`, and for a datagram over a direct path `tx DATA to <member>, <n> bytes (direct path)`, `tx PATH to <member>, <n> bytes (direct path)`, `rx DATA, <n> bytes (direct path)` | every datagram; a message of `<n>` bytes is a datagram of `<n>` + 54 bytes |

The relay's own log has the other side: `room <id> created`, `room <id>: <name> joined as member <n> (<k>/8)`,
`... rejoined as member <n>`, `<name> (member <n>) left (<k>/8)`, `... dropped, silent 15 s`, `room <id> closed, ...`.

### What leaves your PC

The log, `longshot_log.txt`, is your file: it holds every line above, with your nickname, the other players' names and keys, the
first characters of a room's name and, when you host, this PC's LAN addresses and port. It leaves your PC only when you send it.
The reports the game makes for you leave out **every line that starts with `coop:`** (and a `coop[<tag>]:` one), so a report holds no
nickname, no player, no key, no room name and no address from them:

| Report | Where it goes | The co-op lines in it |
|---|---|---|
| The crash window's report (Report automatically, or Send crash reports automatically in the launcher): its 150 log lines before the crash | to the team's crash server, and the team's bot posts those log lines on a public issue | none; the last of the 150 lines says `coop: on; <n> log lines left out of this report (player names, room codes and addresses)` |
| The crash window's Report manually: the last 200 log lines, on your clipboard and in `bug-reports/pending` | nowhere until you paste it into an issue | none, and the same one line at its end |
| Gameplay, Bug report: copies of this run's log and the run before's, in `bug-reports/` | nowhere until you attach them to an issue | none, and the same one line at the end of each copy; `report.txt` says how many went |

What stays in a report is that co-op was on, and how many lines went; the crash report's and Report manually's settings leave out
`coop_name`, `coop_server`, `coop_stun` and `coop_stun_public` as well. A co-op problem is read from your own `longshot_log.txt` (the
Bug report's `report.txt` says so): read it before you post it, and take out what you do not want to show; the team asks for it when a
report is not enough.

The game's start-up line that lists the switches you set (`vk: switches set (n): ...`) is a line of the log that is not a co-op line, so
a report copies it: it says `HOS_COOP_NAME`, `HOS_COOP_ROOM`, `HOS_COOP_SERVER`, `HOS_COOP_STUN`, `HOS_COOP_STUN_PUBLIC`,
`HOS_COOP_INVITE` and the other co-op switches that hold a name, a key or an address as `<private>`, never your nickname or a relay.

## Testing it

`tests/test_coop_session.py` (in `tests/run_all.py`) compiles `host/coop.c` and `host/coop_net.c` with
`tests/coop_session_test.c` (AddressSanitizer and UBSan on Linux) and runs, at once: the sockets on loopback (IPv4 and
IPv6, a datagram too large dropped), `coop_server_parse`'s cases, and co-op off (no thread, no socket); co-op switched
off, on and off again as the Co-op tab does, each off leaving no thread and no socket behind (counted in `/proc/self/task`
and `/proc/self/fd`), these two also under ThreadSanitizer. Before taking the baseline, the fixture waits for each joined
helper's specific Linux thread ID to leave `/proc/self/task`: a userspace join alone can precede that removal. The
wait is bounded and the exact thread/socket-count checks remain. It also runs two sessions in
one process through a relay of the test's own that also acts as a hostile one (changed, forged and replayed messages,
garbage, forged rosters, lies to a player who connects), with no loss and with 30 % of the datagrams thrown away; and
the same two through `scripts/coop_relay.py` on 127.0.0.1, restarted midway, with the game's own session started from
the settings and, on Linux, a child process ended by SIGTERM, which says nothing: the others see it away, then gone
when the relay drops it 15 s later. Two games on one PC: start a relay
(`python -I scripts/coop_relay.py --host 127.0.0.1 --port 0 --log-joins`), then each game with `HOS_COOP=1
HOS_COOP_SERVER=127.0.0.1:<port>`, the first with `HOS_COOP_AUTO=create HOS_COOP_ROOM=<secret>`, the second with
`HOS_COOP_AUTO=join` and the same secret, each with its own `--user` folder.

`tests/test_coop_roster_presence.py` deterministically refreshes the real native presentation context between
session view publication and its consumer callback. Unchanged roster heartbeats preserve presence, view and
body-ticket generations on normal and temporary saves; real roster changes still revoke before the consumer
acknowledges them. The fixture also covers receive freshness, struct padding and a separately pending publication.

`tests/test_coop_join_publication.py` drives real JOINED and identical ROSTER packets, encrypted queued messages
over loopback and the signed engine to a manually accepted two-member room. It covers the engine before JOINED,
JOINED before engine creation, and hooks registered after JOINED, then requires unchanged-heartbeat continuity.
Only native save-backup completion and unrelated renderer callbacks are stand-ins; identities, charter signatures,
offer generation and acceptance are production code.

The game and relay reserve their requested UDP addresses on Windows with `SO_EXCLUSIVEADDRUSE` before binding.
Without it, Windows permits another program of the same user to bind a specific IPv4 address beside a wildcard
socket, including a dual-stack socket: it can receive or inject datagrams and disrupt the room, though it cannot
decrypt sealed player messages without the room secret. Addresses and relay-control metadata are not encrypted.
The Linux paths set neither `SO_REUSEADDR` nor `SO_REUSEPORT`, so overlapping binds are refused there already.
The socket tests cover wildcard/specific IPv4 coexistence in both orders, and a competing socket requesting reuse,
on each OS; the compiled Windows-call fixture also checks option order and failure cleanup. The session modes still
run concurrently. See [Microsoft's socket-binding rules](https://learn.microsoft.com/en-us/windows/win32/winsock/using-so-reuseaddr-and-so-exclusiveaddruse).
The Windows fixture drivers declare `_CRT_SECURE_NO_WARNINGS` before any header, including forced headers and each
separately compiled runtime source; their existing warning-as-error settings and assertions remain enabled.

On Windows, the second game folder can hard-link the game's read-only data files instead of copying them; give each game its own user folder.
A headless Windows game has no window to receive a polite close request; a scripted forced stop sends no goodbye, so an external relay drops it as `silent 15 s`.

`tests/test_coop_env_file.py` checks that `longshot_env.txt` sets no variable whose name begins `HOS_COOP` (every such
name the host's sources hold, and one made up), and that the environment and `HOS_ENV_FILE`'s file still do.
`tests/test_coop_options_text.py` checks that a `coop_server=` line of 159 bytes (the longest relay text the game
keeps) is read whole from `longshot_options.ini`, and that text inside such a line is not taken for a setting.

`tests/test_coop_fuzz.py` fuzzes everything a datagram can reach, under AddressSanitizer and UBSan: eight harnesses in
`tests/fuzz/` (the codec of `host/coop_proto.c`; the session's receive checks with a fixed room key, two real sessions, a fake
relay and direct pairs; the reliable events against a model of what they promise; `host/coop_state.c`'s DIGEST and SECTION
decoding and signature checks; the path layer's PATH messages and what the ICE library reports; the in-game relay with its
STUN answers; the checkpoint transfer's offer, control and chunk decoders; chat). Each harness drives the real source with
a fake clock, sockets and ICE library (`tests/fuzz/fuzz_net.c`, `fuzz_ice.h`) so that a run depends on its input alone; EdDSA
cannot be passed by mutating bytes, so `coop_state.c` and `coop_save.c` are compiled with their signature check redirected
to `fz_sign_check`, which a harness sets to the real check, to accept everything, or to accept by a byte of the signature.
The test builds them with clang's libFuzzer, replays `tests/fuzz/corpus/<name>/` (the seeds `tests/fuzz/make_seeds.py` makes
from `tests/coop_vectors.txt` and by hand, and every input that once crashed a harness: a regression test that does not depend
on mutation luck) and mutates each for a few seconds; it is skipped where there is no clang with libFuzzer or on Windows.
`--driver` runs the same harnesses under `tests/fuzz/fuzz_driver.c`, a deterministic mutation loop guided by coverage
counters, for a compiler without libFuzzer. A long run: `python -I -B tests/test_coop_fuzz.py --campaign 1200 --jobs 6 --out
DIR` (the grown corpus, crashes and logs stay in `DIR/<name>/`); `--replay NAME FILE` runs one input, and `FZ_LOG=1` makes a
harness say what it did.

Wire byte counts in diagnostics are bounded by `COOP_MAX_DGRAM` and printed as `unsigned`, so the same source and
fixtures pass Microsoft's printf-format checking without changing the format attribute or requiring GNU stdio.

`tests/test_coop_soak.py` soaks the session layer for a short while through both relays (`tests/soak_coop.py` drives
`tests/coop_soak_test.c`: real sessions in one process, the script or the hosted relay's code as another): 40 joins and
leaves with acceptance, messages and reliable events, the relay killed and started again (a room made on the Co-op tab and one from
`HOS_COOP_AUTO` come back by themselves within a few seconds, whether the joiner asks for the room before the maker has made it again or
after, and nothing accepted before carries over), a room that is really gone (the other player's asking is a few datagrams, not a storm, and
a tab session gives up and says so), a removal where the relay has no maker (refused where it is asked, with the reason), the relay's
limit on rooms, and (libjuice over loopback) a direct pair at each join. Threads, files, sockets and
heap of the sessions, and the relay's tables, must end where they began. The long runs (500 cycles, 50 restarts, members that
vanish without a goodbye, a full room of eight restarting, names, ThreadSanitizer) are `tests/soak_coop.py` by hand; its
docstring has the options.

`tests/coop_sync_test.c` (`check_consent_keep`, on a normal save and on a copy), `tests/oot_coop_test.c`
(`check_consent_keep_publication`: three real engines through the host's publication and gameplay context),
`tests/test_coop_roster_presence.py` (the ten real roster changes, judged per member, in the frames between publication and
callback), `tests/test_coop_gameplay.py` (presentation and member generations), `tests/oot_coop_players_test.c`
(`consent_keep`: a friend's body is not hidden or remade over a newcomer, its acceptance and its leave), `tests/coop_chat_test.c`
(`keep_cases`) and `tests/coop_copy_presence_test.c` pin "players you accepted stay while the room's members change"
([What joining a room means for your save](#what-joining-a-room-means-for-your-save)); `tests/test_coop_consent_keep.py
--mutation NAME` breaks each keep and each withdraw rule on purpose and requires one of them to fail.

Besides what they compile and run, the protocol, session, progress and menu tests check in the source where the pieces
are wired in (the build, the game's start and its ways out, the present, the save mount, the menu's interface and the
host's table). The menu tests use scripted input and a simulated session; they do not cover a real window's events,
keyboards or controllers.

### Bad connections: `scripts/coop_netsim.py`

Two games on one PC talk over a perfect network. `scripts/coop_netsim.py` is a UDP proxy for one game: `python -I scripts/coop_netsim.py
--listen 24681 --relay 127.0.0.1:24680 --lag 300 --jitter 80 --loss 5` (150 ms each way, give or take 80 ms, and 5 % lost each way) passes the game's datagrams to the relay (and its answers back) late,
lost, doubled, out of order, through a slow link or frozen for a moment; the game's relay address (`HOS_COOP_SERVER`, the Relay field, or
the relay in an [invite code](#invite-codes)) is the proxy's. `--lag` is the added round trip (half each way), `--jitter`, `--loss`,
`--dup`, `--reorder`, `--rate` and `--spike MS/S` apply to each direction, `--up` and `--down` set one direction alone, `--seed` repeats the
drops, `--stats FILE` writes the counts as JSON (at every report, at the end and on SIGTERM). The relay knows a game by its source
address, so the proxy belongs on the game's side, one for each game: it keeps one socket towards the relay for each game address, and the
relay sees the same member for as long as the game sends. Datagrams are passed on as they are. `tests/test_coop_netsim.py` checks the
scheduler, the proxy in front of an echo server and the real relay behind two proxies.

## Reliable events

`coop_send_event(member, kind, bytes, n)` and `coop_on_event(kind, callback, user)` are the one session helper for
one-off events and large initial state. Ordinary `coop_send` messages are still replaceable datagrams. The helper
wraps a layer's kind in EVENT (16), sends only to accepted current members, and dispatches only to that kind's event
handler. It never dispatches an event through `coop_on_message`, nor lets an ordinary message invoke an event handler.

- Each sender allocates a 64-bit event id for its session. It snapshots the recipients when queued (0 or
  `COOP_DST_ALL` means all accepted peers then). For each recipient it sends only the oldest event it still keeps.
  Thus the id in every fragment is also that recipient's delivery floor: a higher id retires any lower unfinished
  event, which the sender abandoned. The receiver retains this floor even when it discards partial bytes, so delayed
  pieces cannot revive an abandoned event. Events that are not abandoned remain FIFO per sender/recipient across
  kinds. No order across senders or with state messages. Cancellation cannot retract a callback already delivered.
- A recipient sends a small sealed EVENT_ACK (17) with the event id, received-part mask and assembly epoch, at most
  once per 50 ms per sender while something changed or a duplicate arrived. Discarding a partial assembly advances
  that epoch. A newer epoch replaces the sender's old mask and makes it resend missing pieces; an older epoch is
  ignored. Masks from two assemblies never combine. Consent revocations are recorded even if acceptance is granted
  again before the next socket step. Completed receipts survive revocation, preventing a second callback.
  ACKs are their own messages rather than changing every layer's wire format. A lost ACK is answered again when
  the sender retries. The final ACK means the whole event reached its callback, not that a hit or authority claim
  was valid or applied. ACK body version2 is 27 bytes; version1 is refused, so all peers need the updated helper.
- Missing parts are retried after 250 ms; every retry is sealed anew, with a new envelope counter and the same event
  id. Event data is paced to one unicast fragment per 32 ms for the session, with recipients taking turns; ACKs have
  their separate bound. An event stuck at one recipient does not hold up delivery to the others or ordinary messages.
  The stats line counts repeated fragment-send attempts as **reliable retries**. **Events given up** counts
  unacknowledged recipient deliveries retired by leave/session/consent change, an explicit cancellation or a save
  deadline, once each (a chat line kept for a returning member, below, is counted only if it is never delivered). Successful final
  ACKs do not count. These session-lifetime totals are not packet loss:
  deliberate cancellations count too, and a still-pending ordinary event is not called lost.
- Eight outgoing events fit; `COOP_EVENT_FULL` (-1) means none was queued. `COOP_EVENT_QUEUED` (1), `UNAVAILABLE` (0,
  no accepted recipient) and `INVALID` (-2, bad kind/size/destination or exhausted ids) are distinct. Never treat a
  full queue as success. An event holds at most 16 KiB, split into 1,024-byte parts: large enough for an initial body
  description without an unbounded allocation. There is one reassembly buffer per sender, no allocation per part,
  and no partial callback. Cancelling or resetting an assembly creates no extra buffer or queue. Its floor and epoch
  are fixed-size counters; they do not grow with churn and epochs never wrap. Conflicting metadata, lengths or
  versions are refused.
- While the same accepted sessions remain, retries have no time limit: eventual delivery requires packets and ACKs
  eventually passing and a handler registered at the receiver. Dispatch is at least once under that condition,
  without duplicates in that receiving session. The receiver remembers the highest delivered event id, not a
  time-limited replay window. Leaving, a new local session (including reconnect), or a recipient's departure,
  changed session or revoked acceptance cancels outstanding delivery, except for one kind of event (the next item). There is no durable
  delivery across restarts. Parts also name the recipient's session, so a new occupant of its member id cannot inherit an old event.
- **A chat line across a rejoin.** A player the relay dropped (15 s without a datagram: its game paused, its network down) joins again as a
  new session of the same member id. A chat line queued for the old session and not acknowledged was retried until the session changed and then
  given up, and its typist was told nothing. A `COOP_K_CHAT` event (no other kind: progress, hits and the rest are given up as above) whose
  recipient's session ends this way is kept instead, and when the roster lists that member id again under the same name and a session the
  consent owner has bound (accepted or present, as for any chat line) it is queued for it again as a new event, once. A line is kept for 60 s
  from the time it was first queued (the relay keeps a dropped member's id for the same time, so within it the member id is the same player's)
  and at most four lines are kept in all, the oldest given up first. A revoked acceptance (the same session, no consent), this player's
  own new session or leaving, and a time that is over cancel a kept line as before; another name under the member id gets nothing. A kept
  line is not counted as given up while it waits. The receiving game shows it as a new line when it arrives, for the usual 8 s.

Callbacks run on the co-op thread and borrow the bytes only until they return. They must validate and copy bounded
work for the game's own update, never write game state there. Check area/encounter generations, authority, the signed
present-and-on rule, plausibility and age; a delayed hit must not become valid just because transport delivered it.
Send an application result when the other side needs to know whether the effect was accepted. The room key is shared:
a malicious holder can forge an event or ACK in another member's name. This helper is not an individual signature,
a gameplay authority or protection against a trusted member lying.

`tests/test_coop_events.py` runs the real session sender, codecs and receiver over sealed loopback datagrams with a
deterministic relay clock: loss, reordering, duplicated envelopes, full queues, departure, consent and fragmentation.
Reset cases cancel partial sends and deliver later ids in order, revoke between halves without combining ACK masks,
replay an older assembly's ACK and revoke/reaccept between socket steps. The original loss and concurrent caller
cases remain; the concurrent caller also runs under ThreadSanitizer on Linux when the compiler provides it. The `chat-*` cases cover a chat
line across a rejoin: kept and delivered once to the new session (the member gone from the roster for a moment, and listed directly with
another session), not before the consent owner binds it, only chat (the other kinds are given up), not after a revoked acceptance, a minute at
most, the last four in order, not for another name under the member id, and cancelled with this player's own session.

### Accepted members

Layers call `coop_member_accepted(id)`. A roster entry alone is not consent. The answer is false before this player
accepted that member's signed identity and name, when that identity is disputed, ignored or removed, after a new save
needs acceptance, and outside a joined session. A roster's changed session immediately loses the old binding. An
accepted key can prove its new session with its signed identity; merely claiming the old name or member number cannot.

The knowledge lives in `coop_sync_member_accepted(engine, id, session)` in the game-free progress engine.
`oot_coop.c` publishes those answers with the current roster sessions through `coop_accept_members`. Incoming progress,
removal, roster, acceptance and save changes refresh them; the session invokes no game code to answer a query or
receive an event. A layer must still check its signed feature rule and its own authority/context. This call is not
the save-backup gate; progress continues to use `coop_sync_open` before handing anything to the game.

Presentation adapters use `hos_oot_coop_presentation(&rules, &members)`: a live, fail-closed snapshot of the
current see-and-talk permission, its signed rules and member mask. They must still require their own explicitly
present feature rule. On normal saves this uses the existing accepted offer and completed backup; on a temporary
copy it uses only the separate presence acceptance below. Native body effects also retain the existing
`hos_oot_coop_gameplay_ticket` / dispatch boundary, including signed body permission and native play context.
`coop_member_present(id)` is the session-bound identity check, not a substitute for that feature/context check.
Only HIT8, COMBAT_CONTROL9, ATTACK10 and CHAT15 reliable events can use the presence-only mask. Unknown/world/clock
events still require ordinary acceptance, and save events still require their independent download consent.
Revocation cancels pending presentation events, including a partial event revoked and reaccepted between socket steps.

### Presentation consent, member by member

What this player may show and talk about now is `coop_sync_presence(engine, &presence, now)` (`host/coop_state.c`), the same call
on a normal save and on a temporary copy. `presence.terms` is a number over the room's terms alone: the rules and permissions,
the key that signs them, the save (and on a copy the withdrawal counter and this player's own session). It is 0 (nothing is
shown) when those are not accepted as they stand, when the room is refused, outside a room, and on a normal save before the
copy of the save was made or when the room is not Co-op. It does not change when a member joins, says who it is, is accepted,
leaves or is admitted to the pools (the charter's epoch moves then; the terms do not depend on it). `presence.members` is
the mask of members this player accepted one by one (identified, not disputed, ignored or removed, under the name their key
was accepted as; on a copy the session the presence acceptance recorded) and `presence.session[id]` the session each was
accepted in. A newcomer, an unidentified member and a member nobody accepted are in no mask, and the room's other members
are not held back by them: `coop_sync_offer` still makes the whole offer (`accepted` is the terms and every member,
`pending` counts the identified members that are not accepted, `member[].accepted` is each member's own state, which the
Co-op tab shows beside each name) and carries the terms' number too (`CoopOffer.terms`, the number `presence.terms` is, 0
when the terms are not accepted): the one thing the game side reads when something stands on the terms and on one friend,
not on the whole offer.

`presentation_locked` (`host/oot_coop.c`) is the one gate: nothing is shown when co-op is off, the live view is not joined or
carries another room session than the one the engine was told, or the engine's terms are 0. It no longer compares the
session's view version with the engine's copy: the members are the engine's mask intersected with the **live** roster by
`(id, session)`. It returns the presentation (1) and whether the whole offer is accepted too (2): the durable capability
(the progress writer, with the offer's number and the charter's epoch the context then carries) and the duel's readiness
need the 2; bodies, labels, chat and notices, hit observations and **Go to friend** (the temporary capability on a normal save) need only the
1; a copy's sword-practice kit (the temporary capability there) still needs the 2. The session thread may only
narrow the context it published (`gameplay_revoke_locked`): everything when the terms or this player's own room changed,
the durable capability and the offer's numbers when the whole offer is no longer accepted as it was, a copy's kit with it, and a
member's binding when that member is no longer accepted.

On a temporary copy the same holds with its own acceptance: **Accept to see and talk** records the terms and the session of
each member it saw. A member that joins, leaves, comes back in another session, is disputed, ignored or removed loses its own
record only (and does not get it back without a new acceptance); a changed charter, this player's own session, another room or
a disagreement among the recorded members withdraws everyone, for good (the withdrawal counter is in the terms' number).

## Adding a layer

Keep gameplay in its own file; the session knows bytes, members and consent, not actors. Allocate a kind in the shared
co-op registry before using it. This is the allocation table; a reservation is not an implemented feature in this base.

| Kind | Name | Owner / status |
|---|---|---|
| 1 | HELLO | Draft definition; current progress identities ride in DIGEST |
| 2 | POS | Small position/area codec; `coop-players` sends it |
| 3 | DIGEST | Progress identities, signed room rules and section sums |
| 4 | SECTION | Signed progress values |
| 5 | SYNC_NEED | Draft definition; not emitted by current progress |
| 6 | NOTICE | Draft definition; not emitted by current progress |
| 7 | BYE | Session goodbye |
| 8 | HIT | Reserved by `coop-hits` (committed-hit observations there) |
| 9 | COMBAT_CONTROL | Reserved by `coop-hits` |
| 10 | ATTACK | Reserved by `coop-hits` |
| 11 | WORLD | The shared world's replaceable datagrams: the owner's **batch** (type 8, every 250 ms to the members in the area: each enemy the sender owns with its epoch and flags; `host/coop_world.h`); `host/coop_owner.h`'s PRESENT and OWNERS ride here. See [The shared world](#the-shared-world-owners-and-ledgers) |
| 12 | WORLD_EVENT | The shared world's reliable events, carried by EVENT16/ACK17: spawn, remove, break, kill; `host/coop_owner.h`'s CLAIM, RELEASE, ASK, STATE and ACK; `host/coop_ledger.h`'s DAMAGE, DELTA, SET_ASK and SET |
| 13 | CLOCK | Shared day and night (rule 57): `host/coop_clock.[ch]` (the message and the engine), `host/oot_coop_clock.c`; formerly reserved as AREA by `coop-area` |
| 14 | WARP | Reserved by `coop-warp`; that branch currently uses POS |
| 15 | CHAT | Accepted-member text, carried only by EVENT16/ACK17 |
| 16 | EVENT | Session helper, not an application payload |
| 17 | EVENT_ACK | Session helper, not an application payload |
| 18 | SAVE_OFFER | In use: checkpoint transfer offer (see Signed checkpoint transfers) |
| 19 | SAVE_CONTROL | In use: checkpoint transfer control |
| 20 | SAVE_CHUNK | In use: checkpoint transfer chunk |
| 21 | PATH | In use: the candidate exchange of the direct connections |
| 22 | SHOT | Reserved for shots in flight (seeds, arrows, nuts, bombs, hook): one batched datagram per sender |
| 23 | DOWNED | The down-but-not-out player: a status (6 bytes, reliable at a change, otherwise 2 a second while down), a revive hold (3 bytes, to the downed player) and a threat (2 bytes); the bytes are in `host/coop_downed.h` and [Down but not out](#down-but-not-out-engine-only). Version 9 (r26) |
| 24 | VOICE | Reserved for proximity voice (two 20 ms frames a datagram) |
| 25 | BOSS | Reserved for boss rooms and scenes |
| 26 | DUNGEON_EVENT | Reserved for live dungeon events; held played events ride kind 12 |
| 27 | LOOK | Reserved for colours and looks |
| 28 | SOUND | Reserved for shared sounds |
| 29 | RIDE | Reserved for riding (Epona) |
| 0xF0 | TEST | Fixtures only; 0xF0–0xFF are not production allocations |

Use `coop_send(kind, bytes, n)` for a replaceable state broadcast, `coop_send_to(member, kind, bytes, n)` for one peer,
and `coop_on_message(kind, fn, user)` to receive it. Both sends return 1 when copied to the bounded outbox, not when
delivered. `coop_on_tick(fn, user)` supplies the monotonic millisecond clock for pacing; callbacks share the co-op
thread, so keep them short and never call `coop_command`, `coop_configure` or `coop_shutdown` from them. Register
callbacks before messages can arrive. `coop_on_view` reports roster changes; a sender/session pair, not a member
number alone, identifies pending work. Use `coop_send_event` / `coop_on_event` for one-offs or initial state above
1,146 bytes, with the bounds and cancellation rules [above](#reliable-events). Check `coop_member_accepted` before
counting state or events. The session helper already checks it for events, but game-thread work must check again
when it runs.

Design to 1,146 payload bytes per message (1,200 bytes including the sealed datagram), about 30 state datagrams/s per
player, and one batch for **all** enemies that game leads at 10–15 Hz. Keep POS small; a richer body description uses
another registered kind, not a larger POS. Pace progress, events and state within the same relay ceilings, not as
separate bandwidth allowances. State should heal itself: for damage, keep a running total per player and enemy, merge
each player's total by taking the highest value seen, then add the players' totals together (one shared total merged
by "highest wins" loses a hit when two players strike at once: totals of 2 and 2 would stay 2, not 4; and a
subtraction sent once can be lost). Don't turn every animation frame into a reliable event.

Before received bytes count: check accepted current member/session, exact version and length, finite numbers and
bounded text/counts; signed rule **present and on** (absent is off); matching area/encounter and object generation;
the sender's authority and plausible values/timing; and a state counter that rejects stale/repeated updates. The
session has checked roster, destination, session and the sealed envelope, not those gameplay facts. Only the game
thread applies bounded queued work, rechecking consent and context. Durable save changes keep their signatures and
backup/acceptance gate; the room key alone is not an individual identity proof.

Ten-line sketch: `MY_STATE` / `MY_EVENT` are the layer's registered kinds; its `*_valid` functions do the checks above,
its queues copy the bytes for the game thread, and `state_due` enforces its rate. The action's caller handles every
event return code rather than silently losing a full-queue event.

```c
static void state(int from, const uint8_t *b, size_t n, void *u) {
    (void)u; if (coop_member_accepted(from) && state_valid(from, b, n)) queue_state(from, b, n);
}
static void event(int from, uint64_t session, uint64_t id, const uint8_t *b, size_t n, void *u) {
    (void)u; if (coop_member_accepted(from) && event_valid(from, session, b, n)) queue_event(from, session, id, b, n);
}
static void tick(uint64_t now, void *u) { (void)u; if (state_due(now)) coop_send(MY_STATE, state_bytes, state_size); }
void layer_start(void) { coop_on_message(MY_STATE, state, NULL); coop_on_event(MY_EVENT, event, NULL);
    coop_on_tick(tick, NULL); }
int layer_action(int peer) { return coop_send_event(peer, MY_EVENT, event_bytes, event_size); }
```

## The room's secret and the wire

For a reviewer: what is derived from what, what each datagram carries and what a receiver checks. The code is
`host/coop_proto.c` (C) and `scripts/coop_relay.py` (the relay's side, Python); `tests/coop_vectors.txt` holds byte
vectors of every message that both are checked against (`tests/test_coop_proto.py`, `tests/test_coop_relay.py`).

**Library.** Monocypher 4.0.3 (`third_party/monocypher/`, two files, unmodified, BSD-2-Clause, dual-licensed with CC0)
for BLAKE2b, XChaCha20-Poly1305 and EdDSA. It is small, has no dependencies, builds the same on Windows and Linux, and
its primitives are standard (RFC 7693, the XChaCha20-Poly1305 construction of the IETF draft, EdDSA over Curve25519).
It is used only in `coop_proto.c`, behind `coop_room_keys`, `coop_seal`, `coop_open`, the datagram tags and, for what
one player signs, `coop_sign_keypair`, `coop_sign`, `coop_sign_check` and `coop_blake2b`, so another library can replace
it there. The relay needs no library: it uses Python's own BLAKE2b.
The 4.0.3 refresh addresses the compiler-dependent public-key timing leak noted on
[Monocypher's download page](https://monocypher.org/download/); its public declarations and this protocol's wire
constants are unchanged. The release source, checksums and later layered co-op consumers are recorded in
`third_party/monocypher/PROVENANCE.md`.

**The secret.** 18 symbols, each drawn uniformly from 27 (bytes from the operating system's random source, a byte
below 243 taken modulo 27): log2(27^18) = 85.6 bits. It is made by the game that creates the room and never sent to
the relay or written to a log.

**Derivation.** With `S` the 18 canonical ASCII characters as the key of BLAKE2b:

- locator `L` = BLAKE2b-128(key `S`, "longshot-coop/2 room"): the relay's name for the room, and the key of the tags
  of datagrams between a game and the relay. The relay and anyone who sees a CONNECT learn `L`; getting `S` from it is
  a search over 2^85.6 secrets.
- message key `K` = BLAKE2b-256(key `S`, "longshot-coop/2 messages"): seals every message between the players. Only
  holders of `S` have it.

**The game and relay datagrams.** A 24-byte header (magic, version 2, type, the relay's room id, src, dst, length,
sequence) and an 8-byte tag, BLAKE2b-64(key `L`, header[0:16] ‖ payload). CONNECT carries `L`, a client id (random for
each start of the game), a session (random for each join), a nonce (random for each attempt), the name, the relay's
cookie and the rejoin token. CHALLENGE, JOINED and ERROR echo the nonce and carry `L`'s tag; a game takes only answers
with its own nonce and its own `L`, so a datagram someone else sends from the relay's address neither ends an attempt
nor puts the player into another room (an untagged "protocol version" error is taken only as the first answer of an
attempt). JOINED carries a rejoin token, random per member: the relay gives a member's id (and the maker's mark) back
only to a CONNECT with it. The ROSTER lists each member's id, flags (away, maker), session and name. KICK (maker to
relay) names a member and its session. These datagrams are authenticated against outsiders who do not know `L` only;
the relay and an observer of a CONNECT can make them, which lets them disturb a session (drop, reorder, invent members
that cannot speak), not change a save.

**The player message envelope** (the payload of DATA, version byte 1):

```
u8 envelope version (1) | u64 sender's session | u32 counter | XChaCha20-Poly1305 ciphertext of (u8 kind, message) | u8[16] tag
nonce (24 bytes) = session (8, LE) | counter (4, LE) | sender's member id (1) | 11 zero bytes
associated data = destination member id, envelope version
```

A session is drawn for every join and the counter starts at 1. Before the counter wraps, the sender leaves the room
with an error and requires a new join; it never reuses a counter in that session. Random sessions can collide with
probability about n²/2^65. The kind byte and the message are inside the ciphertext: a new kind of message needs only
a number, and a later envelope version can change the outer fields without touching the messages. A game takes in a message of at
most `COOP_MAX_MESSAGE` = 1146 bytes after its kind (a datagram of 1200 bytes) and sends at most `COOP_SEND_MESSAGE` = 1046
(a datagram of 1100 bytes, 1128 as an IPv4 packet): a datagram of 1200 bytes is lost on the paths that carry no more than
1200 bytes (a tunnel under a DS-Lite or PPPoE line, a VPN inside a VPN), where small messages arrive and the full flag
sections of a late-game join never do. The reliable events' parts are the same size (1024 bytes and a 21-byte head), and
a flag section or digest is cut to it.

**What a receiver checks, in order:** the sender is in the roster and is not itself, the destination is it or
everyone, the envelope's session is the one the roster lists for that sender, the counter is new within a window of
the last 64 of that session, the tag opens with `K` for that sender and destination; only then is the counter recorded
and the message delivered. A counter older than the window is refused, unless it opens and is the fourth of that
sender's messages in a row below the window, each later than the one before: then the window starts again from it and
it is delivered. `K` is the whole room's, so whoever knows the secret can seal one message in a member's name with a
counter far ahead, which leaves that member's later messages below the window; the member's next four start it again,
and the first three of them are lost.

**Replay.** A message recorded before a player joined again carries the old session, which the roster no longer
lists: refused. Within a session the window refuses only what it still remembers: a message sent again within the
last 64 it took is refused, and an older one alone is refused too. But four older ones in a row, each later than the
one before, start the window again (that is how it recovers from a counter far ahead), and from then on the window
has forgotten what it took: anyone who recorded a member's messages of its present session (the relay too, without
the secret) can have every one of them delivered again, in order. Someone who knows the secret can also seal a
recorded message again under a new counter. So the envelope does not make a message arrive once; a layer for which a
repeat matters checks a counter of its own, and signs what only one player may make.

**POS** (kind 2), where a player is: the map's name, flags (child or adult; Link stands in the map; a save is played;
the sender shows nobody), position, facing, and room for the node and frame of Link's first four animation slots (the ones
past the last that has a node are not sent: a receiver skips a slot with no node, and with three of them left out a message is
15 bytes shorter), with a counter one higher for each POS sent (`coop_proto.h`). An accepted child game with signed presentation
permission sends it about15 times a second while displaying bodies and standing in a map (about 8.6 a second, one in 116 ms, while
every other member's newest position, heard within 3 s, is in another map), otherwise every2s and when
its map or flags change, then with no position. A POS with a name that is not printable ASCII or a number that is not
finite is refused. A receiver takes a position only above the last one it took from the same member in the same
session, and, once none was taken for3s, the next whatever its counter (`coop_pos_fresh`). The child-body section
below describes the additional accepted-identity, signed-rule and apply-time ownership checks.

## What joining a room means for your save

Read this before you join a room.

- **Nothing from a room reaches your game until you accept it.** When you join, the Co-op tab names the other players
  (each by the name and the key fingerprint their game signed), the room's rules and the key that signs them, and asks
  you to accept. Until then your game takes nothing from the room. You accept players by their keys, not their names:
  a new player, a player whose game restarted, a second player with a name you know, other rules, rules signed by
  another key, and another save loaded in the room are each a new offer (the same save loaded again, Game Over's **Try Again**, is not: [a reload of the
  same save](#a-reload-of-the-same-save-game-overs-try-again)). A player in the room whose game never says who
  it is keeps the room, as a whole, from being accepted (nothing durable moves while it is there, and Accept cannot take it);
  it gets nothing itself, and the players you already accepted are not affected (next point). Accepting every room without asking (`HOS_COOP_ACCEPT=always`, for
  tests) works only from the environment, never from `longshot_env.txt`.
- **Your game takes values only from players you accepted.** Every message that can change your save is signed by the
  player who sent it, so someone who knows the room's secret and runs the relay can still make no message in another
  player's name that changes your save. For story flags and items acceptance is passed along (a player you accepted
  hands on what they took from the players they accepted); pools count only what you and the players you accepted
  brought, picked up and spent.
- **Your save is copied first.** The moment you accept a room, the game copies your whole save folder (every slot) to
  `coop-backup/` in the user folder (beside `save/`), and applies nothing from the room until the copy is made. The
  copy waits while the game is writing its save (a file open for writing, or a change in the last half second), and a
  save the game starts meanwhile waits for the copy, so a copy never holds half a save. The first copy for a room in
  each start of the game is `first-<date-time>` and is kept until you delete it; later copies (another save loaded in
  the room, say) are `<date-time>`, of which the newest eight are kept. Times are UTC. A game closed in the middle of a
  copy (a crash, a kill) leaves it as a folder that starts with a dot, `.partial-<name>`: that is not a backup, and the
  next copy removes it. Loading the same save again (Game Over's Try Again) makes no new copy: the one made when you
  accepted still holds the file as it was before the room touched it.
- **What the room can change in your save** is what its rules share. Values are applied through the game's own set
  routines, as if you had done it, and only raised: a flag can only be set to "done", an item count only raised and
  only up to 999, small keys only up to 15, a pooled counter only within its capacity; every value is checked against
  your game's own table of flags first. Anything else is dropped and counted in the log, and a player who sends a few
  dozen of those is ignored while they stay in the room. Before anything is shared, the game checks that its flags read
  as this build expects (against the game's own getter); a game whose flags read otherwise shares nothing and says so.
- **What a player you let in can still do.** With progress shared, what they do in their world happens in yours, and a
  player who wants to can send such flags without playing for them; with small keys in a pool they can spend the keys
  you share (at most what entered the pool). Flags stay set when a player is removed. Inside the game none of this can
  be undone: go back to the copy of your save. Invite only people you trust with your save.
- **On a temporary copy, acceptance means see and talk only.** The row says **Accept to see and talk**, names the
  members and their signed fingerprints, and takes two presses around the same signed-terms preview. Nothing
  durable is shared by that acceptance; see [temporary local saves](#temporary-local-saves).
- **Players you accepted stay while the room's members change.** An acceptance is for the room's terms (the rules and
  permissions, the key that signs them, the save you play) and, one by one, for each player's key. When a player joins,
  says who it is, is accepted, leaves or comes back, or the maker admits someone to the pools, the players you already
  accepted keep their bodies, labels and chat, and nothing is hidden for a moment either; only the newcomer waits until you
  accept it (the Co-op tab, or `HOS_COOP_ACCEPT=always`). It gets none of your positions and no chat message, and its
  messages count for nothing, meanwhile; each player accepts for itself, so it sees nobody of yours until it accepts too. A
  game that started again is another player (another key) and waits. A change of the rules, of a permission (names,
  presence, chat, Go to friend, ...), of the key that signs them or of the save you play still takes everyone from
  everybody until you accept again. What still waits for the room as a whole, everybody present identified and accepted:
  progress and pools (and the copy of your save they wait for), the sword-practice kit and downloads; the tab's **Accept** takes the
  whole offer. Go to friend between friends you accepted and the maker's own Room rules page do not wait (see their sections): while
  a newcomer waits you can travel to a friend you accepted, and the maker can still change a rule (which withdraws everyone's
  acceptance, as ever).

### Going back to your save from before a session

1. Close the game.
2. In the user folder (`user` beside the game on Windows, `~/.local/share/longshot` on Linux, or the one `--user`
   names), open `coop-backup` and pick the copy: the oldest `first-<date-time>` is the save as it was before you first
   accepted that room (every start of the game makes a `first-` copy of its own, holding the save as it was then, so a
   later one is no longer from before the room if the game took values and saved in between), `<date-time>` a later
   acceptance. Never a folder that starts with a dot: the game did not finish that copy.
3. Move the folder `save/<numbers>` aside (keep it until you are sure), and copy the contents of the backup folder into
   a new `save/<numbers>` of the same name. `python -I scripts/longshot_saves.py import --from <backup folder>` does this
   step, refuses a copy that is not whole and keeps a backup of its own first (add `--longshot <your user folder>` when
   the game's saves are not where the script looks by default).
4. Start the game: every slot is as it was when you accepted the room. Progress made after that is in the folder you
   moved aside.

## Progress sync

When one player gains progress, the others' games gain it too while they play; a player who joins later catches up with
everything the players in the room at that moment have, and they with what the joiner brings. Each player's own save
keeps what it got: the game saves it as its own progress.

**The relay keeps no progress.** A room is only its players: a player who joins while the others are away gets their
progress when one of them is in the room again (from that player's save, so only what their game had saved), not
before. That player must bring the room's rules: the maker in the run of the game that made the room, or a player who
accepted those rules. A maker whose game started again holds the room's key but brings no rules until such a player is
there, so with only those two nothing is offered and nothing is shared. A room nobody is in closes (10 minutes after
the last player left, a minute if only its maker was ever in it). Play together, or at least overlap: what a player
did alone reaches the others the next time both are in the room.

The game keeps its progress as flags (a database keyed by 32-bit hashes of flag names). At the end of each frame
(`host/oot_coop.c`, called last in the present, on the game's own thread) the runtime reads a quarter of the shared
flags, and sets the ones the room has and this game lacks through the game's own set routines, which queue the change
for the game to take as if the player had done it. Nothing is read or set on the title screen, while a save loads or a
scene changes, while the game's play clock stands (the pause menu), or before Link stands in the world: what arrives
meanwhile is set afterwards. A chest another player opened shows open at once (seen for one chest; doors not tried);
an item shows in the menu the next time it opens, except a dungeon's map, compass and boss key (next paragraph). With co-op off
the per-frame call reads one value and returns.

**A dungeon's map, compass or boss key from the room is shown by the game's own refresh of the HUD.** The game's minimap and
Map page draw from the HUD screen's own copy of those three flags, which it reads only when the screen starts and in the
screen's refresh (the game runs it after its own get scene, on the Map page and at a room load), so a flag set during play
reached none of them and the minimap stayed blank until one of them came. When the progress writer sets one of the three
(the members `IsGetMap`, `IsGetCompass` and `IsGetBossKey` of each dungeon's struct) it notes the time; 300 ms after the last
such set, once, the next update of the HUD screen itself runs the game's refresh of that screen (`f_83404200`):
`host/oot_hud_refresh.c`, which the menu screens' update hook (`hos_oot_menu_tick`) calls on the game's thread that runs the
update, on Windows and on Linux alike (the rest of `host/oot_menu.c`, the mouse in the game's menus, is Windows'). The
refresh is never called on a screen pointer kept from before or from the present's thread, and only for the HUD screen
(vtable 0x84c08300); it waits while the game is not in play (a load, the title screen, a scene change, the pause menu) or
an event plays, a set that came meanwhile moves it, and another save loaded drops what was owed. The refresh reads the dungeon
Link stands in: a map given for another dungeon is seen when Link goes there, as before.

**A cutscene or a conversation in your game holds what the room has.** While an event plays in your game (the game's
event manager has a current event: a cutscene, a conversation, the text of a picked-up item, a map change's own event; the
test that hides the chat feed and refuses Go to friend with "An event is playing here") your flags are still read and sent to
the room, but none of the room's is set: they wait in the engine, and a flag your game got itself meanwhile is not set again.
They are set in the first frame after the event ends (also between two events that follow each other, in any frame with none
playing), so a door or a chest another player opened does not change under a scene that is playing. The other players are
not held for you: only this game waits. One event holds for at most five minutes (`EVENT_HOLD_MS`): a conversation left
open, a scene that does not end or an event manager that does not read (read as an event playing, like the chat feed does)
would otherwise keep your game from the room for good. After that the values are set while the event goes on, once, and
the next event is held again from its start. The pause menu or a load in the middle of an event ends the count; the held
values stay queued. The log says it when values waited (the cap's line is written for every event that reaches it):
`coop: sync: an event is playing: the room's values (N) are set when it ends (at most 300 s)`, then `coop: sync: the event
ended after S s: the room's values (N) are set now`, or, at the cap, `coop: sync: an event has played for 300 s: the room's
values (N) are set now, while it plays`. The magic meter's give and the sword kit's give already waited for the same test.

The game sets a saved flag for every event it plays, a cutscene as well as a talk, and skips a scene whose flag is set. Shared
like the others, such a flag would make every other game skip a scene one player watched, the moment it arrived. So these
**story-scene flags stay each player's own**: every player watches each story scene in their own game, and what a scene gives
(items, opened doors and chests, defeated bosses: other flags) is shared as before. So do the game's hints, tutorials and first
talks (Navi's balloons, the action guide's tutorial pages, the first talk to each person) that nothing else reads: every player
is shown each of them in their own game. A room rule can share all of these ([Story scenes](#story-scenes)).

What one room merged belongs to that room and that save: leaving the room, joining another or loading another save
forgets it. Another save loaded while in a room is a new offer, and the save is copied again first; the same save loaded
again is not (next). Games merge only with the same schema (this layer's version, the game's build and the whole table
of what is shared and up to which value). An area change within the same save (including an ordinary door or loading
zone) keeps the accepted room and its existing backup. The gate uses total play time, not the counter that restarts in
each area.

### A reload of the same save (Game Over's Try Again)

**Try Again keeps the room's acceptance.** It loads your last save again: the play
clock goes back to the saved time, the game's loading flag is set and cleared, the scene is built again, and what you did
since that save is gone from the game's own flags. It is the same save, so the offer stands as it was: the same number,
the same terms (what Go to friend and the chat stand on), the players you accepted still accepted and shown, and **no new
copy** of the save, because the one made when you accepted holds the file as it was before the room touched it. Nothing
is applied while the game loads (the gate is closed until it plays again). Then the game reports its flags as the save
has them, the engine forgets what it had merged (as at every bind) and learns it again from the other games within a few
seconds, and the room hands back what the load lost: a flag is handed out once per merged value, so the flags the load
put back are handed out again, only raised; a pooled counter (keys, rupees, ammunition) comes back to what the pool
holds, so the load makes no key and spends none for the others. A Go to friend journey under way belongs to the world
that was built before the load and ends with it (a new one can be asked for once the game plays); the acceptance does
not. The log says it: `coop: sync: the same save was loaded again (slot NN, no title
screen between): the room's acceptance and the copy of the save stand; the room's values are applied again`, then
`coop: sync: took N values from the room (...)` as at any join.

**What makes a load the same save.** The game does not say which save it loaded, so the files do. Loading a save reads
its `slot_NN/progress.sav` (host/nn_fs.c tells co-op of every read of the game's files and of every file the game opens
for writing in the save folder, `host/oot_coop.c`). The files of the save you play in a room are the one the game
loaded and every one it wrote since, until the title screen comes back: the game's latest save, the file Try Again
reads, is the one written last, which is not always the one loaded (a save to another slot from the System menu).
A load that reads one of them with no title screen between is the same save again. Anything else is another save, a new
offer and a new copy, as before: a file this game did not play in the room (the latest save is another slot), a load
whose save file was not seen, a title screen between (Continue, New Game, the pause menu's Title Screen, even for the
same slot), another room, other rules, a permission, another key. A file written right after a load read it as another
save's belongs to that save and not to the one before it. The same rule covers the System menu's Load of a file of the
save you are playing: the signals cannot tell it from Try Again, and it keeps the acceptance too. When a load is not
taken for the same save the log says why (`coop: sync: another save was loaded (...): the room's offer is new`), and
with `HOS_COOP_TRACE=1` it also says every save file the game read or wrote (`coop: sync: the game read the save file of
slot NN (a file of the save played in the room)`).

The table is part of the schema, so a change to which flags are shared (a flag added to the list of what stays each player's own, a
rule that classifies another way) moves it: two games on builds that differ in that list do not merge, whatever the room, and nothing
of one reaches the other. The co-op version does not change for it (no message of any layer did), so two such builds still show the
same label: both players of a room run the same head. The per-player flags below are such a change.

### What is shared

Which flags are which is worked out from the player's own game at run time: from each flag's reset kinds and save file
(a flag that goes to the save and is reset only by a new game or a load is progress), and the game's own groups of
flags (the item counts, the "got it once" markers, each dungeon's small keys, the capacities). About a hundred and fifty flag
hashes name what the groups cannot tell (the songs, the quest items, the counters that stay with each player, and the flags that
are one player's own: places, failed tries, refills). No list of the game's flags is in the source, only these hashes.

| Category | Rule key | Modes (default first) | What |
|---|---|---|---|
| progress | `coop_progress` | `shared`, `own` | story, world and dungeon flags: events, talks, chests, doors, switches, bosses, map and compass |
| items | `coop_items` | `shared`, `own` | equipment, key items, wallet, bag and quiver sizes, the magic meter's size |
| songs | `coop_songs` | `shared`, `own` | |
| quest | `coop_quest` | `shared`, `own` | medallions, spiritual stones, the stone of agony, the gerudo card |
| keys | `coop_keys` | `pool`, `own` | small keys, per dungeon |
| rupees | `coop_rupees` | `own`, `pool` | |
| ammo | `coop_ammo` | `own`, `pool` | bombs, bombchus, arrows, deku nuts, seeds and sticks, magic beans |

- `shared`: a flag set by anyone stays set for everyone; of a count the highest wins.
- `own`: not synced; switching to it stops the merge and keeps what was merged.
- `pool`: one count that every player adds to and spends from, each player's gains and spends counted apart and signed
  by their game, so two players spending at once both pay; nobody's spends take more than entered the pool. What a chest gives
  counts once, however many players opened it ([Known limits of progress sync](#known-limits-of-progress-sync)).
- Items, songs and quest items can be `own` only with progress `own` (in a shared world a chest one player opened is
  empty for the others); with progress `own`, keys are `own` too. A maker whose settings break this gets the nearest
  valid set, and the log says which.

Never merged into your save by progress sync: where Link is, his health, the magic in the meter (a meter the room gave arrives full, below; after
that each player's magic is his own), the time of day (unless the maker signs [shared day and night](#shared-day-and-night), which has its own writer), his age (a
child player stays a child when an adult joins),
bottle contents and the equipment worn; heart containers and pieces and gold skulltula tokens (their pickups are flags of single objects this layer does
not write, so a shared count would pay twice); items the game takes away again (the trade sequence, rented masks, the
knife that breaks, amiibo items); the flags a boss fight itself sets, which stay each game's own for all eight dungeon bosses (where one
player stands in the fight, the door that shuts behind whoever went in, the arena's floor and lighting, the played events of the fight's
start, its intro and its warp: shared, they would shut the boss door on a player who is still outside, as another co-op's players found
in the Deku Tree; what the end of a beaten boss sets is another thing, given as one set: [A beaten boss](#a-beaten-boss)); sixty more
saved flags that a game sets and clears again as its player moves,
fights and fails, because a flag the game sets and clears again is not progress: where one player stands in a dungeon room (28 flags
a room's area sensors set true and false, as "Link is left of the Song of Time block" or the Spirit Temple's room 02 position flags),
seven of the same kind (the Water Temple's Dark Link room: where Link stands, that the fight is on, which side of the door; two
rooms' sides and the Bottom of the Well's water source), the records of a failed or reset try (the Deku Tree's room K failure, three
Fire Temple switch-was-reset flags, a Ganon's Castle candle), fifteen unnamed room flags that are one player's own (the refill of
a pot or grass that comes back for the player who has no bombs, arrows or sticks, a gossip stone's fairy, a record that a player
walked in) and five that the game's own logic sets and clears (Malon's in the market and at the castle, the Kokiri guards of the forest
and the Lost Woods and the one at the forest's exit: shared, a game that cleared one itself would get the 1 back at its next load).
Shared, one player's "Link stands here" would land in the other games: in the other co-op, one player's song event took
the other Link's side of the Song of Time block. What a room sets both ways for everyone (switches, fires, air walls, lifts) stays
shared. The eight flags that a visit to a Great Fairy fountain sets (the first meeting, the five meetings, the completion message and the
record named for having no magic at the Din's Fire fountain's demo) are each game's own too: the record of a visit belongs to the player who made it, and a game that took
another player's record would hold a visit it never made. They were progress until co-op version 8 (r25), whose table does not hold them: the
schema moved with them, folded into that number because no build of version 8 had been released ([Co-op version](#co-op-version)). Each one's name is beside its hash in `unshared_flags` (`host/oot_coop.c`); flags the game resets itself at a scene change, a new day or a load are left out too.

An item another player got arrives in your inventory as if you had picked it up, but without the game's message and
pose for it (your game only sets the flags; no event runs); which sword, shield, tunic or boots you hold or wear stays
your choice in the pause menu.

What the game's own pickup also does and a set of flags does not, is done after the room gave the item, once and only upward:
the Goron's Bracelet and the gauntlets raise what Link can lift (`PlayerStatus.LiftGrade`, an Enum the sync never reads or
shares: with it at None every bomb Link takes out of the bag is deleted at once), and an ocarina names itself in
`PlayerStatus.EquipOcarina` (a String64, "" until Link gets one himself: D-pad Left takes out the ocarina that names, so a
player given one by the room had it in the menu and nothing came out). The name goes through the game's own String64 queue
(`f_8378b9b0`), so the game's drain writes the live text and the saved copy and a scene load does not put "" back; the Ocarina of
Time over the Fairy Ocarina, never lowered, a name the game does not know left alone. A game that was never given such an item is
left as it is.

The name alone does not take the ocarina out. The game puts it into Link's hands when it asks his equipment for the accessory slots
(`EquipmentUser_RefreshKind`, `f_82e16c80`, kinds 13 to 16, of which 13 and 16 read `EquipOcarina`): for every slot when a save loads and when the
equipment user is set up with its actor (`f_82e16290`), for one slot from one of its AI nodes (all read in the game's code, none seen in a run). A name
written while Link stands there asks for nothing (in a pair run the name read back and
D-pad Left still took nothing out). So once the mend has the name right (the one it pushed shows, or it was there, or a better one is), Link's
update asks the game for kinds 13 and 16, once. It is a call on the game's thread, under the same ticket as the writes above (never on a copy of the
save, never after consent was revoked, only for the save played), and it is made only when the name has read as the same ocarina's for 30 updates in
a row, with Link's equipment at hand (the equipment user the bodies' adapter reads, which has to name Link as its owner), no event playing and the
manager the one bound. A name that does not read, is none, is not an ocarina's or changes starts the count again; a build without the routine drops
the ask, with a line; another save drops it too. The log says it once, with the name, the slots and what the game answered (`coop: sync: Link's
equipment asked for the ocarina 'Item_Ocarina_Time' (slots 13 and 16, the game answered 1 and 1)`). It is not asked again at each stay of Link (a scene
change, a load): the game asks every slot itself when it sets Link's equipment up, from the saved name that the queue wrote, so only the stay in which the name was
written needs this ask; the mend runs after every write of the room, so no write is left without one. The ask only asks: the game's own refresh of
every slot first removes the slot's old piece, which this one does not, so an Ocarina of Time given over a Fairy Ocarina that is already out is the
case to look at in a game.

A magic meter the room gave arrives full. The game writes the magic Link holds back into `PlayerStatus.MP` at every frame, behind any set from
outside, so a set of the magic never shows and a set of the meter's size alone leaves the bar empty (and blocks the Magic Meter's own pickup, which
writes size and magic together only while the size is 0; Double Magic always writes, 480). So the size is not set like a flag: the sync notes the size
the room gave and, from Link's update (the thread the kit and the body also act on), under the same ticket as the writes above, so never on a copy of
the save where no progress is shared, asks the game for the pickup by name: the Magic Meter when Link has no meter and the room's is 240, Double
Magic for any bigger size (a room's 480 given to a player with none is Double Magic at once, which fills the bar from a size of 0 too). The pickup
sets the size and the magic together, as when Link picks it up himself, within a few presents. Only upward (a player's own bigger meter is left as
it is), only while no event plays and the game's queues have room, and a size the game never shows is asked at most six times. The magic itself is
never set; a player's own spending stays his own.

**Co-op version 4 (r21).** The list of flags the room shares (everything above) is part of the schema the games compare: a build with another list of flags kept by each game
(`unshared_flags`), other fight flags of the bosses or another way of giving a beaten boss does not merge progress with this one, and no message says so. The
follow-ups that changed it (sixty more flags each game keeps, the bosses' fight flags kept apart and a beaten boss's end set given whole, with Game Over's Try Again
keeping the room's acceptance) therefore raise the co-op version ([Co-op version](#co-op-version)): a game of version 3 (r20) and one of version 4 refuse each other,
in words, as the older and the newer, and no progress digest crosses between them. Two games of version 4 talk as before.

### A beaten boss

Each game runs its own boss fight: the eight dungeon bosses (Queen Gohma, King Dodongo, Barinade, Phantom Ganon, Volvagia, Morpha, Bongo
Bongo and Twinrova) are not one body shared by the room (that is a design of its own, balanced by the number of players). What the room
shares is **one set for a beaten boss**: what the game's own end of that boss fight sets, which a game that was not there is given all at
once or not at all, never flag by flag.

**The end set.** When a boss dies the game plays its death setting, an event flow of the player's own game files: it sets the saved flags of
the death (a defeat flag where the boss has one: Gohma's, Volvagia's presence flag, Morpha's water; the Phantom's "before the step" flag, which
starts true), plays the boss's outro, and raises the dungeon's quest to its step (the Deku Tree's to *GoToWarpPoint*, King Dodongo's to
*EscapeDungeon*, Barinade's to *Step14*, the Phantom's to *Step09*, Volvagia's to *GoToWarpPoint*, Morpha's to *Step08*, Bongo Bongo's to
*GoToWarpPoint* and Twinrova's to *Step10*). With the intro that was played, the arena's ground that changed (King Dodongo's, Volvagia's) and the
appear flag that went back to 0 (the same two), that is the boss's end set. The eight lists are `boss_sets` in `host/oot_coop.c`, read from the
player's own game data (every flag is a saved Bool the game resets with a new game; each is named in a comment there and hashed again by
`tests/oot_coop_boss_checks.h`); the source holds hashes and the order of each quest's steps, nothing else of the game's data.

**Proof.** What the room carries of a boss's set is its **proof**: the saved flags only the game's own end of the fight sets (the death
setting played and the outro played, and the defeat flag where there is one: two or three for each boss). They stay in the table, so the room
carries them like any progress, but a game does not write them one by one: each one the room gives is held back, and a boss's set is given
only once every flag of its proof is here (or is already this game's own). A single flag, an intro, or the outro of a rematch (the dream world
plays the same death settings) is never taken for a death. The carriage is the progress engine as it is: no message, no rule and no co-op version
of its own.

**In one frame, once, or not at all.** With the proof whole, a game that is outside the boss's dungeon (the map's name, `Sequence_CurrentBanc`,
is not the dungeon's, nor the dream world's) and in no event (the same test as [a cutscene holds what the room has](#progress-sync), but without
its five-minute limit: a boss's set never goes in while a cutscene plays) writes the whole set in one frame, the one present: the proof flags and the rest of the
end set that are not at their end value, in the order of the list, then the quest's step, through the game's own setters; once. If the game's
queues have no room for all of it, it waits for the next frame and writes none. If this game's data lacks a flag of the set or the quest's step, or
holds a step the quest does not list, the whole set is skipped, counted, and said once; nothing of it is written. A game that fought and won
itself is not given it again, and one that has part of it from its own fight is given the rest. A game inside the dungeon gets nothing until it
leaves: a game in the fight keeps its fight, and one that fights later is not handed a dead boss in it. The set is also never written in the scene
in which the last flag of the proof came: it waits for the next scene to load (any load or area change counts), so what the game has already read
of that scene is not changed under it; a last flag that comes after a load waits for the one after. A save played anew, or another room,
forgets what the room gave: the proof must come again.

**Each game's own.** The flags only the fight and the warp set stay each game's own: in no register, and never written but by the set itself: where one player
stands in the fight, the door that shut behind him, the arena's lighting, the played events of the fight's start and intro, the warp's played events,
and the appear flags (29 flags of the eight fights; the six that were already left out are among them, and the Ganon's Castle one is the ninth boss's; King Dodongo's and Volvagia's appear flag and arena ground are also members of their sets, which write them back). The
boss's outro, intro and death setting are the only played events in a set, as a game that beat the boss itself has them; the warp's and the
ceremony's are each player's own, so a player given the set meets the warp, and its scene, himself.

**The heart container.** No heart container flag is in any set, and none is shared: the Deku Tree's is one of the heart reward flags that stay
per player, and the data names no flag for the other seven bosses' containers (their placements carry none; four of the seven are keys of the game's list of
per-object flags, 64-bit keys that this layer neither reads nor writes, like the pickups above [INFERENCE: read from the placements and the flag lists, not run]).
So a game given a beaten boss still finds its own heart container in the boss's room and takes it itself, a game that took its own keeps it, and nobody loses
one; a player's maximum life is never merged ([What is shared](#what-is-shared)).

**The quest step.** Quest steps are Enums, which the sync neither reads nor shares; only a boss's set writes one, the quest's own Enum, through the game's
Enum setter (as the lift grade's), and only upward: from a step before the end, in the Enum's own order, never from the end, from Complete or from a step the
quest does not list. What this layer cannot do is move the game's challenge manager (`ChallengeMgr`), which keeps the live step; what the game's rooms and
people read to tell that a boss is beaten is, in the player's data, an expression flag computed from the step's Enum, so the written step is what they
read at the next load of the room [INFERENCE: not run]; a quest list or an adventure log that asks the manager shows the old step until the save is loaded
again. The boss-room flags the room's own logic sets (the Water Temple's room 23 *Cleared*, Jabu-Jabu's *IsAfterBossBattle* flag, ...) are plain room
flags, not part of a death setting: they are shared one by one as before.

**Two builds with different tables.** The table of what is shared changed with this section (the fights' own flags and the end set's besides its proof
are out of it), and the games merge only with the same schema: a build before it and one after it exchange nothing, and say nothing to their players
(a digest or a section of another schema is dropped; only the [co-op version](#co-op-version) gate says who has to update).

### A dungeon's guard flags

**The problem, in plain words.** In a dungeon a room's own switch, eye or cleared mark makes the room do something (lowers a ladder, lifts a platform, opens a shutter, drops
a chest) through a small actor of the room that asks for the event. The room's own logic removes that actor, or shuts a gate on its trigger, once a saved flag of the room says
"this was done". 43 such flags, in eight dungeons (the Deku Tree, Jabu-Jabu's Belly, the Forest, Fire, Water and Spirit Temples, Gerudo Training Ground and Ganon's Castle),
are shared like any progress flag. A game that was inside the dungeon when one of them arrived from another player lost the actor its own switch needed: its eye started
nothing and the ladder it should have lowered stayed up. Another co-op's players met exactly this in the Deku Tree's slingshot room (their issue 129).

**What the game does now.** A game that is inside the dungeon that owns such a flag (the map's name, `Sequence_CurrentBanc`, is the dungeon's) does not set what the room gives it
for that flag: it keeps the value held, and sets it, by the game's own setter, in the list's order and once, as soon as it is outside the dungeon (any other map; another
dungeon is outside too). A game that does not know where it is holds it too. A value that arrives while the game is outside is set at once, as it always was, so the dungeon's
rooms find it set the next time they are built. A flag the game shows already (its own switch was first) is not set over, and what is held goes with the room, the save and a
bind (the room hands its values out again after a load). The hold is on what a game takes from the room: what it tells the room of its own flags is as before. The log says,
once for each stay, `the room gave this game a flag of <dungeon> that the rooms there read as they are built: it is held until this game is outside it`, and, when they are set,
`this game is in <map>: the N guard flags the room gave it inside their dungeon are set now`; with `HOS_COOP_TRACE=1` there is a line for each flag held. No new rule, no
message and no change of the schema or of the co-op version: what a game does with a value it is given is its own.

**What it does not do (limits).** The flags are held, not made. The room's own change (the ladder that falls, the platform that lifts) is **not carried** to a game that is
already in the room when another player pressed the switch: that game sees the room as it was, its own switch works and plays its own event, and the played event of the same
room stays each game's own ([Story scenes](#story-scenes)). The other co-op sets the switch's own output so that the room's actor runs the event in the other game; that path
is not built here (it is unproven even in his project, and off there unless asked for). It also holds the flag only while that path runs and only for the events it drives
(13 of the 43 by one reading of his tables); here all 43 are held, because nothing drives an event. Three consequences, none of them run in a game: a flag of these that the room also reads as a room's
state (a water level that drops, a cleared mark that opens a shutter) reaches a game inside the dungeon when it leaves, not live; a game that was outside when the flag
arrived finds it set when it enters, and what the room does with a flag set and its own event not played is not known; the map's name is read each frame while a flag is held,
and a game whose map name lags the scene by a few frames could set one into a room that has just been built.

**Tests.** `tests/oot_coop_guard_checks.h` (run by `tests/test_oot_coop.py`): the list (each name's hash, its dungeon, each shared progress and in no other list); each of
the 43 set at once outside every dungeon and inside another one, held inside its own, set when the game is outside; the flags of one dungeon held together and set together
in the list's order; a game that does not know where it is; a flag the game shows already; a flag a table made again lacks; a flag that starts true; a ring with no room; another
room, save or bind; two real engines; a flag the game raises itself is told as before. `--mutations` breaks the list, the hold and the release in many places and requires the
fixture or the wiring check (`guard_wiring`: the ask in `apply`, the bind, the writer, this section) to fail each.

### Story scenes

The game plays everything story-related as events: a cutscene, a conversation, a chest's opening. For each event it plays it sets a
saved Bool named after the event ("this event was played"); there is one for every event of the game's EventSetting table (more
than two thousand). The game skips an event whose flag is set.

The room rule **Story scenes** (`coop_story_scenes`, signed feature rule 66, on the Room rules page as *Story scenes: Per player /
Shared*) decides what happens to those flags:

- **Per player** (the default, and what a charter without the rule means): the played flags that no other data of the game
  reads stay each player's own. They are not told to the room and a value that arrives for one is not taken, so every player
  watches each story scene in their own game, when they reach it. What a scene gives is other flags (items, opened doors and
  chests, defeated bosses, keys, songs, quest items) and those stay shared as the categories above say. The same goes for the
  game's hints, tutorials and first talks that nothing else reads ([Hints, tutorials and first talks](#hints-tutorials-and-first-talks)).
- **Shared**: the played flags, and those markers, are progress like the others; a player who reaches a place after another has seen
  its scene skips it, and is not shown a hint or a tutorial the other was, or the first talk to a person.

**The flags that are never each player's own.** A played flag that other data of the game names is read by something, so it
opens a way and stays shared whatever the rule says. In the game's own files that is a map's placement of a door, a person or an
object that appears or changes after a scene; an AI schedule or a logic graph that moves a person or opens a gate; an actor pack
that asks for it; another event's flow that goes on after a scene; a quest of the game's quest table that counts a scene as a step;
the map's markers and a guide's hints. Such a flag reaches every game at once, as every flag did before this rule (see the limits
below): the way is open for everyone, and a game given the flag skips that scene. The two kinds are told apart by the data, not by
a list: a name's presence in a file of the folders scanned below is the whole test.

**A beaten boss's proof flags are never each player's own either.** Most of the flags that prove a boss's death (its death setting and its outro played) are played
flags that no other data of the game names, so the list above would keep them each player's own; but a boss's end set is given only when the whole proof has
reached a game ([A beaten boss](#a-beaten-boss)), so the proof flags stay shared progress whatever the rule says (`tests/oot_coop_test.c`,
`check_boss_proof_is_not_a_scene`). The set itself is still given whole, once, as that section says; a scene a boss's end plays is still played by each player.

**A game that skipped a scene.** Under Shared, and for a played flag that other data of the game names (whatever the rule says), a game that takes the played flag from
the room skips the scene: the scene's own flow, which would have set what the scene is for, never runs there. That game gets of it only what the room carries: the saved flags
that are progress (a door that opens; the flag that lets the day clock run after the owl in the field; the flag that opens the Threads tab of the menu: the two flags the other
co-op's issue names are saved flags of exactly that kind in the player's own flag list, so they cross like any), the item counts, songs, quest items and the counters the room
pools. It does **not** get what the room does not carry, which stays in the games that played the scene: a flag of the room's own list (each game's own: where a player stands, a
failed try, a refill, a Great Fairy fountain's visits), a flag that reverts at a scene change or is saved in another file or not at all, a count that is each player's own (the trade
items, rented masks), a plain counter, a quest's step (only a beaten boss's end set writes one), a number or a text of the game. So a scene whose results are all carried flags and
items is skipped without a loss, and one that also sets something else leaves that result out of the game that skipped it for good: the sync does not know which scene sets what, and
nothing delivers the results of a skipped scene (a limit; no change here). Under Per player (the default) a game skips only the scenes whose played flag other data of the game
names (the list is made on each PC, about 160 events by the last count of the player's data); every other scene plays in each game when its player reaches it, and the flags the room gave
that game beforehand are set again by the scene, which only raises them. Whether the owl's scene is one of the skipped ones is not known: it needs the owl's played flag in the
player's own list (`coop-scene-flags.bin`), which is not looked at here.
`tests/oot_coop_skip_checks.h` (`check_skipped_scene`) states this for a made-up scene with every kind of result and two real engines, under both rules; it found no bug. Not run in a
game: a late joiner who joins a host that is past the owl, with the shared clock on (does the clock run in the joiner's game, does its Threads tab open?).

**Where the list comes from.** Not from the source: no list of the game's played flags is in it, and none is distributed (the source names only the
played events of the bosses' end sets, [A beaten boss](#a-beaten-boss), which are a set of their own).
At the first start with co-op on, and again when a file of the folders scanned changes size, a thread of its own reads this PC's
own game files (the rows of the EventSetting table; the folders that hold event flows, maps, logic graphs, AI schedules, actor
packs and tables, which takes a few seconds) and keeps the result, hashes only, in `coop-scene-flags.bin` in the user folder
(delete it to make it again; it holds the events that stay each player's own and the names of the markers above that a file holds, and its version is part
of what it was made for: a game with the older file makes it again). Progress sync starts when the list is there. The log says
`story scenes: N of this game's M events are each player's own ...`. When the list cannot be made (a RomFS folder cannot be read, the
table is missing or damaged) progress sync shares nothing and the log says why; a restart tries again. Windows has not run this.

**Games that do not match.** The list is part of the progress schema (each flag's row says whether it is a story scene or one of the markers above): a game
whose list differs, because of another build or dump of the game, merges nothing with this one, and says which member it was
(`member N's progress table is not this game's`) instead of leaving it unidentified in silence. The co-op version goes up with
the feature, to 6 (r23; the table at the top): r22 and r23 refuse each other, so a game of an older build says who has to update, in words.

**Changing the rule** in a running room is a change of the signed rules like any other: each player accepts it. Switched to
Shared, every game tells the room the story-scene flags it has at that moment; switched to Per player, nothing more is told or
taken and what was merged stays.

**Tests.** `tests/test_coop_scenes.py` (the list from a made-up RomFS: the table of either byte order, the whole-name rule, the
folders read and skipped, files that cannot be read or decoded, hostile tables, the cache file; and that the source holds no list),
`tests/test_zs_reader.py` and `tests/test_coop_romfs_read.py` (the host's reads of the game's files), `tests/test_oot_coop.py`
(the table, the schema, what is told and taken by the rule, the list awaited, the rule read from the offer),
`tests/test_coop_story_rule.py` (the rule and its words on the page) and `tests/test_coop_sync.py` (digests of another table counted). The markers: `tests/test_coop_scenes.py`
(the second list from a made-up RomFS: a kind's name given by its hash and length, whole member names, what comes before the kind, what is no name, the cache and its key),
`tests/test_oot_coop.py` (`check_hints`: classified, held, applied, told and counted by the same rule; one that is named or read stays shared; a story scene stays a story
scene; the schema follows), whose `--mutations` also break seventeen places of that rule (`test_coop_scenes.py --mutations` ten more in the scene module: any naming treated as free, the own flow of a kind that has none, two flows counted as one, ...).

### Hints, tutorials and first talks

The game keeps three more kinds of "this was shown" marker besides the played events: one saved Bool for each hint
Navi gives (the balloon over Navi), for each tutorial the action guide shows (one for "is new", one for "is done"), for each person's first talk (which makes
the second talk different) and for each line a person says only after a special first talk (one of the hundreds a person's own conversation sets and asks by name). Shared like the others, each told one player's hint or first talk to every other game, whose player then never saw that hint or tutorial
and heard only the second-time lines. They are classified as the played flags are: **Per player**, one of these markers is not told to the room and a value that
arrives for it is not taken (the same room rule, the same hold, the same schema bit), unless something else reads it. The test is the one of the played flags ([Story scenes](#story-scenes)):

- a file of the folders the story scenes' list scans names the marker whole, as the struct's name, a dot and the marker's name (a map placement whose icon of a shop appears once its
  keeper was talked to, an AI schedule or a logic graph that moves a person by it, a hint whose condition is another hint, a person's flow that asks about
  another person's talk: something depends on it, so it stays shared); the person's own flow and Navi's and the action guide's own "was it shown" tests ask by names
  the game makes at run time, are not in any file as names and are what the marker is for;
- or the game's own code, or a BoolExp program of the game's flag list, reads the marker by its hash (the shops' map icons again), which no file holds by name: a short list
  of numbers, `code_read_hints` in `host/oot_coop.c`, found as the story scenes' were by reading the code for each marker's hash as a constant and the programs' operands. A read
  whose hash the code makes at run time is not found, and is the marker's own.

The special lines are the one kind with a looser test (`own_flow`): a person's conversation sets such a line's marker and asks it by its full name, so its own event flow names it
and that is no other reader. A special line that exactly one event flow file names, and no other file, no BoolExp program and no code, is each player's own too; one that a second
flow (a variant of the same flow too), a logic graph, an AI schedule, a placement or a pack names, or a BoolExp program or the code reads, stays shared: something depends on it
(the Kokiri guards, a person's schedule). The count of the special lines that are each player's own is not in the list of names (they are named by one flow alone): the log
line says how many.

The game's flag list says which flags are such markers (five structs of it, whose names are known by their hashes and lengths: the host never holds a marker's name), the scan of the
RomFS says which of them a file names, and the rest are each player's own. The log says how many: `playing a save: N progress flags (S of them story scenes and H of them
hints, tutorials and first talks: each player's own unless the room shares scenes), ...`, and, once the list is made, `hints, tutorials and first talks: K names of them are read
by other data of the game ... and stay shared; M more are named by one event flow alone ...`. The count of markers that stay each player's own is not a list: what a build shares is whatever its table says
(a build with another count has another [schema](#co-op-version) and merges nothing with this one).

**Not covered.** The flat saved Bools that a flow sets and asks by their full name and that belong to none of the five structs (a dungeon's Navi help, a sign already read, a first talk
of one shop's keeper): each is named by its own flow, and nothing says its flow is a conversation and not a door, so they stay shared ([Known limits](#known-limits-of-progress-sync)).

### Known limits of progress sync

- **Two players taking the same chest** before the other's chest flag is there both get its item: the game turns a chest's own flag
  on when the chest's event ends, a second or two after it gave the item, so the window is the whole event and not only the
  network delay. A pool still counts one gift. When the chest's flag turns on in a game because its own player opened the
  chest (not because the room set it), the game ties what its pools gained since the chest's event began to that flag, and its
  record of each such pool names the chest (`chest`, the flag's hash, signed with the rest of the record). Of the records of
  one pool that name one chest the one of the lowest key keeps its gain; every other game takes its own back, once, as a
  spend of the same amount, when it holds that record (with `HOS_COOP_TRACE=1`: `the chest ... gave member N the same gift:
  this game takes its 1 back`). Games decide from signed records only, so they agree whoever passed a record on and in
  whatever order the messages came: a key chest opened by two (or three) players at once is one key in the pool, on every
  side, a moment after the last event ends. The item itself stays in the game that opened the chest, and what no pool counts
  (a heart piece, rupees per player) each player who opened it has: flags and items were never counted twice, only a pool's
  gains. What it does not cover: a chest whose flag turns on before its item is given (only the one chest seen in a game
  is known), a player who opens a second chest before he held the lower key's record for the first (a record names the chest
  of its latest gift only; that gain stays), and a key this player did not accept (a pool counts none of its records, so its
  chest takes nothing back; if the player accepts it later the games look again). A player the room admitted to the pools can
  name any chest in his record and, with a lower key than yours, take your gain for it: no more than he could do by spending
  the keys the pool holds.
- **A played-event flag that opens a way arrives at once**, also in a game that did not play that event, with every setting of
  [Story scenes](#story-scenes). The room's own change (a ladder that falls, a lift that lowers) is not made in a game that is
  already in the room, and the event cannot play there again; leaving and entering the room makes it from the flag. Another
  co-op's players met a softlock this way (their issue 129). The rule leaves the played flags of every other event each player's
  own (the default), so only the flags that other data of the game reads are exposed to it. Not yet looked at: whether the
  game's code, as opposed to its data, reads a played flag by its hash: a flag read only there is each player's own too.
  The 43 guard flags of a dungeon's rooms ([A dungeon's guard flags](#a-dungeons-guard-flags)) are held while a game is inside their dungeon, which keeps the room's own switch alive
  there; the played events themselves are not.
- **Flat markers that a flow sets and asks by their full name stay shared.** The hints Navi gives, the action guide's tutorial hints, the first talks and the special lines of a person
  that nothing else reads are each player's own ([Hints, tutorials and first talks](#hints-tutorials-and-first-talks)); a dungeon's Navi help, a sign read, the Navi hints of a boss fight
  and the like are saved Bools of no such struct, named in the flow that sets and asks them, so they are shared like any flag (the other co-op leaves the Navi ones out as one player's
  own). One player's reading of a sign then marks it read for the other.
- **A skipped scene's results that the room does not carry are not delivered.** A game that took a scene's played flag from the room (Shared, or a flag other data names) never runs
  the scene, and gets only the carried flags, counts and items the scene set ([A game that skipped a scene](#story-scenes)); a plain counter, a quest's step, a count that is each
  player's own or a flag each game keeps to itself that the scene would have set is not there, and nothing sets it later.
- **A set can meet the game's drain.** Progress sets run on the presenting thread, the game's drain of the pending sets on a
  worker of the frame's module phase, and nothing orders them. A set that lands between a setter taking a ring slot and
  finishing (about twenty instructions) ends the game, one that lands just before the drain's exchange is lost. Making the
  sets from Link's update (as the body, kit and travel writers do) would close it.

### The room's rules

The rules belong to the room: every game in it merges the same way. They are the settings of the player who made the
room (`coop_progress` ... `coop_ammo` in `longshot_options.ini`, or `HOS_COOP_PROGRESS` ... `HOS_COOP_AMMO` =
`shared`, `own` or `pool` over them), signed with that player's key: a game takes rules only signed by the key its
player accepted. The key the maker's game signs with is kept in the user folder (`coop-keys/`, readable by your account
only), so a maker whose game restarted is still the room's maker; that file, together with the room's secret, lets
whoever has both act as the room's maker: never hand out a copy of your user folder. The maker can change a rule
during the session (each player accepts the new offer), remove a player by their key's fingerprint (every game drops
that key and what it took from the pools) and reset the pools.

#### Signed mode and preview

`coop_room_mode` is signed feature 80: **0 Co-op** (the maker's default), **1 PvP room setup**, or **-1 Off**.
PvP setup is not a playable fight: **this build cannot start a fight and Ready is unavailable**. Even after accepting
its terms it never opens the ordinary progress-apply gate. Missing or off mode, unsupported values, contradictory
combat rules and format-4 peers refuse acceptance with a reason. Every participant must update to format 5.

Before the confirming Accept press, Room rules opens the received signed categories and every numbered value,
including unknown values, with the signing maker's fingerprint. A joiner sees a read-only snapshot; it never replaces
or saves that joiner's local defaults. Back returns to the room; the next Accept confirms the exact offer first shown.
A changed offer or rules epoch still disarms confirmation. The notice distinguishes changed members/identities from
changed category/feature rules or pool resets (or both). The preview carries a local revision of the signed admission
and removal sets, separate from the pool epoch: admitting an already-visible player is a member change even when
every displayed name and key stays the same. These observations only explain cancellation; they do not replace or
relax consent. Other changes not exposed in the preview ask you to review both. Read-only rules show no left/right
**Change** footer; the maker's editable draft keeps it. The maker may edit its local Room rules once it has accepted the room's
terms, also while a newcomer waits to be accepted (the page reads the terms' number the view carries, not whether the whole
offer is accepted: before that, and in a game that did not make the room, it is the signed preview); saving asks the existing
engine to sign the changed draft and everyone must accept it again, so the change withdraws everyone's acceptance as ever.
PvP Accept help and the acceptance log describe setup only:
no progress is shared and no fight starts. Co-op keeps its progress-sharing help and copy/apply log wording.
The normal copy-before-progress rule remains in force. Joining, accepting and readiness are separate decisions.
The host/renderer view (renderer API 40) carries the combined membership revision, pool epoch and temporary-profile status, and the
view's `terms` number (the room's terms this player accepted, 0 when not), which the maker's Room rules page and Go to friend read
instead of the whole offer's `accepted`. The mark flag `HOS_COOP_MARK_EVENT` is the cutscene label's
([While a player is in a cutscene](#while-a-player-is-in-a-cutscene)).
Both binaries must use the matching interface.

The first Accept stays armed across menu frames while you read the signed terms, including moving between their rows.
Back returns to the same Accept row for confirmation. Selecting a different room action, closing the menu or receiving
changed terms still disarms it; merely drawing the Rules page must not make confirmation impossible.

The menu and control bridge use these named `coop_*` settings; the runtime reads the same keys from the options file.
There is no separate numeric host-option interface for room rules, so adding unrelated menu options does not renumber
them or require migrating a player's saved settings.

Feature rules use a separate, stable number registry in `host/coop_state.c`: each entry names its options-file key,
range and default. They are not flag categories or numeric menu-option IDs. The maker signs their values with the
category modes, and changing any value (including one this build does not understand) requires accepting the room
again. Features add definitions there; native hit observations use rule 30, off by default.

An entry may append `name` and `help`, borrowed pointers to immutable strings owned by that static registry entry.
They are presentation metadata, not part of the signed bytes. A missing or empty name keeps the rule off the menu;
old five-field entries remain valid and have no row. Help may be NULL. Display limits are 63 bytes for the label and
255 for the help (printable ASCII, as the menu uses). Add both strings in the same entry when its feature is ready to
show; no feature-specific menu code is needed. The registry alone permits omitted trailing fields under strict
compiler warnings, so an older lane's five-field initializer remains source-compatible.

The Room rules page enumerates the compiled registry through the host interface. Labelled entries become ordinary
rows after the category modes, with the registry's bounds and default; 0..1 is shown as Off/On, other ranges as
numbers. They use the normal keyboard, controller, mouse, scrolling and named control-bridge paths. The value is
saved under the registry key, not the display label, and `read_rules` uses it for a room this game makes. No row is
invented for a planned feature absent from the compiled registry.

A visible registered key is owned and written once by the menu. Existing lines for unlabelled rules and keys this
build does not recognize retain their contents; they are not rewritten with defaults. The same holds when an old
options file is loaded/migrated at startup and next saved. `tests/test_menu_feature_rules.py` compiles the real
registry, host metadata callback and menu persistence against empty and synthetic registries, including an unchanged
five-field entry, a newly appended labelled entry and all three persistence cases. Its startup fixture supplies
the ordinary output-resolution presence flag and the pause-button exclusions used by the current controls parser,
without changing how the real options parser reads them.

Progress-message format 5 appends a count and up to 64 `(u8 number, little-endian i16 value)` entries to the charter,
before its signature. Numbers are nonzero, unique and increasing; values range from -32768 to 32767, with each
known rule's narrower range checked too. Unknown entries are kept byte for byte, verified and passed on with the
original signature, not discarded or replaced by defaults. Thus a format-5 build that predates a particular feature
still carries its rules. A maker using such a build also preserves unknown entries when signing a later charter.
Pre-format-5 builds do not exchange progress with this format; they must update. Defaults initialize the maker's
settings only: an absent rule is not consent. Permission gates use `coop_feature_present`, never the fallback value
from `coop_feature_rule`. Invalid or overflowing settings are refused, never truncated into a different signed rule set.

#### Room presets

The first row of the maker's Room rules page, **Preset**, fills the page in for the rooms this game makes from a named set of rules: **Co-op classic**,
**Shared world**, **Down but not out**, **PvP: Quick duel** and **PvP: Native**. **Custom** is what the row says when the rows are none of them. A preset is the
maker's convenience and nothing else: it is not a rule, it is not signed or sent, and the room list, the invite and the joiner's read-only preview are as
before (the preview has no Preset row: it shows each signed number, and the joiner accepts those, not a name). The maker's game signs the same numbers it signs
without one, through the same path (the options file, `read_rules` in `host/oot_coop.c`, the charter), and **no rule's default changes**: a room made without
touching the row signs what it always did.

Left and Right step through the five presets (they go round Custom, which is only shown). A pick sets the seven categories to the registry's defaults
(everything shared, small keys in one pool, rupees and ammunition per player) and every labelled rule row to the value the preset names, or to the row's own
default when it names none, in **one save**: a room the maker is in is asked to accept the new rules once, as for any change of the rules. It does not set
**Co-op at start** (a setting of this game, not a rule of the room), the rules that have no row (the sword-practice kit's and the loadout keys: they stay as the options file has
them), `coop_direct`, the name and the relay, and it does not overrule the environment: `HOS_COOP_PROGRESS` .. `HOS_COOP_AMMO` still win when the room is signed. Any row may
be changed afterwards; the Preset row then says Custom, and says the name again if the rows come back to a preset. The row is what the rows add up to (`coop_presets::detect`),
never a state of its own: the options file's `coop_preset` line (written as the row shows it, as `layout_preset` is) is not trusted, and the menu works the preset out from the
rules at each start. The control bridge names the row `coop_preset`: 0 to 4 set a preset; 5 (Custom) cannot be set.

| Preset (the row's text) | Rules it names (`id = value`); every other row at its default |
|---|---|
| **Co-op classic** | none |
| **Shared world** | 48 = 3, 51 = 1, 52 = 1 |
| **Down but not out** | 56 = 1, 58 = 45, 59 = 30, 61 = 1, 62 = 12, 99 = 67 |
| **PvP: Quick duel** | 80 = 1, 16 = 1, 18 = 200, 19 = 1, 20 = 700, 21 = 0, 31 = 5, 34 = 3, 35 = 0, 36 = 0, 37 = 1, 38 = 0, 39 = 0, 97 = 1 |
| **PvP: Native** | 80 = 1, 16 = 1, 18 = 100, 19 = 1, 20 = 700, 21 = 0, 31 = 10, 34 = 3, 35 = 0, 36 = 0, 37 = 1, 38 = 0, 39 = 0, 97 = 1 |

What each one is, rule by rule (the table is in `gpu/vk/coop_presets.h`, and `tests/test_coop_presets.py` keeps it, this table and the engine in step):

- **Shared world:** 48 `coop_world` = 3 is bit 1 (pots and crates) and bit 2 (enemies); 51 `coop_difficulty` and 52 `coop_damage` need bit 2. **No preset signs the boss bit (32):**
  Queen Gohma's shared life has run in fixtures and in test games only, and a game stopped about half a second after her death scene in every such run
  (see "A beaten boss" and the shared world's status). "Never signs a rule the build cannot honour" is read as honoured *and run*. Once a pair of games has run her
  clean, Shared world becomes 48 = 35 (one number here, in the header and in the fixture's `UNPROVEN_WORLD_BITS`); until then the maker adds bit 32 by hand on the *Shared world* row.
- **Down but not out:** 56 `coop_downed` and 61 `coop_downed_spectate` on (a bled-out player watches a friend and comes back); 58, 59 and 62 at the numbers the engine was built with
  (45 seconds, a 3 second hold, 12 quarter hearts), named so that the preset keeps them if a default is ever changed; 99 `coop_presence_permissions` = 67 is the bodies of both ages (3)
  and the place (64): a revive needs exact positions and the respawn the place (`coop_presence_permissions` already adds the place bit while 56 or 61 is on; the explicit bit makes the
  page say it). No health, arrows or gear bits. The crawl is not implemented, as the status of Down but not out says.
- **PvP: Quick duel** and **PvP: Native:** a PvP setup room (80 = 1, 16 = 1) with every labelled term `coop_duel_terms` requires (97, 19, 21, 34, 20, 35, 36, 37, 38, 39) and the two balance
  numbers of the user's decision of 19 November: Quick duel 5 hearts (31) at 200 percent damage (18), so a hit takes a heart, Native 10 hearts at 100 percent. **The sword-practice kit's rules
  (32 age, 83 catalog, 40 mask) have no row**, so no preset signs them: the maker writes them by hand (the table of [Temporary sword-practice kit](#temporary-sword-practice-kit)) before a duel can be held. The categories stay at their defaults:
  a PvP setup room never opens the progress gate. **In this build the duel can be started only with the test switch (`HOS_COOP_PVP_NATIVE=1`)**, as the help under both presets says; that
  sentence and the two help texts change together when the room itself enables the duel.

The fixtures (`tests/test_coop_presets.py`, with 57 broken copies of the table, its logic, the menu's side and this table that each must fail) read the table against the real registry (every rule named is
labelled, so it has a row, and in range), the presets as pages (pairwise different, Co-op classic the defaults), the rules each layer reads (the world's bits, the downed rules, the duel's
terms with the kit's three rules written by hand), the room's own refusals, and a room signed with each preset through the real charter; and they run the menu's own functions: the
Preset row is first on the page above Mode, a pick sets the whole page from a page that is off every value, Co-op at start stays, the arrows go round Custom, a change makes it Custom and
changing it back gives the name again.

### Progress sync's switches and log lines

| Switch | What it does |
|---|---|
| `HOS_COOP_TRACE=1` | Also a line per value sent, received and applied, and what the game shows for each flag that changed (with its getter's reading), and a line per save file the game read or wrote (`the game read the save file of slot NN`: what says whether a load is [the same save](#a-reload-of-the-same-save-game-overs-try-again)) |
| `HOS_COOP_ACCEPT=always` | Every room's offer accepted without asking (tests); the environment only |
| `HOS_COOP_PROBE=1` | Once a save is played, the flag table as the runtime reads it, checked against the game's getter; nothing written. Co-op need not be on |
| `HOS_COOP_TEST_SET=<hash>=<value>@<frame>,...` | That flag (hex hash) set through the game's own routine at that frame of play (tests); the environment only |
| `HOS_COOP_TEST_DIE=<n>` | Link's life (the quarter hearts of his own life cell, where a lethal hit writes) set to 0 at his `n`-th update, once, so the game's own death and Game Over come (tests; needs the body adapter, `HOS_COOP_PLAYERS` on, which is the default); the environment only. Setting the `PlayerStatus.Life` Int with `HOS_COOP_TEST_SET` does not kill: the game rewrites that Int from the cell within a frame |
| `HOS_COOP_TEST_BOSS_HIT=<points>@<seconds>,...` | Test only, the environment only: after this game's copy of Queen Gohma is in the fight, each hit (1 to 21 points, up to 16 hits) is made that many seconds later through the game's own Life step on her Life component, so the shared life, the owner and the room count it as any hit; a hit her guard lets no damage through is tried five times a second apart and then given up. Aim, her eye and stun windows, her hit zones and the real amount of a hit are not exercised. Off when unset |
| `HOS_COOP_TEST_BOSS_DEATH=ask\|force\|step` | Test only, the environment only: how Queen Gohma's death is made when her shared life is all counted. `ask` (the default, as without the switch) calls the game's own death routine with the argument her death node passes; `force` the same with force 1; `step` takes her last life through the game's own Life step with the Life policy letting that one hit through, so the step's own death request starts her death and nothing is asked from here. To find out which of them the game takes without harm after her death scene. Off (`ask`) when unset |
| `HOS_COOP_TEST_LINK_HIT=<quarters>@<seconds>,...` | Test only, the environment only: each hit (1 to 40 quarter hearts, up to 16 hits) is made on Link's own life through the game's own Life step that many seconds after rule 52's damage percentage first reads above 100 (the rule on, two or more players in the fight), so the damage hook scales it as any hit Link takes, with its carry; the seconds start again after the percentage was back at 100. To read what rule 52 does to the damage Link takes in a game. Needs Protect hearts off and a disposable save root. Off when unset |

Progress sync runs whenever co-op does: from the game's start with `coop=1` in `longshot_options.ini` or `HOS_COOP=1`,
or from the moment co-op is switched on while the game runs. Switched on after a return to the title screen
(the pause menu's Title Screen), it shares nothing until a save is loaded: the log says `co-op was switched on after
the title screen came back: progress is shared once a save is loaded`.

`coop: sync: playing a save: N progress flags, ...` when a save is bound; `the flag table reads as the game's getter
does (N flags checked)` before anything is shared; `room accepted (...)`, `the save as it was before this room is in
<folder>`, `took N values from the room (...)` every 5 s while values arrive; `N values from the room were refused`; `the same save
was loaded again (slot NN, ...)` or `another save was loaded (...): the room's offer is new` at a bind after the first; the three
`an event is playing` / `the event ended` / `an event has played for 300 s` lines of an event that held values back; for a dungeon's map,
compass or boss key from the room (above), `a dungeon map, compass or boss key came from the room: the game's HUD refresh is asked for at the
HUD screen's next update, 300 ms after the last one` once for each quiet period and, when the refresh ran, `the game's HUD refresh ran at the
HUD screen's update: the screen's copy of the map, compass and boss key 0 0 0 -> 1 0 0` (the screen's own copy before and after:
`0 0 0 -> 0 0 0` when Link does not stand in the dungeon the flag is of); for a beaten boss
`coop: boss: <boss> was beaten in the room: its end set (N flags and the quest step) waits until this game is outside <dungeon> and no event plays` (once for each
boss, when its proof is whole and the game is inside the dungeon, in an event or in the dream world), `... its end set is given in one frame: N flags and the quest step`
and `... was beaten in the room, but <hash> of its end set is not in this game's data: it is skipped as a whole (N so far)`.

### Gameplay ownership

Route A keeps native effects in reviewed host adapters, not an outside gameplay module. `coop_gameplay.h` is the
single in-process ownership boundary: one registered writer for progress, bodies, world effects or clock state.
Its writer, context and ticket structures have exact version/size checks. A duplicate writer, unsupported capability,
wrong payload size or incompatible structure is refused before its callback.

Tickets capture the current room session, signed offer and rules epoch, save/area generation and accepted member
sessions. Revocation closes the capability and advances its generation; reaccepting identical terms cannot revive
queued work from before the revocation. A **presentation** writer (bodies) is bound to what presentation needs only: the
presentation generation (the room's terms, the room session, this save and this area, the capability itself) and, for a
member's ticket, that member's own generation (its binding). A newcomer, another member's acceptance, leave or restart, the
whole offer's number (it covers the member list) and the charter's epoch (an admission) change nothing for it. The travel
slot (Go to friend) is bound to what a journey needs: the temporary capability, the room session, the terms, this save and
its friend's own generation; not the area (a journey crosses one), not the whole offer, not another member. Every other
slot keeps the generation that moves with any change of the context. The context (`COOP_GAMEPLAY_VERSION` 5) carries
`terms`; `offer` and `rules_epoch` are set while the whole offer is accepted, and are required, and bind, only for the
durable capability. Presentation, temporary effects and durable progression are separate
capabilities, not permission to use one another's writers. This is trusted native code, not a sandbox or a plugin SDK.

The progress adapter is a durable writer: it checks the current accepted room and completed backup, then dispatches a bounded
batch through that writer under the existing engine lock. The clock adapter (`host/oot_coop_clock.c`) is the other durable
writer, active only while the signed rule 57 says 1; it asks the owner for one ticket at the moment of each set. No receive-only
check can race
revocation against a setter. A failed setter is not recorded as an applied value. Co-op off, including switching it
off after use, returns before guest reads/calls (the separately requested read-only debug probe remains separate).
PvP setup on a normal save grants no gameplay capability. A temporary copy can separately grant presentation,
never durable or general temporary-effect writers. The native game still owns ordinary single-player state.

## Temporary local saves

Outside a room, **Temporary save** copies the saved checkpoints and restarts into
that copy. Save in the game first, wait for saving to finish, then press twice.
The same row in the copy leaves the room and restarts with the normal saves.
It never replaces or renames the normal save folder and never copies progress back.
The tab identifies the temporary domain on its own line, alongside the room status:
a refusal never disappears behind the copy banner. Normal progress synchronization is
suspended there until a separately consented progress-return policy is available.
The capability owner refuses durable writers for this domain as well as stopping the
native progress scan. Renderer API 40 combines the signed received terms and membership/pool revisions
with temporary-save status; rules-changed command 9 and copy/return command 10 stay distinct.

In a room on a copy, choose **Accept to see and talk**. Read the named members and compare their fingerprints,
review the signed Room rules, then press again. This permits bodies/gear, names/HUD, chat/notices, hit observations
and a separate duel ledger only where the corresponding feature is implemented and its signed rule allows it.
It is not duel readiness, native damage, inventory permission, travel, shared items, pools, progress in either
direction, a save download or a save upload. Reset pools is unavailable on a copy.

This presence acceptance lasts only on the mounted copy. Entry and return discard both kinds of acceptance;
returning cannot restore an earlier normal-save grant. Leave, revoke, a changed charter (the rules, a
permission, a removal), another room or this player's own session closes presentation for everyone and cancels pending
confirmation; a member that joins, leaves, comes back in another session, is disputed, ignored or removed loses only its
own acceptance (the others keep theirs, and a newcomer shows as waiting until accepted again). Changing the terms back never
revives the old grant. Download consent, a packet and `HOS_COOP_ACCEPT=always` cannot grant copy presence; the explicit local
command is 13, distinct from ordinary Accept4 and copy/return10.

The copy's engine exchanges signed identities and room rules but refuses progress sections, local values,
pool contributions and durable dispatch. Its frame path reuses the read-only play/area gate and classifies the
flag schema once for compatible identity exchange; it never binds or runs the progress scanner or apply path.
Co-op off still returns before guest reads. The normal save and temporary filesystem/restart safeguards are unchanged.

`tests/test_coop_copy_presence.py` exercises the real signed engine, extracted host capability owner and POS
arrival gate. Its deliberately broken copies cover consent leakage, lost revocation and durable grants.
The existing event fixture additionally checks unaccepted chat arrival, isolated scopes and revoked fragments;
the menu fixture checks both two-press flows and copy-specific text in all thirteen translated catalogues
(English fallback until translated). These are game-free tests, not a two-game visual or Windows runtime proof.

Copies stay under the selected user folder's `coop-sessions`, using random local
IDs, an immutable starting copy and a separate working `user/save`. Only local
save data is copied: no room keys, tokens, mods or other user-folder contents.
Save, temporary and cache mounts, existence checks and save backups all use the
selected working root. The mount choice lasts until process exit, never changes
under an open native save handle, and is made before the first game mount.
A successful request closes the old process's save-write gate before releasing
the copy barrier, so a late autosave cannot rewrite the original before exit.
Copy/return restarts suppress inherited automatic room joining and acceptance.
On Linux, the same two-press copy/return action works in a windowless scripted run:
the main thread services the restart request while waiting for the game thread.
Shader preparation still waits for its worker normally and does not enter this menu lifecycle.
The restart forces the pipeline cache to disk, using the same renderer call as ordinary Restart.
The menu fixture compiles that call against the declaration extracted from `vk_draw.h`, and requires `force=true`.

A private one-use restart ticket binds the complete working copy's BLAKE2b-256
digest. `HOS_COOP_PROFILE_TICKET` is internal restart state, not a user setting.
An ordinary start, including after a crash, always selects the normal saves and
keeps interrupted copies for recovery. A bad ticket stops before any save mounts;
start again normally. Failed copying or restarting cannot replace normal saves.
The original and working copy remain on disk; no automatic pruning or import.
New copies refuse at 16 retained sessions, 64 MiB (counting the copies already kept), 4096 entries or an unsupported
path. A refusal says why on the Co-op tab's own line under the room status ("Copy refused: a link, junction or file
with two names is in the save."), and no copy is started. Close the game before removing an unwanted
temporary folder.

Links, junctions, reparse points and multiply-linked files are refused. Windows
uses UTF-8 to wide paths, exclusive file access and non-replacing renames; Linux
uses no-follow file opens, a process lease and non-replacing rename. On both, the
path check refuses a file that has more than one name (an empty one too), so a
write in a temporary copy cannot land in another file; `tests/test_coop_profile.py`
makes a junction (Windows) or symbolic link (Linux) and second names of a file, and
must see all of them refused. This is not a sandbox against another process running
as the same operating-system user.
Local file-locking and durability still need Windows execution.

## Signed checkpoint transfers

The local control bridge's `coop_save` actions exercise this layer without a
whose-save picker. Any member whose verified identity was explicitly accepted
for downloading may offer a locally selected saved slot. Neither role requires
being the maker. Download consent has its own session-bound mask; it cannot
open progress, pools, hits or any other event handler.
Presence acceptance on a temporary copy cannot fill that download mask, and downloading cannot fill the
presence mask. Explicit checkpoint-transfer actions retain their existing separate consent and refusal rules.

On a temporary copy, the save bridge reads the same signed room offer as the Co-op tab: the maker's
fingerprint, the other members' verified identities, the terms and their epoch. The room engine owns
this state and the separate consent scopes; there is no transfer-only identity cache or implied acceptance.
The copy's network tick must continue exchanging identities and rules and publishing that offer even
though progress scanning, sections, pools and durable writers remain closed. Before the offer arrives,
with an unidentified member, or after its terms change, an old download confirmation cannot start a transfer.
Read the new offer and explicitly consent again; see-and-talk acceptance is neither required nor sufficient.

`tests/test_coop_save_copy.py` runs that engine-to-host-publication-to-save-bridge path using an actual
temporary-profile restart ticket and authored checkpoints, then repeats the transfer on a normal profile.
It covers a non-maker's explicit slot approval, exact signed manifest acceptance, stale terms and independent
presentation/progress refusals. A deliberately restored copy-only empty-offer return must fail even when
both identities and the signed charter already exist in the engine. The existing save/profile tests retain
their transport, cancellation, filesystem and mount refusal coverage; these fixtures are not a two-game proof.

The profile boundary normalizes the native mount's separators before Linux filesystem calls,
including when the selected slot is in a temporary copy. Parent components and links remain
invalid export paths; normalization never resolves them into another directory.
`tests/test_coop_export_path.py` compiles both native save-mount entry points and the export barrier,
then checks the signed manifest against the immutable authored snapshot and exercises refusal paths.
Normal saves may be exported read-only; this does not permit returning a copy into them.

Only `progress.sav` and `caption.sav` leave the owner's captured checkpoint.
The owner signature binds both identities and sessions, the room context and
charter epoch, generation, supported game/version, lengths, per-file and package
BLAKE2b-256 hashes, expiry and copy-only/no-return policy. Acceptance and written
receipts are signed too. The recipient accepts the exact manifest hash locally.
An ordinary reliable-event ACK means dispatch only, not verified bytes or a load.

The wire uses inner kinds 18 (352-byte offer), 19 (160-byte control) and 20
(64-byte header plus at most 8192 data bytes), through EVENT16/ACK17.
The package is at most 1 MiB and 128 chunks, with exactly two nonempty files.
There is no archive, decompression, remote path, account file or settings file.
An 8256-byte chunk event uses nine of the existing 1024-byte fragments, each
below the 1046-byte send cap (a 1099-byte datagram) and the 16 KiB assembly cap.

One incoming and one outgoing transfer are allowed. At most two of the eight
event slots belong to saves and at most one data chunk waits for each recipient.
New data waits behind ordinary queued work; the current chunk is not preempted,
so FIFO among surviving events is unchanged. Scoped cancellation/deadlines
retire only that signed manifest's work, never combat or another application.
Save packets and ACKs, including retransmissions and the relay's forwarded copy,
are paced at at most 12 KiB/s per sending process. Transfers are unicast: eight
members do not turn a snapshot into an unbudgeted seven-way broadcast.

The socket thread enqueues bounded bytes. An opt-in disk worker writes exclusive
partial files, checks duplicate bytes and exact chunk geometry, rereads hashes,
flushes and retains the signed manifest, rechecks the live identity and deadlines
after disk I/O, then publishes a new verified folder without replacing an existing one.
A cancelled/partial/expired download has no restart ticket and cannot be mounted.
Inactivity is limited to 15 seconds, total lifetime to 240 seconds. Revocation or
changed identity/session/charter cancels, and a receipt cannot reopen cancelled work.
Disk-write failures leave normal saves untouched. A checksum does not validate the
native save parser against a malicious trusted owner.

One approved disposable checkpoint measured 120572 + 39447 = 160019 bytes:
20 chunks, not a 16 KiB event pretending to hold a whole save. At the conservative
forwarding-inclusive budget, data alone needs more than 26 seconds; headers,
ACKs, receipt delays, loss and competing work add time. This is a size/budget
calculation, not a measured internet rate or an ETA.

## Diagnostic arena readiness and duel ledger

**Without the test switch of [Native duel](#native-duel-test-switch) this build cannot start a fight.** With `HOS_COOP_HITS_TRACE=1`, a joined PvP setup room shows
**Ready for duel**, its signed arena/hearts/rounds/kit summary, and the reason Ready is unavailable.
The second press binds the displayed preview digest and rules epoch; changed terms or sessions disarm it.
It never claims a successful Ready, creates collision, changes native health, or sends combat controls.
Ordinary builds and `HOS_COOP_HITS_TRACE=0` do not show this diagnostic action.

The game-free `coop_duel` engine implements the subsequent Ready/countdown/round protocol, rather than
pretending the existing attack trace is a native hit input. Its only hit input is a trusted receiver observer:
the attack identity contains **no damage amount, actor pointer, file or address**. The observer must establish
activation, allowed kit, contact, range/facing/height, solid cover, native shield/invulnerability and native
pre-clamp quarter-heart damage. A missing observer refuses; an attacker cannot choose the receiver's loss.
No production observer or arena-safety adapter is installed by default: the observer and adapter below run only with the test
switch `HOS_COOP_PVP_NATIVE=1`. The runtime boundary is isolated in `host/coop_duel_menu.c`; a reviewed native binding supplies
these proofs and the session/game-thread dispatch together, without replacing the ledger or enabling a remote amount fallback.

Required signed terms are combat16=1, native model97=1, attack classes19=1 (sword), shield21=0,
hearts31=1..40, rounds34=1/3/5, grace20=250..2000ms, damage18=0..400%, arena37=1,
healing35=0, revive36=0, hazards38=0 and time39=0. Defaults are 10 hearts, best of3, 700ms and 100%.
The kit additionally requires explicit age32, catalog83=1 and mask40=3 (child sword/shield) or12 (adult
sword/shield); other supplied item/magic/count bits must be zero. Legacy normalized-HP rule17 refuses.
Registry defaults are maker settings, never missing-rule permission. Unsupported terms refuse Ready.
These are stable feature IDs, not numeric host-option IDs.

The core terms digest covers the complete canonical signed feature/category list (unknown entries too),
maker identity, both ordered member sessions, a fresh increasing match ID and the canonical arena digest.
Each local context also pins the accepted offer, save/area/kit generations and fresh observed state.
Ready requires all build/copy/kit/spawn/environment/contact/damage/shield capabilities, expires after30s,
and never implies room acceptance. Both explicit Readies start a3s countdown. Losing consent, a participant,
the relay, a capability, safe play, or any pinned generation interrupts and clears **both** Readies.
The native owner must map `menu_or_chat` to pause/menu or chat-input focus, and queue a successful menu Ready
only after closing that menu; neither a chat finishing key nor a menu action may become a sword input.

Hearts are separate in-memory quarter-heart units. Only this receiver's observer changes its hearts; a
peer's status changes only the peer's displayed hearts. Stable attack IDs are consumed even on grace/miss/
stale refusal, independent of EVENT IDs; old IDs never revive after silence. Observation admission is bounded
to32 burst and16/s, with a250ms receiver-clock age bound. Damage scaling has exact fractional carry,
applied once; 0% practice cannot lose hearts. No native health, death, save or inventory setter is called.

A lethal result opens a500ms collection barrier for already-observed simultaneous hits, followed by both
victims' closed final-heart records. Both zero is a draw, no point. Missing closure after2s interrupts,
never awards a network-induced win. Best of1/3/5 means first to1/2/3 wins; ties do not consume a win.
Every next round resets hearts/replay/grace and requires fresh Ready. Scores never enter a save.
`coop_duel_score_text` supplies the receiver-owned round/state, both heart totals and score for presentation.
COMBAT_CONTROL9 has a strict104-byte version1 codec for Ready, victim status/closure and cancellation;
it is game-free only here, not registered by the runtime. Existing HIT8 observations and ATTACK10 remain
unchanged. EVENT ACK is transport delivery, not Ready, a hit or a completed round.

### Private arena descriptor

`HOS_COOP_ARENA_FILE=<local file>` is read only on a diagnostic Ready attempt, only with
`HOS_COOP_HITS_TRACE=1`, after acceptance and temporary-copy checks. A missing/invalid descriptor refuses.
It is never a network-selected path, never downloaded, and no arena file or coordinates ship in the product.
The format is an exact384-byte `LSARENA` file: all integers little-endian, floats IEEE754 binary32.

| Byte offset | Field |
|---|---|
|0|8-byte `LSARENA` plus NUL magic|
|8,10,12|u16 format1, byte length384, authored arena ID1|
|14,15|u8 age0 child/1 adult; vertex count3..16|
|16,20|u32 environment15 (enemy, interaction, recovery and progression fences); authored time policy0|
|24,44|20-byte supported build ID;64-byte NUL-padded local map key|
|108,140|32-byte progression/area-variant digest;32-byte source-save digest|
|172|two sets of four floats: native ground x/y/z and yaw radians,0 facing+z|
|204,208,212|float lower/upper safe y and positive boundary inset|
|216|16 x/z vertex pairs; unused pairs zero|
|344,376|32-byte private survey-evidence digest;8 reserved zero bytes|

Validation rejects nonfinite/out-of-range coordinates, malformed/unsupported versions, absent provenance,
unsupported age/environment/time, wrong map/build/variant, concave/self-crossed/reversed/degenerate boundaries,
spawns outside the inset safe volume, coincident spawns and facing away from the other spawn. The authored
numeric limits are parser bounds, **not** measured reach, safe native distances or certification.
The boundary is one strictly convex clear patch; do not include a hazard/hole and pretend it is excluded.
A byte-valid descriptor does not prove ground, clearance, time policy or native capability.

Survey privately from a disposable Kokiri checkpoint: choose two grounded, connected ends of clear central
ground away from doors, talks, ledges, water, exits and tutorials. Record build/source-save hashes, age,
progression variant, actual map key, sampled ground/facing, the walked inset boundary and clearance evidence.
Do not guess height from a model origin or reuse a child's coordinates for an adult. Load the baseline twice
independently, verify each placement with full-body/ground captures and native fresh-state readings, walk,
turn, guard and swing at both ends, then swap A/B and repeat. Approach every boundary and nearby interaction;
any unexpected actor, load/event, recovery source or unsafe edge disqualifies the descriptor.
Keep coordinates and native identifiers in private survey storage, not source control or public reports.

`tests/test_coop_duel.py` executes these authored synthetic boundaries and both receivers, including broken-copy
negative controls. It is not a game proof of sword reach, cover, native damage, usable kit or safe arena clearance.

## Native combat observations (not playable PvP)

The Room rules page's **Native hit observations** (`coop_hit_events`, signed rule 30, default Off) shares only
committed native life losses. The room must explicitly contain this permission with value 1; a registry default
is not consent. Accepted current member sessions receive HIT 8 through the existing EVENT delivery helper.
COMBAT_CONTROL 9 and ATTACK 10 remain reserved: no duel, projectile, collision adjudicator or remote damage is enabled.
The original save's health, inventory and progression are never changed by receiving an observation.

`HOS_COOP_HITS_TRACE=1` enables a separate local diagnostic trace on the supported game build. It works without a
room and defaults Off. It records native attack setup completion, explicit attack-ID renewal and sensor-off
completion, not a controller press or an animation name. Setup records carry the native instance IDs and power
inputs. Repeated setup can keep the same IDs; a setup record is not a collision and is not automatically a new swing.
An off record reports completion of that native request, not a separately verified physical sensor state.
The held weapon may own the sensor rather than Link; the observer does not guess that attribution.

Life records distinguish the signed **pre-clamp aggregate delta**, the native requested health and the committed
health. A lethal request can exceed the remaining life. Protect hearts can preserve life while the trace still
reports the request. The native aggregate can include several sources: it is not a weapon-versus-Link damage table.
The actual committed loss remains the only amount sent in a version-1 HIT observation; pre-clamp samples stay local.
The life-write hook captures the native request first, then applies the local Damage taken scaler (including
Protect hearts), then offers that scaled value to the optional receiver life policy. The successful compare/exchange
is observed last: its trace retains the original request and its network observation carries only the committed loss.
The damage CAS gives that scaler the full pre-clamp hit, while the healing CAS retains its guarded life delta.
The combined observer fixture checks both overkill paths with the life policy active: the trace keeps the native
request and pre-clamp delta, while the policy and transmitted observation see the scaled committed result.

The local **trace-v2** has independent loss, activation and optional-detail lanes. A loss record includes every
validated successful native life update with a negative pre-clamp delta, a requested reduction or a committed
reduction, including protected and overkill requests. It retains receiver-clock `at_ms`, native request, committed
amount, invocation and owner. Positive updates clamped at maximum health use the optional non-loss lane instead.

An `activation` header preserves **every** validated native setup completion and explicit ID renewal, even repeated
IDs. It carries time, operation, native IDs, owner and slot; `player attribution unknown` is intentional. It is an
activation request, not a new-swing count, proven physical sensor state, sword-owner mapping or contact. Full
`setup` power/multiplier details and sensor-off details are optional. A still player's game can produce unrelated
setup traffic. Match a visible sword swing to its time window without treating all those headers as sword strikes.

Native workers reserve bounded static storage with atomics. They never wait on the room/observer mutex, log,
allocate, send packets or retain a guest pointer. Losses cannot consume activation capacity or vice versa;
optional detail and network queue/lock pressure cannot drop either complete lane. From empty, the independent
rings guarantee **1024 loss/request records and 16384 activation headers outstanding**: for example16 loss
requests/s and256 setup/renewal requests/s for60s without any drain. These are observer loads, not measured
swings/s. Each present drains at most256 per lane; ongoing operation must stay inside the outstanding bounds.
A delayed producer remains pending until published; the consumer never reads an unfinished record.
Optional setup/non-loss/off lanes each keep64 outstanding records and count every additional valid offer as
not kept. Counts are cumulative, exact through the64-bit counter bound; exhaustion is explicit and invalidates
completeness. Any loss/activation overflow is **sticky for this process**, never forgiven by draining or rejoining.
With tracing off there is no trace recording, draining or logging; with observation/sharing/policy all off the
cached gate returns before any clock, guest read, membership scan or lock. No new per-frame hook is installed.

The log prints a versioned enabled/capacity line, then cumulative lane summaries at least once per second of
present-thread progress and on a newly observed critical overflow. Records may drain across multiple presents.
`offered = recorded + not-kept + pending`; `recorded` means printed, not merely reserved. Setup/non-loss/off
`complete no` means optional detail was sampled, **not** that loss/activation evidence was lost.
For a no-loss S13 interval, retain both games' whole logs, the enabled line and matching-time summaries before
and after the swings (allow the final publications/drain to finish):

```text
coop: hit: trace-v2 losses at_ms T offered L recorded L not-kept 0 pending 0 complete yes counters exact
coop: hit: trace-v2 activations at_ms T offered A recorded A not-kept 0 pending 0 complete yes counters exact
coop: hit: trace-v2 setup-details at_ms T offered S recorded K not-kept D pending 0 complete no counters exact
coop: hit: trace-v2 player committed-losses 0 amount 0 at_ms T; native life hook only
```

Letters stand for observed decimal values, not literal expected text; optional detail can also be complete.
Require both critical lanes complete/exact with no pending records after the interval, and no increase in
`player committed-losses` or `amount` across it (zero throughout a fresh no-loss proof). Require visible actual
swings, new activation headers in their windows, a still peer, before/after HUDs and final summaries later than
the last swing; retain the dedicated after-swings captures. This establishes no committed player loss **through
the instrumented native life path in that interval**, not native victim mapping, shield correctness or playable PvP.
An empty loss list, unchanged HUD alone, no warnings, only optional setup lines, a missing/old final summary,
pending records, `complete no` on either critical lane, counter exhaustion or a truncated log is a false pass.
Do not compare cumulative counters across process restarts. Network HIT8 remains separately consented and
bounded by its existing pending/send/transport budgets; its delivery is not a completeness receipt.

`oot_coop_hit_admit` retains the wire-independent receiver admission gate: accepted current session, explicit signed
permission, local and session-bound peer consent, safe context, bounded age/class/amount/rate and replay checks.
A rejected accepted-sender event stays consumed. Its success is **not** proof of contact: the caller still owns the
target, area/round context, native weapon amount, collision/occlusion, shield and grace decisions. No such caller
applies damage here. The optional native life policy remains unbound; this slice installs no life-changing policy.

The planned duel uses normal weapon damage on separate hearts (10 child, 20 adult initially), native shields and
best-of-three rounds, with no native death, healing or real-save writes. Arena clearance, verified spawns, temporary
kit readiness, receiver collision and the duel ledger are separate work. No numeric per-weapon balance table is
shipped by these observations.

The game-free `tests/test_oot_coop_hits.py` executes the production observer and generated hook code on synthetic
memory: native setup/renewal/off, overkill, protected loss, successful/failed CAS, ownership, queue independence,
exact counters, delayed publication, concurrent producers, advertised minute/backlog bounds and overflow.
`--replay-log <retained-v1-log>` reoffers every retained native record without drains; missing old records cannot
be recovered. Synthetic floods additionally inject a real-hook player loss in their middle. Mutation modes must
compile then fail behaviorally, including silent overflow, shared-capacity regressions and disabled tracing.

## Native duel (test switch)

`HOS_COOP_PVP_NATIVE=1` (environment only, off by default; a prototype for testing, not a shipped feature) lets a PvP setup
room hold a **sword duel** between its two players. Off, a Link update costs one cached atomic read and nothing else is
registered. On, a duel still needs everything the diagnostic Ready above needs (signed mode 1, every signed term, both
players accepted, both in a **temporary save copy**, the sword-practice kit verified, a private arena descriptor) plus the
native proofs below. **With this switch the kit is verified by readback only**: the copy's own sword and shield (the
Kokiri Sword and Deku Shield for a child arena, the Master Sword and Hylian Shield for an adult one) must already be owned
and worn as live equipment actors, nothing is given, selected or queued, and so no separate kit consent press is needed
(accepted see-and-talk presence on the copy is enough; a normal save never takes this path). The game's own health,
inventory, flags and saves are never written: there is no native death and the
copy keeps what it had. The only write into the game is a placement of Link at his own arena spawn (the Go-to-friend
controller call, position only; facing stays the player's). The ordinary kit (give and equip through the game's flag queue)
is unchanged without the switch; in a real game its writer never saw the queue read quiet, so `HOS_COOP_PVP_TRACE=1` logs
`coop: kit: trace rings ...` (capacity/pending of every typed container of the game-data manager, once a second for 90 s in a
room), and the kit itself logs a few `coop: kit: trace queue/item ...` lines per setup (what its wait and the equipment links read).

**Why not a native collider.** The other player's body is a passive menu-derived actor with no attack or target sensor, so the
game's own collision never sees it, and its damage path would also take real native life. Every decision is therefore the
receiver's own, made by `host/coop_pvp.c` (game-free) from receiver-owned readings, and the engine's ledger (`coop_duel`)
keeps separate duel hearts:

| Decision | What decides it |
|---|---|
| Activation | The remote body's animation slot plays a slash node (`CutS*`) with its frame inside the window (default frames 3 to 14). One slash is one identity; a new node or a frame that runs back is a new one. The identity is a receiver counter: it never travels and carries no amount. |
| Allowed kit | The remote pose shows the signed kit's sword (Kokiri for a child arena, Master for an adult one) drawn. |
| Contact | Horizontal distance between the remote body as shown (100 ms behind) and this game's own Link, whether the body faces Link, and the height difference. Defaults: reach 1.5 m child / 1.9 m adult, a 60 degree half-cone, 1.0 m of height. Bodies have no collision, so two players can stand on the same spot; closer than the overlap distance (0.3 m) there is no line between them to face along, and the facing test passes (`overlap=0` switches that off). These are **authored numbers, not measured sensor extents**; `HOS_COOP_PVP_TUNE="reach_child=..,reach_adult=..,cone=..,height=..,overlap=..,shield=..,window_lo=..,window_hi=..,fresh=.."` changes them for a run and the log prints what each swing measured. |
| Solid cover | **Not evaluated.** The arena must be open; the descriptor's environment word asserts it and the duel is interrupted when Link leaves the descriptor's boundary. |
| Shield | The guard-front flag of Link's own equipped shield (the game's guard query), counted only when the remote body is in the front arc of Link's own facing (default 90 degrees). The remote body's shield pose never matters. |
| Invulnerability | The two registration counts of Link's own life component (either above 0). |
| Damage | The game's own power for this player's sword: the attack setups of Link and his held sword give a native power and multiplier, whose product is the native quarter hearts one hit takes (one **practice swing** before Ready lets the game read it). The signed damage percent scales it once with the engine's exact carry. An unread power refuses Ready; nothing is guessed. |

An unreadable native proof refuses (an unknown shield or invulnerability reading is a refusal, not a pass). The engine applies its
own consent, context, replay, 250 ms age, rate and grace rules first, so a swing hits at most once and the grace interval follows
the signed value.

**Flow.** Both players accept the PvP room, open the Co-op tab's **Ready for duel** (two presses) or write `!duel ready` to the live
input file, after one practice swing. Ready places Link at his spawn (participant 0, the lower member id, at spawn 0), waits for him
to settle there, then sends the engine's Ready. When both are ready, a 3 s countdown starts and the fight begins; a round ends when
one side's hearts reach 0 (a simultaneous last hit is a draw with no point; a swing this game saw begin before it learned that the round was ending is
still judged during the 500 ms collection barrier, because on a clean link the other player's death can arrive before that swing's frames do); each next round needs a fresh Ready; the match ends
when one side wins the signed best-of. `!duel cancel` stops it. Opening the menu or chat, a cutscene, a map change, leaving the
arena boundary, losing the room or a missing proof interrupts both games with no point for either. COMBAT_CONTROL 9 (the 104-byte
codec of the ledger) carries Ready, each side's own status and cancel through the reliable event helper; a received message
waits for Link's next update so a game-thread hitch cannot age the engine's context. A new match takes the next serial in the
match id (the other game adopts it only when the terms digest it carries is exactly the signed terms' digest under that id; a
running duel is never replaced). The other game's Ready waits (up to 10 s, with a log line) until this player's own Ready has placed
Link: the engine demands every capability, the spawn one included, from the first ready flag on, so adopting a Ready while this
player was still being placed would interrupt both games.

**What a player sees.** The in-game feed shows a line labelled Duel (state, round, your hearts and theirs, the score) on every
change; the Co-op tab's duel panel shows the same text; the game log has one `coop: duel: state ...` line per ledger change and
one `coop: duel: swing ...` line per swing with the distance, angle, height, result and amount. `HOS_COOP_PVP_TRACE=1` adds the
native readings and both bodies twice a second.

**A duel never does nothing silently.** Every refusal is one log line with its reason: `coop: duel: Ready refused: ...` (a room that cannot hold a
duel at all says why in the room's own words: accept the signed terms first, use a temporary save copy, exactly two present accepted players are
required, so a third player in the room refuses a Ready and the line says so; a room whose state is busy this moment (a Ready waits that out for 600 ms, as for the kit) says `The room's state is busy this moment; press Ready again`, never that the terms are not accepted; no signed
terms; no native sword power yet, which a practice swing fixes; an unreadable shield or invulnerability reading; `Link is in the map 'X'
and the arena is in 'Y'` (the descriptor is for one map, and the placement is position only, so a Ready in another map would put Link at the
spawn's coordinates inside that map: it is refused before anything moves; a map change during a duel ends it with no point); `Link cannot be
placed now: an event is playing | a map is loading | Link's controller is not reachable, or flight is on | the game's map, loading or
age flag could not be read`; the placement would not take or did not settle; the terms, the game's state or the map went away while
Link was being placed; a duel already running; an unsupported build), and every control message from the other game that changes
nothing is one line (`a Ready|status|cancel message from member N ... was ignored|is held for up to 10 s|was dropped after 10 s:
<reason>`, at most one a second, with a `(+N more)` count; a message that is not a control message or never reached the queue).
A Ready that finds the copy's sword-practice kit not verified names the condition that failed in the line (`... kit is not verified (the kit's state
is 4, not ready (2): its setup was cancelled when the room or the game changed (a player left or came back, a map change, a load); leave and make a new temporary copy)`,
the temporary capability, the offer, the rules epoch or the save's generation). State 4 is a cancelled setup: when the other player leaves or comes back, when this game
changes map or loads, or when the rules or the save change, each game's kit stays cancelled and does not come back when everyone accepts again (the kit's own rule,
above), so a second duel after any of those needs a new temporary copy in each game (in a two-game run a map change cancelled both games' kits, and a Ready in the
other map was refused for the kit, not for the arena's map); a kit lock that another thread holds for a moment is waited out for up to 600 ms (the time the
PvP update keeps its last good read of the kit) instead of reading as "not verified".
Link and his held sword are named to the power reader from the first update in a room with signed terms, so the practice swing
before Ready counts. Placement asks the game whether Link is safe to move; the menu's flight option reads -1 with the debug tools
off and that is not flight (the same defect once refused every Go to friend).

**The other body must be readable, but not at every update.** The receiver judges a swing only on an update in which it could read the
other player's body as shown (accepted, a pose newer than the limit, the same map, a grant that did not change while it was read).
The contact capability the engine demands lasts 1.5 s after the last such read, so a lock another thread held or a grant that
changed for one update does not end the duel. While the body cannot be read in a duel, `coop: duel: the other player's body is not
readable: <reason> (<n> ms since the last good read; ...)` is one line a second, and `... is readable again after <n> ms` ends it;
an interruption logs `coop: duel: interrupted with: <the facts the engine judged>; the other player's body: <reason>; ...` and
`coop: duel: interrupted, the parts of playing: <the game's flag, whether Link and the map were read, the event and loading flags>`.

**The room's own reads are held too.** The accepted players and the signed terms are read every quarter second through locks the
session thread also takes, from a copy of the room that can be a tick behind the session's, so one read can give nothing without the
room having changed (the fifth real run lost the terms for one refresh and refused a Ready that was placing Link). The last good value
outlives a failed read by 1.5 s; a read that stays failed that long is a loss (the Ready or the duel ends as before), and a changed
rules epoch drops what was held at once. While a duel runs or a Ready is pending, `coop: duel: the room's accepted players|duel terms
could not be read: <reason> (<n> ms since the last good read; ...)` is one line a second and `... can be read again after <n> ms`
ends it; with no duel, no Ready and no placement nothing is said.

**The game's play flag is held too.** The host's flag that the game is being played (`gate()` in `host/oot_coop.c`) goes off when the
game's play clock has not ticked for 2.5 s and on again at the next tick, so a game thread that stalled that long closed it for one
update and ended a round in a real run (the clock took more than 2.5 s to go from one second to the next). The flag outlives that by 1.5 s; an event or a map load is
read at every update and is never held, and a flag that stays off is a pause and ends the duel as before. While a duel runs or a Ready is
pending, `coop: duel: the game's play flag is off: its play clock has not ticked lately (<n> ms since it was last on; ...)` is one line a
second and `... is on again after <n> ms` ends it.

**Not done.** Solid cover and a native ray test; a hit reaction, flinch or knock-back on the victim (the display and the log are the
only feedback); ranged items, spins and jump attacks (slash nodes only); a measured sword reach; Windows and cross-play runs of the
duel; per-sword balance (the damage percent and hearts are the only tuning). Ready places both Links at their spawns.

`tests/test_coop_pvp.py` drives two receivers against each other on synthetic poses and the production engine (Ready, adoption of the
other game's match, countdown, hits, status, round end, best of three, a new match, shield, rear hit, grace, invulnerability, range,
facing, height, kit, missing native proof, window, stale pose, draw, interruption and cancel, wire bounds) with 20 mutation checks;
`tests/test_coop_duel.py` covers the menu hand-over and the switch.

## Player bodies, swords and shields

The maker signs `coop_presence_permissions` (feature99); each player's own display of the other bodies is on by default,
and `coop_players=0` or `HOS_COOP_PLAYERS=0` turns it off locally (co-op itself stays off until it is switched on, and the
maker's signed permissions still decide what may be shown). Add the supported permission values: **1 child bodies, 2 adult bodies,
16 swords and shields**. Thus **3** shows both ages and **19** also shares their equipment. The signed default is0;
absent is off, and unsupported bits refuse the charter. Equipment alone does not permit a body or position.

With the appropriate age permitted, POS sends map, position, facing and up to four animation slots about15 times
a second (one in 116 ms, seven frames, while every other member of the room has said, within the last 3 s, that it stands in another map: those
games show nobody of this map, and the full rate is back as soon as one member's newest place is this map's, has no map, or is
unknown or older than 3 s; no sparser, because the delay below counts the gap between two positions and would stay raised for seconds after a member came into the map). Child and adult bodies use their own locally generated actors; an age change drops old interpolation and
retires the previous body rather than applying its pose to the other age. Same-map accepted players are shown at least 100ms
behind the latest sample (below). Local display off removes animation and gear; the independent signed arrow permission
can still disclose precise positions. Place and health require their own signed bits. Co-op off does no guest work.
Animation phase comes from each native slot's current frame, not its clip duration; the receiver interpolates
that phase and applies it through the native animation setter. A successful node request alone does not prove
visible skeletal motion or full-pose parity.

**A link with jitter and loss.** A body is drawn where its player was a moment ago by that player's own clock, between the two
positions received around that time, so a position that arrives late, or never, is not seen as long as the next one comes
in before the time shown. On a clean link the delay is 100ms and stays there. The receiver notes after each position how old
the newest one got just before it came in (the gap between their stamps, plus how much later it arrived than the earliest of the
last ones did) and keeps the third largest of the last 32: a position lost or late now and then does not raise it, jitter does.
The delay moves toward that figure less 30ms, no lower than 100ms and no higher than 250ms, at most 300ms a second up and 20ms
a second down, so the body does not visibly jump or change its speed, and starts again from 100ms with the poses (a new session,
a silence of three seconds, a change of age). Past the newest position anyway, the body carries on at the speed of its last two for
at most 100ms and then holds, only in one map and age and only from two positions at most 200ms apart. A Wi-Fi of 80ms
(plus or minus 40ms) with 2 percent loss no longer leaves bodies standing still (a sixth of the frames did with a fixed delay),
and a bad link of 150ms (plus or minus 80ms) with 5 percent loss keeps the body moving at the price of a delay of about
170ms instead of 100ms. `tests/test_coop_players_link.py` runs both through the real code and an independent model of the rule.

**Smooth movement.** The place worked out above is what the body *should* be at; a game draws it on its own frames, which come 22 to over 40 ms apart
at 28 frames a second while the ground, the camera and this player's own Link move one even step a frame, so a body that is placed where the clock says
is drawn 0.7 to 1.5 steps a frame: "jittering a little". Three small machines from daurosk's co-op (`host/coop_follow.[ch]`, translated from
`coop_follow.h` and `coop_snap.h`; the credits are at the end of this file) take each frame's place and heading to the game frame's **even time** (the
time goes on by the mean frame time and pulls a tenth of its distance to the clock each frame, a frame far off starts it from the clock again), follow it
with the speed of the two poses it was worked out from fed forward (the velocity smoothed over 60 ms, never past the place followed by more than 2 cm
while moving, exactly there and held exactly still when the other player stops, so a standing body does not twitch), follow the heading the same way,
and ease a jump of 0.75 to 20 m in the place (a pose that comes after a long gap; a body the game made a metre from where
its player is) over at least a quarter second, so no drawn frame steps past 0.75 m at 20 frames a second or more; a jump of 20 m or more is a warp and
is drawn at once. The adaptive delay above is kept (daurosk's is a fixed 100 ms); `coop_players_show_info` now also says how fast the place moves there
(`CoopPlaceInfo.vel`: the slope of the two poses, none when it is held at a pose or the slope is more than a run, a roll or a horse could do, 60 m/s), and
`coop_players_follow` is the one call the body adapter makes. Nothing is added to the wire and nothing is written but the place and heading the body was
already given. With `HOS_COOP_TRACE=1` the log says `coop: puppet: member N steps: ... uneven ...` every 5 s (how uneven the steps of a moving body are:
0 for a steady run, 0.5 for a 0.5x/1.5x wobble), `still: ...` for a standing body (frames drawn exactly still), `target jump ...` for every eased jump and
`snap ...` for a step of the body past 0.75 m that the game read back; the pose trace's DRAWN record is the place written. While the other player's game
plays an event (the POS flag EVENT, [While a player is in a cutscene](#while-a-player-is-in-a-cutscene)) the place says so (`CoopPlaceInfo.held`: at a held pose,
going from one, or going on from the first pose after the event's last one for the gap that follows it, whichever pose is the newest), and `coop_players_follow` is
told (`held`): the follower and the turner stand aside, nothing is eased, and the body is drawn exactly where the poses say. The end of an event is not eased a
second time: the poses' own sweep from the last held pose to the new place (at most half a second) is the movement, so a scene that moved the player 40 m is that
sweep, not a glide of 2.7 s at 15 m/s, which is what the ease of 0.75 to 20 m made of each step of it (a step of 4.4 m a frame is past 0.75 m and under 20 m); the
poses after the gap that follows the event are followed afresh from where the body is, with no jump. `tests/test_coop_follow.py` runs the machines with daurosk's cases and 65 deliberately broken copies; it is
game-free: how the body looks in a pair of real games is measured with the pose trace (the coop-play runner's `jank` detector), and
`HOS_COOP_FOLLOW=0` draws a body at the place as it is worked out (a diagnostic, so one build gives both sides of a before/after trace).

The version3 POS payload adds seven bytes after the animation slots: sword, shield and drawn-state bytes,
then little-endian u16 health and maximum health in quarter hearts (both0 means unknown).
Sword IDs are0 none,1 Kokiri,2 Master,3 Biggoron's and4 Giant's Knife; shield IDs are0 none,1 Deku,2 Hylian and3 Mirror.
Drawn-state bit0 is the sword, bit1 the shield; higher bits refuse the packet. Unknown or age-incompatible equipment
draws nothing and removes the previous piece; a peer never chooses an actor name, pointer or file.
The native reader follows live equipment handles and reads lasting hand state, not a transient request byte.
The receiver requests only its own supported local assets, waits for the matching live piece, then changes hand state.
Swords and shields are cosmetic: they grant no inventory, collision, shield protection or damage.
Both games must use this POS version; version2 poses are refused rather than guessed.

POS version4 (the version now sent) ends with three more bytes, the worn **tunic** (0 none, 1 Kokiri, 2 Goron, 3 Zora),
**boots** (0 ordinary, 1 iron, 2 hover) and child **mask** (0 none, 1 Keaton, 2 Skull, 3 Spooky, 4 Bunny Hood, 5 Goron,
6 Zora, 7 Gerudo, 8 Truth), read from the player's own game data (`PlayerStatus.EquipArmor`, `EquipBoot`,
`EquipHeadArmor`). They are disclosed under the same equipment bit as swords and shields (the room rule's "gear", 16), fitted to
the age (the adult's tunics and boots, the child's masks; anything else is sent as 0), and are only numbers: a number this
build does not know draws nothing, and no name or file ever comes from the wire. Versions3 and4 refuse each other.

The receiver draws them on the body, within the same equipment permission: for each part it asks the body's equipment user for the
game's own piece of that number, by the equipment kind the game names for it (the kind-name table of the game's image: the tunic is
`ArmorUpper`, kind 8; the boots `ArmorLower`, 9; the mask `ArmorHead`, 7), as it asks for a sword or shield. The Goron and Zora
tunics, iron and hover boots and the eight masks are pieces; the Kokiri tunic is the body's own, as the game's own "no tunic" is
that very name, so it is drawn by removing any piece. A part that changes or goes is removed first, through the game's removal
of the piece in its armour link (the game's own routine for it), and the new piece is asked for on a later frame; a request not seen to
be worn is repeated no sooner than every 2 s, and given up after four. Only pieces this adapter asks for are ever removed: another piece the game gave the
body (a default head) stays. Nothing is drawn for an age that does not wear it (a child's Goron tunic, an adult's mask), for a number
this build does not know, or without the equipment permission. `HOS_COOP_PLAYERS_OUTFIT=0` draws none (a diagnostic);
`HOS_COOP_EQUIP_PROBE=1` with `HOS_COOP_TRACE=1` logs what a game's equipment user holds, per kind, hand slot and armour link.

Receive-time admission captures a ticket from the central gameplay owner. Before any creation, placement or
animation call, the body writer checks that ticket again under the owner's lock. Leaving, identity/rules/save/area
changes and revocation invalidate old work, even if the same terms are later accepted again. Cleanup only retires
this adapter's existing actors; another actor occupying a reused address is never deleted or moved. Registration
refuses a second body writer. Request storage is allocated only at the first authorized body effect.

**Stalls retain existing bodies for up to ten seconds**, using the single `COOP_PLAYERS_GRACE_MS` deadline.
An old peer pose becomes retain-only after three seconds: it cannot create a new body, move the retained body
or extrapolate motion. The native play clock still closes progress/travel after 2.5 seconds without a tick,
but body presentation alone retains its existing authorized actors until the ten-second deadline. A missing
own-pose update stops POS updates instead of falsely announcing a map exit; peers apply the same last-pose
deadline. The player sees the same body at its last known place, not a predicted position or a new stand-in.

Real load/transition/title/save changes, a missing player, Leave, changed member/session, signed rules,
presence permission or consent still retire the body at the next game update that can execute. Copy and Return
still revoke the prior save's permissions. Retain-only updates recheck the current owner ticket; the grace is
not permission to show anything new and cannot carry revoked consent through a stall.

After a liveness timeout removes a live body, a fresh permitted pose/play state can request it again immediately;
construction itself remains asynchronous. The two-second backoff remains for refused/failed/cancelled creation,
unexpected actor loss and real context/permission removals. A native play-counter jump greater than five is still
treated as a possible save load: a stall alone is not enough evidence to waive that safety check.

`tests/test_coop_presence_grace.py` exercises the actual native clock gate, pose policy, body adapter and owner
on synthetic game memory, including three/nine/eleven-second gaps, immediate semantic revocation during grace,
no new body from held data, zero-delay timeout recovery and preserved creation-failure backoff. These are
game-free checks; a real freeze/slow-window observation remains separate evidence.

The native adapter is build-guarded and range-checks guest pointers. Missing animation/equipment components,
excessive slot counts, malformed strings, non-finite poses and stale actor or equipment-holder generations are refused
or left untouched. Loading, title screens and events of this game's own do not create or move a body (the bodies of the others stay where
they were while this game plays an event). This is not full skeletal-pose
replication, masks, boots, tunic colours, other held items, companions, mounts, shared enemies or PvP.
The receiver's clock offset saturates at the signed-integer limit rather than overflowing on a peer timestamp.

### While a player is in a cutscene

A cutscene plays only in the game that triggered it: every other player goes on playing, and nobody is pulled into the scene. The same goes
for a conversation, and for the short event a map change plays on arrival: they are all one thing to co-op, an **event** the game's event
manager is playing. What the others see of a player in an event is a small label over that player's body, and the body standing where
the scene began until it ends.

**What is sent.** While this game's event plays, Link's own place is not read (the scene moves him). The game sends the last place and
animation it read before the event instead, with the flag `COOP_POS_EVENT` (16, `host/coop_proto.h`): the same message as every pose, the
counter and the clock moving on, the place, the facing and the animation slots exactly those of that last read. It is held only when that
read was made in the update just before the event began, no more than 500 ms before it (`COOP_PLAYERS_EVENT_START_MS`, the bound the overlay already
uses for this game's own place being current: Link is read at every frame, so an older read means a stall, or a load or a stop in between), and
in the map the game is still in. Otherwise nothing is sent for that event, as before, and that includes an event that starts a moment after
a load (its first update has no read before it) and a game with no event manager to ask, which is not a cutscene.

**The rate.** The first message of the event goes at once (but not within 66 ms of the last one), then one every 500 ms
(`COOP_PLAYERS_EVENT_MS`: under the 3 s after which a pose is stale, and not the full rate, since a held pose says the same thing again). At the
event's end the first ordinary message has the flag clear and goes at once too, with the new place; the usual rate follows.

**Consent.** The held pose goes through the same filter as every other (`place_hidden` in `host/oot_coop_players.c`): the permissions
decide what it carries, and the flag is a part of the place. Where no place is disclosed (this player's own display switch is off and the
maker did not allow arrows) the flag is dropped with it, and the game sends its usual slow message, its map and play state every 2 s, during the event as at any other
time. A message with the flag also has to carry a place: the sender never makes one without, and the parser refuses one. Chat and notices
are not changed by any of this.

**What the others see.** The body stays where it was when the scene began, in the animation frame it had, and is not carried on past it: the
receiver does not extrapolate from a held pose or from the pose before it, nothing moves between two identical poses, and the animation frame
is set again every update, so the actor's own animation cannot run on in between. The poses of an event are 500 ms apart, which says nothing
about the link, so they do not enter the delay the receiver keeps to (`COOP_PLAYERS_BEHIND_MS`); the delay stays where it was. After the
player's poses have carried the flag for two seconds on the receiver's clock (`COOP_PLAYERS_EVENT_LABEL_MS`) the body wears a label,
**in a cutscene** in the game's language (the Insert menu's translations: the one text of the overlay that is translated; names stay as
they are), under the name box, or alone where there is no name (the maker's names rule is off). It needs the Friend labels
setting to be Names or Names and arrows, and a body shown in the receiver's map: a member in another map, an old pose, a member that is not
accepted or a body this game has not made yet has no label. The two seconds of waiting are so that the event a map change plays before the load, which
lasts about 1.2 s in the world at the game's own speed (measured in a two-game hold), never flashes one. This game's own event hides every mark after half a second, as before (its own place is then no longer current).

**The end.** The first pose without the flag takes the label off at once and the body follows the player again. The body goes to the place the
player is at now, between the last held pose and that one, as it would across a gap of a lost pose: if the scene moved Link far, that is
one step of what it moved, over at most half a second, and never a step past the new place (a pose that is not held after a held one is a
new place, not a speed to carry on at). The delay is as it was before the event. The follower of [smooth movement](#player-bodies-swords-and-shields) is told
that the place is a held pose's from the last held pose to the new place and for the gap after it, and stands aside: the sweep is the movement, it is not eased
again, and the poses after that gap are followed afresh from where the body is.

**Co-op version.** The flag is why the co-op version is 5 (r22): r21 and r22 refuse each other ([Co-op version](#co-op-version)).

**What the checks cover and what they do not.** `tests/test_coop_players.py` (with `tests/oot_coop_players_test.c`) runs the sender on a fake
game (the cadence, the immediate change at both ends, the frozen place and animation, the bound, the map, the stop and the missing event manager, and
the consent for every permission), the receiver (still place and frame, no extrapolation, the delay, the end without overshoot, and the follower told that
the event runs: `event_follow`, which also fails when the body is eased on its way out of an event of 12 m or 40 m) and the overlay
snapshot (the second, the pose that ends it, names off, arrows, the other map, the old pose, the member not accepted, the body not made yet);
`tests/coop_players_link_test.c` (with `tests/test_coop_players_link.py`) the place's `held` for every way a place is worked out and the body drawn through `coop_players_follow` with it;
`tests/coop_proto_test.c` and `tests/test_coop_relay.py` with `tests/coop_vectors.txt` the flag's wire rules; `tests/test_coop_hud_renderer.py`
the label as drawn (the localized text, the name unchanged, its place and bounds); `tests/test_menu_i18n.py` its translation in every table. None of
them shows what the label looks like or how the puppet's pose looks while it holds; that needs two games.

### The pose trace (a test switch)

`HOS_COOP_POSE_TRACE=<file>` (environment only, no menu row or option) writes a bounded binary trace of how smoothly the other
players' bodies move, for the coop-play runner's jank detector. At every update of Link in play it records where this game's Link
is (LOCAL), every position message this game sends (SENT) and receives (RX, the refused ones too, with their counter), and for
each body it shows the place it was drawn at (DRAWN) with the two received poses that place was interpolated between (or the newest one,
held or carried on), the time shown (the delay behind the newest message follows from it) and the clock offset the receiver tracked, and where the actor stood before this placement. `1`, `on`, `true` or `yes`
write `coop_pose_trace.bin` in the current folder; `0`, `off`, `false` or `no` (or nothing) switch it off, which is the default
and costs a game one test of a flag, nothing else. The file is made at the first update in play with co-op on, not before, so a game
with co-op off, or at the title screen, makes none; a path that cannot be written is said once in the log and the game
goes on. It stops, with a closing record, at 48 MiB. Times are the game's own clock in milliseconds (the one the interpolation
reads); on two games of one PC that is one clock. The format is listed in `tests/test_coop_pose_trace.py`; the trace changes no
decision of the game, sends nothing and reads nothing the bodies do not already read.

`nx2/coop_players_assets.py` generates separate child and adult actor packs and registration/resource tables during the normal build,
only from that player's own game. No model, animation, extracted allocation value or table ships in the repository
or over the network. Generated output under `coop-players/romfs` is private game data and must never be distributed.
With local display on, animation is enabled automatically when these assets are available. They are indexed once, at
start, and only if the game starts with co-op on (`coop=1` or `HOS_COOP=1`) or the display was asked for (`coop_players=1`
or `HOS_COOP_PLAYERS=1`): a player who never turns co-op on gets no index and no log line, and a mod replacing one of the
files changes nothing for them. A run that starts with co-op off and has it switched on from the menu shows standing
bodies of the right age until the next start, and the log says why. The shared filename contract is
`host/coop_players_assets.h`: the actor packs, private animation graphs, ActorInfo, GameActorInfo and the
resource size table. Its rows have the form `COOP_PLAYER_ASSET(kind, id, path)`. Every `actor` row generates the named
`CoopPuppet_<id>` from that age's local source actors, paired with an `animation` row named `<id>_animation`.
Both generator and loader consume every listed output; another age needs both rows, not a second age list or a
literal file count. The generator resolves each versioned table name from the source RomFS and checks its output
against that contract before writing. The loader requires each exact indexed output to be a nonempty file;
another table version, a directory, or unrelated files cannot fill a missing slot.
Unrelated extra files do not change readiness. User mods still win; replacing a generated file disables animated
actors with a clear log line. Missing output falls back to standing menu models **of the correct age** and says so
once at startup, never silently showing a child for an adult. These are not walking/full-pose substitutes.
The generated files are a set, served whole or not at all: the generated ActorInfo and GameActorInfo are larger than the
game's, and the game drops a file larger than its entry in the resource size table, so the generated size table (with
their entries raised) has to come with them. A mod that replaces the size table (a randomizer seed always does) gets the
generated table's entries merged into its own, each file the larger of the two entries (the way the button prompts' entries
are merged into it, `host/prompts.c`; the mod's own larger entries stay, and the prompts' entries go in on top, so one table
is served). The log says `the generated files' sizes merged into the mod's resource size table (N entries raised or added)`,
the set is served whole and the other players animate beside the seed. When a mod replaces any other one of the files, the
table cannot take the merge (not a size table as the game's, unreadable, or `cache/prompts` not writable), or one is
missing, none of them is served, the log says why and `the generated files are left out (N of them)`, the other players
stand, and the mod's own files are used as they are. Served beside a mod's size table whose entries are the game's, the
generated tables were dropped by the game and it aborted at start (`nn::diag::detail::AbortImpl`).
The generated actors retain the passive menu equipment user and its local bindings, not the world player's
pouch-driven equipment updater. Missing equipment or blackboard inheritance refuses generation before output is written.

The private graph binds the primary locomotion slot to its source's existing full-body mask. The original graph
binds that slot only to the lower body; the passive menu-derived actor has no native player controller to complete
the upper-body pose. Other partial slots, commands and clips remain unchanged. This supplies a full-body base pose
for standing and movement, not full controller-driven upper-body, face, fingers, IK or equipment parity. The source
graph is never changed, and the generated graph has its own resource name so it cannot alter the local player.

Each age requires its own generated graph as well as its actor pack: two actor/animation pairs and three shared
tables. The full-body binding is checked from that age's local source, never copied from the other age.
Authored generation and loader checks cover both ages; adult standing, walking and equipment composition still
require separate game evidence and are not established by the child pose proof.

`tests/test_coop_players_assets.py --cc gcc` runs authored generation through the unchanged production loader over
real temporary directories (native Win32 file calls on Windows, the production POSIX file calls on Linux).
`--mods-revision COMMIT` selects that commit's `host/mods.c` without altering it; `--mods-source PATH` selects a saved
source file. The generator can independently be selected with `LONGSHOT_COOP_ASSETS_SOURCE`.
For a built copy, `--asset-folder GAME/coop-players/romfs --romfs GAME/romfs` instead checks the exact generated
filename set and loader readiness read-only, with user mods isolated out. It reads no game asset contents and
starts no game. These checks cover the asset boundary, not animation quality in play.

| Setting | Default | Meaning |
|---|---|---|
| `coop_presence_permissions` |0|Maker-signed mask: 1 child, 2 adult, 4 health, 8 arrows, 16 sword/shield, 64 place. Add wanted bits; other bits refuse.|
| `coop_players` / `HOS_COOP_PLAYERS` |1 (on)|Local body display, animation when assets exist, and precise pose sending; `0` turns it off. Environment overrides the saved setting.|
| `HOS_COOP_PLAYERS_ANIM` |automatic|Diagnostic override: 0/off/false disables animation; 1 requests it but still requires generated assets. Only four bounded slots are replayed.|
| `HOS_COOP_PLAYERS_ACTOR` |unset|Local diagnostic `child[,adult]` actor names, never a packet value. Custom actors animate only with explicit `HOS_COOP_PLAYERS_ANIM=1`.|
| `HOS_COOP_EQUIP_PROBE` |unset|Diagnostic, with `HOS_COOP_TRACE=1`: logs what this game's Link and each body's equipment user hold, per kind, hand slot and armour link, whenever it changes.|
| `HOS_COOP_PLAYERS_OUTFIT` |on|Diagnostic: 0/off/false draws no tunic, boots or mask on the bodies (swords and shields as usual).|
| `HOS_COOP_FOLLOW` |on|Diagnostic for before/after traces: 0/off/false draws a body at the place as it is worked out each frame, as before the smooth-movement machines ([smooth movement](#player-bodies-swords-and-shields)); the `steps:` log line still reads what is drawn, so the numbers compare.|
| `HOS_COOP_PLAYERS_TEST` |unset|Diagnostic position feed for member8; it still needs that member's accepted presentation ticket, never synthetic consent.|
| `HOS_COOP_TRACE` |0|Existing bounded position, creation, deletion and animation diagnostics.|
| `HOS_COOP_POSE_TRACE` |unset|Test-only: the file a bounded binary trace of Link, the poses sent and received and each body's drawn place is written to ([the pose trace](#the-pose-trace-a-test-switch)). Off costs one flag test.|

A room-secret holder can still spoof another accepted member's ephemeral pose or delay/replay positions. Signed
membership and receiver context limit who may cause cosmetic effects; they do not prove an invited client is honest.
No pose authorizes a saved change or a hit. The game-free fixtures exercise codec bounds, native lifetime, admission,
revocation, missing components and private asset generation. Current-head two-game body/pose quality remains a
separate required proof before readiness.

Interpolation clamps its weight, normalizes received rotations and keeps finite animation frames finite even at
the floating-point limits. A refused request-storage allocation is retained for this start, not retried every frame.

## Finding your friends

The Co-op tab's **Friend labels** is your own display choice: **Off**, **Names** (the default), or **Names and arrows**.
It is saved as `coop_labels=0`, `1`, or `2` in `longshot_options.ini` and changes immediately; there is no environment
override or restart. Names also require the maker's signed `coop_names=1` (rule72, default1; absent is off), a fresh
accepted same-map pose, and a body actually shown locally. Turning labels off stops the overlay and its camera
observations; it does not change the room's disclosure permissions or another player's choice.

Rule99's independent bits are **4 health**, **8 direction arrows**, and **64 place in the friend list**.
For child bodies and all three together the maker sets `coop_presence_permissions=77`, then everyone accepts the new
terms. No bit is inferred from another one. Arrows point to a same-map friend outside the picture or behind the camera;
a friend directly behind gets a bottom-edge arrow. Friends elsewhere have no arrow. Labels and arrows use the
submitted scene camera and the actual cropped destination rectangle, not a guessed camera or live replay memory.
They are navigation aids, not line-of-sight or wall-occlusion checks.

Accepted friends have a second list line with their map and health in hearts, including quarter hearts. Known map
names reuse the existing game destination vocabulary; a map without a matching label is **Other area**.
Missing, stale (three seconds), away, private or unreadable values say **Place unknown** or **Hearts: unknown**,
never zero. A freshly reported zero really is zero; a zero maximum means unknown. The list scrolls with the menu's
wheel when it does not fit, and with the keys and a controller when the last row is selected (see the Co-op tab, above). The
original membership names and key fingerprints remain available for deciding whom
to accept; unaccepted members get none of this new gameplay information.

POS payload version3 has one definition in `host/coop_proto.h`: after animation slots come three gear bytes,
then two little-endian u16 values, health and maximum, in quarter hearts, bounded to160. Unknown is0/0.
Version2 and version3 refuse each other, never reinterpret a payload. Matching builds are required; the member's
Co-op line says **Different build; body not shown.**, and the log explains it once per accepted peer session.
The relay still forwards encrypted bytes without parsing them. POS now snapshots only locally accepted recipient
sessions as unicasts and rechecks each before sending; revoke/reaccept cancels already queued poses.
The receiver independently checks its own current acceptance and presentation generation as before.
This is not recipient-private encryption: everyone who holds the room secret can decrypt traffic they obtain.

`tests/test_coop_hud.py`, `test_coop_hud_renderer.py`, `test_coop_overlay_camera.py`, `test_coop_players.py`, `test_coop_players_link.py` and
`test_coop_pos_privacy.py` exercise the bounded codecs, privacy masks, stale/unknown health, accepted snapshots,
front/behind-camera projection, all four edges at16:9 and21:9, text bounds and the off path without a game.
Current-build two-game pictures, physical controls, Windows and multi-player readability still need playtest evidence.


## Go to friend

In the Co-op tab, choose **Go to friend**, select an accepted friend with Left/Right, and press Enter/A twice.
The maker must enable **Go to friend** (`coop_warp=1`, signed rule64, default0) in Room rules and everybody must
accept the changed terms. This does not pull another player or change anybody's age, equipment or inventory.
A newcomer who waits to be accepted (silent for its first seconds, not identified, or identified and not yet accepted) does
not stop it: the row and the journey stand on the room's terms you accepted and on the friend you chose, not on the
whole offer, so you can still travel to a friend you accepted, and a newcomer arriving or being accepted, another member
leaving, or the maker admitting someone to the pools between the two presses or during a journey changes nothing for it. The
friend's own leave or new game, and a change of the rules, a permission, the key that signs them or the save, still end it.
This action is only available on normal saves. See-and-talk consent on a copy never authorizes travel.
It uses the precise position already shared by the accepted presence feature and the friend's local body-display
choice; it does not enable extra position disclosure. Both builds must support the same pose format.

The supported arrival maps are **Kokiri Forest and Hyrule Field**, in your own age's variant. Other maps,
dungeons, boss rooms, arenas and unknown/story variants refuse before travel: arbitrary streamed-room placement and
their entrance/progression safety are not established. No age is silently changed. A stale position (3 seconds),
title screen, event, missing controller, loading, another journey or disabled/missing permission gives a readable
reason in the tab. The help panel wraps the complete reason even when the status preview is short.

In the same map, only placement is requested. Across maps, Link's verified game-thread movement hook requests the
game's own map-change event once and waits for the loaded entrance. The new map then plays its own arrival event
(it starts a few hundred milliseconds after the map is current, puts Link back at the entrance and plays about 0.6 s,
and a placement made before it ends is undone by it): Go to friend waits for that event to start and end, then for
0.75 s of quiet, then for a new position from the friend, and only then places Link beside the friend through the
character controller. A map that starts no arrival event within 4 s is not waited for longer. Event acceptance is
not arrival: a local position read 0.2 s after each placement checks whether Link stayed near the requested point.
If the game moved him away the placement is repeated from a fresh position, at most three in all, and then the tab
says the position was not kept. It never follows a friend automatically into another map.

Cancellation before the native map change says **“Travel cancelled, you stayed.”** After acceptance it says
**“Travel cancelled after the map had started loading: you are at its entrance.”** This includes a friend leaving
or changing map, revoked acceptance, changed rules, a new save and timeout. There is no rollback journey and no
late placement from cancelled work. The native map change, once accepted, still finishes at its own entrance.
Use the game's own exits, or choose Go to friend again once the target is fresh and you can move safely.
Local experimental teleport event/starter overrides refuse this action instead of altering its native request.

The single travel writer uses the gameplay owner's temporary capability. Its ticket is bound to the room session, the terms,
this save, the capability and its friend's own binding: it survives an area boundary (a journey crosses one), a newcomer, the
whole offer's acceptance and another member's leave; changes to consent, room/session, rules, save, capabilities or the
friend's binding retire it permanently, even if the same terms are immediately accepted again.
Other writers' tickets still expire on every area generation.
No network packet requests travel or chooses a native entrance, event, actor or memory address.
An accepted secret holder can still lie about a pose: invite trusted friends. A valid coordinate is not proof of
safe ground; collision, environmental hazards and the current-head first arrival remain two-game proof requirements.

`tests/test_oot_coop_warp.py` runs the real state machine, POS store, ownership boundary and native helper fixtures.
It includes all refusal gates, each cancellation phase, stale/moved targets, same-map placement, first cross-map
arrival and deliberately broken copies. The menu fixture exercises the two presses and changed-identity/terms
fences. These are game-free checks, not evidence of a running two-player journey.

## Shared day and night

Each game keeps its own clock, and a game's clock stands in the pause menu and for a second or two at every load, so two players
drift apart by hours within minutes. With rule 57 on, players who are in the **same map** follow the **furthest-ahead** clock.

The maker enables **Shared day and night** in Room rules (`coop_clock=1`, signed rule57, kind13; default0; an absent rule is off) and
everybody accepts the changed terms. Each player may opt out locally: `coop_clock_follow=0` in the options file, or
`HOS_COOP_CLOCK_FOLLOW=0` (the environment wins), read again every five seconds; then this game neither follows nor leads, sends
nothing and applies nothing. There is no menu row for the opt-out. The time of day goes into the save, so the clock writer is a
durable writer: only on a normal save accepted in full (never on a temporary copy), through the gameplay owner's CLOCK slot.

**Co-op version 3 (r20).** The clock adds message kind 13 and room rule 57, which a build before it cannot read, so it raises the co-op
version ([Co-op version](#co-op-version)): a game of version 2 (r19) and one of version 3 refuse each other, in words, as the older and the
newer, and nothing, kind 13 and a charter that carries rule 57 included, crosses between them. Two games of version 3 talk as before; a
room whose maker never signs the rule never sends a CLOCK message.

How it works (`host/coop_clock.h` has the numbers):

- Each game keeps an unwrapped total `T` of the game seconds its clock has moved forward (the day word is kept mod 8, so day 0 after
  day 7 is a day on; a set to an earlier hour that the game counts a day for adds what running across midnight would have added). A
  load, a change of map or a pause is a break in the readings, not a step. A step of more than 36 game hours in one reading is no
  clock: it is counted and never added.
- About once a second, and at once after a step of more than ten game minutes or a change of flags or map, a game sends kind13 to the
  members its player accepted: `T`, the time of day, the day, whether its clock is running and whether an event plays, and the
  map's name (the text POS carries; at most 47 printable bytes). Nothing is sent for five seconds after a load or a map change.
- A game follows only accepted members in the same map heard within three seconds, whose clock runs (their total grew between their
  last two messages) and who are in no event, and only when its own clock has been seen to run for two seconds, no event plays
  here, nothing was loaded or changed in the last five seconds and no set was made in the last five. When the highest total among
  them, carried on at 120 game seconds a second by the age of its message, is more than 600 game seconds (five real seconds) above
  its own, the game sets its clock to that member's time of day (carried on the same way) once, through the game's own setter
  (the Debug tab's hour row calls it), and **adopts** the member's total: it never adds the distance moved, which would make two
  games whose totals started apart pass a day between them. A game that is ahead is never touched; nobody is set backward; at the
  first meeting the player whose run has lived longer wins, which costs the other at most one counted day. When the two times of
  day already agree to ten minutes, the total is adopted without a set.
- **The join.** Totals only say who has lived longer: two games that start together have totals within the five seconds whatever their
  skies, and the rule above alone would leave their skies half a day apart (a pair that did exactly that stood eleven game hours apart for
  a hundred seconds). So the first time a game meets a member that counts (the same map, its clock running, no event, under the same
  guards as any set: not while loading, changing map, in an event or before its own clock has been seen to run) after the layer was
  switched on, it decides **once** whose hour is the room's: the highest total among itself and the members that count, totals within
  ten game minutes of the highest being the same, and among the same the **room's maker** (the lowest member id if the maker is not
  among them). I chose the highest total because that is the clock that has run longest and the one the rule above would have followed;
  and the maker for a tie because every game can tell who made the room, so every game picks the same one and nobody follows anybody
  who follows them. If the room's hour is another member's, this game moves its clock to that member's time of day the shortest way
  **forward**, at most 24 game hours (a set to an earlier hour counts a day), whatever the totals say; its total afterwards is the
  member's or its own, whichever is higher, so a set never lowers a total and nobody is set back by another's join. If the room's hour
  is this game's, nothing is set: the others follow it. A game that is already ahead, a game with the layer off (the rule not signed,
  or `coop_clock_follow=0`), a game alone in its map, and a game still loading or in an event set nothing at a join, and one that
  waits is asked when it can. The layer starting again (a room left and entered, a rule accepted again) is a join of its own, and a
  join makes at most one set; afterwards only the rule above applies. The set is logged by the same line as any other
  (`member N is ahead: this game's clock is set to ...`).
- A set must be seen to take (the clock moved by what was asked within three seconds); one that did not take is counted, logged
  and not tried again until the next load. A moment in which the gameplay owner is busy is tried again, not counted as a refusal.
- A total that grew faster than any clock can between two messages of one member and is above everything else this game knows is
  refused and counted (`refused`); a message older than the last taken from that member in that session is dropped; a
  forged total can still move the clocks of the players who accepted its sender, at most once in five seconds, to a time of day:
  invite trusted friends.

**Cutscene-fixed hours spread like a song in this version.** A Sun's Song, a night's sleep and a cutscene that sets a fixed hour
(the opening's, a field's, the Door of Time's) all come from the same game routine and nothing separates them yet, so each is a
big step forward that every same-map player behind follows. The rule's help text says so. Telling a song from a cutscene needs the
game's own time-set event (a later version).

Log lines (`coop: clock: ...`): on/off, `is set to HH:MM`, `the set took`, `a set did not take`, `refused a set`, a total refused,
`a clock jump that no time set of the game named`, and with `HOS_COOP_TRACE=1` a status line every ten seconds (total, time,
running, who leads by how much). Tests: `tests/test_coop_clock.py` (the engine, two and three games over a delayed link, random
worlds, 71 broken copies), `tests/test_coop_clock_game.py` (the game side against a synthetic guest memory, 27 broken copies, and
the hooks), `tests/fuzz/fuzz_clock.c` (the message and the engine). Not yet shown by a game-free test: that a set does not make
the area's objects again (open question), what a cutscene does to the clock, and any run on Windows.

## Chat and notices

The maker enables **Room chat** in Room rules (`coop_social_permissions=1`, signed rule101 bit0).
Its default is0 and an absent rule is off. Once both players accept those terms, press **T**
(change **Chat** in Controls, saved as `key_chat`) or choose **Chat** on the Co-op tab.
Enter sends the line to the currently accepted members; Esc cancels. The keyboard, mouse,
controller, scripted inputs and duel readiness belong to the text field until the finishing
keys/buttons are released. Losing focus, entering an event, leaving or changed terms cancels it. Chat with the players you
accepted goes on, and its lines stay, while a player joins, says who it is or leaves, and when the maker admits a player to
the pools (the lines go with a change of the rules or of the chat permission; a message sent in the fraction of a second in
which the maker's new charter epoch is reaching the others is refused, since the wire tag is that epoch); a player nobody
accepted yet is no chat partner in either direction.
The Co-op action rows scroll while the member list stays below, so Chat and Mute remain reachable.
The existing controller confirm/back/paste controls work in the field; controller-only text
entry requires the platform's keyboard or a prepared clipboard, not a new on-screen keyboard.

**Mute chat** chooses a currently accepted member with Left/Right; Enter mutes or unmutes
that member's chat and notices locally, clearing their old feed entries. Mutes last for this
room/session, not on disk. **Notices** (`coop_notices`) is local:0 Off,1 Joins only (including
leave, lost connection and return),2 Everything (default). These switches change no other player's screen.
Notices are generated locally from accepted roster/identity transitions and newly raised,
verified shared item/song flags. They send no additional NOTICE packets and grant nothing.
A player whose game is another co-op version ([Co-op version](#co-op-version)) is told in two lines
(`PlayerX uses an older co-op version (r17 or earlier).` and `Both players need the same Longshot test build; ask them to update.`),
once for each session of the player and verdict, for the same 8 seconds, with no accepted room: with Notices Joins only
or Everything, and not with Off.
The item names reuse the existing inventory catalogue (including Fairy Slingshot and songs);
unknown song markers say “a song”, never an invented title. Because signed progress can be
forwarded, a pickup line says **“Bob shared Fairy Slingshot”**, not that Bob was its original finder.
Catch-up can produce such lines too; neither a notice nor a signature proves an honest pickup.

Messages hold at most192 UTF-8 bytes. Malformed encodings and oversized messages refuse;
control, direction and invisible-format characters are removed. A player sends at most one
message per1.5 seconds; each receiver independently applies that rate per sender. The
volatile history holds16 entries; the feed shows at most4, each for8 seconds. Notices share
a one-per-second per-member budget. Recognized current-rule sequences refused for mute,
invalid text or rate stay consumed, so they cannot appear after unmuting or waiting.
No chat text is written to the log, options or any other file.

The feed sits above the dialogue region and is hidden throughout every native event,
including conversations and cutscenes; unknown native context hides it too.
It is also hidden on the title/loading screens and behind the Insert menu.
Co-op off performs no chat guest reads, network work or feed rendering.

CHAT version1 is `u8 version | u32 rules epoch | u64 sequence | u16 byte count | UTF-8`,
little endian, at most207 bytes, inside the existing reliable EVENT helper.
It uses the unchanged Longshot domains and transport budgets, current accepted sessions,
explicit signed permission and a monotonic per-sender application sequence in addition
to EVENT's deduplication. Pending old-rule messages cannot reach the feed.
The room secret is shared: a malicious invited holder can still impersonate ephemeral
chat or disrupt another sender's sequence. Chat is always labelled as a member's text,
never interpreted as a command, path, link action or system notice.

Renderer API 40 combines the names overlay, feed and chat callbacks with the travel, kit and duel views. Input option61
(`HOS_OPT_CHAT_FOCUS`) is the field/release fence; duel Ready/start admission must include it.
`tests/test_coop_chat.py` exercises the production core, runtime callbacks, signed progress
observer and menu/input entry without a game; `--mutations` requires broken copies to fail.
Actual two-game rendering, physical typing/paste, Windows and controller input remain runtime proofs.
## Temporary sword-practice kit

This first usable-kit family gives and equips **Kokiri Sword and Deku Shield for a child**, or **Master Sword and
Hylian Shield for an adult**. It uses the game's item-give event, checks native ownership capacity, requests the game's
equipment slots, and waits for the actual equipped actors. An inventory icon or a successful request is not enough.
This is kit setup, not a playable duel, an exclusive inventory filter, or a complete preset/palette.

First use **Temporary save** outside a room, restart into the copy, and load a checkpoint of the intended age. The
adapter never changes age or touches a normal save. Make or join the room in that copy, read its signed rules, then
confirm **Accept to see and talk**, then separately press **Sword-practice kit** twice.
That action changes only this copy's sword and shield inventory, never the normal save; presence alone grants no kit.
The confirmation binds the displayed offer, epoch, member sessions and this loaded copy's save generation.
Normal saves refuse an active kit offer; copies without a supported kit can still separately accept see/talk or downloads.

The maker's draft is read from `longshot_options.ini` when making a room. There is no new environment switch,
menu callback or item-palette UI. These keys stay intact when the menu saves other settings:

| Key (signed rule) | Sword-practice value |
|---|---|
| `coop_loadout_version` (83) | `1` enables this catalog; `0` (default), or absent, grants nothing |
| `coop_loadout_age` (32) | Explicit `0` child or `1` adult; must match the loaded player |
| `coop_loadout_bits_0` (40) | `3` for child, `12` for adult |
| `coop_loadout_bits_1` through `_7` (41–47) | `0`; every unknown set bit refuses |
| `coop_loadout_magic` (33), `coop_loadout_seeds` through `_sticks` (84–89), `coop_loadout_magic_start` (90) | `0`; these families are not supported yet |
| `coop_loadout_bottles` (91), `coop_loadout_bottle_0` through `_4` (92–96) | `0`; bottles are not supported |
| `coop_loadout_preset` (98) | `0` custom label or `1` sword practice; the label never substitutes for the signed bits |

Catalog 1's first mask has bit 0 Kokiri Sword, bit 1 Deku Shield, bit 2 Master Sword and bit 3 Hylian Shield.
Only the complete age-compatible pair is supported. Each of the eight masks has 15 bits; no network value is a
native actor name, address, file or debug-menu item number. Maximum life, magic, seeds/slingshot and bombs are not
granted by this family. Unselected possessions already in the copied save are not removed; a later duel must enforce
its allowed attacks separately. Ordinary single-player use is unchanged.

`coop: kit:` reports each entry as already owned, given, equipment requested, usable, or refused with a reason.
Native writes happen on Link's game-update worker under the current accepted owner ticket, one give/equip request
per update with queue headroom: each of the three pending-set rings it writes through (Bool, Int, String64 equipment selection)
needs 16 free slots; it does not have to be empty (a real game's Int and String64 rings kept a constant residue of 2 and 3 pending,
which an empty-ring gate never got past). Setup has at most 300 safe updates. Missing capacity, a wrong age, unavailable
native support, a non-temporary mount or failed readback prevents readiness; an uncertain give is never retried.
The actual mount must be under the active copy's `user/save`, not merely contain the word `coop-sessions`.

Leaving, revocation, a new session/save or changed rules cancels setup, and so does a map change or a load (the game stops being played). A stall and an event do not: when
the game's play clock stops ticking for a few seconds, or an event runs (a player's death and his revival in place, a conversation), with the scene still standing, a duel's round ends (the play flag rule) but a ready kit stays ready. A cancel says so in the
log with its cause (`coop: kit: setup cancelled: <why>; restart a temporary baseline for another kit`). Accepting again does not refill or reapply
it: restart a temporary baseline for another kit. Already completed native operations may remain in that isolated
copy, which is kept for recovery; they are not rolled back into a real save. Temporary sessions neither scan nor
send ordinary progress sections. Returning uses **Temporary save** again and never imports the copy.

`hos_oot_coop_kit_ready(offer, epoch)` exposes completed setup readback only while that accepted temporary context
is current. It is not permission to fight or an ongoing anti-cheat/equipment monitor. Game-free tests exercise the
native boundary and deliberate guard removals; a two-game proof must still show each sword swinging and shield
working after load, not just icons. This slice adds no game, Windows-runtime or PvP proof.

## Credits and ports

Some of co-op's game-free state machines are translated from the co-op of daurosk's oot-remake-multiplayer
(<https://github.com/daurosk/oot-remake-multiplayer>; the tested releases are 0.11.1, commit 866b2b86, and 0.11.2, commit dbb31c81; the downed engine's second take reads 0.11.4, commit 00ed8297), used with the author's
permission. His repository is licensed under the GNU General Public License version 3 (its `LICENSE` file), and many of its files
are marked `SPDX-License-Identifier: GPL-3.0-or-later`. The files the machines are translated from are marked so in his project, the
same at 866b2b86 and at dbb31c81, and each of ours keeps that line: they are GPL-3.0-or-later as marked there. The fixture that writes
his test cases again as C, the UPnP mapper, the bad-connection proxy and the Bug report's masks come from files of his with no notice of
their own: they come from his project, which is licensed under the GPL version 3 (its `LICENSE` file) and whose other files are marked
GPL-3.0-or-later, used with his permission, and each row says so.
Each file keeps its own notice, and one row below says what was taken from which file, in the commit that took it. Their transport,
their host and server, their time authority and their game tables are not taken: what replaces each is in the section of the feature.

| Our file | Their file at 866b2b86, or at the commit named | Their notice on it | What was taken |
|---|---|---|---|
| `host/coop_clock.h`, `host/coop_clock.c` | `lichii/hook/coop_time_sync.h`, `lichii/hook/coop_time_sync.cpp` | `SPDX-License-Identifier: GPL-3.0-or-later` in both, at 866b2b86 and at dbb31c81 (kept in both of ours) | the guards of the shared clock and their numbers, translated to C: a clock must be seen to run for two seconds before it may lead or be set, no set in an event, quiet three seconds after a set of its own and five after a load, no more tries after a set that did not take |
| `host/coop_follow.h`, `host/coop_follow.c` | `lichii/hook/coop_follow.h`, `lichii/hook/coop_snap.h` | `SPDX-License-Identifier: GPL-3.0-or-later` (kept in both of ours) | the even frame time (`Cadence`), the velocity follower with its hold-still rule (`Follower`), the heading follower (`Turner`), the easing of a jump and the warp distance (`Smoother`, `Meter`), the proof metrics (`Steps`, `Stillness`) and their numbers, translated to C; not taken: `Delayed` (poses are already interpolated at the time shown, animation phase included), `coop_frame_clock.h` (co-op reads and draws the poses inside Link's own update) |
| `host/coop_downed.h`, `host/coop_downed.c` | `lichii/hook/coop_dbno.h`, `lichii/hook/coop_dbno.cpp` (dbb31c81) | `SPDX-License-Identifier: GPL-3.0-or-later` (kept in both of ours) | the down-but-not-out rules and their numbers, translated to C: the life guard (a hit that would kill leaves a quarter heart; off, last stand and shielded, and the step that two game threads may take at once), the machine (a bleed-out of 45 s that stands still while a revive is held, a 3 s hold, 2 s of mercy, a wipe when nobody is up for 3 s, a hitch counted as a quarter second at most, 20 s with no Link as the title screen, the status it tells and when), the roster, the reviver, the pad filters and the clock text; their host's mode, the chat command and the English notices are not taken |
| `host/coop_downed.h`, `host/coop_downed.c` (second take) | `lichii/hook/coop_dbno.h`, `lichii/hook/coop_dbno.cpp` (00ed8297, v0.11.4) | `SPDX-License-Identifier: GPL-3.0-or-later` (the same two files, the same line) | the loading rule (a teammate between maps still stands for the wipe and the last stand, while connected; the title screen does not), the last-standing route (up at no life with the guard off is "dying": out only when the Link is gone or the life stays 0 for 8 s, a number of theirs that is to be measured there too), and the spectating and respawn rules: a bled-out player watches a standing teammate (the nearest in his map first, a press of A for the next one by number), and once no enemy has been near the players standing around the one watched for 3 s his Link is moved beside them (that failing or not answering within 20 s, to the entrance of his own map; that failing, up where he lies only with no enemy near him) and he is up with 3 hearts and 2 s of mercy; the threat message that tells it (an enemy within 15 m level and 8 m height of a standing player's Link, told on a change and every 2 s, unknown after 6 s) and the pad that a spectator gets. Translated to C with our own fields; the guard, the wipe and the numbers of the first row unchanged. **Ours, not theirs**: the rule gate (signed rule 61, below), the hooks struct and its driver, `loading` read from the position flags, and every test. Their game side (the camera shift, the move beside, the crawl) is not taken |

These come from files of his with no notice of their own at either commit; each row says what was taken, and each was used with the author's permission.

| Our file | Their file (no notice at 866b2b86 or at dbb31c81) | What was taken | Standing |
|---|---|---|---|
| `tests/coop_follow_test.c` | `tests/lichii/follow_test.cpp`, `tests/lichii/snap_test.cpp` (dbb31c81) | most of their cases and their numbers, written again as C; not taken: the frame clock's age | used with the author's permission |
| `tests/coop_downed_test.c` | `tests/lichii/dbno_test.cpp` (dbb31c81) | 32 of its 34 cases with their numbers, written again as C (two of them as the signed rules and the check of a message); not taken: the host's ask, the chat command and the English notices | used with the author's permission |
| `tests/coop_downed_test.c` (second take) | `tests/lichii/dbno_test.cpp` (00ed8297, v0.11.4) | the behaviour of its loading, title-screen, fairy, spectating and respawn cases, **written again as cases of ours from what its documentation says** (not translated line by line), with our own frame counts, a fake game for the hooks, and a world model that counts doors, deaths, moves and threats | used with the author's permission |
| `host/coop_upnp.c`, `host/coop_upnp.h` | `server/upnp.cpp`, `server/upnp.hpp` | the search targets, the order of preference of the WAN services, the shape of the SOAP requests, the handling of a chunked or length-counted reply, error 725 (only permanent leases) and 718 (the port is taken), the reading of the PC's own address from the connection and the list of addresses that are not public, translated to C and fitted to Longshot co-op's rules (the gateway is the only host it talks to, nothing blocks, the XML is scanned and never expanded) | used with the author's permission |
| `scripts/coop_netsim.py` | `tools/netsim/netsim.py` | the bad-connection proxy's idea and its knobs (lag, jitter, loss, duplicates, reordering, a rate, a freeze), changed for Longshot's co-op: it stands in front of the co-op relay instead of an ENet server, writes its counts as JSON and ends with a final report on SIGTERM; its tests are written again | used with the author's permission |
| `gpu/vk/vk_bug_report.cpp` (the address, name and secret masks of the Bug report), `tests/test_bug_report_masks.py` (his regular expressions written again in Python, as the reference the scanners are compared with) | `tools/release/kit/scripts/log-mask.ps1`, `tools/release/tests/log_mask_test.ps1` | their kinds of address and which addresses stay, one tag per address for the whole report, hardware addresses, the names as whole words and removed passwords, translated from PowerShell regular expressions to scanners, with invite codes and room secrets added | used with the author's permission |

### Findings used, no code taken

What was taken from daurosk's project in these is a finding about the game, not code; each bullet says which of his files or commits it is
from, whether those files are marked, and what was done with it.

- **The flags a game sets and clears again** (the 60 saved flags beside the boss six and the age that `unshared_flags` in
  `host/oot_coop.c` keeps out of the room, with a comment beside each hash; the groups are in [What is shared](#what-is-shared)).
  Which flags are one player's own comes from daurosk's oot-remake-multiplayer. From his `lichii/hook/coop_dungeon.cpp`, which is marked
  `SPDX-License-Identifier: GPL-3.0-or-later` at every commit named here: the 28 places a room's area sensors set true and false
  (commits `0e79bc50` and `72aa31d7`), the five records of a failed or reset try (`74e2eca2`, his issue 149) and the 15 unnamed room
  flags that are one player's own (`00a7936e`). From his `docs/dungeon.md` (`36f2cc48`), which has no notice of its own: the words he
  leaves out of his shared list as "one player alone" (`IsPlayerIn`, `InBattle`, `DoorSide`, `RightSide`, `InTheWater`), which led to
  seven more flags of the Water Temple's Dark Link room and other sides in the player's own flag list. From his `docs/flags.md` ("Every
  one-way story flag", his 0.11.2 commit `c89e3103`), which has no notice of its own: the five flags the game's own logic sets and clears
  again (Malon's appearance in the market and at the castle, the Kokiri guards of the forest and the Lost Woods and the forest exit's), which his
  story sharing keeps out for that reason. These come from his project,
  which is licensed under the GNU General Public License version 3 (its `LICENSE` file) and whose other files are marked
  GPL-3.0-or-later, used with his permission. Nothing of his code was taken: the names are the game's, each hash is the game's own
  MurmurHash3 of its name (the test hashes every name again), each flag was checked against the player's own game data to be a saved
  Bool of the kind `classify` shares, and the list, the tests and this text are ours.

- **A Great Fairy fountain's visits are each game's own** (the eight flags of `unshared_flags` that come last in its list, with a comment beside
  each hash). The finding is from daurosk's issue 244: his `docs/flags.md` and his test `tests/lichii/story_test.cpp` (commits `41f0a5f9` and
  `e167de1e`, a document and a test, no hook or other code), neither with a notice of its own: they come from his project, which is licensed under
  the GNU General Public License version 3 (its `LICENSE` file) and whose other files are marked GPL-3.0-or-later, used with his permission. He
  keeps twelve flags of the fountains with each game. Eight of them are saved Bools that the classification of progress sync shared (read in
  the player's own game data; two of them were seen sent as progress in our own two-game logs before the change); the other four are not
  shared today (an Int and flags of another reset kind) and are not in our list. Nothing of his was copied: the names are the game's, each
  hash is its MurmurHash3 (the test hashes every name again), and the list, the tests and this text are ours.

- **The shared ocarina is asked of the game's equipment** (`mend_equip` and `hos_oot_coop_ocarina_update` in `host/oot_coop.c`, its fixture and its broken copies
  in `tests/oot_coop_test.c`, `tests/test_oot_coop.py` and `tests/test_coop_gameplay_progress.py`): the finding that a shared ocarina with every flag and its name
  written still does not come out on D-pad Left, because the game puts it into Link's hands only when it asks his equipment for the slot, and that asking the game
  once for the slots that read the name, after the mend wrote it, from the game's thread, when the written name has read the same for 30 frames and no event, menu,
  pause or load is on, makes it come out. It comes from his notes, `docs/items.md` ("The ocarina (issue 190)"), and from the messages of his commits `f42fdc7d`,
  `0a4bba92`, `99cfa455` and `21beebc7` (0.11.3) and `808f3be0` (an unreleased branch: the same ask once per stay of Link, which is not taken, see "What is
  shared"). `docs/items.md` has no SPDX line of its own; the code of those commits was not read for this, and none of it was used (the files that hold his ask,
  `coop/host/src/game_items.cpp` and `lichii/hook/coop_hook.cpp`, carry no SPDX line either; a small accessor in `lichii/hook/coop_objects.cpp` is marked
  `GPL-3.0-or-later`). His project is licensed under the GNU General Public License version 3 (its `LICENSE` file), and many of its files are marked
  `SPDX-License-Identifier: GPL-3.0-or-later`; nothing here claims "or later" for a file that is not. It is used with his permission.

- That Game Over's Try Again is the same save loaded again and not a save the player picked, so it needs no new offer: the finding is from the messages of two
  commits of his project, `a8c86567` and `159a4fd7` (commit messages carry no SPDX notice, and nothing of the files they changed was read). Nothing of his code
  was taken: what says here that a load is the same save (the files the game read and wrote, `host/oot_coop.c`) is ours and rests on other signals than his (his
  module hooks the game's own load nodes). It comes from his project, which is licensed under the GNU General Public License version 3 (its `LICENSE` file) and
  whose other files are marked `SPDX-License-Identifier: GPL-3.0-or-later`, used with his permission.

- **The HUD's refresh of a dungeon's map, compass and boss key** (`host/oot_hud_refresh.c`, `hud_note` and `hos_oot_coop_hud_due` in `host/oot_coop.c`). The cause comes from daurosk's findings in the messages of his commits `a8e4ada7`, `db76b264`, `365ac2a3`, `b5dde10e` and `8139fc1c` and in his `docs/dungeon.md`: the minimap and the Map page draw from the HUD screen's own copy of the three flags, which the game fills only at the screen's init and in its refresh, so a flag written during play stays unseen until the Map page or a room load; and asking the game's refresh once, 300 ms after the last write, at the HUD screen's own next update, is what shows it. His project is licensed under the GNU General Public License version 3 (its `LICENSE` file) and many of its files are marked `SPDX-License-Identifier: GPL-3.0-or-later`. Of the files of that feature, `lichii/hook/coop_map_refresh.h`, `lichii/hook/coop_map_refresh.cpp` and `tests/lichii/map_refresh_test.cpp` are marked so, at `a8e4ada7` and at `db76b264`; `hookshot/patches/0018-coop-map-state.patch`, `lichii/hook/coop_hook.cpp` and `docs/dungeon.md` carry no notice of their own. Nothing of his code was taken: the refresh function was found again in the game's own code (our address `f_83404200`; his offset `0x33e4200` into the main module, plus `0x80020000`), the dungeon's members, the timing, the guards, the Linux path and the tests are ours. Used with his permission.

- **A beaten boss as one set** (`host/oot_coop.c`, `boss_sets`; [A beaten boss](#a-beaten-boss)): that a boss's end is one set (the saved flags its death
  setting writes, the played events of the setting, the outro and the intro, the dungeon quest's step after its last boss step), that only a death
  proven by the boss's own end of the fight may give it (never a bare "defeated" flag), that it is written outside the boss's dungeon, and that the
  flags of the fight itself stay each game's own, come from the documentation of his project (`docs/dungeons-boss.md`, "Beaten by the group", and
  `docs/sync-coverage.md`, D9) and the messages of its commits `5d834110`, `e542f9ce`, `948f8f8f` and `6fe4cc40`. The documents and the messages carry no
  notice of their own: his project is licensed under the GNU General Public License version 3 (its `LICENSE` file) and many of its other files are marked
  `SPDX-License-Identifier: GPL-3.0-or-later`; the findings are used with his permission. Nothing of his code and none of his generated lists is taken: ours are
  read from the player's own game files, the proof is ours, and the room carries it through the progress engine, not through a message of its own.

- **A dungeon's guard flags** (`guard_flags`, `guard_hold` and `guard_apply` in `host/oot_coop.c`, with a comment beside each hash; [A dungeon's guard flags](#a-dungeons-guard-flags)):
  that a shared room flag can delete the actor of the room's own event (or shut a gate on its trigger) in a game that has not played the event yet, that a game must therefore hold
  such a flag while it is in the room's dungeon, and which 43 flags these are, come from daurosk's oot-remake-multiplayer: his `lichii/hook/coop_eye_switch.cpp` (its list of
  "guard flags", made by `tools/puppet_pack/eye_switches.py` from his own copy of the game's data) and `lichii/hook/coop_dungeon.cpp` (the held flag of the Deku Tree's slingshot
  room), both marked `SPDX-License-Identifier: GPL-3.0-or-later` at v0.11.4 (commit `00ed8297`), and the message of his commit `1c092dc3`. Nothing of his code is taken: the names are
  the game's, each hash is the game's own MurmurHash3 of its name (the test hashes every name again), each flag was checked in the player's own flag list to be a saved Bool of the kind
  progress sync shares (43 of 43: reset by a new game, file 0, default false; the list gives the dungeon's map for 39 of them, and the four Jabu-Jabu flags that have no map there are
  placed by their names), and the hold, the release, the tests and this text are ours. His own hold is narrower (the flags whose event his switch path drives, while that path runs;
  it is off by default). His project is licensed under the GNU General Public License version 3 (its `LICENSE` file) and many of its files are marked
  `SPDX-License-Identifier: GPL-3.0-or-later`; the list of names is a table made from the game's data, used here as a finding and with his permission, and nothing here claims
  "or later" for anything that is not marked.

## The shared world: owners and ledgers

The engines that every shared-world feature (enemies, drops, shots, bosses, dungeon events) stands on are game-free C that reads no
guest memory and opens no socket: `host/coop_owner.[ch]` (who runs an object while the other games show a copy) and
`host/coop_ledger.[ch]` (what every peer keeps so that a hit counts once and a broken thing stays broken). A game layer feeds them
what its actor walk lists and what the session delivers and sends what they return; the game side is each feature's own change.
There is no host and no server: an owner is a function of what every peer already has, and every figure merges in an order-free way.
They add no wire kind of their own: their messages start with a version byte and a type byte (owner 1–7, ledger 16–20, and the layer's own
owner batch, type 8) and ride kinds 11 and 12 above.

### Owner election (`coop_owner.h`)

- A claim is (epoch, member). The higher epoch wins and at the same epoch the lower member, so peers that claim at once settle without
  anyone deciding; every peer keeps the highest claim it has seen. A claim must name the member's own area; an epoch cannot jump past
  what a hand-over history explains (1,024) or wrap; a made object's maker holds it at epoch 1.
- An object nobody owns goes to the lowest accepted session (then the lowest member) among the members in the same area that list it
  and are fit (not loading, paused for 6 s, dead for 10 s or downed: the sender's own game counts the time and says so in PRESENT, so
  POS needs no status field for ownership; the game side says a status only while its gate is closed (the world waits: loading at once, dead after 10 s of a Link at 0 life, paused after 6 s; see "A game that waits says"), the adapter sets `CoopWorldRoom.status` never, so a frozen, held or running owner is not unfit by a status: it is silent, and the silence rule below covers it). The next in that order waits 400 ms longer, a first listing waits 600 ms for the others'
  lists and for the answer (OWNERS) that tells a newcomer who already owns what.
- Ownership is sticky. It ends when the owner leaves, changes area, is no longer accepted, becomes unfit, unloads the object (RELEASE) or
  is silent for `COOP_OWNER_SILENT_MS` (5 s: a game that freezes, holds or waits for 3 s is not gone, see "An owner whose game freezes" below; its batch names every object it owns at least once a second); the next lister claims epoch+1 at once (after the
  silence: 5 s). A game that has no owner for an object keeps the epoch of the last as a floor (a late message of an owner that is gone
  must not bring it back). It tells a claimer that is fit, as far as it can tell, and at or below the floor (a CLAIM with reason 6, the
  floor: not a claim), at most every 500 ms per object, and an owner that gets that claims one above (no event: the batch carries the
  epoch). Without this a game whose copy is not ready, which cannot be elected, stays without an owner for good when it dropped the
  real owner on a list's word (loading, consent taken back and given again), when two games claimed at one epoch and one of them
  never reached it, or when a member that left the area and came back claims epoch 1 again.
- A nearer player asks (ASK) when it has been within 30 m, at least 10 m nearer than the owner, and the owner farther than 40 m or the
  asker within 20 m, for 3 s, not within 5 s of the last change or refusal and out of a fight (12 s after the owner or any hit said so,
  60 s for a boss); a copy that chases its own Link for 500 ms asks at once. The owner answers with opaque state bytes (STATE); the
  asker claims epoch+1 and acknowledges (ACK). An owner that does not answer within 500 ms is replaced from the last sample; one that
  refuses blocks the asker for 5 s. The state carries the ledger's totals, which is why a hand-over cannot heal.
- Lists carry a counter: a list that does not rise is ignored, and a forged counter far ahead locks a member's own lists out for 6 s
  at most. A member may list 96 objects; the table is 256 fixed records. The room key is shared: this is not protection against a
  trusted member lying, it makes a lie cost one epoch of one object and keeps a stale or made-up message from moving an object back
  or into another area.

### Ledgers (`coop_ledger.h`)

- **Damage**: each player's running total per enemy and life, merged by the highest, then summed. Two players that strike at once, each
  sending 2, make 4. A total comes only from its own player's session (or in a current owner's hand-over state); one above the
  object's plausibility cap is refused; the most life a new owner may have is max_life minus the sum.
- **Lives**: an enemy's life is one above the highest generation recorded dead, so a respawn is a new life with new totals; a total of
  a life whose kill has not arrived yet is held (16 at most) and merged when it does.
- **Breaks and kills**: monotone sets per area (512 and 256, never evicted, up to four areas kept), merged by union and by the highest
  generation. A newcomer asks the lead of the area (the lowest session there), then everyone, once a second, up to four times; the
  answer is one SET in one reliable event (an empty SET says "you hold all of it"); unasked, repeated, broken or other-area answers do
  nothing. Settled, one member in turn is asked to compare digests every 5 s, so an event that missed a member is found.
- **Made objects**: a made object is (maker's session, counter), counters 1, 2, 3…, never wrapping. A receiver keeps the highest seen
  and a window of 64, and tells the next counter from a gap, a late arrival, a repeat and one too old; the first counter seen from a
  maker is its base. A gap is asked about (MADE_ASK), and the maker resends.

Tests: `tests/test_coop_owner.py`, `tests/test_coop_ledger.py` (both also `--mutations`: every production rule broken in turn must fail
the fixture), `tests/test_coop_world_loopback.py` (real sealed sessions, loss, reordering, duplicates, replays and forged senders) and
the `world` fuzz harness (`tests/fuzz/fuzz_world.c`).

### What is shared, and what is not (design)

The status of each part is said where it is described: **built** means the code and its game-free tests are in this branch and the
two-game proof of its round exists; **design** means this text is the contract the round will be checked against.

- **Shared: things that have one true state for everyone in the same area.** A broken pot or crate (built, run in two games: round 1), an enemy and its
  death (round 2: built for the Deku Baba and run in two games: one life, one owner, one kill, 140% for two players, the hand-over), a boss and its fight (round 3: built for Queen Gohma, fixtures only, not run in a game yet). **Not shared, each game's own:** hearts, magic, the damage Link
  takes, the player's own death, drops and pickups (a pot's rupee is rolled in each game; sharing drops is a later change), progress
  sync's pools and counts, anything a player moves without breaking it, platform timing, enemy shots and bombs, cutscenes.
- **One owner per shared object, no host.** An enemy or boss has one owner at a time, chosen by the rules of "Owner election" above: the
  lowest accepted session among the members in the same area that list it and are fit, epoch+1 after 5 s of silence or at once when
  the owner leaves, changes area, loads or is downed; a nearer player may ask for it out of a fight. A hand-over carries every
  player's damage total, so it never heals. A broken thing has **no owner**: a break is true for everyone the moment anyone does it. A copy
  hears that its owner is still there from the owner's **batch** (every 250 ms, to the members in the area): without it the 5 s silence rule
  would pass an enemy back and forth between two games that are both there.
- **Damage is counted once** by the cumulative totals of "Ledgers": each player's running total per enemy life, merged by the highest,
  then summed, applied by the owner through the game's own life step; a copy that a player hits is held at 1 life until the owner's sum
  says dead; a kill is a set entry (object, life generation). A boss kill is never a write: it is the owner's own death flow, and the
  boss's end set (its beaten flags and played events) is applied once in each game from one proven death.
- **Enemies in the layer (built, game-free: `host/coop_world.[ch]`; bit 2 of rule 48).** The layer's life unit is a hundredth of a game life point,
  so scaling never rounds a hit away: an enemy's capacity is its life times 100 and a hit of `d` points counts `d x 10,000 / pct` units, at least 1.
  Only a placed enemy is listed (its placement hash, 1 to 4,096 life points, 64 at a time) and every walk lists it again; the first listing's life
  stands and caps any one player's total at twice of it. A life starts at its first total above 0 (this game's own hit, or the first total that
  arrives from another player) and its percentage is fixed from then on: a member that joins or leaves, also through the room's waiting, changes
  nothing in a life that has started. A kill is recorded and sent once by the game that owns the enemy, or by any game once the totals reach the
  life; a copy with less is refused (it never ends a life the owner has not). A game takes a kill that arrives only for an enemy it lists, of the
  life it has or an earlier one, and from the member it knows as its owner or when the totals reach the life (any other is counted and kept
  nowhere; the comparison of the sets repairs a true kill that arrived before its proof). A dead life is not offered to the election, and an
  enemy listed again after this game's own actor left is the next life, with new totals. A hand-over is answered only for an enemy that is alive and
  listed, with every player's total in the state; one that cannot carry them is declined. A game that enters the area is told every player's total
  again, because the ledger sends a changed total once (a total that reaches a game before that game has heard the sender's PRESENT waits 3 s and is
  then dropped: the sender's next hit repairs it). **Limit:** a game that leaves the area and comes back starts its own total at 0 while the
  others still hold its old one, so its first hits after it comes back count only once they pass that.
- **The Deku Baba, the game side (built, `host/oot_coop_world.c`; run in two games; bit 2 of rule 48).** On the supported build the adapter lists
  every placed Deku Baba in the map (the ordinary and the withered one, by the prefix of the actor's file name, with a life and a death
  component; not the stalk it leaves behind, not the museum's display actors, not a Baba the game made) every walk, with its **maximum life** as its base
  (read from the life component's maximum cell; the life it has when first listed stands when that cell cannot be read, and the log says so). The life is one: every game's Baba keeps its own body and its own AI toward its own
  Link, and the room agrees on how much life is left, who decides its death and that it is over. One **Life policy** (the single slot of `hos_oot_hits_bind`,
  bound once at start, on while the room shares enemies and off otherwise, so a room that signs only bit 1 costs nothing) sees every Life step of every Life
  component: a request that would take a listed, living Baba's life to 0 or below is **held at 1**, so the hit reaction still plays and the death comes only
  when the shared life ends; everything else (a hit that is not lethal, a heal, Link's own life, any other actor's) is left as it was asked. Each loss on a
  Baba is queued from the Life step and told to the layer by the walk, which counts it as the life's percentage says: at 140% (two players, rule 51 on) a
  hit of 2 on an ordinary Baba counts 142 of 200 units and leaves 58, the second kills it, and a withered Baba (life 1, 100 units) dies to the first. The walk
  then writes through the durable world writer, only for an actor this game lists: the life cell **lowered** to `ceil(remaining / 100)` when the room's
  remainder is lower than it (never raised, never to 0, never to a dying one), or **0** when the room killed it or the shared life is all counted, so the
  game's own Life step starts its own death, drop and effect; one whose death does not start 1.5 s after the write is removed with the game's delete. A
  Baba whose death starts here and was not started by a write for the room's kill is told to the layer **once** (`killed here: told to the room`); a copy
  whose owner does not share it (a burn, a fall) is refused and logged, and nothing else happens. A kill the room made is carried out on the copy as its
  own death flow and is never told back. The walk gives the owner election how far this Link and the owner's body (the players layer's current pose, in
  this map) are from each copy, so a nearer player can be handed the Baba (30 m, 10 m nearer, 3 s, out of a 12 s fight). **Limits:** a non-lethal hit by the
  other player lowers the copy's life but does not replay the flinch (the hit record is not replayed); the damage Link takes (+20% per extra player) and
  the drops are not changed; a Baba that dies by a cause that is no life loss (fire) is a kill only when this game owns it or the totals reach its life; the
  policy sees the hit units of the game's own Life step, and where the maximum cell is kept is inferred from that step, not read in a
  game; while the room waits for its acceptance (a member joins or leaves) enemies are each game's own. The first hold must
  show, in the log with `HOS_COOP_TRACE=1`: `lists an enemy ... life 2 of 2`, the hit lines, the owner's changes, `life written`, `killed here` once and the copy's
  own death after it.
- **Bosses in the layer (built, game-free: `host/coop_world.[ch]`; bit 32 of rule 48; the game side is the next paragraph).** A boss is an enemy that the
  game side lists with `COOP_OBJ_BOSS` (a placed one; the layer lists none by itself, Queen Gohma is the first the adapter will list), and bit 32 is its own
  bit: a room that signs 32 shares bosses and no ordinary enemy, one that signs 2 shares enemies and no boss, 34 shares both, and each class needs only its
  own bit. The class is the first listing's and a later walk cannot change it; the owner election hears it in the list and in the owner's batch. A boss
  differs from an ordinary enemy in two things here: a hit keeps it with its owner for 60 s (an enemy: 12 s), and it is **never asked for by distance**
  (`coop_world_enemy_hint` answers 0 and sends no ask: each game's boss has its own body and its own AI toward its own Link, there is no pose for a nearer
  player to take over, and the owner changes only on loss: it leaves the area, loads, is silent for 5 s or no longer lists the boss). A room that stops
  sharing one of the two bits drops that class from the election and keeps the other, and both come back with their totals when the bit does.
  **Readiness.** A boss is listed `UNREADY` until the game side says that its own copy is in the fight (`coop_world_enemy_ready`: the adapter saw it in its
  pre-battle state this visit and it is out of it). The election only takes a game that is fit and not unready, so an unready game is never owner and never
  asked for the object (its copy is held at 1 like every copy); nobody ready means no owner and nothing decided, and the first game that says it is ready is
  elected at once. Ready is latched for the visit: a later "not ready", the walk's own flag and any word of another game (its list, its owner's batch: they
  describe that game) change nothing, and it is read from the actor, never from a flag that progress sync could bring. It ends with the actor leaving (a boss
  that comes back is a new actor), the area, the room's bit or the world stopping; a wait (a member arrives or leaves) does not end it.
  **Life scaled by the members that list her.** With rule 51 on, a boss's life is `100 + 100 (n - 1)` percent for the `n` members that **list** her when her life
  starts, at most 800% (eight members); with rule 51 off it is 100% however many are there, one shared life all the same. `n` counts the members that count for
  her: the fit ones (accepted, in the area, not loading, paused, dead or downed, heard within the listing's lifetime) that list her, this game included, ready or not, and a
  member that went quiet (no list of any kind for the 6 s a list lasts) until 15 s after its last listing of her (`coop_owner_counted`, `COOP_WORLD_COUNT_GRACE_MS`); one that
  left, changed area or says it is not fit stops counting at once. It does **not** count the players in the area as an enemy's does: the arena is a room of the dungeon's map and
  not a map of its own, so every player anywhere in the Deku Tree is in her area. It is the **owner's** count, fixed at the life's first total, this game's own hit or the first total
  another game sends, and never changed by a member that joins or leaves afterwards; the other games take it from the owner's seed (see the difficulty rule below). Her life in the layer's unit
  (a hundredth of a life point) is 21 x 100 = 2,100 whatever `n` is, and a hit of `d` points counts `d x 10,000 / pct` of it. **The carry:** each hit's units
  are rounded down and the layer keeps the remainder per player and per life, added to that player's next hit, so that over a fight a player's hits count
  exactly `floor(points x 10,000 / pct)`. Without it the floor of each 1-point hit takes up to 4.8% too much life off at six to eight members:

  | members that list her | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
  |---|---|---|---|---|---|---|---|---|
  | her life | 100% | 200% | 300% | 400% | 500% | 600% | 700% | 800% |
  | points of damage that take her (21 x n) | 21 | 42 | 63 | 84 | 105 | 126 | 147 | 168 |
  | 1-point hits with the plain floor of each hit | 21 | 42 | 64 | 84 | 105 | 132 | 150 | 175 |

  **Limit:** the carry is each player's own, so a boss two players strike at 300% can need one point more than one player alone (A's 32 points count 1,066 and
  B's 31 count 1,033: 2,099 of 2,100 units, the 64th point takes her); the loss is under one unit for each player, never a hit of its own.
  **The owner tells a game that lists her later (the SEED; also for every ordinary enemy: the Deku Baba had the hole since round 2).** The ledger sends a changed
  total once, a game sends only its own total, and no message carried the percentage: a game that listed an enemy mid-life learned another player's total at that
  player's next hit, never the total of a player that had left, and started the life at its own count. Now the **owner** of a started, living enemy tells each fit
  member that lists it, the first time it sees that member list it, one reliable event: every player's total of the life and the life's percentage (ledger type
  21, the same bytes as a hand-over's state, so a hand-over carries the percentage as well). The receiving game takes it only from the member it knows as the
  owner of an enemy it lists (until the owner's claim has reached it, the seed waits up to 3 s), for the life it has, with a percentage the class allows (100 to 400,
  a boss 100 to 800), and within the sender's allowance; the totals merge by the highest and the percentage becomes that game's for the life (its carry
  restarts). A copy seeds nobody; a game that becomes the owner tells each lister once; a member that stops listing the enemy is told again when it lists it again; a
  seed the session had no room for is sent when it has. **Limits:** a seed that reaches a game while its world waits (the room's acceptance) is lost, and the
  owner does not repeat it for a member that went on listing (the totals of players still in the room are told again to whoever enters the area, the departed player's
  total and the percentage are not). A game that is not the owner and strikes before the owner's percentage has reached it counts that hit at the percentage of its own count (provisional,
  see the difficulty rule below), which is the owner's unless the two games counted other members for longer than the grace.
  **A boss nobody that is ready is in any more (abandon, RESET).** A fight can lose every ready player while an unready game still lists the boss (the others left,
  or the room closed with her half dead, and a player who walked in is still at the door): her life would keep the totals of a fight nobody is in, and a game that came
  back would meet a Gohma that is partly dead for no one. A game that lists a boss **unready itself**, whose life has started, when no fit member lists her ready
  (`coop_owner_ready_listers`), ends that life after 20 s (`COOP_WORLD_ABANDON_MS`): the ledger records the generation as ended without a death (an entry of the
  kill set flagged `ABANDONED`, beside the kill entries, so that a newcomer's SET and the five-second comparison carry it and a lost message is repaired), sends it
  once as a DELTA of kind 4 (RESET), the generation goes up by one, the totals are gone, and a total of the old generation that arrives late changes nothing. A game
  takes a RESET only for a boss it lists unready, of the life it has or an earlier one, when it knows no other fit member that lists her ready, and counts and drops
  any other (`resets_unproven`): a game whose copy is ready, or that sees a ready member, is in a fight and keeps it. A game that does not list the boss is told by
  the comparison of the sets (every 5 s, one member in turn). Nothing is killed: no drop, no flag, she is alive at full life for whoever enters next. The game side lowers a copy's life only once
  it is ready, so that an unready game's copy does not show the life of a fight that was ended. **Limits:** 20 s is the only measure of "nobody is in the fight": a ready
  player who is away for longer (loading, paused, dead, downed: not fit) while an unready game is left is not counted as there; two unready games each end the same
  generation (once in the ledger); a RESET is not sent for an ordinary enemy (the next lister of a Deku Baba owns its life).
- **Queen Gohma, the game side (built, `host/oot_coop_world.c`, with fixtures only: no game has run it; bit 32 of rule 48).** The first boss the adapter lists. Bit 32 lists her
  in the Deku Tree's map only (the arena is a room of the dungeon's map; the Dream World's rematch is another map and another fight and is not shared), by her exact actor
  name (her eggs and larvae, the museum's display actors and other bosses are not her), as a placed actor in the map with a Life component, a Death component and a readable
  maximum life. A boss whose maximum cannot be read is not listed: unlike a Baba she may be half dead when first met, so the life she has is no base. Without the game's own
  death routine in the image she is not listed and one line says so; the breakables and the Babas are not affected. A room that signs bit 2 and not 32 shares the Babas and
  not her; with 32 and not 2 the Life policy runs once she is tracked.
  **Ready.** Each game decides for its own copy whether it is in the fight, from a state her own AI keeps in her actor and never from a flag (progress sync can bring the played events of
  her intro to a game whose copy still hangs asleep): the copy was seen waiting in her room this visit and has now left that state for the fight. A copy that is first met in the fight
  (the world was away), one seen outside her room and then in the fight, and any other change of that state are not ready. The adapter tells the layer every walk it holds, and the layer
  latches it. It ends when the copy is seen waiting again (a new visit: she was reloaded), a new actor takes her place or the map changes or no save is loaded; a closed gate, a menu
  or a pause of a minute does not end it. An unready game is no owner and its hits are not counted.
  **Her life.** The game's Life step asks the Life policy for every loss of every Life component. For her copy that is not in the fight the policy holds a lethal loss at 1 and
  leaves everything else as the game made it; for a copy that is in the fight it answers a loss with her cell as the room has it, `ceil(remaining / 100)` and at least 1, never more
  of a loss than the game wanted and never above what the copy has, and the loss is queued with the percentage the policy used and counted with the carry of the layer. At 200% a hit of 1
  counts 50 of 2,100 units and moves her cell every second hit. A lethal hit is held at 1 in every game, the owner's too: her death is decided by the ledger, never by whichever
  game lands the last point. The walk also lowers a copy's cell to what the other games' totals leave (never up, never to 0), only once the copy is in the fight, and not for a
  life the room has ended. A game that was away has its cell below the room's and keeps it, and a room that stops sharing her lets her copy go untouched and holds it again, with the
  totals the layer kept, when the bit is back.
  **Her death.** The game's own death routine, asked on her Death component with the reason her Life step passes: when the room has killed her (a kill the layer believed: from
  the owner, or with the totals reaching her life) or when all her life is counted. It is never a write of her life (the game's own step would raise it again) and never a delete
  (no death flow, no end set). It waits while an event plays in this game, an event manager that cannot be read counting as one, then is asked once a second until her death has started
  and is given up after ten seconds from the first ask, with one line. Her game's own death flow then sets that game's own flags and plays that game's own scenes. A kill told by the owner
  needs her death word to say a death was requested: a cell that reads 0, a copy that leaves the registry, a world that stops or forgets, an area change and a quit are not kills. A copy
  whose own death starts first tells the kill once when it owns her or the totals reach her life, as a Baba does; a death asked for a room's kill is not told back.
  **A game that comes later** is told by the owner (the SEED) and by the comparison of the sets; its copy keeps full life while it is not in the fight and is lowered to the room's remainder
  at once when it is, and a game that comes after her death is told the kill and its copy dies its own way. **A fight no ready game is in** ends after 20 s as above and
  the copy meets her whole life. **Limits:** her phases are each game's own (the shared life falls at the sum of the players' rates and each copy's own stun and floor windows decide where
  hits land); the cell shared by the games can end a copy's floor phase early; a copy that is asleep when the kill arrives dies without playing its own intro; a game that is in an event for a
  long time asks nothing until it ends. **Seen in games (test runs, one and two games, her hits and death made by `HOS_COOP_TEST_BOSS_HIT` and `HOS_COOP_TEST_BOSS_DEATH`):** the game's death routine accepts the request on her at 1 life outside her stun (answer 1, her death word gets its death bit within 1.2 s), her own death flow runs once in each game that has her copy (her defeat flag goes 0 to 1 once, her death scene plays), and the hits of two players count at 200% in both games and add up to her life. **Not seen, open:** a game whose copy of hers died by the room's request stopped (crashed) about half a second after her death scene ended, in every such run so far, the one that made the hits and the one that made none; the cause is not known and not shown to be the co-op layer's. Her beaten flags follow the shared kill by design: each game plays its own death flow, and a game that is outside the dungeon when she dies is given the end set once at its next scene load (not yet seen in a game, because of the stop above).
  With `HOS_COOP_TRACE=1` the log says `lists a boss`, `brain verb ... this game's copy is in the fight (ready)`, `never seen asleep`, `asleep again`, each hit (`a hit of 1 points counts 50
  units at 200% (2 listers)`), `life written`, `the room killed her: Death_Request asked (answer N)` or `all her life is counted: ...`, `her death waits`, `given up` and `her life restarted`.
- **A forged death must not become progress.** A kill or a break is applied only when the signed room rule is present and on for that kind,
  this game has not opted out, the room is accepted and backed up on a normal save (never a temporary copy), the sender is a current
  accepted session in this game's area and fit, the object exists in this game's own listing, and, for a kill, the sender owns the object or
  the merged totals reach its life; at a bounded rate and age; and the effect goes in through the game's own routine, so the game's rules
  decide what it sets. The room key is shared: this limits what a lie costs (one object, once) and is not protection against a dishonest
  invited player.
- **Room rule and default.** `coop_world` is signed rule 48, 0 to 63, **default 0 and absent means off**: bit 1 breakables, 2 enemies, 32 bosses (this
  build acts on bits 1, 2 and 32), 4 drops, 8 enemy shots, 16 made objects (bosses are their own bit so ordinary enemies can be shared
  before a boss is). A game opts out locally with `coop_world_share=0` (`longshot_options.ini`) or `HOS_COOP_WORLD_SHARE=0` (the environment wins);
  an opted-out game sends nothing, applies nothing and runs no world engine. With co-op off, the rule absent or the opt-out, Link's update
  returns before any read of the game.
- **No temporary copies.** The world writer is durable (slot 2): the room accepted, the backup completed, a normal save. A temporary copy
  has presentation only, so it neither sends nor applies a world effect.
- **A member arrives or leaves: the world waits and keeps what it knew.** Joining or leaving changes the room's member list, so every game must
  accept the room again, and the durable capability is gone until it has. For that time the shared world **waits**: nothing runs, is sent, taken or
  recorded (so a pot that breaks meanwhile is not shared), and the breaks this game knew stay as long as its own session is the same, so the member that
  arrives is given them when the room is accepted again. The wait covers every moment the room is only missing *for now*: the room's offer is not there,
  the offer is not accepted (a new offer may carry no rule at all, and the rules of an offer that is not accepted are not consent, so they are not read), the
  relay is silent and this member joins the room again, or the durable ticket is not given. Only what takes consent away for good forgets them (the table below).
- **The room's decision is one table (the fifth hold, h5).** The h5 hold showed a game that broke both pots of the first pair alone and then forgot them
  before its player opened a menu: when the member arrived the room's offer changed and carried no rule 48 until it was accepted, and the adapter read the rule
  *before* it looked at the acceptance, took "no rule" for "no consent" and told the layer nothing, which stops the layer and makes it forget; the newcomer was
  given nothing. `decide` in `host/oot_coop_world.c` (read by `refresh`, every 100 ms) is now the one place that turns the game and the room into a state, in this order:

  | Order | What the game and the room say | The layer is | The trace's reason |
  |---|---|---|---|
  | 1 | the game is not being played | stopped, forgets | `the game is not being played` |
  | 2 | this game opted out | stopped, forgets | `this game opted out` |
  | 3 | a temporary copy | stopped, forgets | `a temporary copy` |
  | 4 | not in a room (the state is neither joined nor reconnecting, or the member id is not 1 to 8) | stopped, forgets | `not in a room` |
  | 5 | the room's offer is not there | waits, keeps | `the room's offer is not there` |
  | 6 | the offer is there and not accepted, **whatever its rules say** | waits, keeps | `the room's offer is not accepted` |
  | 7 | the offer is accepted and rule 48 is off, absent or only a kind this build does not act on | stopped, forgets | `the room's rule is off` |
  | 8 | the relay is silent (reconnecting) | waits, keeps | `the relay is silent` |
  | 9 | no durable ticket (the ticket call said 0, the capability is not there; a lock that is busy this moment is not this row: below) | waits, keeps | `no durable ticket` |
  | 10 | everything is there | runs | |

  A wait fills the layer's `holding` room with this game's member id and session (the adapter remembers them whenever it knows them, so a closed gate can make the
  layer wait with them); a stop tells it nothing. The rule of an accepted offer is read before the relay and the ticket, so a consent that is off stops the
  world whatever else is missing. With the trace on, every change of the state or of its reason is one line, never one for each frame:
  `coop: world: the shared world runs`, `the shared world waits: <reason>` or `the shared world stops: <reason>`; and `coop: world: breaks held N -> M` whenever the
  layer's count of breaks in this game's area changes (a break of this game, one the room told, a set it was given, an area change, a stop that forgot them). After a
  closed gate made a running world wait or forget (the lines below), the next refresh says what the world is again.
  The Babas follow the same table as the pots (nothing in it is about one kind): while the world waits, whatever the reason (a gap in the offer, a silent relay, no
  ticket, a closed gate), or stops, what this game listed of them is dropped, the Life policy's table is emptied and the policy is off (`hos_oot_hits_policy_on(0)`;
  it stays bound), and it is on only while the world runs. A wait keeps the layer's ledger, so a Baba whose life started keeps its count and is listed again with it
  when the offer is accepted again; a stop forgets the count as it forgets the breaks.
- **A busy gameplay lock is not a revoked capability (the seventh hold, h7).** The last two-game hold passed the first round in the pictures, but both logs said `the shared world
  waits: no durable ticket` and then `the shared world runs` about every 15 s (25 times in A's, 9 in B's). `hos_oot_coop_gameplay_ticket` only *tries* the engine's lock
  (the co-op thread holds it for a moment now and then) and read a lock it could not take as "no ticket", the one row of the table that is about a capability that is gone.
  Every flip made the layer drop its engines (the owner engine starts again at each wait and start: the election and the hand-overs of a Baba restart; the ledger stays) and
  turned the enemies' Life policy off for the refresh. `hos_oot_coop_gameplay_dispatch` already answered -1 for a busy lock ("defer, not a revocation"); the new
  `hos_oot_coop_gameplay_ticket_try` does the same for the ticket: **1** given, **0** not available (a real answer), **-1** the lock is busy (no answer; the ticket is left alone).
  The plain call stays as it was for the callers that ask once a frame and only want the ticket. The shared world asks with `_try` for the room's own ticket (the table's row 9)
  and for each member's (the roster), and **a refresh that finds the lock busy has no answer**: `refresh` returns 0 and nothing changes (the layer is not told again and
  keeps running on the last room, so the owner state, the ledger, the breaks, the listing and the Life policy are as they were; the ticket and its flag, the roster, the
  decision's state and its trace stay; no `waits` or `runs` line), and the next refresh, 100 ms later, asks again. A -1 for a member's ticket is no answer for that member
  either (a member is not dropped for it); a real 0 for it is a member that is not accepted, as before, and a real 0 for the room's own ticket still waits at once and drops only
  the engines. A lock that **never** answers is a capability this game does not get: after `TICKET_BUSY_MS` (3 s) of refreshes in a row that found it busy (the first starts
  the count; any refresh that got an answer, and a closed gate, ends it) the world waits, and the trace says `the shared world waits: no durable ticket: the gameplay lock
  stayed busy for 3 s` once; it runs again, with one line, when the lock answers.
- **A menu, a pause, a cutscene, a loading screen or an area change: the world waits, and keeps what it knew for a minute.** A real player closes the
  game's gate (the game is not being played) all the time, and the second hold (h4) showed what forgetting at once cost: a game broke two pots, its player
  opened the Insert menu to press Accept, the gate closed, the world stopped and forgot both breaks, and the game that joined was given nothing. Now the
  first closed tick starts a timer and, until the gate has been closed for `CLOSED_FORGET_MS` (60 s) at a stretch, the world **waits** exactly as it does for
  the room's acceptance (the layer's `holding` room, with the member id and session the last refresh read): nothing runs, is sent, taken or written, the
  layer keeps the breaks it knows and the list of those this game broke itself, and what the adapter had listed is dropped (the pots and crates and the Babas:
  the Life policy's table is emptied and the policy is turned off while the world waits, though it stays bound; the actors may not be there when
  the game is played again, and a pot that stood beside Link in the area left must not look like one that vanished beside him in the next area). An open tick
  cancels the timer and Link's next update brings the room back at once (a refresh and a walk), so a gate that flickers for a frame costs one of each; the
  area changes it spans are fine, the layer keeps each area's breaks. A gate closed for a whole minute stops the world and forgets everything, as it always
  did, and so do the two hard stops, at once: no save loaded (the game's flags are gone) and a temporary copy (`hos_oot_coop_world_end`, called from the
  present at those two places; a closed gate of a save that is played calls `hos_oot_coop_world_tick(open, why)` and only waits). With the trace on, the log says
  once `the game is not being played: the shared world waits, for up to 60 s (breaks held N)` and, when it stops, `the game was not played for 60 s: the
  shared world stops and forgets (breaks held N)` or (a hard stop) `the game is not being played: the shared world stops (breaks held N)`.
  **A game that waits says what it is doing: loading, dead or paused.** The wait drops the owner engine, which is the part that says what a game is doing, so for the whole wait the other games would take
  this one for fit and ready, and a fight (a boss it owns, a boss only it lists ready) would be left to it. The layer therefore sends one small message, the same one the engine
  repeats every two seconds when it runs, with no listings and one thing in it: a status, and the number of its lists goes on from it. Which status depends on why the gate is closed,
  which the present tells it (`hos_oot_coop_world_tick(open, why)`): a **save that is loading** (the game's own flag) says **loading** at once; **Link's life at 0** in a loaded save (the Int the
  game keeps of it) says **dead** once it has read so for 10 s at a stretch (the owner engine's own number), after the paused of the sixth second on the way there; anything else (a menu, a
  pause, a cutscene, a scene change, a clock that stands) says **paused** after 6 s. Loading counts before dead (a Game Over's Continue loads the save again). A status is said once for each
  wait, a second apart from any other at the earliest, and an open tick starts every count again; a closed gate of less than 6 s that is not a load says nothing, and a gate that is open
  says nothing at all, a dead Link included (the death plays; the room is told when the clock stands at the Game Over screen). A game that runs again says it is fit with its first list, as
  it did before. The trace says `the game is loading a save: its status, loading, is told to the room`, `Link's life has read 0 for 10 s: its status, dead, is told to the room` and, as
  before, `the game has not been played for 6 s: its status, paused, is told to the room`, once each. A downed Link's status is the down-but-not-out engine's and is not said here. Nothing is added to the wire.
  **Not run in a game:** that the Int reads 0 at the Game Over screen (the table's copy of Link's life is rewritten from the player object's own word within a frame), and that a peer then hands
  the owner's enemies over at once.
- **A world that waits and runs again keeps its list counter (the Baba hold 2).** In the second Baba hold B's first hit on the shared Baba counted `100 units at 100% (1 players in
  the area)` while A's counted `71 units at 140% (2 players in the area)`: B, whose world had run for 17 s, believed A was not in the area, so its life of the Baba started at
  100% and the two games disagreed on the scale of the same life. A's log shows its world waiting twice before that hit: `the shared world waits: no durable ticket` about 80 s before it, and
  about 1.7 s before it `the game is not being played: the shared world waits, for up to 60 s`, followed at once by `the shared world runs`. Every wait drops the owner engine and every run makes it again, and the engine's **list counter** (the number in each PRESENT, `p.seq = ++o->seq`)
  started at 1 again. A peer takes a list only above the last one it took from that member's session, unless `COOP_OWNER_QUIET_MS` (6 s) passed since the last it took, so for up to
  6 s it ignored every list of the restarted game (`replays`) and kept that member's last area, status and listings: a status "paused" said just before the wait stayed, and
  `coop_world_players` (which counted a member only with no status and a list taken within `COOP_OWNER_LIST_TTL_MS`; it now holds a quiet member for 15 s, see the difficulty rule below) left it out of the count; owner claims, silent-owner timeouts and
  the Life percentage read the same stale record. The counter of a running engine is now **kept** (`note_seq`, with the member id and session it belongs to) whenever the engine is
  dropped, a wait or a stop, and `start` hands it back (`coop_owner_resume`, which only raises the counter) when the same member id runs again in the same non-zero session: the first
  list after the resume is above everything the peer took, so it is taken at once, even when the wait crossed the 2 s repeat of the lists, was repeated, or ended a stop. Another
  member id or session starts at 1 as before (a peer starts its record of a session again: `coop_owner_roster`), and a game with no session has no counter to continue. The replay
  rule and the 6 s quiet window are as they were. The other counters of the family were read and left: the ledger's totals and generations merge by the highest and survive a wait,
  the batch (type 8) carries no counter but the per-object epoch, and the epochs of an engine made again do start again (a Baba that the game owned at epoch 3 is claimed at 1, below the
  peer's record, and such a claim is stale), but that is not the stuck state of the list counter: a game that waits is silent as an owner for the wait plus the election's 600 ms settle, and a peer
  replaces an owner it has not heard for `COOP_OWNER_SILENT_MS`, which was 2.5 s when this was written (a Baba that the waiting game owned could pass to the other game about 2.4 s after the wait began, measured in the fixture: a wait of
  1.7 s, the peer's claim 0.7 s after the run, with its totals, which are the ledger's) and is 5 s since the grace below. The tests (`tests/coop_world_test.c`, `tests/coop_owner_test.c`) run two games over a network that loses nothing: A says
  paused, waits 1.7 s and runs again, and B takes A's first list (its `replays` does not rise), counts two players at once, no longer sees A's status, and starts a Baba life at
  the count for two players (329 left of 400, not 300); the same with two waits, with waits of 2.4, 5.9 and 7 s, and across a stop; another session or member id starts again. **Left then, done in the grace below:** the
  game that ran again has an empty record of the others too (the wait zeroed the engine), and learned each member from its next list, 2 s later at most (measured: 1,992 ms in the fixture), so a life
  it started or copied in that window counted one player; it is now given where each member was (`coop_owner_recall`).
- **An owner whose game freezes, holds or waits for a few seconds keeps its enemies (`COOP_OWNER_SILENT_MS` 5 s; the Baba hold h-baba-3).** The rule decided for the shared world: an owner counts as gone only after a few seconds of pause, not at once.
  The evidence: in h-baba-3 (`sw-baba-on`) B took all nine enemies of A's room at epoch 2 about 7 s before its first hit (`owned by member 0 (epoch 1)`, then `owned by member 2 (epoch 2)`) and A followed. No status was involved: the adapter never sets
  `CoopWorldRoom.status` (and the engine's rule is that the sender counts a pause for 6 s before it says it). A's game had frozen for 2.36 s (`A/present.csv`: one interval of 2,361 ms), its gate closed (the play clock was older than 2.5 s: `game paused` and 0.6 s later
  `game running` in the sync log), the world waited 0.6 s (`the game is not being played: the shared world waits`, then `runs`), so its engine was dropped and made again, and A claimed its enemies again 0.6 s after that (the election's settle). No batch left A in those seconds:
  A's claim came about 3.8 s after the last batch B had taken, and B, whose own game stalled for 1.5 s at the same time (`present.csv`: 1,497 ms), looked at the silence at its first frame after the stall, found more than 2.5 s and claimed. A frozen, held or waiting game sends nothing,
  to its peer that is silence whatever its cause, and the silence rule covers it; the status path is not touched, and what ends an ownership by what the owner or the roster says (a leave, a RELEASE, an area change, lost consent, a status) is still handled at once and does not wait for the grace.
  **The number.** A pause of F seconds costs the peer F plus the owner's way back: the last batch before it (up to 250 ms old), the gate's reopening (0.6 s in that hold), the 600 ms settle and the lag, about F + 1.1 s and F + 2 s at the worst. The example of a pause is 3 s,
  so the limit is **5 s** (it was 2.5 s; 4 s would clear the 2.65 s first assumed for the hold but not the 3.7 to 4.1 s B really counted, and left a 3 s pause with 50 ms to spare at the worst). It stays below `COOP_OWNER_LIST_TTL_MS` (6 s: a listing that is not repeated
  that long is gone, and the owner is then replaced anyway). A crashed owner is now replaced after 5 s, not 2.5 s; nothing is lost meanwhile (an enemy's life and kills are the ledger's, and the copy stands where it was).
  **What had to follow it, because it cut a pause short.** (1) `COOP_OWNER_SELF_TTL_MS`, how long a game's own listing lasts when its walk does not renew it, 3 s to 6 s: the adapter runs the engine's timers in the frame before the walk lists, so a game that had been stopped for more than 3 s dropped
  everything it owned at its first frame (a RELEASE; the peer took it and the owner got it back at epoch 2). (2) A world that waits drops its engine, which then knew no member's area until that member's next list (2 s at most): its first claim and its batch go to the members known to be in the area, so
  they reached nobody for that long and the peer's silence grew by it. The layer now keeps where each member was and when its list was taken (`CoopWorld.recall`, filled when the world starts to wait, forgotten by a stop) and gives it to the engine made again (`coop_owner_recall`, after the roster) for a
  member that is accepted, in the same session, and not heard from since; the status and the listings are not given back (the member's next list says them), and a record as old as a listing lasts (`COOP_OWNER_LIST_TTL_MS`) is not either. A game that runs again also counts the others in the area at once now, not 2 s later.
  Measured in the fixture (two games, nothing lost, 24 phases of the 250 ms batches and the 2 s lists): a world that waits 3 s moved the Baba in 17 phases with a limit of 4 s and none with 5 s and the recall (3 s with 5 s and no recall: 3 phases; 3.5 s: 9); the longest silence the peer saw after a wait of 3 s was 3.92 s, of 4 s 4.90 s.
  **No wire change:** a timeout is not a message, so the co-op version stays 7 (`r24`); a build with the old 2.5 s and one with 5 s still play together, and the one with the shorter limit takes the enemy first (the other follows its claim). **Not changed:** the peer's own stall is not credited (the messages that arrived while its game was
  stopped are taken, up to 24 a frame, before its timers run, so it hears the owner's claim first); a game gone for longer than the limit is replaced as before; the hand-over rule. Tests: `tests/coop_owner_test.c` (pauses of 2.65 s, 3.5 s and just under the limit, the silence counted from the last word, a longer silence, a leave that is not delayed, the conditions of `coop_owner_recall`) and
  `tests/coop_world_test.c` (two layers: a game frozen, a world that waits, the pattern of the hold with the peer's stall, a game gone for good, a leave after a pause, what a wait does not give back), with their mutations (`tests/test_coop_owner.py`, `tests/test_coop_world.py`).
- **A first run says what the walk sees (`HOS_COOP_TRACE=1`).** The game side finds its pots and crates by walking the game's live-actor registry from
  Link's own update. With the trace on, the first walk in each area and then one walk every 10 s is a **census** of the whole registry, whatever the walk
  lists, counted step by step so that a run that lists nothing says which step fails: `census in <area>: locked, nodes (depth), entries (bounded), unreadable,
  states 0-1:a 2:b 3:c 4:d 5:e 6:f 7+:g, printable, Link seen (state), puppets, family-named by state 3:a 4:b 5:c 6:d (any state), shaped (other-named)`,
  then `census names`, 24 distinct file names (31 characters of each) with their count and the state of the first, eight to a line, `census shaped like
  a breakable and not family-named`, and `nearest to Link`, the 12 actors in state 2 and above nearest to his place, six to a line. Every line stays under
  400 characters. `Link seen 1` (and `puppets` once a body is shown) is the proof that the walk reads the registry at all; `entries 0` says it read nothing.
  The ordinary summary line carries the entries the last walk visited, the last census's counters (`the last census in <area>: entries, in state 4,
  family-named (in state 4), shaped like a breakable, Link seen`, or `no census taken` without the trace) and `breaks held N`, the layer's count of breaks in
  this game's area (what this game knows; it is not `kept N of the room's`, which counts only what the room told this game). A game that is given the area's
  set (a SET with a break or a kill in it, sent to a member: a newcomer's ask answered, or a periodic comparison that found a difference) is a trace line:
  `member M is given the area's set: B breaks, K kills; breaks held N`. The numbers decide nothing: nothing is listed, written or told because of them. A second
  summary line (the log buffer is 1,024 bytes) says what the Babas did: `enemies listed, hits counted (lost), lowered, written 0, removed, refused, kills asked
  (told, refused); the Life policy was asked N times, held N at 1 and saw N losses (N by its second path); hand-overs given and taken; the last walk saw N named
  Dekubaba (listed, with no placement, with no life component, with no death component)`.
- **A break is written into the pot's life, and only a death already requested stops that.** A pot or a crate the room has broken is broken the game's own
  way: its life value is written 0 and the game's own step starts the death. The one thing read from the death component's flags (at +0x20 of it) for
  that is bit 14 (a death was requested: it breaks by itself, nothing is written) and the life already reading 0. No other bit is read for a decision:
  the two real games of the second hold (h3) listed their pots with the word `0x0`, so bit 13 is **not** an "armed" flag (that was an inference from
  reading the code, and the game disproved it: a write gated on it was refused and the pot fell back to the generic delete, with no drop and no effect).
  The Baba's death is written by the same rule (a Baba whose death is requested or whose life reads 0 is not written, and no other bit is asked: an idle
  Baba's word is expected to read `0x0` too, which the first Baba hold will show in `lists an enemy ... death flags 0x...`).
  What a sword, a bomb or a throw leaves in that word, in the life and in the registry is **not known yet**; with the trace on, the next run says it: each
  time a listed breakable's death word or life differs from the walk before, `placement H: death word 0xA -> 0xB, life X -> Y` (also after the room's write);
  a listed breakable that leaves the registry says `placement H: left the map (last seen: death word 0xA, life X, N ms before)`. While a listed
  breakable's word or life changed in the last half second, or a room break is being carried out, the walk is every 33 ms instead of every 100 ms, so a
  short death is seen. The `refused` counter counts only what the writer or the capability said no to (once for each breakable), not a write that was only
  deferred and not a pot whose word reads 0.
- **Difficulty by the number of players in the area** (rule 51 `coop_difficulty`, **built** in the layer: signed, 0 off and the default, 1 on;
  absent, negative or any other value is off): a shared enemy has 100% of its life plus 40% for each accepted member in the same area beyond
  the first (this game counted when it is fit), at most 400%: 2 players 140%, 3 players 180%, 4 players 220%, 8 players 380%, 9 or more 400%.
  The percentage is fixed when the enemy's life starts and never changes during it, so a player who joins or leaves neither heals nor kills it; each
  game scales its own hits by the percentage it fixed (units above: a hit of 2 at 140% counts 142 of 200, a hit of 1 at 400% counts 25). The numbers are
  the other project's starting point, described and not copied, and are **not measured here**: two players do not both stand in reach of the same enemy
  all the time, so +40% is a guess meant to keep a fight both join shorter than alone and one only one fights longer, not a slog.
  **A fight has one percentage, its owner's, and a player who goes quiet for a few seconds still counts for it.** Every game must count a hit the same, or the room has no
  fight: if each game counted the players by its own sight of them, a game that stalled for 6 seconds would count one player where another counts four (a list lasts 6 seconds,
  so a quiet game drops out of the others' view), and the games would fix 100%, 180% and 220% for the same enemy and kill it in three hits that five would have taken. So
  (1) the **owner** of the enemy counts the players when its life starts, at the first hit of anyone, and tells that percentage to every game that lists the enemy (the SEED
  above): a game that is not the owner takes the owner's percentage for the life from then on, and its carry starts again; (2) a game that is not the owner and strikes
  before the owner's percentage has reached it (the owner's life starts with that first total, and its seed follows within a fraction of a second) counts that hit
  at the percentage of its own count, which is the owner's whenever the two count the same members, **marked provisional** (`hits_provisional`, and a trace line
  `(provisional: this game does not own it and the owner's percentage has not reached it)`); when the owner's percentage arrives it replaces the provisional one, a different one
  is counted (`pct_replaced`), and the hits already counted keep their units (a total never goes down). A game that becomes the owner of a provisional life (the owner left)
  keeps its percentage: it is the life's now; (3) a member that **goes quiet** (a stalled game, lists that did not come) still counts, in the players of an area and in the
  members that list a boss, until **15 seconds** after its last list (`COOP_WORLD_COUNT_GRACE_MS`), unless it left the room, changed area or says it is loading, paused,
  dead or downed: those stop counting at once. The 6 seconds of a list stay what they were for the election (`COOP_OWNER_LIST_TTL_MS`: who may own an enemy is a question of who is
  there now, and a game not heard for 6 seconds is not elected); the 15 are for counting only. No message and no field changed (the SEED already carried the percentage), so
  builds of version 8 from before and after this change connect and play, but the earlier one counts a quiet member for 6 seconds: **do not pair them in a run that measures this**.
  Not measured in a game: a run has to show no provisional hit that differs (`pct_replaced` 0), at most a few provisional hits for a life, and the same percentage in every game's trace.
- **The damage Link takes by the number of members** (rule 52 `coop_damage`, **built** in the layer and the game side, fixtures only; signed, 0 off and
  the default, 1 on; absent, negative or any other value is off; it needs rule 48 with enemies or bosses on, as the percentage above does): each game
  multiplies the damage its own Link takes by 100% plus 20% for each member beyond the first, at most 200% (two players 120%, three 140%, six or more
  200%), and in the fight of a shared boss 240% at most (the members that list her, so eight members). The count is the `n` her life was fixed for (the owner's
  count of the members that list her, a quiet one counted for 15 s) while her life is started and a copy of hers is in the fight, and the players in the area otherwise (a quiet one counted for 15 s too). The scaling comes after the player's own Damage
  taken option and is not applied to healing or to Protect hearts. The part of a hit the percentage cuts off is carried to the next hit, so over a
  fight the damage taken is exactly the points times the percentage: at 120% five hits of one quarter heart cost 1, 1, 1, 1 and 2. A closed gate, the
  rule off or nothing shared leaves a game's damage its own at once. The game cannot tell which enemy hurt Link, so in a boss's fight every hit counts at
  the boss's percentage. This is **not measured in a game**: what a run has to settle is listed in the local run plan.
- **New message kinds, new version.** Kinds 11 and 12 raised the co-op version together with the pool record's `chest` field, once for this build (version 7, `r24`); the owner's batch and the enemy messages, the first of which the Deku Baba's game side sends, went out under the same number. The ledger's SEED (type 21: the owner's totals of every player and the life's percentage, also a hand-over's state) raised it to 8 (`r25`), the first change of a message after the world shipped; the same number carries the RESET (a DELTA of kind 4) that the layer's boss life gained after it.

### Reserved numbers

Every new rule defaults to 0 and **absent means off**. Numbers in use today are 16, 18–21, 30–48, 51, 52, 57 (`coop_clock`), 64, 66 (`coop_story_scenes`), 72, 80, 83–99 and 101.

| Rule | Key | Reserved for |
|---|---|---|
| 48 | `coop_world` | **built:** bit 1 breakables (a pot, a crate), bit 2 enemies (the layer, and the game side for the Deku Baba: one life, one owner, one kill; both run in two games), bit 32 bosses (the layer and the game side for Queen Gohma: one shared life, one owner, one kill, her death the game's own routine's; fixtures only, no game has run it; a fight no ready game is in for 20 s ends without a death). Reserved: 4 drops, 8 enemy shots, 16 made objects. Local opt-out: `coop_world_share=0` or `HOS_COOP_WORLD_SHARE=0` |
| 49 | `coop_dungeon` | bit 1 held played events, 2 live events, 4 platforms |
| 50 | `coop_boss` | bit 0 intros together, bit 1 move me into a fight |
| 51 | `coop_difficulty` | **built:** 1 gives a shared enemy (the Deku Baba) +40% life for each extra player in its area (at most 400%) and a boss (Queen Gohma, layer and adapter, fixtures only) +100% for each extra member that lists it (at most 800%), fixed when its life starts and the owner's for every game (a member that went quiet still counts for 15 s); 0 and absent are off |
| 52 | `coop_damage` | **built (fixtures only):** 1 makes the damage each Link takes +20% for each extra member (at most 200%, a boss's fight 240%), with the cut-off part carried to the next hit; 0 and absent are off |
| 56 | `coop_downed` | **registered (0 or 1, default 0):** the down-but-not-out player; 1 turns it on, 0 and absent are off. 58 and 59 are its bleed-out seconds and revive hold; the game side is the next work |
| 58 | `coop_downed_bleed` | **registered (10 to 240, default 45):** the seconds a downed player can be helped before the bleed-out ends |
| 59 | `coop_downed_hold` | **registered (5 to 100, default 30):** the seconds, in tenths, a friend holds A beside a downed player to help them up |
| 60 | `coop_voice` | proximity voice |
| 61 | `coop_downed_spectate` | **registered (0 or 1, default 0):** 1 lets a bled-out player watch a teammate and come back instead of being out; it counts only while 56 is on; 0 and absent are off |
| 62 | `coop_downed_hearts` | **registered (1 to 80, default 12; taken, it was reserved):** the quarter hearts a revive gives (the engine's `revive_life`); no more than the player's own hearts |

Presence bits (rule 99) in use: 1, 2, 4, 8, 16, 64. Reserved: 32 colours, 128 sounds, 256 Epona (`COOP_PRESENCE_SUPPORTED` widens with each).

`coop_gameplay.h` version 5 has ten writer slots (version 4 had six), each with one capability and one fixed payload size (in-process only, no wire effect):

| Slot | Writer | Capability |
|---|---|---|
| 0 | PROGRESS | durable |
| 1 | BODIES | presentation |
| 2 | WORLD | durable (a killed enemy or a broken pot can reach the save) |
| 3 | CLOCK | durable |
| 4 | TRAVEL | temporary |
| 5 | KIT | temporary |
| 6 | SHOTS | temporary |
| 7 | EVENTS | durable (played room events reach the save) |
| 8 | DOWNED | durable (a revive's life reaches the save; the temporary capability is Go to friend's and needs rule 64) |
| 9 | spare | |

### Credits for ported work

Co-op's shared world follows the work of daurosk (`daurosk/oot-remake-multiplayer`), used with the author's permission. His repository is
licensed under the GNU General Public License version 3 (its `LICENSE` file), and many of its files are marked
`SPDX-License-Identifier: GPL-3.0-or-later`. Except for the translation in the last row, no code of his is copied here: what is taken is the shape and the numbers of his design, as a
description. Of the five files named in the first two rows, `server/world.cpp` and `lichii/hook/coop_drops.cpp` are marked GPL-3.0-or-later in his project;
`server/session.cpp`, `server/session.hpp` and `docs/objects.md` have no notice of their own: they come from his project, which has the
GPL version 3 licence and whose other files are marked GPL-3.0-or-later, and are used with his permission. The same at 866b2b86 and at
0.11.2 (dbb31c81).

| Our file | Their file at 866b2b86 | Their notice | What was taken |
|---|---|---|---|
| `host/coop_owner.[ch]` | `server/session.cpp`, `docs/objects.md` | none in either file (no SPDX line at 866b2b86 or at dbb31c81): from his project, licensed under the GPL version 3 (its `LICENSE` file), whose other files are marked GPL-3.0-or-later; used with the author's permission | the thresholds of the hand-over rule and the sequence owner, epoch, ask, state, claim, as a description; no code |
| `host/coop_ledger.[ch]` | `server/world.cpp`, `server/session.hpp` (`dead_`), `lichii/hook/coop_drops.cpp` (`DROP_ASK`) | `server/world.cpp` and `lichii/hook/coop_drops.cpp`: `SPDX-License-Identifier: GPL-3.0-or-later` (at 866b2b86 and at dbb31c81); `server/session.hpp`: none, from his project as above, used with the author's permission | the shape of the retained world and of the newcomer's ask, as a description; no code |
| `host/coop_downed.[ch]` | `lichii/hook/coop_dbno.h`, `lichii/hook/coop_dbno.cpp` at dbb31c81; the loading rule, the last-standing route, the spectate and respawn rules and the threat message at 00ed8297 (v0.11.4) | `SPDX-License-Identifier: GPL-3.0-or-later` in both files, the same at both commits; the translated files carry that line and this note | the rules of a downed player, translated to C and fitted to this co-op's consent rules (the file headers name what); his game-side file (`coop_dbno_game.cpp`) and drawing are not used: `host/oot_coop_downed.c` and `host/coop_downed_room.[ch]` are written here |
| `host/oot_coop_downed_hud.[ch]`, `gpu/vk/vk_coop_downed_hud.[ch\|cpp]` | `lichii/hook/coop_dbno.cpp` (`coop_dbno_draw`) at dbb31c81 | `SPDX-License-Identifier: GPL-3.0-or-later`, the same file as the row above | only the idea of the three situations the screen shows (down with a time and the helper's ring, watching, holding to revive); his drawing code is not used, and the words, the numbers, the layout and the code are this project's own |

## Down but not out (engine only)

**What it is for players, in plain words (the revive, the respawn beside a friend and the spectator camera now run in pairs of games; the crawl is not implemented).** At no hearts you are not dead if a friend is still standing: you are
**down**. You crawl slowly, nothing hurts you, and a clock counts your bleed-out time (45 seconds by default). A friend who stands
beside you and **holds A for 3 seconds** helps you up with 3 hearts, and nothing can hurt you for 2 more seconds. If nobody comes in
time, **and the room allows watching**, you stop crawling and **watch a friend who is still standing** (A: the next friend). Once no
enemy has been near the friends standing around the one you watch for 3 seconds, you are moved beside them and get up with 3 hearts
(or at the start of your area if they cannot take you, or where you lie if nothing is near you). If nobody is left standing for 3
seconds, everyone's game runs its own game over, as without co-op (a fairy in a bottle still saves its player). A friend who is only
passing through a door or a loading zone counts as standing. **A room has to turn this on** (Room rules, off unless its maker signed
it), and may turn the watching off: then a bled-out player is out and the game's own game over runs, as before.

**The rules (registered with kind 23: rows of the Room rules page, signed by the maker, absent is the default).** Rule 56 `coop_downed` is
the mode (0 or absent: off; only 1 is on); 58 `coop_downed_bleed` and 59 `coop_downed_hold` are the bleed-out seconds (10 to 240, default
45) and the revive hold in tenths of a second (5 to 100, default 30); **62 `coop_downed_hearts`**, taken here (it was reserved), is the
quarter hearts a revive gives (1 to 80, default 12, and no more than the player's own hearts). **Rule 61 `coop_downed_spectate`** is
new in this work: 0 or absent: a bled-out player is out; 1: he watches and comes back; it counts only while 56 is on, and any value but
1 is off. 61 was the next free number in `reports/coop-next.md` and in the reserved-numbers table of this document. **Default: 0 for
56 and 61** (the house rule: every new rule defaults to 0 and an absent rule is off, so a room that signs nothing keeps the game's own
death); the numbers 58, 59 and 62 only matter while 56 is on. Turning 61 on by default once 56 is on is a later, one-number change in
the registry row, to be made only after a game run has proved the spectating and the respawn. `coop_downed_room_rules` reads the five
from the signed list (`host/coop_downed_room.h`).

**The message (kind 23, co-op version 9, r26).** One byte of type, then the fields, and the sender is never in the bytes (it is the
member the session says sent it): a **status** (type 1, 6 bytes: the state 0 up, 1 down, 2 out, 3 watching; the time left in tenths of
a second as two bytes, low first, at most 2400 and only while down; the number of the member who is reviving, 0 for none and only while
down; the progress of the ring, 0 to 255, and 0 when nobody is reviving), a **revive** (type 2, 3 bytes: the target, a member's number,
and whether the hold goes on, 0 or 1; sent to the downed player only) and a **threat** (type 3, 2 bytes: 1 when an enemy is near the
sender's Link, else 0). A parser takes an exact length of a known type with values a machine can send, and nothing else;
`coop_downed_parse` returns a message with no sender, and the room layer puts the sender in from the session. A game of version 8 does
not know kind 23, so the two refuse each other in words.

**What exists.** `host/coop_downed.[ch]` is the rules of a downed player, translated from daurosk's `coop_dbno` (see **Credits and
ports**) and tested with no game and no socket. `tests/coop_downed_test.c` runs the rules one by one, then the hostile numbers a member
can send, then two and three games and a reviver over a delayed lossy link, half of the random worlds with the spectate rule on, with
an oracle worked out in the fixture from the inputs (its own counts of the wipe, the quiet seconds, the moves and the watching), and
`tests/test_coop_downed.py` compiles it with GCC or Clang under the address and undefined-behaviour sanitizers, runs the thread cases
under ThreadSanitizer, and compiles deliberately broken copies of the engine, each of which must fail. The game side is `host/oot_coop_downed.c`
(see **What the game side does**, below). The room's side is `host/coop_downed_room.[ch]` (Longshot's own, with no game, socket or clock): one `CoopDownedRoom` holds the
machine, the roster of what the others said, the reviver, the threat teller and the life guard; it takes a message of kind 23 from the
member the session names, and turns one frame of what the game gives it (the life, the place, the pad's A, the others as the game shows
them, how a move went) into what the game has to do (a life to write, the messages and who gets them, the pad mode, the revive we hold,
the camera and the moves of a spectator). `tests/coop_downed_room_test.c` runs it (the rules, the messages it may and may not take,
one frame, who stands for the guard, and two games through their own messages: a hit and a revive, a bleed-out into watching and the
respawn) and `tests/test_coop_downed_room.py` breaks it 121 ways, each of which must fail.

**What the game side does (run in a pair of games: the revive, and the get-up after the bleed-out, passed).** `host/oot_coop_downed.c` reads Link's Life component as the shared world's layer
does (`[[actor+0x270]+0x2b8]`, the life cell at `+0x1c10` and its quarter hearts at `+8`, the maximum's cell at `+0x1c18`, used only when it reads like
quarter hearts), answers the Life policy for a loss on Link's own life cell (`policy_before` in `host/oot_coop_world.c` asks it first; the hits layer
asks the policy while either the world or this layer wants it, `hos_oot_hits_guard_on`), writes the life of a revive, a respawn and the put-back through the
DOWNED writer (slot 8, durable: only on a normal save the room accepted in full; a busy owner is retried and a write older than 3 s dropped), takes kind 23 only behind the member's ticket, and
filters the pad in `npad_states` while keeping the player's own A for the reviver. It is on only while the maker's rule 56 is 1 and the room is
accepted. The places of the others come from the presence layer: **rule 56 or rule 61 signed with 1 implies the presence place bit** (`coop_presence_permissions` in `host/coop_state.h`, used by the Co-op tab and the presence capability), whether or not the maker signed Friend information. The place is the area's name only, so a revive (within 2.5 m) also needs exact positions: turn on bodies or arrows in Friend information. A member whose pose is not readable, is loading or shares no precise position has no place and is not revived; a place read a moment ago is kept for 1.5 s. Test
switches: `HOS_COOP_TEST_DOWN=<n>` (a lethal hit through the guard at Link's n-th update with a friend standing: the updates are counted only while the guard stands) and `HOS_COOP_TEST_HOLD=1` (A counted as held).
**Status.** In a pair of games (two cases, each judged by a reader over both logs) a player forced down by the test switch went down with a quarter heart, a friend beside him
who held A revived him with the rule's hearts after about the revive hold, and, with nobody holding, the bleed-out ended at the rule's seconds and he got up with the rule's hearts after the quiet
seconds, where he lay (the move was refused in that build). **The respawn warp for the same map was then run in a pair of games and worked:** a watching player was put 1.25 m from the friend he watched (along its heading, 0.1 m up, as Go to friend places a traveller), through the DOWNED writer, so the room's rule 64 does not gate it; the move is done once his Link reads near the place (0.2 s later in the run), and the games' pose traces showed the jump to about 1.25 m from the friend. It needs that friend's exact position (see above). A friend in another map, a game that refuses or moves him away, a place older than 1.5 s or a busy owner fail the move, and then the player is taken to **the entrance of his own map** when it has one: the game's own map change to the start position of the host's destination list for his map and age (the Go to friend proofs cover two maps, Kokiri Forest and Hyrule Field; the game has no table of respawn points that the function map describes, so any other map has no entrance), done once Link's updates have stopped for the load and no event or load has shown for 0.75 s after them. **That entrance move was run in a pair of games and worked:** the watched friend stood in Hyrule Field, the move beside him failed ("it is in another map"), the player was taken through the map change to the start position of Kokiri Forest, the game logged him back at the entrance 8.6 s later and he got up with the rule's hearts; the pictures show the starting house, the load and the forest's start. The runner's log classifier counts the deliberate "the move beside member 2 failed" line as an error, so that run's runner verdict reads fail while every row of the reader passed. With no entrance (any other map) he gets up where he lies. **Open:** the crawl pose (a downed player is slowed by the stick limit
but plays no crawl animation) and the enemies near (the threat message says 0) are not implemented. **The spectator camera was run in a pair of games and worked:** while a player watches a friend whose place is fresh in this map, the gameplay view (`hos_oot_free_view`, the debug free camera's hook, which that camera overrides when it is on) is a third-person look at that friend (`host/oot_spectator_view.h`: the eye 2.5 m behind him along his heading and 1.5 m up, looking at his chest); the game logged it following the friend for the three quiet seconds and giving the camera back, and the pictures show the friend from above and behind. **It has no collision:** the function map does not say where the game's physics world is or how a ray is cast against it (only that such a cast exists), so nothing pulls the eye in along the line to the friend. The first run's eye (4 m behind, 2 m up) sat behind a pillar in the small starting house, so the eye is now kept nearer; that is a mitigation, not a collision check: in one windowed look at the nearer eye the starting house's pillar still stood between the eye and the friend (his name drawn through it), so a real ray cast remains the fix. A friend in another map or with no fresh place, and every other moment, leave the game's own camera. The Co-op tab's players rows say who is
down, watching or out. `tests/test_oot_coop_downed.py` runs the layer against a synthetic guest with broken copies.

**Known limits of the clocks (seen in windowed runs).** The bleed-out clock runs on Link's own updates, not on the wall clock: a downed player who opens the game's menu (the game pauses) does not bleed
while it is open, and the respawn's quiet seconds wait the same way. A friend whose game is paused or has its menu open is told to the others as loading, and a loading friend counts as standing for up to 120
seconds (so his pause does not wipe the room, and does not let the other player die in the meantime). The forced-down test switch counts its updates only while a friend stands, so a friend's open menu delays
it by about the time it stays open. None of this is a bug of the layer; it is what the rules of the engine say and a player may notice it.

**The HUD (drawn in the window's own pass; looked at in three windowed pairs of games: a downed player, his helper's ring filling while the clock stands, a watching player, and the reviver's prompt).** While a player is down, a box at the foot of the picture says "You are down 0:41"; while a friend helps him up it also says
"<name> is helping you up" and a ring fills as far as the help has come. A watching player sees "Watching <name>". A player who is up and stands beside a downed friend sees "Hold A to revive <name>" and the ring of that
help, drawn only while the help is his own (a ring that is another friend's help is not shown as his). The words are English, as the Co-op tab's status words are; names are drawn as they are, never translated and never
as a format. Nothing is drawn while rule 56 is not signed with 1, and then the renderer pays one atomic read a frame. The numbers come from Link's own update (`host/oot_coop_downed_hud.[ch]`, fed by
`host/oot_coop_downed.c`) and are shown for 400 ms after the last update, so a game whose Link stops updating (a load, the game's own menu) loses the HUD at once; `gpu/vk/vk_coop_downed_hud.cpp` draws it, and nothing is drawn
while Longshot's own menu is open. `tests/test_oot_coop_downed_hud.py` (the numbers and the hand-over), the adapter fixture (what Link's update gives it) and `tests/test_coop_downed_hud_renderer.py` (the drawing, with a
recording draw list) run each with deliberately broken copies.

**What it decides.** With a teammate up, a hit that would take the last quarter heart leaves a quarter heart and downs the player (the
life guard, asked by the game's own Life step); a downed player crawls (a stick held to 30 percent, only the pause buttons and the
camera), takes no more damage and bleeds out; a teammate who is up, in the same map and within 2.5 m (a little more for the downed
game, which sees the reviver through a puppet) holds A, which the downed player's game counts, so that both see one ring; a full
hold brings the player up with 12 quarter hearts and 2 seconds in which nothing is taken, and the bleed-out stands still while the
ring fills. Bled out with 61 on: spectating (state 3 of the status, a quarter heart kept, nothing taken); with 61 off: out, which
writes life 0 and leaves the game's own death to run. Nobody standing for 3 seconds is out in either case (the wipe wins when it
falls in the very frame of the bleed-out). Alone, with the rule off or absent, or without a Life step that asks the guard, death is
the game's. The mode is **off unless the room's maker signed it with 1**: `coop_downed_rules(on, bleed_s, revive_tenths, revive_life,
spectate)` takes the signed values, treats a value that is absent or not 1 as off, and brings each number within its limits. A status,
a revive or a threat that a member sends is checked before anything is kept; one from oneself, from no member, with a state, time
or flag that no machine sends, or naming oneself as the reviver is dropped.

**The last one standing** with nobody to revive him (the guard is off, the game's own death runs) is not out the moment his life
reads 0: a fairy in a bottle reads 0 while it brings him back. He is out, and says so, when his Link is gone (the game over screen, a
reload) or the life stays 0 for 8 seconds (`COOP_DOWNED_DYING_US`, **not measured here**: a fallback only, the game over screen is the
sign). The teammates who are all down are then wiped three seconds after he says out, and not before.

**Spectating and the respawn, as the engine has them.** The watched one is a member who is not us, up and in a map: the nearest in
our map on the first pick (else the lowest number), kept until a press of A (which goes to the next by number, round again), re-picked
when he goes down or loads. The camera is told every frame (the hooks struct: who, whether it can follow, where he stands from us)
and once when it ends. No enemy near him or anyone standing in his map for 3 s (`COOP_DOWNED_QUIET_US`: the count starts when
spectating does, so it lasts at least that long, and restarts on any enemy) asks the game to move the Link beside him; a refusal, a
failure or no answer in 20 s asks for the entrance of the Link's own map; if that also fails he gets up where he lies only when no
enemy is near him, else he keeps watching and it is tried again after another quiet 3 seconds. The numbers (3 s, 20 s, 6 s of a threat's
life, 15 m and 8 m, 3 hearts) are the other project's and are **not measured here**. A threat nobody told of, or older than 6 s, is
unknown and never holds a respawn back.

**What the game side needs (none of it is written):**

- **The Life step.** `patch_life` (`nx2/oot_patches.py`) already brackets the damage and the heal sites of the Life step and asks
  `hos_oot_hits_before` (`host/oot_coop_hits.c`), whose life policy slot is unbound. A policy bound there can hold a lethal hit back,
  which is `coop_downed_life_guard_step` (the policy runs on guest worker threads, so it recognises our own Link by the Life
  component the frame recorded). It cannot take more than the game asked, and a revive needs a raise: a dispatcher on the one slot, and
  either a heal path or the DOWNED writer in `host/coop_gameplay.h` (slot 8, durable), behind rule 56
  (`coop_downed_lowering_ask` carries the ask and the write after 250 ms that the step did not take). Whoever binds the slot (PvP, the
  damage scale, boss holds) must compose with this one. The Life component's cells are rows of the function map.
- **The crawl** (a function-entry patch asking the game's own crawl and skipping its other requests: the verb is to be established
  in the game's code, the other project's number is a lead only), and the keys for the shield and for "enemies ignore you" (only if
  wanted: in the shared world each game's enemies run their own AI against their own Link).
- **The pad.** One hook in `npad_states` (`host/nn_hid.c`, after the chat-focus filter) applies `coop_downed_downed_pad`,
  `coop_downed_spectator_pad` or `coop_downed_reviver_pad` by the machine's mode and publishes A as the player holds it (the reviver's
  `button` and the machine's `button`). The bits are the Switch's (A 0, plus 10, minus 11, the stick directions 16 to 23).
- **Presence.** `in_game` is a Link in a map (the position message's in-the-world flag); `loading` is a Link that exists and is
  between maps (a door, a loading zone, a travel, a pause: a save in play and the Link not in the world), which counts as standing for
  the wipe and the last stand while the teammate stays connected and has been loading for no more than 120 s (`loading_us`, counted by
  the caller; `COOP_DOWNED_LOADING_CAP_US`, **a cap of ours, to be measured**: a loader stuck for longer is not passing a door and stops
  counting), and neither revives nor is watched; a
  teammate on the title screen is neither, and does not count. "No event has control" (`able` of the reviver) is the event holder's
  word (`host/oot_coop_players.c`).
- **The camera, the warp and the enemies.** The hooks struct (`CoopDownedGame`): `move_beside` (the Go to friend travel, which needs
  a result and does not yet reach the entrance of the player's own map), `move_entrance`, `moved`, `enemy_near` (an alive enemy of the
  game within the reach, from the shared-world adapter's lists) and `camera` (a shift of the game's own camera by the offset). The
  dungeon-room rule for "out of sight" is the game side's.
- **A wire kind and the rules (done in this work, game-free).** Kind 23 carries the 6-byte status (told at 2 a second while downed, 10 a
  second while the ring fills, at once on a change), the 3-byte revive (5 a second while held, to the downed player only) and the
  threat, with the rules above and the co-op version bump; the room layer (`host/coop_downed_room.[ch]`) takes a member's message only
  as a receiver would (the session's member number, the three `_valid` functions) and keeps statuses and threats in a `CoopDownedRoster`
  whose `self` is its own member number.
- **The screen and the words.** The ring, the clock (`coop_downed_clock`), the caption ("watching Saria", "(out of sight)"), the chat
  notices and the rules line and their translations are presentation of the game side; none is ported.
- **PvP's write.** A write of our own past the Life step (`host/oot_coop_pvp.c`, when the game's hit did not come in time) must go
  through `coop_downed_guarded_write`, as their player report 34 shows; PvP stays off today.
- **Proof in a real session.** Two games: down by a hit, a revive by a held A, a bleed-out into spectating, a respawn beside the
  teammate, a hit on a downed player, a fairy after out, a load and a reconnect while downed, the rules signed on and off (and 61 off
  alone). The fixture proves the rules; only a session proves that the Life step, the pad, the camera and the warp do what they were
  built for.
