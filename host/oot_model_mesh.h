/* (longshot) The geometry of one shape of a model file, for the map editor: host/oot_model.h reads the facts of a model (shapes with
   their boxes, materials, the skeleton); this reads the vertex and index data of a shape beside it, so that a person can point at a
   single surface (a window pane, a lantern's glass) and not at a whole object. The format, and what was settled on the game's own
   files, is in docs/map-data.md, "The model's vertex and index data".

   A mesh is a copy: positions as float triples in the model's space, and the triangles as 32-bit indices into them (triangle lists:
   the files hold nothing else). Only the vertices the level of detail's triangles use are kept, in the order of their first use.
   Every offset and count of the file is checked against its size: a short, cut or lying file gives a failure with its reason and
   nothing held, never a read past its end. The functions are for one thread (a worker's), like host/oot_model.h's. */
#pragma once
#include "oot_model.h"
#include <stddef.h>
#include <stdint.h>

typedef struct {
    float *pos;                   /* vertex_count x 3: the model's space (see below) */
    uint32_t *tri;                /* tri_count x 3 indices into pos */
    uint32_t vertex_count, tri_count;
    int lod;                      /* the level of detail returned: 0 is the finest */
    int lod_count;                /* the levels the shape has */
    int pose;                     /* MODEL_MESH_*: how the positions were put into the model's space */
    float bmin[3], bmax[3];       /* the bounds of pos (the model's space) */
    float local_min[3], local_max[3];   /* the bounds of the positions as the file stores them (what the shape's own box describes) */
    uint32_t format;              /* the position format the file stores (channels << 8 | type), or MODEL_MESH_FORMAT_MESHLET */
    int reason;                   /* MODEL_MESH_*: why the load failed (the mesh is then all zero but this), or MODEL_MESH_SMOOTH_REST on a mesh that is given with a caveat; 0 none */
    uint64_t bytes;               /* what this mesh holds (the cache's measure) */
} ModelMesh;

/* The reasons a mesh is refused (or given with a caveat), a small fixed set; model_mesh_reason_text gives each one's sentence for a person */
#define MODEL_MESH_OK 0
#define MODEL_MESH_NO_FILE 1      /* the model file is not there, not a zstd frame of the model dictionary, or not a model */
#define MODEL_MESH_NO_SHAPE 2     /* the shape number is not the model's */
#define MODEL_MESH_NO_GEOMETRY 3  /* the shape has no levels of detail */
#define MODEL_MESH_FORMAT 4       /* a primitive type, index format, position format or buffer layout that is not read */
#define MODEL_MESH_MESHLET 5      /* a meshlet shape whose buffer does not parse as described: not decoded */
#define MODEL_MESH_DAMAGED 6      /* an offset, count or size that does not fit the file, or a number that is not finite */
#define MODEL_MESH_SMOOTH_REST 7  /* not a refusal: the mesh is given, and it is the bind pose of a smooth-skinned shape (animated characters move away from it) */
const char *model_mesh_reason_text(int reason);
#define MODEL_MESH_FORMAT_MESHLET 0x4D4C   /* ModelMesh.format of a meshlet shape's positions */

/* How the positions got into the model's space */
#define MODEL_MESH_BONE 0         /* the shape hangs on one bone and is not skinned: the bone's rest pose was applied (the stored positions are the bone's) */
#define MODEL_MESH_RIGID 1        /* one influence: the stored positions are in the model's space already */
#define MODEL_MESH_SMOOTH 2       /* more than one: as stored, which is the model's space at rest as far as the files show (docs/map-data.md says what is not settled) */

/* The mesh of a shape of Model/<project>.<model>.bfres.zs (the file layer's mods first). lod 0 is the finest; a coarser one that
   the shape does not have gives the nearest that exists (the coarsest) and says which in mesh->lod; a negative lod is 0. A meshlet
   shape whose buffer does not parse as described (docs/map-data.md: meshlets), a primitive type that is not a triangle list, a position format not known, a second
   vertex buffer and a shape with no levels are refused with the reason in why (cap bytes) and mesh->reason. 1 for success, 0 for failure (the mesh is then all zero) */
