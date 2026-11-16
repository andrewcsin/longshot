# Protect your save

> **Experimental playtest.** Use this guide with the agreed [co-op test build](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/68). Begin on a temporary copy, especially for your first session.

A **temporary save** is a local copy that Longshot starts separately from your normal saves. Playing in it does not replace or rename your normal save folder, and returning does not copy your progress back.

## Start a temporary copy

1. Save in the game and wait for saving to finish.
2. While outside a room, open the in-game menu with **F1** or **Insert**, then open **Co-op**.
3. Choose **Temporary save** and confirm the copy-and-restart action. The current playtest asks you to confirm twice.
4. After the restart, load a save and check that the Co-op tab identifies the temporary copy **before** making or joining a room.

If copying or restarting is refused, read the status message and stop. Do not assume a copy is active just because you requested one.

## What acceptance allows on a copy

The confirmation is called **Accept to see and talk**. It allows the room's permitted friend information and chat. It does **not** authorize shared progress, items or resource pools, save transfers, or travel to a friend.

The sword-practice kit has its own permission and confirmation. Joining or accepting a room alone cannot equip it. See [optional activities](playing.md#try-a-sword-practice-kit).

## Return to normal play

Choose **Return to normal saves** in the Co-op tab and confirm. Longshot leaves the room and restarts with your normal saves. Your temporary session is not imported.

Temporary copies stay in `coop-sessions` inside your selected user folder. Keep a copy if something went wrong; remove unwanted copies only with the game closed. The playtest limits how many copies it keeps and may refuse a new one when that limit is reached.

**After a crash or an ordinary manual restart, Longshot uses your normal saves.** It does not automatically resume the temporary copy. Make a new copy and verify the Co-op status again before rejoining. If you are unsure which save is active, stop the session.

## If you choose to share normal-save progress

This is a separate decision from a first see-and-talk session. Review the room rules carefully: accepting progress sharing can add items and completed progress to your own save. Leaving the room or removing a player does not undo changes already received. Invite only people you trust with that progress.

Before applying room progress to a normal save, Longshot makes a backup under `coop-backup`, beside your `save` folder. Sharing waits for that backup; if the backup fails, room progress is not applied. **A backup is a recovery copy, not the isolation of a temporary session.**

Do not manually overwrite a save while the game is running. For recovery from a normal-save session, follow the playtest's [backup recovery instructions](https://git.magicbean.dev/mooki/Longshot/src/commit/2574634645ea0d7380171dd53c7ca6e410a9f7d8/docs/coop.md#going-back-to-your-save-from-before-a-session). For ordinary save locations and backups, see [Updates & saves](../updates-and-saves.md).

## Keep private files private

Do not post a room secret, saves, game files, the `coop-keys` folder or your whole user folder. If you need help, keep the affected copy locally and share reviewed logs and reproduction steps as described in [Connection help](connections.md#report-a-problem).
