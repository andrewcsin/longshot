// The fake game's content stage (assets/modding/packages/mod-tools/lib/fake-content.js) over tests/mod_vectors/content.json, for
// tests/test_mod_content.py: each case's declarations declared in order, then its outputs, as JSON on stdout. Not a test
// itself: the Python side compares this with the vectors and with host/mod_content.c's.
import fs from "node:fs";
import { ContentPlan } from "../assets/modding/packages/mod-tools/lib/fake-content.js";

const vectors = JSON.parse(fs.readFileSync(process.argv[2], "utf8"));
const out = [];
for (const c of vectors.cases) {
  const plan = new ContentPlan(c.mod, c.defaultLanguage ?? "");
  const results = c.decls.map((d) => {
    try {
      return { result: plan.declare(d.kind, d.def) };
    } catch (err) {
      return { error: err.message };
    }
  });
  const romfs = { mals: c.game.mals, tables: c.game.tables, flags: c.game.flags ?? null };
  out.push({ name: c.name, results, outputs: plan.outputs(romfs) });
}
process.stdout.write(JSON.stringify(out));
