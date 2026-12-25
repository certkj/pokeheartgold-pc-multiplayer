/* mp_ui.c - see mp_ui.h. */
#include "mp_ui.h"
#include "mp_client.h"
#include "platform_pc.h"
#include "ui_pc.h"

#include <stdio.h>
#include <string.h>

#define LINE       10
#define MAX_TOASTS 3
#define TOAST_MS   6000
#define TOAST_COLS 30

enum { F_NAME, F_ADDRESS, F_PASSWORD, F_COUNT };
static const char *const k_labels[F_COUNT] = { "Your name", "Server", "Password" };
static const size_t k_max[F_COUNT] = { 16, 120, 63 };   /* characters */

static char s_field[F_COUNT][128];
static bool s_fields_ready;
static int  s_focus = F_ADDRESS;
static bool s_typing;

static struct { char text[200]; uint64_t until; } s_toast[MAX_TOASTS];
static int s_toasts;

/* ------------------------------------------------------------- messages */

void pc_mp_toast(const char *text) {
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
            pc_mp_toast(text);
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
                pc_mp_toast(text);
            }
            mp_ui_set_typing(false);
            break;
        case MP_EVENT_JOINED:
            snprintf(text, sizeof text, "Player joined: %s", ev.text);
            pc_mp_toast(text);
            break;
        case MP_EVENT_LEFT:
            snprintf(text, sizeof text, "Player left: %s", ev.text);
            pc_mp_toast(text);
            break;
        case MP_EVENT_DISCONNECTED:
            pc_mp_toast(ev.text);
            break;
        }
    }
    mp_client_check_field();
    uint64_t now = pc_os_ms();
    while (s_toasts > 0 && now >= s_toast[0].until) {
        memmove(s_toast, s_toast + 1, sizeof s_toast[0] * --s_toasts);
    }
    return s_toasts > 0;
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
        pc_mp_toast(s_field[F_ADDRESS][0] == '\0' ? "Type the server address first." : "Type the password first.");
        return;
    }
    if (!mp_client_connect(s_field[F_ADDRESS], s_field[F_PASSWORD], s_field[F_NAME])) {
        pc_mp_toast("The last connection is still closing. Try again in a moment.");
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

/* ----------------------------------------------------------- online tab */

static const UiRect k_fields[F_COUNT] = { { 88, 30, 158, 16 }, { 88, 52, 158, 16 }, { 88, 74, 158, 16 } };
static const UiRect k_connect = { 88, 98, 158, 20 };

/* The keyboard types in the fields instead of playing. */
void mp_ui_set_typing(bool typing) {
    load_fields();
    if (typing && !s_typing) {
        SDL_StartTextInput();
    } else if (!typing && s_typing) {
        SDL_StopTextInput();
    }
    s_typing = typing;
}

bool mp_ui_typing(void) {
    return s_typing;
}

/* Connect, cancel or disconnect, whatever the button says. */
static void press_connect(void) {
    if (mp_client_state() != MP_OFFLINE) {
        mp_client_disconnect();
        return;
    }
    load_fields();
    start_connection();
    /* found again next time; not the password: that file is plain text */
    pc_config_set("multiplayer", "name", s_field[F_NAME]);
    pc_config_set("multiplayer", "address", s_field[F_ADDRESS]);
}

void mp_ui_click(int x, int y) {
    bool typing = false;
    if (ui_inside(&k_connect, x, y)) {
        press_connect();
    } else if (mp_client_state() == MP_OFFLINE) {
        for (int i = 0; i < F_COUNT; i++) {
            if (y >= k_fields[i].y && y < k_fields[i].y + k_fields[i].h) {
                s_focus = i;
                typing = true;
            }
        }
    }
    mp_ui_set_typing(typing);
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
        return false;   /* the hotkeys keep working */
    }
    switch (k) {
    case SDLK_ESCAPE:
        mp_ui_set_typing(false);
        break;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        if (ev->key.repeat) {
            break;
        }
        press_connect();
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

/* ------------------------------------------------------------- messages */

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
    ui_box(fb, 4, y, (int)widest * UI_GLYPH + 8, h);
    for (int i = 0; i < lines; i++) {
        ui_print(fb, 8, y + 4 + i * LINE, line[i], len[i], UI_TEXT);
    }
    return y + h + 2;
}

void mp_ui_draw_tab(uint32_t *fb) {
    MpState state = mp_client_state();
    load_fields();
    if (state == MP_ONLINE) {
        MpPlayer players[MP_CLIENT_PLAYERS];
        int me = mp_client_players(players);
        ui_print(fb, 12, 30, "Players online", 99, UI_DIM);
        for (int i = 0, row = 0; i < MP_CLIENT_PLAYERS; i++) {
            if (players[i].online) {
                char text[40];
                snprintf(text, sizeof text, "%s%s", players[i].name, i == me ? " (you)" : "");
                ui_print(fb, 20, 44 + row++ * 12, text, 99, UI_TEXT);
            }
        }
    } else {
        for (int i = 0; i < F_COUNT; i++) {
            const UiRect *r = &k_fields[i];
            const int cols = (r->w - 6) / UI_GLYPH;
            bool here = s_typing && i == s_focus && state == MP_OFFLINE;
            char shown[130];
            snprintf(shown, sizeof shown, "%s", s_field[i]);
            if (i == F_PASSWORD) {
                memset(shown, '*', strlen(shown));
            }
            if (here) {
                strcat(shown, "_");   /* k_max leaves room */
            }
            int n = (int)strlen(shown);
            ui_print(fb, 12, r->y + 4, k_labels[i], 99, here ? UI_TEXT : UI_DIM);
            if (here) {
                ui_fill(fb, r->x - 1, r->y - 1, r->w + 2, r->h + 2, UI_EDGE);
            }
            ui_fill(fb, r->x, r->y, r->w, r->h, UI_FIELD);
            ui_print(fb, r->x + 3, r->y + 4, n > cols ? shown + n - cols : shown, 99, UI_TEXT);
        }
    }
    ui_button(fb, &k_connect, state == MP_ONLINE ? "Disconnect" : state == MP_CONNECTING ? "Cancel" : "Connect",
              state == MP_OFFLINE);
    ui_print(fb, 12, 130,
             state == MP_ONLINE       ? "Connected."
             : state == MP_CONNECTING ? "Connecting..."
             : s_typing               ? "Enter: connect  Esc: stop"
                                      : "Click a line to type in it.",
             30, UI_DIM);
    ui_print(fb, 12, 160, "Everyone needs this version:", 99, UI_DIM);
    ui_print(fb, 12, 174, mp_client_version(), 30, UI_DIM);
}

void mp_ui_draw_messages(uint32_t *fb) {
    int y = 4;
    for (int i = 0; i < s_toasts; i++) {
        y = draw_toast(fb, y, s_toast[i].text);
    }
}
