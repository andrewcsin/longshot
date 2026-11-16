"""The room rule "Story scenes" (host/coop_state.c's registry, gpu/vk/vk_menu.cpp's Room rules page).

The maker signs it with the other rules: 0 each player (the default: every player watches each story scene in their own game and
what a scene gives stays shared), 1 shared (a scene one player watched counts as watched for everyone). Compiles the real registry:

- rule 66, key coop_story_scenes, range 0 to 1, default 0, with a label and help the Room rules page can show (printable ASCII,
  at most 63 and 255 bytes), no other entry with its number or key;
- a maker's default rules carry it as present with 0 (a signed value, not the absence of one), 1 is taken, anything else refused;
- a rules set that lacks it (an older maker's) reads as each player: the absence of the rule never shares scenes;
- the page's two places that name the words for a rule's value (the maker's own editable row, and the joiner's read-only snapshot of the
  signed rules) show it as Per player or Shared, like the sibling category rows, not as Off and On or a number.

    python -I -B tests/test_coop_story_rule.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]

DRIVER = r'''
#include <stdio.h>
#include <string.h>
#include "coop_proto.h"
#include "coop_state.h"
static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)
static int printable(const char *s, size_t most) {
    size_t n = strlen(s);
    if (!n || n > most) return 0;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)s[i] < 0x20 || (unsigned char)s[i] > 0x7e) return 0;
    return 1;
}
int main(void) {
    CHECK(COOP_RULE_SCENES == 66);
    const CoopFeatureRule *d = coop_feature_definition(COOP_RULE_SCENES);
    CHECK(d && !strcmp(d->key, "coop_story_scenes") && d->lo == 0 && d->hi == 1 && d->def == 0);
    if (!d) return 1;
    CHECK(d->name && printable(d->name, 63) && strstr(d->name, "Story scenes"));
    CHECK(d->help && printable(d->help, 255));
    CHECK(strstr(d->help, "each player") && strstr(d->help, "shared"));   /* the page says what both values mean */
    int seen = 0;
    for (int i = 0; coop_feature_at(i); i++) {
        const CoopFeatureRule *e = coop_feature_at(i);
        seen += e->id == COOP_RULE_SCENES || !strcmp(e->key, "coop_story_scenes");
        for (int j = i + 1; coop_feature_at(j); j++) CHECK(coop_feature_at(j)->id != e->id && strcmp(coop_feature_at(j)->key, e->key));
    }
    CHECK(seen == 1);
    CoopRules r;
    int v = -9;
    coop_rules_default(&r);
    CHECK(coop_feature_present(&r, COOP_RULE_SCENES, &v) && v == 0 && coop_feature_rule(&r, COOP_RULE_SCENES) == 0);
    CHECK(coop_feature_set(&r, COOP_RULE_SCENES, 1) && coop_feature_present(&r, COOP_RULE_SCENES, &v) && v == 1 && coop_feature_rule(&r, COOP_RULE_SCENES) == 1);
    CHECK(!coop_feature_set(&r, COOP_RULE_SCENES, 2) && !coop_feature_set(&r, COOP_RULE_SCENES, -1) && coop_feature_rule(&r, COOP_RULE_SCENES) == 1);
    CHECK(coop_feature_set(&r, COOP_RULE_SCENES, 0) && coop_feature_rule(&r, COOP_RULE_SCENES) == 0);
    memset(&r, 0, sizeof r);   /* an older maker's rules: no such entry */
    CHECK(!coop_feature_present(&r, COOP_RULE_SCENES, &v) && coop_feature_rule(&r, COOP_RULE_SCENES) == 0);
    printf("story scenes rule: %d failed\n", failures);
    return failures != 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    args = parser.parse_args()
    failures = []
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    init = menu[menu.index("void coop_feature_init() {"):menu.index("int menu_row_count()")]
    preview = menu[menu.index("void coop_preview_refresh() {"):menu.index("/// (the name: any printable ASCII")]
    if not re.search(r"d\.id == 66 \? tx_signed_category", init):
        failures.append("the maker's editable row for rule 66 does not use tx_signed_category (Per player, Shared)")
    if not re.search(r"id == 66 \? tx_signed_category", preview):
        failures.append("the read-only snapshot of rule 66 does not use tx_signed_category (Per player, Shared)")
    with tempfile.TemporaryDirectory(prefix="longshot-story-rule-") as temp:
        temp = Path(temp)
        (temp / "driver.c").write_text(DRIVER, encoding="utf-8")
        exe = temp / "driver.exe"
        host = ROOT / "host"
        # (Windows target: the C runtime's deprecation of memcpy and friends is not what this fixture tests, as in the other coop drivers)
        extra = ["-D_CRT_SECURE_NO_WARNINGS"] if os.name == "nt" else []
        r = subprocess.run([args.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", *extra, "-I" + str(host), str(temp / "driver.c"), str(host / "coop_state.c"),
                            str(host / "coop_proto.c"), str(ROOT / "third_party/monocypher/monocypher.c"), "-o", str(exe)], capture_output=True, text=True, timeout=300)
        if r.returncode:
            print(r.stdout + r.stderr)
            failures.append("the driver does not compile")
        else:
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            sys.stdout.write(r.stdout + r.stderr)
            if r.returncode:
                failures.append("the registry driver exited %d" % r.returncode)
    if failures:
        for f in failures:
            print("FAIL: %s" % f)
        return 1
    print("story scenes rule: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
