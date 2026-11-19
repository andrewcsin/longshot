// The map editor's command file for a check (vk_editor.cpp; docs/development.md): RX_VK_EDITOR_COMMANDS=<file>. While the editor mode is on,
// each present looks for that file; when it is there its content is run as script actions (RX_VK_EDITOR_SCRIPT's verbs, "verb arguments"
// separated by ';' or by new lines, with no times: they run at once) and the file is removed. A driver of a headless run writes it
// beside the file's name and moves it into place, and waits for the log's "vk: map editor: script: ..." lines. Nothing is read or
// polled with the variable unset. Pure but for the file; no Vulkan, no ImGui.
#pragma once

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

namespace mkwvk::editor_logic {

/// The file's name: RX_VK_EDITOR_COMMANDS, read once; empty when unset
inline const std::string& commands_path() {
    static const std::string path = [] {
        const char* e = std::getenv("RX_VK_EDITOR_COMMANDS");
        return std::string(e ? e : "");
    }();
    return path;
}

/// "verb args; verb args" (or one to a line) as the script's "<now>:verb args;<now>:verb args". An empty item is skipped
inline std::string commands_to_script(std::string_view text, uint32_t now) {
    std::string out;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t end = text.find_first_of(";\n", pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view item = text.substr(pos, end - pos);
        pos = end + 1;
        while (!item.empty() && std::isspace((unsigned char)item.front())) item.remove_prefix(1);
        while (!item.empty() && std::isspace((unsigned char)item.back())) item.remove_suffix(1);
        if (item.empty()) continue;
        out += (out.empty() ? "" : ";") + std::to_string(now) + ":" + std::string(item);
    }
    return out;
}

/// Reads the whole file and removes it. false: there is none (or it could not be read)
inline bool take_commands(const std::string& path, std::string* text) {
    if (path.empty()) return false;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    text->clear();
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text->append(buf, n);
    std::fclose(f);
    std::remove(path.c_str());
    return true;
}

}  // namespace mkwvk::editor_logic
