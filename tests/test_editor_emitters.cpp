// A mark expanded into per-piece emitters (gpu/vk/vk_editor_emitters.h): one emitter per connected piece on each object, with its own centre, normal and area; the most specific mark
// wins; a disabled specific mark cuts a piece out of a wider one; tiny pieces are counted but flagged out of the drawing.
#include "../gpu/vk/vk_editor_emitters.h"

#include <cstdio>

#define CHECK(name, cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_emitters;

static Surface surf(uint64_t object, const char* actor, const char* material, const char* shape, int slot, const char* piece, float x, float y, float z, float area = 1.0f) {
    Surface s;
    s.object = object, s.actor = actor, s.material = material, s.shape = shape, s.shape_slot = slot, s.piece = piece;
    s.centre[0] = x, s.centre[1] = y, s.centre[2] = z, s.normal[0] = 0, s.normal[1] = 0, s.normal[2] = 1, s.area = area;
    return s;
}

int main() {
    // three lanterns (objects 1, 2, 3 of the actor Lantern), each with its glass in four pieces
    std::vector<Surface> world;
    for (uint64_t o = 1; o <= 3; o++)
        for (int p = 0; p < 4; p++) {
            char name[32];
            std::snprintf(name, sizeof name, "%d,%d,0:%d", (int)o * 100, p * 10, 12 + p);
            world.push_back(surf(o, "Lantern", "Glass", "glass_A", 0, name, (float)(o * 10), (float)p, 5.0f));
        }
    world.push_back(surf(1, "Lantern", "Frame", "frame_A", 1, "0,0,0:50", 10, 0, 5));   // another material: never covered by a Glass mark
    world.push_back(surf(9, "Barrel", "Glass", "glass_B", 0, "9,9,9:7", 0, 0, 0));    // another actor with the same material name

    // a kind-level mark: twelve emitters, each with its own centre; nothing for the frame or the barrel
    Mark kind;
    kind.actor = "Lantern", kind.material = "Glass";
    Expansion e = expand({kind}, world);
    CHECK("kind: twelve emitters", e.emitters.size() == 12 && e.pieces_of[0] == 12);
    bool own_centres = true;
    for (size_t i = 0; i < e.emitters.size(); i++)
        for (size_t j = i + 1; j < e.emitters.size(); j++)
            own_centres &= !(e.emitters[i].surface.centre[0] == e.emitters[j].surface.centre[0] && e.emitters[i].surface.centre[1] == e.emitters[j].surface.centre[1]);
    CHECK("kind: every piece its own centre, never a union", own_centres);
    CHECK("kind: the emitter keeps its piece's normal and area", e.emitters[0].surface.normal[2] == 1 && e.emitters[0].surface.area == 1.0f && e.emitters[0].scope == kKind);
    // an object-level mark covers that object's glass only
    Mark material;
    material.object = 2, material.material = "Glass";
    e = expand({material}, world);
    CHECK("material on one object: four emitters, all on it", e.emitters.size() == 4 && e.emitters[0].surface.object == 2 && e.emitters[3].surface.object == 2);
    // a shape-level and a piece-level mark
    Mark shape;
    shape.object = 3, shape.material = "Glass", shape.shape = "glass_A";
    e = expand({shape}, world);
    CHECK("shape: four", e.emitters.size() == 4 && e.emitters[0].scope == kShape);
    Mark piece;
    piece.object = 3, piece.material = "Glass", piece.piece = world[8].piece;
    e = expand({piece}, world);
    CHECK("piece: one", e.emitters.size() == 1 && e.emitters[0].surface.piece == world[8].piece && e.emitters[0].scope == kPiece);
    // the same piece name on another object is not covered by an object's piece mark
    CHECK("piece mark is for its object", e.emitters[0].surface.object == 3);

    // the most specific wins: kind + material(2) + shape(3) + piece
    std::vector<Mark> all = {kind, material, shape, piece};
    all[0].strength = 1, all[1].strength = 2, all[2].strength = 3, all[3].strength = 4;
    CHECK("winner: piece over shape", winning_mark(all, world[8]) == 3);
    CHECK("winner: shape over kind", winning_mark(all, world[9]) == 2);
    CHECK("winner: material over kind", winning_mark(all, world[4]) == 1);
    CHECK("winner: the kind for the first lantern", winning_mark(all, world[0]) == 0);
    CHECK("winner: none for the frame", winning_mark(all, world[12]) == -1 && winning_mark(all, world[13]) == -1);
    e = expand(all, world);
    CHECK("all four: twelve emitters, each decided once", e.emitters.size() == 12 && e.pieces_of[0] + e.pieces_of[1] + e.pieces_of[2] + e.pieces_of[3] == 12 && e.pieces_of[3] == 1 && e.pieces_of[2] == 3 && e.pieces_of[1] == 4 && e.pieces_of[0] == 4);

    // a disabled specific mark cuts one pane out of the kind's
    Mark cut = piece;
    cut.enabled = false;
    e = expand({kind, cut}, world);
    CHECK("cut: eleven emitters, one excluded", e.emitters.size() == 11 && e.excluded == 1 && e.pieces_of[1] == 1);
    bool cut_gone = true;
    for (const Emitter& em : e.emitters) cut_gone &= em.surface.piece != cut.piece || em.surface.object != 3;
    CHECK("cut: that piece is not among them", cut_gone);
    // a disabled mark with nothing wider is just off, not counted as an exclusion
    e = expand({cut}, world);
    CHECK("a disabled mark alone: no emitters, no exclusion", e.emitters.empty() && e.excluded == 0);
    // a disabled kind mark with an enabled piece mark: only that piece casts
    Mark off = kind;
    off.enabled = false;
    e = expand({off, piece}, world);
    CHECK("off kind, on piece: one", e.emitters.size() == 1);

    // tiny pieces are counted but not drawn
    std::vector<Surface> small = world;
    small[0].area = 0.0001f, small[1].area = 0.001f;
    e = expand({kind}, small);
    CHECK("tiny: still twelve, two not drawn", e.emitters.size() == 12 && e.tiny == 2 && !e.emitters[0].draw && !e.emitters[1].draw && e.emitters[2].draw);

    // the scope in words, and the scope of each form
    CHECK("scopes", scope_of(kind) == kKind && scope_of(material) == kMaterial && scope_of(shape) == kShape && scope_of(piece) == kPiece);
    CHECK("words", scope_words(piece) == "this piece" && scope_words(kind) == "every object of this kind" && scope_words(material) == "this material on this object");
    std::printf("PASS: marks expand to per-piece emitters\n");
    return 0;
}