int model_mesh_load(const char *project, const char *model, int shape_index, int lod, ModelMesh *mesh, char *why, size_t cap);
/* The same for a model file already decoded (d, n bytes) and its facts read from the same bytes (model_load_bytes(d, n ...)) */
int model_mesh_from_bytes(const uint8_t *d, size_t n, const ModelFile *facts, int shape_index, int lod, ModelMesh *mesh, char *why, size_t cap);
void model_mesh_free(ModelMesh *mesh);   /* safe on a zero mesh, and on one already freed */
/* The position formats this reads, as the file's own codes (channels << 8 | type): one name for each, "" for one it does not read */
const char *model_mesh_format_name(uint32_t format);
/* Frees what loads share: the zstd dictionary of the model files (the next load reads it again) */
void model_mesh_cache_free(void);

/* ---- decimation: for drawing */

/* At most max_tris triangles of the mesh into out (3 indices each, room for max_tris): every k-th triangle, k = ceil(tri_count / max_tris),
   which keeps the mesh's spread and nothing of its look. The number written (all of them when the mesh has fewer) */
uint32_t model_mesh_decimate(const ModelMesh *mesh, uint32_t max_tris, uint32_t *out);

/* ---- connected pieces: the surfaces */

/* Triangles that share a vertex position are one piece. A position is shared when another vertex is within MODEL_PIECE_WELD of it
   (model units, along each axis): a vertex that is cut in two along a texture or a normal seam has the same position twice (to the
   bit in the files read), and so does not split a pane, while the weld is far below the smallest feature a person points at
   (a pane's thickness, a frame's width are centimetres: half a millimetre is a tenth of the finest of them) */
#define MODEL_PIECE_WELD 0.0005f

typedef struct {
    uint32_t first, count;        /* the piece's triangles: order[first .. first + count - 1], ascending */
    float area;                   /* the sum of the triangles' areas */
    float centre[3];              /* the area-weighted centre of the triangles (the vertices' mean when the area is 0) */
    float normal[3];              /* the sum of the triangles' normals, each as long as its area (so area-weighted); not unit: model_piece_unit_normal */
    float bmin[3], bmax[3];
} ModelPiece;

typedef struct {
    int count;
    ModelPiece *piece;            /* count entries, in a fixed order: by the centre rounded to millimetres (x, then y, then z), then by the triangle count, then by the area */
    uint32_t *order;              /* the mesh's triangle numbers, piece after piece */
    int32_t *piece_of_tri;        /* tri_count entries: the piece of each triangle */
    uint32_t tri_count;
} ModelPieces;

/* The pieces of a mesh; 1 for success (a mesh with no triangle has none). The same mesh gives the same pieces and the same numbering on every machine */
int model_mesh_pieces(const ModelMesh *mesh, ModelPieces *out);
void model_pieces_free(ModelPieces *p);
/* The piece's normal as a unit vector (the area-weighted normal's direction; 0 0 0 when the triangles cancel) */
void model_piece_unit_normal(const ModelPiece *piece, float out[3]);
/* A piece's area in the WORLD under the placement xf (3x4, row by row; NULL = identity): every triangle's area after scale and mirroring, not the model's own (ModelPiece.area) */
float model_piece_placed_area(const ModelMesh *mesh, const ModelPieces *pieces, int piece, const float *xf);
/* A model-space normal under the placement, unit: by the cofactor matrix of the 3x3 (the inverse transpose, up to a factor), which a non-uniform scale needs; xf NULL = as is */
void model_placed_normal(const float *xf, const float n[3], float out[3]);

/* A name a saved file can hold for a piece: its centre in millimetres and its triangle count. Written as "x,y,z:n" ("-12,3400,56:48") */
typedef struct {
    int32_t mm[3];
    uint32_t tris;
} ModelPieceName;

void model_piece_name(const ModelPieces *p, int piece, ModelPieceName *out);
int model_piece_name_text(const ModelPieceName *name, char *buf, size_t cap);   /* the text; 0 when it does not fit */
int model_piece_name_parse(const char *text, ModelPieceName *out);              /* 1 when the text is a name */
#define MODEL_PIECE_MISSING 0
#define MODEL_PIECE_EXACT 1       /* the same centre (to the millimetre) and the same triangle count */
#define MODEL_PIECE_NEAR 2        /* the same triangle count and the nearest centre within tolerance (model units) */
/* The piece a name stands for: exact first, else the nearest centre within tolerance among the pieces with the same triangle count, else
   missing (*index is then -1). Use it after a reload; a changed mesh gives missing */
int model_piece_find(const ModelPieces *p, const ModelPieceName *name, float tolerance, int *index);

/* ---- picking: a ray, a point */

typedef struct {
    float t;                      /* ray: the distance along the direction given (a unit direction gives a distance); nearest: the distance from the point */
    uint32_t tri;                 /* the triangle (the mesh's number) */
    int piece;                    /* its piece when pieces were given, else -1 */
    float point[3];               /* the hit, or the nearest point, in the space the ray or the point was given in */
} ModelMeshHit;

