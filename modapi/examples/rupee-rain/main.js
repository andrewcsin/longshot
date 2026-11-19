// Rupee Rain: a debug mod. While its switch is on, Link gets 5 rupees every half second, up to what his wallet holds;
// then the rain turns its own switch off. Plain JavaScript.
//
// It shows the writes of state.write (docs/modding/writes.md): player.setRupees inside its range, game.flags.set on a
// switch, and staying out of the moments the game refuses writes (anything but play).

const { log, game, player } = longshot;

// The switch, a flag the player turns on (with a debug tool, or another mod). Made up for the example: a real debug
// mod takes a name from Longshot's flag name list, or a flag of its own.
const SWITCH = "example.rupee-rain";
const STEP = 5;          // rupees a drop
const EVERY = 0.5;       // seconds between drops
// player.setRupees refuses a count above 999 until the game reads the wallet's size (player.wallet); then the wallet's
const MOST_WITHOUT_WALLET = 999;

let wait = 0;            // seconds to the next drop
let raining = false;

// `frame` counts real time; `update` reads the state and writes, once the game's state is consistent.
game.on("frame", (e) => {
  wait -= e.dt;
});

game.on("update", () => {
  // Writes are taken only in play: on the title screen, in a load, the pause menu or a cutscene they would be refused
  // with Denied, so the rain waits.
  if (game.state().mode !== "play" || !game.flags.exists(SWITCH))
    return;
  const on = game.flags.get(SWITCH) !== 0;
  if (on !== raining) {
    raining = on;
    wait = 0;
    log.info(on ? "rupee rain: on" : "rupee rain: off");
  }
  if (!on || wait > 0)
    return;
  wait = EVERY;
  const p = player.state();
  const most = longshot.has("player.wallet") && p.wallet > 0 ? p.wallet : MOST_WITHOUT_WALLET;
  const next = Math.min(p.rupees + STEP, most);
  if (next > p.rupees)
    player.setRupees(next);          // never past `most`: a value outside the range throws BadArgument
  if (next >= most) {
    log.info(`rupee rain: the wallet is full (${next}), switching off`);
    game.flags.set(SWITCH, 0);       // a switch: 0 or 1
    raining = false;
  }
});
