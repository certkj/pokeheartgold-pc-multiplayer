/*
 * mp_link.c - see mp_link.h.
 *
 * Between games (MP_MSG_LINK, first byte K_*; `session` tells two of them
 * apart, so that late messages of the previous one are ignored):
 *   INVITE  session, activity, extra      would you like to...?
 *   ANSWER  session, 1 yes / 0 no         also sent to leave before START
 *   CANCEL  session                       never mind
 *   START   session, activity, count, player id of each AID, extra
 *   READY   session                       the team is chosen
 *   LEAVE   session                       the link could not be made
 *   RADIO   session, a packet of nitro/wm_pc.c
 * The one who invites leads: it is player 0 of the session, the parent of the
 * game's wireless link.
 *
 * Asking by talking to a player, in a task of the overworld with the game's
 * message box, is learnt from MultiMon's pc_challenge.c, https://github.com/Heyitstyler/MultiMon (MIT, Copyright (c)
 * 2026 Heyitstyler).
 */
#include "global.h"

#include "constants/battle.h"
#include "constants/comm_type.h"
#include "constants/field/map_load.h"

#include "comm_state.h"
#include "comm_state_internal.h"
#include "comm_wireless.h"
#include "communication_core.h"
#include "communication_player_state.h"
#include "encounter.h"
#include "field_overworld_restore.h"
#include "field_overworld_transition.h"
#include "field_system.h"
#include "launch_application.h"
#include "link_synchronization.h"
#include "map_object.h"
#include "player_avatar.h"
#include "player_data.h"
#include "save_arrays.h"
#include "script_pokemon_util.h"
#include "system.h"

#include "../nitro/nitro_pc.h"
#include "mp_client.h"
#include "mp_coop.h"
#include "mp_dialog.h"
#include "mp_field.h"
#include "mp_link.h"
#include "platform_pc.h"

#include <stdio.h>
#include <string.h>

enum { K_INVITE = 1, K_ANSWER, K_CANCEL, K_START, K_LEAVE, K_RADIO, K_READY };

#define CONNECT_TIME  (30 * 60)   /* frames for all games to be linked */

/* An invitation received, waiting for our player to be free. */
typedef struct {
    BOOL waiting;
    u8 session, activity;
    u8 extra[MP_MAX_EXTRA];
    int extraSize;
} Invitation;

/* Our own invitation. */
typedef struct {
    BOOL active;
    u8 session, activity;
    u8 asked, yes, no;            /* bit per player id */
} Asking;

typedef struct {
    BOOL active, lost;
    u8 id, activity;
    int me, count;                /* AIDs */
    u8 ready;                     /* bit per AID */
    u8 player[MP_CLIENT_PLAYERS];
    u32 serial[MP_CLIENT_PLAYERS];
    u8 extra[MP_MAX_EXTRA];
    int extraSize;
} Session;

static Invitation sInvitation[MP_CLIENT_PLAYERS];
static Asking sAsking;
static Session sSession;
static MpPlayer sPlayers[MP_CLIENT_PLAYERS];
static int sMe;
static u8 sSessionCounter;
static BOOL sBusy;                /* one of the tasks below is running */

/* -------------------------------------------------------------- messages */

static BOOL Online(int id) {
    return sPlayers[id].online && id != sMe;
}

static u8 OnlineMask(void) {
    u8 mask = 0;
    for (int i = 0; i < MP_CLIENT_PLAYERS; i++) {
        mask |= Online(i) << i;
    }
    return mask;
}

static const char *Name(int id) {
    return sPlayers[id].name[0] != '\0' ? sPlayers[id].name : "?";   /* kept after leaving */
}

static void Send(u8 targets, u8 kind, u8 session, const void *data, int size) {
    u8 message[MP_CLIENT_LINK_MAX];
    message[0] = kind;
    message[1] = session;
    if (size > 0) {
        memcpy(message + 2, data, size);
    }
    mp_client_send_link(targets, message, (size_t)size + 2);
}

static void SendAnswer(int id, u8 session, u8 yes) {
    Send(1 << id, K_ANSWER, session, &yes, 1);
}

static void SendRadio(u8 aids, const u8 *packet, size_t size) {
    u8 targets = 0;
    for (int i = 0; i < sSession.count; i++) {
        targets |= (aids >> i & 1) << sSession.player[i];
    }
    Send(targets, K_RADIO, sSession.id, packet, (int)size);
}

