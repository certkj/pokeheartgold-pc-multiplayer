/* mp_client.c - see mp_client.h (protocol: mp_common.h). */
#include "mp_common.h"   /* first: winsock2.h must come before windows.h */
#include "mp_client.h"
#include "phg_build_id.h"
#include "platform_pc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

_Static_assert(MP_CLIENT_PLAYERS == MP_MAX_PLAYERS && MP_CLIENT_LINK_MAX == MP_LINK_MAX && sizeof(((MpPlayer *)0)->name) == MP_NAME_MAX + 1,
               "mp_client.h must match mp_common.h");

#define CONNECT_MS 8000   /* per address of the server */
#define MAX_EVENTS 32
#define MAX_QUEUE  64     /* positions waiting, each way */
#define FIELD_MS   2000   /* overworld not running for this long: nowhere */

/* Written by the game thread before the connection thread starts. */
static char s_address[256], s_password[MP_PASSWORD_MAX + 1], s_name[MP_NAME_MAX + 1];

static SDL_Thread   *s_thread;      /* game thread only */
static SDL_atomic_t  s_quit;        /* the game wants the connection closed */
static SDL_atomic_t  s_done;        /* the thread is about to end */

/* Shared, under s_lock. */
static SDL_mutex *s_lock;
static MpState    s_state;
static MpPlayer   s_players[MP_MAX_PLAYERS];
static int        s_my_id;
static MpEvent    s_events[MAX_EVENTS];
static int        s_event_count;

const char *mp_client_version(void) {
#ifdef SOULSILVER
    static const char k_version[] = "SoulSilver-" PHG_BUILD_ID;
#else
    static const char k_version[] = "HeartGold-" PHG_BUILD_ID;
#endif
    const char *test = getenv("PHG_TEST_MP_VERSION");   /* test hook: pretend to be another version */
    return test != NULL && test[0] != '\0' ? test : k_version;
}

/* Positions in order; when full, the oldest one is lost. */
typedef struct {
    MpPosition item[MAX_QUEUE];
    int first, count;
} PositionQueue;

static void queue_put(PositionQueue *q, const MpPosition *p) {
    if (q->count == MAX_QUEUE) {
        q->first = (q->first + 1) % MAX_QUEUE;
        q->count--;
    }
    q->item[(q->first + q->count++) % MAX_QUEUE] = *p;
}

static bool queue_take(PositionQueue *q, MpPosition *p) {
    if (q->count == 0) {
        return false;
    }
    *p = q->item[q->first];
    q->first = (q->first + 1) % MAX_QUEUE;
    q->count--;
    return true;
}

/* Messages from game to game; `who`: targets when sending, else the sender. */
#define MAX_LINK 256
typedef struct {
    struct { uint8_t who; uint16_t size; uint8_t data[MP_LINK_MAX]; } item[MAX_LINK];
    int first, count;
} LinkQueue;

static bool link_put(LinkQueue *q, uint8_t who, const void *data, size_t size) {
    if (q->count == MAX_LINK || size == 0 || size > MP_LINK_MAX) {
        return false;
    }
    int i = (q->first + q->count++) % MAX_LINK;
    q->item[i].who = who;
    q->item[i].size = (uint16_t)size;
    memcpy(q->item[i].data, data, size);
    return true;
}

static int link_take(LinkQueue *q, uint8_t *who, uint8_t *out) {
    if (q->count == 0) {
        return -1;
    }
    int i = q->first, size = q->item[i].size;
    *who = q->item[i].who;
    memcpy(out, q->item[i].data, (size_t)size);
    q->first = (q->first + 1) % MAX_LINK;
    q->count--;
    return size;
}

/* Under s_lock too. */
static LinkQueue s_link_out, s_link_in;
static PositionQueue s_to_send, s_heard[MP_MAX_PLAYERS];
static MpPosition s_last[MP_MAX_PLAYERS];   /* map MP_NOWHERE: none yet */
static bool     s_position_known;    /* the server has a valid position of us */
static uint32_t s_serial;

/* Game thread only. */
static uint64_t s_field_ms;

/* --------------------------------------------------- connection thread */

/* With s_lock held. */
static void add_player(uint8_t id, const char *name) {
    s_players[id].online = true;
    s_players[id].serial = ++s_serial;
    snprintf(s_players[id].name, sizeof s_players[id].name, "%s", name);
    s_heard[id].count = 0;
    s_last[id].map = MP_NOWHERE;
}

