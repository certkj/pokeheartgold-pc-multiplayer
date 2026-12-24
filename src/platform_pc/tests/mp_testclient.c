/*
 * mp_testclient.c - the game's multiplayer client without the game, for
 * tools/pc_port/mp_test.py.
 *
 * Usage: phg_mp_testclient ADDRESS PASSWORD NAME
 * Prints one line per event; leaves when its standard input closes or when it
 * is disconnected. "phg_mp_testclient --proof PASSWORD" prints the password
 * proof for an all-zero nonce.
 */
#include "../mp/mp_common.h"
#include "../mp/mp_client.h"

#include <stdio.h>
#include <string.h>

#define SDL_MAIN_HANDLED
#include <SDL.h>

static SDL_atomic_t s_stop;

static int wait_stdin(void *unused) {
    (void)unused;
    while (getchar() != EOF) {
    }
    SDL_AtomicSet(&s_stop, 1);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--proof") == 0) {
        uint8_t nonce[MP_HASH_SIZE] = { 0 }, proof[MP_HASH_SIZE];
        mp_password_proof(argv[2], nonce, proof);
        for (int i = 0; i < MP_HASH_SIZE; i++) {
            printf("%02x", proof[i]);
        }
        putchar('\n');
        return 0;
    }
    if (argc != 4 || !mp_client_connect(argv[1], argv[2], argv[3])) {
        return 2;
    }
    SDL_DetachThread(SDL_CreateThread(wait_stdin, "stdin", NULL));
    static const char *const names[] = { "CONNECTED", "JOINED", "LEFT", "DISCONNECTED" };
    for (;;) {
        MpEvent ev;
        while (mp_client_poll(&ev)) {
            printf("%s %d %s\n", names[ev.type], ev.id, ev.text);
            fflush(stdout);
            if (ev.type == MP_EVENT_DISCONNECTED) {
                return 0;
            }
        }
        if (SDL_AtomicGet(&s_stop)) {
            mp_client_disconnect();
        }
        SDL_Delay(5);
    }
}
