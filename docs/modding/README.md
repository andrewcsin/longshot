# Modding Longshot

> **Script mods are a preview (API 0.x) and do not run in the game yet.** File mods do.

Two kinds of mod, at two stages:

| Kind | State | Read |
|---|---|---|
| **File mods**: folders whose `romfs` replaces or adds the game's files (textures, models, text, sounds) | Work today | [Using mods](../using-mods.md) (players), [the file contract](../mods.md) (authors) |
| **Script mods**: JavaScript or TypeScript that reads the game and reacts to it, through the `longshot` API and with the player's permission | Preview: the API, its types and a fake game to test against exist; the game does not run scripts yet | [The author's guide](scripting.md) |

For script mod authors:

- [The author's guide](scripting.md): getting started, testing with the fake game, the API with worked examples,
  permissions, and when your code runs.
- [The reference](reference.md): every namespace, function, event and type. Generated from the API's schema.
- [Permissions](permissions.md): what each permission tells the player, and what needs it. Generated too.
- [The example mods](examples.md): five mods with their tests, from [`heart-log`](../../modapi/examples/heart-log),
  a complete small mod, to a library with a mod that depends on it, and a test mod that breaks every rule.

For people working on Longshot itself: [The API schema](api-schema.md) explains how the API is defined, what is
generated from it, and where the next namespaces go. The design is the wiki's
[Modding API Spec](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Spec), and the order of work its
[Plan](https://git.magicbean.dev/MagicBeanDev/Longshot/wiki/Modding-API-Plan).
