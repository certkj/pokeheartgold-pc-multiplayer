/*
 * mp_common.h - online multiplayer: wire protocol, socket helpers and password
 * proof, shared by the game (mp_client.c) and the server (mp_server.c).
 *
 * One TCP connection per player. Every message is
 *     u16 length (of type + body, little endian), u8 type, body
 * and strings are u8 length + bytes (printable ASCII, no terminator).
 *
 *   server -> client  HELLO    magic "HGMP", u16 protocol, nonce[32]
 *   client -> server  JOIN     magic "HGMP", u16 protocol, proof[32],
 *                              string game version, string player name
 *   server -> client  WELCOME  u8 your id, u8 count, count x (u8 id, string name)
 *                              (everybody online, you included)
 *                  or REJECT   u8 reason (MP_REJECT_*), string detail; then closes
 *   server -> client  JOINED   u8 id, string name   (another player)
 *   server -> client  LEFT     u8 id
 *   client -> server  POSITION an MpPosition (mp_put_position): at every step, turn
 *                              or change of look
 *   server -> client  POSITION u8 id, the same; a new player also gets the last one
 *                              of everybody
 *   client -> server  LINK     u8 targets (bit per player id), 1..MP_LINK_MAX bytes
 *   server -> client  LINK     u8 id of the sender, the same bytes; in order. What
 *                              they mean is between the games (mp_link.c)
 *   both ways         PING     empty, every MP_PING_MS; a side that hears nothing
 *                              for MP_TIMEOUT_MS drops the connection
 *
 * The password never travels: proof = HMAC-SHA256(password, nonce), with a new
 * random nonce for each connection. The rest is not encrypted.
 */
#ifndef PHG_MP_COMMON_H
#define PHG_MP_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mp_position.h"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET MpSocket;
#define MP_BAD_SOCKET INVALID_SOCKET
#else
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
typedef int MpSocket;
#define MP_BAD_SOCKET (-1)
#endif

#define MP_MAGIC        "HGMP"
#define MP_PROTOCOL     3        /* bump when the messages below change */
#define MP_DEFAULT_PORT 7820
#define MP_MAX_PLAYERS  4
#define MP_NAME_MAX     16       /* characters, terminator not included */
#define MP_VERSION_MAX  40
#define MP_PASSWORD_MAX 63
#define MP_MAX_MESSAGE  1024     /* type + body */
#define MP_LINK_MAX     512
#define MP_PING_MS      5000
#define MP_TIMEOUT_MS   20000
#define MP_LOGIN_MS     10000    /* time allowed to log in */

enum {
    MP_MSG_HELLO = 1, MP_MSG_JOIN, MP_MSG_WELCOME, MP_MSG_REJECT,
    MP_MSG_JOINED, MP_MSG_LEFT, MP_MSG_PING, MP_MSG_POSITION,
    MP_MSG_LINK,
};
enum {
    MP_REJECT_PROTOCOL = 1,   /* the server speaks another MP_PROTOCOL */
    MP_REJECT_PASSWORD,
    MP_REJECT_VERSION,        /* detail: the version of the players online */
    MP_REJECT_FULL,
};

/* ------------------------------------------------------------- messages */

/* Builds one message; `bad` is set (and mp_msg_end returns 0) on overflow. */
typedef struct {
    uint8_t data[2 + MP_MAX_MESSAGE];
    size_t  len;
    bool    bad;
} MpWriter;

void   mp_msg_begin(MpWriter *w, uint8_t type);
void   mp_put_u8(MpWriter *w, uint8_t v);
void   mp_put_u16(MpWriter *w, uint16_t v);
void   mp_put_bytes(MpWriter *w, const void *src, size_t n);
void   mp_put_string(MpWriter *w, const char *s);
size_t mp_msg_end(MpWriter *w);   /* fills in the length; bytes to send */

/* Reads a body; `bad` is set by any read past its end (reads give 0 / ""). */
typedef struct {
    const uint8_t *p, *end;
    bool bad;
} MpReader;

uint8_t  mp_get_u8(MpReader *r);
uint16_t mp_get_u16(MpReader *r);
void     mp_get_bytes(MpReader *r, void *dst, size_t n);
/* Always terminated; characters outside printable ASCII become '?'. */
void     mp_get_string(MpReader *r, char *dst, size_t cap);

void     mp_put_position(MpWriter *w, const MpPosition *p);
void     mp_get_position(MpReader *r, MpPosition *p);

/* First complete message of buf[0..len): 1 and its type / body / total size,
 * 0 if more bytes are needed, -1 if the stream is not valid. */
int mp_parse(const uint8_t *buf, size_t len, uint8_t *type, MpReader *body, size_t *total);

/* -------------------------------------------------------------- sockets */

bool     mp_net_init(void);             /* WSAStartup */
void     mp_close(MpSocket s);
bool     mp_set_nonblocking(MpSocket s);
void     mp_set_nodelay(MpSocket s);
bool     mp_would_block(void);          /* the last socket call: retry later */
uint64_t mp_now_ms(void);               /* monotonic */
/* "host", "host:port", "1.2.3.4:port", "::1" or "[::1]:port". */
bool     mp_split_address(const char *address, char *host, size_t host_cap, char port[6]);

/* ------------------------------------------------------------- password */

#define MP_HASH_SIZE 32
bool mp_random(uint8_t *dst, size_t n);
void mp_password_proof(const char *password, const uint8_t nonce[MP_HASH_SIZE], uint8_t out[MP_HASH_SIZE]);
bool mp_hash_equal(const uint8_t a[MP_HASH_SIZE], const uint8_t b[MP_HASH_SIZE]);
bool mp_printable(const char *s);       /* printable ASCII only */

#endif /* PHG_MP_COMMON_H */
