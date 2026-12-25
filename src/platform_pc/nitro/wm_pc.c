/*
 * wm_pc.c - the DS wireless manager (WM).
 *
 * There is no local wireless on PC. The game's wireless layer
 * (src/wireless_manager.c) and its users (Union Room, Wireless Colosseum,
 * Pokéathlon / mini-games in link mode...) only need the radio to behave as
 * on a DS with nobody around: every request succeeds, a parent beacons for
 * nobody, a scan never finds a parent. Requests answer through their callback
 * asynchronously, like the ARM7 does: callbacks are queued and run at the
 * next V-Blank (pc_wm_vblank, called by pc_nitro_vblank).
 *
 * During an online session (pc_wm_session_start, from mp_link.c) the radio is
 * not empty: it reaches the players of the session, through the multiplayer
 * server. Player 0 of the session is the parent, the others its children, and
 * their number is their AID. Nothing gets lost and everything arrives in
 * order, so there is no retransmission. The game limits by itself how many
 * packets are on their way, so a slow connection only makes it slower.
 *   parent -> child  BEACON   u32 ggid, game info
 *                    ACCEPT   connected
 *   child -> parent  CONNECT  4 bytes of connect data
 *   both ways        DROP     no longer connected
 *                    DATA     what WM_SetMPDataToPortEx was given
 *
 * Callback argument layouts follow lib/include/nitro/wm/wm_internal.h and the
 * event structs read by src/wireless_manager.c (state at +4 for MP events,
 * +8 for parent / scan / connect events).
 */
#include "nitro_pc.h"
#include "platform_pc.h"


#include <string.h>

typedef void (*WmCallback)(void *arg);

/* As in wm_internal.h, whose prototypes return an enum. */
typedef struct {
    void *gameInfo;
    u16 gameInfoLength, padding;
    u32 ggid;
} WmParentParam;
typedef struct {
    void *buffer;
} WmScanParam;
typedef struct {
    u16 apiid, errcode, state, port;
    void *recvBuf, *data;
    u16 length, aid;
    u8  macAddress[6];
    u16 seqNo;
    void *arg;
    u16 myAid, connectedAids, ssid[12], reason, unk_3E, maxSendDataSize, maxRecvDataSize;
} WmPortEvent;
#define WM_API_PORT_RECEIVE   130
#define WM_EVENT_PORT_RECEIVE 21

enum { WM_SUCCESS = 0, WM_OPERATING = 2 };

/* WM API ids (WM_APIID_*), only reported back in the callback argument. */
enum {
    APIID_INITIALIZE = 0, APIID_RESET = 1, APIID_END = 2, APIID_SET_P_PARAM = 7,
    APIID_START_PARENT = 8, APIID_END_PARENT = 9, APIID_START_SCAN = 10, APIID_END_SCAN = 11,
    APIID_START_CONNECT = 12, APIID_DISCONNECT = 13, APIID_START_MP = 14, APIID_SET_MP_DATA = 15,
    APIID_END_MP = 16, APIID_SET_ENTRY = 21, APIID_SET_LIFETIME = 23, APIID_MEASURE_CHANNEL = 24,
    APIID_SET_GAMEINFO = 27,
};

#define WM_QUEUE 32
typedef struct {
    WmCallback cb;
    u8 arg[0x100];
} WmPending;

/* ------------------------------------------------- the players in range */

enum { RADIO_BEACON = 1, RADIO_CONNECT, RADIO_ACCEPT, RADIO_DROP, RADIO_DATA };

#define PORT        14      /* the only one the game uses */
#define BEACON_TIME 20      /* frames between two beacons */
#define MAX_IN      64
#define MAX_PACKET  (PC_WM_PACKET_MAX - 1)

