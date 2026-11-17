// (longshot) The Debug tools' Progress editor: what the editor and the menu's page say to each other (progress_editor.h makes
// the rows, progress_page.h and vk_menu.cpp show them). Plain types and one interface, no Vulkan and no game data: the tests
// of both sides include this file alone.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "progress_api.h"   // (MkwVkFlag, MkwVkProgressOp: the host's calls, API version 34)

namespace mkwvk::progress {

/// What the editor reads and changes the game through: the host's calls in the menu (vk_menu.cpp), a fake in the tests
struct FlagIO {
    virtual ~FlagIO() = default;
    /// The live value of each of n flags (MKWVK_FLAG_NONE: the game has no such value); false: no save is loaded
    virtual bool read(const MkwVkFlag* flags, int n, int32_t* values) = 0;
    /// Queue changes for the game's next updates; a ticket above 0, or 0 when refused
    virtual int apply(const MkwVkProgressOp* ops, int n) = 0;
    /// 0 waiting, 1 all applied, 2 stopped, -1 no such ticket
    virtual int state(int ticket) = 0;
};

/// What Enter does on a row: opens its list, flips it, does it; Left and Right change an Adjust row
enum class RowKind : uint8_t { Folder, Toggle, Adjust, Action };

/// One line of a list
struct Row {
    std::string name;     ///< "Kokiri Forest", "Chest 2"
    std::string value;    ///< "3 of 6", "Had", "Missing", "5 hearts"
    std::string detail;   ///< dim text under the name: what it holds, where it is
    RowKind kind = RowKind::Folder;
    int have = 0, of = 0;       ///< a Folder's totals (of 0: none to show)
    bool can_set_all = false;   ///< a category: Set all and Clear all apply to the list it opens
    bool on = false;            ///< a Toggle: had
    bool enabled = true;        ///< greyed when false (help() says why)
};

/// A list by the rows chosen to reach it from the top: {} the top list, {2} the list the third row opens, {2, 0} ...
using Path = std::vector<int>;

enum class Edit : uint8_t { Toggle, SetAll, ClearAll, More, Less, Do };
enum class State : uint8_t { Idle, Reading, Ready, Failed };

struct Result {
    bool ok = false;
    std::string message;   ///< shown to the player (what was refused, or what was done)
};

/// The editor as the page sees it (progress_editor.h's Editor is one; the page's tests have a fake)
struct Source {
    virtual ~Source() = default;
    virtual State state() const = 0;
    virtual std::string status() const = 0;   ///< what is being done, why it failed, or the catalogue's numbers
    virtual bool refresh(const Path& shown) = 0;   ///< read the flags of the list shown; true when a row changed
    virtual std::vector<Row> rows(const Path& at, std::string* title) = 0;
    virtual std::string help(const Path& at, int row) = 0;
    virtual Result edit(const Path& at, int row, Edit what) = 0;
    virtual bool busy() = 0;   ///< a batch still being applied
};

}   // namespace mkwvk::progress
