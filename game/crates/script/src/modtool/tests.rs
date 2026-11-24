//! The mod tool run on small made-up SDKs: a `lib/game-cli.js` whose `main` checks what the tool gives it and answers
//! with its exit code (0: every check held; otherwise it prints what failed).

use std::path::{Path, PathBuf};
use std::sync::Arc;

use super::{ManifestRefusal, ManifestSummary, ToolHost, run_on_thread};

/// A game with no game: its parts say what they were asked.
struct FakeHost;

impl ToolHost for FakeHost {
    fn version(&self) -> String {
        "0.0.0-test (source test)".into()
    }
    fn format(&self, _dir: &Path, check: bool) -> i32 {
        i32::from(check)
    }
    fn manifest(&self, text: &[u8]) -> Result<ManifestSummary, ManifestRefusal> {
        if text.starts_with(b"{") {
            Ok(ManifestSummary { id: "me/test".into(), permissions: 2 })
        } else {
            Err(ManifestRefusal { field: String::new(), why: "not JSON".into() })
        }
    }
    fn byml(&self, _: &[u8]) -> Result<String, String> {
        Ok("{\"a\":1}".into())
    }
    fn sarc(&self, _: &[u8]) -> Result<Vec<(String, Vec<u8>)>, String> {
        Ok(vec![("x.bin".into(), vec![1, 2, 3])])
    }
    fn msbt(&self, _: &[u8]) -> Result<Vec<(String, String)>, String> {
        Err("not a message file (MsgStdBn)".into())
    }
    fn bars(&self, _: &[u8]) -> Result<Vec<String>, String> {
        Ok(vec!["SE_Test".into()])
    }
    fn archive_code(&self, language: &str) -> Option<String> {
        (language == "en").then(|| "USen".into())
    }
    fn zstd(&self, _: &[u8], _: Option<&[u8]>) -> Result<Vec<u8>, String> {
        Err("zstd: not in this build".into())
    }
}