/* With s_lock held. */
static void push_event(MpEventType type, uint8_t id, const char *text) {
    if (s_event_count == MAX_EVENTS) {   /* nobody listens: forget the oldest */
        memmove(s_events, s_events + 1, sizeof s_events[0] * --s_event_count);
    }
    MpEvent *e = &s_events[s_event_count++];
    e->type = type;
    e->id = id;
    snprintf(e->text, sizeof e->text, "%s", text);
}

static bool quitting(void) {
    return SDL_AtomicGet(&s_quit) != 0;
}

/* Waits up to ms for the socket; 1 ready, 0 not yet, -1 error. */
static int wait_socket(MpSocket s, bool to_write, int ms) {
    fd_set set, failed;
    FD_ZERO(&set);
    FD_ZERO(&failed);
    FD_SET(s, &set);
    FD_SET(s, &failed);   /* Windows reports a refused connection here */
    struct timeval t = { ms / 1000, (ms % 1000) * 1000 };
    int n = select((int)s + 1, to_write ? NULL : &set, to_write ? &set : NULL, &failed, &t);
    if (n < 0) {
        return mp_would_block() ? 0 : -1;
    }
    return n == 0 ? 0 : 1;
}

static bool finish_connect(MpSocket s) {
    uint64_t start = mp_now_ms();
    while (!quitting() && mp_now_ms() - start < CONNECT_MS) {
        int r = wait_socket(s, true, 50);
        if (r != 0) {
            int error = 0;
            socklen_t n = sizeof error;
            return r > 0 && getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&error, &n) == 0 && error == 0;
        }
    }
    return false;
}

static MpSocket open_connection(char *why, size_t why_cap) {
    char host[256], port[6];
    if (!mp_split_address(s_address, host, sizeof host, port)) {
        snprintf(why, why_cap, "The server address is not valid.");
        return MP_BAD_SOCKET;
    }
    struct addrinfo hints, *list = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &list) != 0) {
        snprintf(why, why_cap, "Server not found: %.80s", host);
        return MP_BAD_SOCKET;
    }
    MpSocket s = MP_BAD_SOCKET;
    for (struct addrinfo *a = list; a != NULL && s == MP_BAD_SOCKET && !quitting(); a = a->ai_next) {
        s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s == MP_BAD_SOCKET) {
            continue;
        }
        if (!mp_set_nonblocking(s) ||
            (connect(s, a->ai_addr, (socklen_t)a->ai_addrlen) != 0 && (!mp_would_block() || !finish_connect(s)))) {
            mp_close(s);
            s = MP_BAD_SOCKET;
        }
    }
    freeaddrinfo(list);
    if (s == MP_BAD_SOCKET) {
        snprintf(why, why_cap, "No answer from the server.");
    } else {
        mp_set_nodelay(s);
    }
    return s;
}

static bool send_all(MpSocket s, MpWriter *w) {
    size_t n = mp_msg_end(w), sent = 0;
    uint64_t start = mp_now_ms();
    while (n > 0 && sent < n) {
#if defined(MSG_NOSIGNAL)
        int r = (int)send(s, (const char *)w->data + sent, n - sent, MSG_NOSIGNAL);
#else
        int r = (int)send(s, (const char *)w->data + sent, (int)(n - sent), 0);
#endif
        if (r >= 0) {
            sent += (size_t)r;
        } else if (!mp_would_block() || quitting() || mp_now_ms() - start > MP_TIMEOUT_MS ||
                   wait_socket(s, true, 50) < 0) {
            return false;
        }
    }
    return n > 0;
}

static bool on_hello(MpSocket s, MpReader *r, char *why, size_t why_cap) {
    char magic[4];
    uint8_t nonce[MP_HASH_SIZE], proof[MP_HASH_SIZE];
    mp_get_bytes(r, magic, 4);
    uint16_t protocol = mp_get_u16(r);
    if (r->bad || memcmp(magic, MP_MAGIC, 4) != 0) {
        snprintf(why, why_cap, "This address is not a multiplayer server.");
        return false;
    }
    if (protocol != MP_PROTOCOL) {
        snprintf(why, why_cap, "The server is %s than your game. Use the same release for both.",
                 protocol < MP_PROTOCOL ? "older" : "newer");
        return false;
    }
    mp_get_bytes(r, nonce, sizeof nonce);
    if (r->bad) {
        snprintf(why, why_cap, "The server sent invalid data.");
        return false;
    }
    mp_password_proof(s_password, nonce, proof);
    MpWriter w;
    mp_msg_begin(&w, MP_MSG_JOIN);
    mp_put_bytes(&w, MP_MAGIC, 4);
    mp_put_u16(&w, MP_PROTOCOL);
    mp_put_bytes(&w, proof, sizeof proof);
    mp_put_string(&w, mp_client_version());
    mp_put_string(&w, s_name);
    if (!send_all(s, &w)) {
        snprintf(why, why_cap, "Connection lost.");
        return false;
    }
    return true;
}