static struct {
    PcWmSend send;          /* NULL: no session, an empty radio */
    int  aid;
    u8   lost;              /* bit per AID: left for good */
    u32  ggid;              /* of our parent parameters */
    u8   game_info[112];
    int  game_info_size, beacon_timer;
    WmCallback parent_cb;   /* parent running */
    WmCallback connect_cb;  /* child connecting or connected */
    u8   connected;         /* bit per AID; a child: 1 when connected */
    bool mp;                /* data may flow */
    u8   beacon[116];       /* the parent's, for a child's scans */
    int  beacon_size;
    WmCallback port_cb;
    struct { u8 aid, op; u16 size; u8 data[MAX_PACKET]; } in[MAX_IN];
    int  in_first, in_count;
} s_radio;

static void radio_send(u8 aids, u8 op, const void *data, size_t size) {
    u8 packet[PC_WM_PACKET_MAX];
    if (s_radio.send == NULL || aids == 0 || size > MAX_PACKET) {
        return;
    }
    packet[0] = op;
    if (size > 0) {
        memcpy(packet + 1, data, size);
    }
    s_radio.send(aids, packet, size + 1);
}

static bool is_parent(void) {
    return s_radio.send != NULL && s_radio.aid == 0;
}

/* We end the parent or the connection. */
static void radio_leave(void) {
    radio_send(s_radio.connected, RADIO_DROP, NULL, 0);
    s_radio.connected = 0;
    s_radio.parent_cb = s_radio.connect_cb = NULL;
    s_radio.mp = false;
}

static WmPending s_queue[WM_QUEUE];
static int s_count;
static u16 s_tgid = 1;

static u8 *queue(WmCallback cb, u16 apiid) {
    if (cb == NULL || s_count >= WM_QUEUE) {
        return NULL;
    }
    WmPending *p = &s_queue[s_count++];
    memset(p, 0, sizeof *p);
    p->cb = cb;
    *(u16 *)(p->arg + 0) = apiid;
    *(u16 *)(p->arg + 2) = WM_SUCCESS;
    return p->arg;
}

static void receive_data(int aid, const u8 *data, int size) {
    static u32 buffer[(MAX_PACKET + 3) / 4];
    WmPortEvent event;
    memcpy(buffer, data, (size_t)size);
    memset(&event, 0, sizeof event);
    event.apiid = WM_API_PORT_RECEIVE;
    event.state = WM_EVENT_PORT_RECEIVE;
    event.port = PORT;
    event.recvBuf = event.data = buffer;
    event.length = (u16)size;
    event.aid = (u16)aid;
    s_radio.port_cb(&event);
}

/* What arrived, in order; data waits until the game runs MP. */
static void radio_receive(void) {
    while (s_radio.in_count > 0) {
        int i = s_radio.in_first, aid = s_radio.in[i].aid, size = s_radio.in[i].size;
        u8 *data = s_radio.in[i].data, *a;
        bool linked = is_parent() ? (s_radio.connected >> aid & 1) != 0 : s_radio.connected != 0;
        switch (s_radio.in[i].op) {
        case RADIO_BEACON:
            if (size >= 4 && size <= (int)sizeof s_radio.beacon) {
                memcpy(s_radio.beacon, data, (size_t)size);
                s_radio.beacon_size = size;
            }
            break;
        case RADIO_CONNECT:
            if (size != 4 || !is_parent() || linked) {
                break;
            }
            if (s_radio.parent_cb == NULL || !s_radio.mp) {
                radio_send((u8)(1 << aid), RADIO_DROP, NULL, 0);
                break;
            }
            /* The answer goes first: the game may drop or greet it at once. */
            s_radio.connected |= (u8)(1 << aid);
            radio_send((u8)(1 << aid), RADIO_ACCEPT, NULL, 0);
            a = queue(s_radio.parent_cb, APIID_START_PARENT);
            if (a != NULL) {
                *(u16 *)(a + 8) = 7;       /* child connected */
                *(u16 *)(a + 0x10) = (u16)aid;
                memcpy(a + 0x14, data, 4);
            }
            break;
        case RADIO_ACCEPT:
            if (s_radio.connect_cb == NULL) {
                radio_send(1, RADIO_DROP, NULL, 0);   /* no longer interested */
                break;
            }
            s_radio.connected = 1;
            a = queue(s_radio.connect_cb, APIID_START_CONNECT);
            if (a != NULL) {
                *(u16 *)(a + 8) = 7;       /* connected */
                *(u16 *)(a + 10) = (u16)s_radio.aid;
            }
            break;
        case RADIO_DROP:
            a = NULL;
            if (is_parent() && linked) {
                s_radio.connected &= (u8)~(1 << aid);
                a = queue(s_radio.parent_cb, APIID_START_PARENT);
            } else if (!is_parent() && s_radio.connect_cb != NULL) {
                s_radio.connected = 0;
                s_radio.mp = false;
                a = queue(s_radio.connect_cb, APIID_START_CONNECT);
            }
            if (a != NULL) {
                *(u16 *)(a + 8) = 9;       /* disconnected */
                *(u16 *)(a + (is_parent() ? 0x10 : 10)) = (u16)aid;
            }
            break;
        case RADIO_DATA:
            if (linked && (!s_radio.mp || s_radio.port_cb == NULL)) {
                return;                    /* later */
            }
            if (linked) {
                receive_data(aid, data, size);
            }
            break;
        }
        if (s_radio.in_count > 0) {        /* a callback may have ended the session */
            s_radio.in_first = (s_radio.in_first + 1) % MAX_IN;
            s_radio.in_count--;
        }
    }
}

