// Feature tests: the texts. game.textShown (a filter over the texts a message box shows: marked "(seen)"), and
// longshot/content's read of the game's texts: an actor's name, a message by its file and label.

import { has } from "longshot";
import { textShown } from "longshot/game";
import { read } from "longshot/content";
import log from "longshot/log";

if (has("game.textShown")) {
  textShown((draft) => {
    log.info(`text shown: ${draft.text}`);
    draft.text = `${draft.text} (seen)`;
  });
} else {
  log.info("textShown: not in this build");
}

read.actorName("Enemy_Octorok").then((name) => log.info(`actorName: ${name}`), (err) => log.info(`actorName failed: ${err}`));
read.text("ActorMsg/Enemy.msbt", "Enemy_Octorok_Name").then((t) => log.info(`read.text: ${t}`),
  (err) => log.info(`read.text failed: ${err}`));
