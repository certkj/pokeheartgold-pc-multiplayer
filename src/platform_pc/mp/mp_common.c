/* mp_common.c - see mp_common.h. No SDL here: the server does not link it. */
#if defined(_WIN32)
#define _CRT_RAND_S   /* rand_s: the system's random generator */
#endif
#include "mp_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#endif

/* ------------------------------------------------------------- messages */

void mp_msg_begin(MpWriter *w, uint8_t type) {
    w->len = 2;
    w->bad = false;
    mp_put_u8(w, type);
}

void mp_put_bytes(MpWriter *w, const void *src, size_t n) {
    if (w->bad || n > sizeof w->data - w->len) {
        w->bad = true;
        return;
    }
    memcpy(w->data + w->len, src, n);
    w->len += n;
}

void mp_put_u8(MpWriter *w, uint8_t v) {
    mp_put_bytes(w, &v, 1);
}

void mp_put_u16(MpWriter *w, uint16_t v) {
    uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    mp_put_bytes(w, b, 2);
}

void mp_put_string(MpWriter *w, const char *s) {
    size_t n = strlen(s);
    if (n > 255) {
        n = 255;
    }
    mp_put_u8(w, (uint8_t)n);
    mp_put_bytes(w, s, n);
}

size_t mp_msg_end(MpWriter *w) {
    if (w->bad) {
        return 0;
    }
    size_t n = w->len - 2;
    w->data[0] = (uint8_t)n;
    w->data[1] = (uint8_t)(n >> 8);
    return w->len;
}

void mp_get_bytes(MpReader *r, void *dst, size_t n) {
    if (r->bad || n > (size_t)(r->end - r->p)) {
        r->bad = true;
        memset(dst, 0, n);
        return;
    }
    memcpy(dst, r->p, n);
    r->p += n;
}

uint8_t mp_get_u8(MpReader *r) {
    uint8_t v;
    mp_get_bytes(r, &v, 1);
    return v;
}

uint16_t mp_get_u16(MpReader *r) {
    uint8_t b[2];
    mp_get_bytes(r, b, 2);
    return (uint16_t)(b[0] | b[1] << 8);
}

void mp_get_string(MpReader *r, char *dst, size_t cap) {
    char tmp[256];
    size_t n = mp_get_u8(r);
    mp_get_bytes(r, tmp, n);
    if (r->bad) {
        n = 0;
    }
    if (n > cap - 1) {
        n = cap - 1;
    }
    for (size_t i = 0; i < n; i++) {
        dst[i] = tmp[i] >= 0x20 && tmp[i] <= 0x7E ? tmp[i] : '?';
    }
    dst[n] = '\0';
}

void mp_put_position(MpWriter *w, const MpPosition *p) {
    mp_put_u16(w, p->map);
    mp_put_u16(w, p->x);
    mp_put_u16(w, p->z);
    mp_put_u16(w, (uint16_t)p->y);
    mp_put_u16(w, (uint16_t)((uint32_t)p->y >> 16));
    mp_put_u8(w, p->dir);
    mp_put_u8(w, p->move);
    mp_put_u8(w, (uint8_t)((p->gender & 1) | p->state << 1));
    mp_put_u16(w, p->monSpecies);
    mp_put_u8(w, p->monForm);
    mp_put_u8(w, (uint8_t)((p->monShiny & 1) | p->monGender << 1));
    mp_put_u16(w, p->monX);
    mp_put_u16(w, p->monZ);
}

void mp_get_position(MpReader *r, MpPosition *p) {
    p->map = mp_get_u16(r);
    p->x = mp_get_u16(r);
    p->z = mp_get_u16(r);
    uint32_t y = mp_get_u16(r);
    y |= (uint32_t)mp_get_u16(r) << 16;
    p->y = (int32_t)y;
    p->dir = mp_get_u8(r);
    p->move = mp_get_u8(r);
    uint8_t look = mp_get_u8(r);
    p->gender = look & 1;
    p->state = look >> 1;
    p->monSpecies = mp_get_u16(r);
    p->monForm = mp_get_u8(r);
    look = mp_get_u8(r);
    p->monShiny = look & 1;
    p->monGender = look >> 1;
    p->monX = mp_get_u16(r);
    p->monZ = mp_get_u16(r);
}

int mp_parse(const uint8_t *buf, size_t len, uint8_t *type, MpReader *body, size_t *total) {
    if (len < 2) {
        return 0;
    }
    size_t n = (size_t)(buf[0] | buf[1] << 8);
    if (n < 1 || n > MP_MAX_MESSAGE) {
        return -1;
    }
    if (len < 2 + n) {
        return 0;
    }
    *type = buf[2];
    body->p = buf + 3;
    body->end = buf + 2 + n;
    body->bad = false;
    *total = 2 + n;
    return 1;
}

/* -------------------------------------------------------------- sockets */

bool mp_net_init(void) {
#if defined(_WIN32)
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
#else
    signal(SIGPIPE, SIG_IGN);   /* a closed connection is an error code, not a signal */
    return true;
#endif
}

void mp_close(MpSocket s) {
#if defined(_WIN32)
    closesocket(s);
#else
    close(s);
#endif
}

