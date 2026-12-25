/*
 * mp_server.c - the multiplayer server: a small console program that players
 * connect to (protocol: mp_common.h). It never touches ROMs or saves.
 *
 * Usage: hgmp_server [--port N] [--password TEXT]
 *        (without --password it asks for one)
 *
 * All players must run the same game version: the first one in sets it, until
 * everybody has left. One thread, one select() loop; output is queued per
 * player so that a slow connection never holds up the others.
 */
#include "mp_common.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_CONNECTIONS 16   /* players + connections still logging in */

typedef struct {
    bool     used;
    bool     joined;
    bool     closing;        /* close once the queued output is sent */
    MpSocket sock;
    uint8_t  id;             /* 0..MP_MAX_PLAYERS-1 when joined */
    char     name[MP_NAME_MAX + 1];
    char     address[64];
    uint8_t  nonce[MP_HASH_SIZE];
    uint64_t deadline;       /* logging in or closing: dropped at this time */
    uint64_t last_received, last_ping;
    bool     has_position;   /* `position` holds the last one it sent */
    MpPosition position;
    size_t   in_len, out_len;
    uint8_t  in[2 + MP_MAX_MESSAGE];
    uint8_t  out[64 * 1024];
} Connection;

static Connection s_conn[MAX_CONNECTIONS];
static char s_password[MP_PASSWORD_MAX + 1];
static char s_version[MP_VERSION_MAX + 1];   /* of the players online */

