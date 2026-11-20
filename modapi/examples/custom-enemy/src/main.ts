// Custom Enemy's script: its scripted component. Importing it declares it, and the Brave Octoroks (content.ts's
// `scripts`) run it from then on; `attach` would give it to one of the game's own types too.
import flee from "./flee.js";
import log from "longshot/log";

log.info(`${flee.name} ready`);
