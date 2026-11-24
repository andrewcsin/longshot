"""The verified two-link rewrite used by the true title skip.

This builds small synthetic AIB graphs in the layout read by oot_title_graph.c.  No
game data is copied into the test.  It proves that the stock route changes only its
wait and result targets, can be restored exactly, and refuses ambiguous shapes.

    python -I -B tests/test_title_skip_graph.py [--cc gcc]
"""
import argparse
import os
import struct
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
GAME = ROOT / "game"

CLS, SEQ, PAR, RESULT, SELECTOR = 0, 2, 3, 5, 7


def graph(nodes, version=0x408):
    """Return an AIB byte string and {(node, link kind, index): target-record offset}."""
    strings = bytearray(b"\0")
    string_offsets = {}

    def string(value):
        if value not in string_offsets:
            string_offsets[value] = len(strings)
            strings.extend(value.encode() + b"\0")
        return string_offsets[value]

    header_size, command_size, node_size = 0x74, 24, 60
    node_base = header_size + command_size
    body_base = node_base + node_size * len(nodes)
    bodies = bytearray()
    rows = bytearray()
    records = {}
    for node_index, (kind, name, links) in enumerate(nodes):
        body_at = body_base + len(bodies)
        pairs = []
        flat = []
        flat_keys = []
        for link_kind in range(10):
            values = links.get(link_kind, [])
            pairs.append((len(values), len(flat)))
            for link_index, value in enumerate(values):
                flat.append(value)
                flat_keys.append((node_index, link_kind, link_index))
        body = bytearray(0xA4 + 4 * len(flat) + 8 * len(flat))
        for link_kind, (count, first) in enumerate(pairs):
            body[0x90 + 2 * link_kind] = count
            body[0x91 + 2 * link_kind] = first
        for flat_index, ((target, link_name), key) in enumerate(zip(flat, flat_keys)):
            record_at = body_at + 0xA4 + 4 * len(flat) + 8 * flat_index
            struct.pack_into("<I", body, 0xA4 + 4 * flat_index, record_at)
            struct.pack_into("<II", body, 0xA4 + 4 * len(flat) + 8 * flat_index,
                             target, string(link_name))
            records[key] = record_at
        bodies.extend(body)
        row = bytearray(node_size)
        struct.pack_into("<HH", row, 0, kind, node_index)
        struct.pack_into("<I", row, 8, string(name))
        struct.pack_into("<I", row, 20, body_at)
        rows.extend(row)

    string_base = body_base + len(bodies)
    header = bytearray(header_size)
    header[:4] = b"AIB "
    struct.pack_into("<IIII", header, 4, version, 0, 1, len(nodes))
    struct.pack_into("<I", header, 0x24, string_base)
    command = bytearray(command_size)
    struct.pack_into("<I", command, 0, string("Root"))
    return bytes(header + command + rows + bodies + strings), records


def title_nodes(*, result_input=4, duplicate_close=False, duplicate_load=False):
    nodes = [
        (CLS, "SeqQueryIsExistSave", {}),
        (SELECTOR, "", {0: [(0, "Input")], 2: [(2, "True"), (3, "False")]}),
        (SEQ, "", {2: [(11, ""), (4, ""), (5, "")]}),
        (SEQ, "", {}),
        (CLS, "SeqExecuteWaitScreenButtonInput", {}),
        (RESULT, "", {4: [(result_input, "")]}),
        (SEQ, "", {2: [(7, "")]}),
        (CLS, "TitleToMainWithLoadSave.module", {}),
        (PAR, "", {2: [(9, ""), (10, "")]}),
        (CLS, "SeqOneShotSetScreenVisible", {}),
        (CLS, "SeqOneShotRequestStopAnimationScreen", {}),
        (CLS, "TitleSetup", {}),
    ]
    if duplicate_close:
        nodes.append((PAR, "", {2: [(9, ""), (10, "")]}))
    if duplicate_load:
        nodes.append((SEQ, "", {2: [(7, "")]}))
    return nodes


HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "oot_title_graph.h"

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); failures++; } } while (0)

