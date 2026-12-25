/* ui_pc.c - see ui_pc.h. The Online tab is in mp/mp_ui.c. */
#include "ui_pc.h"
#include "mp/mp_font.h"
#include "mp/mp_ui.h"
#include "platform_pc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { TAB_SETTINGS, TAB_CONTROLS, TAB_ONLINE, TAB_COUNT };
static const char *const k_tabs[TAB_COUNT] = { "Settings", "Controls", "Online" };
#define TAB_H 20

static int  s_tab;
static bool s_open;         /* over the top screen */
static bool s_pressed;      /* the left button went down in the area */
static bool s_on_slider;

/* -------------------------------------------------------------- drawing */

bool ui_inside(const UiRect *r, int x, int y) {
    return x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h;
}

void ui_fill(uint32_t *fb, int x0, int y0, int w, int h, uint32_t c) {
    for (int y = y0 < 0 ? 0 : y0; y < y0 + h && y < PC_SCREEN_H; y++) {
        for (int x = x0 < 0 ? 0 : x0; x < x0 + w && x < PC_SCREEN_W; x++) {
            fb[y * PC_SCREEN_W + x] = c;
        }
    }
}

void ui_print(uint32_t *fb, int x, int y, const char *s, size_t n, uint32_t c) {
    for (size_t i = 0; i < n && s[i] != '\0'; i++, x += UI_GLYPH) {
        const uint8_t *g = k_mp_font[s[i] >= 0x20 && s[i] <= 0x7E ? s[i] - 0x20 : '?' - 0x20];
        for (int row = 0; row < UI_GLYPH; row++) {
            for (int col = 0; col < UI_GLYPH; col++) {
                if (g[row] >> col & 1) {
                    ui_fill(fb, x + col, y + row, 1, 1, c);
                }
            }
        }
    }
}

void ui_box(uint32_t *fb, int x, int y, int w, int h) {
    ui_fill(fb, x, y, w, h, UI_EDGE);
    ui_fill(fb, x + 1, y + 1, w - 2, h - 2, UI_BOX);
}

void ui_button(uint32_t *fb, const UiRect *r, const char *label, bool lit) {
    ui_fill(fb, r->x, r->y, r->w, r->h, lit ? UI_TITLE : UI_FIELD);
    ui_print(fb, r->x + (r->w - (int)strlen(label) * UI_GLYPH) / 2, r->y + (r->h - UI_GLYPH + 1) / 2, label, 99,
             lit ? UI_BOX : UI_TEXT);
}

/* ------------------------------------------------------------- settings */

static const UiRect k_slider = { 12, 44, 168, 16 };
static const UiRect k_mute = { 192, 42, 54, 20 };
static const UiRect k_speed[3] = { { 12, 84, 74, 20 }, { 91, 84, 74, 20 }, { 170, 84, 74, 20 } };
static const char *const k_speed_names[3] = { "Original", "Fast", "Instant" };
static const char *const k_speed_values[3] = { "original", "fast", "instant" };
static const UiRect k_exp[2] = { { 134, 118, 52, 20 }, { 192, 118, 52, 20 } };
static const UiRect k_full[2] = { { 134, 150, 52, 20 }, { 192, 150, 52, 20 } };

static void save_volume(int volume) {
    char text[8];
    snprintf(text, sizeof text, "%d", volume);
    pc_config_set("options", "volume", text);
}

static int s_volume = -1;   /* while dragging; the file is written at the end */

static void drag_volume(int x) {
    s_volume = (x - k_slider.x) * 100 / (k_slider.w - 1);
    s_volume = s_volume < 0 ? 0 : s_volume > 100 ? 100 : s_volume;
    pc_audio_set_volume(s_volume);
    pc_audio_set_muted(false);
}

static void click_settings(int x, int y) {
    if (ui_inside(&k_slider, x, y)) {
        s_on_slider = true;
        drag_volume(x);
    } else if (ui_inside(&k_mute, x, y)) {
        pc_audio_set_muted(!pc_audio_muted());
    }
    for (int i = 0; i < 3; i++) {
        if (ui_inside(&k_speed[i], x, y)) pc_config_set("options", "text_speed", k_speed_values[i]);
    }
    for (int i = 0; i < 2; i++) {
        if (ui_inside(&k_exp[i], x, y)) pc_config_set("options", "exp_all", i == 0 ? "1" : "0");
        if (ui_inside(&k_full[i], x, y) && pc_gfx_fullscreen() != (i == 0)) pc_gfx_toggle_fullscreen();
    }
}

