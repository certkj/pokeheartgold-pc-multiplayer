/*
 * mp_story.c - see mp_story.h. A reader for field scripts (scrcmd_c.c) that
 * knows the commands which branch or change the save, and skips the others by
 * their length. It works on a list of changes; only a complete one is kept.
 */
#include "global.h"

#include "constants/badge.h"
#include "constants/flags.h"
#include "constants/flypoints.h"
#include "constants/std_script.h"
#include "constants/trainers.h"
#include "constants/vars.h"

#include "fielddata/script/scr_seq.naix"

#include "bag.h"
#include "filesystem.h"
#include "field_system.h"
#include "map_object.h"
#include "player_avatar.h"
#include "player_data.h"
#include "save_arrays.h"
#include "save_vars_flags.h"
#include "script.h"
#include "script_manager.h"
#include "sys_flags.h"

#include "mp_story.h"
#include "mp_story_sizes.h"
#include "platform_pc.h"

#include <string.h>

#define MAX_CHANGES 48
#define SPECIAL     0x8000u        /* variables of the running script only */
#define MAX_STEPS   3000

typedef struct {
    u16  id, old, value;           /* below VAR_BASE: a flag */
    BOOL counts;                   /* set to a value, not added to */
} Change;

typedef struct {
    FieldSystem *fieldSystem;
    const u8 *data;
    u32 size, pc;
    int result;                    /* of the last comparison: 0 <, 1 =, 2 > */
    u32 stack[8];
    int depth;
    u16 special[32];
    Change change[MAX_CHANGES];
    int changeCount;
    struct { u16 id; BOOL set; } trainer[16];
    int trainerCount;
    u16 hidden[8];
    int hiddenCount;
    int badge;
    int itemCount;
    u16 item[STORY_MAX_ITEMS], quantity[STORY_MAX_ITEMS];
    BOOL failed;
} Reader;

static u32 Read(Reader *r, int bytes) {
    u32 value = 0;
    if (r->pc + bytes > r->size) {
        r->failed = TRUE;
        return 0;
    }
    for (int i = 0; i < bytes; i++) {
        value |= (u32)r->data[r->pc++] << 8 * i;
    }
    return value;
}

static Change *FindChange(Reader *r, u16 id) {
    for (int i = 0; i < r->changeCount; i++) {
        if (r->change[i].id == id) {
            return &r->change[i];
        }
    }
    return NULL;
}

static u16 Saved(FieldSystem *fieldSystem, u16 id) {
    return id < VAR_BASE ? FieldSystem_FlagCheck(fieldSystem, id) : FieldSystem_VarGet(fieldSystem, id);
}

static u16 Get(Reader *r, u16 id) {
    Change *c;
    if (id >= SPECIAL) {
        return id - SPECIAL < NELEMS(r->special) ? r->special[id - SPECIAL] : 0;
    }
    c = FindChange(r, id);
    return c != NULL ? c->value : Saved(r->fieldSystem, id);
}

/* An operand that is a variable or a number. */
static u16 Value(Reader *r) {
    u16 word = Read(r, 2);
    return word >= VAR_BASE ? Get(r, word) : word;
}

static void Set(Reader *r, u16 id, u16 value, BOOL counts) {
    Change *c;
    if (id >= SPECIAL) {
        if (id - SPECIAL < NELEMS(r->special)) {
            r->special[id - SPECIAL] = value;
        }
        return;
    }
    c = FindChange(r, id);
    if (c == NULL) {
        if (r->changeCount == MAX_CHANGES) {
            r->failed = TRUE;
            return;
        }
        c = &r->change[r->changeCount++];
        c->id = id;
        c->old = Saved(r->fieldSystem, id);
        c->counts = counts;
    }
    c->value = value;
}

static void AddItem(Reader *r, u16 item, u16 quantity) {
    if (r->itemCount == STORY_MAX_ITEMS) {
        r->failed = TRUE;
        return;
    }
    r->item[r->itemCount] = item;
    r->quantity[r->itemCount++] = quantity;
}

static void Compare(Reader *r, u16 a, u16 b) {
    r->result = a < b ? 0 : a == b ? 1 : 2;
}

static BOOL Holds(const Reader *r, u32 condition) {
    static const u8 sTable[6][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 1, 1, 0 }, { 0, 1, 1 }, { 1, 0, 1 } };
    return condition < 6 && sTable[condition][r->result];
}

