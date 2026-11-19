// (longshot) The map editor's file of one scene (vk_editor.cpp): `<scene>.json` in the maps folder (format 2: the tags and, with them,
// the lights, overrides, emissive materials and ambient of map_editor_file.h; a format 1 file is read as one with none), read when the scene's data
// is loaded and written whole or not at all (the writer is the caller's: hos_atomic_write; tests/test_editor_tags.cpp gives its own).
// No Vulkan, no ImGui. A file that does not parse is left untouched on disk, told with the reader's position, and written over only
// after the user said so (overwrite_ok).
#pragma once

#include <cctype>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>

#include "map_editor.h"
#include "map_editor_file.h"
#include "vk_editor_logic.h"

namespace mkwvk::editor_logic {

/// The file name for a scene: the characters a file name takes, anything else an underscore
inline std::string safe_scene_name(const std::string& scene) {
    std::string out;
    for (char c : scene) out += (std::isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.') ? c : '_';
    return out.empty() ? "scene" : out;
}

struct TagFile {
    map_editor::TagSet tags;
    map_editor::SceneEdits edits;       // the lights, overrides, emissive entries and ambient
    std::string scene, path, on_disk;   // on_disk: the text last read or written
    std::string note;                   // what became of the last read or write, for the panel
    std::string warning;                // the loaded file's record against the scene's now, when they differ
    bool parse_failed = false;          // the file is there and could not be read or parsed: not written over
    bool overwrite_ok = false;          // the user said it may be
    bool loaded_ok = false;             // the file was read and parsed

    enum class Saved { kSaved, kUnchanged, kBlocked, kFailed, kNoPath };
    using Writer = bool (*)(const std::string& path, const std::string& text);

    void reset() { *this = TagFile{}; }

    /// Reads dir/<scene>.json (dir empty: no folder to use). The file's record is compared with `record`
    void open(const std::string& dir, const std::string& scene_name, const std::map<std::string, std::string>& record) {
        reset();
        scene = scene_name;
        if (dir.empty()) return void(note = "no folder for the maps");
        path = dir + "/" + safe_scene_name(scene) + ".json";
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return void(note = "no file yet");
        std::string text;
        char buf[8192];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        const bool bad = std::ferror(f) != 0;
        std::fclose(f);
        if (bad) return parse_failed = true, void(note = "the file could not be read: " + path);
        map_editor::TagSet set;
        map_editor::SceneEdits loaded;
        map_editor::LoadError err;
        if (!map_editor::read_scene(text, &set, &loaded, &err))
            return parse_failed = true, void(note = "the file does not parse (" + err.text() + "): left as it is on disk");
        tags = set, edits = std::move(loaded), on_disk = text, loaded_ok = true;
        warning = record_warning(set.made_against, record);
        note = "loaded " + std::to_string(set.tags.size()) + " tags, " + std::to_string(edits.lights.size()) + " lights, " +
               std::to_string(edits.overrides.size()) + " overrides, " + std::to_string(edits.emissive.size()) + " emissive";
    }

    /// Writes the tags with the scene's record: not when the file on disk could not be read (unless allowed), not when the text is what
    /// is on disk already
    Saved save(const std::map<std::string, std::string>& record, Writer write) {
        if (scene.empty() || path.empty()) return Saved::kNoPath;
        if (parse_failed && !overwrite_ok) return note = "not saved: the file on disk could not be read, and is left as it is", Saved::kBlocked;
        tags.scene = scene;
        tags.made_against = record;
        const std::string text = map_editor::write_scene(tags, edits);
        if (text == on_disk && !parse_failed) return note = "unchanged: the file is as it was", Saved::kUnchanged;
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
        if (!write(path, text)) return note = "the file could not be written", Saved::kFailed;
        on_disk = text, parse_failed = false, overwrite_ok = false, warning.clear();
        note = "saved (" + std::to_string(tags.tags.size()) + " tags, " + std::to_string(edits.lights.size()) + " lights)";
        return Saved::kSaved;
    }
};

}  // namespace mkwvk::editor_logic
