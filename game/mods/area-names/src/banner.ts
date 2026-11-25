// When the area banner shows, and how much of it: the game's state frame by frame in, what to draw out. No API: main.tsx
// feeds it and draws what it says, and the tests step it alone.

import type { GameMode } from "longshot";

/** Seconds the banner is shown whole. */
export const SHOWN_S = 3;
/** Seconds it fades out over after. */
export const FADE_S = 1;

/** The game's mode, as the banner tells it apart: playing, a map loading, the title screen (or before it), or anything
 *  else (paused, a movie: nothing changes). */
export type Seen = "play" | "loading" | "title" | "other";

/** Of the API's mode. */
export function seenOf(mode: GameMode): Seen {
  return mode === "play" || mode === "loading" || mode === "title" ? mode : "other";
}

/** What the banner does this frame: nothing, shown with this name, its alpha now (0 to 255, fading), or taken down. */
export type Step = { kind: "nothing" } | { kind: "show"; name: string } | { kind: "alpha"; alpha: number }
  | { kind: "hide" };

const NOTHING: Step = { kind: "nothing" };

export class Banner {
  /** The last map play was on (null: none since the title screen). */
  private last: string | null = null;
  /** When the one shown was shown, seconds (null: none shown). */
  private shownAt: number | null = null;
  /** The alpha drawn last. */
  private alpha = 0;

  constructor(private readonly nameOf: (map: string) => string | null) {}

  /** Whether one is shown. */
  get shown(): boolean {
    return this.shownAt !== null;
  }

  /** One frame: the game's mode and map, `now` in seconds, and whether the banner is on. */
  step(seen: Seen, map: string | null, now: number, on: boolean): Step {
    if (seen === "title") {
      this.last = null;
      return this.hide();
    }
    if (seen === "loading")
      return this.hide();
    if (seen === "play" && map !== null && this.last !== map) {
      this.last = map;
      const name = on ? this.nameOf(map) : null;
      if (name !== null) {
        this.shownAt = now;
        this.alpha = 255;
        return { kind: "show", name };
      }
      return this.hide();
    }
    if (this.shownAt === null)
      return NOTHING;
    if (!on)
      return this.hide();
    const t = now - this.shownAt;
    if (t >= SHOWN_S + FADE_S)
      return this.hide();
    if (t <= SHOWN_S)
      return NOTHING;
    const a = Math.round(Math.min(1, Math.max(0, (SHOWN_S + FADE_S - t) / FADE_S)) * 255);
    if (a === this.alpha)
      return NOTHING;
    this.alpha = a;
    return { kind: "alpha", alpha: a };
  }

  /** Taken down now, if one is shown. */
  hide(): Step {
    if (this.shownAt === null)
      return NOTHING;
    this.shownAt = null;
    return { kind: "hide" };
  }
}

/** The banner's height, virtual px. */
export const HEIGHT = 64;
/** Its text's size, virtual px. */
export const TEXT_SIZE = 34;
/** Its background's alpha when shown whole (of 255). */
const BACK_ALPHA = 176;

/** The banner's width for a name: about its text's, at least 320 and at most 1200 virtual px. */
export function widthOf(name: string): number {
  const chars = [...name].length;
  return Math.min(1200, Math.max(320, Math.floor(chars * TEXT_SIZE * 11 / 20) + 96));
}

const hex2 = (n: number) => n.toString(16).padStart(2, "0");

/** The background's and the text's colours at `alpha` (0 to 255): a dark box, the name in white. */
export function colours(alpha: number): { back: string; ink: string } {
  return { back: `#101010${hex2(Math.round(BACK_ALPHA * alpha / 255))}`, ink: `#ffffff${hex2(alpha)}` };
}
