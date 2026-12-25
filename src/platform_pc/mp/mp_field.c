/*
 * mp_field.c - see mp_field.h.
 *
 * Sending: a position goes out each time our player starts a step, turns or
 * changes look, with the movement command of the step.
 *
 * Showing: a remote player's figure repeats those steps in order with the same
 * commands, so it walks, runs, cycles and jumps ledges as in their game. It
 * starts JITTER frames late to hide the uneven arrival of the network, hurries
 * when it falls behind and is put directly in place when that is not enough.
 * The Pokemon walks to the tiles its trainer leaves, as in the game itself.
 *
 * Figures are only created, moved and removed while our own player is free to
 * move: no script, menu, battle or map change is running. Meanwhile what the
 * others do is queued. No object pointer is kept from one frame to the next,
 * since the game deletes and rebuilds its objects on its own.
 *
 * Lifecycle rules (map border, talking, saving, following the real path) learnt
 * from MultiMon's pc_ghost.c, https://github.com/Heyitstyler/MultiMon (MIT,
 * Copyright (c) 2026 Heyitstyler).
 *
 * Test hook: PHG_TEST_MP_LOG=1 logs our steps and those of the figures.
 */
#include "global.h"

#include "constants/field/map_load.h"
#include "constants/global_fieldmap.h"
#include "constants/maps.h"
#include "constants/movements.h"
#include "constants/species.h"

#include "field/map_object_models.h"
#include "field/map_object_render.h"

#include "field_surf_mount.h"
#include "field_system.h"
#include "follow_mon.h"
#include "map_header.h"
#include "map_object.h"
#include "map_object_movement_commands.h"
#include "map_object_movement_utilities.h"
#include "player_avatar.h"

#include "mp_client.h"
#include "mp_field.h"
#include "mp_link.h"
#include "platform_pc.h"

#include <stdlib.h>
#include <string.h>

#define JITTER     5    /* frames a figure waits before its first step */
#define QUEUE      64
#define TOO_LATE   24   /* steps behind: go directly to the latest position */
#define TRAIL      8
#define SHOW_TILES 14   /* a figure appears this close to our player... */
#define HIDE_TILES 18   /* ...and goes away this far (the terrain is loaded) */
#define RECREATE   4    /* frames between removing a figure and creating it: its
                           effects (surf mount, shadow) notice that it is gone */

/* Movement commands come in fours, one per direction (DIR_NORTH..DIR_EAST). */
#define MOVE_WALK_SLOWER 4
#define MOVE_WALK        12
#define MOVE_FAST        16   /* 4 frames per tile */
#define MOVE_FASTER      20   /* 2 frames per tile */
#define MOVE_JUMP_NEAR   52   /* one tile */
#define MOVE_JUMP_LEDGE  56   /* two tiles */
#define MOVE_RUN         88   /* 4 frames per tile, running */

typedef struct {
    u16 x, z;
    u8 move;
} TrailStep;

typedef struct {
    u32 serial;               /* mp_client_players: who this is about */
    MpPosition queue[QUEUE];  /* heard, not shown yet */
    int first, count;
    MpPosition at;            /* the last one shown */
    BOOL known;               /* `at` holds something */
    int idle;                 /* frames without a step */
    int hold;                 /* frames left before starting to walk */
    int wait, monWait;        /* frames before creating the objects again */
    u32 monSprite;
    TrailStep trail[TRAIL];   /* tiles for the Pokemon to walk to */
    int trailCount;
} Remote;

static Remote sRemote[MP_CLIENT_PLAYERS];
static MpPosition sSent;

static BOOL Logging(void) {
    static int on = -1;
    if (on < 0) {
        on = getenv("PHG_TEST_MP_LOG") != NULL;
    }
    return on;
}

/* ------------------------------------------------------------ our player */

static BOOL SameStep(const MpPosition *a, const MpPosition *b) {
    return a->map == b->map && a->x == b->x && a->z == b->z && a->dir == b->dir && a->gender == b->gender
        && a->state == b->state && a->monSpecies == b->monSpecies && a->monForm == b->monForm
        && a->monGender == b->monGender && a->monShiny == b->monShiny;
}

