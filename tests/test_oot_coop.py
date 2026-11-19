"""host/oot_coop.c, co-op's progress sync on the game's side, without the game: its reader, classification, apply rules,
table check, guest calls and gate, cut out of the source by their text and run by tests/oot_coop_test.c on a made-up
flag database in a fake guest memory (a getter and setters stand in for the game's):

- the classification from the entries' reset kinds, save file and default, and the struct memberships: progress, items,
  songs, quest items, key, rupee and ammunition counters; temporary, other-file, option and per-player flags left out;
  a table slot found by probing; a damaged entry index or a container outside the guest skipped, not read;
- the schema follows the classification (a flag classified otherwise is another schema);
- what one player's game owns is not shared (68 flags beside the boss six and the age: the places a room graph sets true and false as
  Link comes and goes, the Water Temple's Dark Link room and other sides, the records of a failed try, the unnamed room Bools that are one
  player's refills, the flags the game's own logic sets and clears, and the eight Great Fairy fountain visits): every one of them, made up as the real entry (a saved Bool, reset by a new game, file 0, default 0), is left out
  while the same entry with another hash is progress; each hash is the hash of its name, is once in the list, and the list holds nothing
  else; one that is also a member of a shared struct is not shared by that path; the schema is another than the table that shared them
  (games of this head and of the one before do not merge); and no other source of the program names a listed hash (a flag that
  something else needs shared stays out of the list), but the age, which the debug tools read and set through the game;
- the apply rules: a flag only set, never cleared, a Bool only to its "changed" value (false for one that starts true),
  a count only raised and never past the game's counters (999, small keys 15), another category or a value of another
  kind refused, a pool counter written to the pool's value within its limit; the engine's limits the same;
- a pool write held back while the game's own set of that counter waits on its ring (or the ring does not read);
- the game's set routines (SetBool f_806a2b20, SetInt f_80183b70) called with the manager, value and hash, and the
  guest's registers as they were afterwards; the getter likewise;
- the table checked against the game's getter before anything is shared (a table that reads otherwise is refused);
- the gate: nothing read while no save is played, on the title screen (its event flow opened), while a save loads, a
  scene changes or the play clock stands, or while Link is not in the world;
- the event hold: while an event plays in this game (the event manager's current event, or a manager that does not read) the present
  reads and sends this game's flags and sets none of the room's, sets them the frame after it ends, and after five minutes of one
  event sets them while it goes on, once, with a line (the next event is held again from its start; a pause menu or a load in
  the middle ends the count); with an engine that owes values the log says how many wait and how many were set at the end, and
  says nothing for an event that held nothing;
- independent area and total clocks: an area reset keeps the real engine's acceptance/copy; another slot, the same
  slot through the title screen, a load whose file was not seen, and a new game each need a new offer and a copy before application;
- Game Over's Try Again (the same file loaded again with no title screen between: the play clock back, the loading Bool, a scene
  change, the file read twice by the loader) through the real present with two real engines: the room's acceptance, its offer's
  number, the copy of the save and the friend's place in the accepted mask stand, no copy is made again, nothing is applied
  while the game loads, the friend's flag the save lost is handed again, and the files this game played (the one it loaded and
  the ones it wrote) are one save while a file it never played, or a title screen between, is another;
- the switch: progress sync on at the game's start by HOS_COOP or by coop= in the options file (the environment wins),
  or later, when the session first calls back (co-op switched on in the Co-op tab: its thread runs only then); the
  session's hooks registered at the first present whether co-op is on or not; switched on after the title screen came
  back, nothing read until a save is loaded; the read-only probe alone shares nothing;
- a beaten boss, for all eight bosses (tests/oot_coop_boss_checks.h): the fights' flags and the end set's besides its proof are in no register, the proof
  is, and no heart container flag or the age is in a set; the room's proof flags are held back one by one and a set is given only when the whole proof is
  here, in one ask, in the list's order, the quest's step last and only upward, once, outside the boss's dungeon and the dream world and in no event, with
  room in the game's rings for all of it; a game that fought and won itself is not given it again; a flag or step this game lacks skips the set whole,
  counted; a new save or another room forgets what the room gave; two real engines carry the proof as separate values;
- the magic meter: a room's size is never set (neither is the magic: PlayerStatus.MP, which the game writes back at every frame); the progress writer
  notes the size and Link's update (the mend's payload, run by hos_oot_coop_meter_update under the progress ticket, tested in
  tests/test_coop_gameplay_progress.py) gives the game's own pickup by name: the Magic Meter for a room's 240 to a player with none, else Double Magic
  (a room's 480 to a player with none: Double Magic at once, which fills from size 0), only upward, after each give a wait for the game's drain, at most six
  gives, not while an event plays, a ring is full or the manager changed, and a rebind drops the size;
- the ocarina's piece: the name pushed into PlayerStatus.EquipOcarina is not what takes the ocarina out (the game puts it into Link's equipment only when it is
  asked for the accessory kinds, f_82e16c80 kinds 13 and 16); once the mend has the name right the game is asked, by Link's update under the progress ticket
  (tested in tests/test_coop_gameplay_progress.py), once for both kinds when the live name read as the same ocarina's for 30 updates in a row, with no event
  playing, Link's equipment user at hand and the manager the bound one; never before the mend concluded, never twice for a wish, nothing called (and no crash)
  for a name that does not read, is none, is not an ocarina's or changes, an equipment chain that does not read as Link's or a build without the routine; a
  save that changes drops the wish; --mutations breaks the ocarina's ask in 25 places (MUTATIONS) and requires the fixture to fail each;
- a dungeon's map, compass or boss key the room gave (the three members of each dungeon's struct: IsGetMap, IsGetCompass, IsGetBossKey): the HUD screen
  keeps its own copy of them, read only at its init and by the game's refresh, so the progress writer notes such a write and the refresh is owed 300 ms
  after the last one, once, while Link is in play and no event plays (hos_oot_coop_hud_due, which the HUD's own update asks: tests/test_hud_refresh.py);
  another flag, a write that did not need the game's setter, a game not in play or in an event, and another save loaded owe nothing;
- and the wiring: one call at the end of the present (host/nvn_native.c), the RomFS open hook and the save-writer
  bookkeeping in host/nn_fs.c, no direct write of the flag table (HOS_COOP_ACCEPT and HOS_COOP_TEST_SET refused from
  longshot_env.txt: tests/test_env_file.py).
- the gameplay ticket calls under the gameplay lock (the shared world's decision reads the second): the plain call reads a lock that is busy this moment as no ticket (0), the
  _try call (hos_oot_coop_gameplay_ticket_try) says -1 for it (no answer, never a revoked capability; the ticket is left alone), 1 for a ticket given (the room's own with the room's
  session, an accepted member's with its session) and 0 only when it asked and the capability is not there (a member nobody accepted, an id that is no member, a slot with no
  writer, a context that is closed); --mutations breaks the call in four places (ticket-try-*).
- acceptance logs run the real offer_update and signed progress engine: Co-op still reports copy/apply, while PvP
  describes setup only both before and after a completed copy; the PvP progress gate stays closed.

    python -I -B tests/test_oot_coop.py [--cc gcc] [--source-root OLD_CHECKOUT] [--mutations]
    Add --case accept-log-coop or --case accept-log-pvp to isolate the actual acceptance log.
    --mutations (or --mutation NAME) compiles deliberately broken copies of host/oot_coop.c, each breaking one rule of the bosses' end sets: each must fail.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]

# the parts of host/oot_coop.c the fixture runs, in source order (constants, tables, state and functions)
PIECES = [
    "#define GAMEDATA_SLOT", "#define GET_BOOL_FN", "#define SET_BOOL_FN", "#define SET_INT_FN", "#define SET_ENUM_FN", "#define PLAYER_PTR", "#define S64_PUSH_FN", "#define REFRESH_KIND_FN",
    "enum {\n    C_BOOL", "#define S_POUCH", "#define M_STOCK", "#define S_FIRST_GET", "#define S_DUNGEON", "#define M_SMALL_KEYS",
    "#define M_GET_MAP", "#define M_GET_COMPASS", "#define M_GET_BOSS_KEY",
    "#define S_CAPACITY", "#define S_TREASURE_BOX", "#define S_HINT_BALLOON", "#define S_GUIDE_NEW", "#define S_GUIDE_END", "#define S_FIRST_TALK", "#define S_SPECIAL_TALK", "#define F_RUPEES", "#define F_MAGIC_SIZE", "#define F_LIFT_GRADE", "#define F_EQUIP_OCARINA", "#define F_OCARINA_FAIRY",
    "#define F_OCARINA_TIME", "#define F_PLAY_CLOCK", "#define F_LOADING", "#define F_LIFE", "#define F_CURRENT_MAP", "#define BOSS_ASK", "#define GUARD_ASK", "#define CAP_RUPEES", "#define SCENE_UNSEEN", "enum { SCENE_STORY",
    "static const uint32_t transition_flags[]", "static const uint32_t song_flags[]", "static const uint32_t heart_reward_flags[]",
    "static const uint32_t unshared_flags[]", "enum { BOSS_N", "typedef struct { uint32_t hash; uint8_t end; } BossFlag;", "typedef struct {\n    const char *name, *scene;",
    "static const BossSet boss_sets[BOSS_N]", "static int boss_own(", "static int boss_proof_of(", "enum { GUARD_N", "typedef struct { uint32_t hash; uint8_t scene; } GuardFlag;",
    "static const char *const guard_scenes[GUARD_SCENES]", "static const GuardFlag guard_flags[GUARD_N]",
    "static const uint32_t code_read_scenes[]", "static const CoopSceneKind seen_kinds[]", "static const uint32_t code_read_hints[]", "static const uint32_t lift_values[]", "static const uint32_t lift_items[]",
    "static const uint32_t quest_counts[]", "static const uint32_t own_counts[]", "static const struct { uint32_t count, cap_member; } ammo[]",
    "static int in_list(", "#define COOP_FLAG_IN(", "typedef struct {\n    uint32_t hash;", "typedef struct { uint32_t *h; unsigned cap; } HSet;",
    "static void hset_add(", "static int hset_has(", "typedef struct { HSet first_get", "typedef struct { uint32_t hash; int32_t value; uint32_t frame;",
    "enum { PUB_CONTRIBUTORS", "enum { ST_UNSEEN", "static struct {\n    int state;", "#define TRACE_ON",
    "static int rd_ok(", "static uint64_t entry_of(", "static uint64_t struct_of(", "static void members(",
    "typedef struct { uint64_t mgr; HSet *set; uint32_t want; } Walk;", "static void add_member(", "static void pick(",
    "static void add_nested(", "typedef struct { uint64_t mgr; uint32_t member; uint64_t flag; } FindMember;", "static void find_member(",
    "static void pick_hud(", "static void add_nested_hud(",
    "static uint64_t member_entry(", "typedef struct { int cat; uint8_t inv, scene; uint32_t max, cap_member; } Class;", "static Class classify(",
    "static GFlag *add_flag(", "static int cmp_pool_last(", "static int cmp_by_hash(", "static int build_table(", "static int32_t raw_of(",
    "static uint32_t reg_of(", "static GFlag *flag_by_hash(", "static int int_pending(", "static int ring_room_n(", "static int ring_room(", "static int scene_held(", "static int apply_value(",
    "static int game_get_bool(", "enum { CHEST_EVENT_MS", "static uint64_t chest_since(", "static void chest_opened(", "static void scan_flag(", "static int call_set(", "static int set_flag(", "static int set_enum(", "enum { MEND_FRAMES", "static void mend_note(",
    "enum { HUD_REFRESH_MS", "static void hud_note(",
    "static int lift_rank(", "static int mend_lift_step(", "static int mend_lift(", "static int string_text(", "static int push_string(",
    "static const char *const ocarina_names[2]", "enum { OCARINA_WAIT", "static int item_held(", "static int ocarina_known(", "static void ocarina_wish(", "static void ocarina_drop(",
    "static int mend_ocarina(", "enum { METER_WAIT",
    "static const char *const meter_items[2]", "static int events_idle(", "enum { EVENT_HOLD_MS", "static void events_forget(", "static int events_hold(",
    "static void boss_clear(", "static int boss_hold(", "static int boss_apply(", "static void guard_clear(", "static int guard_of(", "static int guard_hold(", "static int guard_apply(",
    "static void meter_clear(", "static void meter_note(", "static int mend_meter(",
    "static uint64_t link_equipment(", "static int mend_equip(",
    "static int check_table(", "static uint32_t limit_fn(",
    "static const char *kit_consent_why(",
    "static int presentation_locked(", "static int kit_consent_locked(", "static void gameplay_revoke_locked(", "static void publish_members(", "static void publish_none(", "static void sync_on(", "static void on_view(",
    "static int accept_always(", "static int offer_of(", "static int key_accepted(", "static uint32_t shown_of(",
    "static void publish(", "static int scenes_rule(", "static void offer_update(",
    "int hos_oot_coop_presence_play(",
    "enum { SAVE_SLOTS", "static struct {\n    SRWLOCK lock;\n    uint64_t lineage;", "static int slot_of(", "static void files_title(", "static void files_note(", "static int files_commit(",
    "int hos_oot_coop_hud_due(", "int hos_oot_coop_gameplay_ticket(", "int hos_oot_coop_gameplay_ticket_try(",
    "static void unbind(", "static void say_counts(", "static void bind_tables(", "static int player_in_world(",
    "static volatile int title_starts;", "void hos_oot_coop_rom_open(", "void hos_oot_coop_save_written(", "static int gate(", "static unsigned closed_reason(", "typedef struct { Ctx *ctx; uint64_t mgr", "static int progress_write(",
    "static void gameplay_context_locked(", "static int start(", "static void copy_present(", "void hos_oot_coop_present(",
]


OPTIONAL_PIECES = {"#define S_HINT_BALLOON", "#define S_GUIDE_NEW", "#define S_GUIDE_END", "#define S_FIRST_TALK", "#define S_SPECIAL_TALK", "enum { SCENE_STORY", "static const CoopSceneKind seen_kinds[]",
                   "static const uint32_t code_read_hints[]", "static const uint32_t code_read_scenes[]", "#define SCENE_UNSEEN", "static int scene_held(", "static void scan_flag(", "static int scenes_rule(", "int hos_oot_coop_presence_play(", "static const uint32_t unshared_flags[]", "static int ring_room(", "#define S64_PUSH_FN", "#define F_EQUIP_OCARINA",
                   "#define F_OCARINA_FAIRY", "#define F_OCARINA_TIME", "static int string_text(", "static int push_string(", "static const char *const ocarina_names[2]",
                   "enum { OCARINA_WAIT", "static int item_held(", "static int mend_ocarina(", "enum { EVENT_HOLD_MS", "static void events_forget(", "static int events_hold(",
                   "#define REFRESH_KIND_FN", "static int ocarina_known(", "static void ocarina_wish(", "static void ocarina_drop(", "static uint64_t link_equipment(", "static int mend_equip(",
                   "static struct {\n    SRWLOCK lock;\n    uint64_t lineage;", "static int slot_of(", "static void files_title(", "static void files_note(", "static int files_commit(",
                   "void hos_oot_coop_save_written(",
                   "#define F_CURRENT_MAP", "#define BOSS_ASK", "enum { BOSS_N", "typedef struct { uint32_t hash; uint8_t end; } BossFlag;", "typedef struct {\n    const char *name, *scene;",
                   "static const BossSet boss_sets[BOSS_N]", "static int boss_own(", "static int boss_proof_of(", "static int ring_room_n(", "static void boss_clear(", "static int boss_hold(",
                   "static int boss_apply("}
# (a dungeon's guard flags, held while this game is inside the dungeon that owns them: a source before it lacks them)
OPTIONAL_PIECES |= {"#define GUARD_ASK", "enum { GUARD_N", "typedef struct { uint32_t hash; uint8_t scene; } GuardFlag;", "static const char *const guard_scenes[GUARD_SCENES]",
                    "static const GuardFlag guard_flags[GUARD_N]", "static void guard_clear(", "static int guard_of(", "static int guard_hold(", "static int guard_apply("}
# (why a closed gate is closed, told to the shared world by the present: a source before it lacks the Int it reads and the reading)
OPTIONAL_PIECES |= {"#define F_LIFE", "static unsigned closed_reason("}
# (the HUD's refresh of a dungeon's map, compass and boss key: a source before it lacks them)
OPTIONAL_PIECES |= {"#define M_GET_MAP", "#define M_GET_COMPASS", "#define M_GET_BOSS_KEY", "static void pick_hud(", "static void add_nested_hud(", "enum { HUD_REFRESH_MS",
                    "static void hud_note(", "int hos_oot_coop_hud_due("}
# (the ticket call that tells a busy lock from a ticket that is not there: a source before it lacks it)
OPTIONAL_PIECES |= {"int hos_oot_coop_gameplay_ticket_try("}


def piece(text, marker):
    """The definition or declaration that starts at marker: a #define's line, a function to its closing brace, anything
    else (a table, a struct, an enum, a variable) to the ';' that ends it."""
    if text.count(marker) != 1:
        raise SystemExit("FAIL: %r is not once in host/oot_coop.c" % marker)
    start = text.index(marker)
    if marker.startswith("#define"):
        return text[start:text.index("\n", start)]
    brace, semi = text.find("{", start), text.find(";", start)
    head = text[start:brace] if brace != -1 else ""
    function = brace != -1 and (semi == -1 or brace < semi) and ")" in head and "=" not in head
    end, depth = start, 0
    while True:
        ch = text[end]
        depth += (ch == "{") - (ch == "}")
        end += 1
        if (function and ch == "}" and depth == 0) or (not function and ch == ";" and depth == 0):
            return text[start:end]


def wiring(fs, nvn, coop, main):
    """The places outside host/oot_coop.c: what a test of the cut-out pieces cannot see."""
    present = nvn[nvn.index("NV(nvnQueuePresentTexture) {"):]
    present = present[:present.index("\n}\n")]
    assert present.rstrip().endswith("hos_oot_coop_present(c);"), "the present ends with co-op's call"
    assert present.index("hos_vi_native_presented(phases);") < present.index("hos_oot_coop_present(c);")
    assert present.index("if (away) hos_vcore_back();") < present.index("hos_oot_coop_present(c);"), "with the core held again"
    open_file = fs[fs.index("HLE(_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci) {"):]
    open_file = open_file[:open_file.index("\n}\n")]
    assert "if (!want_write) hos_oot_coop_rom_open(g);" in open_file, "OpenFile tells co-op of the game's reads"
    assert "if (want_write) hos_oot_coop_save_written(g);" in open_file and open_file.index("G64(ARG(0)) = new_handle(fh);") < open_file.index("hos_oot_coop_save_written(g)"), \
        "OpenFile tells co-op of a file opened for writing, once it is open (the save the game wrote last is the one Try Again loads)"
    assert "save_writer_open(path)" in open_file and "save_writer_close();" in open_file
    for hle, call in (("HLE(_ZN2nn2fs9CloseFileENS0_10FileHandleE)", "if (fh->in_save) save_writer_close();"),
                      ("HLE(_ZN2nn2fs10CreateFileEPKcl)", "save_change_begin(path)"),
                      ("HLE(_ZN2nn2fs10DeleteFileEPKc)", "save_change_begin(path)"),
                      ("HLE(_ZN2nn2fs15CreateDirectoryEPKc)", "save_change_begin(path)"),
                      ("HLE(_ZN2nn2fs26DeleteDirectoryRecursivelyEPKc)", "save_change_begin(path)"),
                      ("HLE(_ZN2nn2fs10RenameFileEPKcS2_)", "save_change_begin(a)"),
                      ("HLE(_ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE)", "save_mounted(root)")):
        body = fs[fs.index(hle):]
        body = body[:body.index("\n}\n")]
        assert call in body, "%s takes the save lock (%s)" % (hle, call)
    # (an event holds the room's values back: read and sent every frame, set when no event plays, one test for an event as the chat's feed has)
    present = piece(coop, "void hos_oot_coop_present(")
    assert "scan(c, mgr, now);\n    if (!events_hold(c, now)) apply(c, mgr);" in present, "the present sets the room's values only when no event holds them"
    assert present.count("apply(c, mgr)") == 1 and coop.count("coop_sync_take(") == 1 and "coop_sync_take(" in piece(coop, "static void apply("), \
        "values leave the engine in one place, behind the hold"
    assert "events_idle(c)" in piece(coop, "static int events_hold(") and "coop_sync_pending(G.eng)" in piece(coop, "static int events_hold("), \
        "the hold reads the same event test as the chat and the kit, and counts what waits without taking it"
    assert "enum { EVENT_HOLD_MS = 300000 };" in coop, "the cap is five minutes (docs/coop.md says so)"
    # (the game's own setters only: never a write of the flag table)
    assert not re.search(r"recomp_store(8|16|32|64)\s*\(", coop), "host/oot_coop.c writes guest memory only through the game's routines"
    assert not re.search(r"oot_gamedata_set_bool\s*\(", coop), "host/oot_coop.c never calls the debug tools' direct table write"
    # (f_8059af30 is the game's UInt ADD, not its assign (the assign is f_8059bcc0): nothing here may call it as a setter)
    assert "8059af30" not in coop.lower(), "host/oot_coop.c never calls the game's UInt add (f_8059af30) as if it assigned"
    # (a shared magic meter: PlayerStatus.MP (0x76b18200) is neither read nor set here. The game writes the magic it holds back at every frame, behind
    # any set from outside, so a set never shows (the old mend logged "filled" 120 times in a pair run while MP stayed 0) and neither does a set of the
    # size alone. The size is given by the game's own pickup, from Link's update, under the progress ticket: docs/coop.md, "What is shared")
    assert "76b18200" not in coop.lower() and "mend_magic" not in coop, "host/oot_coop.c does not touch the magic meter's magic"
    assert coop.count("oot_pouch_change(") == 1 and "oot_pouch_change(" in piece(coop, "static int mend_meter("), "the game's give runs in one place: the meter's mend"
    assert "oot_pouch_change(" not in piece(coop, "static int progress_write("), "the present thread never gives an item"
    update = piece(coop, "void hos_oot_coop_meter_update(")
    assert "coop_gameplay_ticket(&G.gameplay, COOP_GAMEPLAY_PROGRESS" in update and "coop_gameplay_dispatch(" in update, "the meter's give goes through the progress ticket"
    assert "coop_profile_active()" in update and "gameplay_revoke_locked(&view);" in update, "never on a temporary copy; consent revoked is seen first"
    link = main[main.index("void hos_oot_lift_player(Ctx *c, uint64_t actor) {"):]
    link = link[:link.index("\n}\n")]
    assert "hos_oot_coop_meter_update(c);" in link and "__atomic_load_n(&hos_oot_coop_meter_wanted, __ATOMIC_ACQUIRE)" in link, "Link's update gives the meter, when one is wanted"
    assert link.index("hos_oot_coop_meter_update(c);") < link.index("static SRWLOCK cheats_lock"), "before the debug tools' lock, as the kit's update"
    # (the ocarina's piece: PlayerStatus.EquipOcarina is pushed through the String64 queue, but the game puts the ocarina into Link's hands only when it is asked
    # for the accessory kinds (f_82e16c80); the ask is made once from Link's update under the progress ticket, never from the present, never on a copy)
    assert coop.count("a64_lookup(REFRESH_KIND_FN)") == 1 and "a64_lookup(REFRESH_KIND_FN)" in piece(coop, "static int mend_equip("), \
        "the game's equipment refresh is called in one place: the ocarina's mend"
    assert "mend_equip(" not in piece(coop, "void hos_oot_coop_present(") and "mend_equip(" not in piece(coop, "static void apply("), "the present thread never asks the game's equipment"
    ocarina = piece(coop, "void hos_oot_coop_ocarina_update(")
    assert "coop_gameplay_ticket(&G.gameplay, COOP_GAMEPLAY_PROGRESS" in ocarina and "coop_gameplay_dispatch(" in ocarina, "the ocarina's ask goes through the progress ticket"
    assert "coop_profile_active()" in ocarina and "gameplay_revoke_locked(&view);" in ocarina and "G.bound && G.mgr" in ocarina, \
        "never on a temporary copy or an unbound save; consent revoked is seen first"
    assert "hos_oot_coop_ocarina_update(c, actor);" in link and "__atomic_load_n(&hos_oot_coop_ocarina_wanted, __ATOMIC_ACQUIRE)" in link, \
        "Link's update asks the game's equipment for the ocarina, when one is wished"
    assert link.index("hos_oot_coop_ocarina_update(c, actor);") < link.index("static SRWLOCK cheats_lock"), "before the debug tools' lock, as the meter's give"
    assert "ocarina_drop();" in piece(coop, "static void bind_tables("), "a save that changes drops the wish, where the meter's size is dropped"
    assert "ocarina_wish();" in piece(coop, "static int mend_ocarina("), "the mend wishes the ask when it has the name right"
    tick = coop[coop.index("static void on_tick("):]
    assert tick[:tick.index("\n}\n")].split("\n")[2].strip() == "sync_on();", "the session's tick switches sync on, as its view hook does"
    for marker in ("static void on_message(", "static void view_changed(", "static void publish(",
                   "static void remove_key(", "static int on_remove(", "static void bind_tables("):
        assert "publish_members();" in piece(coop, marker), marker + " republishes consent after changing the engine"
    assert "coop_accept_members(NULL, 0);" in piece(coop, "static void publish_none(")
    # the story-scene list (host/coop_scenes.h): made on a thread of co-op's own, from the RomFS files the host reads (never the game's
    # thread: reading the files takes seconds), kept in the user folder; the table is not built, and so nothing shared, until it is there
    assert "coop_thread_start(&scenes_thread, scenes_work" in coop, "the list is made on a thread of its own"
    work = piece(coop, "static void scenes_work(")
    for call in ("coop_scenes_key(", "coop_scenes_unpack(", "coop_scenes_make(", "coop_scenes_pack(", "write_private("):
        assert call in work, "the thread's work uses " + call
    for call in ("hos_romfs_list", "hos_romfs_read", "hos_zs_reader_open", "hos_zs_reader_read"):
        assert call in coop, "oot_coop.c reads the game's files through " + call
    assert "coop-scene-flags.bin" in coop and "hos_user_dir" in work, "the cache is a file of the user folder"
    assert "scenes_ready()" in piece(coop, "static void bind_tables("), "the bind waits for the list"
    assert "scenes_ready()" in piece(coop, "static void copy_present("), "so does a temporary copy's table"
    # (the bosses' end sets name the played events of a beaten boss in comments: about twenty events, a set by design, docs "A beaten boss"; the story scenes' list is made from the player's files)
    rest = coop.replace(piece(coop, "static const BossSet boss_sets[BOSS_N]"), "") if "static const BossSet boss_sets[BOSS_N]" in coop else coop
    assert "HavePlayedEvent" not in rest and "Dm_" not in rest, "no name of the game's flags or events in oot_coop.c but the bosses' end sets: coop_scenes.c reads the story scenes' from the player's files"


def left_out_flags_are_named_nowhere_else(root, host, coop):
    """The list of flags left out of the room (unshared_flags) holds no flag that another source here needs shared: none of its hashes is
    written in any other host source or in nx2/. Link's age is the one (the debug tools and the state tap read it, and the debug tools set
    it through the game: they never share it). A source that comes to read one of the others writes its hash, and this fails."""
    listed = {h.lower() for h in re.findall(r"0x[0-9a-fA-F]{8}", piece(coop, "static const uint32_t unshared_flags[]"))}
    assert listed, "unshared_flags lists no hash"
    others = [p for p in list(host.glob("*.c")) + list(host.glob("*.h")) + list((root / "nx2").glob("*.py")) if p.name != "oot_coop.c"]
    for path in sorted(others):
        text = path.read_text(encoding="utf-8", errors="replace").lower()
        for h in sorted(listed - {"0xcea220d3"}):
            if h in text:
                return "%s names %s, a flag left out of the room: either it is read as shared there, or it must come off the list" % (path.name, h)
    return None


def murmur3(text):
    """The game's hash of a flag's name (murmur3, seed 0), as tests/oot_coop_test.c computes it."""
    b, h, mask = text.encode(), 0, 0xFFFFFFFF
    for i in range(0, len(b) - len(b) % 4, 4):
        k = int.from_bytes(b[i:i + 4], "little") * 0xCC9E2D51 & mask
        k = (k << 15 | k >> 17) & mask
        h ^= k * 0x1B873593 & mask
        h = ((h << 13 | h >> 19) & mask) * 5 + 0xE6546B64 & mask
    if len(b) % 4:
        k = int.from_bytes(b[len(b) - len(b) % 4:], "little") * 0xCC9E2D51 & mask
        k = (k << 15 | k >> 17) & mask
        h ^= k * 0x1B873593 & mask
    h ^= len(b)
    h ^= h >> 16
    h = h * 0x85EBCA6B & mask
    h ^= h >> 13
    h = h * 0xC2B2AE35 & mask
    return h ^ h >> 16


FAIRY_NAMES = ("GreatFairy_MeetFirst", "GreatFairy_HasNoMPOnDinDemo", "Meet_GreatFairy_01", "Meet_GreatFairy_02", "Meet_GreatFairy_03", "Meet_GreatFairy_04",
               "Meet_GreatFairy_05", "Meet_GreatFairy_CompleteMessage")


def fairy_wiring(coop, docs):
    """What the Great Fairy fountains' eight visit flags need outside the fixture's own table (the list of what is missing; empty when it all is there): every name
    written beside a hash of unshared_flags is that hash's name, the eight visit flags are in the list under their names, and docs/coop.md's section 'What is shared'
    says a fountain's visits stay each game's own."""
    problems = []
    listed = piece(coop, "static const uint32_t unshared_flags[]") if coop.count("static const uint32_t unshared_flags[]") == 1 else ""
    named = {m.group(2): int(m.group(1), 16) for m in re.finditer(r"(0x[0-9a-fA-F]{8}),\s*/\*\s*([A-Za-z0-9_.]+)\s*\*/", listed)}
    for name, value in sorted(named.items()):
        if murmur3(name) != value:
            problems.append("unshared_flags writes %s beside 0x%08x, which is not that name's hash" % (name, value))
    for name in FAIRY_NAMES:
        if named.get(name) != murmur3(name):
            problems.append("unshared_flags does not list the Great Fairy fountain flag %s with its hash 0x%08x" % (name, murmur3(name)))
    section = docs[docs.index("\n### What is shared\n") + 1:] if "\n### What is shared\n" in docs else ""
    ends = [section.index(heading, 5) for heading in ("\n### ", "\n## ") if heading in section[5:]]
    section = section[: min(ends)] if ends else section
    for words in ("Great Fairy", "each game's own"):
        if words not in section:
            problems.append("docs/coop.md's section 'What is shared' does not say %r of the Great Fairy fountains' visits" % words)
    return problems


# broken copies of host/oot_coop.c (anchor text, its replacement): the fixture or the wiring check must fail every one (python -I -B tests/test_oot_coop.py --mutations).
# The first rows break the ocarina's ask, the last the bosses' end sets. The anchors are each once in the source.
MUTATIONS = {
    "asked-at-once": ("    if (G.ocarina_seen < OCARINA_STABLE) return 0;", "    if (G.ocarina_seen < 1) return 0;"),
    "asked-one-update-late": ("    if (G.ocarina_seen < OCARINA_STABLE) return 0;", "    if (G.ocarina_seen < OCARINA_STABLE + 1) return 0;"),
    "name-change-not-seen": ("    if (G.ocarina_seen && !strcmp(now, G.ocarina_read)) G.ocarina_seen++;", "    if (G.ocarina_seen) G.ocarina_seen++;"),
    "count-not-started-again": ("        G.ocarina_seen = 0;\n        return 0;\n    }\n    if (G.ocarina_seen && !strcmp(now, G.ocarina_read))", "        return 0;\n    }\n    if (G.ocarina_seen && !strcmp(now, G.ocarina_read))"),
    "name-not-an-ocarina-asked": ("|| !string_text(c, mgr, F_EQUIP_OCARINA, now) || !ocarina_known(now)) {", "|| !string_text(c, mgr, F_EQUIP_OCARINA, now)) {"),
    "event-ignored": ("|| !events_idle(c) || !eu ||", "|| !eu ||"),
    "manager-not-the-bound-one": ("!rd_ok(holder, 8) || recomp_load64(c, holder) != mgr || !events_idle(c) || !eu", "!rd_ok(holder, 8) || !events_idle(c) || !eu"),
    "equipment-owner-unchecked": ("return rd_ok(eu, 0x13c4) && recomp_load64(c, eu + 0x18) == actor ? eu : 0;", "return rd_ok(eu, 0x13c4) ? eu : 0;"),
    "equipment-unreadable-read": ("return rd_ok(eu, 0x13c4) && recomp_load64(c, eu + 0x18) == actor ? eu : 0;", "return recomp_load64(c, eu + 0x18) == actor ? eu : 0;"),
    "components-unreadable-read": ("const uint64_t eu = rd_ok(parts, 0x208) ? recomp_load64(c, parts + 0x200) : 0;", "const uint64_t eu = parts ? recomp_load64(c, parts + 0x200) : 0;"),
    "routine-missing-keeps-the-wish": ("comes out of the next load\");\n        ocarina_drop();", "comes out of the next load\");"),
    "second-slot-wrong": ("const unsigned slot[2] = {OCARINA_SLOT_A, OCARINA_SLOT_B};", "const unsigned slot[2] = {OCARINA_SLOT_A, OCARINA_SLOT_A};"),
    "first-slot-wrong": ("const unsigned slot[2] = {OCARINA_SLOT_A, OCARINA_SLOT_B};", "const unsigned slot[2] = {OCARINA_SLOT_B, OCARINA_SLOT_B};"),
    "one-slot-only": ("    for (int i = 0; i < 2; i++) {\n        const Ctx saved = *c;", "    for (int i = 0; i < 1; i++) {\n        const Ctx saved = *c;"),
    "equipment-user-not-passed": ("c->x[0] = eu, c->x[1] = slot[i], c->x[30] = 0;", "c->x[1] = slot[i], c->x[30] = 0;"),
    "registers-not-restored": ("        answer[i] = (int)(c->x[0] & 1);\n        *c = saved;", "        answer[i] = (int)(c->x[0] & 1);\n        (void)saved;"),
    "answer-not-read": ("answer[i] = (int)(c->x[0] & 1);", "answer[i] = 1;"),
    "wish-kept-after-the-call": ("answer[0], answer[1]);\n    ocarina_drop();", "answer[0], answer[1]);"),
    "named-name-not-the-live-one": ("slots %u and %u, the game answered %d and %d)\", now,", "slots %u and %u, the game answered %d and %d)\", G.ocarina_read[0] ? \"Item_Ocarina_Fairy\" : now,"),
    "no-wish-when-the-mend-concludes": ("        if (ocarina_known(now)) ocarina_wish();", "        (void)0;"),
    "unknown-name-wished": ("        if (ocarina_known(now)) ocarina_wish();", "        ocarina_wish();"),
    "wished-at-the-push": ("    G.ocarina_wait = OCARINA_WAIT, G.ocarina_pushed = 1;", "    G.ocarina_wait = OCARINA_WAIT, G.ocarina_pushed = 1;\n    ocarina_wish();"),
    "wish-flag-not-raised": ("    __atomic_store_n(&hos_oot_coop_ocarina_wanted, 1, __ATOMIC_RELEASE);", "    (void)0;"),
    "wish-flag-not-lowered": ("    __atomic_store_n(&hos_oot_coop_ocarina_wanted, 0, __ATOMIC_RELEASE);", "    (void)0;"),
    "another-save-keeps-the-wish": ("    ocarina_drop();  /* nor is the game's equipment asked for the ocarina the room gave another save */\n", ""),
    # each breaks one rule of the bosses' end sets
    "proof-not-held": ("if (boss_hold(f->hash)) {   /* a boss's proof flag", "if (0 && boss_hold(f->hash)) {   /* a boss's proof flag"),
    "partial-set-given": ("if (have != (1u << np) - 1) continue;", "if (!have) continue;"),
    "own-end-given-again": ("if (local == (1u << np) - 1) {", "if (0) {"),
    "boss-event-ignored": ("if (!events_idle(c) || !known ||", "if (!known ||"),
    "dungeon-ignored": ("|| !strcmp(map, s->scene) || !strcmp(map, \"DreamWorld\")) {", "|| !strcmp(map, \"DreamWorld\")) {"),
    "dream-world-given": ("|| !strcmp(map, s->scene) || !strcmp(map, \"DreamWorld\")) {", "|| !strcmp(map, s->scene)) {"),
    "ring-for-one-flag": ("!ring_room_n(c, mgr, C_BOOL, nb)", "!ring_room_n(c, mgr, C_BOOL, 1)"),
    "step-lowered": ("const int write_step = at < (int)s->end_at;", "const int write_step = at != (int)s->end_at;"),
    "unknown-step-written": ("if (!lacks && at < 0) lacks = cur;", ""),
    "skip-tried-every-frame": ("G.boss_have[b] = 0, G.boss_wait &= ~(1u << b), G.boss_skipped++;", "G.boss_skipped++;"),
    "set-given-twice": ("G.boss_have[b] = 0, G.boss_wait &= ~(1u << b);\n        G.applied[COOP_CAT_PROGRESS] += wrote", "G.applied[COOP_CAT_PROGRESS] += wrote"),
    "members-not-written": ("for (unsigned i = 0; i < np + nm; i++) {\n            const BossFlag *f = i < np ? &s->proof[i] : &s->members[i - np];\n            if ((recomp_load8",
                            "for (unsigned i = 0; i < np; i++) {\n            const BossFlag *f = i < np ? &s->proof[i] : &s->members[i - np];\n            if ((recomp_load8"),
    "room-change-kept": ("if (G.boss_session != G.gameplay.context.room_session || G.boss_save != G.save_generation) {   /* the room or the save it came from is gone */",
                         "if (0) {   /* the room or the save it came from is gone */"),
    "bind-keeps-the-proof": ("boss_clear();    /* nor what it gave of a boss's end set */", "(void)0;"),
    # K6: a beaten boss's end set is written only once a scene has loaded since its proof was whole, never in the scene it came in
    "boss-scene-gate-removed": ("!known || G.boss_gen == G.area_generation || !strcmp(map, s->scene)", "!known || !strcmp(map, s->scene)"),
    "boss-scene-gate-always": ("!known || G.boss_gen == G.area_generation || !strcmp(map, s->scene)", "!known || G.boss_gen == G.boss_gen || !strcmp(map, s->scene)"),
    "boss-scene-not-noted": ("G.boss_save = G.save_generation, G.boss_gen = G.area_generation;", "G.boss_save = G.save_generation;"),
    "boss-scene-noted-by-the-first-flag-only": ("G.boss_save = G.save_generation, G.boss_gen = G.area_generation;", "G.boss_save = G.save_generation; if (!G.boss_wait) G.boss_gen = G.area_generation;"),
    "boss-scene-gate-on-the-wrong-count": ("!known || G.boss_gen == G.area_generation || !strcmp(map, s->scene)", "!known || G.boss_gen == G.save_generation || !strcmp(map, s->scene)"),
    "boss-scene-gate-needs-a-whole-count": ("!known || G.boss_gen == G.area_generation || !strcmp(map, s->scene)", "!known || G.boss_gen + 1 >= G.area_generation || !strcmp(map, s->scene)"),
    "fights-shared": ("COOP_FLAG_IN(unshared_flags, h) || boss_own(h)) return k;", "COOP_FLAG_IN(unshared_flags, h)) return k;"),
    # each breaks one rule of the hints, tutorials and first talks (the markers of the "seen it" structs: each player's own unless something reads them)
    "hints-shared": ("else if (hset_has(&s->hints, h) && !coop_scenes_named(s->scenes, h) && !COOP_FLAG_IN(code_read_hints, h)) k.scene = SCENE_HINT;",
                     "else if (0 && hset_has(&s->hints, h) && !coop_scenes_named(s->scenes, h) && !COOP_FLAG_IN(code_read_hints, h)) k.scene = SCENE_HINT;"),
    "named-hint-made-own": ("hset_has(&s->hints, h) && !coop_scenes_named(s->scenes, h) && !COOP_FLAG_IN(code_read_hints, h)", "hset_has(&s->hints, h) && !COOP_FLAG_IN(code_read_hints, h)"),
    "code-read-hint-made-own": ("hset_has(&s->hints, h) && !coop_scenes_named(s->scenes, h) && !COOP_FLAG_IN(code_read_hints, h)", "hset_has(&s->hints, h) && !coop_scenes_named(s->scenes, h)"),
    "every-progress-flag-a-hint": ("else if (hset_has(&s->hints, h) && !coop_scenes_named(s->scenes, h) && !COOP_FLAG_IN(code_read_hints, h)) k.scene = SCENE_HINT;",
                                   "else if (!coop_scenes_named(s->scenes, h) && !COOP_FLAG_IN(code_read_hints, h)) k.scene = SCENE_HINT;"),
    "hint-over-story-scene": ("            else if (hset_has(&s->hints, h) && !coop_scenes_named(s->scenes, h) && !COOP_FLAG_IN(code_read_hints, h)) k.scene = SCENE_HINT;",
                              "            if (hset_has(&s->hints, h) && !coop_scenes_named(s->scenes, h) && !COOP_FLAG_IN(code_read_hints, h)) k.scene = SCENE_HINT;"),
    "first-struct-not-read": ("    for (size_t i = 0; i < sizeof seen_kinds / sizeof *seen_kinds; i++)\n        if ((e = struct_of(c, mgr, seen_kinds[i].hash)))", "    for (size_t i = 1; i < sizeof seen_kinds / sizeof *seen_kinds; i++)\n        if ((e = struct_of(c, mgr, seen_kinds[i].hash)))"),
    "last-struct-not-read": ("    for (size_t i = 0; i < sizeof seen_kinds / sizeof *seen_kinds; i++)\n        if ((e = struct_of(c, mgr, seen_kinds[i].hash)))", "    for (size_t i = 0; i + 1 < sizeof seen_kinds / sizeof *seen_kinds; i++)\n        if ((e = struct_of(c, mgr, seen_kinds[i].hash)))"),
    "hints-in-the-wrong-set": ("    w.set = &s.hints;\n", "    w.set = &s.first_get;\n"),
    "hints-counted-nowhere": ("G.nscene += cl.scene == SCENE_STORY, G.nhint += cl.scene == SCENE_HINT;", "G.nscene += cl.scene == SCENE_STORY;"),
    "hints-counted-as-scenes": ("G.nscene += cl.scene == SCENE_STORY, G.nhint += cl.scene == SCENE_HINT;", "G.nscene += cl.scene != 0, G.nhint += cl.scene == SCENE_HINT;"),
    "hint-bit-not-in-the-schema": ("(uint64_t)f->scene << 41, f->max};", "(uint64_t)(f->scene == SCENE_STORY) << 41, f->max};"),
    "hint-not-held": ("static int scene_held(const GFlag *f) { return f->scene && ", "static int scene_held(const GFlag *f) { return f->scene == SCENE_STORY && "),
    "special-struct-not-read": ("{S_FIRST_TALK, 10, 0}, {S_SPECIAL_TALK, 18, 1}};", "{S_FIRST_TALK, 10, 0}};"),
    "special-own-flow-off": ("{S_SPECIAL_TALK, 18, 1}", "{S_SPECIAL_TALK, 18, 0}"),
    "own-flow-for-every-kind": ("{S_HINT_BALLOON, 28, 0}", "{S_HINT_BALLOON, 28, 1}"),
    "code-read-special-line-dropped": ("0x7742091f, 0xb8c0d92b, 0x43351858, 0x87fb0ec1, 0x6a848145, 0x19dadb95, 0x58bc20c6};", "0xb8c0d92b, 0x43351858, 0x87fb0ec1, 0x6a848145, 0x19dadb95, 0x58bc20c6};"),
    "hint-list-not-asked-for-by-the-thread": ("scenes_unzs, seen_kinds, sizeof seen_kinds / sizeof *seen_kinds};", "scenes_unzs, NULL, 0};"),
    # each breaks one rule of a chest's gift (the host tells the engine when its own player's game turns a chest's flag on: docs/coop.md, "Known limits of progress sync")
    "chest-not-told": ("const int tied = coop_sync_chest(G.eng, f->hash, since, now);", "const int tied = 0;"),
    "room-chest-told": ("if (room || !since) return;", "if (!since) return;"),
    "no-event-told": ("if (room || !since) return;", "if (room) return;"),
    "room-set-not-noted": ("    if (f->chest) f->room_set = 1;   /* the chest's flag turns on in the game because of the room, not because this player opened it */\n", ""),
    "event-chain-broken": ("G.ev_start = G.ev_end && now - G.ev_end <= CHEST_EVENT_MS ? G.ev_start : now;", "G.ev_start = now;"),
    "event-just-ended-forgotten": ("    return G.ev_end && now - G.ev_end <= CHEST_EVENT_MS ? G.ev_start : 0;", "    return 0;"),
    "stale-event-kept": ("    return G.ev_end && now - G.ev_end <= CHEST_EVENT_MS ? G.ev_start : 0;", "    return G.ev_start;"),
    "gift-from-too-early": ("    if (G.event_on) return G.ev_start;", "    if (G.event_on) return 1;"),
    "chests-not-from-the-struct": ("w.set = &s.chests;\n    if ((e = struct_of(c, mgr, S_TREASURE_BOX)))", "w.set = &s.chests;\n    if ((e = struct_of(c, mgr, S_FIRST_GET)))"),
    "chest-bit-not-set": ("f->chest = !type && cl.cat == COOP_CAT_PROGRESS && hset_has(&s.chests, h);", "f->chest = 0;"),
    "chest-list-empty": ("if (G.flags[i].chest) G.chests[G.nchests++] = i;", "if (0) G.chests[G.nchests++] = i;"),
    "chests-read-in-slices-only": ("for (int i = 0; i < G.nchests; i++) {   /* the chests' flags every frame", "for (int i = 0; i < 0 * G.nchests; i++) {   /* the chests' flags every frame"),
    "bind-keeps-the-room-mark": ("        f->room_set = 0;\n", ""),
    # the ticket call that tells a busy lock (-1) from a ticket that is not there (0): the shared world waits only for the second
    "ticket-try-busy-is-none": ("    if (!TryAcquireSRWLockExclusive(&G.lock)) return -1;\n    const uint64_t session", "    if (!TryAcquireSRWLockExclusive(&G.lock)) return 0;\n    const uint64_t session"),
    "ticket-try-busy-is-given": ("    if (!TryAcquireSRWLockExclusive(&G.lock)) return -1;\n    const uint64_t session", "    if (!TryAcquireSRWLockExclusive(&G.lock)) return 1;\n    const uint64_t session"),
    "ticket-try-ignores-the-lock": ("    if (!TryAcquireSRWLockExclusive(&G.lock)) return -1;\n    const uint64_t session", "    const uint64_t session"),
    "ticket-try-room-session-for-members": ("G.gameplay.context.accepted_session[member] :\n                             !member ? G.gameplay.context.room_session : 0;\n    const int ok = coop_gameplay_ticket(&G.gameplay, slot, member, session, ticket);\n    ReleaseSRWLockExclusive(&G.lock);\n    return ok;\n}\n\nint hos_oot_coop_gameplay_dispatch",
                                            "G.gameplay.context.room_session :\n                             !member ? G.gameplay.context.room_session : 0;\n    const int ok = coop_gameplay_ticket(&G.gameplay, slot, member, session, ticket);\n    ReleaseSRWLockExclusive(&G.lock);\n    return ok;\n}\n\nint hos_oot_coop_gameplay_dispatch"),
}

# each breaks one rule of the Great Fairy fountains' visits (eight flags each game keeps to itself): one of the eight back in the room in turn, a hash that is not its
# name's, a hash twice, and the classification that stops asking the list at all
for _name in FAIRY_NAMES:
    MUTATIONS["fairy-shared-" + _name.lower().replace("_", "-")] = ("    0x%08x,   /* %s */\n" % (murmur3(_name), _name), "")
_last = "0x%08x,   /* %s */" % (murmur3(FAIRY_NAMES[-1]), FAIRY_NAMES[-1])
MUTATIONS["fairy-hash-one-bit-off"] = (_last, "0x%08x,   /* %s */" % (murmur3(FAIRY_NAMES[-1]) ^ 1, FAIRY_NAMES[-1]))
MUTATIONS["fairy-hash-listed-twice"] = (_last, _last + "\n    " + _last)
MUTATIONS["unshared-list-not-asked"] = ("COOP_FLAG_IN(unshared_flags, h) || boss_own(h)) return k;", "boss_own(h)) return k;")
MUTATIONS["downed-not-started"] = ("    hos_oot_coop_downed_start();\n", "")
MUTATIONS["presence-raw-read"] = ("presence = coop_presence_permissions(&offer.rules);", "coop_feature_present(&offer.rules, COOP_RULE_PRESENCE, &presence);")

# each breaks one rule of a dungeon's guard flags (held while this game is inside their dungeon, set once it is outside): every row of the list in turn (its hash one bit off, its
# dungeon another), the list's size and the dungeons' names, and the hold, the release and their wiring. Rows are read from the fixture's own list (tests/oot_coop_guard_checks.h).
GUARD_SCENES = ("FireTemple", "ForestTemple", "GerudoTrainingGround", "InsideGanonCastle", "InsideJabuJabuBelly", "InsideTheDekuTree", "SpiritTemple", "WaterTemple")
_guard_text = (ROOT / "tests" / "oot_coop_guard_checks.h").read_text(encoding="utf-8")
GUARD_ROWS = re.findall(r'\{"([A-Za-z0-9_]+)", "([A-Za-z0-9_]+)"\},', _guard_text[_guard_text.index("guard_t[] = {"):_guard_text.index("#define GT_N")])
_guard_scenes = re.search(r"guard_scenes\[GUARD_SCENES\] = (\{[^}]*\};)", (ROOT / "host" / "oot_coop.c").read_text(encoding="utf-8"))


def _guard_row(name, scene, hash_xor=0, scene_add=0):
    return "    {0x%08x, %d},   /* %s */\n" % (murmur3(name) ^ hash_xor, (GUARD_SCENES.index(scene) + scene_add) % 8, name)


if _guard_scenes:
    for _name, _scene in GUARD_ROWS:
        _key = _name.lower().replace("_", "-")
        MUTATIONS["guard-hash-one-bit-off-" + _key] = (_guard_row(_name, _scene), _guard_row(_name, _scene, hash_xor=1))
        MUTATIONS["guard-in-another-dungeon-" + _key] = (_guard_row(_name, _scene), _guard_row(_name, _scene, scene_add=1))
    MUTATIONS["guard-first-row-missing"] = (_guard_row(*GUARD_ROWS[0]), "")
    MUTATIONS["guard-last-row-missing"] = (_guard_row(*GUARD_ROWS[-1]), "")
    for _i, _name in enumerate(GUARD_SCENES):
        _names = list(GUARD_SCENES)
        _names[_i] += "X"
        MUTATIONS["guard-dungeon-misnamed-" + _name.lower()] = (_guard_scenes.group(1), "{" + ", ".join('"%s"' % n for n in _names) + "};")
_guard_if = "if (G.guard_session != G.gameplay.context.room_session || G.guard_save != G.save_generation) guard_clear();"
MUTATIONS.update({
    "guard-ask-is-the-boss-ask": ("#define GUARD_ASK 0xb05500a6u", "#define GUARD_ASK 0xb05500a5u"),
    "guard-list-one-short": ("enum { GUARD_N = 43, GUARD_SCENES = 8 };", "enum { GUARD_N = 42, GUARD_SCENES = 8 };"),
    "guard-list-one-long": ("enum { GUARD_N = 43, GUARD_SCENES = 8 };", "enum { GUARD_N = 44, GUARD_SCENES = 8 };"),
    "guard-dungeons-one-short": ("enum { GUARD_N = 43, GUARD_SCENES = 8 };", "enum { GUARD_N = 43, GUARD_SCENES = 7 };"),
    "guard-clear-keeps-the-held": ("    G.guard_held = 0, G.guard_said = 0;\n}", "    G.guard_said = 0;\n}"),
    "guard-clear-keeps-the-said": ("    G.guard_held = 0, G.guard_said = 0;\n}", "    G.guard_held = 0;\n}"),
    "guard-of-skips-the-first": ("    for (unsigned i = 0; i < GUARD_N; i++)\n        if (guard_flags[i].hash == hash) return (int)i;", "    for (unsigned i = 1; i < GUARD_N; i++)\n        if (guard_flags[i].hash == hash) return (int)i;"),
    "guard-of-skips-the-last": ("    for (unsigned i = 0; i < GUARD_N; i++)\n        if (guard_flags[i].hash == hash) return (int)i;", "    for (unsigned i = 0; i + 1 < GUARD_N; i++)\n        if (guard_flags[i].hash == hash) return (int)i;"),
    "guard-of-none-is-the-first": ("        if (guard_flags[i].hash == hash) return (int)i;\n    return -1;", "        if (guard_flags[i].hash == hash) return (int)i;\n    return 0;"),
    "guard-other-flags-held": ("    if (i < 0) return 0;\n    const char *scene = guard_scenes", "    if (i < 0) return 1;\n    const char *scene = guard_scenes"),
    "guard-first-dungeon-for-all": ("    const char *scene = guard_scenes[guard_flags[i].scene];\n    char map[64];", "    const char *scene = guard_scenes[0];\n    char map[64];"),
    "guard-held-in-no-known-map": ("if (string_text(c, mgr, F_CURRENT_MAP, map) && strcmp(map, scene)) return 0;", "if (string_text(c, mgr, F_CURRENT_MAP, map)) return 0;"),
    "guard-held-outside-its-dungeon": ("if (string_text(c, mgr, F_CURRENT_MAP, map) && strcmp(map, scene)) return 0;", "if (string_text(c, mgr, F_CURRENT_MAP, map) && !strcmp(map, scene)) return 0;"),
    "guard-unknown-map-not-held": ("if (string_text(c, mgr, F_CURRENT_MAP, map) && strcmp(map, scene)) return 0;", "if (!string_text(c, mgr, F_CURRENT_MAP, map) || strcmp(map, scene)) return 0;"),
    "guard-hold-room-change-kept": ("    " + _guard_if + "   /* another room or save: what was held is not this one's */\n", ""),
    "guard-hold-room-or-save-needs-both": ("    " + _guard_if + "   /* another room or save", "    " + _guard_if.replace("||", "&&") + "   /* another room or save"),
    "guard-hold-session-not-noted": ("    G.guard_session = G.gameplay.context.room_session, G.guard_save = G.save_generation;\n    G.guard_held |=", "    G.guard_save = G.save_generation;\n    G.guard_held |="),
    "guard-hold-save-not-noted": ("    G.guard_session = G.gameplay.context.room_session, G.guard_save = G.save_generation;\n    G.guard_held |=", "    G.guard_session = G.gameplay.context.room_session;\n    G.guard_held |="),
    "guard-held-overwritten": ("    G.guard_held |= 1ull << i;", "    G.guard_held = 1ull << i;"),
    "guard-held-bit-wrong": ("    G.guard_held |= 1ull << i;", "    G.guard_held |= 1ull;"),
    "guard-said-every-flag": ("    if (!(G.guard_said >> guard_flags[i].scene & 1)) {", "    if (1) {"),
    "guard-said-never": ("    if (!(G.guard_said >> guard_flags[i].scene & 1)) {", "    if (0) {"),
    "guard-said-not-noted": ("        G.guard_said |= 1u << guard_flags[i].scene;\n        hos_log(", "        hos_log("),
    "guard-hold-answers-not-held": ("    }\n    return 1;\n}\n\n/* The ask the present makes", "    }\n    return 0;\n}\n\n/* The ask the present makes"),
    "guard-ask-room-change-kept": ("    " + _guard_if + "   /* the room or the save it came from is gone */\n", ""),
    "guard-ask-room-or-save-needs-both": ("    " + _guard_if + "   /* the room or the save it came from is gone */", "    " + _guard_if.replace("||", "&&") + "   /* the room or the save it came from is gone */"),
    "guard-ask-known-map-waits": ("    if (!string_text(c, mgr, F_CURRENT_MAP, map)) return 0;\n    unsigned wrote = 0;", "    if (string_text(c, mgr, F_CURRENT_MAP, map)) return 0;\n    unsigned wrote = 0;"),
    "guard-ask-unknown-map-reads-as-outside": ("    if (!string_text(c, mgr, F_CURRENT_MAP, map)) return 0;\n    unsigned wrote = 0;", "    if (!string_text(c, mgr, F_CURRENT_MAP, map)) map[0] = 0;\n    unsigned wrote = 0;"),
    "guard-ask-misses-the-last": ("    for (unsigned i = 0; i < GUARD_N; i++) {\n        if (!(G.guard_held", "    for (unsigned i = 0; i + 1 < GUARD_N; i++) {\n        if (!(G.guard_held"),
    "guard-ask-sets-what-is-not-held": ("        if (!(G.guard_held >> i & 1) || !strcmp(map, guard_scenes[guard_flags[i].scene])) continue;", "        if (!strcmp(map, guard_scenes[guard_flags[i].scene])) continue;"),
    "guard-ask-sets-inside-the-dungeon": ("        if (!(G.guard_held >> i & 1) || !strcmp(map, guard_scenes[guard_flags[i].scene])) continue;", "        if (!(G.guard_held >> i & 1)) continue;"),
    "guard-ask-sets-only-inside-the-dungeon": ("        if (!(G.guard_held >> i & 1) || !strcmp(map, guard_scenes[guard_flags[i].scene])) continue;", "        if (!(G.guard_held >> i & 1) || strcmp(map, guard_scenes[guard_flags[i].scene])) continue;"),
    "guard-ask-wrong-flag": ("        const GFlag *f = flag_by_hash(guard_flags[i].hash);", "        const GFlag *f = flag_by_hash(guard_flags[0].hash);"),
    "guard-ask-no-table-check": ("        if (f && raw_of(c, f) != !f->inv) {", "        if (raw_of(c, f) != !f->inv) {"),
    "guard-ask-sets-over-the-game": ("        if (f && raw_of(c, f) != !f->inv) {", "        if (f && raw_of(c, f) == !f->inv) {"),
    "guard-ask-compares-with-one": ("        if (f && raw_of(c, f) != !f->inv) {", "        if (f && raw_of(c, f) != 1) {"),
    "guard-ask-sets-one": ("set_flag(c, mgr, 0, f->hash, !f->inv)", "set_flag(c, mgr, 0, f->hash, 1)"),
    "guard-ask-sets-an-int": ("set_flag(c, mgr, 0, f->hash, !f->inv)", "set_flag(c, mgr, 1, f->hash, !f->inv)"),
    "guard-ask-sets-the-first-flag": ("set_flag(c, mgr, 0, f->hash, !f->inv)", "set_flag(c, mgr, 0, guard_flags[0].hash, !f->inv)"),
    "guard-ask-ring-full-ignored": ("            if (!set_flag(c, mgr, 0, f->hash, !f->inv)) break;", "            (void)set_flag(c, mgr, 0, f->hash, !f->inv);"),
    "guard-ask-ring-full-goes-on": ("!f->inv)) break;   /* the game's queue has no room for it: the next frame */", "!f->inv)) continue;   /* the game's queue has no room for it: the next frame */"),
    "guard-ask-set-not-counted": ("            wrote++;\n        }\n        G.guard_held", "        }\n        G.guard_held"),
    "guard-ask-keeps-the-held": ("        G.guard_held &= ~(1ull << i), G.guard_said &= ~(1u << guard_flags[i].scene);", "        G.guard_said &= ~(1u << guard_flags[i].scene);"),
    "guard-ask-keeps-the-said": ("        G.guard_held &= ~(1ull << i), G.guard_said &= ~(1u << guard_flags[i].scene);", "        G.guard_held &= ~(1ull << i);"),
    "guard-ask-held-bit-wrong": ("        G.guard_held &= ~(1ull << i), G.guard_said", "        G.guard_held &= ~1ull, G.guard_said"),
    "guard-ask-progress-not-counted": ("    G.applied[COOP_CAT_PROGRESS] += wrote, G.applied_total += wrote;\n    if (wrote) hos_log(", "    G.applied_total += wrote;\n    if (wrote) hos_log("),
    "guard-ask-total-not-counted": ("    G.applied[COOP_CAT_PROGRESS] += wrote, G.applied_total += wrote;\n    if (wrote) hos_log(", "    G.applied[COOP_CAT_PROGRESS] += wrote;\n    if (wrote) hos_log("),
    "guard-ask-says-nothing-set": ("    if (wrote) hos_log(\"coop: sync: this game is in", "    if (1) hos_log(\"coop: sync: this game is in"),
    "guard-ask-plural-wrong": ("wrote == 1 ? \"\" : \"s\", wrote == 1 ? \"is\" : \"are\");", "wrote == 1 ? \"s\" : \"\", wrote == 1 ? \"is\" : \"are\");"),
    "guard-ask-verb-wrong": ("wrote == 1 ? \"\" : \"s\", wrote == 1 ? \"is\" : \"are\");", "wrote == 1 ? \"\" : \"s\", wrote == 1 ? \"are\" : \"is\");"),
    "guard-ask-always-answers-set": ("    return wrote != 0;\n}", "    return 1;\n}"),
    "guard-ask-never-answers-set": ("    return wrote != 0;\n}", "    return 0;\n}"),
    "guard-write-ask-unanswered": ("a->hash == GUARD_ASK ? guard_apply(w->ctx, w->mgr) : ", ""),
    "guard-write-not-held": ("    if (guard_hold(w->ctx, w->mgr, f->hash)) {", "    if (0 && guard_hold(w->ctx, w->mgr, f->hash)) {"),
    "guard-write-trace-missing": ("        if (TRACE_ON) hos_log(\"coop: sync: held %s %08x for the dungeon this game is inside\", coop_cat_name(f->cat), f->hash);\n", ""),
    "guard-write-held-answers-set": ("for the dungeon this game is inside\", coop_cat_name(f->cat), f->hash);\n        return 0;", "for the dungeon this game is inside\", coop_cat_name(f->cat), f->hash);\n        return 1;"),
    "guard-apply-ask-without-the-ticket": ("    if (allowed && G.guard_held) {", "    if (G.guard_held) {"),
    "guard-apply-ask-whatever-is-held": ("    if (allowed && G.guard_held) {", "    if (allowed) {"),
    "guard-apply-ask-is-the-boss-ask": ("const CoopApply ask = {.cat = COOP_CAT_N, .hash = GUARD_ASK};", "const CoopApply ask = {.cat = COOP_CAT_N, .hash = BOSS_ASK};"),
    "guard-bind-keeps-the-held": ("    guard_clear();   /* nor the guard flags it gave a dungeon's rooms */\n", ""),
})

# each breaks one rule of why a closed gate is closed (the present tells the shared world a loading game, a dead Link or nothing)
_reason_head = "    const uint64_t loading = entry_of(c, mgr, C_BOOL, BOOL_SIZE, F_LOADING);\n"
MUTATIONS.update({
    "reason-loading-unguarded": ("    if (loading && recomp_load8(c, loading + B_CURRENT)) return COOP_OWNER_ST_LOADING;", "    if (recomp_load8(c, loading + B_CURRENT)) return COOP_OWNER_ST_LOADING;"),
    "reason-loading-not-read": ("    if (loading && recomp_load8(c, loading + B_CURRENT)) return COOP_OWNER_ST_LOADING;", "    if (0 && loading && recomp_load8(c, loading + B_CURRENT)) return COOP_OWNER_ST_LOADING;"),
    "reason-loading-is-dead": ("recomp_load8(c, loading + B_CURRENT)) return COOP_OWNER_ST_LOADING;", "recomp_load8(c, loading + B_CURRENT)) return COOP_OWNER_ST_DEAD;"),
    "reason-loading-read-inverted": ("    if (loading && recomp_load8(c, loading + B_CURRENT)) return", "    if (loading && !recomp_load8(c, loading + B_CURRENT)) return"),
    "reason-dead-in-no-loaded-save": ("    const uint64_t life = G.loaded ? entry_of(c, mgr, C_INT, INT_SIZE, F_LIFE) : 0;", "    const uint64_t life = entry_of(c, mgr, C_INT, INT_SIZE, F_LIFE);"),
    "reason-dead-only-in-no-loaded-save": ("    const uint64_t life = G.loaded ? entry_of(c, mgr, C_INT, INT_SIZE, F_LIFE) : 0;", "    const uint64_t life = !G.loaded ? entry_of(c, mgr, C_INT, INT_SIZE, F_LIFE) : 0;"),
    "reason-life-unguarded": ("    return life && !recomp_load32(c, life + I_CURRENT) ? COOP_OWNER_ST_DEAD : 0;", "    return !recomp_load32(c, life + I_CURRENT) ? COOP_OWNER_ST_DEAD : 0;"),
    "reason-life-read-inverted": ("    return life && !recomp_load32(c, life + I_CURRENT) ? COOP_OWNER_ST_DEAD : 0;", "    return life && recomp_load32(c, life + I_CURRENT) ? COOP_OWNER_ST_DEAD : 0;"),
    "reason-alive-is-paused": ("    return life && !recomp_load32(c, life + I_CURRENT) ? COOP_OWNER_ST_DEAD : 0;", "    return life && !recomp_load32(c, life + I_CURRENT) ? COOP_OWNER_ST_DEAD : COOP_OWNER_ST_PAUSED;"),
    "reason-dead-is-loading": ("    return life && !recomp_load32(c, life + I_CURRENT) ? COOP_OWNER_ST_DEAD : 0;", "    return life && !recomp_load32(c, life + I_CURRENT) ? COOP_OWNER_ST_LOADING : 0;"),
    "reason-dead-before-loading": (_reason_head + "    if (loading && recomp_load8(c, loading + B_CURRENT)) return COOP_OWNER_ST_LOADING;\n    const uint64_t life = G.loaded ? entry_of(c, mgr, C_INT, INT_SIZE, F_LIFE) : 0;\n    return life && !recomp_load32(c, life + I_CURRENT) ? COOP_OWNER_ST_DEAD : 0;",
                                   _reason_head + "    const uint64_t life = G.loaded ? entry_of(c, mgr, C_INT, INT_SIZE, F_LIFE) : 0;\n    if (life && !recomp_load32(c, life + I_CURRENT)) return COOP_OWNER_ST_DEAD;\n    if (loading && recomp_load8(c, loading + B_CURRENT)) return COOP_OWNER_ST_LOADING;\n    return 0;"),
    "reason-reads-the-wrong-int": ("entry_of(c, mgr, C_INT, INT_SIZE, F_LIFE)", "entry_of(c, mgr, C_INT, INT_SIZE, F_RUPEES)"),
    "reason-reason-for-an-open-gate": ("    hos_oot_coop_world_tick(open, open ? 0 : closed_reason(c, mgr));", "    hos_oot_coop_world_tick(open, closed_reason(c, mgr));"),
    "reason-none-for-a-closed-gate": ("    hos_oot_coop_world_tick(open, open ? 0 : closed_reason(c, mgr));", "    hos_oot_coop_world_tick(open, 0);"),
    "reason-swapped-for-an-open-gate": ("    hos_oot_coop_world_tick(open, open ? 0 : closed_reason(c, mgr));", "    hos_oot_coop_world_tick(open, open ? closed_reason(c, mgr) : 0);"),
})


def run_fixture(a, host, coop, temp, name, tries, argv=()):
    """The pieces of coop (host/oot_coop.c's text), compiled with the fixture by the first of tries that compiles, and run: (the flags it compiled with,
    the finished process); None and the compiler's process when none compiles."""
    pieces = temp / (name + "_pieces.c")
    # (pieces a source before a change lacks stay optional, so that a failing-before run reaches the behaviour's checks)
    pieces.write_text("\n".join(piece(coop, m) for m in PIECES if m not in OPTIONAL_PIECES or m in coop) + "\n", encoding="utf-8")
    exe = temp / (name + ".exe")
    base = [a.cc, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I" + str(host)] + \
           (["-DOOT_COOP_SAVE_WRITTEN=1"] if "void hos_oot_coop_save_written(" in coop else []) + [   # (a source before the hook lacks it: its checks are left out)
            '-DOOT_COOP_PIECES="%s"' % pieces.as_posix(), str(ROOT / "tests" / "oot_coop_test.c"), str(host / "coop_state.c"),
            str(host / "coop_scenes.c"), str(host / "coop_proto.c"), str(ROOT / "third_party" / "monocypher" / "monocypher.c"), "-lm", "-o", str(exe)]
    if "int hos_oot_coop_hud_due(" not in coop:   # (a source before the HUD's refresh: the fixture's checks fail, it still builds)
        base.insert(1, "-DOOT_HUD_DUE_MISSING")
    if "int hos_oot_coop_gameplay_ticket_try(" not in coop:   # (a source before the busy lock's own answer: the check fails, the fixture still builds)
        base.insert(1, "-DOOT_TICKET_TRY_MISSING")
    for extra in tries:
        r = subprocess.run(base + extra, capture_output=True, text=True, timeout=300)
        if r.returncode == 0:
            return extra, subprocess.run([str(exe)] + list(argv), capture_output=True, text=True, timeout=300)
    return None, r


def hud_wiring(coop, host):
    """The HUD's refresh of a dungeon's map, compass and boss key (tests/oot_coop_test.c check_hud_refresh runs the pieces; the tick that runs the
    game's refresh is tests/test_hud_refresh.py's): where the write is noted and where the debt is paid."""
    write = piece(coop, "static int progress_write(")
    assert write.count("hud_note();") == 1 and "if (f->hud) hud_note();" in write, "progress_write notes a HUD item it set"
    assert write.index("if (!set_flag(") < write.index("hud_note();"), "the note follows the set that was made, never a set that waited for the ring"
    assert coop.count("hud_note(") == 2, "the note is made in one place"
    due = piece(coop, "int hos_oot_coop_hud_due(")
    assert "events_idle(c)" in due and "G.playing" in due, "the refresh is owed in play and outside events only"
    assert "__atomic_compare_exchange_n(&G.hud_at" in due, "the debt is taken once, and a write that came meanwhile keeps its own wait"
    assert "G.hud_at" in piece(coop, "static void unbind("), "another save drops the debt"
    for member in ("0x58aeb8fb", "0xc7692e3f", "0x5fb83617"):   # (the hashes of IsGetMap, IsGetCompass, IsGetBossKey: murmur3 of the member's name)
        assert member in coop, "the dungeon struct's member %s is looked for" % member
    assert "int hos_oot_coop_hud_due(Ctx *c);" in (host / "oot_coop.h").read_text(encoding="utf-8"), "oot_coop.h declares what the HUD's tick asks"


def boss_wiring(coop, docs):
    """What the end sets of the eight bosses need outside the cut-out pieces (the list of what is missing; empty when it all is there): the present asks for
    them through the progress ticket, once a frame and only while one waits; every bind forgets what the room gave; the classification leaves the fights' flags
    out; the apply holds the proof flags back and answers the ask; and docs/coop.md says what a beaten boss is for the room, what stays each game's own, the
    heart container's rule and what is not carried."""
    problems = []

    def part(marker):
        return piece(coop, marker) if coop.count(marker) == 1 else ""

    def need(ok, text):
        if not ok:
            problems.append(text)

    need("static const BossSet boss_sets[BOSS_N]" in coop, "host/oot_coop.c has no boss sets (boss_sets)")
    apply_text = part("static void apply(")
    need("BOSS_ASK" in apply_text and "G.boss_wait" in apply_text and "coop_gameplay_dispatch(" in apply_text,
         "apply() does not ask for the end sets through the progress ticket (BOSS_ASK, only while G.boss_wait)")
    need("boss_clear();" in part("static void bind_tables("), "a bind does not forget what the room gave of a boss's set (boss_clear in bind_tables)")
    need("boss_own(h)" in part("static Class classify("), "classify does not leave the fights' flags out of the table (boss_own)")
    write_text = part("static int progress_write(")
    need("boss_hold(" in write_text and "BOSS_ASK" in write_text, "progress_write does not hold the proof flags back and answer the ask")
    need("events_idle(c)" in part("static int boss_apply(") and "string_text(" in part("static int boss_apply("),
         "the end set is not given only in no event and outside the boss's dungeon (events_idle, the map's name)")
    section = ""
    if "\n### A beaten boss\n" in docs:
        section = docs[docs.index("\n### A beaten boss\n") + 1:]
        ends = [section.index(heading, 5) for heading in ("\n### ", "\n## ") if heading in section[5:]]
        section = section[: min(ends)] if ends else section
    for words in ("one set", "proof", "in one frame", "outside", "heart container", "quest step", "each game's own"):
        need(words in section, "docs/coop.md's section 'A beaten boss' does not say %r" % words)
    return problems


def hint_wiring(coop):
    """What the hints', tutorials' and first talks' markers need outside the cut-out pieces (the list of what is missing; empty when it all is there): the thread that makes the
    story scenes' list gives the module the four structs' kinds (without them no file names a marker, so every one would be each player's own, the pause map's icons' too), and the table
    is made from the same kinds."""
    problems = []
    work = piece(coop, "static void scenes_work(") if coop.count("static void scenes_work(") == 1 else ""
    if "scenes_unzs, seen_kinds, sizeof seen_kinds / sizeof *seen_kinds}" not in work:
        problems.append("scenes_work does not give coop_scenes_make the kinds of the hint, tutorial and first-talk structs (seen_kinds)")
    if "struct_of(c, mgr, seen_kinds[i].hash)" not in (piece(coop, "static int build_table(") if coop.count("static int build_table(") == 1 else ""):
        problems.append("build_table does not read the members of the seen_kinds structs")
    return problems


def chest_wiring(coop):
    """What a chest's gift needs outside the cut-out pieces (the list of what is missing; empty when it all is there): the scan reads the chests' flags every frame (the
    frame a chest's event ends is the one its gift is tied in, before the present's apply), the progress writer notes a chest it sets after the set that was made, a bind
    forgets the note, the events' memory is kept where the room's values are held, and the table reads the chests' struct."""
    problems = []

    def part(marker):
        return piece(coop, marker) if coop.count(marker) == 1 else ""

    scan = part("static void scan(")
    if "i < G.nchests; i++" not in scan or "scan_flag(c, mgr, f, now)" not in scan:
        problems.append("scan does not read the chests' flags every frame (G.nchests)")
    write = part("static int progress_write(")
    if "if (f->chest) f->room_set = 1;" not in write or write.find("if (!set_flag(") > write.find("f->room_set = 1;"):
        problems.append("progress_write does not note a chest flag it set after the set that was made (room_set)")
    if "f->room_set = 0;" not in part("static void bind_tables("):
        problems.append("a bind does not forget the room's notes of chest flags (room_set in bind_tables)")
    hold = part("static int events_hold(")
    if "G.ev_end = now;" not in hold or "G.ev_start =" not in hold:
        problems.append("events_hold does not keep when the latest event began and ended (ev_start, ev_end)")
    if "struct_of(c, mgr, S_TREASURE_BOX)" not in part("static int build_table("):
        problems.append("build_table does not read the members of the chests' struct (S_TREASURE_BOX)")
    if "chest_opened(f, now);" not in part("static void scan_flag("):
        problems.append("scan_flag does not tell chest_opened when a chest's flag turns on")
    return problems


def guard_wiring(coop, docs):
    """What a dungeon's guard flags need outside the cut-out pieces (the list of what is missing; empty when it all is there): the progress writer holds a guard flag back
    when the game has not got it and answers the ask for the held ones; the present asks for them through the progress ticket, once a frame and only while one is held;
    every bind forgets them; they are held and set by the map's name and by the game's own setter; and docs/coop.md says what a guard flag is, where it is held, where
    it is set and what the hold does not do."""
    problems = []

    def part(marker):
        return piece(coop, marker) if coop.count(marker) == 1 else ""

    def need(ok, text):
        if not ok:
            problems.append(text)

    need("static const GuardFlag guard_flags[GUARD_N]" in coop, "host/oot_coop.c has no guard flags (guard_flags)")
    apply_text = part("static void apply(")
    need("    if (allowed && G.guard_held) {" in apply_text and "const CoopApply ask = {.cat = COOP_CAT_N, .hash = GUARD_ASK};\n        coop_gameplay_dispatch(&G.gameplay, &ticket, &ask, sizeof ask, &game);\n    }" in apply_text,
         "apply() does not ask for the held guard flags through the progress ticket (GUARD_ASK, once a frame, only with the ticket and while G.guard_held)")
    need("guard_clear();" in part("static void bind_tables("), "a bind does not forget the guard flags the room gave (guard_clear in bind_tables)")
    write_text = part("static int progress_write(")
    need("guard_hold(" in write_text and "GUARD_ASK" in write_text and write_text.find("apply_value(") < write_text.find("guard_hold("),
         "progress_write does not hold a guard flag back (after the check that the game lacks it) and answer the ask")
    need("string_text(" in part("static int guard_hold(") and "string_text(" in part("static int guard_apply("),
         "the guard flags are not held and set by the map's name (string_text in guard_hold and guard_apply)")
    need("set_flag(" in part("static int guard_apply(") and "set_flag(" not in part("static int guard_hold("),
         "the held flags are not set by the game's own setter, in guard_apply alone")
    section = ""
    if "\n### A dungeon's guard flags\n" in docs:
        section = docs[docs.index("\n### A dungeon's guard flags\n") + 1:]
        ends = [section.index(heading, 5) for heading in ("\n### ", "\n## ") if heading in section[5:]]
        section = section[: min(ends)] if ends else section
    for words in ("43", "inside", "outside", "held", "at once", "list's order", "not carried", "each game's own"):
        need(words in section, "docs/coop.md's section 'A dungeon's guard flags' does not say %r" % words)
    return problems


def reason_wiring(coop, docs):
    """What the reason of a closed gate needs outside the cut-out pieces (the list of what is missing; empty when it all is there): the present gives the shared world the
    reason when the gate is closed and none when it is open, in the one call it makes, and docs/coop.md says what a loading game and a dead one tell the room."""
    problems = []
    present = piece(coop, "void hos_oot_coop_present(") if coop.count("void hos_oot_coop_present(") == 1 else ""
    if "    hos_oot_coop_world_tick(open, open ? 0 : closed_reason(c, mgr));" not in present or coop.count("hos_oot_coop_world_tick(") != 1:
        problems.append("the present does not give the shared world the reason of a closed gate, and none for an open one (hos_oot_coop_world_tick(open, open ? 0 : closed_reason(c, mgr)), the one call)")
    section = ""
    if "**A game that waits says" in docs:
        section = docs[docs.index("**A game that waits says"):]
        section = section[: section.index("\n- **")]
    for words in ("loading", "dead", "10 s", "at once", "paused", "downed"):
        if words not in section:
            problems.append("docs/coop.md's paragraph 'A game that waits says' does not say %r" % words)
    return problems

def presence_wiring(coop):
    """The presence capability is granted from the permissions the game applies (coop_presence_permissions: the room's mask and the place bit that down but not out implies), not from the raw rule."""
    problems = []
    if coop.count("presence = coop_presence_permissions(&offer.rules);") != 1:
        problems.append("gameplay_context_locked does not take the presence permissions from coop_presence_permissions(&offer.rules)")
    if "COOP_RULE_PRESENCE" in coop:
        problems.append("host/oot_coop.c reads the presence rule itself (COOP_RULE_PRESENCE); coop_presence_permissions applies the place bit that down but not out implies")
    return problems

def run_mutation(a, host, coop, docs, temp, name):
    """One broken copy of host/oot_coop.c (MUTATIONS[name]): (name, whether it was caught, the first line of what caught it)."""
    old, new = MUTATIONS[name]
    if coop.count(old) != 1:
        raise SystemExit("mutation anchor missing or ambiguous: %s (%d): %s" % (name, coop.count(old), old[:70]))
    broken = coop.replace(old, new, 1)
    if boss_wiring(broken, docs) or hint_wiring(broken) or chest_wiring(broken) or guard_wiring(broken, docs) or reason_wiring(broken, docs) or presence_wiring(broken):
        return name, True, "the wiring check fails"
    # (a broken copy compiles without -Werror and without the sanitizers, and may leave a variable unused: only the real source is held to them)
    extra, r = run_fixture(a, host, broken, temp, name, [["-Wno-error"]])
    if extra is None:
        return name, False, "the mutated copy does not compile: " + (r.stdout + r.stderr)[:300]
    return name, r.returncode != 0, (r.stderr.strip().splitlines() or ["no output"])[0]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source-root", type=Path, default=ROOT, help="production sources for a failing-before check; this checkout's fixture is retained")
    p.add_argument("--mutation", choices=sorted(MUTATIONS), help="one deliberately broken copy of host/oot_coop.c; the fixture must fail")
    p.add_argument("--mutations", action="store_true", help="every deliberately broken copy (the ocarina's ask and the bosses' end sets); each must make the fixture or the wiring check fail")
    p.add_argument("--case", choices=("all", "accept-log-coop", "accept-log-pvp"), default="all",
                   help="run only the selected acceptance-log regression")
    a = p.parse_args()
    host = a.source_root.resolve() / "host"
    coop = (host / "oot_coop.c").read_text(encoding="utf-8")
    docs = (a.source_root.resolve() / "docs" / "coop.md").read_text(encoding="utf-8")
    if a.mutation:
        with tempfile.TemporaryDirectory(prefix="longshot-oot-coop-mutation-") as temp:
            name, caught, line = run_mutation(a, host, coop, docs, Path(temp), a.mutation)
        print("%s: %s (%s)" % ("CAUGHT" if caught else "SURVIVED", name, line))
        return 0 if caught else 1
    problems = 0   # (a wiring that is wrong does not keep the fixture from running: both say what is wrong)
    try:
        wiring((host / "nn_fs.c").read_text(encoding="utf-8"), (host / "nvn_native.c").read_text(encoding="utf-8"), coop, (host / "hos_main.c").read_text(encoding="utf-8"))
        print("the wiring: the present's last call, OpenFile's hooks, the save lock in the save mount's writes, no direct write")
    except AssertionError as e:
        print("FAIL: %s" % e)
        problems = 1
    named = left_out_flags_are_named_nowhere_else(a.source_root.resolve(), host, coop)
    if named:
        print("FAIL: %s" % named)
        problems = 1
    else:
        print("the flags left out of the room are named in no other source (but the age)")
    boss_problems = boss_wiring(coop, (a.source_root.resolve() / "docs" / "coop.md").read_text(encoding="utf-8"))
    boss_problems += hint_wiring(coop)
    boss_problems += chest_wiring(coop)
    boss_problems += guard_wiring(coop, docs)
    boss_problems += presence_wiring(coop)
    boss_problems += reason_wiring(coop, docs)
    boss_problems += fairy_wiring(coop, docs)
    for problem in boss_problems:   # (reported, and the fixture still runs: a failing-before run shows the behaviour's checks too)
        print("FAIL: %s" % problem)
    if boss_problems:
        problems = 1
    with tempfile.TemporaryDirectory(prefix="longshot-oot-coop-") as temp:
        temp = Path(temp)

        tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" else [["-D_CRT_SECURE_NO_WARNINGS", "-D_CRT_NONSTDC_NO_DEPRECATE"]]
        extra, r = run_fixture(a, host, coop, temp, "oot_coop", tries, [a.case] if a.case != "all" else [])
        if extra is None:
            print(r.stdout + r.stderr)
            print("FAIL: the fixture does not compile")
            return 1
        print("compiled%s" % (" with " + " ".join(extra) if extra else ""))
        sys.stdout.write(r.stdout + r.stderr)
        try:
            hud_wiring(coop, host)
        except AssertionError as e:
            print("FAIL: %s" % e)
            return 1
        if r.returncode:
            print("FAIL: tests/oot_coop_test.c exited %d" % r.returncode)
            return 1
        if problems:
            return 1
        if a.mutations:
            # (a broken copy compiles without -Werror and without the sanitizers: it is the fixture's checks that must fail it, not the compiler)
            results = [run_mutation(a, host, coop, docs, temp, n) for n in sorted(MUTATIONS)]
            for name, caught, line in results:
                print("%s: %s (%s)" % ("CAUGHT" if caught else "SURVIVED", name, line))
            survived = [n for n, caught, _ in results if not caught]
            if survived:
                print("FAIL: %d of %d mutations survived: %s" % (len(survived), len(results), ", ".join(survived)))
                return 1
            print("PASS: all %d compiled mutations caught" % len(results))
    return problems


if __name__ == "__main__":
    sys.exit(main())
