// node:vm for the fake game, the link check and the tests, on either host (lib/host.js): Node's own in Node, the game's
// realms under the game exe (host-game.js: each a context of the game's QuickJS runtime). The subset the fake game
// uses: createContext (and constants.DONT_CONTEXTIFY), Script (runInContext, runInThisContext), runInContext,
// runInThisContext, SourceTextModule and SyntheticModule (link, evaluate, namespace, identifier). host-game.js says how
// the game's differ; the fake game takes a module's namespace once it is evaluated, which both give.
import host from "./host.js";

const vm = host.vm();
export default vm;
