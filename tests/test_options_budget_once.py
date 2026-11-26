"""Each key save() writes itself (gpu/vk/vk_menu.cpp) is one it owns, or the file's old line of it is kept too and, read
last, wins at the next start (memory_budget did).

Since the game owns the file (#2434 d) save() hands each line it makes to the game (game_options_load), which sets the
key's line in place: of a key with two lines, the last, the one read at the next start (longshot-game options_store.rs
OptionsDoc::set; its test a_change_to_a_key_of_two_lines_is_the_one_read_at_the_next_start).

python -I -B tests/test_options_budget_once.py
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
owned = set(re.findall(r'key == "([a-z_]+)"', re.search(r"bool mine = ([^;]+);", menu).group(1)))
owned |= set(re.findall(r'mine \|= key == "([a-z_]+)";', menu))   # (the keys added a line each after it: gpu_device_id, #736)
# (save() makes its lines into a string, appendf, for the file or for the game)
written = set(re.findall(r'(?:fprintf\(f|appendf\(o), "([a-z_]+)=', menu))
missing = sorted(written - owned)
print(f"FAIL: save() writes {missing} but keeps the file's old lines of them too" if missing else f"ok: {sorted(written)}")
store = (ROOT / "game/crates/longshot-game/src/options_store.rs").read_text(encoding="utf-8")
setter = store[store.index("    pub fn set(&mut self, key: &str, text: &str) {"):]
setter = setter[:setter.index("\n    }\n")]
if "self.lines.iter_mut().rev()" not in setter:
    print("FAIL: the game's OptionsDoc::set changes a key's first line, and its last, read at the next start, wins")
    sys.exit(1)
sys.exit(1 if missing or "memory_budget" not in written else 0)
