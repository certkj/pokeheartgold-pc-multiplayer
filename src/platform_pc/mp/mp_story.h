/*
 * mp_story.h - gym leaders, rivals and other trainers with a script of their
 * own, beaten together.
 *
 * What such a victory means is in the script of the player who met the
 * trainer: the badge, the TM, the flags and variables that let the story go
 * on. The friend's game reads the same script from the battle on without
 * showing anything, with the friend's own save, and makes these changes there,
 * provided the friend's story has come to the same point.
 */
#ifndef PHG_MP_STORY_H
#define PHG_MP_STORY_H

#include "global.h"

#include "field_types_def.h"
#include "task.h"

#define STORY_MAX_POINTS 12
#define STORY_MAX_ITEMS  4

/* Where in the scripts the battle is, and how far its owner's story is. */
typedef struct {
    u16 bank, offset;             /* bank 0xFFFF: none */
    u8  count;
    u8  gym;                      /* its badge, 0xFF: not a gym leader */
    u8  badges;                   /* how many the owner has */
    struct { u16 id, value; } point[STORY_MAX_POINTS];   /* flags and variables the script will change */
} StoryPoint;

typedef enum {
    STORY_NOTHING,                /* the script changes nothing */
    STORY_DONE,                   /* the friend has beaten them already */
    STORY_ELSEWHERE,              /* the friend's story is at another point */
    STORY_GOES_ON,                /* changed */
} StoryOutcome;

typedef struct {
    StoryOutcome outcome;
    int badge;                    /* -1: none */
    int itemCount;
    u16 item[STORY_MAX_ITEMS], quantity[STORY_MAX_ITEMS];
} StoryResult;

/* The owner: in the script's TrainerBattle command. */
void mp_story_mark(TaskManager *taskManager, u32 trainer, StoryPoint *point);
/* The friend, after the victory; `sameMap`: standing on the owner's map. */
void mp_story_follow(FieldSystem *fieldSystem, const StoryPoint *point, BOOL sameMap, StoryResult *result);
const char *mp_story_badge_name(int badge);
/* For tests: logs what every trainer battle of all scripts would change. */
void mp_story_dump(FieldSystem *fieldSystem);

#endif /* PHG_MP_STORY_H */
