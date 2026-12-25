/* mp_ui.c - see mp_ui.h. */
#include "mp_ui.h"
#include "mp_client.h"
#include "mp_font.h"
#include "platform_pc.h"

#include <stdio.h>
#include <string.h>

#define GLYPH      8
#define LINE       10
#define MAX_TOASTS 3
#define TOAST_MS   6000
#define TOAST_COLS 30

#define RGB(r, g, b) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | 0xFF000000u)
#define C_TEXT  RGB(255, 255, 255)
#define C_DIM   RGB(170, 180, 200)
#define C_TITLE RGB(255, 210, 90)
#define C_BOX   RGB(16, 22, 40)
#define C_FIELD RGB(44, 56, 92)
#define C_EDGE  RGB(255, 210, 90)

enum { F_NAME, F_ADDRESS, F_PASSWORD, F_COUNT };
static const char *const k_labels[F_COUNT] = { "Your name", "Server", "Password" };
static const size_t k_max[F_COUNT] = { 16, 120, 63 };   /* characters */

static char s_field[F_COUNT][128];
static bool s_fields_ready;
static int  s_focus = F_ADDRESS;
static bool s_open;

static struct { char text[200]; uint64_t until; } s_toast[MAX_TOASTS];
static int s_toasts;

/* ------------------------------------------------------------- messages */

static void toast(const char *text) {
    pc_log("mp: %s", text);
    if (s_toasts == MAX_TOASTS) {
        memmove(s_toast, s_toast + 1, sizeof s_toast[0] * --s_toasts);
    }
    snprintf(s_toast[s_toasts].text, sizeof s_toast[0].text, "%s", text);
    s_toast[s_toasts++].until = pc_os_ms() + TOAST_MS;
}

bool mp_ui_update(void) {
    MpEvent ev;
    while (mp_client_poll(&ev)) {
        char text[200];
        switch (ev.type) {
        case MP_EVENT_CONNECTED:
            snprintf(text, sizeof text, "Connected as %s", ev.text);
            toast(text);
            /* the ones who were already there */
            MpPlayer players[MP_CLIENT_PLAYERS];
            int me = mp_client_players(players);
            int n = 0;
            for (int i = 0; i < MP_CLIENT_PLAYERS; i++) {
                if (players[i].online && i != me) {
                    n += snprintf(text + n, sizeof text - (size_t)n, "%s%s", n == 0 ? "Already here: " : ", ",
                                  players[i].name);
                }
            }
            if (n > 0) {
                toast(text);
            }
            s_open = false;
            break;
        case MP_EVENT_JOINED:
            snprintf(text, sizeof text, "Player joined: %s", ev.text);
            toast(text);
            break;
        case MP_EVENT_LEFT:
            snprintf(text, sizeof text, "Player left: %s", ev.text);
            toast(text);
            break;
        case MP_EVENT_DISCONNECTED:
            toast(ev.text);
            break;
        }
    }
    mp_client_check_field();
    uint64_t now = pc_os_ms();
    while (s_toasts > 0 && now >= s_toast[0].until) {
        memmove(s_toast, s_toast + 1, sizeof s_toast[0] * --s_toasts);
    }
    return s_open || s_toasts > 0;
}

/* ----------------------------------------------------------- connection */

static void load_fields(void) {
    if (s_fields_ready) {
        return;
    }
    s_fields_ready = true;
    const PcConfig *cfg = pc_config();
    snprintf(s_field[F_NAME], sizeof s_field[0], "%s", cfg->mpName);
    snprintf(s_field[F_ADDRESS], sizeof s_field[0], "%s", cfg->mpAddress);
    snprintf(s_field[F_PASSWORD], sizeof s_field[0], "%s", cfg->mpPassword);
}