static void on_reject(MpReader *r, char *why, size_t why_cap) {
    char detail[MP_VERSION_MAX + 1];
    uint8_t reason = mp_get_u8(r);
    mp_get_string(r, detail, sizeof detail);
    switch (reason) {
    case MP_REJECT_PASSWORD:
        snprintf(why, why_cap, "Wrong password.");
        break;
    case MP_REJECT_VERSION:
        snprintf(why, why_cap, "Different game versions. Yours: %s. Other players: %s", mp_client_version(), detail);
        break;
    case MP_REJECT_FULL:
        snprintf(why, why_cap, "The server is full.");
        break;
    default:
        snprintf(why, why_cap, "The server and your game are not the same release.");
        break;
    }
}

/* Messages once connected; false on invalid data. */
static bool on_message(uint8_t type, MpReader *r) {
    char name[MP_NAME_MAX + 1];
    bool ok = true;
    SDL_LockMutex(s_lock);
    if (type == MP_MSG_WELCOME) {
        s_my_id = mp_get_u8(r);
        int count = mp_get_u8(r);
        for (int i = 0; i < count && ok; i++) {
            uint8_t id = mp_get_u8(r);
            mp_get_string(r, name, sizeof name);
            ok = !r->bad && id < MP_MAX_PLAYERS;
            if (ok) {
                add_player(id, name);
            }
        }
        ok = ok && s_my_id < MP_MAX_PLAYERS && s_players[s_my_id].online;
        if (ok) {
            s_state = MP_ONLINE;
            s_to_send.count = 0;
            s_link_out.count = s_link_in.count = 0;
            s_position_known = false;
            push_event(MP_EVENT_CONNECTED, (uint8_t)s_my_id, s_players[s_my_id].name);
        }
    } else if (type == MP_MSG_JOINED) {
        uint8_t id = mp_get_u8(r);
        mp_get_string(r, name, sizeof name);
        ok = !r->bad && id < MP_MAX_PLAYERS;
        if (ok) {
            add_player(id, name);
            push_event(MP_EVENT_JOINED, id, name);
        }
    } else if (type == MP_MSG_LEFT) {
        uint8_t id = mp_get_u8(r);
        ok = !r->bad && id < MP_MAX_PLAYERS;
        if (ok && s_players[id].online) {
            s_players[id].online = false;
            push_event(MP_EVENT_LEFT, id, s_players[id].name);
        }
    } else if (type == MP_MSG_POSITION) {
        uint8_t id = mp_get_u8(r);
        MpPosition p;
        mp_get_position(r, &p);
        ok = !r->bad && id < MP_MAX_PLAYERS;
        if (ok && s_players[id].online) {
            queue_put(&s_heard[id], &p);
            s_last[id] = p;
        }
    } else if (type == MP_MSG_LINK) {
        uint8_t id = mp_get_u8(r);
        size_t size = (size_t)(r->end - r->p);
        ok = !r->bad && id < MP_MAX_PLAYERS && size > 0 && size <= MP_LINK_MAX;
        if (ok && s_players[id].online && !link_put(&s_link_in, id, r->p, size)) {
            pc_warn("mp: message from player %d lost", id);   /* the game is not running */
        }
    }
    SDL_UnlockMutex(s_lock);
    return ok;
}

static bool send_links(MpSocket s) {
    for (;;) {
        uint8_t targets, data[MP_LINK_MAX];
        SDL_LockMutex(s_lock);
        int size = link_take(&s_link_out, &targets, data);
        SDL_UnlockMutex(s_lock);
        if (size < 0) {
            return true;
        }
        MpWriter w;
        mp_msg_begin(&w, MP_MSG_LINK);
        mp_put_u8(&w, targets);
        mp_put_bytes(&w, data, (size_t)size);
        if (!send_all(s, &w)) {
            return false;
        }
    }
}