static void say(const char *fmt, ...) {
    char when[16];
    time_t t = time(NULL);
    strftime(when, sizeof when, "%H:%M:%S", localtime(&t));
    printf("[%s] ", when);
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

static int player_count(void) {
    int n = 0;
    for (int i = 0; i < MAX_CONNECTIONS; i++) {
        n += s_conn[i].used && s_conn[i].joined;
    }
    return n;
}

static void drop(Connection *c, const char *why);

static void send_msg(Connection *c, MpWriter *w) {
    size_t n = mp_msg_end(w);
    if (n == 0 || n > sizeof c->out - c->out_len) {
        c->closing = true;   /* hopelessly behind */
        c->deadline = mp_now_ms();
        return;
    }
    memcpy(c->out + c->out_len, w->data, n);
    c->out_len += n;
}

static void send_to_others(const Connection *from, MpWriter *w) {
    for (int i = 0; i < MAX_CONNECTIONS; i++) {
        Connection *c = &s_conn[i];
        if (c->used && c->joined && c != from) {
            send_msg(c, w);
        }
    }
}

static void drop(Connection *c, const char *why) {
    if (!c->used) {
        return;
    }
    mp_close(c->sock);
    c->used = false;
    if (c->joined) {
        c->joined = false;
        say("Player left: %s (%s), %d/%d online", c->name, why, player_count(), MP_MAX_PLAYERS);
        MpWriter w;
        mp_msg_begin(&w, MP_MSG_LEFT);
        mp_put_u8(&w, c->id);
        send_to_others(c, &w);
    }
}

static void reject(Connection *c, uint8_t reason, const char *detail, const char *log) {
    say("Refused %s: %s", c->address, log);
    MpWriter w;
    mp_msg_begin(&w, MP_MSG_REJECT);
    mp_put_u8(&w, reason);
    mp_put_string(&w, detail);
    send_msg(c, &w);
    c->closing = true;
    c->deadline = mp_now_ms() + 2000;
}

static bool name_taken(const char *name) {
    for (int i = 0; i < MAX_CONNECTIONS; i++) {
        if (s_conn[i].used && s_conn[i].joined && strcmp(s_conn[i].name, name) == 0) {
            return true;
        }
    }
    return false;
}

static bool id_taken(uint8_t id) {
    for (int i = 0; i < MAX_CONNECTIONS; i++) {
        if (s_conn[i].used && s_conn[i].joined && s_conn[i].id == id) {
            return true;
        }
    }
    return false;
}

static void position_message(MpWriter *w, const Connection *from) {
    mp_msg_begin(w, MP_MSG_POSITION);
    mp_put_u8(w, from->id);
    mp_put_position(w, &from->position);
}

static void on_join(Connection *c, MpReader *r) {
    char magic[4], version[MP_VERSION_MAX + 1], name[MP_NAME_MAX + 1];
    uint8_t proof[MP_HASH_SIZE], expected[MP_HASH_SIZE];
    mp_get_bytes(r, magic, 4);
    uint16_t protocol = mp_get_u16(r);
    if (r->bad || memcmp(magic, MP_MAGIC, 4) != 0) {
        drop(c, "not a player");
        return;
    }
    if (protocol != MP_PROTOCOL) {   /* the rest may be laid out differently */
        reject(c, MP_REJECT_PROTOCOL, "", "its game is too old or too new for this server");
        return;
    }
    mp_get_bytes(r, proof, sizeof proof);
    mp_get_string(r, version, sizeof version);
    mp_get_string(r, name, sizeof name);
    if (r->bad || version[0] == '\0') {
        drop(c, "bad login");
        return;
    }
    mp_password_proof(s_password, c->nonce, expected);
    if (!mp_hash_equal(proof, expected)) {
        reject(c, MP_REJECT_PASSWORD, "", "wrong password");
        return;
    }
    int online = player_count();
    if (online > 0 && strcmp(version, s_version) != 0) {
        char log[160];
        snprintf(log, sizeof log, "game version %s, but the players online have %s", version, s_version);
        reject(c, MP_REJECT_VERSION, s_version, log);
        return;
    }
    if (online >= MP_MAX_PLAYERS) {
        reject(c, MP_REJECT_FULL, "", "the server is full");
        return;
    }
    if (online == 0) {
        snprintf(s_version, sizeof s_version, "%s", version);
    }

    /* Two players called "Red": the second one becomes "Red 2". */
    if (name[0] == '\0') {
        snprintf(name, sizeof name, "Player");
    }
    snprintf(c->name, sizeof c->name, "%s", name);
    for (int n = 2; name_taken(c->name); n++) {
        snprintf(c->name, sizeof c->name, "%.*s %d", MP_NAME_MAX - 2, name, n);
    }
    c->id = 0;
    while (id_taken(c->id)) {
        c->id++;
    }
    c->joined = true;
    say("Player joined: %s (%s), %d/%d online, game version %s", c->name, c->address, online + 1,
        MP_MAX_PLAYERS, version);

    MpWriter w;
    mp_msg_begin(&w, MP_MSG_WELCOME);
    mp_put_u8(&w, c->id);
    mp_put_u8(&w, (uint8_t)(online + 1));
    for (int i = 0; i < MAX_CONNECTIONS; i++) {
        if (s_conn[i].used && s_conn[i].joined) {
            mp_put_u8(&w, s_conn[i].id);
            mp_put_string(&w, s_conn[i].name);
        }
    }
    send_msg(c, &w);
    for (int i = 0; i < MAX_CONNECTIONS; i++) {
        if (s_conn[i].used && s_conn[i].joined && s_conn[i].has_position) {
            position_message(&w, &s_conn[i]);
            send_msg(c, &w);
        }
    }
    mp_msg_begin(&w, MP_MSG_JOINED);
    mp_put_u8(&w, c->id);
    mp_put_string(&w, c->name);
    send_to_others(c, &w);
}

static void on_readable(Connection *c) {
    int n = (int)recv(c->sock, (char *)c->in + c->in_len, sizeof c->in - c->in_len, 0);
    if (n <= 0) {
        if (n == 0 || !mp_would_block()) {
            drop(c, "disconnected");
        }
        return;
    }
    c->last_received = mp_now_ms();
    c->in_len += (size_t)n;
    size_t used = 0;
    while (c->used && !c->closing) {
        uint8_t type;
        MpReader body;
        size_t total;
        int r = mp_parse(c->in + used, c->in_len - used, &type, &body, &total);
        if (r == 0) {
            break;
        }
        if (r < 0) {
            drop(c, "invalid data");
            return;
        }
        used += total;
        if (!c->joined) {
            if (type != MP_MSG_JOIN) {
                drop(c, "not a player");
                return;
            }
            on_join(c, &body);
        } else if (type == MP_MSG_POSITION) {
            mp_get_position(&body, &c->position);
            if (body.bad) {
                drop(c, "invalid data");
                return;
            }
            c->has_position = true;
            MpWriter w;
            position_message(&w, c);
            send_to_others(c, &w);
        } else if (type == MP_MSG_LINK) {
            uint8_t targets = mp_get_u8(&body);
            size_t size = (size_t)(body.end - body.p);
            if (body.bad || size == 0 || size > MP_LINK_MAX) {
                drop(c, "invalid data");
                return;
            }
            for (int i = 0; i < MAX_CONNECTIONS; i++) {
                Connection *to = &s_conn[i];
                if (to->used && to->joined && to != c && (targets >> to->id & 1)) {
                    MpWriter w;
                    mp_msg_begin(&w, MP_MSG_LINK);
                    mp_put_u8(&w, c->id);
                    mp_put_bytes(&w, body.p, size);
                    send_msg(to, &w);
                }
            }
        }
        /* PING only proves that the player is there (last_received) */
    }
    if (c->closing) {
        used = c->in_len;   /* nothing more to hear from it */
    }
    memmove(c->in, c->in + used, c->in_len - used);
    c->in_len -= used;
}

static void on_writable(Connection *c) {
#if defined(MSG_NOSIGNAL)
    int n = (int)send(c->sock, (const char *)c->out, c->out_len, MSG_NOSIGNAL);
#else
    int n = (int)send(c->sock, (const char *)c->out, (int)c->out_len, 0);
#endif
    if (n < 0) {
        if (!mp_would_block()) {
            drop(c, "disconnected");
        }
        return;
    }
    memmove(c->out, c->out + n, c->out_len - (size_t)n);
    c->out_len -= (size_t)n;
}

static void on_connection(MpSocket listener) {
    struct sockaddr_storage from;
    socklen_t from_len = sizeof from;
    MpSocket s = accept(listener, (struct sockaddr *)&from, &from_len);
    if (s == MP_BAD_SOCKET) {
        return;
    }
    Connection *c = NULL;
    for (int i = 0; i < MAX_CONNECTIONS && c == NULL; i++) {
        c = s_conn[i].used ? NULL : &s_conn[i];
    }
    if (c == NULL || !mp_set_nonblocking(s)) {
        mp_close(s);
        return;
    }
    memset(c, 0, sizeof *c);
    if (!mp_random(c->nonce, sizeof c->nonce)) {
        say("No random numbers from the system: connection refused");
        mp_close(s);
        return;
    }
    mp_set_nodelay(s);
    char host[56];
    if (getnameinfo((struct sockaddr *)&from, from_len, host, sizeof host, NULL, 0, NI_NUMERICHOST) != 0) {
        snprintf(host, sizeof host, "?");
    }
    snprintf(c->address, sizeof c->address, "%s", strncmp(host, "::ffff:", 7) == 0 ? host + 7 : host);
    c->used = true;
    c->sock = s;
    c->last_received = c->last_ping = mp_now_ms();
    c->deadline = c->last_received + MP_LOGIN_MS;

    MpWriter w;
    mp_msg_begin(&w, MP_MSG_HELLO);
    mp_put_bytes(&w, MP_MAGIC, 4);
    mp_put_u16(&w, MP_PROTOCOL);
    mp_put_bytes(&w, c->nonce, sizeof c->nonce);
    send_msg(c, &w);
}

static void check_times(void) {
    uint64_t now = mp_now_ms();
    for (int i = 0; i < MAX_CONNECTIONS; i++) {
        Connection *c = &s_conn[i];
        if (!c->used) {
            continue;
        }
        if (c->closing ? (c->out_len == 0 || now >= c->deadline) : (!c->joined && now >= c->deadline)) {
            drop(c, "connection too slow");
        } else if (c->joined && now - c->last_received > MP_TIMEOUT_MS) {
            drop(c, "connection lost");
        } else if (c->joined && now - c->last_ping >= MP_PING_MS) {
            c->last_ping = now;
            MpWriter w;
            mp_msg_begin(&w, MP_MSG_PING);
            send_msg(c, &w);
        }
    }
}

/* IPv6 socket that also takes IPv4, or plain IPv4 where IPv6 is disabled. */
static MpSocket open_listener(uint16_t port) {
    for (int v6 = 1; v6 >= 0; v6--) {
        MpSocket s = socket(v6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == MP_BAD_SOCKET) {
            continue;
        }
        int on = 1, off = 0;
#if defined(_WIN32)
        /* On Windows SO_REUSEADDR would let two servers share one port. */
        setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&on, sizeof on);
#else
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof on);
#endif
        struct sockaddr_in6 a6;
        struct sockaddr_in a4;
        memset(&a6, 0, sizeof a6);
        memset(&a4, 0, sizeof a4);
        a6.sin6_family = AF_INET6;
        a6.sin6_port = htons(port);
        a4.sin_family = AF_INET;
        a4.sin_port = htons(port);
        if (v6) {
            setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&off, sizeof off);
        }
        if (bind(s, v6 ? (struct sockaddr *)&a6 : (struct sockaddr *)&a4, v6 ? sizeof a6 : sizeof a4) == 0 &&
            listen(s, 8) == 0 && mp_set_nonblocking(s)) {
            return s;
        }
        mp_close(s);
    }
    return MP_BAD_SOCKET;
}

