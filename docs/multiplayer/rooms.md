# Make or join a room

> **Experimental playtest.** Both players need the same agreed [test build](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/355). Menu positions and some wording are still changing; use the named actions below rather than a row number.

Before connecting, [start and verify a temporary save copy](saves.md). Agree on [which relay to use](connections.md) and a private way to share the room secret. The relay address and room secret serve different purposes: the address reaches the server; the secret identifies and unlocks your room.

## Make a room

1. Open **Co-op** in the in-game menu and enter **Your name**.
2. Choose your relay setup. For an existing relay, enter the address in **Relay**. Hosting from your game needs the separate [hosting setup](connections.md#host-from-your-game).
3. Open **Room rules** before making the room. Review the sharing permissions. To see and talk to friends, enable the appropriate **Friend information** and **Room chat** permissions; chat starts off.
4. Choose **Make a room**. Reveal **Room secret** when you are ready to share it.
5. Send your friends the relay address and room secret privately. Keep the secret out of screenshots and public posts.

Friend information controls which character information may be shown. In the current playtest, it starts at `0`, which shows no bodies; `3` permits both child and adult bodies. Recheck this setting in the build you are using, as the menu is still being refined.

## Join a room

1. Open **Co-op** and enter **Your name**.
2. Enter the maker's relay address in **Relay**. Use the same relay as the maker.
3. Choose **Join a room**, then type or paste the room secret and confirm.
4. Wait for the room to list the expected players. Read the room rules and complete acceptance below.

A display name alone does not prove who someone is. Compare the **key fingerprints** shown for each player over your trusted call or private conversation before accepting.

## Read the rules and accept

The maker chooses the room rules; joining gives you a chance to review what the room offers before it affects your game.

On a temporary copy, choose **Accept to see and talk**. On a normal save, **Accept the room** can authorize shared progress under those rules. The current flow opens the rules for review, then asks for a second confirmation. Check the players and terms again if the confirmation changes or is cancelled.

A changed rule, permission or loaded save can require fresh acceptance. If the game asks again, review the new terms rather than assuming your earlier acceptance still applies. Progress sharing and optional activities may wait until the whole room has accepted.

[Save safety](saves.md) explains the difference between see-and-talk consent and progress sharing. [Playing together](playing.md) covers chat, friend information and optional activities.

## Leave a room

Choose **Leave the room** and confirm. Other players can stay on a standalone relay. If the maker is also hosting the relay inside their game, leaving or closing that game ends the hosted room for everyone.

The maker can also use **Remove a player**. Removing someone stops their participation; it does not roll back shared progress that already reached a normal save.
