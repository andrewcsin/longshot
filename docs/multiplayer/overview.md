# Multiplayer

Play alongside friends, each running Longshot on their own PC with their own copy of the game and their own save. Co-op connects your games through a **room**: a private session for up to eight players, reached through a relay.

> **Experimental playtest.** Multiplayer is off by default and is being prepared for a future release, targeting 3.1.0. It is not yet a feature to expect in your regular download. These guides describe the current playtest; controls and availability can change. Start with the [playtest instructions](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/355) to find the agreed build.

## Your first session

Start with two players and temporary save copies. The room limit is eight, but the recorded playtests so far cover two players; a full room and internet connections still need more testing.

<div class="multiplayer-paths">
<a href="saves.md"><strong>1. Protect your save</strong><span>Start on a temporary copy and learn how to return.</span></a>
<a href="rooms.md"><strong>2. Make or join a room</strong><span>Choose a relay, share a secret privately and accept the room.</span></a>
<a href="playing.md"><strong>3. Find your friends</strong><span>See each other, chat and understand the optional activities.</span></a>
<a href="connections.md"><strong>Connection help</strong><span>Choose how to host and check why a friend cannot connect.</span></a>
</div>

Both players need the same agreed Longshot test build and a compatible game copy. Keep a keyboard handy for your name, the relay address and the room secret. Making or joining a room activates co-op for that session; ordinary single-player play leaves it off.

## What you can do together

- **See friends and chat.** The room maker chooses which information is shared. Both players accept before it is shown; bodies appear when you are in the same map.
- **Choose whether progress is shared.** On normal saves, the room's accepted rules can share items, songs, chests and other progress. This changes your save. Temporary copies keep normal progress sharing off.
- **Go to friend.** An optional room permission lets you travel to an accepted friend in supported areas. It is unavailable on temporary copies.
- **Try a sword-practice kit.** A separately confirmed kit can equip a sword and shield in a temporary copy. It is not a playable versus mode.

[Playing together](playing.md) explains the permissions and limits. The room maker's choices are an offer to review, not permission to change your game without acceptance.

## How a room connects you

**Your game ↔ relay ↔ your friend's game**

A relay passes messages between room members. The room maker can host it from their game, or someone can run a standalone relay. Each player still runs their own game; the relay does not run the adventure or hold a shared save.

Optional direct connections can carry messages between accepted friends, with the relay as a fallback. They are off by default and do not remove the need for a reachable relay. [Choose a connection setup](connections.md).

## What is still taking shape

Invite codes, automatic UPnP port opening, shared time of day and shared enemies are follow-up work, not features this guide promises. An official relay has not been confirmed. The Co-op tab's layout and build-mismatch messages are also changing.

For the latest availability and test results, see the [co-op plan](https://git.magicbean.dev/MagicBeanDev/Longshot/issues/463) and [current playtest](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/355). The planned multiplayer release is being assembled in [the multiplayer PR](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/68); a target version is not a release date.