bool mp_set_nonblocking(MpSocket s) {
#if defined(_WIN32)
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0;
#else
    int flags = fcntl(s, F_GETFL, 0);
    return flags >= 0 && fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

void mp_set_nodelay(MpSocket s) {
    int on = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof on);
}

bool mp_would_block(void) {
#if defined(_WIN32)
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EINTR;
#endif
}

uint64_t mp_now_ms(void) {
#if defined(_WIN32)
    return GetTickCount64();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
#endif
}

bool mp_split_address(const char *address, char *host, size_t host_cap, char port[6]) {
    const char *start = address, *end, *p = NULL;   /* p: the port */
    if (*address == '[') {
        start = address + 1;
        end = strchr(start, ']');
        if (end == NULL || (end[1] != '\0' && end[1] != ':')) {
            return false;
        }
        p = end[1] == ':' ? end + 2 : NULL;
    } else {
        end = strchr(address, ':');
        if (end == NULL || strchr(end + 1, ':') != NULL) {
            end = address + strlen(address);   /* no port, or a bare IPv6 address */
        } else {
            p = end + 1;
        }
    }
    size_t n = (size_t)(end - start);
    if (n == 0 || n >= host_cap) {
        return false;
    }
    long v = MP_DEFAULT_PORT;
    if (p != NULL) {
        char *rest;
        v = strtol(p, &rest, 10);
        if (*p < '0' || *p > '9' || *rest != '\0' || v < 1 || v > 65535) {
            return false;
        }
    }
    memcpy(host, start, n);
    host[n] = '\0';
    snprintf(port, 6, "%u", (unsigned)(v & 0xFFFF));
    return true;
}

/* ------------------------------------------------------------- password */

bool mp_random(uint8_t *dst, size_t n) {
#if defined(_WIN32)
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (rand_s(&v) != 0) {
            return false;
        }
        dst[i] = (uint8_t)v;
    }
    return true;
#else
    FILE *f = fopen("/dev/urandom", "rb");
    bool ok = f != NULL && fread(dst, 1, n, f) == n;
    if (f != NULL) {
        fclose(f);
    }
    return ok;
#endif
}

/* SHA-256 (FIPS 180-4) of the concatenation of two buffers. */
static uint32_t ror(uint32_t x, int n) {
    return x >> n | x << (32 - n);
}

static void sha256_block(uint32_t h[8], const uint8_t *p) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    };
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++) {
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t a = w[i - 15], b = w[i - 2];
        w[i] = w[i - 16] + (ror(a, 7) ^ ror(a, 18) ^ a >> 3) + w[i - 7] + (ror(b, 17) ^ ror(b, 19) ^ b >> 10);
    }
    memcpy(v, h, sizeof v);
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = v[7] + (ror(v[4], 6) ^ ror(v[4], 11) ^ ror(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
        uint32_t t2 = (ror(v[0], 2) ^ ror(v[0], 13) ^ ror(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof v[0]);
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) {
        h[i] += v[i];
    }
}

static void sha256(const uint8_t *a, size_t na, const uint8_t *b, size_t nb, uint8_t out[MP_HASH_SIZE]) {
    uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    uint8_t block[64];
    size_t fill = 0, total = na + nb;
    for (size_t i = 0; i < total; i++) {
        block[fill++] = i < na ? a[i] : b[i - na];
        if (fill == 64) {
            sha256_block(h, block);
            fill = 0;
        }
    }
    block[fill++] = 0x80;
    if (fill > 56) {
        memset(block + fill, 0, 64 - fill);
        sha256_block(h, block);
        fill = 0;
    }
    memset(block + fill, 0, 64 - fill);
    uint64_t bits = (uint64_t)total * 8;
    for (int i = 0; i < 8; i++) {
        block[63 - i] = (uint8_t)(bits >> (8 * i));
    }
    sha256_block(h, block);
    for (int i = 0; i < 32; i++) {
        out[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
    }
}

/* HMAC-SHA256 (RFC 2104), key = password, message = nonce. */
void mp_password_proof(const char *password, const uint8_t nonce[MP_HASH_SIZE], uint8_t out[MP_HASH_SIZE]) {
    uint8_t key[64] = { 0 }, inner[64], outer[64], h[MP_HASH_SIZE];
    size_t n = strlen(password);
    if (n > sizeof key) {
        sha256((const uint8_t *)password, n, NULL, 0, key);
    } else {
        memcpy(key, password, n);
    }
    for (int i = 0; i < 64; i++) {
        inner[i] = key[i] ^ 0x36;
        outer[i] = key[i] ^ 0x5C;
    }
    sha256(inner, sizeof inner, nonce, MP_HASH_SIZE, h);
    sha256(outer, sizeof outer, h, sizeof h, out);
}

bool mp_hash_equal(const uint8_t a[MP_HASH_SIZE], const uint8_t b[MP_HASH_SIZE]) {
    uint8_t diff = 0;
    for (int i = 0; i < MP_HASH_SIZE; i++) {
        diff |= a[i] ^ b[i];
    }
    return diff == 0;
}

bool mp_printable(const char *s) {
    for (; *s != '\0'; s++) {
        if (*s < 0x20 || *s > 0x7E) {
            return false;
        }
    }
    return true;
}
