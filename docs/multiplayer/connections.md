# Connections & help

> **Experimental playtest.** Use the relay and build agreed with your testing partner. An official public relay has not been confirmed, and internet connectivity still needs more testing.

## Choose a relay

| Setup | What you need |
|---|---|
| The maker hosts from their game | The maker keeps the game and room open; friends can reach that PC's relay port. |
| Someone runs a standalone relay | Everyone uses that relay's address. It runs separately from any player's game. |

The relay forwards encrypted messages between room members. It can see connection addresses, display names and room membership; it does not receive the room secret or read the encrypted game messages. Anyone given the room secret can attempt to join, so share it only with your intended players.

Direct connections do not create a relay-free room. Keep a reachable relay available even when trying the optional direct path.

## Host from your game

With the game closed, find `longshot_options.ini` using [Where the files go](https://git.magicbean.dev/MagicBeanDev/Longshot/src/branch/main/README.md#where-the-files-go), then set `coop_host=1`. Its location depends on your operating system and how you start the game. Start the agreed test build, leave **Relay** empty for the default UDP port **24680**, then choose **Make a room**. This setting hosts a relay when you make a room; it is not needed to join someone else's room.

For a friend on your home network, use the address reported in the game's hosting log message. Share that address and the room secret privately. Your friend must not use `127.0.0.1`: that address points back to their own PC.

The host's firewall must allow the relay's UDP port on the network you intend to use. Internet hosting also needs a reachable public address and the appropriate router forwarding. A connection behind carrier-grade NAT may not support ordinary port forwarding; use an agreed reachable relay instead. Do not assume that switching on hosting opens your router or firewall for you.

If the maker leaves or closes the game, the relay hosted by that game stops. Tell your friends before ending the session.

## Run a standalone relay

The playtest includes `scripts/coop_relay.py`, a small Python 3 program using the standard library. Run the script from the same agreed co-op source revision as the games, on a machine the players can reach:

```sh
python -I scripts/coop_relay.py --port 24680
```

Each player enters that machine's address and port in **Relay**. The same firewall and network reachability requirements apply. No game copy or save is needed on the relay machine.

Use a source checkout that includes multiplayer support and matches your agreed test build. For operator options and limits, use the [relay reference](https://git.magicbean.dev/mooki/Longshot/src/commit/2574634645ea0d7380171dd53c7ca6e410a9f7d8/docs/coop.md#running-a-relay). This guide does not supply a public server address or ask you to open a public relay.

## Optional direct connections

Leave **Direct connections** off for your first session. The control is moving under an Advanced heading, so its exact position may differ in your build.

- **Off:** messages use the relay.
- **Try direct (probe):** checks whether a direct path is possible while messages still use the relay.
- **Direct (on):** uses a proven direct path where available; the relay carries messages while connecting and if that path fails.

Enabling direct checks shares network addresses, including LAN, VPN and public addresses, with accepted friends. Review the warning before enabling it. A result that stays on **relay** is a working fallback, not a reason to disable your firewall.

## If you cannot connect

| What you see | What to check |
|---|---|
| No relay configured | Enter the agreed relay address, or configure hosting before making a room. |
| Connecting without a reply | Check the address and port, that the host is running, and that the network permits the UDP connection. |
| Room not found | Check the secret and confirm both players use the same relay. |
| Builds do not match, or acceptance is unavailable | Compare exact test builds with your partner and use the same agreed build. Older builds may not explain the mismatch clearly. |
| Connected, but no friend's character | Be in the same map; check matching builds, acceptance and Friend information permissions. |
| Temporary copy refused | Read the reason and stop. Do not continue on normal saves by accident. |

A room at its capacity cannot take another player. If the relay restarts or the room closes, check with the maker before reconnecting. Exact error wording is still changing; the Co-op status explains the current refusal.

## Report a problem

Record both players' exact Longshot builds, operating systems, whether you used temporary copies, and whether the connection used a home network, the internet, a relay or a direct path. Include what each player did and what each saw.

Keep `logs/longshot_log.txt` and the rotated logs from both sides: Copy and Return restart the game, so the relevant messages may be in an earlier log. Review logs before posting and remove private addresses or other personal details. Never attach room secrets, saves, `coop-keys`, game files or a whole user folder.

Use [Report a problem](../reporting-and-contributing.md) for an individual bug, or post an agreed playtest result on [the playtest PR](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/68). Do not include a screenshot with the room secret revealed.

## Nightly feedback

Check [the multiplayer PR](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/68) to confirm which build to test: a Nightly label alone does not mean it includes multiplayer support. When testing an agreed Nightly, include its full version or tag and commit from **both players**, alongside the details in [Report a problem](#report-a-problem).

Tell us what worked as well as what failed: making and joining the room, seeing your friend, chat, and returning to normal saves. Say whether you used temporary copies and which connection setup you used. If something worked in an earlier build, include that exact version and the steps that now give a different result; say when you have not compared them.

File an individual bug through [Report a problem](../reporting-and-contributing.md), or share a session summary on [the multiplayer PR](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/68). Review logs and pictures before attaching them, and keep room secrets, saves and private addresses out of your feedback.