static void draw_settings(uint32_t *fb) {
    const PcConfig *cfg = pc_config();
    char text[24];
    int volume = s_volume >= 0 ? s_volume : cfg->volume;
    bool muted = pc_audio_muted();
    snprintf(text, sizeof text, "Volume  %d%%", volume);
    ui_print(fb, 12, 30, text, 99, UI_TEXT);
    int knob = k_slider.x + volume * (k_slider.w - 1) / 100;
    ui_fill(fb, k_slider.x, k_slider.y + 5, k_slider.w, 6, UI_FIELD);
    ui_fill(fb, k_slider.x, k_slider.y + 5, knob - k_slider.x, 6, muted ? UI_DIM : UI_TITLE);
    ui_fill(fb, knob - 3, k_slider.y, 7, k_slider.h, UI_TEXT);
    ui_button(fb, &k_mute, muted ? "Muted" : "Mute", muted);
    ui_print(fb, 12, 71, "Dialogue speed", 99, UI_TEXT);
    for (int i = 0; i < 3; i++) {
        ui_button(fb, &k_speed[i], k_speed_names[i], cfg->textSpeed == i);
    }
    ui_print(fb, 12, 124, "Exp. All", 99, UI_TEXT);
    ui_print(fb, 12, 156, "Full screen", 99, UI_TEXT);
    for (int i = 0; i < 2; i++) {
        ui_button(fb, &k_exp[i], i == 0 ? "On" : "Off", cfg->expAll == (i == 0));
        ui_button(fb, &k_full[i], i == 0 ? "On" : "Off", pc_gfx_fullscreen() == (i == 0));
    }
}

/* ------------------------------------------------------------- controls */

/* The first key bound, short enough for the list. */
static void key_name(int32_t key, char *out, size_t n) {
    const char *name = key != 0 ? SDL_GetKeyName(key) : "-";
    static const char *const shorter[][2] = {
        { "Return", "Enter" }, { "Right Shift", "RShift" }, { "Left Shift", "LShift" }, { "Right Ctrl", "RCtrl" },
        { "Left Ctrl", "LCtrl" }, { "Escape", "Esc" }, { "Backspace", "Bksp" },
    };
    for (size_t i = 0; i < SDL_arraysize(shorter); i++) {
        if (strcmp(name, shorter[i][0]) == 0) name = shorter[i][1];
    }
    snprintf(out, n, "%.6s", name);
}

typedef struct { const char *label; bool hotkey; int index; } Control;
static const Control k_controls[2][12] = {
    { { "A", false, 0 }, { "B", false, 1 }, { "X", false, 10 }, { "Y", false, 11 }, { "L", false, 9 }, { "R", false, 8 },
      { "Start", false, 3 }, { "Select", false, 2 }, { "Up", false, 6 }, { "Down", false, 7 }, { "Left", false, 5 },
      { "Right", false, 4 } },
    { { "Speed up", true, PC_HOTKEY_FAST_FORWARD }, { "Stay fast", true, PC_HOTKEY_FAST_FORWARD_TOGGLE },
      { "Mute", true, PC_HOTKEY_MUTE }, { "Online", true, PC_HOTKEY_MULTIPLAYER }, { "Filter", true, PC_HOTKEY_FILTER },
      { "Screens", true, PC_HOTKEY_SWAP_SCREENS }, { "Full", true, PC_HOTKEY_FULLSCREEN },
      { "Picture", true, PC_HOTKEY_SCREENSHOT } },
};
static const int k_control_count[2] = { 12, 8 };
static const UiRect k_columns[2] = { { 8, 42, 116, 12 * 12 }, { 128, 42, 122, 8 * 12 } };
static const UiRect k_pages[2] = { { 8, 23, 116, 15 }, { 128, 23, 122, 15 } };
static const char *const k_page_names[2] = { "Keyboard", "Controller" };
static int s_page;   /* 1: the buttons of a gamepad */
static const UiRect k_reset = { 132, 168, 112, 18 };
static const Control *s_waiting;   /* the next key pressed is for this one */
static bool s_refused;

static void click_controls(int x, int y) {
    const Control *was = s_waiting;
    s_waiting = NULL;
    s_refused = false;
    for (int i = 0; i < 2; i++) {
        if (ui_inside(&k_pages[i], x, y)) s_page = i;
    }
    for (int c = 0; c < (s_page == 0 ? 2 : 1); c++) {
        if (ui_inside(&k_columns[c], x, y)) {
            const Control *k = &k_controls[c][(y - k_columns[c].y) / 12];
            s_waiting = k != was ? k : NULL;
        }
    }
    if (ui_inside(&k_reset, x, y)) {
        pc_config_reset_controls();
    }
}