static void Jump(Reader *r, u32 distance) {
    r->pc += distance;             /* from the end of the command; may be negative */
}

static void Call(Reader *r, u32 distance) {
    if (r->depth == NELEMS(r->stack)) {
        r->failed = TRUE;
        return;
    }
    r->stack[r->depth++] = r->pc;
    Jump(r, distance);
}

/* From the command after the battle to the end of the script. */
static void Follow(Reader *r) {
    SaveData *saveData = r->fieldSystem->saveData;
    PlayerProfile *profile = Save_PlayerData_GetProfile(saveData);
    Bag *bag = Save_Bag_Get(saveData);

    for (int steps = 0; !r->failed; steps++) {
        u32 start = r->pc, op = Read(r, 2), a, b, c;
        if (r->failed || op >= OP_COUNT || sOpSize[op] == 0 || steps == MAX_STEPS) {
            pc_log("mp: story: gave up at %u, command %u", (unsigned)start, (unsigned)op);
            r->failed = TRUE;
            return;
        }
        switch (op) {
        case OP_End:
        case OP_TrainerBattle:     /* the next battle is another matter */
        case OP_WhiteOut:
            return;
        case OP_GoTo:
            a = Read(r, 4);
            Jump(r, a);
            break;
        case OP_Call:
            a = Read(r, 4);
            Call(r, a);
            break;
        case OP_GoToIf:
        case OP_CallIf:
            c = Read(r, 1);
            a = Read(r, 4);
            if (Holds(r, c)) {
                op == OP_GoToIf ? Jump(r, a) : Call(r, a);
            }
            break;
        case OP_Return:
            if (r->depth == 0) {
                return;
            }
            r->pc = r->stack[--r->depth];
            break;
        case OP_CallStd:
            a = Read(r, 2);
            if (a == std_give_item_verbose || a == std_obtain_item_verbose) {
                AddItem(r, Get(r, VAR_SPECIAL_x8004), Get(r, VAR_SPECIAL_x8005));
            }
            break;
        case OP_GiveItem:
            a = Value(r);
            b = Value(r);
            AddItem(r, a, b);
            Set(r, Read(r, 2), TRUE, FALSE);
            break;
        case OP_HasSpaceForItem:
            a = Value(r);
            b = Value(r);
            Set(r, Read(r, 2), Bag_HasSpaceForItem(bag, a, b, HEAP_ID_FIELD2), FALSE);
            break;
        case OP_HasItem:
            a = Value(r);
            b = Value(r);
            Set(r, Read(r, 2), Bag_HasItem(bag, a, b, HEAP_ID_FIELD2), FALSE);
            break;
        case OP_GiveMon:
        case OP_GiveEgg:
        case OP_TakeItem:
            return;                /* the friend must come for these */
        case OP_SetFlag:
            Set(r, Read(r, 2), TRUE, TRUE);
            break;
        case OP_ClearFlag:
            Set(r, Read(r, 2), FALSE, TRUE);
            break;
        case OP_SetFlagVar:
            Set(r, Get(r, Read(r, 2)), TRUE, TRUE);
            break;
        case OP_ClearFlagVar:
            Set(r, Get(r, Read(r, 2)), FALSE, TRUE);
            break;
        case OP_CheckFlag:
            r->result = Get(r, Read(r, 2));
            break;
        case OP_CheckFlagVar:
            a = Get(r, Read(r, 2));
            Set(r, Read(r, 2), Get(r, a), FALSE);
            break;
        case OP_SetTrainerFlag:
        case OP_ClearTrainerFlag:
            a = Value(r);
            if (r->trainerCount == NELEMS(r->trainer)) {
                r->failed = TRUE;
                return;
            }
            r->trainer[r->trainerCount].id = a;
            r->trainer[r->trainerCount++].set = op == OP_SetTrainerFlag;
            break;
        case OP_SetVar:
            a = Read(r, 2);
            Set(r, a, Read(r, 2), TRUE);
            break;
        case OP_SetOrCopyVar:
            a = Read(r, 2);
            Set(r, a, Value(r), TRUE);
            break;
        case OP_CopyVar:
            a = Read(r, 2);
            Set(r, a, Get(r, Read(r, 2)), TRUE);
            break;
        case OP_AddVar:
        case OP_SubVar:
            a = Read(r, 2);
            b = Value(r);
            Set(r, a, op == OP_AddVar ? Get(r, a) + b : Get(r, a) - b, FALSE);
            break;
        case OP_CompareVarToValue:
            a = Get(r, Read(r, 2));
            Compare(r, a, Read(r, 2));
            break;
        case OP_CompareVarToVar:
            a = Get(r, Read(r, 2));
            Compare(r, a, Get(r, Read(r, 2)));
            break;
        case OP_CheckBattleWon:
            Set(r, Read(r, 2), TRUE, FALSE);
            break;
        case OP_CheckBadge:
            a = Value(r);
            Set(r, Read(r, 2), a == (u32)r->badge || (a < 16 && PlayerProfile_TestBadgeFlag(profile, a)), FALSE);
            break;
        case OP_GiveBadge:
            a = Value(r);
            r->badge = a < 16 ? (int)a : -1;
            break;
        case OP_GetPlayerCoords:
            Set(r, Read(r, 2), PlayerAvatar_GetXCoord(r->fieldSystem->playerAvatar), FALSE);
            Set(r, Read(r, 2), PlayerAvatar_GetZCoord(r->fieldSystem->playerAvatar), FALSE);
            break;
        case OP_HidePerson:
            a = Value(r);
            if (r->hiddenCount < NELEMS(r->hidden)) {
                r->hidden[r->hiddenCount++] = a;
            }
            break;
        default:
            r->pc = start + sOpSize[op];
            break;
        }
    }
}

