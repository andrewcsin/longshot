# Turning actors off in an area

To find out whether a crash, a stall or a cost goes away without one kind of actor, or to keep the crowds out of a scripted run, the
actors a map's layout places can be left out when the layout loads. The Debug tab's **Actors in this area** page does it from the menu
([the settings page](../../user/graphics-and-controls.md#every-setting), the Debug tools paragraph); a test run does it from the start with a switch,
or while it plays with a line in the live input file (`HOS_INPUT_LIVE`, [developing](../developing.md#scripted-input)).

| Switch or line | What it does |
|---|---|
| `HOS_OOT_ACTORS_OFF=<area>:<pattern>[!],...` | Rules from the start of the run: each item turns the kinds that match the pattern off in the area. The area is a map's name (`Market_Child`, as the log's `map:` line shows it), the pattern a kind's name or a family (`Animal_Cucco_*`), both with `*` and `?`, case apart; the area `*` is every area. A trailing `!` forces the rule over the entries the layout ties to an event or a door (below). Read once, when the first layout is read; a bad item is named in the log and skipped |
| `!actors off <area> <pattern> [force]` | The same, from the live input file. `here` (or `.`) is the area the game is in. A pattern that could only match kinds that are never offered is refused with the reason |
| `!actors on <area> <pattern>` | Puts the matching kinds back on: the last rule that matches a kind decides, so a family can be on inside an area that is all off |
| `!actors clear [<area>]` | Takes the rules away (those of the area, of every area for no argument) |
| `!actors list [<area>]` | Logs the area's counts (its families, placed, never offered, tied, left out at the last load) and the rules that reach it |
| `!actors reload` | Loads the area again, Link at its entrance: the Teleport page's map change to the same map, for an area that is a Teleport destination, so a rule applies at once |

Rules apply at the area's **next load** (the Teleport list or Switch age, `!actors reload`, or walking out and back in); a layout already
loaded is not changed. They last until the game closes (the page's switches only while Debug tools is on; those from the line or the
switch always). They leave the save, `longshot_options.ini` and a co-op room alone: an actor left out is not created, so nothing of it
is saved or sent.

What is left out is an *entry of the layout* when the game registers it, so the actor is never made: it costs no update, no drawing and
no physics, and nothing runs to a half state. Two things keep a rule from breaking the game:

- **Never offered.** Only people (`Npc_`), animals (`Animal_`, `EnvironmentalAnimal_`), enemies (`Enemy_`), breakable objects and
  plants (`Obj_Pot`, `Obj_BrokenBox`, `Obj_Plant_`) and effect locators (`EftLoc_`) are offered, and of those never a kind whose name
  says a door, gate, shutter, lock, chest, switch, event, cutscene, warp, entrance, anchor, area, shop, boss, the owl or the player
  (`host/oot_actor_filter.h`, `oaf_refusal`). A rule for them does nothing, `force` or not.
- **Tied entries stay.** The layout is read once more when it begins to be registered (`host/oot_actor_ties.h`): an entry that an event
  actor, or a link whose type names an event, points at, or that is linked to or from a door, is kept whatever the rule says, unless the
  rule is forced (`force`, a trailing `!`).
- **A group's leader and an event group's people stay, forced or not.** The Static layout's `AiGroups` (a logic module and the actors it
  works with) are read with the ties, for two cases. (1) The first reference of a group that has another person or animal among its
  references leads it (Castle Town's street vendor `Npc_Hylia_035_Child` leads its customers) and is kept whatever the rule says,
  `force` included: leaving that one actor out stopped the Castle Town load for good (black screen, the game running one frame in
  many seconds). (2) When a group also names an event actor (`EventRequestActor`), every person and animal of the group is tied to
  that event: Castle Town's guards `Npc_Hylia_Soldier_005_Child`, `_006_` and `_008_` each sit in a group with two event actors and
  an area, and leaving them out froze the game's logic about a minute into play, when Link walked past that area (the screen stands
  still, one game frame takes seconds). In the game the customers of the two street vendors, the cucco, the people in no group,
  Malon and Talon, and a guard whose group has no event did not stop anything (one run each, Castle Town, `Market_Child`). Both rules
  are read from those cases: other areas were not tried, and they keep more than they have to (the leaders are 154 actors in 46 of the
  game's areas; the event groups tie people in every area that has guards or a scripted crowd).

The log says what happened: `actors: reading the Static layout of <area>: <n> entries, <n> links`, `actors: <area>: left out <kind>` the first
time each kind is left out in a layout, and a line a second after a load has finished (`actors: <area>: <n> families, <n> placed, <n> never
offered, <n> tied, <n> left out (load <n>)`). A layout that cannot be read whole, or whose entries do not match its file, is counted and left
alone, and the log says so. Not covered: actors the game makes while it plays (events, shots, the field's enemy spawners). What leaving
out the other members of a group does was only tried in Castle Town (the people, the cucco, the soldiers and Malon and Talon, each left
out there without a stall), not in other areas.
