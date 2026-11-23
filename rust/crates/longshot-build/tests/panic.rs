//! A bug's panic is said as an `error` event and the process ends with status 1 (the `panic-test` command of a debug
//! build panics on a worker thread).

#[test]
fn a_panic_is_an_internal_error_event_and_status_1() {
    let out = std::process::Command::new(env!("CARGO_BIN_EXE_longshot-build"))
        .args(["panic-test", "--json"])
        .output()
        .unwrap();
    assert_eq!(out.status.code(), Some(1));
    let stdout = String::from_utf8(out.stdout).unwrap();
    let last: serde_json::Value = serde_json::from_str(stdout.lines().last().expect("an event")).unwrap();
    assert_eq!((last["type"].as_str(), last["code"].as_str()), (Some("error"), Some("internal_error")), "{stdout}");
    assert!(last["text"].as_str().unwrap().contains("a test's panic"));
}