static void radio_beacon(void) {
    if (!is_parent() || s_radio.parent_cb == NULL || --s_radio.beacon_timer > 0) {
        return;
    }
    u8 beacon[sizeof s_radio.beacon];
    s_radio.beacon_timer = BEACON_TIME;
    memcpy(beacon, &s_radio.ggid, 4);
    memcpy(beacon + 4, s_radio.game_info, (size_t)s_radio.game_info_size);
    radio_send((u8)(0xFE & ~s_radio.connected), RADIO_BEACON, beacon, (size_t)s_radio.game_info_size + 4);
    u8 *a = queue(s_radio.parent_cb, APIID_START_PARENT);
    if (a != NULL) {
        *(u16 *)(a + 8) = 2;               /* beacon sent */
    }
}

void pc_wm_session_start(int aid, PcWmSend send) {
    WmCallback port_cb = s_radio.port_cb;
    memset(&s_radio, 0, sizeof s_radio);
    s_radio.aid = aid;
    s_radio.send = send;
    s_radio.port_cb = port_cb;
}

void pc_wm_session_end(void) {
    s_radio.send = NULL;
    s_radio.in_count = 0;
    s_radio.connected = 0;
    s_radio.parent_cb = s_radio.connect_cb = NULL;
    s_radio.mp = false;
}

void pc_wm_receive(int aid, const uint8_t *packet, size_t size) {
    if (s_radio.send == NULL || size < 1 || size > PC_WM_PACKET_MAX || (s_radio.lost >> aid & 1)
        || (!is_parent() && aid != 0)) {
        return;
    }
    if (s_radio.in_count == MAX_IN) {
        pc_warn("wm: too many packets waiting");   /* the game stopped listening */
        return;
    }
    int i = (s_radio.in_first + s_radio.in_count++) % MAX_IN;
    s_radio.in[i].aid = (u8)aid;
    s_radio.in[i].op = packet[0];
    s_radio.in[i].size = (u16)(size - 1);
    memcpy(s_radio.in[i].data, packet + 1, size - 1);
}

static void send_nothing(uint8_t aids, const uint8_t *packet, size_t size) {
    (void)aids, (void)packet, (void)size;
}

void pc_wm_silence(void) {
    s_radio.send = send_nothing;
    s_radio.in_count = 0;
    s_radio.lost = 0xFF;
}

void pc_wm_player_left(int aid) {
    static const u8 drop[1] = { RADIO_DROP };
    pc_wm_receive(aid, drop, sizeof drop);
    s_radio.lost |= (u8)(1 << aid);
}

