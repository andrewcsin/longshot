"""A texture handle is looked up once per use.

The hit counters used to search the map on their own, then the draw searched it
again. The counters run only while RX_VK_LOG_HITS is set. The flat table that
stands in for the map (RX_VK_TEX_HIT_FLAT, tests/test_tex_hit_flat.py) is searched
once too, and its counters, for the frame log, are counts of that one search.

python -I -B tests/test_handle_lookup.py
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    source = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    start = source.index("VkImageView texture_view_of(")
    body = source[start:source.index("struct BankCache", start)]
    finds = body.count("handle_hits().find")
    if finds != 1:
        raise SystemExit(f"texture_view_of searches the handle map {finds} times")
    if "RX_VK_LOG_HITS" not in body:
        raise SystemExit("the hit counters are gone")
    stat = body.index("st_new++")
    guard = body.rfind("if (log_hits)", 0, stat)
    if guard < 0:
        raise SystemExit("the hit counters run on every lookup")
    # (the flat table: one search, one put after a miss, and counters that search nothing)
    if body.count("hits.find(") != 1 or body.count("flat_hits().put(") != 1:
        raise SystemExit("texture_view_of searches the flat table more than once")
    for counter in ("st_bump(st_flat_hits);", "st_bump(st_flat_new);", "st_bump(st_flat_ver);", "st_bump(st_flat_gen);"):
        if body.count(counter) != 1:
            raise SystemExit("the flat table's counters are not one count a lookup: " + counter)
    print("PASS: one handle lookup, and the counters stay behind RX_VK_LOG_HITS")


if __name__ == "__main__":
    main()