static void ReadOwnPosition(FieldSystem *fieldSystem, MpPosition *p) {
    LocalMapObject *player = PlayerAvatar_GetMapObject(fieldSystem->playerAvatar);
    LocalMapObject *mon = FollowMon_GetMapObject(fieldSystem);
    memset(p, 0, sizeof *p);
    p->map = fieldSystem->location->mapId;
    p->x = MapObject_GetXCoord(player);
    p->z = MapObject_GetZCoord(player);
    p->y = MapObject_GetPositionVectorYCoord(player);
    p->dir = MapObject_GetFacingDirection(player);
    p->move = MapObject_GetMovementCommand(player);
    p->gender = PlayerAvatar_GetGender(fieldSystem->playerAvatar);
    p->state = PlayerAvatar_GetState(fieldSystem->playerAvatar);
    if (mon != NULL && FollowMon_IsVisible(fieldSystem)) {
        p->monSpecies = fieldSystem->followMon.species;
        p->monForm = fieldSystem->followMon.form;
        p->monGender = fieldSystem->followMon.gender;
        p->monShiny = fieldSystem->followMon.shiny != 0;
        p->monX = MapObject_GetXCoord(mon);
        p->monZ = MapObject_GetZCoord(mon);
    }
}

/* ---------------------------------------------------------------- queue */

static const MpPosition *Queue_At(const Remote *r, int i) {
    return &r->queue[(r->first + i) % QUEUE];
}

static void Queue_Drop(Remote *r, int n) {
    r->first = (r->first + n) % QUEUE;
    r->count -= n;
}

static void Hear(Remote *r, int id) {
    MpPosition p;
    while (mp_client_next_position(id, &p)) {
        if (r->count == QUEUE) {
            Queue_Drop(r, 1);
        }
        r->queue[(r->first + r->count++) % QUEUE] = p;
    }
}

/* ----------------------------------------------------------- map objects */

static BOOL IsShownHere(FieldSystem *fieldSystem, const MpPosition *p, int tiles) {
    int map = fieldSystem->location->mapId;
    if (p->map >= MAP_ID_MAX) {
        return FALSE;
    }
    if (p->map != map && !(MapHeader_MapIsOnMainMatrix(p->map) && MapHeader_MapIsOnMainMatrix(map))) {
        return FALSE;
    }
    return abs(p->x - (int)PlayerAvatar_GetXCoord(fieldSystem->playerAvatar)) <= tiles
        && abs(p->z - (int)PlayerAvatar_GetZCoord(fieldSystem->playerAvatar)) <= tiles;
}

static u32 PlayerSprite(const MpPosition *p) {
    int state = p->state;
    if (state != PLAYER_STATE_CYCLING && state != PLAYER_STATE_SURFING && state != PLAYER_STATE_ROCKET) {
        state = PLAYER_STATE_WALKING;
    }
    return PlayerAvatar_GetSpriteByStateAndGender(state, p->gender);
}

static BOOL HasMon(const MpPosition *p) {
    return p->monSpecies > SPECIES_NONE && p->monSpecies <= NATIONAL_DEX_COUNT;
}

static int MonForm(const MpPosition *p) {   /* a form that exists: it is an index in the game's tables */
    return p->monForm <= OverworldModelLookupFormCount(p->monSpecies) ? p->monForm : 0;
}

static u32 MonSprite(const MpPosition *p) {
    return FollowMon_GetSpriteID(p->monSpecies, MonForm(p), p->monGender);
}

static fx32 MapObject_GetDrawOffsetY(LocalMapObject *object) {
    VecFx32 offset;
    MapObject_CopyDrawOffset(object, &offset);
    return offset.y;
}

static void Place(LocalMapObject *object, int x, int z, fx32 y, int dir) {
    VecFx32 position;
    SetPositionToTileCenter(x, z, &position);
    position.y = y;
    MapObject_SetPositionFromVectorAndDirection(object, &position, dir & 3);
}

static LocalMapObject *CreateObject(FieldSystem *fieldSystem, u32 id, u32 sprite, int x, int z, fx32 y, int dir) {
    LocalMapObject *object = MapObject_Create(fieldSystem->mapObjectManager, x, z, dir & 3, sprite, 0, MAP_NOTHING);
    if (object == NULL) {
        return NULL;   /* no room on this map: tried again later */
    }
    MapObject_SetID(object, id);
    MapObject_SetXRange(object, -1);
    MapObject_SetYRange(object, -1);
    /* As the game does for its own player: stays across map borders, always
     * drawn, uses the terrain height of its layer. */
    MapObject_SetFlagsBits(object, (MapObjectFlagBits)(MAPOBJECTFLAG_UNK13 | MAPOBJECTFLAG_KEEP | MAPOBJECTFLAG_UNK19));
    MapObject_ClearFlagsBits(object, (MapObjectFlagBits)(MAPOBJECTFLAG_UNK8 | MAPOBJECTFLAG_UNK7));
    MapObject_SetFlag29(object, TRUE);
    Place(object, x, z, y, dir);
    return object;
}