/* Changes that only last while the player is on the map. */
static BOOL IsTemporary(u16 id) {
    return id < VAR_BASE ? id < MAPTEMP_FLAG_BASE + NUM_MAPTEMP_FLAGS : id < VAR_BASE + 0x20;
}

static BOOL Load(Reader *r, FieldSystem *fieldSystem, int bank, u32 offset) {
    memset(r, 0, sizeof *r);
    r->fieldSystem = fieldSystem;
    r->badge = -1;
    if (bank < 0 || bank >= files_fielddata_script_scr_seq_COUNT) {
        return FALSE;
    }
    r->size = GetNarcMemberSizeByIdPair(NARC_fielddata_script_scr_seq, bank);
    if (offset >= r->size) {
        return FALSE;
    }
    r->data = AllocAndReadWholeNarcMemberByIdPair(NARC_fielddata_script_scr_seq, bank, HEAP_ID_FIELD2);
    r->pc = offset;
    return TRUE;
}

static void Free(Reader *r) {
    Heap_Free((void *)r->data);
}

static int CountBadges(FieldSystem *fieldSystem) {
    PlayerProfile *profile = Save_PlayerData_GetProfile(fieldSystem->saveData);
    int n = 0;
    for (int i = 0; i < 16; i++) {
        n += PlayerProfile_TestBadgeFlag(profile, i) != 0;
    }
    return n;
}

/* The Elite Four and the Champion must be beaten in one go, and Red ends the
 * game: these only count for the player who stands there. */
static BOOL OnlyForOwner(u32 trainer) {
    switch (trainer) {
    case TRAINER_ELITE_FOUR_WILL_WILL:
    case TRAINER_ELITE_FOUR_WILL_WILL_2:
    case TRAINER_ELITE_FOUR_KOGA_KOGA:
    case TRAINER_ELITE_FOUR_KOGA_KOGA_2:
    case TRAINER_ELITE_FOUR_BRUNO_BRUNO:
    case TRAINER_ELITE_FOUR_BRUNO_BRUNO_2:
    case TRAINER_ELITE_FOUR_KAREN_KAREN:
    case TRAINER_ELITE_FOUR_KAREN_KAREN_2:
    case TRAINER_CHAMPION_LANCE:
    case TRAINER_CHAMPION_LANCE_2:
    case TRAINER_PKMN_TRAINER_RED_RED:
        return TRUE;
    }
    return FALSE;
}