void pc_wm_vblank(void) {
    if (s_radio.send != NULL) {
        radio_receive();
        radio_beacon();
    }
    /* Callbacks may queue new requests (e.g. the next scan): run only the
     * ones pending now, the new ones answer at the next V-Blank. */
    int n = s_count;
    WmPending now[WM_QUEUE];
    memcpy(now, s_queue, sizeof(WmPending) * (size_t)n);
    memmove(s_queue, s_queue + n, sizeof(WmPending) * (size_t)(s_count - n));
    s_count -= n;
    for (int i = 0; i < n; i++) {
        now[i].cb(now[i].arg);
    }
}

void pc_wm_reset(void) {
    s_count = 0;
    radio_leave();
    pc_wm_session_end();
}

static int async(WmCallback cb, u16 apiid) {
    queue(cb, apiid);
    return WM_OPERATING;
}

int WM_Initialize(void *buffer, WmCallback callback, u32 dma) {
    (void)buffer, (void)dma;
    return async(callback, APIID_INITIALIZE);
}

int WM_InitializeForListening(void *buffer, WmCallback callback, u32 dma, BOOL unk) {
    (void)buffer, (void)dma, (void)unk;
    return async(callback, APIID_INITIALIZE);
}

int WM_SetIndCallback(WmCallback callback) {
    (void)callback;
    return WM_SUCCESS;
}

int WM_SetPortCallback(u16 port, WmCallback callback, void *arg) {
    (void)port, (void)arg;
    s_radio.port_cb = callback;
    return WM_SUCCESS;
}

int WM_SetLifeTime(WmCallback callback, u16 a, u16 b, u16 c, u16 d) {
    (void)a, (void)b, (void)c, (void)d;
    return async(callback, APIID_SET_LIFETIME);
}

static void set_game_info(const void *info, u16 size) {
    s_radio.game_info_size = info != NULL && size <= sizeof s_radio.game_info ? size : 0;
    if (s_radio.game_info_size > 0) {
        memcpy(s_radio.game_info, info, size);
    }
    s_radio.beacon_timer = 0;
}

int WM_SetParentParameter(WmCallback callback, void *param) {
    const WmParentParam *p = param;
    s_radio.ggid = p->ggid;
    set_game_info(p->gameInfo, p->gameInfoLength);
    return async(callback, APIID_SET_P_PARAM);
}

int WM_StartParent(WmCallback callback) {
    u8 *a = queue(callback, APIID_START_PARENT);
    if (a != NULL) {
        *(u16 *)(a + 8) = 0;   /* WM_STATECODE_PARENT_START */
    }
    if (is_parent()) {
        s_radio.parent_cb = callback;
        s_radio.beacon_timer = 0;
    }
    return WM_OPERATING;
}

int WM_EndParent(WmCallback callback) {
    radio_leave();
    return async(callback, APIID_END_PARENT);
}

int WM_StartMP(WmCallback callback, void *recvBuf, u16 recvSize, void *sendBuf, u16 sendSize, u16 frequency) {
    (void)recvBuf, (void)recvSize, (void)sendBuf, (void)sendSize, (void)frequency;
    u8 *a = queue(callback, APIID_START_MP);
    if (a != NULL) {
        *(u16 *)(a + 4) = 10;  /* WM_STATECODE_MP_START */
    }
    s_radio.mp = s_radio.parent_cb != NULL || s_radio.connect_cb != NULL;
    return WM_OPERATING;
}

int WM_EndMP(WmCallback callback) {
    s_radio.mp = false;
    return async(callback, APIID_END_MP);
}

int WM_StartScan(WmCallback callback, void *param) {
    const WmScanParam *p = param;
    u8 *a = queue(callback, APIID_START_SCAN);
    if (a != NULL && s_radio.send != NULL && s_radio.beacon_size > 4) {
        /* The parent's description: address at 4, channel at 0x36, game info at 0x50. */
        int size = s_radio.beacon_size - 4;
        u8 *found = p->buffer;
        memset(found, 0, 0xC0);
        memcpy(found + 4, "PHG", 4);
        *(u16 *)(found + 0x36) = 1;
        memcpy(found + 0x50, s_radio.beacon + 4, (size_t)size);
        *(u16 *)(a + 8) = 5;               /* parent found */
        *(u16 *)(a + 0x36) = (u16)size;
        memcpy(a + 0x3C, s_radio.beacon, 4);
        a[0x43] = 1;                       /* accepts children */
        memcpy(a + 0x48, s_radio.beacon + 4, (size_t)size);
    } else if (a != NULL) {
        *(u16 *)(a + 8) = 4;   /* channel scanned, no parent found */
    }
    return WM_OPERATING;
}