/* True when the event was the key waited for. */
static bool control_event(const SDL_Event *ev) {
    int pad = -1;
    switch (ev->type) {
    case SDL_KEYDOWN:
        if (ev->key.repeat) {
            return true;
        }
        if (s_page == 1) {   /* Esc: changed their mind; other keys play on */
            if (ev->key.keysym.sym != SDLK_ESCAPE) return false;
            s_waiting = NULL;
            return true;
        }
        if (ev->key.keysym.sym != SDLK_ESCAPE && !pc_config_bind_key(s_waiting->hotkey, s_waiting->index, ev->key.keysym.sym)) {
            s_refused = true;
            return true;
        }
        s_waiting = NULL;
        return true;
    case SDL_CONTROLLERBUTTONDOWN:
        pad = ev->cbutton.button;
        break;
    case SDL_CONTROLLERAXISMOTION:
        if (ev->caxis.value > 16000 && ev->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT) pad = PC_PAD_TRIGGER_LEFT;
        if (ev->caxis.value > 16000 && ev->caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) pad = PC_PAD_TRIGGER_RIGHT;
        break;
    default:
        break;
    }
    if (pad < 0 || s_page != 1) {
        return false;
    }
    pc_config_bind_pad(s_waiting->index, pad);
    pc_input_ignore_pads();   /* this press is not for the game */
    s_waiting = NULL;
    return true;
}

static const char *pad_button_name(int button) {
    static const char *const names[] = { "A", "B", "X", "Y", "Back", "Guide", "Start", "L3", "R3", "LB", "RB",
                                         "Up", "Down", "Left", "Right" };
    return button == PC_PAD_TRIGGER_LEFT ? "LT" : button == PC_PAD_TRIGGER_RIGHT ? "RT"
         : button >= 0 && button < (int)SDL_arraysize(names) ? names[button] : button >= 0 ? "Extra" : "-";
}

static void draw_controls(uint32_t *fb) {
    const PcConfig *cfg = pc_config();
    char name[8];
    for (int i = 0; i < 2; i++) ui_button(fb, &k_pages[i], k_page_names[i], s_page == i);
    if (s_page == 1) {
        const char *pad = pc_input_pad_name();
        if (pad != NULL) {
            ui_print(fb, 132, 46, "Connected:", 99, UI_DIM);
            for (int i = 0; i < 3 && i * 14 < (int)strlen(pad); i++) ui_print(fb, 132, 58 + i * 10, pad + i * 14, 14, UI_TEXT);
        } else {
            ui_print(fb, 132, 46, "No controller", 99, UI_TITLE);
            ui_print(fb, 132, 58, "found. Plug it", 99, UI_DIM);
            ui_print(fb, 132, 68, "in and it will", 99, UI_DIM);
            ui_print(fb, 132, 78, "show up here.", 99, UI_DIM);
        }
        ui_print(fb, 132, 106, "The left stick", 99, UI_DIM);
        ui_print(fb, 132, 116, "also moves you.", 99, UI_DIM);
    }
    for (int c = 0; c < (s_page == 0 ? 2 : 1); c++) {
        for (int i = 0; i < k_control_count[c]; i++) {
            const Control *k = &k_controls[c][i];
            int y = 44 + i * 12;
            if (k == s_waiting) {
                ui_fill(fb, k_columns[c].x, y - 2, k_columns[c].w, 12, UI_FIELD);
                snprintf(name, sizeof name, "?");
            } else if (s_page == 1) {
                snprintf(name, sizeof name, "%s", pad_button_name(cfg->pad[k->index][0]));
            } else {
                key_name(k->hotkey ? cfg->hotkeys[k->index][0] : cfg->keys[k->index][0], name, sizeof name);
            }
            ui_print(fb, k_columns[c].x + 4, y, k->label, 99, UI_DIM);
            ui_print(fb, c == 0 ? 68 : 208, y, name, c == 0 ? 6 : 5, k == s_waiting ? UI_TITLE : UI_TEXT);
        }
    }
    if (s_waiting != NULL) {
        ui_print(fb, 132, 154, s_refused ? "Another key" : s_page == 1 ? "Press a button" : "Press a key", 99, UI_TITLE);
    } else {
        ui_print(fb, 132, 154, "Click to edit", 99, UI_DIM);
    }
    ui_button(fb, &k_reset, "Reset all", false);
}

/* ----------------------------------------------------------------- area */