static void read_password(void) {
    char line[256];
    printf("Choose a password for your server: ");
    fflush(stdout);
    if (fgets(line, sizeof line, stdin) == NULL) {
        return;
    }
    line[strcspn(line, "\r\n")] = '\0';
    snprintf(s_password, sizeof s_password, "%s", strlen(line) > MP_PASSWORD_MAX ? "" : line);
}

int main(int argc, char **argv) {
    long port = MP_DEFAULT_PORT;
    bool usage = argc % 2 == 0;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (strcmp(argv[i], "--port") == 0) {
            port = strtol(argv[i + 1], NULL, 10);
        } else if (strcmp(argv[i], "--password") == 0 && strlen(argv[i + 1]) <= MP_PASSWORD_MAX) {
            snprintf(s_password, sizeof s_password, "%s", argv[i + 1]);
        } else {
            usage = true;
        }
    }
    if (usage || port < 1 || port > 65535) {
        fprintf(stderr, "usage: hgmp_server [--port N] [--password TEXT]   (password: %d characters at most)\n",
                MP_PASSWORD_MAX);
        return 2;
    }
#if defined(_WIN32)
    /* A click in a Windows console selects text and freezes the program. */
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode;
    if (GetConsoleMode(in, &mode)) {
        SetConsoleMode(in, (mode & ~(DWORD)ENABLE_QUICK_EDIT_MODE) | ENABLE_EXTENDED_FLAGS);
    }