/* Ray against the mesh placed by xf (a 3x4 matrix, row by row: the model's space to the ray's space; NULL is the identity). The nearest
   hit with t >= 0, back faces counted (a pane is seen from both sides). 1 on a hit; 0 on none or when xf cannot be inverted */
int model_mesh_ray(const ModelMesh *mesh, const ModelPieces *pieces, const float *xf, const float origin[3], const float dir[3], ModelMeshHit *hit);
/* The triangle nearest to a point (in the space xf leads to) when it is within tolerance of it, distances in that space */
int model_mesh_nearest(const ModelMesh *mesh, const ModelPieces *pieces, const float *xf, const float point[3], float tolerance, ModelMeshHit *hit);

/* ---- a cache of meshes with a byte cap */

typedef struct ModelMeshCache ModelMeshCache;
typedef struct {
    ModelMesh mesh;
    const ModelPieces *pieces;    /* NULL until model_mesh_cache_pieces made them */
} ModelMeshEntry;

/* cap_bytes: what the meshes (and their pieces) may hold together; the least recently used go first. An entry that alone is over the cap is kept until the next get. */
ModelMeshCache *model_mesh_cache_new(uint64_t cap_bytes);
void model_mesh_cache_free_all(ModelMeshCache *c);
/* The entry for a shape (lod as in model_mesh_load; the cache is keyed by the lod asked for, so asking for the same lod again is the hit).
   NULL with the reason in why when it cannot be had. The pointer is good until the next get on this cache */
const ModelMeshEntry *model_mesh_cache_get(ModelMeshCache *c, const char *project, const char *model, int shape_index, int lod, char *why, size_t cap);
/* The pieces of an entry got from this cache (made on first use, kept with it); NULL when it fails */
const ModelPieces *model_mesh_cache_pieces(ModelMeshCache *c, const ModelMeshEntry *e);
/* MODEL_MESH_* of the last get that returned NULL (MODEL_MESH_OK after one that succeeded or a hit) */
int model_mesh_cache_reason(const ModelMeshCache *c);
uint64_t model_mesh_cache_bytes(const ModelMeshCache *c);
int model_mesh_cache_count(const ModelMeshCache *c);

/* ---- a model's surfaces as a tree: sub-objects by the shapes' names

   A shape's name is "<node>__<material name>" in 23,389 of the game's 23,418 shapes: the node is the modelling tool's node (the artist's
   sub-object) the surface was cut from, so shapes with the same node are the materials of one sub-object (a pane and its frame).
   docs/map-data.md, "Surfaces as a tree", has the numbers. These are pure: names in, groups out. */
#define MODEL_NODE_NONE 0         /* the name is the material's own name: no node */
#define MODEL_NODE_CLEAN 1        /* "<node>__<material>": the node is what stands before the double underscore and the material's name */
#define MODEL_NODE_WHOLE 2        /* the name does not end in "__<material>": the whole name is the node */
/* Splits a shape's name by its material's name into node (written to node, cap bytes, cut to fit); returns MODEL_NODE_* */
int model_shape_node(const char *shape_name, const char *material_name, char *node, size_t cap);
/* 1 when a node name is the modelling tool's own default and says nothing to a person: empty, only default words and digits
   (polySurface12, pCube3, group7_group5_pPlane2, Mesh_4, ModelParts9, LoadGeo2_1, Displaced_Model_3, low1), or machine-made (owl_geometry_*, *generator*, *maker*) */
int model_node_is_generic(const char *node);

typedef struct {
    char *node;                   /* the sub-object's name ("" for none) */
    int generic;                  /* model_node_is_generic(node) */
    int count;                    /* its shapes */
    int *shape;                   /* their numbers in the model, ascending */
} ModelNodeGroup;

typedef struct {
    int count;
    ModelNodeGroup *group;        /* sorted by node name (byte order), so the order is the same whatever order the file lists its shapes in */
    int meaningful;               /* how many groups have a node name that is not generic */
} ModelNodeGroups;

/* The grouping of n shapes given by their names and their materials' names (a NULL material name is ""). 1 on success */
int model_node_groups(const char *const *shape_names, const char *const *material_names, int n, ModelNodeGroups *out);
/* The same for a model's shapes (host/oot_model.h) */
int model_node_groups_of(const ModelFile *facts, ModelNodeGroups *out);
void model_node_groups_free(ModelNodeGroups *g);
