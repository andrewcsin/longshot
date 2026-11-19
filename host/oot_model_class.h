/* (longshot) What a material and a placed object are, as far as the game's data says, for the map editor's filters (docs/map-data.md,
   "Filtering: what the data can tell"). Pure and deterministic: a material's own facts (host/oot_model.h) or an actor's name give one
   class of a fixed set. A class is only as sure as its rule: each rule says what it rests on, a flag the file carries or a naming guess. */
#pragma once
#include "oot_model.h"

/* A material, by the first rule that holds (in this order) */
#define MODEL_MAT_SHADOW_ONLY 0   /* the render info says it is drawn into the shadow maps only: gsys_dynamic_depth_shadow_only or gsys_static_depth_shadow_only is 1 (a flag) */
#define MODEL_MAT_CAPTURE_ONLY 1  /* gsys_cube_map_only is 1: drawn only when the environment map is captured, not in the view (a flag, named so) */
#define MODEL_MAT_SPECIAL 2       /* a shader archive other than "Model": terrain, foliage, scene material (a flag) */
#define MODEL_MAT_WATER 3         /* the option o_water_type or o_water_volume is set, or gsys_pass is "xlu_water" (flags) */
#define MODEL_MAT_DECAL 4         /* gsys_pass is "seal": drawn on top of a surface it is stuck to (a flag; the names agree: crack, wrinkle, trim seal, decal) */
#define MODEL_MAT_TRANSLUCENT 5   /* the model reader's blend class: blended */
#define MODEL_MAT_CUTOUT 6        /* alpha tested */
#define MODEL_MAT_SOLID 7
#define MODEL_MAT_CLASS_COUNT 8
int model_material_class(const ModelMaterial *m);
/* 1 when the material carries the model's own emission facts (an emission sampler, or ns_enable_emission): an orthogonal property, not a class */
int model_material_is_emissive(const ModelMaterial *m);
const char *model_material_class_name(int cls);   /* "shadow-only", "capture-only", "special", "water", "decal", "translucent", "cutout", "solid"; "" beyond */

/* A placed object, by its actor name and whether its model exists with a shape to draw: the first rule that holds. Names are the game's
   (Land_..., Obj_..., Enemy_..., AreaX, DestinationAnchor): the rules are naming guesses, which the actor list backs by counts but
   no flag confirms. */
#define MODEL_OBJ_SCENERY 0       /* has a model, name starts "Land_" */
#define MODEL_OBJ_ENEMY 1         /* has a model, name starts "Enemy_" */
#define MODEL_OBJ_CHARACTER 2     /* has a model, name starts Npc_, NPC_, Animal_, EnvironmentalAnimal_ or Scrub_ */
#define MODEL_OBJ_PROP 3          /* has a model, nothing above: objects, field objects, trees, items, shop boards */
#define MODEL_OBJ_EFFECT 4        /* no model, name starts EftLoc, Eftloc or EftLoci: an effect locator */
#define MODEL_OBJ_SOUND 5         /* no model, name contains Sound or Bgm (any case) */
#define MODEL_OBJ_CAMERA 6        /* no model, name contains Camera */
#define MODEL_OBJ_ANCHOR 7        /* no model, name contains Anchor, or starts StartPos */
#define MODEL_OBJ_EVENT 8         /* no model, name contains Event, Attention, InterestSpot or Request */
#define MODEL_OBJ_AREA 9          /* no model, name contains Area, AirWall, Volume, Forbid or Cull */
#define MODEL_OBJ_LOGIC 10        /* no model and none of the above (managers, spawners, notes) */
#define MODEL_OBJ_CLASS_COUNT 11
int model_object_class(const char *actor_name, int has_model);
const char *model_object_class_name(int cls);
/* 1 when objects of the class have surfaces a person can see (the classes drawn from a model) */
int model_object_class_is_drawn(int cls);
