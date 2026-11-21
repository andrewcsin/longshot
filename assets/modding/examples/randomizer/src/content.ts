// The randomizer's content module: it runs at the game's start, before the game reads its files, and gives the game's
// Gossip Stones the seed's hints. The entry (src/main.tsx) wrote them, once a seed was made, into two settings marked
// restart ({ label: text }: each stone's label in EventFlowMsg/GossipStone.msbt, its placement's Name); a change of
// them runs this module again at the next start (docs/modding/content.md). Nothing written yet: nothing changed.
import settings from "longshot/settings";
import { text } from "longshot/content";
import log from "longshot/log";

const parts = [String(settings.get("stone_texts")), String(settings.get("stone_texts2"))].filter(Boolean);
let n = 0;
for (const part of parts) {
  let texts: Record<string, string> = {};
  try { texts = JSON.parse(part) as Record<string, string>; } catch { log.warn("the stones' texts kept are not JSON: left out"); }
  for (const [label, said] of Object.entries(texts)) {
    if (!/^[A-Za-z0-9_]{1,200}$/.test(label) || typeof said !== "string") continue;
    text({ file: "EventFlowMsg/GossipStone.msbt", label, text: said });
    n++;
  }
}
if (n) log.info(`gossip stones: ${n} texts of the seed's hints`);