int WM_EndScan(WmCallback callback) {
    return async(callback, APIID_END_SCAN);
}

int WM_StartConnectEx(WmCallback callback, const u16 *bssDesc, const void *data, u32 unk, u16 unk2) {
    (void)bssDesc, (void)unk, (void)unk2;
    if (s_radio.send != NULL && !is_parent()) {
        s_radio.connect_cb = callback;     /* answers with ACCEPT or DROP */
        s_radio.connected = 0;
        radio_send(1, RADIO_CONNECT, data, 4);
        return WM_OPERATING;
    }
    u8 *a = queue(callback, APIID_START_CONNECT);
    if (a != NULL) {
        *(u16 *)(a + 2) = 1;   /* WM_ERRCODE_FAILED: there is nobody to connect to */
    }
    return WM_OPERATING;
}

int WM_Disconnect(WmCallback callback, u16 aid) {
    if (is_parent()) {
        radio_send((u8)(s_radio.connected & (1 << aid)), RADIO_DROP, NULL, 0);
        s_radio.connected &= (u8)~(1 << aid);
    } else {
        radio_leave();
    }
    return async(callback, APIID_DISCONNECT);
}

int WM_Reset(WmCallback callback) {
    s_count = 0;
    radio_leave();
    return async(callback, APIID_RESET);
}

int WM_End(WmCallback callback) {
    radio_leave();
    return async(callback, APIID_END);
}

int WM_SetMPDataToPortEx(WmCallback callback, void *arg, const void *data, u16 length, u16 aidBitmap, u16 port,
                         u16 priority) {
    (void)aidBitmap, (void)port, (void)priority;
    radio_send(s_radio.connected, RADIO_DATA, data, length);
    u8 *a = queue(callback, APIID_SET_MP_DATA);
    if (a != NULL) {
        memcpy(a + 0x20, &arg, sizeof arg);   /* WirelessSendEvent.callback */
    }
    return WM_OPERATING;
}

int WM_MeasureChannel(WmCallback callback, u16 a, u16 b, u16 channel, u16 d) {
    (void)a, (void)b, (void)d;
    u8 *e = queue(callback, APIID_MEASURE_CHANNEL);
    if (e != NULL) {
        *(u16 *)(e + 8) = channel;
        *(u16 *)(e + 10) = 0;  /* ccaBusyRatio: a quiet channel */
    }
    return WM_OPERATING;
}

int WM_SetGameInfo(WmCallback callback, const void *gameInfo, u16 size, u32 ggid, u16 tgid, u8 attr) {
    (void)tgid, (void)attr;
    s_radio.ggid = ggid;
    set_game_info(gameInfo, size);
    return async(callback, APIID_SET_GAMEINFO);
}

int WM_SetEntry(WmCallback callback, u32 flag) {
    (void)flag;
    return async(callback, APIID_SET_ENTRY);
}

u16 WM_GetAllowedChannel(void) {
    return (1u << 0) | (1u << 6) | (1u << 12);   /* channels 1, 7, 13 */
}

u16 WM_GetDispersionScanPeriod(void) {
    return 30;
}

u16 WM_GetDispersionBeaconPeriod(void) {
    return 200;
}

u16 WM_GetNextTgid(void) {
    return s_tgid++;
}

/* WM status block shared with the ARM7 (the game clears a word at +0x198). */
void *WMi_GetStatusAddress(void) {
    static u8 status[0x800] __attribute__((aligned(32)));
    return status;
}

u16 WM_GetLinkLevel(void) {
    return 0;
}
