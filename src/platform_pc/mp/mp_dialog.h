/*
 * mp_dialog.h - the game's message box and menus, for the tasks of the
 * multiplayer in the overworld. Texts are in ASCII.
 */
#ifndef PHG_MP_DIALOG_H
#define PHG_MP_DIALOG_H

#include "global.h"

#include "field_types_def.h"
#include "pm_string.h"
#include "list_menu_items.h"   /* LIST_NOTHING_CHOSEN, LIST_CANCEL */

#define DIALOG_E_ACUTE  "\x01"   /* the e of Pokemon */
#define DIALOG_INSERT_0 "\x02"   /* a name in the game's characters */
#define DIALOG_INSERT_1 "\x03"

/* A message of two lines at most; opens the box if needed. */
__attribute__((format(printf, 2, 3))) void Dialog_Say(FieldSystem *fieldSystem, const char *format, ...);
/* What DIALOG_INSERT_0 / 1 stand for (copied). */
void Dialog_SetInsert(int which, const u16 *text);
/* ASCII as a new string of the game. */
String *Dialog_NewString(const char *text, enum HeapID heapID);
BOOL Dialog_Printed(void);
void Dialog_Close(FieldSystem *fieldSystem);

/* A menu above the right end of the message box, `width` tiles wide. */
void Dialog_OpenMenu(FieldSystem *fieldSystem, const char *const *labels, const int *values, int count, int width);
void Dialog_OpenYesNo(FieldSystem *fieldSystem);   /* YES: 1, NO: 0 */
/* LIST_NOTHING_CHOSEN while the player chooses; LIST_CANCEL for B. */
int  Dialog_MenuChoice(void);
void Dialog_CloseMenu(void);

BOOL Dialog_Pressed(int buttons);
/* The overworld is gone (soft reset), with the box and the menu. */
void Dialog_Forget(void);

#endif /* PHG_MP_DIALOG_H */