static bool shown(void) {
    return s_open || pc_gfx_layout() == PC_LAYOUT_LARGE_TOP;
}

bool ui_over_top(void) {
    return s_open && pc_gfx_layout() != PC_LAYOUT_LARGE_TOP;
}

void ui_toggle_online(void) {
    bool here = shown() && s_tab == TAB_ONLINE && (s_open || mp_ui_typing());
    s_open = !here && pc_gfx_layout() != PC_LAYOUT_LARGE_TOP;
    mp_ui_set_typing(!here);
    if (!here) {
        s_tab = TAB_ONLINE;
    }
}

static void press(int x, int y) {
    if (y < TAB_H) {
        s_waiting = NULL;
        s_tab = x * TAB_COUNT / PC_SCREEN_W;
        mp_ui_set_typing(false);
        return;
    }
    switch (s_tab) {
    case TAB_SETTINGS: click_settings(x, y); break;
    case TAB_CONTROLS: click_controls(x, y); break;
    case TAB_ONLINE:   mp_ui_click(x, y); break;
    default:           break;
    }
}

static void release(void) {
    s_pressed = false;
    if (s_on_slider) {
        s_on_slider = false;
        save_volume(s_volume);
        s_volume = -1;
    }
}

bool ui_event(const SDL_Event *ev) {
    int x, y;
    if (s_tab == TAB_ONLINE && mp_ui_typing() && shown() && mp_ui_event(ev)) {
        return true;
    }
    if (s_waiting != NULL && shown() && s_tab == TAB_CONTROLS && control_event(ev)) {
        return true;
    }
    switch (ev->type) {
    case SDL_KEYDOWN:
        if (ui_over_top() && ev->key.keysym.sym == SDLK_ESCAPE) {
            s_open = false;
            return true;
        }
        return false;
    case SDL_MOUSEBUTTONDOWN:
        if (ev->button.button != SDL_BUTTON_LEFT) {
            return false;
        }
        if (!shown() || !pc_gfx_window_to_ui(ev->button.x, ev->button.y, &x, &y)) {
            mp_ui_set_typing(false);   /* back to the game */
            s_waiting = NULL;
            return false;
        }
        s_pressed = true;
        press(x, y);
        return true;
    case SDL_MOUSEMOTION:
        if (s_on_slider) {
            pc_gfx_window_to_ui(ev->motion.x, ev->motion.y, &x, &y);   /* also outside of the area */
            drag_volume(x);
        }
        return s_pressed;
    case SDL_MOUSEBUTTONUP:
        if (ev->button.button != SDL_BUTTON_LEFT || !s_pressed) {
            return false;
        }
        release();
        return true;
    default:
        return false;
    }
}

/* Test hook: PHG_TEST_UI=FRAME:X:Y[:X2],... clicks in the area at these
 * displayed frames, and drags to X2 when given. */
static void test_clicks(void) {
    static const char *s_next;
    static long s_frame;
    if (s_frame++ == 0) {
        s_next = getenv("PHG_TEST_UI");
    }
    while (s_next != NULL && *s_next != '\0') {
        long frame;
        int x, y, x2, n = sscanf(s_next, "%ld:%d:%d:%d", &frame, &x, &y, &x2);
        if (n < 3 || frame > s_frame) {
            break;
        }
        press(x, y);
        if (n == 4 && s_on_slider) {
            drag_volume(x2);
        }
        release();
        s_next = strchr(s_next, ',');
        if (s_next != NULL) {
            s_next++;
        }
    }
}

void ui_draw(uint32_t *fb) {
    test_clicks();
    ui_fill(fb, 0, 0, PC_SCREEN_W, PC_SCREEN_H, UI_BOX);
    for (int i = 0; i < TAB_COUNT; i++) {
        int x0 = (i * PC_SCREEN_W + TAB_COUNT - 1) / TAB_COUNT, x1 = ((i + 1) * PC_SCREEN_W + TAB_COUNT - 1) / TAB_COUNT;
        if (i != s_tab) {
            ui_fill(fb, x0, 0, x1 - x0, TAB_H, UI_FIELD);
        }
        ui_print(fb, x0 + (x1 - x0 - (int)strlen(k_tabs[i]) * UI_GLYPH) / 2, 7, k_tabs[i], 99,
                 i == s_tab ? UI_TITLE : UI_DIM);
    }
    switch (s_tab) {
    case TAB_SETTINGS: draw_settings(fb); break;
    case TAB_CONTROLS: draw_controls(fb); break;
    default:           mp_ui_draw_tab(fb); break;
    }
}