static void start_connection(void) {
    if (s_field[F_ADDRESS][0] == '\0' || s_field[F_PASSWORD][0] == '\0') {
        toast(s_field[F_ADDRESS][0] == '\0' ? "Type the server address first." : "Type the password first.");
        return;
    }
    if (!mp_client_connect(s_field[F_ADDRESS], s_field[F_PASSWORD], s_field[F_NAME])) {
        toast("The last connection is still closing. Try again in a moment.");
    }
}

void pc_mp_start(const char *address, const char *password, const char *name) {
    load_fields();
    const char *given[F_COUNT] = { name, address, password };
    for (int i = 0; i < F_COUNT; i++) {
        if (given[i] != NULL) {
            snprintf(s_field[i], k_max[i] + 1, "%s", given[i]);
        }
    }
    if (address != NULL) {
        start_connection();
    }
}

/* ---------------------------------------------------------------- panel */

void mp_ui_toggle(void) {
    load_fields();
    s_open = !s_open;
    if (s_open) {
        SDL_StartTextInput();
    }
}

static void type_text(const char *text) {
    char *f = s_field[s_focus];
    size_t n = strlen(f);
    for (; *text != '\0' && n < k_max[s_focus]; text++) {
        if (*text >= 0x20 && *text <= 0x7E) {
            f[n++] = *text;
        }
    }
    f[n] = '\0';
}

bool mp_ui_event(const SDL_Event *ev) {
    if (!s_open) {
        return false;
    }
    bool offline = mp_client_state() == MP_OFFLINE;
    if (ev->type == SDL_TEXTINPUT) {
        if (offline) {
            type_text(ev->text.text);
        }
        return true;
    }
    if (ev->type != SDL_KEYDOWN) {
        return false;
    }
    SDL_Keycode k = ev->key.keysym.sym;
    if (k >= SDLK_F1 && k <= SDLK_F12) {
        return false;   /* F6 closes the panel, the other hotkeys keep working */
    }
    switch (k) {
    case SDLK_ESCAPE:
        s_open = false;
        break;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        if (ev->key.repeat) {
            break;
        }
        if (offline) {
            start_connection();
        } else {
            mp_client_disconnect();
        }
        break;
    case SDLK_TAB:
    case SDLK_DOWN:
        s_focus = (s_focus + 1) % F_COUNT;
        break;
    case SDLK_UP:
        s_focus = (s_focus + F_COUNT - 1) % F_COUNT;
        break;
    case SDLK_BACKSPACE:
        if (offline && s_field[s_focus][0] != '\0') {
            s_field[s_focus][strlen(s_field[s_focus]) - 1] = '\0';
        }
        break;
    case SDLK_v:
        if (offline && (ev->key.keysym.mod & (KMOD_CTRL | KMOD_GUI))) {
            char *clip = SDL_GetClipboardText();
            if (clip != NULL) {
                type_text(clip);
                SDL_free(clip);
            }
        }
        break;
    default:
        break;
    }
    return true;
}

/* -------------------------------------------------------------- drawing */

static void fill(uint32_t *fb, int x0, int y0, int w, int h, uint32_t c) {
    for (int y = y0 < 0 ? 0 : y0; y < y0 + h && y < PC_SCREEN_H; y++) {
        for (int x = x0 < 0 ? 0 : x0; x < x0 + w && x < PC_SCREEN_W; x++) {
            fb[y * PC_SCREEN_W + x] = c;
        }
    }
}

static void print(uint32_t *fb, int x, int y, const char *s, size_t n, uint32_t c) {
    for (size_t i = 0; i < n && s[i] != '\0'; i++, x += GLYPH) {
        const uint8_t *g = k_mp_font[s[i] >= 0x20 && s[i] <= 0x7E ? s[i] - 0x20 : '?' - 0x20];
        for (int row = 0; row < GLYPH; row++) {
            for (int col = 0; col < GLYPH; col++) {
                if (g[row] >> col & 1) {
                    fill(fb, x + col, y + row, 1, 1, c);
                }
            }
        }
    }
}