static void RemoveObjects(Remote *r, LocalMapObject *figure, LocalMapObject *mon) {
    if (figure != NULL) {
        MapObject_Remove(figure);
    }
    if (mon != NULL) {
        MapObject_Remove(mon);
    }
    r->wait = RECREATE;
    r->trailCount = 0;
    r->hold = 0;
    r->idle = 0;
}

static BOOL IsFree(LocalMapObject *object) {   /* not in the middle of a step */
    return MapObject_AreBitsSetForMovementScriptInit(object) && MapObject_ClearHeldMovementIfActive(object);
}

static int DirectionTo(int dx, int dz) {
    return dx > 0 ? DIR_EAST : dx < 0 ? DIR_WEST : dz > 0 ? DIR_SOUTH : DIR_NORTH;
}

/* The command for one tile at the speed of `move`, faster when `behind`. */
static int StepCommand(int move, int dir, int behind) {
    int base = move & ~3;
    BOOL walk = (base >= MOVE_WALK_SLOWER && base <= MOVE_FASTER) || (base >= 76 && base <= MOVE_RUN);
    if (base != MOVE_JUMP_LEDGE && base != MOVE_JUMP_NEAR) {
        if (!walk) {
            base = MOVE_WALK;
        }
        if (behind >= 3) {
            base = base <= MOVE_WALK && behind < 6 ? MOVE_FAST : MOVE_FASTER;
        }
    }
    return base + dir;
}

/* ---------------------------------------------------------- the Pokemon */

static void UpdateMon(FieldSystem *fieldSystem, Remote *r, int id, LocalMapObject *figure, LocalMapObject *mon) {
    const MpPosition *p = &r->at;
    BOOL wanted = HasMon(p);
    if (mon != NULL && (!wanted || r->monSprite != MonSprite(p) || (MapObject_GetParam(mon, 2) & 1) != p->monShiny)) {
        MapObject_Remove(mon);
        r->monWait = RECREATE;
        r->trailCount = 0;
        return;
    }
    if (r->monWait > 0) {
        r->monWait--;
        return;
    }
    if (!wanted) {
        r->trailCount = 0;
        return;
    }
    int fx = MapObject_GetXCoord(figure), fz = MapObject_GetZCoord(figure);
    fx32 y = MapObject_GetPositionVectorYCoord(figure);
    if (mon == NULL) {
        int x = p->monX, z = p->monZ;
        if (abs(x - fx) + abs(z - fz) > 2) {
            x = fx;
            z = fz;
        }
        r->monSprite = MonSprite(p);
        mon = CreateObject(fieldSystem, PC_REMOTE_MON_ID + id, r->monSprite, x, z, y, MapObject_GetFacingDirection(figure));
        if (mon != NULL) {
            MapObject_SetParam(mon, 0, 2);
            FollowMon_SetObjectParams(mon, p->monSpecies, MonForm(p), p->monShiny);
            FollowMonBillboard_ResetPalette(mon);   /* drawn before it was known to be shiny */
        }
        r->trailCount = 0;
        return;
    }
    if (!IsFree(mon)) {
        return;
    }
    while (r->trailCount > 0) {
        TrailStep step = r->trail[0];
        memmove(r->trail, r->trail + 1, sizeof r->trail[0] * --r->trailCount);
        int dx = step.x - (int)MapObject_GetXCoord(mon), dz = step.z - (int)MapObject_GetZCoord(mon);
        if (dx == 0 && dz == 0) {
            continue;
        }
        int length = abs(dx) + abs(dz), dir = DirectionTo(dx, dz);
        if ((dx != 0 && dz != 0) || length > 2) {
            Place(mon, step.x, step.z, y, dir);
        } else if (length == 2) {
            MapObject_SetHeldMovement(mon, MOVE_JUMP_LEDGE + dir);   /* the ledge its trainer jumped */
        } else {
            int base = step.move & ~3;
            if (base == MOVE_RUN) {
                base = MOVE_FAST;   /* same speed: only people have a running animation */
            } else if (base == MOVE_JUMP_LEDGE || base == MOVE_JUMP_NEAR) {
                base = MOVE_WALK;
            }
            MapObject_SetHeldMovement(mon, StepCommand(base, dir, r->trailCount + 1));
        }
        return;
    }
    if (r->idle > 60 && abs(p->monX - (int)MapObject_GetXCoord(mon)) + abs(p->monZ - (int)MapObject_GetZCoord(mon)) > 2
        && abs(p->monX - fx) + abs(p->monZ - fz) <= 2) {
        Place(mon, p->monX, p->monZ, y, p->dir);
    }
}

