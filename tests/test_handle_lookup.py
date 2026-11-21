"""A texture handle is looked up once per use.

The hit counters used to search the map on their own, then the draw searched it
again. The counters run only while RX_VK_LOG_HITS is set, with the map and with the
flat table that stands in for it (RX_VK_TEX_HIT_FLAT=1, tests/test_tex_hit_flat.py),
which is searched once too: one seek before the resolution, one put after it.
tests/test_flat_map.py runs texture_view_of with RX_VK_LOG_HITS unset and set.

python -I -B tests/test_handle_lookup.py
"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block


def main():
    source = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    start = source.index("VkImageView texture_view_of(")
    body = source[start:source.index("struct BankCache", start)]
    finds = body.count("handle_hits().find")
    if finds != 1:
        raise SystemExit(f"texture_view_of searches the handle map {finds} times")
    if "static const bool log_hits = log_hits_on();" not in body or 'env_on("RX_VK_LOG_HITS")' not in block(source, "bool log_hits_on() {"):
        raise SystemExit("the hit counters are gone")
    # (every count behind the switch: in an "if (log_hits) {" block, or on a line that tests it)
    rest = body
    while "if (log_hits) {" in rest:
        rest = rest.replace(block(rest, "if (log_hits) {", unique=False), "", 1)
    for line in rest.splitlines():
        if "st_bump(" in line and "log_hits" not in line:
            raise SystemExit("a hit counter runs on every lookup: " + line.strip())
    flat = block(body, "if (flat) {", unique=False)
    mapped = block(body[body.index(flat) + len(flat):], "else {", unique=False)
    for counter in ("st_hit_kept", "st_hit_new", "st_hit_ver", "st_hit_gen"):
        if counter not in flat or counter not in mapped:
            raise SystemExit("the lookups are not counted the same with the map and the table: " + counter)
    # (the flat table: one search, one put after a miss, from the place the search gave)
    if body.count("hits.seek(") != 1 or body.count("flat_hits().put(key, place, seen)") != 1:
        raise SystemExit("texture_view_of searches the flat table more than once")
    print("PASS: one handle lookup, and the counters stay behind RX_VK_LOG_HITS")


if __name__ == "__main__":
    main()
