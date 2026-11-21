// What Link can reach: the regions for each age, the events done and the locations whose items he can collect, from
// a set of items held. As OoTR's Search: both ages start at Root, a rule is tried for each age that reached its
// region, and every item collected (an event is an item) may open more. Rules that fail wait in a list and are tried
// again only after a round that collected something, so a search costs a few passes over what is still closed.

import type { Location, Region, World } from "./world.js";
import { ITEM_INFO, esc } from "./world.js";
import type { Age, RuleState } from "./rules.js";

const AGES: Age[] = ["child", "adult"];

export function addItem(count: Record<string, number>, item: string, n = 1): void {
  const id = esc(item);
  count[id] = (count[id] ?? 0) + n;
  const alias = ITEM_INFO.get(item)?.[3]?.alias as [string, number] | undefined;
  if (alias) { const a = esc(alias[0]); count[a] = (count[a] ?? 0) + alias[1] * n; }
}

export function removeItem(count: Record<string, number>, item: string, n = 1): void {
  const id = esc(item);
  count[id] = Math.max(0, (count[id] ?? 0) - n);
  const alias = ITEM_INFO.get(item)?.[3]?.alias as [string, number] | undefined;
  if (alias) { const a = esc(alias[0]); count[a] = Math.max(0, (count[a] ?? 0) - alias[1] * n); }
}

export interface SearchOptions {
  /** the item a location gives the search (null: nothing). Default: its item when the logic counts it */
  itemOf?: (loc: Location) => string | null;
  /** stop as soon as this holds (checked after each round) */
  until?: (s: Search) => boolean;
  /** called for each location collected, with the round it was reached in */
  onCollect?: (loc: Location, round: number) => void;
  /** collect in rounds (spheres): a round's locations are all found before their items are held */
  spheres?: boolean;
}

export function countedItem(loc: Location): string | null {
  return loc.item;
}

export class Search implements RuleState {
  count: Record<string, number>;
  reached: [Uint8Array, Uint8Array];
  got = new Set<Location>();
  round = 0;
  private world: World;
  private exitsWaiting: [{ from: Region; to: number; rule: Exclude<import("./rules.js").Rule, boolean> }[], typeof this.exitsWaitingInit] = [[], []];
  private exitsWaitingInit: { from: Region; to: number; rule: Exclude<import("./rules.js").Rule, boolean> }[] = [];
  private spots: { loc: Location | null; event: string | null; region: Region; rule: import("./rules.js").Rule }[] = [];
  private indiv = new Set<Location>();
  private eventsDone = new Set<string>();
  private opts: SearchOptions;

  constructor(world: World, items: Record<string, number>, opts: SearchOptions = {}) {
    this.world = world;
    this.count = { ...items };
    this.reached = [new Uint8Array(world.regions.length), new Uint8Array(world.regions.length)];
    this.opts = opts;
    this.run();
  }

  canReach(region: Region, age?: Age): boolean {
    if (age) return !!this.reached[age === "child" ? 0 : 1][region.idx];
    return !!(this.reached[0][region.idx] || this.reached[1][region.idx]);
  }

  /** whether a location could be collected now (its region and rule, for either age; a group needs all) */
  reachable(loc: Location): boolean {
    const one = (l: Location) => AGES.some((age, a) => this.reached[a][l.region.idx] && (l.rule === true || (l.rule !== false && l.rule(this, age))));
    return loc.group ? loc.group.every(one) : one(loc);
  }

  private reach(a: number, r: Region, queue: Region[]): void {
    if (this.reached[a][r.idx]) return;
    this.reached[a][r.idx] = 1;
    queue.push(r);
  }

  private expand(a: number, queue: Region[]): void {
    const age = AGES[a];
    const waiting = this.exitsWaiting[a];
    while (queue.length) {
      const r = queue.pop()!;
      for (const e of r.exits) {
        if (this.reached[a][e.to] || e.rule === false) continue;
        if (e.rule === true || e.rule(this, age)) this.reach(a, this.world.regions[e.to], queue);
        else waiting.push({ from: r, to: e.to, rule: e.rule });
      }
      if (!this.reached[1 - a][r.idx]) {   // (the first age to reach a region brings its spots)
        for (const ev of r.events) this.spots.push({ loc: null, event: ev.id, region: r, rule: ev.rule });
        for (const l of r.locations) this.spots.push({ loc: l, event: null, region: r, rule: l.rule });
      }
    }
  }

  private retryExits(): boolean {
    let any = false;
    for (let a = 0; a < 2; a++) {
      const age = AGES[a];
      const queue: Region[] = [];
      const left: typeof this.exitsWaitingInit = [];
      for (const e of this.exitsWaiting[a]) {
        if (this.reached[a][e.to]) continue;
        if (e.rule(this, age)) this.reach(a, this.world.regions[e.to], queue);
        else left.push(e);
      }
      this.exitsWaiting[a] = left;
      if (queue.length) { any = true; this.expand(a, queue); }
    }
    return any;
  }

  private run(): void {
    const itemOf = this.opts.itemOf ?? countedItem;
    for (let a = 0; a < 2; a++) {
      const q: Region[] = [];
      this.reach(a, this.world.root, q);
      this.expand(a, q);
    }
    for (;;) {
      this.round++;
      // regions first, as far as the items held go
      while (this.retryExits()) { /* until no exit opens */ }
      // then the spots: events and locations of the regions reached
      const found: { loc: Location | null; event: string | null }[] = [];
      const left: typeof this.spots = [];
      for (const sp of this.spots) {
        let ok = false;
        for (let a = 0; a < 2 && !ok; a++)
          ok = !!this.reached[a][sp.region.idx] && (sp.rule === true || (sp.rule !== false && sp.rule(this, AGES[a])));
        if (!ok) { left.push(sp); continue; }
        if (sp.loc && sp.loc.group) {
          this.indiv.add(sp.loc);
          if (!sp.loc.group.every((g) => this.indiv.has(g) || this.reachable(g))) { left.push(sp); continue; }
        }
        found.push(sp);
      }
      this.spots = left;
      if (!found.length) break;
      for (const f of found) {
        if (f.event) {
          if (!this.eventsDone.has(f.event)) { this.eventsDone.add(f.event); this.count[f.event] = (this.count[f.event] ?? 0) + 1; }
          if (!this.opts.spheres) continue;
        } else if (f.loc) {
          this.got.add(f.loc);
          this.opts.onCollect?.(f.loc, this.round);
          const it = itemOf(f.loc);
          if (it && !this.opts.spheres) addItem(this.count, it);
        }
      }
      if (this.opts.spheres)
        for (const f of found) if (f.loc) { const it = itemOf(f.loc); if (it) addItem(this.count, it); }
      if (this.opts.until?.(this)) break;
    }
  }

  has(item: string, n = 1): boolean {
    return (this.count[esc(item)] ?? 0) >= n;
  }

  /** Link has won: the Triforce (Ganon's event location) */
  won(): boolean {
    return this.has("Triforce");
  }
}
