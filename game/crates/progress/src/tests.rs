use super::*;

/// A synthetic progress.sav (no game data): header, a Bool section, an Enum section, the key section's entry, then the
/// 64-bit key list.
fn save(flags: &[(u32, u32)], quests: &[(u32, u32)], keys: &[u64]) -> Vec<u8> {
    let mut table = vec![(0, 0)];
    table.extend(flags);
    table.push((0, 6));
    table.extend(quests);
    table.extend([(0, KEYS_SECTION), (KEYS_ENTRY, 0)]);
    let end = 0x20 + table.len() * 8;
    let mut d = vec![0u8; 0x20];
    d[..4].copy_from_slice(&MAGIC.to_le_bytes());
    d[8..12].copy_from_slice(&(end as u32).to_le_bytes());
    for (h, v) in table {
        d.extend(h.to_le_bytes());
        d.extend(if h == KEYS_ENTRY { end as u32 } else { v }.to_le_bytes());
    }
    for k in keys.iter().chain([&0]) {
        d.extend(k.to_le_bytes());
    }
    d
}

/// One catalogue line (chapter 0, a place, a test, its needs and its effects), read as Longshot reads it.
fn line(test: &str, needs: &str, effects: &str) -> Item {
    let text = format!("#chapter\t0\tOne\tOne\n0\tField\tL\t\t{test}\t{needs}\t\t\t\t\t{effects}\n");
    Catalogue::read(&text).unwrap().items.remove(0)
}

#[test]
fn the_hash_is_murmur3_x86_32_with_seed_0() {
    assert_eq!(hash(b""), 0);
    assert_eq!(hash(b"hello"), 0x248b_fa47);
    assert_eq!(hash(b"The quick brown fox jumps over the lazy dog"), 0x2e4f_f723);
}

#[test]
fn the_built_in_catalogue_reads() {
    let c = CATALOGUE.as_ref().unwrap();
    assert!(c.chapters.len() >= 11 && c.items.len() > 400);
    assert!(c.items.iter().all(|i| i.chapter < c.chapters.len()));
}

/// The shipped catalogue names its flags: no token in a test is a bare hash (a number past what a value holds).
#[test]
fn the_built_in_catalogue_names_its_flags() {
    let text = include_str!("../../../mods/progress/data/catalogue.tsv");
    for (n, l) in text.lines().enumerate().filter(|(_, l)| !l.starts_with('#') && !l.is_empty()) {
        let col: Vec<&str> = l.split('\t').collect();
        let tests = col[4].split('/').chain(col[5].split(['|', ';', '/']));
        for test in tests.map(|t| t.trim_start_matches("not ")) {
            if test.starts_with("key ") || test.starts_with("gs ") {
                continue;
            }
            for t in test.split(' ') {
                assert!(!t.parse::<u64>().is_ok_and(|v| v > 0xffff), "line {}: {t} in {test:?}", n + 1);
            }
        }
    }
}

/// Every Piece of Heart line gives exactly one Piece of Heart when marked, minigame rewards included (Fishing Pond and
/// the Lab Diving Test are given by the minigame's code, not by a scene).
#[test]
fn each_piece_of_heart_line_gives_one_piece() {
    let c = CATALOGUE.as_ref().unwrap();
    let pieces: Vec<&Item> = c.items.iter().filter(|i| i.name(true).starts_with("Piece of Heart")).collect();
    assert!(pieces.len() >= 36);
    for i in pieces {
        let n = i.effects.split(';').filter(|o| o.trim().starts_with("piece ")).count();
        assert_eq!(n, 1, "{}: {}", i.name(true), i.effects);
    }
}