static void Ask(u8 players, u8 activity, const void *extra, int extraSize) {
    u8 data[1 + MP_MAX_EXTRA];
    memset(&sAsking, 0, sizeof sAsking);
    sAsking.active = TRUE;
    sAsking.session = sMe << 6 | (++sSessionCounter & 0x3F);
    sAsking.activity = activity;
    sAsking.asked = players;
    data[0] = activity;
    memcpy(data + 1, extra, extraSize);
    Send(players, K_INVITE, sAsking.session, data, 1 + extraSize);
}

static void CancelAsking(u8 except) {
    if (sAsking.active) {
        Send(sAsking.asked & ~except, K_CANCEL, sAsking.session, NULL, 0);
        sAsking.active = FALSE;
    }
}

static void Session_Start(u8 id, u8 activity, const u8 *players, int count, const void *extra, int extraSize) {
    memset(&sSession, 0, sizeof sSession);
    sSession.active = TRUE;
    sSession.id = id;
    sSession.activity = activity;
    sSession.count = count;
    sSession.extraSize = extraSize;
    memcpy(sSession.extra, extra, extraSize);
    for (int i = 0; i < count; i++) {
        sSession.player[i] = players[i];
        sSession.serial[i] = sPlayers[players[i]].serial;
        if (players[i] == sMe) {
            sSession.me = i;
        }
    }
    pc_wm_session_start(sSession.me, SendRadio);
    pc_log("mp: session %02X, activity %d, %d players, we are %d", id, activity, count, sSession.me);
}

static void Session_End(void) {
    if (sSession.active) {
        pc_wm_session_end();
        sSession.active = FALSE;
    }
}

/* Our invitation was accepted: `players` in the order of their AIDs, us first. */
static void StartAsLeader(const u8 *players, int count, const void *extra, int extraSize) {
    u8 data[2 + MP_CLIENT_PLAYERS + MP_MAX_EXTRA], members = 0;
    data[0] = sAsking.activity;
    data[1] = count;
    for (int i = 0; i < count; i++) {
        data[2 + i] = players[i];
        members |= 1 << players[i];
    }
    memcpy(data + 2 + count, extra, extraSize);
    Session_Start(sAsking.session, sAsking.activity, players, count, extra, extraSize);
    Send(members & ~(1 << sMe), K_START, sAsking.session, data, 2 + count + extraSize);
    CancelAsking(members);
}

static void MemberLost(int aid) {
    if (sSession.lost) {
        return;
    }
    pc_log("mp: %s left the session", Name(sSession.player[aid]));
    sSession.lost = TRUE;
    if (sSession.activity == MP_TRADE) {
        pc_wm_player_left(aid);
    } else {
        pc_wm_silence();   /* the battle ends by itself: see pc_mp_link_lost */
    }
}

static int AidOf(int player) {
    for (int i = 0; i < sSession.count; i++) {
        if (sSession.player[i] == player) {
            return i;
        }
    }
    return -1;
}

static const char *const sWants[MP_ACTIVITY_COUNT] = { "trade", "battle", "have a double battle", "battle 2 on 2",
    "fight a trainer with you" };

static void OnStart(int from, u8 session, const u8 *data, int size) {
    Invitation *inv = &sInvitation[from];
    BOOL valid = size >= 2 && data[1] >= 2 && data[1] <= MP_CLIENT_PLAYERS && size >= 2 + data[1]
        && size - 2 - data[1] <= MP_MAX_EXTRA && data[0] < MP_ACTIVITY_COUNT && data[2] == from;
    BOOL member = FALSE;
    for (int i = 0; valid && i < data[1]; i++) {
        valid = data[2 + i] < MP_CLIENT_PLAYERS && sPlayers[data[2 + i]].online;
        member |= data[2 + i] == sMe;
    }
    if (!valid || !member || sSession.active || inv->session != session || !inv->waiting) {
        SendAnswer(from, session, 0);   /* too late: we no longer wait for it */
        return;
    }
    Session_Start(session, data[0], data + 2, data[1], data + 2 + data[1], size - 2 - data[1]);
}