static bool send_positions(MpSocket s) {
    for (;;) {
        MpPosition p;
        SDL_LockMutex(s_lock);
        bool any = queue_take(&s_to_send, &p);
        SDL_UnlockMutex(s_lock);
        if (!any) {
            return true;
        }
        MpWriter w;
        mp_msg_begin(&w, MP_MSG_POSITION);
        mp_put_position(&w, &p);
        if (!send_all(s, &w)) {
            return false;
        }
    }
}

/* From the open socket to the end of the connection; `why` tells the player. */
static void talk(MpSocket s, char *why, size_t why_cap) {
    static uint8_t in[2 + MP_MAX_MESSAGE];   /* one connection at a time */
    size_t in_len = 0;
    uint8_t expected = MP_MSG_HELLO;         /* then WELCOME, then 0: anything */
    uint64_t start = mp_now_ms(), last_received = start, last_ping = start;
    while (!quitting()) {
        uint64_t now = mp_now_ms();
        if (expected != 0 ? now - start > MP_LOGIN_MS : now - last_received > MP_TIMEOUT_MS) {
            snprintf(why, why_cap, expected != 0 ? "No answer from the server." : "Connection lost.");
            return;
        }
        if (expected == 0 && now - last_ping >= MP_PING_MS) {
            last_ping = now;
            MpWriter w;
            mp_msg_begin(&w, MP_MSG_PING);
            if (!send_all(s, &w)) {
                snprintf(why, why_cap, "Connection lost.");
                return;
            }
        }
        if (expected == 0 && !(send_positions(s) && send_links(s))) {
            snprintf(why, why_cap, "Connection lost.");
            return;
        }
        if (wait_socket(s, false, expected == 0 ? 2 : 20) == 0) {
            continue;
        }
        int n = (int)recv(s, (char *)in + in_len, (int)(sizeof in - in_len), 0);
        if (n <= 0) {
            if (n < 0 && mp_would_block()) {
                continue;
            }
            snprintf(why, why_cap, expected != 0 ? "The server closed the connection." : "Connection lost.");
            return;
        }
        last_received = now;
        in_len += (size_t)n;
        size_t used = 0, total;
        uint8_t type;
        MpReader body;
        int r;
        while ((r = mp_parse(in + used, in_len - used, &type, &body, &total)) > 0) {
            used += total;
            if (type == MP_MSG_REJECT) {
                on_reject(&body, why, why_cap);
                return;
            }
            if (expected != 0 && type != expected) {
                r = -1;
                break;
            }
            if (type == MP_MSG_HELLO) {
                if (expected == 0) {
                    r = -1;
                    break;
                }
                if (!on_hello(s, &body, why, why_cap)) {
                    return;
                }
                expected = MP_MSG_WELCOME;
                continue;
            }
            if (!on_message(type, &body)) {
                r = -1;
                break;
            }
            expected = 0;
        }
        if (r < 0) {
            snprintf(why, why_cap, expected == MP_MSG_HELLO ? "This address is not a multiplayer server."
                                                            : "The server sent invalid data.");
            return;
        }
        memmove(in, in + used, in_len - used);
        in_len -= used;
    }
}

static int connection_thread(void *unused) {
    (void)unused;
    char why[160] = "";
    MpSocket s = open_connection(why, sizeof why);
    if (s != MP_BAD_SOCKET) {
        talk(s, why, sizeof why);
        mp_close(s);
    }
    SDL_LockMutex(s_lock);
    s_state = MP_OFFLINE;
    memset(s_players, 0, sizeof s_players);
    push_event(MP_EVENT_DISCONNECTED, 0, quitting() ? "Disconnected." : why);
    SDL_UnlockMutex(s_lock);
    SDL_AtomicSet(&s_done, 1);
    return 0;
}

/* ---------------------------------------------------------- game thread */

static bool reap(void) {
    if (s_thread != NULL && SDL_AtomicGet(&s_done) != 0) {
        SDL_WaitThread(s_thread, NULL);
        s_thread = NULL;
    }
    return s_thread == NULL;
}