void mp_story_mark(TaskManager *taskManager, u32 trainer, StoryPoint *point) {
    FieldSystem *fieldSystem = TaskManager_GetFieldSystem(taskManager);
    ScriptEnvironment *env = TaskManager_GetEnvironment(taskManager);
    static Reader r;

    memset(point, 0, sizeof *point);
    point->bank = 0xFFFF;
    point->gym = 0xFF;
    if (OnlyForOwner(trainer) || env == NULL || env->check != Unk80_10_C_MAGIC || env->scriptContexts[0] == NULL) {
        return;                    /* not from a script */
    }
    ScriptContext *ctx = env->scriptContexts[0];
    int bank = pc_ScriptBank(env->activeScriptNumber, fieldSystem->location->mapId);
    ptrdiff_t offset = ctx->script_ptr - ctx->mapScripts;
    if (offset <= 0 || offset > 0xFFFF || !Load(&r, fieldSystem, bank, (u32)offset)) {
        return;
    }
    Follow(&r);
    Free(&r);
    if (r.failed) {
        return;
    }
    point->bank = bank;
    point->offset = (u16)offset;
    point->gym = r.badge < 0 ? 0xFF : r.badge;
    if (trainer == TRAINER_LEADER_WHITNEY) {
        point->gym = BADGE_PLAIN;  /* these two hand it over later */
    } else if (trainer == TRAINER_LEADER_CLAIR_CLAIR) {
        point->gym = BADGE_RISING;
    }
    point->badges = CountBadges(fieldSystem);
    /* The variables first: they tell most about the story. */
    for (int flags = 0; flags < 2; flags++) {
        for (int i = 0; i < r.changeCount && point->count < STORY_MAX_POINTS; i++) {
            const Change *c = &r.change[i];
            if (c->counts && !IsTemporary(c->id) && (c->id < VAR_BASE) == flags) {
                point->point[point->count].id = c->id;
                point->point[point->count++].value = c->old;
            }
        }
    }
}

/* A gym counts for whoever has been to its town; anything else only at the
 * same point of the story. */
static BOOL SamePoint(FieldSystem *fieldSystem, const StoryPoint *point) {
    static const u8 sTown[16] = {
        FLYPOINT_VIOLET, FLYPOINT_AZALEA, FLYPOINT_GOLDENROD, FLYPOINT_ECRUTEAK, FLYPOINT_CIANWOOD, FLYPOINT_OLIVINE,
        FLYPOINT_MAHOGANY, FLYPOINT_BLACKTHORN, FLYPOINT_PEWTER, FLYPOINT_CERULEAN, FLYPOINT_VERMILION, FLYPOINT_CELADON,
        FLYPOINT_FUCHSIA, FLYPOINT_SAFFRON, FLYPOINT_CINNABAR, FLYPOINT_VIRIDIAN,
    };
    BOOL anyVariable = FALSE;
    if (point->gym < 16) {
        if (!Save_VarsFlags_FlypointFlagAction(Save_VarsFlags_Get(fieldSystem->saveData), FLAG_ACTION_CHECK, sTown[point->gym])) {
            return FALSE;
        }
    } else if (CountBadges(fieldSystem) < point->badges) {
        return FALSE;
    }
    for (int i = 0; i < point->count && i < STORY_MAX_POINTS; i++) {
        u16 id = point->point[i].id;
        if (id >= VAR_BASE) {
            anyVariable = TRUE;
        } else if (anyVariable || point->gym < 16) {
            break;
        }
        if (Saved(fieldSystem, id) != point->point[i].value) {
            return FALSE;
        }
    }
    return TRUE;
}

/* Everything the script would change is so already. */
static BOOL AlreadyDone(FieldSystem *fieldSystem, const Reader *r) {
    int n = 0;
    if (r->badge >= 0) {
        return PlayerProfile_TestBadgeFlag(Save_PlayerData_GetProfile(fieldSystem->saveData), r->badge);
    }
    for (int i = 0; i < r->changeCount; i++) {
        if (r->change[i].counts && !IsTemporary(r->change[i].id)) {
            n++;
            if (r->change[i].value != r->change[i].old) {
                return FALSE;
            }
        }
    }
    return n != 0;
}