#endif
    if (s_password[0] == '\0') {
        read_password();
    }
    if (s_password[0] == '\0' || !mp_printable(s_password)) {
        fprintf(stderr, "The password must be 1 to %d characters: letters without accents, digits, signs.\n",
                MP_PASSWORD_MAX);
        return 2;
    }
    MpSocket listener = mp_net_init() ? open_listener((uint16_t)port) : MP_BAD_SOCKET;
    if (listener == MP_BAD_SOCKET) {
        fprintf(stderr, "Cannot listen on port %ld: another server is probably running already.\n", port);
        return 1;
    }
    say("Server ready on port %ld (TCP), up to %d players. Ctrl+C stops it.", port, MP_MAX_PLAYERS);

    for (;;) {
        fd_set readable, writable;
        FD_ZERO(&readable);
        FD_ZERO(&writable);
        FD_SET(listener, &readable);
        MpSocket max = listener;
        for (int i = 0; i < MAX_CONNECTIONS; i++) {
            Connection *c = &s_conn[i];
            if (c->used) {
                FD_SET(c->sock, &readable);
                if (c->out_len > 0) {
                    FD_SET(c->sock, &writable);
                }
                max = c->sock > max ? c->sock : max;
            }
        }
        struct timeval wait = { 0, 250 * 1000 };
        int n = select((int)max + 1, &readable, &writable, NULL, &wait);
        for (int i = 0; n > 0 && i < MAX_CONNECTIONS; i++) {
            Connection *c = &s_conn[i];
            if (c->used && FD_ISSET(c->sock, &readable)) {
                on_readable(c);
            }
            if (c->used && c->out_len > 0 && FD_ISSET(c->sock, &writable)) {
                on_writable(c);
            }
        }
        if (n > 0 && FD_ISSET(listener, &readable)) {
            on_connection(listener);   /* last: it reuses free slots */
        }
        check_times();
    }
}
