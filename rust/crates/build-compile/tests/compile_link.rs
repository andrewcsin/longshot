//! A synthetic compile and link with the PC's clang: two C files and a header, no game. An unchanged rebuild compiles
//! nothing and links nothing; one changed source compiles that one; a header compiles what includes it; another work
//! folder with the same store compiles nothing.

use build_compile::compile::Keys;
use build_compile::key::{self, Anchors};
use build_compile::plan::{Kind, Module, Unit};
use build_compile::state::State;
use build_compile::store::Store;
use build_compile::{Session, compile_all, link};
use build_core::report::{Format, Reporter};
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

fn clang() -> Option<PathBuf> {
    build_compile::toolchain::which("clang")
}

#[derive(Clone, Default)]
struct Buf(Arc<Mutex<Vec<u8>>>);

impl std::io::Write for Buf {
    fn write(&mut self, b: &[u8]) -> std::io::Result<usize> {
        self.0.lock().unwrap().extend_from_slice(b);
        Ok(b.len())
    }
    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

/// The JSON lines of one compile of `src`'s files into `work`, with `store`; the object keys.
fn build(cc: &Path, src: &Path, work: &Path, store: &Path) -> (Vec<serde_json::Value>, Vec<Option<String>>, PathBuf) {
    let obj = work.join("obj");
    std::fs::create_dir_all(&obj).unwrap();
    let unit = |name: &str| Unit {
        name: name.to_string(),
        module: Module::Game,
        kind: Kind::Tree,
        compiler: cc.to_path_buf(),
        source: src.join(name),
        object: obj.join(name.replace(".c", ".o")),
        flags: vec!["-O1".into(), "-g0".into(), format!("-I{}", src.join("include").display())],
        extra: vec![],
        depfile: true,
        third_party: false,
        kept: None,
    };
    let units = vec![unit("main.c"), unit("other.c")];
    let state = State::load(work);
    let store = Store::open(store);
    let mut anchors = Anchors::new();
    anchors.add("root", src);
    anchors.add("work", work);
    let mut compilers = HashMap::new();
    compilers.insert(cc.to_path_buf(), state.compiler(cc, || key::compiler_identity(cc)).unwrap());
    let id = compilers[cc].clone();
    let keys = Keys::new(anchors, &state, &store, None, compilers);
    let buf = Buf::default();
    let r = Reporter::to(Format::Json, Box::new(buf.clone()));
    let costs = HashMap::new();
    let c = compile_all(&units, &keys, &Session { jobs: 1, gate: None, costs: &costs, reporter: &r, compdb: None })
        .unwrap();
    assert!(c.failed.is_empty(), "{:?}", c.failed);
    state.save().unwrap();
    let exe = work.join("prog");
    let rsp = work.join("objs.rsp");
    link::response_file(&rsp, &units.iter().map(|u| u.object.clone()).collect::<Vec<_>>()).unwrap();
    let cmd = vec![
        cc.display().to_string(),
        "-fuse-ld=lld".into(),
        "-o".into(),
        exe.display().to_string(),
        format!("@{}", rsp.display()),
    ];
    let l = link::run(&cmd, &exe, &id, &|t| r.log(t)).unwrap();
    assert!(l.ok, "{}", l.said);
    let text = String::from_utf8(buf.0.lock().unwrap().clone()).unwrap();
    let events = text.lines().map(|l| serde_json::from_str(l).unwrap()).collect();
    (events, c.keys, exe)
}

fn plan_of(events: &[serde_json::Value]) -> (u64, u64) {
    let p = events.iter().find(|e| e["type"] == "compile_plan").unwrap();
    (p["changed"].as_u64().unwrap(), p["total"].as_u64().unwrap())
}

fn linked_again(events: &[serde_json::Value]) -> bool {
    !events.iter().any(|e| e["type"] == "log" && e["text"].as_str().unwrap_or("").contains("not linked again"))
}

fn run(exe: &Path) -> i32 {
    std::process::Command::new(exe).status().unwrap().code().unwrap()
}

/// A file written with a time a few seconds back: the state trusts a file's time only past the clock's racy step.
fn write_old(path: &Path, text: &str) {
    std::fs::write(path, text).unwrap();
    let past = std::time::SystemTime::now() - std::time::Duration::from_secs(10);
    std::fs::File::options().write(true).open(path).unwrap().set_modified(past).unwrap();
}

#[test]
fn an_unchanged_rebuild_compiles_nothing_and_a_change_compiles_what_it_touches() {
    let Some(cc) = clang() else { return };
    if build_compile::toolchain::which("ld.lld").is_none() {
        return;
    }
    let d = Path::new(env!("CARGO_TARGET_TMPDIR")).join("compile_link");
    let _ = std::fs::remove_dir_all(&d);
    let src = d.join("src");
    std::fs::create_dir_all(src.join("include")).unwrap();
    write_old(&src.join("include/answer.h"), "#define ANSWER 40\nint other(void);\n");
    write_old(&src.join("main.c"), "#include \"answer.h\"\nint main(void) { return ANSWER + other(); }\n");
    write_old(&src.join("other.c"), "int other(void) { return 2; }\n");
    let (work, store) = (d.join("work"), d.join("store"));

    let (ev, keys, exe) = build(&cc, &src, &work, &store);
    assert_eq!(plan_of(&ev), (2, 2), "a first build compiles both");
    assert_eq!(run(&exe), 42);

    // (the state was written just now: let the clock pass its racy step, as between two builds)
    std::thread::sleep(std::time::Duration::from_millis(2100));
    let (ev, again, _) = build(&cc, &src, &work, &store);
    assert_eq!(plan_of(&ev), (0, 2), "an unchanged rebuild compiles nothing");
    assert!(!linked_again(&ev), "and links nothing");
    assert_eq!(again, keys);

    write_old(&src.join("other.c"), "int other(void) { return 3; }\n");
    let (ev, _, exe) = build(&cc, &src, &work, &store);
    assert_eq!(plan_of(&ev), (1, 2), "one changed source compiles one");
    assert!(linked_again(&ev));
    assert_eq!(run(&exe), 43);

    write_old(&src.join("include/answer.h"), "#define ANSWER 50\nint other(void);\n");
    let (ev, _, exe) = build(&cc, &src, &work, &store);
    assert_eq!(plan_of(&ev), (1, 2), "a header compiles what includes it");
    assert_eq!(run(&exe), 53);

    write_old(&src.join("include/answer.h"), "#define ANSWER 40\nint other(void);\n");
    let (ev, _, exe) = build(&cc, &src, &work, &store);
    assert_eq!(plan_of(&ev), (0, 2), "a header put back: the object of before, from the store");
    assert_eq!(run(&exe), 43);

    // (another work folder, the same store: every object is taken)
    let (ev, _, exe) = build(&cc, &src, &d.join("work2"), &store);
    assert_eq!(plan_of(&ev), (0, 2));
    assert_eq!(run(&exe), 43);
}
