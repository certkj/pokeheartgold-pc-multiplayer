/*
 * mp_dialog.c - see mp_dialog.h.
 *
 * The character table is learnt from MultiMon's pc_challenge.c,
 * https://github.com/Heyitstyler/MultiMon (MIT, Copyright (c) 2026 Heyitstyler).
 */
#include "mp_dialog.h"

#include "constants/charcode.h"

#include "bg_window.h"
#include "dialog_box.h"
#include "field_system.h"
#include "list_menu_2d.h"
#include "player_data.h"
#include "pm_string.h"
#include "render_window.h"
#include "system.h"
#include "text.h"

#include "platform_pc.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define FRAME_TILE 0x3D9   /* the menu frame, as ScrCmd_YesNo loads it */

static Window sWindow;
static BOOL sBoxOpen;
static u8 sPrinter;
static String *sText;   /* the printer reads it until it is done */
static struct ListMenu2D *sMenu;
static u16 sInsert[2][24];

/* ASCII to the game's characters (charmap.txt); anything else shows as '?'. */
static u16 Glyph(char c) {
    static const char signs[] = " !?,./'\"()+-*#=&~:;@%$_\n" DIALOG_E_ACUTE;
    static const u16 codes[] = { 0x1DE, 0x1AB, 0x1AC, 0x1AD, 0x1AE, 0x1B1, 0x1B3, 0x1B4, 0x1B9, 0x1BA, 0x1BD, 0x1BE,
        0x1BF, 0x1C0, 0x1C1, 0x1C2, 0x1C3, 0x1C4, 0x1C5, 0x1D0, 0x1D2, 0x1A8, 0x1E9, 0xE000, 0x188 };
    _Static_assert(sizeof signs - 1 == sizeof codes / sizeof codes[0], "one code per character");
    if (c >= 'A' && c <= 'Z') {
        return 0x12B + (c - 'A');
    }
    if (c >= 'a' && c <= 'z') {
        return 0x145 + (c - 'a');
    }
    if (c >= '0' && c <= '9') {
        return 0x121 + (c - '0');
    }
    const char *p = c != '\0' ? strchr(signs, c) : NULL;
    return p != NULL ? codes[p - signs] : 0x1AC;
}

void Dialog_SetInsert(int which, const u16 *text) {
    int n = 0;
    for (; n < NELEMS(sInsert[0]) - 1 && text[n] != EOS; n++) {
        sInsert[which][n] = text[n];
    }
    sInsert[which][n] = EOS;
}

static void SetText(String *string, const char *text) {
    u16 chars[200];
    int n = 0;
    for (; *text != '\0' && n < 199; text++) {
        if (*text == DIALOG_INSERT_0[0] || *text == DIALOG_INSERT_1[0]) {
            for (const u16 *c = sInsert[*text == DIALOG_INSERT_1[0]]; *c != EOS && n < 199; c++) {
                chars[n++] = *c;
            }
        } else {
            chars[n++] = Glyph(*text);
        }
    }
    chars[n] = EOS;
    CopyU16ArrayToString(string, chars);
}

String *Dialog_NewString(const char *text, enum HeapID heapID) {
    String *string = String_New(200, heapID);
    SetText(string, text);
    return string;
}

BOOL Dialog_Printed(void) {
    return !sBoxOpen || DialogBox_IsPrintFinished(sPrinter);
}

/* A message of two lines at most, in the game's message box. */
void Dialog_Say(FieldSystem *fieldSystem, const char *format, ...) {
    char text[200];
    va_list ap;
    va_start(ap, format);
    vsnprintf(text, sizeof text, format, ap);
    va_end(ap);
    Options *options = Save_PlayerData_GetOptionsAddr(fieldSystem->saveData);
    if (!sBoxOpen) {
        InitWindow(&sWindow);
        sText = String_New(200, HEAP_ID_FIELD1);
        DialogBox_AddWindowToLayer3(fieldSystem->bgConfig, &sWindow, GF_BG_LYR_MAIN_3);
        DialogBox_LoadFrame(&sWindow, options);
        fieldSystem->textbox_open = TRUE;
        sBoxOpen = TRUE;
    } else if (!Dialog_Printed()) {
        RemoveTextPrinter(sPrinter);
    }
    SetText(sText, text);
    DialogBox_Clear(&sWindow);
    sPrinter = DialogBox_PrintMessage(&sWindow, sText, options, TRUE);
    for (char *c = text; *c != '\0'; c++) {
        *c = *c == '\n' ? ' ' : *c == DIALOG_E_ACUTE[0] ? 'e' : *c < ' ' ? '*' : *c;
    }
    pc_log("mp: \"%s\"", text);
}

void Dialog_Close(FieldSystem *fieldSystem) {
    if (sBoxOpen) {
        if (!Dialog_Printed()) {
            RemoveTextPrinter(sPrinter);
        }
        ClearFrameAndWindow2(&sWindow, FALSE);
        RemoveWindow(&sWindow);
        String_Delete(sText);
        fieldSystem->textbox_open = FALSE;
        sBoxOpen = FALSE;
    }
}

/* A menu above the right end of the message box. */
void Dialog_OpenMenu(FieldSystem *fieldSystem, const char *const *labels, const int *values, int count, int width) {
    struct ListMenu2DTemplate template = { 0 };
    WindowTemplate window = {
        .bgId = 3, .left = 31 - width, .top = 17 - count * 2, .width = width, .height = count * 2, .palette = 13,
        .baseTile = 0x237 - width * count * 2,
    };
    String *string = String_New(40, HEAP_ID_FIELD1);
    LoadUserFrameGfx1(fieldSystem->bgConfig, GF_BG_LYR_MAIN_3, FRAME_TILE, 11, 0, HEAP_ID_FIELD1);
    template.items = ListMenuItems_New(count, HEAP_ID_FIELD1);
    for (int i = 0; i < count; i++) {
        SetText(string, labels[i]);
        ListMenuItems_AddItem(template.items, string, values[i]);
    }
    String_Delete(string);
    template.window = AllocWindows(HEAP_ID_FIELD1, 1);
    template.itemsWide = 1;
    template.itemsHigh = count;
    AddWindow(fieldSystem->bgConfig, template.window, &window);
    DrawFrameAndWindow1(template.window, TRUE, FRAME_TILE, 11);
    sMenu = Create2dMenu(&template, 0, HEAP_ID_FIELD1);
}

void Dialog_OpenYesNo(FieldSystem *fieldSystem) {
    static const char *const labels[2] = { "YES", "NO" };
    static const int values[2] = { 1, 0 };
    Dialog_OpenMenu(fieldSystem, labels, values, 2, 6);
}

/* LIST_NOTHING_CHOSEN while the player chooses; LIST_CANCEL for B. */
int Dialog_MenuChoice(void) {
    int choice = Handle2dMenuInput_DeleteOnFinish(sMenu, HEAP_ID_FIELD1);
    if (choice != LIST_NOTHING_CHOSEN) {
        sMenu = NULL;
    }
    return choice;
}

void Dialog_CloseMenu(void) {
    if (sMenu != NULL) {
        Clear2dMenuWindowAndDelete(sMenu, HEAP_ID_FIELD1);
        sMenu = NULL;
    }
}

BOOL Dialog_Pressed(int buttons) {
    return (gSystem.newKeys & buttons) != 0;
}

void Dialog_Forget(void) {
    sBoxOpen = FALSE;
    sMenu = NULL;
}
