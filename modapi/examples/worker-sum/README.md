# Worker Sum

Heavy work given to a worker ([workers](../../../docs/modding/workers.md)): the mod starts one with `start()` of
`longshot/worker`, posts it the numbers to add up, and logs each answer when it comes back. The game's frame never
waits for a worker; an answer is heard at a serial phase, like every other event.

What it shows:

- `start("dist/worker.js")`: the worker is a module of the mod's own folder (`src/worker.ts`, built beside
  `src/main.ts`), run in an interpreter of its own with no game API: it imports only `longshot`, `longshot/log` and
  `longshot/worker`;
- `post()` and `message` on both sides (`worker` in the mod, `parent` in the worker), each message a copied value;
- a throw in the worker heard by the mod as `error` (`stopped` once it has faulted three times);
- no permission: a worker needs none, and has none.

Its tests ([test/sum.test.ts](test/sum.test.ts)) check the answers, the error, and that the worker's log lines are
the mod's, marked with the worker's number.

It is TypeScript; `dist/` is committed, built from `src/` (`npm run build` after a change). From the root of a Longshot
checkout with no install, on Node 22.13 or later:

```sh
node modapi/packages/mod-tools/bin/longshot-mod.js test modapi/examples/worker-sum
```