#[test]
fn a_name_reads_as_its_hash() {
    let (chest, step, after) = (hash(b"IsGet.Obj_Example"), hash(b"Step_Example"), hash(b"Done"));
    let s = Save::read(&save(&[(chest, 1)], &[(step, after)], &[])).unwrap();
    assert!(line("bool IsGet.Obj_Example 0", "", "").done(&s));
    assert!(line("enum Step_Example Start Done", "", "").done(&s));
    assert!(!line("enum Step_Example Start Later", "", "").done(&s));
    assert!(line("bool 99 0", "", "").done(&Save::read(&save(&[(99, 1)], &[], &[])).unwrap()), "digits: a number");
}

#[test]
fn a_save_cut_short_or_in_another_format_does_not_read() {
    let d = save(&[(7, 1)], &[], &[5]);
    assert!(Save::read(&d).is_some());
    assert!(Save::read(&d[..d.len() - 4]).is_none(), "the key list must end with its 0");
    assert!(Save::read(b"not a save at all, not even close").is_none());
}

#[test]
fn a_flag_missing_from_the_save_reads_as_its_default_and_a_missing_key_as_not_done() {
    let s = Save::read(&save(&[], &[], &[])).unwrap();
    assert!(!line("bool Missing 0", "", "").done(&s));
    assert!(line("bool Missing 1", "", "").done(&s));
    assert!(!line("key 12345678901234", "", "").done(&s));
}

#[test]
fn completing_a_line_writes_what_the_game_gives() {
    // a chest (its flag), a bag held (wallet 200), a counter, the rupees, a key, and the heart fields
    let (chest, wallet, wallet_big, bombs, rupees, pieces, life, max) = (1, 2, 3, 4, 5, 6, 7, 8);
    let d = save(
        &[(chest, 0), (wallet, 1), (wallet_big, 0), (bombs, 18), (rupees, 190), (pieces, 3), (life, 20), (max, 24)],
        &[],
        &[9],
    );
    let read = |d: &[u8]| Save::read(d).unwrap();
    let l = line(
        &format!("bool {chest} 0"),
        "",
        &format!(
            "set {chest} 1 ; stock {rupees} 20 bag:{wallet}=200,{wallet_big}=500|base:99 ; stock {bombs} 5 max:20 ; \
             key 5 ; piece {pieces} {life} {max}"
        ),
    );
    let s = read(&complete(&d, &l).unwrap());
    assert!(l.done(&s));
    assert_eq!(s.values[&rupees], 200, "the wallet held caps the rupees");
    assert_eq!(s.values[&bombs], 20, "a counter stops at its cap");
    assert_eq!(
        (s.values[&pieces], s.values[&max], s.values[&life]),
        (0, 28, 28),
        "four pieces make a heart, hearts full"
    );
    assert_eq!(s.keys, HashSet::from([5, 9]));
    // sorted in the file, as the game writes it (a key out of order is ignored when the game loads the save)
    let done = complete(&d, &l).unwrap();
    assert_eq!(key_list(&done, keys_start(&done).unwrap()).unwrap().0, [5, 9]);
    // done already: no going back, nothing written again
    assert!(complete(&complete(&d, &l).unwrap(), &l).is_err());
}

#[test]
fn completing_a_line_refuses_a_save_with_data_after_the_key_list() {
    let chest = 1;
    let l = line(&format!("bool {chest} 0"), "", &format!("set {chest} 1 ; key 5"));
    let d = save(&[(chest, 0)], &[], &[9]);
    assert!(complete(&d, &l).is_ok());
    // the list grows by a key: what follows it would move under any offset that pointed there
    let mut after = d.clone();
    after.extend([1u8; 8]);
    assert!(complete(&after, &l).is_err_and(|e| e.to_string().contains("after the key list")));
}

#[test]
fn completing_a_line_by_names_writes_the_named_fields() {
    let (chest, quest) = (hash(b"IsTreasureBoxOpen.Example"), hash(b"Step_Example"));
    let (start, done) = (hash(b"Start"), hash(b"Done"));
    let d = save(&[(chest, 0)], &[(quest, start)], &[]);
    let l = line(
        "bool IsTreasureBoxOpen.Example 0",
        "",
        "set IsTreasureBoxOpen.Example 1 ; step Step_Example Done Start,Done",
    );
    let s = Save::read(&complete(&d, &l).unwrap()).unwrap();
    assert_eq!((s.values[&chest], s.values[&quest]), (1, done));
}