/// A folder of its own for one test, with `lib/game-cli.js` holding `cli` and the other files given.
fn sdk(test: &str, cli: &str, files: &[(&str, &str)]) -> PathBuf {
    let dir = std::env::temp_dir().join(format!("longshot-modtool-{test}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(dir.join("lib")).unwrap();
    std::fs::write(dir.join("lib").join("game-cli.js"), cli).unwrap();
    for (name, text) in files {
        let p = dir.join(name);
        std::fs::create_dir_all(p.parent().unwrap()).unwrap();
        std::fs::write(p, text).unwrap();
    }
    dir
}

fn run(dir: &Path, args: &[&str]) -> i32 {
    let mut argv = vec!["longshot".to_string(), "mod".to_string()];
    argv.extend(args.iter().map(ToString::to_string));
    run_on_thread(Arc::new(FakeHost), dir.join("lib").join("game-cli.js"), argv, 2).expect("the tool ran")
}

/// A `main` that runs `body` (statements that may `check(cond, what)`), 0 when every check held.
fn checks(body: &str) -> String {
    format!(
        "import fs from \"node:fs\";\nimport path from \"node:path\";\n\
         const H = globalThis.__longshotNatives.host;\n\
         let failed = 0;\n\
         const check = (ok, what) => {{ if (!ok) {{ failed++; console.error(`failed: ${{what}}`); }} }};\n\
         export async function main(argv) {{\n{body}\nreturn failed ? 1 : 0;\n}}\n"
    )
}

#[test]
fn main_gives_the_exit_code_and_its_arguments() {
    let dir =
        sdk("exit", "export async function main(argv) { return argv.join(',') === 'where,--json' ? 3 : 9; }", &[]);
    assert_eq!(run(&dir, &["where", "--json"]), 3);
}

#[test]
fn process_exit_and_a_throw_end_the_command() {
    let dir = sdk("process-exit", "export function main() { process.exit(5); return 0; }", &[]);
    assert_eq!(run(&dir, &[]), 5);
    let dir = sdk("throw", "export function main() { throw new Error('boom'); }", &[]);
    assert_eq!(run(&dir, &[]), 1);
    let dir = sdk("never", "export function main() { return new Promise(() => {}); }", &[]);
    assert_eq!(run(&dir, &[]), 1);
}

#[test]
fn files_paths_and_buffers_are_nodes() {
    let body = r#"
      const here = path.dirname(new URL(import.meta.url).pathname);
      const f = path.join(here, "out", "a.txt");
      fs.mkdirSync(path.dirname(f), { recursive: true });
      fs.writeFileSync(f, "héllo");
      check(fs.readFileSync(f, "utf8") === "héllo", "read back");
      check(fs.statSync(f).size === 6, "size");
      check(fs.readdirSync(path.dirname(f)).join() === "a.txt", "readdir");
      try { fs.readFileSync(path.join(here, "none")); check(false, "no throw"); }
      catch (e) { check(e.code === "ENOENT", `ENOENT, not ${e.code}`); }
      fs.rmSync(path.dirname(f), { recursive: true });
      check(!fs.existsSync(f), "removed");
      check(Buffer.from("aGk=", "base64").toString() === "hi", "base64");
      const zlib = (await import("node:zlib")).default;
      check(zlib.inflateRawSync(zlib.deflateRawSync(Buffer.from("x".repeat(100)))).toString() === "x".repeat(100), "deflate");
      const crypto = (await import("node:crypto")).default;
      check(crypto.createHash("sha256").update("abc").digest("hex").startsWith("ba7816bf"), "sha256");
      check(structuredClone({ a: [1, new Map([[1, 2]])] }).a[1].get(1) === 2, "structuredClone");
      check(new URL("../b?x#y", "http://h/a/c/d").href === "http://h/a/b?x#y", "URL");
    "#;
    let dir = sdk("files", &checks(body), &[]);
    assert_eq!(run(&dir, &[]), 0);
}

#[test]
fn typescript_and_json_load_as_the_tools_modules() {
    let body = r#"
      const { twice } = await import("./uses.ts");
      check(twice(4) === 8, "a TypeScript module, compiled, whose ./util.js is util.ts");
      const data = (await import("./data.json", { with: { type: "json" } })).default;
      check(data.n === 3, "JSON");
    "#;
    let dir = sdk(
        "typescript",
        &checks(body),
        &[
            ("lib/util.ts", "export const twice = (n: number): number => n * 2;\n"),
            ("lib/uses.ts", "export { twice } from \"./util.js\";\n"),
            ("lib/data.json", "{\"n\": 3}"),
        ],
    );
    assert_eq!(run(&dir, &[]), 0);
}

#[test]
fn the_hosts_parts_answer() {
    let body = r#"
      check(H.version().startsWith("0.0.0-test"), "version");
      const r = H.transform("const n: number = 1; export default n;", "a.ts");
      check(r.code.includes("const n = 1") && typeof r.map === "string", "transform");
      try { H.transform("let = ;", "b.ts"); check(false, "no SyntaxError"); }
      catch (e) { check(e instanceof SyntaxError && e.message.includes("b.ts"), `SyntaxError: ${e}`); }
      check(H.manifest("{}").id === "me/test" && !H.manifest("x").ok, "manifest");
      check(H.helper("@oxc-project/runtime/helpers/usingCtx") !== null && H.helper("x") === null, "helper");
      check(H.format("/nowhere", true) === 1, "format");
      check(H.archiveCode("en") === "USen" && H.archiveCode("xx") === null, "archiveCode");
      check(H.sarc(new Uint8Array(4))[0][0] === "x.bin", "sarc");
      try { H.msbt(new Uint8Array(4)); check(false, "msbt"); }
      catch (e) { check(e.message === "a message file: not a message file (MsgStdBn)", e.message); }
    "#;
    let dir = sdk("host", &checks(body), &[]);
    assert_eq!(run(&dir, &[]), 0);
}

#[test]
fn a_realm_runs_scripts_and_links_modules() {
    let body = r#"
      const [id, global] = H.realmNew("a mod");
      check(H.realmRun(id, "typeof process", "t.js") === "undefined", "a realm has none of the tools' globals");
      check(global.Object !== Object, "its own intrinsics");
      check(H.realmRun(id, "globalThis.x = 2; x * 3", "t.js") === 6, "completion value");
      const api = H.realmSynthetic(id, { log: (s) => logged.push(s), default: { v: 1 } }, "longshot:longshot/log");
      const logged = [];
      const dep = H.realmModule(id, "export const k = 40;", "file:///m/dep.js");
      const entry = H.realmModule(id, "import { log } from 'longshot/log'; import { k } from './dep.js';\n"
        + "log('loaded'); export const answer = k + 2; await 0; log('after');", "file:///m/main.js");
      const asked = [];
      H.realmLink(entry, (specifier, from) => {
        asked.push(`${specifier} from ${from}`);
        return specifier === "longshot/log" ? api : dep;
      });
      check(asked.join("|") === "longshot/log from file:///m/main.js|./dep.js from file:///m/main.js", asked.join("|"));
      const p = H.realmEvaluate(entry);
      check(logged.join() === "loaded", "ran to its await");
      await p;
      check(logged.join() === "loaded,after", "finished");
      check(H.realmNamespace(entry).answer === 42, "namespace");
      // (a missing export: thrown at evaluation, as QuickJS links then)
      const [id2] = H.realmNew("another");
      const bad = H.realmModule(id2, "import { nope } from './dep.js';", "file:///m/bad.js");
      const dep2 = H.realmModule(id2, "export const k = 1;", "file:///m/dep.js");
      H.realmLink(bad, () => dep2);
      try { H.realmEvaluate(bad); check(false, "no link error"); }
      catch (e) { check(/nope/.test(String(e)), `link error: ${e}`); }
      // (a time limit)
      try { H.realmRun(id, "for (;;) {}", "loop.js", 50); check(false, "no timeout"); }
      catch (e) { check(e.code === "ERR_SCRIPT_EXECUTION_TIMEOUT", `timeout: ${e}`); }
      check(H.realmRun(id, "1 + 1", "after.js") === 2, "the realm runs after a timeout");
      H.realmDispose(id);
      check(H.evalHere("typeof process", "here.js") === "object", "evalHere is the tools' context");
    "#;
    let dir = sdk("realm", &checks(body), &[]);
    assert_eq!(run(&dir, &[]), 0);
}

#[test]
fn a_source_map_finds_its_entries() {
    let body = r#"
      const { SourceMap } = await import("node:module");
      // (one line: column 0 maps to a.ts 0:0, column 4 to a.ts 1:2)
      const m = new SourceMap({ version: 3, sources: ["a.ts"], names: [], mappings: "AAAA,IACE" });
      const e = m.findEntry(0, 6);
      check(e.originalSource === "a.ts" && e.originalLine === 1 && e.originalColumn === 2, JSON.stringify(e));
      check(Object.keys(m.findEntry(-1, 0)).length === 0, "none before the first");
    "#;
    let dir = sdk("sourcemap", &checks(body), &[]);
    assert_eq!(run(&dir, &[]), 0);
}

#[test]
fn a_missing_node_module_is_said() {
    let cli = "export async function main() { try { await import('node:net'); return 9; } \
               catch (e) { return /no such module/.test(e.message) ? 0 : 8; } }";
    let dir = sdk("missing", cli, &[]);
    assert_eq!(run(&dir, &[]), 0);
}

/// A folder of its own for one test outside its SDK: `mod/` and `outside/` (with a `secret` file) in it.
fn places(test: &str) -> PathBuf {
    let base = std::env::temp_dir().join(format!("longshot-modtool-places-{test}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&base);
    std::fs::create_dir_all(base.join("mod")).unwrap();
    std::fs::create_dir_all(base.join("outside")).unwrap();
    std::fs::write(base.join("outside").join("secret"), b"x").unwrap();
    base
}

#[test]
fn a_confined_command_touches_its_own_folders_alone() {
    let body = r#"
      const os = (await import("node:os")).default;
      const N = globalThis.__longshotNatives.native;
      const [base] = argv;
      const mod = path.join(base, "mod"), out = path.join(base, "outside");
      const refused = (f, reason) => {
        try { f(); check(false, `not refused (${reason})`); }
        catch (e) {
          check(e.code === "ERR_ACCESS_DENIED" && e.reason === reason, `${reason}: ${e.code} ${e.reason} ${e.message}`);
        }
      };
      check(N.confined() === null, "open until it confines itself");
      check(fs.readFileSync(path.join(out, "secret"), "utf8") === "x", "open: anything");
      N.confine([mod], []);
      check(N.confined().some(([p, w]) => p.endsWith("mod") && w), "the mod's folder, written");
      fs.writeFileSync(path.join(mod, "a.txt"), "hi");
      check(fs.readFileSync(path.join(mod, "a.txt"), "utf8") === "hi", "the mod's folder read back");
      fs.mkdirSync(path.join(mod, "deep", "er"), { recursive: true });
      check(fs.statSync(path.join(mod, "deep", "er")).isDirectory(), "mkdir -p in it");
      refused(() => fs.readFileSync(path.join(out, "secret")), "modtool.fence.outside");
      // (written with its "..": path.join would take it out, as Node's does)
      const up = [mod, "..", "outside", "x"].join(path.sep);
      refused(() => fs.writeFileSync(up, "x"), "modtool.fence.dotdot");
      refused(() => fs.readdirSync(out), "modtool.fence.outside");
      check(!fs.existsSync(path.join(out, "secret")), "existsSync: false for what it may not see");
      if (fs.lstatSync(path.join(mod, "link"), { throwIfNoEntry: false }))
        refused(() => fs.readFileSync(path.join(mod, "link", "secret")), "modtool.fence.link");
      const tmp = os.tmpdir();
      fs.writeFileSync(path.join(tmp, "scratch.txt"), "t");
      check(fs.readFileSync(path.join(tmp, "scratch.txt"), "utf8") === "t", "the run's scratch folder");
      try { N.confine([out], []); check(false, "confined twice"); }
      catch (e) { check(e.code === "modtool.fence.sealed", `a second confine: ${e.code}`); }
      refused(() => fs.readFileSync(path.join(out, "secret")), "modtool.fence.outside");
    "#;
    let base = places("confined");
    #[cfg(unix)]
    std::os::unix::fs::symlink(base.join("outside"), base.join("mod").join("link")).unwrap();
    let dir = sdk("confined", &checks(body), &[]);
    let at = base.to_string_lossy().into_owned();
    assert_eq!(run(&dir, &[at.as_str()]), 0);
    let _ = std::fs::remove_dir_all(&base);
}

#[test]
fn a_realm_confines_a_command_that_did_not_and_a_disposed_one_imports_nothing() {
    let body = r#"
      const N = globalThis.__longshotNatives.native;
      check(N.confined() === null, "open");
      const [id] = H.realmNew("a mod");
      check(N.confined() !== null, "the mod's code may run: confined to the default");
      const later = H.realmRun(id, "() => import('longshot:native')", "t.js");
      H.realmDispose(id);
      let got = null;
      try { got = await later(); } catch { /* (refused) */ }
      check(got === null, "a disposed realm's import() gets nothing (never the tools' natives)");
      try { H.realmRun(id, "1", "t.js"); check(false, "a disposed realm ran"); }
      catch (e) { check(e instanceof TypeError, `a disposed realm: ${e}`); }
    "#;
    let dir = sdk("realm-confined", &checks(body), &[]);
    assert_eq!(run(&dir, &[]), 0);
}
