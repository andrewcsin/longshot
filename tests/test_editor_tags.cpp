// The map editor's tag file (gpu/vk/vk_editor_tags.h) in a temporary folder, with a writer of the check's own (a file beside it moved
// over, as hos_atomic_write does): create, unchanged, reload, a changed record's warning, an unreadable file left alone until the user
// says so, a failing writer, a tag whose object is gone.
#include "../gpu/vk/vk_editor_tags.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

namespace el = mkwvk::editor_logic;
namespace me = mkwvk::map_editor;
namespace fs = std::filesystem;

static int writes = 0;
static bool fail_writes = false;
static bool write_beside(const std::string& path, const std::string& text) {
    if (fail_writes) return false;
    const std::string part = path + ".new";
    {
        std::ofstream out(part, std::ios::binary);
        out << text;
    }
    std::error_code ec;
    fs::rename(part, path, ec);
    writes++;
    return !ec;
}
static std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string dir = std::string(argv[1]) + "/maps";   // (not there yet: the first save makes it)
    const std::map<std::string, std::string> record = {{"objects", "4"}, {"static", "3"}, {"hash_sum", "00000000000000aa"}};
    CHECK("names", el::safe_scene_name("KokiriForest_Child") == "KokiriForest_Child" && el::safe_scene_name("a/b c") == "a_b_c" && el::safe_scene_name("") == "scene");
    {
        el::TagFile f;
        f.open("", "S", record);
        CHECK("no folder", f.path.empty() && f.save(record, write_beside) == el::TagFile::Saved::kNoPath);
    }
    el::TagFile f;
    f.open(dir, "Scene_A", record);
    CHECK("no file yet", !f.loaded_ok && !f.parse_failed && f.note == "no file yet" && f.path == dir + "/Scene_A.json");
    me::Tag t;
    t.hash = 0xAABBCCDD00112233ull, t.actor = "Obj_Lamp", t.kind = "light", t.label = "a lamp";
    f.tags.add_or_replace(t);
    me::Tag gone;
    gone.hash = 0x42, gone.actor = "Obj_Gone", gone.kind = "note", gone.label = "its object is not in the scene any more";
    f.tags.add_or_replace(gone);
    me::Tag point;
    point.has_point = true, point.point[0] = 1.5f, point.point[1] = 2.0f, point.point[2] = -3.25f, point.kind = "note", point.label = "a point";
    f.tags.add_or_replace(point);
    CHECK("saved", f.save(record, write_beside) == el::TagFile::Saved::kSaved && fs::exists(dir + "/Scene_A.json") && writes == 1);
    const std::string first = slurp(f.path);
    CHECK("the text is the set's", first == me::write_scene(f.tags, f.edits) && f.tags.made_against == record && !fs::exists(f.path + ".new"));
    CHECK("unchanged: not written again", f.save(record, write_beside) == el::TagFile::Saved::kUnchanged && writes == 1 && slurp(f.path) == first);
    {   // reload: the same set, the same bytes when saved again
        el::TagFile g;
        g.open(dir, "Scene_A", record);
        CHECK("reloaded", g.loaded_ok && g.tags.tags.size() == 3 && g.warning.empty() && g.note == "loaded 3 tags, 0 lights, 0 overrides, 0 emissive");
        CHECK("the tag of a gone object is kept", g.tags.find(0x42) && g.tags.find(0x42)->label.find("not in the scene") != std::string::npos);
        CHECK("saved again: byte-identical, nothing written", g.save(record, write_beside) == el::TagFile::Saved::kUnchanged && slurp(g.path) == first);
        // a changed record: warned on load, and the new record written with the next change
        std::map<std::string, std::string> other = record;
        other["hash_sum"] = "00000000000000bb", other["objects"] = "5";
        el::TagFile h;
        h.open(dir, "Scene_A", other);
        CHECK("changed lists: warned", h.loaded_ok && h.warning.find("hash_sum") != std::string::npos && h.warning.find("objects 4 -> 5") != std::string::npos);
        CHECK("the warning is cleared by a save", h.save(other, write_beside) == el::TagFile::Saved::kSaved && h.warning.empty() && slurp(h.path) != first);
    }
    {   // a file that fails to parse is left as it is, told with a position, and written over only after the user's word
        const std::string bad = dir + "/Scene_B.json";
        {
            std::ofstream out(bad, std::ios::binary);
            out << "{\n  \"format\": 1,\n  \"scene\": \"Scene_B\",\n  \"tags\": [ {oops} ]\n}\n";
        }
        const std::string before = slurp(bad);
        el::TagFile b;
        b.open(dir, "Scene_B", record);
        CHECK("unreadable", b.parse_failed && !b.loaded_ok && b.note.find("line ") != std::string::npos && b.note.find("column ") != std::string::npos);
        const int w = writes;
        CHECK("not saved", b.save(record, write_beside) == el::TagFile::Saved::kBlocked && writes == w && slurp(bad) == before);
        me::Tag n;
        n.hash = 1, n.kind = "note", n.label = "new";
        b.tags.add_or_replace(n);
        CHECK("still not saved after a change", b.save(record, write_beside) == el::TagFile::Saved::kBlocked && slurp(bad) == before);
        b.overwrite_ok = true;
        CHECK("saved on the user's word", b.save(record, write_beside) == el::TagFile::Saved::kSaved && slurp(bad) != before && !b.parse_failed && !b.overwrite_ok);
        el::TagFile again;
        again.open(dir, "Scene_B", record);
        CHECK("and it reads now", again.loaded_ok && again.tags.tags.size() == 1);
    }
    {   // a file from a newer format is unreadable too, and left alone
        const std::string newer = dir + "/Scene_C.json";
        {
            std::ofstream out(newer, std::ios::binary);
            out << "{\n  \"format\": 99,\n  \"scene\": \"Scene_C\",\n  \"tags\": []\n}\n";
        }
        el::TagFile c;
        c.open(dir, "Scene_C", record);
        CHECK("a newer format is refused", c.parse_failed && c.save(record, write_beside) == el::TagFile::Saved::kBlocked);
    }
    {   // a writer that fails: told, the state as it was (the text on disk unchanged)
        el::TagFile d;
        d.open(dir, "Scene_D", record);
        me::Tag n;
        n.hash = 7, n.kind = "note", n.label = "x";
        d.tags.add_or_replace(n);
        fail_writes = true;
        CHECK("write failed", d.save(record, write_beside) == el::TagFile::Saved::kFailed && d.on_disk.empty() && !fs::exists(dir + "/Scene_D.json"));
        fail_writes = false;
        CHECK("and again", d.save(record, write_beside) == el::TagFile::Saved::kSaved && fs::exists(dir + "/Scene_D.json"));
    }
    std::puts("ok");
    return 0;
}