static void OnMessage(int from, const u8 *message, int size) {
    if (size < 2 || !Online(from)) {
        return;
    }
    u8 kind = message[0], session = message[1];
    const u8 *data = message + 2;
    Invitation *inv = &sInvitation[from];
    size -= 2;
    switch (kind) {
    case K_INVITE:
        if (size < 1 || data[0] >= MP_ACTIVITY_COUNT || size - 1 > MP_MAX_EXTRA) {
            SendAnswer(from, session, 0);
            break;
        }
        inv->waiting = TRUE;
        inv->session = session;
        inv->activity = data[0];
        inv->extraSize = size - 1;
        memcpy(inv->extra, data + 1, size - 1);
        break;
    case K_ANSWER:
        if (size == 1 && sAsking.active && sAsking.session == session) {
            u8 bit = 1 << from;
            sAsking.yes = data[0] ? sAsking.yes | bit : sAsking.yes & ~bit;
            sAsking.no = data[0] ? sAsking.no & ~bit : sAsking.no | bit;
        } else if (size == 1 && !data[0] && sSession.active && sSession.id == session && AidOf(from) >= 0) {
            MemberLost(AidOf(from));    /* it stopped waiting just before our START */
        }
        break;
    case K_CANCEL:
        if (inv->session == session) {
            inv->waiting = FALSE;
        }
        break;
    case K_START:
        OnStart(from, session, data, size);
        break;
    case K_READY:
        if (sSession.active && sSession.id == session && AidOf(from) >= 0) {
            sSession.ready |= 1 << AidOf(from);
        }
        break;
    case K_LEAVE:
        if (sSession.active && sSession.id == session && AidOf(from) >= 0) {
            MemberLost(AidOf(from));
        }
        break;
    case K_RADIO:
        if (sSession.active && sSession.id == session && AidOf(from) >= 0) {
            pc_wm_receive(AidOf(from), data, (size_t)size);
        }
        break;
    }
}

/* ------------------------------------------------------ linking the games */

typedef struct {
    int step, frames;
    BOOL *ok;
} LinkTask;

static const s8 sLinkModes[MP_ACTIVITY_COUNT] = {
    COMM_TYPE_TRADE, COMM_TYPE_SINGLE_BATTLE, COMM_TYPE_DOUBLE_BATTLE, COMM_TYPE_MULTI_BATTLE_1, COMM_TYPE_BATTLE_TOWER,
};

static BOOL AllPlayersKnown(void) {
    for (int i = 0; i < sSession.count; i++) {
        if (i != sSession.me && !CommPlayerInfo_IsReceivedOrAccepted(i)) {
            return FALSE;
        }
    }
    return TRUE;
}

/* Makes the game's wireless link between the players of the session, as the
 * attendants of the Pokemon Center do. */