static void Commit(FieldSystem *fieldSystem, const Reader *r, BOOL sameMap) {
    SaveData *saveData = fieldSystem->saveData;
    for (int i = 0; i < r->changeCount; i++) {
        const Change *c = &r->change[i];
        if (IsTemporary(c->id)) {
            continue;
        }
        if (c->id >= VAR_BASE) {
            FieldSystem_VarSet(fieldSystem, c->id, c->value);
        } else if (c->value) {
            FieldSystem_FlagSet(fieldSystem, c->id);
        } else {
            FieldSystem_FlagClear(fieldSystem, c->id);
        }
    }
    for (int i = 0; i < r->trainerCount; i++) {
        if (r->trainer[i].set) {
            TrainerFlagSet(saveData, r->trainer[i].id);
        } else {
            TrainerFlagClear(saveData, r->trainer[i].id);
        }
    }
    if (r->badge >= 0) {
        PlayerProfile_SetBadgeFlag(Save_PlayerData_GetProfile(saveData), r->badge);
    }
    for (int i = 0; i < r->itemCount; i++) {
        Bag_AddItem(Save_Bag_Get(saveData), r->item[i], r->quantity[i], HEAP_ID_FIELD2);
    }
    for (int i = 0; sameMap && i < r->hiddenCount; i++) {
        LocalMapObject *object = MapObjectManager_GetFirstActiveObjectByID(fieldSystem->mapObjectManager, r->hidden[i]);
        if (object != NULL && r->hidden[i] < 0xF0) {   /* not the player nor who walks behind */
            MapObject_Delete(object);
        }
    }
}

void mp_story_follow(FieldSystem *fieldSystem, const StoryPoint *point, BOOL sameMap, StoryResult *result) {
    static Reader r;
    memset(result, 0, sizeof *result);
    result->badge = -1;
    if (point->bank == 0xFFFF || !Load(&r, fieldSystem, point->bank, point->offset)) {
        return;
    }
    Follow(&r);
    Free(&r);
    if (r.failed || (r.changeCount == 0 && r.badge < 0 && r.trainerCount == 0)) {
        return;
    }
    if (AlreadyDone(fieldSystem, &r)) {
        result->outcome = STORY_DONE;
    } else if (!SamePoint(fieldSystem, point)) {
        result->outcome = STORY_ELSEWHERE;
    } else {
        Commit(fieldSystem, &r, sameMap);
        result->outcome = STORY_GOES_ON;
        result->badge = r.badge;
        result->itemCount = r.itemCount;
        memcpy(result->item, r.item, sizeof r.item);
        memcpy(result->quantity, r.quantity, sizeof r.quantity);
    }
    pc_log("mp: story: script %u+%u: %s, %d changes, badge %d, %d items", point->bank, point->offset,
        result->outcome == STORY_DONE ? "done before" : result->outcome == STORY_ELSEWHERE ? "at another point" : "goes on",
        r.changeCount, r.badge, r.itemCount);
}

const char *mp_story_badge_name(int badge) {
    static const char *const sNames[16] = {
        "ZEPHYR", "HIVE", "PLAIN", "FOG", "STORM", "MINERAL", "GLACIER", "RISING",
        "BOULDER", "CASCADE", "THUNDER", "RAINBOW", "SOUL", "MARSH", "VOLCANO", "EARTH",
    };
    return badge >= 0 && badge < 16 ? sNames[badge] : "?";
}

void mp_story_dump(FieldSystem *fieldSystem) {
    static Reader r;
    for (int bank = 0; Load(&r, fieldSystem, bank, 0); bank++) {
        for (u32 at = 0; at + 10 <= r.size; at++) {
            const u8 *d = r.data + at;
            if ((d[0] | d[1] << 8) != OP_TrainerBattle || (d[8] | d[9] << 8) != OP_CheckBattleWon) {
                continue;
            }
            static Reader f;
            if (!Load(&f, fieldSystem, bank, at + 8)) {
                continue;
            }
            Follow(&f);
            Free(&f);
            pc_log("story: script %d trainer %d%s badge %d", bank, d[2] | d[3] << 8, f.failed ? " FAILED" : "", f.badge);
            for (int i = 0; i < f.changeCount; i++) {
                pc_log("story:   %s %X: %u -> %u%s", f.change[i].id < VAR_BASE ? "flag" : "var", f.change[i].id, f.change[i].old,
                    f.change[i].value, f.change[i].counts ? "" : " (counted)");
            }
            for (int i = 0; i < f.itemCount; i++) {
                pc_log("story:   item %u x%u", f.item[i], f.quantity[i]);
            }
        }
        Free(&r);
    }
}
