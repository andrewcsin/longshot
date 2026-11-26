use super::*;
use api::services::gfx_programs::constant_of;
use api::services::host::ProgramHookKind;
use api::settings::Store;

#[test]
fn grass_distances_choice_is_its_reach() {
    assert_eq!([0, 1, 2, 3].map(reach), [1.0, 2.0, 3.0, 4.0]);
    assert_eq!(reach(-1), 1.0, "a value no choice has: the game's");
    assert_eq!(reach(4), 1.0);
}

#[test]
fn each_word_is_a_hook_the_renderer_takes() {
    // (the renderer's grass_distance.h scaled these: the radius by the reach, the fades' reciprocals by its inverse)
    for w in &PROGRAMS {
        let program = u64::from_str_radix(w.program, 16).expect("16 hex digits");
        let k = constant_of(program, &hook_options(w, 4.0)).expect("a hook scaleConstant takes");
        let power = if w.reciprocal { -1 } else { 1 };
        assert_eq!(k, ProgramHookKind::Constant { program, buffer: 3, word: w.word, factor: 4.0, power });
    }
    let radius: Vec<_> = PROGRAMS.iter().filter(|w| !w.reciprocal).map(|w| (w.program, w.word)).collect();
    assert_eq!(radius, [("383a566958350efe", 75)]);
}

#[test]
fn its_rows_keep_their_keys_and_are_kept_in_the_options_file() {
    let m = manifest();
    assert_eq!(m.id, ID);
    assert_eq!(m.permissions.as_ref(), ["gfx.constants"]);
    let keys: Vec<&str> = m.settings.iter().map(|s| s.key.as_ref()).collect();
    let mut want = vec![GRASS_DISTANCE, GLOBAL];
    want.extend(MULTIPLIERS);
    want.extend(VALUES);
    want.push(RESET);
    assert_eq!(keys, want);
    for s in m.settings.iter().filter(|s| s.key != RESET) {
        assert_eq!(s.store, Store::Options, "{}", s.key);
        assert!(s.native.abi.is_empty(), "{}: the renderer reads none of them now", s.key);
    }
    for s in m.settings.iter().filter(|s| VALUES.contains(&s.key.as_ref())) {
        assert_eq!(s.native.shown_in, [0], "{}: shown while the global multipliers are off", s.key);
    }
}

#[test]
fn the_areas_rows_lock_until_its_turf_is_ready_and_reset_until_it_has_edits() {
    let why = |ready, edited| locks(ready, edited).map(|(_, w)| w);
    assert_eq!(why(false, false), [Some(NO_AREA); 5], "no area: every value row and Reset");
    assert_eq!(why(true, false), [None, None, None, None, Some(NOTHING_TO_RESET)], "nothing to reset yet");
    assert_eq!(why(true, true), [None; 5]);
    let keys = locks(true, true).map(|(k, _)| k);
    assert_eq!(keys[..4], VALUES, "the area's value rows");
    assert_eq!(keys[4], RESET);
}

#[test]
fn the_multipliers_and_values_show_scaled() {
    let m = manifest();
    let scale = |key: &str| m.settings.iter().find(|s| s.key == key).and_then(|s| s.format.scale);
    for key in MULTIPLIERS {
        assert_eq!(scale(key), Some(0.1), "{key}: kept in tenths, shown as a factor");
    }
    assert_eq!(scale(VALUES[0]), Some(0.1), "Fade start in metres");
    assert_eq!(scale(VALUES[3]), Some(0.01), "Far power, kept in hundredths");
    assert_eq!(scale(VALUES[1]), None);
}