static BOOL Task_Link(TaskManager *taskManager) {
    FieldSystem *fieldSystem = TaskManager_GetFieldSystem(taskManager);
    LinkTask *link = TaskManager_GetEnvironment(taskManager);
    BOOL leader = sSession.me == 0;

    if (link->step < 6 && (sSession.lost || ++link->frames > CONNECT_TIME)) {
        pc_log("mp: link failed at step %d", link->step);
        *link->ok = FALSE;
        Send(OnlineMask(), K_LEAVE, sSession.id, NULL, 0);   /* only the members listen */
        CommState_SetErrorWatch(FALSE, FALSE);
        CommState_RequestShutdown();
        link->step = 7;
    }
    switch (link->step) {
    case 0:
        if (leader) {
            CommState_StartParentSession(fieldSystem->saveData, sLinkModes[sSession.activity], 0, NULL);
        } else {
            CommState_StartChildSession(fieldSystem->saveData, sLinkModes[sSession.activity], 0, NULL);
        }
        link->step = leader ? 2 : 1;
        break;
    case 1:
        if (CommWireless_CountParents() > 0) {
            CommState_ConnectToSlot(CommWireless_GetParentSlot(0));
            link->step = 2;
        }
        break;
    case 2:
        if (Comm_IsNetIdConnected(Comm_GetLocalNetId()) && Comm_CountConnected() == sSession.count) {
            LinkSync_ClearValues();
            CommPlayerInfo_SendLocal();
            link->step = 3;
        }
        break;
    case 3:
        if (leader && AllPlayersKnown()) {
            CommPlayerInfo_HostRedistribute();
        }
        if (AllPlayersKnown() && !(leader && CommPlayerInfo_HasNewEntries())) {
            for (int i = 0; i < sSession.count; i++) {
                if (i != sSession.me) {
                    CommPlayerInfo_Accept(i);
                }
            }
            LinkSync_StartSync(96);
            link->step = 4;
        }
        break;
    case 4:
        if (LinkSync_IsSynced(96)) {
            link->step = 5;
        }
        break;
    case 5:
        CommState_SetEntry(FALSE);
        pc_log("mp: linked in %d frames", link->frames);
        *link->ok = TRUE;
        Heap_Free(link);
        return TRUE;
    case 7:
        if (!CommState_Exists()) {
            Heap_Free(link);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static void CallTask_Link(TaskManager *taskManager, BOOL *ok) {
    LinkTask *link = Heap_AllocAtEnd(HEAP_ID_FIELD2, sizeof *link);
    memset(link, 0, sizeof *link);
    link->ok = ok;
    TaskManager_Call(taskManager, Task_Link, link);
}

static BOOL Task_Unlink(TaskManager *taskManager) {
    u32 *step = TaskManager_GetStatePtr(taskManager);
    switch (*step) {
    case 0:
        if (CommState_Exists()) {
            CommState_SetErrorWatch(FALSE, FALSE);
            CommState_RequestShutdown();
        }
        (*step)++;
        break;
    case 1:
        if (!CommState_Exists()) {
            Session_End();
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* ------------------------------------------------------ trades and battles */

typedef struct {
    int step;
    int peer;             /* who we talk to, or who invited us */
    int activity;
    int partner;          /* MP_MULTI: on the inviter's side */
    BOOL linked;
    int frames;
} Meeting;

enum {
    M_GREET, M_GREET_WAIT, M_MENU, M_WAIT,          /* the inviter */
    M_INVITED, M_INVITED_WAIT, M_YESNO, M_WAIT_START, /* the invited */
    M_LINK, M_LINKING, M_PLAY, M_RESTORE, M_FADE, M_UNLINK, M_AFTER,
    M_NOTE, M_END,
};

static int CountUsable(FieldSystem *fieldSystem) {
    return CountAlivePokemon(SaveArray_Party_Get(fieldSystem->saveData));
}

/* Why this player cannot take part, or NULL. */
static const char *Obstacle(FieldSystem *fieldSystem, int activity) {
    Party *party = SaveArray_Party_Get(fieldSystem->saveData);
    if (activity == MP_TRADE) {
        return Party_GetCount(party) < 2 ? "You need two Pok" DIALOG_E_ACUTE "mon to trade one." : NULL;
    }
    if (CountUsable(fieldSystem) < 1) {
        return "You have no Pok" DIALOG_E_ACUTE "mon that can battle.";
    }
    if (activity == MP_DOUBLE && CountUsable(fieldSystem) < 2) {
        return "A double battle needs two\nPok" DIALOG_E_ACUTE "mon that can battle.";
    }
    return NULL;
}

static void Meeting_OpenMenu(FieldSystem *fieldSystem) {
    static const char *const labels[5] = { "TRADE", "BATTLE", "DOUBLE BATTLE", "2-ON-2 BATTLE", "CANCEL" };
    const char *shown[5];
    int values[5], n = 0;
    for (int i = 0; i < 5; i++) {
        if (i != MP_MULTI || (OnlineMask() | 1 << sMe) == 0xF) {   /* four players */
            shown[n] = labels[i];
            values[n++] = i < 4 ? i : LIST_CANCEL;
        }
    }
    Dialog_OpenMenu(fieldSystem, shown, values, n, 13);
}

static void Meeting_Invite(FieldSystem *fieldSystem, Meeting *m) {
    u8 partner = m->peer;
    if (m->activity == MP_MULTI) {
        Ask(OnlineMask(), MP_MULTI, &partner, 1);
        Dialog_Say(fieldSystem, "Waiting for the other players...\nPress B to cancel.");
    } else {
        Ask(1 << m->peer, m->activity, NULL, 0);
        Dialog_Say(fieldSystem, "Waiting for %s...\nPress B to cancel.", Name(m->peer));
    }
}

/* Everybody said yes. */
static void Meeting_Start(const Meeting *m) {
    u8 players[MP_CLIENT_PLAYERS] = { sMe, m->peer };
    int count = 2;
    if (m->activity == MP_MULTI) {
        /* Seats 0 and 2 against 1 and 3: the partner is the third player. */
        count = 0;
        for (int i = 0; i < MP_CLIENT_PLAYERS; i++) {
            if (i != sMe && i != m->peer) {
                players[1 + 2 * count++] = i;
            }
        }
        players[2] = m->peer;
        count = 4;
    }
    StartAsLeader(players, count, NULL, 0);
}

static u32 BattleTypeOf(int activity) {
    switch (activity) {
    case MP_DOUBLE:
        return BATTLE_TYPE_TRAINER | BATTLE_TYPE_LINK | BATTLE_TYPE_DOUBLES;
    case MP_MULTI:
        return BATTLE_TYPE_TRAINER | BATTLE_TYPE_LINK | BATTLE_TYPE_DOUBLES | BATTLE_TYPE_MULTI;
    default:
        return BATTLE_TYPE_TRAINER | BATTLE_TYPE_LINK;
    }
}

static BOOL Task_Meeting(TaskManager *taskManager) {
    static u8 sWholeParty[PARTY_SIZE];
    FieldSystem *fieldSystem = TaskManager_GetFieldSystem(taskManager);
    Meeting *m = TaskManager_GetEnvironment(taskManager);
    Invitation *inv = &sInvitation[m->peer];
    int choice;

    if (m->step < M_LINK && m->step != M_WAIT && !Online(m->peer)) {
        Dialog_CloseMenu();
        inv->waiting = FALSE;
        Dialog_Say(fieldSystem, "%s is no longer online.", Name(m->peer));
        m->step = M_NOTE;
    }
    switch (m->step) {
    case M_GREET:
        Dialog_Say(fieldSystem, "What do you want to do\nwith %s?", Name(m->peer));
        m->step = M_GREET_WAIT;
        break;
    case M_GREET_WAIT:
        if (Dialog_Printed()) {
            Meeting_OpenMenu(fieldSystem);
            m->step = M_MENU;
        }
        break;
    case M_MENU:
        choice = Dialog_MenuChoice();
        if (choice == LIST_CANCEL) {
            m->step = M_END;
        } else if (choice != LIST_NOTHING_CHOSEN) {
            const char *obstacle = Obstacle(fieldSystem, choice);
            m->activity = choice;
            if (obstacle != NULL) {
                Dialog_Say(fieldSystem, "%s", obstacle);
                m->step = M_NOTE;
            } else {
                Meeting_Invite(fieldSystem, m);
                m->step = M_WAIT;
            }
        }
        break;
    case M_WAIT:
        /* Two players asked each other: the one with the smaller id leads. */
        if (sInvitation[m->peer].waiting && m->peer < sMe && m->activity != MP_MULTI) {
            CancelAsking(0);
            if (inv->activity == m->activity) {
                SendAnswer(m->peer, inv->session, 1);
                m->step = M_WAIT_START;
            } else {
                m->step = M_INVITED;
            }
        } else if (sAsking.no != 0 || (sAsking.asked & ~OnlineMask()) != 0) {
            u8 who = sAsking.no != 0 ? sAsking.no : sAsking.asked & ~OnlineMask();
            int id = 0;
            while (!(who >> id & 1)) {
                id++;
            }
            CancelAsking(sAsking.no);
            Dialog_Say(fieldSystem, Online(id) ? "%s can't come now." : "%s is no longer online.", Name(id));
            m->step = M_NOTE;
        } else if (sAsking.yes == sAsking.asked) {
            Meeting_Start(m);
            m->step = M_LINK;
        } else if (Dialog_Pressed(PAD_BUTTON_B)) {
            CancelAsking(0);
            m->step = M_END;
        }
        break;

    case M_INVITED:
        m->activity = inv->activity;
        if (m->activity == MP_MULTI && inv->extraSize == 1 && inv->extra[0] < MP_CLIENT_PLAYERS) {
            int partner = inv->extra[0], foe = 0;
            if (partner != sMe) {
                while (foe == sMe || foe == partner || foe == m->peer) {
                    foe++;
                }
                Dialog_Say(fieldSystem, "%s: 2-on-2 battle? You and\n%s against us!", Name(m->peer), Name(foe));
            } else {
                Dialog_Say(fieldSystem, "%s wants to battle 2 on 2\nwith you as partner. OK?", Name(m->peer));
            }
        } else if (m->activity == MP_COOP) {
            Dialog_Say(fieldSystem, "%s is about to fight a trainer.\nFight together?", Name(m->peer));
        } else {
            Dialog_Say(fieldSystem, "%s wants to %s.\nIs that OK?", Name(m->peer), sWants[m->activity]);
        }
        m->step = M_INVITED_WAIT;
        break;
    case M_INVITED_WAIT:
        if (Dialog_Printed()) {
            Dialog_OpenYesNo(fieldSystem);
            m->step = M_YESNO;
        }
        break;
    case M_YESNO:
        if (!inv->waiting) {
            Dialog_CloseMenu();
            Dialog_Say(fieldSystem, "%s no longer needs you.", Name(m->peer));
            m->step = M_NOTE;
            break;
        }
        choice = Dialog_MenuChoice();
        if (choice == 1) {
            const char *obstacle = Obstacle(fieldSystem, m->activity);
            SendAnswer(m->peer, inv->session, obstacle == NULL);
            if (obstacle != NULL) {
                inv->waiting = FALSE;
                Dialog_Say(fieldSystem, "%s", obstacle);
                m->step = M_NOTE;
            } else {
                if (m->activity == MP_MULTI) {
                    Dialog_Say(fieldSystem, "Waiting for the other players...\nPress B to cancel.");
                }
                m->step = M_WAIT_START;
            }
        } else if (choice != LIST_NOTHING_CHOSEN) {
            SendAnswer(m->peer, inv->session, 0);
            inv->waiting = FALSE;
            m->step = M_END;
        }
        break;
    case M_WAIT_START:
        if (sSession.active) {
            inv->waiting = FALSE;
            m->step = M_LINK;
        } else if (!inv->waiting) {
            Dialog_Say(fieldSystem, "%s no longer needs you.", Name(m->peer));
            m->step = M_NOTE;
        } else if (Dialog_Pressed(PAD_BUTTON_B)) {
            SendAnswer(m->peer, inv->session, 0);
            inv->waiting = FALSE;
            m->step = M_END;
        }
        break;

    case M_LINK:
        if (sSession.activity == MP_COOP) {
            mp_coop_prepare(taskManager);
        }
        m->step = M_LINKING;
        break;
    case M_LINKING:
        Dialog_Say(fieldSystem, "Connecting... Please wait.");
        CallTask_Link(taskManager, &m->linked);
        m->step = M_PLAY;
        break;
    case M_PLAY:
        Dialog_Close(fieldSystem);
        if (!m->linked) {
            m->step = M_UNLINK;
        } else if (sSession.activity == MP_TRADE) {
            CallTask_WirelessTrade(taskManager);
            m->step = M_RESTORE;
        } else if (sSession.activity == MP_COOP) {
            mp_coop_join(taskManager);
            m->step = M_END;
        } else {
            CommState_SetErrorWatch(FALSE, FALSE);   /* see pc_mp_link_lost */
            MapObjectManager_PauseAllMovement(fieldSystem->mapObjectManager);
            CallTask_LinkBattle(taskManager, sWholeParty, BattleTypeOf(sSession.activity));
            m->step = M_FADE;
        }
        break;
    case M_RESTORE:
        CallTask_RestoreOverworld(taskManager);
        m->step = M_FADE;
        break;
    case M_FADE:
        MapObjectManager_UnpauseAllMovement(fieldSystem->mapObjectManager);
        CallTask_FadeFromBlack(taskManager);
        m->step = M_UNLINK;
        break;
    case M_UNLINK:
        TaskManager_Call(taskManager, Task_Unlink, NULL);
        m->step = M_AFTER;
        break;
    case M_AFTER:
        if (!m->linked || sSession.lost) {
            Dialog_Say(fieldSystem, "The connection was lost.");
            m->step = M_NOTE;
        } else {
            m->step = M_END;
        }
        break;

    case M_NOTE:
        if (Dialog_Printed() && Dialog_Pressed(PAD_BUTTON_A | PAD_BUTTON_B)) {
            m->step = M_END;
        }
        break;
    case M_END:
        Dialog_Close(fieldSystem);
        sBusy = FALSE;
        Heap_Free(m);
        return TRUE;
    }
    return FALSE;
}

static void StartMeeting(FieldSystem *fieldSystem, int peer, int step) {
    Meeting *m = Heap_AllocAtEnd(HEAP_ID_FIELD2, sizeof *m);
    memset(m, 0, sizeof *m);
    m->peer = peer;
    m->step = step;
    sBusy = TRUE;
    FieldSystem_CreateTask(fieldSystem, Task_Meeting, m);
}

/* ------------------------------------------------------------ for mp_coop.c */

int mp_link_me(void) {
    return sMe;
}

u8 mp_link_online(void) {
    return OnlineMask();
}

const char *mp_link_name(int player) {
    return Name(player);
}

void mp_link_ask(u8 players, MpActivity activity, const void *extra, int size) {
    Ask(players, activity, extra, size);
}

u8 mp_link_answers(BOOL *open) {
    *open = (sAsking.asked & OnlineMask() & ~sAsking.yes & ~sAsking.no) != 0;
    return sAsking.yes & OnlineMask();
}

void mp_link_cancel(void) {
    CancelAsking(0);
}

void mp_link_start(const u8 *players, int count, const void *extra, int size) {
    StartAsLeader(players, count, extra, size);
}

void mp_link_ready(void) {
    u8 others = 0;
    for (int i = 0; i < sSession.count; i++) {
        others |= i != sSession.me ? 1 << sSession.player[i] : 0;
    }
    sSession.ready |= 1 << sSession.me;
    Send(others, K_READY, sSession.id, NULL, 0);
}

BOOL mp_link_all_ready(void) {
    return sSession.ready == (1 << sSession.count) - 1;
}

int mp_link_aid(void) {
    return sSession.me;
}

const void *mp_link_extra(int *size) {
    *size = sSession.extraSize;
    return sSession.extra;
}

void mp_link_connect(TaskManager *taskManager, BOOL *ok) {
    CallTask_Link(taskManager, ok);
}

void mp_link_disconnect(TaskManager *taskManager) {
    TaskManager_Call(taskManager, Task_Unlink, NULL);
}

/* ------------------------------------------------------------- each frame */

BOOL pc_mp_link_active(void) {
    return sSession.active;
}

BOOL pc_mp_link_lost(void) {
    return sSession.active && sSession.lost;
}

/* Tells the player who wants something while they are busy. */
static void Announce(int id) {
    static u8 sTold[MP_CLIENT_PLAYERS];
    static BOOL sEver[MP_CLIENT_PLAYERS];
    Invitation *inv = &sInvitation[id];
    if (inv->waiting && !(sEver[id] && sTold[id] == inv->session)) {
        char text[100];
        sEver[id] = TRUE;
        sTold[id] = inv->session;
        snprintf(text, sizeof text, "%s wants to %s.", Name(id), sWants[inv->activity]);
        pc_mp_toast(text);
    }
}

void pc_mp_link_update(FieldSystem *fieldSystem) {
    MpPlayer players[MP_CLIENT_PLAYERS];
    u8 message[MP_CLIENT_LINK_MAX];
    int from, size;

    sMe = mp_client_players(players);
    for (int i = 0; i < MP_CLIENT_PLAYERS; i++) {
        if (!players[i].online || players[i].serial != sPlayers[i].serial) {
            sInvitation[i].waiting = FALSE;
        }
        for (int aid = 0; sSession.active && aid < sSession.count; aid++) {
            if (sSession.player[aid] == i && aid != sSession.me
                && (!players[i].online || players[i].serial != sSession.serial[aid]) && !sSession.lost) {
                MemberLost(aid);
            }
        }
        if (players[i].online) {
            sPlayers[i] = players[i];
        } else {
            sPlayers[i].online = FALSE;   /* the name stays, for messages */
        }
    }
    while ((size = mp_client_next_link(&from, message)) >= 0) {
        OnMessage(from, message, size);
    }

    if (fieldSystem->taskman == NULL) {
        sBusy = FALSE;                    /* also after a soft reset */
        Dialog_Forget();
        sAsking.active = FALSE;
        Session_End();
    }
    if (sBusy || sSession.active) {
        return;
    }
    BOOL free = FieldSystem_IsPlayerMovementAllowed(fieldSystem) && fieldSystem->playerAvatar != NULL
        && fieldSystem->mapLoadType == MAP_LOAD_TYPE_OVERWORLD;
    if (free) {
        int move = PlayerAvatar_GetPlayerMoveState(fieldSystem->playerAvatar);
        free = move == PLAYER_MOVE_STATE_END || move == PLAYER_MOVE_STATE_NONE;
    }
    for (int i = 0; i < MP_CLIENT_PLAYERS; i++) {
        if (sInvitation[i].waiting && Online(i)) {
            if (free) {
                StartMeeting(fieldSystem, i, M_INVITED);
                return;
            }
            Announce(i);
        }
    }
    if (free && Dialog_Pressed(PAD_BUTTON_A)) {
        int id = pc_mp_field_facing(fieldSystem);
        if (id >= 0 && Online(id)) {
            StartMeeting(fieldSystem, id, M_GREET);
        }
    }
}
