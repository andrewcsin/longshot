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
