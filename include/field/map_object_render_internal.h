#ifndef POKEHEARTGOLD_FIELD_MAP_OBJECT_RENDER_INTERNAL_H
#define POKEHEARTGOLD_FIELD_MAP_OBJECT_RENDER_INTERNAL_H

#include "global.h"

#include "field/map_object_render.h"
#include "field/resource_bank.h"

#include "billboard_internal.h"
#include "gf_3d_loader.h"
#include "map_object.h"

// Free entry of the model and sequence id lists, end of the billboard model and sequence NARC member tables
#define BILLBOARD_ID_NONE 0xFF

// The id lists hold the resident ids first (loaded at init, kept) and the dynamic ids after them (loaded on
// demand, released when no map object uses them any more). Free entries are BILLBOARD_ID_NONE (models, sequences)
// or MAP_OBJECT_GFX_ID_INVALID (textures, by sprite id).
#ifdef PLATFORM_PC // more, for the sprites of the other players and their Pokemon
#define MAP_OBJECT_RENDER_MODELS    12
#define MAP_OBJECT_RENDER_SEQUENCES 12
#define MAP_OBJECT_RENDER_TEXTURES  44
#else
#define MAP_OBJECT_RENDER_MODELS    8
#define MAP_OBJECT_RENDER_SEQUENCES 8
#define MAP_OBJECT_RENDER_TEXTURES  32
#endif

struct MapObjectRender {
    u32 unused00;
    u32 objectCount;
    u32 residentModelCount;
    u32 dynamicModelCount;
    u32 residentSequenceCount;
    u32 dynamicSequenceCount;
    u32 residentTextureCount;
    u32 dynamicTextureCount;
    u32 modelIds[MAP_OBJECT_RENDER_MODELS];
    u32 sequenceIds[MAP_OBJECT_RENDER_SEQUENCES];
    u32 textureIds[MAP_OBJECT_RENDER_TEXTURES];
    Billboard *billboards;
    BillboardResource *resources;
    void *unk_E8;
    void *unk_EC;
    GF_3DGfxRawResMan *textures;
    struct BillboardResourceSlot *resourceSlots;
    ResourceBank *modelBank;
    ResourceBank *sequenceBank;
    struct MapObjectRenderQueue *queue;
    MapObjectManager *manager;
};

BOOL MapObjectRender_GetBillboardResource(MapObjectManager *manager, u32 spriteId, BillboardResource *dest);

extern const u32 gResidentBillboardModelIds[];
extern const u32 gResidentBillboardSequenceIds[];

#endif // POKEHEARTGOLD_FIELD_MAP_OBJECT_RENDER_INTERNAL_H
