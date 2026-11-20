"""A start walks the pipeline notes (longshot_pipelines.bin) once for their references.

notes_lost_by_driver, precompile_warm and precompile_at_create each walked the whole file for the notes' references
(pipe_notes_refs, gpu/vk/vk_draw.cpp): two walks on a normal start that loads at create calls, three when the driver had
lost the notes, about 0.25 s each with the file (1.0 GB, 37,474 notes on one PC) in the OS's cache. Each walk read every note
with three seeks and reads. Now the start's uses go through start_note_refs, which walks once and keeps the references
while the file's size and time stay as they were.

Cut from the source and run on files the test makes (no game data):
- pipe_notes_refs gives the same references, entry for entry, as main 0de25c3e's walk (a copy kept below, base_notes_refs),
  which every answer of start_note_refs is compared with too: whole
  notes, duplicate keys, notes whose targets or formats are refused, a tail cut inside a note's front, inside its middle and
  one byte short, a file of whole notes only, an empty file, a cut header, no file, a wrong stamp and a wrong record size;
- start_note_refs walks once over the three start shapes (a warm start; a start whose driver lost the notes, the warm pass
  between; a --prepare-shaders run), walks again for a file that grew (also with its time put back), was rewritten at the
  same size, or appeared, and after
  the last use took them;
- broken variants that must fail: the kept references used without the file's size and time compared, without its size
  (a file grown with its time put back, as on FAT or exFAT), and without its time (rewritten at the same size).
And from the source: the three uses call start_note_refs, only precompile_at_create takes, and nothing else walks.

python -I -B tests/test_note_refs_once.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

DRIVER = r'''#define _CRT_SECURE_NO_WARNINGS 1
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <vector>
#ifndef _WIN32
#define _fseeki64 fseeko
#define _ftelli64 ftello
#endif
#define VK_PRIMITIVE_TOPOLOGY_PATCH_LIST 10u
static int fails;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)

// (a note shaped as the real one: its first words, then a state of several KB with the vertex formats inside it, so that the
// front, the formats and the note's end are on different 4 KB pages)
struct NvnState {
    uint8_t before[5000];
    uint32_t vattr[16];
    uint8_t after[3000];
};
struct PipeNote {
    uint64_t key, prog, variant;
    uint32_t topo, n, samples, depth_format, has_depth;
    uint32_t color_format[8];
    NvnState s;
};
/* NOTEREF */;
static std::string dir;
std::string pipe_notes_path() { return dir + "longshot_pipelines.bin"; }
constexpr uint64_t kStamp = 0x5354414d50ull;
uint64_t program_cache_stamp() { return kStamp; }
/* TARGETS_OK */
bool formats_ok(uint32_t n, const uint32_t color[8], uint32_t has_depth, uint32_t depth) {
    for (uint32_t i = 0; i < n && i < 8; i++) if (color[i] == 0xBAD) return false;
    return !has_depth || depth != 0xBAD;
}
void note_color_types(const PipeNote& n, uint8_t types[8]) { for (int i = 0; i < 8; i++) types[i] = (uint8_t)(n.color_format[i] * 3 + 1); }

/* WALK */

// (the walk before this change, as main 0de25c3e had it: the reference every answer is compared with)
std::vector<NoteRef> base_notes_refs() {
    std::vector<NoteRef> refs;
    FILE* f = fopen(pipe_notes_path().c_str(), "rb");
    if (!f) return refs;
    uint64_t head[2] = {0, 0};
    if (fread(head, 8, 2, f) == 2 && head[0] == program_cache_stamp() && head[1] == sizeof(PipeNote)) {
        constexpr size_t kFront = offsetof(PipeNote, s);
        constexpr size_t kVattr = offsetof(PipeNote, s) + offsetof(NvnState, vattr);
        std::unordered_set<uint64_t> seen;
        uint8_t front[kFront];
        PipeNote probe{};
        for (int64_t at = 16;; at += (int64_t)sizeof(PipeNote)) {
            NoteRef r;
            if (_fseeki64(f, at, SEEK_SET) || fread(front, 1, kFront, f) != kFront) break;
            if (_fseeki64(f, at + (int64_t)kVattr, SEEK_SET) || fread(r.vattr, 4, 16, f) != 16) break;
            if (_fseeki64(f, at + (int64_t)sizeof(PipeNote) - 1, SEEK_SET) || fgetc(f) == EOF) break;
            std::memcpy((void*)&probe, front, kFront);
            if (!targets_ok(probe.n, probe.samples, probe.topo) ||
                !formats_ok(probe.n, probe.color_format, probe.has_depth, probe.depth_format))
                continue;
            r.key = probe.key, r.prog = probe.prog, r.variant = probe.variant, r.at = at;
            note_color_types(probe, r.color_types);
            if (seen.insert(r.key).second) refs.push_back(r);
        }
    }
    fclose(f);
    return refs;
}

/* START */

static bool same(const std::vector<NoteRef>& a, const std::vector<NoteRef>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i].key != b[i].key || a[i].prog != b[i].prog || a[i].variant != b[i].variant || a[i].at != b[i].at ||
            std::memcmp(a[i].vattr, b[i].vattr, sizeof a[i].vattr) || std::memcmp(a[i].color_types, b[i].color_types, 8))
            return false;
    }
    return true;
}
static PipeNote make(uint64_t key, uint32_t n = 2, uint32_t color0 = 37) {
    static PipeNote note;
    std::memset((void*)&note, 0xA5, sizeof note);   // (every byte something: a read from the wrong place shows)
    note.key = key, note.prog = key * 7 + 1, note.variant = key ^ 0x55, note.topo = 3, note.n = n, note.samples = 1;
    note.depth_format = 126, note.has_depth = (uint32_t)(key & 1);
    for (int i = 0; i < 8; i++) note.color_format[i] = i ? 0 : color0;
    for (int i = 0; i < 16; i++) note.s.vattr[i] = (uint32_t)(key * 100 + i);
    return note;
}
static void write(const std::vector<PipeNote>& notes, uint64_t stamp = kStamp, uint64_t rec = sizeof(PipeNote), long cut = 0) {
    std::string bytes;
    const uint64_t head[2] = {stamp, rec};
    bytes.append((const char*)head, sizeof head);
    for (const PipeNote& n : notes) bytes.append((const char*)&n, sizeof n);
    bytes.resize(bytes.size() - (size_t)cut);
    FILE* f = fopen(pipe_notes_path().c_str(), "wb");
    fwrite(bytes.data(), 1, bytes.size(), f);
    fclose(f);
}
static void append(const PipeNote& n) {
    FILE* f = fopen(pipe_notes_path().c_str(), "ab");
    fwrite(&n, sizeof n, 1, f);
    fclose(f);
}
static std::vector<PipeNote> some(size_t count, uint64_t first = 1) {
    std::vector<PipeNote> v;
    for (size_t i = 0; i < count; i++) v.push_back(make(first + i));
    return v;
}

int main(int argc, char** argv) {
    dir = std::string(argv[1]) + "/";
    const std::string part = argc > 2 ? argv[2] : "all";
    const long rec = (long)sizeof(PipeNote), front = (long)offsetof(PipeNote, s);
    if (part == "all" || part == "walk") {
        int cases = 0;
        const auto agree = [&](const char* what, size_t want_n) {
            const std::vector<NoteRef> now = pipe_notes_refs(), was = base_notes_refs();
            cases++;
            if (!same(now, was) || now.size() != want_n) {
                std::printf("FAIL %s: %zu references, the old walk %zu, %zu expected\n", what, now.size(), was.size(), want_n);
                fails++;
            }
        };
        // (whole notes; a duplicate key, the first kept; a note refused by its targets and one by its formats)
        std::vector<PipeNote> notes = some(6);
        notes.push_back(make(3));
        notes.push_back(make(40, 9));
        notes.push_back(make(41, 2, 0xBAD));
        notes.push_back(make(42));
        write(notes);
        agree("whole notes, a duplicate key, refused targets and formats", 7);
        // (a tail cut inside the next note's front, inside its middle, one byte short; and a whole note past a cut one: the
        // walk stops at the cut, as before)
        for (const long keep : {10L, front + 4, (long)(offsetof(PipeNote, s) + offsetof(NvnState, vattr)) + 8, rec / 2, rec - 1}) {
            std::vector<PipeNote> v = some(4);
            v.push_back(make(9));
            write(v, kStamp, sizeof(PipeNote), rec - keep);
            agree("a tail cut inside a note", 4);
        }
        write(some(5));
        agree("whole notes only, the last ending at the file's end", 5);
        write({});
        agree("the head alone", 0);
        write({}, kStamp, sizeof(PipeNote), 16);
        agree("an empty file", 0);
        write({}, kStamp, sizeof(PipeNote), 5);
        agree("a cut head", 0);
        write(some(3), kStamp + 1);
        agree("a wrong stamp", 0);
        write(some(3), kStamp, sizeof(PipeNote) + 8);
        agree("a wrong record size", 0);
        std::filesystem::remove(pipe_notes_path());
        agree("no file", 0);
        CHECK(cases == 13);
    }
    if (part == "all" || part == "once") {
        StartNoteRefs& k = start_note_refs_kept;
        // (a warm start: the driver's check, then the load at create, which takes them)
        k = StartNoteRefs{};
        write(some(5));
        const std::vector<NoteRef> check = start_note_refs(false);
        const std::vector<NoteRef> create = start_note_refs(true);
        CHECK(k.walks == 1);
        CHECK(same(check, base_notes_refs()) && same(create, check));
        // (the driver lost the notes: the check, the warm pass, then the load at create)
        k = StartNoteRefs{};
        const std::vector<NoteRef> a = start_note_refs(false), b = start_note_refs(false), c = start_note_refs(true);
        CHECK(k.walks == 1);
        CHECK(same(a, b) && same(b, c) && c.size() == 5);
        // (a --prepare-shaders run: the warm pass alone, or the load at create alone)
        k = StartNoteRefs{};
        CHECK(start_note_refs(false).size() == 5 && k.walks == 1);
        k = StartNoteRefs{};
        CHECK(start_note_refs(true).size() == 5 && k.walks == 1);
        // (a file that grew between two uses: walked again, the new note in it)
        k = StartNoteRefs{};
        CHECK(start_note_refs(false).size() == 5);
        append(make(77));
        const std::vector<NoteRef> grown = start_note_refs(false);
        CHECK(k.walks == 2);
        CHECK(grown.size() == 6 && same(grown, base_notes_refs()));
        // (rewritten at the same size, its time moved on: walked again)
        std::vector<PipeNote> v = some(6);
        v[2].key = 1000;
        write(v);
        std::filesystem::last_write_time(pipe_notes_path(), std::filesystem::last_write_time(pipe_notes_path()) +
                                                            std::chrono::seconds(5));
        const std::vector<NoteRef> rewritten = start_note_refs(false);
        CHECK(k.walks == 3);
        CHECK(same(rewritten, base_notes_refs()) && rewritten[2].key == 1000);
        // (taken by the last use: the next use walks again)
        CHECK(same(start_note_refs(true), rewritten) && k.walks == 3);
        CHECK(same(start_note_refs(false), rewritten) && k.walks == 4);
        // (grown with its time put back, as a file system whose times are coarse (FAT 2 s, exFAT 10 ms) can show an append:
        // walked again by its size alone)
        k = StartNoteRefs{};
        write(some(3));
        const auto when = std::filesystem::last_write_time(pipe_notes_path());
        CHECK(start_note_refs(false).size() == 3 && k.walks == 1);
        append(make(88));
        std::filesystem::last_write_time(pipe_notes_path(), when);
        const std::vector<NoteRef> coarse = start_note_refs(false);
        CHECK(k.walks == 2 && coarse.size() == 4 && same(coarse, base_notes_refs()));
        // (no file, then one: walked again)
        k = StartNoteRefs{};
        std::filesystem::remove(pipe_notes_path());
        CHECK(start_note_refs(false).empty() && start_note_refs(false).empty() && k.walks == 1);
        write(some(2));
        CHECK(start_note_refs(false).size() == 2 && k.walks == 2);
    }
    if (fails) return 1;
    std::printf("ok\n");
    return 0;
}
'''

KEPT_TEST = "if (!k.kept || k.size != size || k.time != time) {"


def fixture(draw, pipelines):
    walk = block(draw, "std::vector<NoteRef> pipe_notes_refs() {", where="gpu/vk/vk_draw.cpp")
    start = between(draw, "struct StartNoteRefs {", "/// (longshot, RX_VK_LOAD=create) The first start after a preparation",
                    where="gpu/vk/vk_draw.cpp")
    for anchor, text in ((KEPT_TEST, start),):
        if anchor not in text:
            raise SystemExit("FAIL: gpu/vk/vk_draw.cpp no longer has %r (the check and its broken variants cut it)" % anchor)
    return (DRIVER.replace("/* NOTEREF */", block(pipelines, "struct NoteRef {", where="gpu/vk/vk_pipelines.h"))
            .replace("/* TARGETS_OK */", block(draw, "bool targets_ok(uint32_t n, uint32_t samples, uint32_t topo) {",
                                               where="gpu/vk/vk_draw.cpp"))
            .replace("/* WALK */", walk).replace("/* START */", start))


def run(cxx, code, tmp, name, part="all"):
    """0: built and passed; 1: built and failed; the build's own failure stops the check"""
    cpp, exe = Path(tmp) / (name + ".cpp"), Path(tmp) / (name + ".exe")
    cpp.write_text(code, encoding="utf-8")
    r = subprocess.run([cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
                        str(cpp), "-o", str(exe)], capture_output=True, text=True)
    if r.returncode:
        raise SystemExit("FAIL: the %s fixture does not build:\n%s%s" % (name, r.stdout, r.stderr))
    files = Path(tmp) / name
    files.mkdir()
    r = subprocess.run([str(exe), str(files), part], capture_output=True, text=True, timeout=120)
    return r.returncode, r.stdout + r.stderr


