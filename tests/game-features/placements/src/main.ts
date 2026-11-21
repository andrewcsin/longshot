// Feature tests: content.read.placements, what the randomizer example (modapi/examples/randomizer) is built on. It
// reads Kokiri Forest's placements that drop something (the child's and the adult's map, and a map the game lacks),
// logs how many there are and of which kinds (actors and drops by name, never an id), and gives the first chest's
// placement a reward (rules.rewards, by the id read): what a randomizer does with each check. Then it logs each check
// as items.checked names it, so a run can tell whether that chest was the one rewarded.

import { read } from "longshot/content";
import { rewards } from "longshot/rules";
import { checked } from "longshot/items";
import log from "longshot/log";

type Placed = { id: string; actor: string; layer: string; position: [number, number, number]; params: Record<string, unknown> };

let rewarded: string | null = null;

async function look(map: string): Promise<void> {
  const list = (await read.placements(map, { param: "Drop__DropActor" })) as Placed[] | null;
  if (!list) { log.info(`placements: ${map} none`); return; }
  const kinds = new Map<string, number>();
  for (const p of list) {
    const k = `${p.actor}>${String(p.params.Drop__DropActor)}`;
    kinds.set(k, (kinds.get(k) ?? 0) + 1);
  }
  log.info(`placements: ${map} ${list.length} with a drop`);
  log.info(`placements: ${map} kinds ${[...kinds].map(([k, n]) => `${k} x${n}`).slice(0, 12).join(", ")}`);
  const chest = list.find((p) => /Box|Chest/i.test(p.actor)) ?? list[0];
  if (chest && !rewarded) {
    rewarded = chest.id;
    rewards.add({ where: { location: chest.id }, give: { item: "Item_Bomb" } });
    log.info(`placements: rewarded a ${chest.actor} of ${map}`);
  }
}

checked.on((e) => log.info(`placements: checked ${e.id === rewarded ? "the rewarded one" : "another"}`));

void (async () => {
  await look("KokiriForest_Child");
  await look("KokiriForest_Adult");
  await look("NoSuchPlace_Child");
})();
