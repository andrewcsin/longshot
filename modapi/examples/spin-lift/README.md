# Spin and Lift

Octoroks within 12 m of Link turn to face him; a pot or a bomb Link throws flies a little higher; and what he lifts,
throws and puts down is written to the log.

What it shows:

- **an actor's other fields** of `longshot/actors` ([Actors](../../../docs/modding/actors.md#what-an-actor-reads)):
  `rotation` (yaw, pitch and roll in degrees), and the liftable's state;
- **writes through the game's own setters**: `actor.setRotation({ yaw, pitch, roll })` (a character's controller, the
  method the game's `OneShotCctChangeRotation` calls) and `actor.setVelocity(v)` (a physics object's rigid body, the
  setter `OneShotPhysicsRigidBodySetVelocityMps` calls), each made at the actor's next update on the game's thread for
  it, under `actors.write`;
- **the liftables' events**: `actors.lifted`, `actors.thrown` (with the velocity of the game's throw) and
  `actors.dropped` (put down or away, or dropped by the game), from the liftable component's state.

Its tests ([test/spin.test.ts](test/spin.test.ts)) place actors with the fake game's `setActor` (a `rotation`, a `lift`
state, `body: true` for a physics object) and read `actorWrites`. Run them from the root of a Longshot checkout (Node
22.13 or later, which compiles TypeScript itself; or `npm test` here after `npm install`):

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/spin-lift
```

It is TypeScript, laid out as [the guide](../../../docs/modding/scripting.md#getting-started) says:
[src/main.ts](src/main.ts), its tests in `test/*.test.ts`, and `dist/`, built from `src/` and committed (each file's
first line says so): what the game loads from this folder. After changing `src/`, run `npm run build` here and commit
`dist/` with it.

None of it has been run in the game yet: what a run must confirm is in
[docs/dev/reference/actors.md](../../../docs/dev/reference/actors.md#what-a-game-run-has-to-confirm).