def source_checks(draw):
    """The three uses of a start take the references from start_note_refs, only the last takes them, and nothing else walks"""
    uses = {"bool notes_lost_by_driver() {": "start_note_refs(false)",
            "void precompile_warm(void (*progress)(size_t done, size_t total)) {": "start_note_refs(false)",
            "void precompile_at_create(void (*progress)(size_t done, size_t total)) {": "start_note_refs(true)"}
    for marker, call in uses.items():
        body = block(draw, marker, where="gpu/vk/vk_draw.cpp")
        if body.count("start_note_refs(") != 1 or call not in body or "pipe_notes_refs(" in body:
            raise SystemExit("FAIL: %s does not take the notes' references once through %s" % (marker.split("(")[0], call))
    if draw.count("pipe_notes_refs()") != 2:   # (start_note_refs' walk and the definition)
        raise SystemExit("FAIL: pipe_notes_refs() is called somewhere other than start_note_refs: a second walk a start")


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    pipelines = (ROOT / "gpu/vk/vk_pipelines.h").read_text(encoding="utf-8")
    source_checks(draw)
    code = fixture(draw, pipelines)
    with tempfile.TemporaryDirectory(prefix="note-refs-once-") as tmp:
        rc, out = run(a.cxx, code, tmp, "refs")
        if rc:
            raise SystemExit("FAIL: the notes' references:\n" + out)
        # (broken variants: each must fail)
        broken = (("kept-unchecked", code.replace(KEPT_TEST, "if (!k.kept) {"), "once"),
                  ("size-unchecked", code.replace(KEPT_TEST, "if (!k.kept || k.time != time) {"), "once"),
                  ("time-unchecked", code.replace(KEPT_TEST, "if (!k.kept || k.size != size) {"), "once"))
        for name, variant, part in broken:
            if variant == code:
                raise SystemExit("FAIL: the broken variant %s changed nothing" % name)
            rc, out = run(a.cxx, variant, tmp, name, part)
            if rc == 0:
                raise SystemExit("FAIL: the broken variant %s passed: the check does not see it\n%s" % (name, out))
    print("PASS: one walk of the notes a start, a changed file walked again")


if __name__ == "__main__":
    main()
