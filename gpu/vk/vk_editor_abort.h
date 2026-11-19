// (longshot) The map editor's net under an abort: a failed assertion or an uncaught exception ends the game with no word (exit code 0xC0000409, no dialog,
// nothing in the log). install() once, from the editor's first frame, makes SIGABRT and std::terminate write the thread's stack as module + offset lines
// to longshot_editor_abort.txt (the game's folder) and to stderr, before the game ends (nothing allocated, no lock). The offsets are looked up in the build's .map files.
#pragma once

namespace editor_abort {
void install();
}