/* ----------------------------------------------------------- the player */

/* Shows the next positions; FALSE when the figure was removed. */
static BOOL UpdateFigure(FieldSystem *fieldSystem, Remote *r, int id, LocalMapObject *figure, LocalMapObject *mon) {
    if (!IsFree(figure)) {
        r->idle = 0;
        return TRUE;
    }
    if (r->count == 0) {
        r->idle++;
        if (r->idle > 2 && MapObject_GetFacingDirection(figure) != (r->at.dir & 3)) {
            MapObject_SetHeldMovement(figure, MOVEMENT_FACE_UP + (r->at.dir & 3));
        }
        return TRUE;
    }
    if (r->idle > 8) {
        r->hold = JITTER;
        r->idle = 0;
    }
    if (r->hold > 0 && --r->hold > 0) {
        return TRUE;
    }
    if (r->count > TOO_LATE) {
        Queue_Drop(r, r->count - 1);
    }
    while (r->count > 0) {
        MpPosition p = *Queue_At(r, 0);
        int behind = r->count;
        u32 sprite = PlayerSprite(&p), shown = PlayerSprite(&r->at);
        Queue_Drop(r, 1);
        r->at = p;
        if (!IsShownHere(fieldSystem, &p, HIDE_TILES)
            || (sprite != shown && (MapObject_GetDrawOffsetY(figure) != 0 || p.state == PLAYER_STATE_SURFING))) {
            RemoveObjects(r, figure, mon);   /* gone, or to be created again on its surf mount */
            return FALSE;
        }
        if (sprite != shown) {
            MapObject_ChangeBillboardSprite(figure, sprite);
        }
        int x = MapObject_GetXCoord(figure), z = MapObject_GetZCoord(figure);
        int dx = p.x - x, dz = p.z - z;
        if (dx == 0 && dz == 0) {
            if (MapObject_GetFacingDirection(figure) != (p.dir & 3) && r->count == 0) {
                MapObject_SetHeldMovement(figure, MOVEMENT_FACE_UP + (p.dir & 3));
                return TRUE;
            }
            continue;
        }
        r->idle = 0;
        int length = abs(dx) + abs(dz);
        if ((dx != 0 && dz != 0) || length > 2) {   /* warp, teleport, positions lost */
            Place(figure, p.x, p.z, p.y, p.dir);
            r->trailCount = 0;
            if (mon != NULL) {
                MapObject_Remove(mon);
                r->monWait = RECREATE;
            }
        } else {
            int dir = DirectionTo(dx, dz);
            if (r->trailCount == TRAIL) {
                memmove(r->trail, r->trail + 1, sizeof r->trail[0] * --r->trailCount);
            }
            r->trail[r->trailCount++] = (TrailStep) { x, z, p.move };
            MapObject_SetHeldMovement(figure, length == 2 ? MOVE_JUMP_LEDGE + dir : StepCommand(p.move, dir, behind));
        }
        if (Logging()) {
            pc_log("mp: figure %d to %d,%d move %d behind %d", id, p.x, p.z, p.move, behind);
        }
        return TRUE;
    }
    return TRUE;
}

