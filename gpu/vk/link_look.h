// Link's colours (link_look.cpp): the colour the player chose for Link's tunic, and the renderer's side of it. A table of the game's own
// textures made by the builder from the player's files (look/recipes.txt in the game folder) names the textures of Link's tunic by the hash
// of their texels; when the renderer uploads one of them it lays a recoloured copy of the bytes over the guest's for that one upload
// (vk_texture.cpp), so the game's memory is never written. The recolour is daurosk's block recolour (coop_look_paint.h).
// tests/test_link_look_recipes.py, tests/test_link_look_seam.py, tests/test_link_look_paint.py
#pragma once
#include <cstdint>

namespace mkwvk::link_look {

/// The colour for "the game's own": no recipe applies, nothing is hashed, nothing is copied
constexpr int kGameColour = -1;

/// The tunic colour: kGameColour, or 0xRRGGBB. Any thread
int tunic();
/// Changes it (kGameColour or 0xRRGGBB; anything else is kGameColour). A change counts up generation(); the renderer makes the textures
/// of Link's tunic again at its next present. Any thread. Before the recipes are loaded (the menu reads the options file first) the
/// choice is kept and applies as soon as they are
void set_tunic(int rgb);
/// The recipe table was found and names at least one texture of the tunic. False: set_tunic changes nothing on screen (a game folder
/// the builder made before this feature, or a character mod's files); the Link's colours page says so
bool available();
/// Counts the changes of the choice (starts at 1)
uint32_t generation();

}  // namespace mkwvk::link_look