#[test]
fn a_quest_moves_on_only_from_where_it_is_and_never_back() {
    let (step, flag, other) = (0x51, 0x52, 0x53);
    let (a, b, c, done) = (10, 11, 12, 13);
    let order = format!("{a},{b},{c},{done}");
    let effects = format!(
        "from {step} {b} {order} ; set {flag} 1 ; step {step} {b} {order} ; \
         from {step} {done} {order} ; set {other} 1 ; step {step} {done} {order}"
    );
    let l = line(&format!("enum {step} {a} {done}"), "", &effects);
    // the quest at step c already: what step b's scenes write is not written again, the rest is
    let d = save(&[(flag, 0), (other, 0)], &[(step, c)], &[]);
    let s = Save::read(&complete(&d, &l).unwrap()).unwrap();
    assert_eq!((s.values[&flag], s.values[&other], s.values[&step]), (0, 1, done));
}

#[test]
fn a_line_not_feasible_or_without_effects_is_refused() {
    let (flag, need, bottle_ok, bottle) = (1, 2, 3, 4);
    let d = save(&[(flag, 0), (need, 0), (bottle_ok, 1), (bottle, 50)], &[], &[]);
    let needs = line(&format!("bool {flag} 0"), &format!("bool {need} 0"), &format!("set {flag} 1"));
    assert!(complete(&d, &needs).is_err(), "its needs are not met");
    let negated = line(&format!("bool {flag} 0"), &format!("not bool {need} 0"), &format!("set {flag} 1"));
    assert!(complete(&d, &negated).is_ok(), "\"not\" asks for something not done");
    assert!(complete(&d, &line(&format!("bool {flag} 0"), "", "")).is_err(), "no known effects");
    let poe = line(&format!("bool {flag} 0"), "", &format!("set {flag} 1 ; bottle {bottle_ok}:{bottle} 50 60"));
    let s = Save::read(&complete(&d, &poe).unwrap()).unwrap();
    assert_eq!(s.values[&bottle], 60, "the empty bottle filled");
    // no empty bottle: the line is still done (a Big Poe is sold, its bottle empties again), no bottle touched
    let full = save(&[(flag, 0), (bottle_ok, 1), (bottle, 60)], &[], &[]);
    let s = Save::read(&complete(&full, &poe).unwrap()).unwrap();
    assert_eq!((s.values[&flag], s.values[&bottle]), (1, 60));
}

#[test]
fn one_thing_kept_in_two_fields_is_done_by_either() {
    // the same chest seen from two maps: the game writes the field of the map it was opened from
    let (from_woods, from_forest) = (1, 2);
    let chest = line(&format!("bool {from_woods} 0/bool {from_forest} 0"), "", "");
    assert!(chest.done(&Save::read(&save(&[(from_woods, 0), (from_forest, 1)], &[], &[])).unwrap()));
    assert!(!chest.done(&Save::read(&save(&[(from_woods, 0), (from_forest, 0)], &[], &[])).unwrap()));
}

#[test]
fn a_line_is_feasible_when_one_path_meets_all_its_needs() {
    let (sword, boots, bow) = (1, 2, 3);
    let b = line("bool 10 0", &format!("bool {sword} 0;bool {boots} 0|bool {bow} 0"), "");
    let with = |flags: &[(u32, u32)]| Save::read(&save(flags, &[], &[])).unwrap();
    assert!(!b.feasible(&with(&[(sword, 1), (boots, 0), (bow, 0)])));
    assert!(b.feasible(&with(&[(sword, 1), (boots, 1), (bow, 0)])));
    assert!(b.feasible(&with(&[(sword, 0), (boots, 0), (bow, 1)])));
}