static void UpdateRemote(FieldSystem *fieldSystem, Remote *r, int id, BOOL online) {
    MapObjectManager *manager = fieldSystem->mapObjectManager;
    LocalMapObject *figure = MapObjectManager_GetFirstActiveObjectByID(manager, PC_REMOTE_PLAYER_ID + id);
    LocalMapObject *mon = MapObjectManager_GetFirstActiveObjectByID(manager, PC_REMOTE_MON_ID + id);
    if (figure == NULL && r->count > 0) {   /* nobody watched the way here */
        r->at = *Queue_At(r, r->count - 1);
        r->known = TRUE;
        r->count = 0;
    }
    if (!online || !r->known || !IsShownHere(fieldSystem, &r->at, figure != NULL ? HIDE_TILES : SHOW_TILES)) {
        if (figure != NULL || mon != NULL) {
            RemoveObjects(r, figure, mon);
        }
        if (r->known && r->count > 0) {   /* catch up: they may be coming back */
            r->at = *Queue_At(r, r->count - 1);
            r->count = 0;
        }
        return;
    }
    if (r->wait > 0) {
        r->wait--;
        return;
    }
    if (figure == NULL) {
        if (mon != NULL) {
            MapObject_Remove(mon);
        }
        r->monWait = 0;
        r->trailCount = 0;
        r->idle = 0;
        figure = CreateObject(fieldSystem, PC_REMOTE_PLAYER_ID + id, PlayerSprite(&r->at), r->at.x, r->at.z, r->at.y, r->at.dir);
        if (figure == NULL) {
            r->wait = 60;
        } else if (Logging()) {
            pc_log("mp: figure %d shown at %d,%d map %d", id, r->at.x, r->at.z, r->at.map);
        }
        return;
    }
    if (!UpdateFigure(fieldSystem, r, id, figure, mon)) {
        return;
    }
    if (r->at.state == PLAYER_STATE_SURFING && MapObject_GetDrawOffsetY(figure) == 0) {
        /* the mount sets the offset while it exists; battles delete it */
        SurfMountEffect_Create(figure, r->at.x, r->at.z, MapObject_GetFacingDirection(figure), TRUE);
    }
    UpdateMon(fieldSystem, r, id, figure, MapObjectManager_GetFirstActiveObjectByID(manager, PC_REMOTE_MON_ID + id));
}

int pc_mp_field_facing(FieldSystem *fieldSystem) {
    PlayerAvatar *avatar = fieldSystem->playerAvatar;
    int x = PlayerAvatar_GetXCoord(avatar), z = PlayerAvatar_GetZCoord(avatar);
    int dir = PlayerAvatar_GetFacingDirection(avatar), on = -1;
    int dx = (dir == DIR_EAST) - (dir == DIR_WEST), dz = (dir == DIR_SOUTH) - (dir == DIR_NORTH);
    for (int id = 0; id < MP_CLIENT_PLAYERS; id++) {
        LocalMapObject *figure = MapObjectManager_GetFirstActiveObjectByID(fieldSystem->mapObjectManager, PC_REMOTE_PLAYER_ID + id);
        if (figure == NULL) {
            continue;
        }
        int fx = MapObject_GetXCoord(figure), fz = MapObject_GetZCoord(figure);
        if (fx == x + dx && fz == z + dz) {
            return id;
        }
        if (fx == x && fz == z) {
            on = id;
        }
    }
    return on;
}

void pc_mp_field_update(FieldSystem *fieldSystem) {
    MpPlayer players[MP_CLIENT_PLAYERS];
    int me = mp_client_players(players);
    mp_client_field_running();

    BOOL running = fieldSystem->runningFieldMap && fieldSystem->playerAvatar != NULL && fieldSystem->mapObjectManager != NULL
        && fieldSystem->mapLoadManager != NULL
        && (fieldSystem->mapLoadType == MAP_LOAD_TYPE_OVERWORLD || fieldSystem->mapLoadType == MAP_LOAD_TYPE_SAFARI);
    if (running) {
        MpPosition own;
        ReadOwnPosition(fieldSystem, &own);
        if (mp_client_wants_position() || !SameStep(&own, &sSent)) {
            sSent = own;
            mp_client_send_position(&own);
            if (Logging()) {
                pc_log("mp: me at %d,%d map %d dir %d move %d state %d mon %d", own.x, own.z, own.map, own.dir, own.move,
                    own.state, own.monSpecies);
            }
        }
    }
    BOOL free = running && FieldSystem_IsPlayerMovementAllowed(fieldSystem);
    for (int id = 0; id < MP_CLIENT_PLAYERS; id++) {
        Remote *r = &sRemote[id];
        BOOL online = players[id].online && id != me;
        if (players[id].serial != r->serial) {   /* somebody else got this id */
            int wait = r->wait;
            memset(r, 0, sizeof *r);
            r->serial = players[id].serial;
            r->wait = wait;
            r->known = online && mp_client_last_position(id, &r->at);
        }
        if (online) {
            Hear(r, id);
        }
        if (free) {
            UpdateRemote(fieldSystem, r, id, online);
        }
    }
    pc_mp_link_update(fieldSystem);
}
