use super::*;

fn schema() -> Schema {
    Schema::native()
}

fn lines(text: &str) -> OptionsDoc {
    OptionsDoc::parse(text)
}

#[test]
fn choices_are_named_by_their_labels() {
    assert_eq!(name_of("Auto (this PC)"), "auto-this-pc");
    assert_eq!(name_of("Per frame"), "per-frame");
    assert_eq!(name_of("2x"), "2x");
    assert_eq!(name_of("  -- "), "");
}

#[test]
fn only_what_differs_from_the_defaults_is_written_under_its_mod() {
    let s = schema();
    let doc = lines("options_version=9\ngame_speed=0\nvsync=0\npad_a=1,2\nmemory_budget=3\nfrom_a_mod=hello\n");
    let text = write(&doc, &s, &BTreeMap::from([("from_a_mod".to_owned(), "someone/mod".to_owned())]));
    let t: Table = text.parse().expect("TOML");
    assert_eq!(t["system/gameplay"]["game_speed"].as_str(), Some("per-frame"), "{text}");
    assert!(!text.contains("vsync"), "at its default: no line\n{text}");
    assert!(!text.contains("options_version"), "{text}");
    assert_eq!(t[LINES]["pad_a"].as_str(), Some("1,2"));
    assert_eq!(t[LINES]["memory_budget"].as_integer(), Some(3));
    assert_eq!(t["someone/mod"]["from_a_mod"].as_str(), Some("hello"));
    assert!(text.starts_with('#'), "its header");
}

#[test]
fn a_file_written_reads_back_as_the_same_lines() {
    let s = schema();
    let doc = lines("game_speed=0\nmenu_size=3\noutput_res=2560x1440\ntoggle_sprint=1\npad_a=1,2\nx=y z\n");
    let text = write(&doc, &s, &BTreeMap::new());
    let back = read(&text, &s).expect("read");
    assert!(back.dropped.is_empty(), "{:?}", back.dropped);
    for k in ["game_speed", "menu_size", "output_res", "pad_a", "x"] {
        assert_eq!(back.doc.value_text(k), doc.value_text(k), "{k}\n{text}");
    }
    assert_eq!(write(&back.doc, &s, &back.owners), text, "written again: the same bytes");
}

#[test]
fn a_value_that_is_none_of_its_settings_is_left_out_and_an_unknown_one_kept() {
    let s = schema();
    let r = read(
        "[\"system/gameplay\"]\ngame_speed = \"warp\"\n[\"system/graphics\"]\nvsync = true\n\
         [\"someone/else\"]\nthing = 5\n",
        &s,
    )
    .expect("TOML");
    assert_eq!(r.doc.value_text("game_speed"), None, "its default");
    assert!(r.dropped.iter().any(|d| d.contains("warp")), "{:?}", r.dropped);
    assert_eq!(r.doc.value_text("thing"), Some("5"), "kept for its mod");
    assert_eq!(r.owners["thing"], "someone/else");
    assert!(read("this is = not [toml", &s).is_err());
}

#[test]
fn the_quality_presets_rows_are_a_layer_under_the_file() {
    let s = schema();
    let doc = lines("quality_preset=2\nsharpness=30\nframe_pacing=1\nmemory_budget=2\n");
    let text = write(&doc, &s, &BTreeMap::new());
    assert!(!text.contains("sharpness") && !text.contains("memory_budget"), "the preset's own: no line\n{text}");
    let back = read(&text, &s).expect("read");
    assert_eq!(back.doc.value_text("sharpness"), Some("30"), "the preset's, read back");
    let custom = write(&lines("quality_preset=2\nsharpness=45\n"), &s, &BTreeMap::new());
    assert!(custom.contains("sharpness = 45"), "the player's own over the preset's\n{custom}");
}

#[test]
fn the_runs_settings_are_read_as_the_files_and_the_highest_wins() {
    let s = schema();
    let mut bad = Vec::new();
    let (cli, _) = crate::run_set::parse("system/gameplay:game_speed=per-frame");
    let (env, _) = crate::run_set::parse("system/gameplay:game_speed=1,system/graphics:vsync=on,someone/x:y=2");
    let (wrong, _) = crate::run_set::parse("system/graphics:vsync=sideways");
    let o = overrides(&s, &cli, &[], &env, &mut bad);
    assert!(o.contains(&("game_speed".to_owned(), "0".to_owned())), "--set over LONGSHOT_SET: {o:?}");
    assert!(o.contains(&("vsync".to_owned(), "1".to_owned())), "{o:?}");
    assert!(bad.is_empty(), "a script mod's: the service's alone {bad:?}");
    assert!(overrides(&s, &wrong, &[], &BTreeMap::new(), &mut bad).is_empty());
    assert_eq!(bad.len(), 1, "{bad:?}");
    let listed = list(&s);
    assert!(listed.contains("system/gameplay:game_speed = \"real-time\""), "{listed}");
}