bool mp_client_connect(const char *address, const char *password, const char *name) {
    if (!reap()) {
        return false;
    }
    if (s_lock == NULL) {
        s_lock = SDL_CreateMutex();
        if (s_lock == NULL || !mp_net_init()) {
            pc_warn("mp: no network");
            return false;
        }
    }
    snprintf(s_address, sizeof s_address, "%s", address);
    snprintf(s_password, sizeof s_password, "%s", password);
    snprintf(s_name, sizeof s_name, "%s", name);
    SDL_AtomicSet(&s_quit, 0);
    SDL_AtomicSet(&s_done, 0);
    s_state = MP_CONNECTING;   /* no other thread yet */
    s_thread = SDL_CreateThread(connection_thread, "multiplayer", NULL);
    if (s_thread == NULL) {
        s_state = MP_OFFLINE;
        return false;
    }
    pc_log("mp: connecting to %s as %s, game version %s", address, name, mp_client_version());
    return true;
}

void mp_client_disconnect(void) {
    SDL_AtomicSet(&s_quit, 1);
}

MpState mp_client_state(void) {
    if (s_lock == NULL) {
        return MP_OFFLINE;
    }
    SDL_LockMutex(s_lock);
    MpState state = s_state;
    SDL_UnlockMutex(s_lock);
    return state;
}

bool mp_client_poll(MpEvent *ev) {
    if (s_lock == NULL) {
        return false;
    }
    reap();
    SDL_LockMutex(s_lock);
    bool any = s_event_count > 0;
    if (any) {
        *ev = s_events[0];
        memmove(s_events, s_events + 1, sizeof s_events[0] * --s_event_count);
    }
    SDL_UnlockMutex(s_lock);
    return any;
}

int mp_client_players(MpPlayer out[MP_CLIENT_PLAYERS]) {
    memset(out, 0, sizeof(MpPlayer) * MP_CLIENT_PLAYERS);
    if (s_lock == NULL) {
        return 0;
    }
    SDL_LockMutex(s_lock);
    memcpy(out, s_players, sizeof s_players);
    int id = s_my_id;
    SDL_UnlockMutex(s_lock);
    return id;
}

bool mp_client_wants_position(void) {
    if (s_lock == NULL) {
        return false;
    }
    SDL_LockMutex(s_lock);
    bool wanted = s_state == MP_ONLINE && !s_position_known;
    SDL_UnlockMutex(s_lock);
    return wanted;
}

void mp_client_send_position(const MpPosition *p) {
    if (s_lock == NULL) {
        return;
    }
    SDL_LockMutex(s_lock);
    if (s_state == MP_ONLINE) {
        queue_put(&s_to_send, p);
        s_position_known = p->map != MP_NOWHERE;
    }
    SDL_UnlockMutex(s_lock);
}

void mp_client_field_running(void) {
    s_field_ms = mp_now_ms();
}

void mp_client_check_field(void) {
    if (s_lock == NULL || mp_now_ms() - s_field_ms < FIELD_MS) {
        return;
    }
    SDL_LockMutex(s_lock);
    bool leaving = s_state == MP_ONLINE && s_position_known;
    SDL_UnlockMutex(s_lock);
    if (leaving) {
        MpPosition p = { .map = MP_NOWHERE };
        mp_client_send_position(&p);
    }
}

bool mp_client_send_link(uint8_t targets, const void *data, size_t size) {
    if (s_lock == NULL || targets == 0) {
        return false;
    }
    SDL_LockMutex(s_lock);
    bool ok = s_state == MP_ONLINE && link_put(&s_link_out, targets, data, size);
    SDL_UnlockMutex(s_lock);
    return ok;
}

int mp_client_next_link(int *from, uint8_t out[MP_CLIENT_LINK_MAX]) {
    if (s_lock == NULL) {
        return -1;
    }
    uint8_t who = 0;
    SDL_LockMutex(s_lock);
    int size = link_take(&s_link_in, &who, out);
    SDL_UnlockMutex(s_lock);
    *from = who;
    return size;
}

bool mp_client_next_position(int id, MpPosition *out) {
    if (s_lock == NULL) {
        return false;
    }
    SDL_LockMutex(s_lock);
    bool any = queue_take(&s_heard[id], out);
    SDL_UnlockMutex(s_lock);
    return any;
}

bool mp_client_last_position(int id, MpPosition *out) {
    if (s_lock == NULL) {
        return false;
    }
    SDL_LockMutex(s_lock);
    bool known = s_players[id].online && s_last[id].map != MP_NOWHERE;
    *out = s_last[id];
    SDL_UnlockMutex(s_lock);
    return known;
}