static uint8_t *load(const char *path, size_t *size) {
    FILE *file = fopen(path, "rb");
    if (!file) exit(2);
    fseek(file, 0, SEEK_END);
    *size = (size_t)ftell(file);
    fseek(file, 0, SEEK_SET);
    uint8_t *data = malloc(*size ? *size : 1);
    if (fread(data, 1, *size, file) != *size) exit(2);
    fclose(file);
    return data;
}
static uint32_t u32(const uint8_t *data, size_t at) {
    return data[at] | (uint32_t)data[at + 1] << 8 | (uint32_t)data[at + 2] << 16 | (uint32_t)data[at + 3] << 24;
}

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    const size_t wait_at = (size_t)strtoul(argv[2], NULL, 0);
    const size_t result_at = (size_t)strtoul(argv[3], NULL, 0);
    char path[1024], why[200];
    size_t size;
    snprintf(path, sizeof path, "%s/title.ainb", argv[1]);
    uint8_t *data = load(path, &size), *before = malloc(size), *changed = malloc(size);
    memcpy(before, data, size);
    CHECK(u32(data, wait_at) == 4 && u32(data, result_at) == 5);
    uint32_t old_nodes[2] = {99, 99};
    CHECK(hos_oot_title_graph_patch(data, size, why, sizeof why, old_nodes) == 1);
    CHECK(old_nodes[0] == 4 && old_nodes[1] == 5);
    CHECK(u32(data, wait_at) == 8 && u32(data, result_at) == 6);
    memcpy(changed, data, size);
    size_t differences = 0;
    for (size_t i = 0; i < size; i++) differences += before[i] != data[i];
    CHECK(differences == 2);
    CHECK(hos_oot_title_graph_patch(data, size, why, sizeof why, NULL) == 2);
    CHECK(strstr(why, "already") != NULL && !memcmp(data, changed, size));

    uint32_t wrong[2] = {4, 4};
    CHECK(!hos_oot_title_graph_unpatch(data, size, wrong) && !memcmp(data, changed, size));
    CHECK(hos_oot_title_graph_unpatch(data, size, old_nodes) == 1);
    CHECK(!memcmp(data, before, size));
    CHECK(!hos_oot_title_graph_unpatch(data, size, old_nodes) && !memcmp(data, before, size));

    /* Every exact-length prefix is either refused untouched or is the same valid rewrite. */
    for (size_t cut = 0; cut < size; cut++) {
        uint8_t *part = malloc(cut ? cut : 1);
        memcpy(part, before, cut);
        int result = hos_oot_title_graph_patch(part, cut, why, sizeof why, NULL);
        int untouched = !memcmp(part, before, cut);
        int as_changed = !memcmp(part, changed, cut);
        CHECK((result == 0 && untouched) || ((result == 1 || result == 2) && as_changed));
        free(part);
    }

    static const char *const refused[] = {
        "version.ainb", "two_close.ainb", "wrong_result.ainb", "two_loads.ainb"
    };
    for (size_t i = 0; i < sizeof refused / sizeof *refused; i++) {
        snprintf(path, sizeof path, "%s/%s", argv[1], refused[i]);
        size_t other_size;
        uint8_t *other = load(path, &other_size), *copy = malloc(other_size);
        memcpy(copy, other, other_size);
        CHECK(!hos_oot_title_graph_patch(other, other_size, why, sizeof why, NULL));
        CHECK(!memcmp(other, copy, other_size));
        free(copy);
        free(other);
    }
    free(changed);
    free(before);
    free(data);
    return failures ? 1 : 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="title-graph-") as tmp:
        root = Path(tmp).resolve()
        title, records = graph(title_nodes())
        (root / "title.ainb").write_bytes(title)
        bad_version = bytearray(title)
        struct.pack_into("<I", bad_version, 4, 0x407)
        (root / "version.ainb").write_bytes(bad_version)
        (root / "two_close.ainb").write_bytes(graph(title_nodes(duplicate_close=True))[0])
        (root / "wrong_result.ainb").write_bytes(graph(title_nodes(result_input=11))[0])
        (root / "two_loads.ainb").write_bytes(graph(title_nodes(duplicate_load=True))[0])

        wait_at = records[(2, 2, 1)]
        result_at = records[(2, 2, 2)]
        source = root / "title_graph_test.c"
        executable = root / ("title_graph_test.exe" if os.name == "nt" else "title_graph_test")
        source.write_text(HARNESS, encoding="utf-8")
        windows = os.name == "nt"
        flags = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if windows else 0
        extra = {"creationflags": flags} if windows else {}
        build = subprocess.run([
            args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
            "-I", str(GAME), str(source), str(GAME / "oot_title_graph.c"), "-o", str(executable),
        ], **extra)
        if build.returncode:
            raise SystemExit("the title-graph rewriter did not compile")
        run = subprocess.run(
            [str(executable), str(root), hex(wait_at), hex(result_at)],
            capture_output=True, text=True, **extra,
        )
        print(run.stdout, end="")
        print(run.stderr, end="")
        if run.returncode:
            raise SystemExit("the title-graph rewrite check failed")
    print("PASS: the true title skip rewrites and restores only its two verified links")


if __name__ == "__main__":
    main()