static void draw_box(uint32_t *fb, int x, int y, int w, int h) {
    fill(fb, x, y, w, h, C_EDGE);
    fill(fb, x + 1, y + 1, w - 2, h - 2, C_BOX);
}

/* Length of the next line of at most `cols` characters, cut at a space. */
static size_t next_line(const char *s, size_t cols) {
    size_t n = strlen(s);
    if (n <= cols) {
        return n;
    }
    for (n = cols; n > 0 && s[n] != ' '; n--) {
    }
    return n > 0 ? n : cols;
}

/* Returns the y below the box. */
static int draw_toast(uint32_t *fb, int y, const char *text) {
    const char *line[8];
    size_t len[8];
    int lines = 0;
    size_t widest = 0;
    for (const char *s = text; *s != '\0' && lines < 8; lines++) {
        line[lines] = s;
        len[lines] = next_line(s, TOAST_COLS);
        widest = len[lines] > widest ? len[lines] : widest;
        s += len[lines];
        while (*s == ' ') {
            s++;
        }
    }
    int h = lines * LINE + 6;
    draw_box(fb, 4, y, (int)widest * GLYPH + 8, h);
    for (int i = 0; i < lines; i++) {
        print(fb, 8, y + 4 + i * LINE, line[i], len[i], C_TEXT);
    }
    return y + h + 2;
}

static void draw_panel(uint32_t *fb) {
    const int x = 6, w = PC_SCREEN_W - 12, h = 114, y = PC_SCREEN_H - h - 4;
    const int tx = x + 8;
    MpState state = mp_client_state();
    draw_box(fb, x, y, w, h);
    print(fb, tx, y + 7, "MULTIPLAYER", 99, C_TITLE);
    if (state == MP_ONLINE) {
        MpPlayer players[MP_CLIENT_PLAYERS];
        int me = mp_client_players(players);
        print(fb, tx, y + 22, "Players online:", 99, C_DIM);
        for (int i = 0, row = 0; i < MP_CLIENT_PLAYERS; i++) {
            if (players[i].online) {
                char text[40];
                snprintf(text, sizeof text, "%s%s", players[i].name, i == me ? " (you)" : "");
                print(fb, tx + 8, y + 36 + row++ * 12, text, 99, C_TEXT);
            }
        }
    } else {
        const int fx = tx + 10 * GLYPH, cols = 18;
        for (int i = 0; i < F_COUNT; i++) {
            int fy = y + 22 + i * 16;
            char shown[128];
            snprintf(shown, sizeof shown, "%s", s_field[i]);
            if (i == F_PASSWORD) {
                memset(shown, '*', strlen(shown));
            }
            if (i == s_focus && state == MP_OFFLINE) {
                strcat(shown, "_");   /* k_max leaves room */
            }
            int n = (int)strlen(shown);
            print(fb, tx, fy + 2, k_labels[i], 99, i == s_focus ? C_TEXT : C_DIM);
            fill(fb, fx - 3, fy - 1, cols * GLYPH + 6, 13, C_FIELD);
            print(fb, fx, fy + 2, n > cols ? shown + n - cols : shown, 99, C_TEXT);
        }
        if (state == MP_CONNECTING) {
            print(fb, tx, y + 74, "Connecting...", 99, C_TITLE);
        }
    }
    print(fb, tx, y + 88,
          state == MP_ONLINE       ? "Enter: disconnect  Esc: close"
          : state == MP_CONNECTING ? "Enter: cancel  Esc: close"
                                   : "Enter: connect  Tab: next",
          29, C_DIM);
    print(fb, tx, y + 101, mp_client_version(), 29, C_DIM);
}

void mp_ui_draw(uint32_t *fb) {
    if (s_open) {
        draw_panel(fb);
    }
    int y = 4;
    for (int i = 0; i < s_toasts; i++) {
        y = draw_toast(fb, y, s_toast[i].text);
    }
}
