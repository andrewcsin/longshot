// node:vm for the fake game, the link check and the tests, on either host (lib/host.js): Node's own in Node, the game's
// realms under the game exe (host-game.js: each a context of the game's QuickJS runtime). The subset the fake game
// uses: createContext (and constants.DONT_CONTEXTIFY), Script (runInContext, runInThisContext), runInContext,
// runInThisContext, SourceTextModule and SyntheticModule (link, evaluate, namespace, identifier). host-game.js says how
// the game's differ; the fake game takes a module's namespace once it is evaluated, which both give.
import host from "./host.js";

const vm = host.vm();
export default vm;

/** A context (vm.createContext's) let go of: under the game its realm is disposed, which the game's runtime otherwise
    keeps (with its modules) to the command's end; in Node nothing, as Node's collector frees it */
export const disposeContext = (context) => host.disposeContext(context);
/** A mark of the contexts made so far, for disposeContexts */
export const contextMark = () => host.contextMark();
/** Every context made since `mark` and not disposed yet, disposed (a test's, at its end) */
export const disposeContexts = (mark) => host.disposeContexts(mark);
