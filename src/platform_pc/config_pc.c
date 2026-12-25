/*
 * config_pc.c - user settings: config.ini (keys, gamepad, hotkeys, options).
 *
 * Looked up in this order: $PHG_CONFIG, ./config.ini, then next to the
 * executable. If none exists, a commented default file is written next to the
 * executable so that players can discover and edit it.
 *
 * Format (case-insensitive names, several bindings separated by commas):
 *   [keyboard]   A = X          key names as SDL writes them ("Return",
 *                               "Right Shift", "Keypad 8", "F5"...)
 *   [gamepad]    A = b          SDL controller buttons (a, b, x, y, back,
 *                               start, leftshoulder, rightshoulder, dpup...)
 *                               plus lefttrigger / righttrigger
 *   [hotkeys]    FastForward = Tab ...
 *   [options]    fast_forward_speed = 4   (0 = as fast as possible)
 *                rom_dir = D:\roms        (where to look for the player's ROM)
 *   [display]    fullscreen, layout (stacked / side_by_side), window_scale
 *   [multiplayer] name, address, password   (what the F6 panel shows at start)
 */
#include "platform_pc.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

static PcConfig s_cfg;
static char     s_path[1024];

static const char *const s_button_names[PC_BUTTON_COUNT] = {
    "A", "B", "Select", "Start", "Right", "Left", "Up", "Down", "R", "L", "X", "Y",
};

static const char *const s_hotkey_names[PC_HOTKEY_COUNT] = {
    "Quit", "SwapScreens", "Lid", "Fullscreen", "FastForward", "FastForwardToggle", "Mute", "Screenshot", "Filter",
    "Multiplayer",
};

static const char *const k_text_speeds[3] = { "original", "fast", "instant" };

static const char *const s_default_ini =
    "; Pokemon HeartGold / SoulSilver - PC port settings\n"
    "; Several keys can be bound to one button: separate them with commas.\n"
    "; Key names: as SDL names them (A..Z, 0..9, Up, Down, Left, Right, Return,\n"
    "; Space, Tab, Backspace, Left Shift, Right Shift, Left Ctrl, F1..F12,\n"
    "; Keypad 0..9, Comma...). They can also be changed in the game: Controls tab,\n"
    "; click a line, press the new key. Delete this file to get the defaults back.\n"
    "\n"
    "[keyboard]\n"
    "A = X\n"
    "B = Z\n"
    "X = S\n"
    "Y = A\n"
    "L = Q\n"
    "R = W\n"
    "Start = Return\n"
    "Select = Right Shift, Backspace\n"
    "Up = Up\n"
    "Down = Down\n"
    "Left = Left\n"
    "Right = Right\n"
    "\n"
    "; Gamepad: SDL button names (a b x y back start leftshoulder rightshoulder\n"
    "; dpup dpdown dpleft dpright leftstick rightstick lefttrigger righttrigger).\n"
    "; Default: Nintendo positional layout (east button = A, south = B).\n"
    "[gamepad]\n"
    "A = b\n"
    "B = a\n"
    "X = y\n"
    "Y = x\n"
    "L = leftshoulder, lefttrigger\n"
    "R = rightshoulder, righttrigger\n"
    "Start = start\n"
    "Select = back\n"
    "Up = dpup\n"
    "Down = dpdown\n"
    "Left = dpleft\n"
    "Right = dpright\n"
    "\n"
    "[hotkeys]\n"
    "SwapScreens = F9\n"
    "Lid = F10\n"
    "Fullscreen = F11\n"
    "; held down\n"
    "FastForward = Tab\n"
    "; press once to turn on, again to turn off\n"
    "FastForwardToggle = F8\n"
    "Mute = M\n"
    "Screenshot = F12\n"
    "; cycles the picture filter\n"
    "Filter = F7\n"
    "; opens the online multiplayer panel\n"
    "Multiplayer = F6\n"
    "\n"
    "[options]\n"
    "; speed while fast-forwarding: 2..10 times, 0 = as fast as possible\n"
    "fast_forward_speed = 4\n"
    "; gamepad analog stick acts as the D-pad (1 = yes)\n"
    "analog_stick_dpad = 1\n"
    "; language: auto (the language of your ROM), fr, en. English comes from\n"
    "; the game's source (pc_data/en), the rest from your ROM.\n"
    "language = auto\n"
    "; folder holding your ROMs (.nds), searched when no ROM sits next to the\n"
    "; game and its data is not extracted yet. The right ROM is picked from its\n"
    "; header (game code), whatever the file is called. Empty: not used.\n"
    "; Example: rom_dir = D:\\Games\\roms\n"
    "rom_dir =\n"
    "; the next ones can also be changed in the game, with the mouse\n"
    "; sound volume, 0 to 100\n"
    "volume = 100\n"
    "; dialogue speed: original (the TEXT SPEED of the game's options), fast, instant\n"
    "text_speed = fast\n"
    "; Exp. All (1 = yes): the whole team gains Exp. Points, not only who fought\n"
    "exp_all = 1\n"
    "\n"
    "[display]\n"
    "; start in fullscreen (1 = yes); F11 switches at any time\n"
    "fullscreen = 0\n"
    "; screens (F9 switches at any time):\n"
    ";   large_top    big top screen, touch screen and settings at its right\n"
    ";   stacked      top above bottom, like the DS\n"
    ";   side_by_side both screens the same size, next to each other\n"
    "layout = large_top\n"
    "; 1 = stretch the picture to the whole window (no black bars, but distorted\n"
    ";     unless the window has the layout's shape)\n"
    "stretch = 0\n"
    "; picture filter: sharp (crisp at any size), nearest (blocky), smooth,\n"
    ";                 scanlines (CRT look), lcd (DS screen grid)\n"
    "filter = sharp\n"
    "; window size at start, in multiples of the DS resolution\n"
    "window_scale = 2\n"
    "\n"
    "; Online multiplayer: what the F6 panel shows when the game starts.\n"
    "; address: the server, as host or host:port (default port 7820). Letters\n"
    "; without accents, digits and signs only. This file is plain text: do not\n"
    "; reuse a password that protects something else.\n"
    "[multiplayer]\n"
    "name = Player\n"
    "address =\n"
    "password =\n";

/* "," separates bindings: that key is written "Comma". */
static SDL_Keycode key_from_name(const char *name) {
    return SDL_strcasecmp(name, "Comma") == 0 ? SDLK_COMMA : SDL_GetKeyFromName(name);
}

/* ---------------------------------------------------------------- parsing */

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
    return s;
}

static int find_name(const char *const *names, int count, const char *name) {
    for (int i = 0; i < count; i++) {
        if (SDL_strcasecmp(names[i], name) == 0) return i;
    }
    return -1;
}

static void bind_keys(int32_t *slots, const char *value, const char *what) {
    memset(slots, 0, sizeof(int32_t) * PC_MAX_BINDINGS);
    char buf[256];
    SDL_strlcpy(buf, value, sizeof buf);
    int n = 0;
    for (char *tok = strtok(buf, ","); tok != NULL && n < PC_MAX_BINDINGS; tok = strtok(NULL, ",")) {
        char *name = trim(tok);
        if (*name == '\0') continue;
        SDL_Keycode k = key_from_name(name);
        if (k == SDLK_UNKNOWN) {
            pc_warn("config: unknown key '%s' for %s", name, what);
            continue;
        }
        slots[n++] = k;
    }
}

static void bind_pad(int *slots, const char *value, const char *what) {
    for (int i = 0; i < PC_MAX_BINDINGS; i++) slots[i] = -1;
    char buf[256];
    SDL_strlcpy(buf, value, sizeof buf);
    int n = 0;
    for (char *tok = strtok(buf, ","); tok != NULL && n < PC_MAX_BINDINGS; tok = strtok(NULL, ",")) {
        char *name = trim(tok);
        if (*name == '\0') continue;
        if (SDL_strcasecmp(name, "lefttrigger") == 0) { slots[n++] = PC_PAD_TRIGGER_LEFT; continue; }
        if (SDL_strcasecmp(name, "righttrigger") == 0) { slots[n++] = PC_PAD_TRIGGER_RIGHT; continue; }
        SDL_GameControllerButton b = SDL_GameControllerGetButtonFromString(name);
        if (b == SDL_CONTROLLER_BUTTON_INVALID) {
            pc_warn("config: unknown gamepad button '%s' for %s", name, what);
            continue;
        }
        slots[n++] = (int)b;
    }
}

static void parse(const char *text) {
    char section[32] = "";
    const char *p = text;
    int lineno = 0;
    while (*p != '\0') {
        char line[512];
        size_t len = strcspn(p, "\r\n");
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len);
        line[len] = '\0';
        p += strcspn(p, "\r\n");
        while (*p == '\r' || *p == '\n') p++;
        lineno++;
        char *l = trim(line);
        if (*l == '\0' || *l == ';' || *l == '#') continue;
        if (*l == '[') {
            char *e = strchr(l, ']');
            if (e != NULL) *e = '\0';
            SDL_strlcpy(section, trim(l + 1), sizeof section);
            continue;
        }
        char *eq = strchr(l, '=');
        if (eq == NULL) {
            pc_warn("config: line %d ignored (no '=')", lineno);
            continue;
        }
        *eq = '\0';
        char *key = trim(l), *value = trim(eq + 1);
        if (SDL_strcasecmp(section, "keyboard") == 0 || SDL_strcasecmp(section, "gamepad") == 0) {
            int b = find_name(s_button_names, PC_BUTTON_COUNT, key);
            if (b < 0) { pc_warn("config: unknown button '%s'", key); continue; }
            if (section[0] == 'k' || section[0] == 'K') bind_keys(s_cfg.keys[b], value, key);
            else bind_pad(s_cfg.pad[b], value, key);
        } else if (SDL_strcasecmp(section, "hotkeys") == 0) {
            int h = find_name(s_hotkey_names, PC_HOTKEY_COUNT, key);
            if (h < 0) { pc_warn("config: unknown hotkey '%s'", key); continue; }
            /* Esc closed the game by default until December 2026. */
            bind_keys(s_cfg.hotkeys[h], h == PC_HOTKEY_QUIT && SDL_strcasecmp(value, "Escape") == 0 ? "" : value, key);
        } else if (SDL_strcasecmp(section, "options") == 0) {
            if (SDL_strcasecmp(key, "fast_forward_speed") == 0) {
                s_cfg.fastForwardSpeed = atoi(value);
                if (s_cfg.fastForwardSpeed < 0) s_cfg.fastForwardSpeed = 0;
                if (s_cfg.fastForwardSpeed == 1) s_cfg.fastForwardSpeed = 2;
            } else if (SDL_strcasecmp(key, "analog_stick_dpad") == 0) {
                s_cfg.analogDpad = atoi(value) != 0;
            } else if (SDL_strcasecmp(key, "language") == 0) {
                SDL_strlcpy(s_cfg.language, value, sizeof s_cfg.language);
            } else if (SDL_strcasecmp(key, "rom_dir") == 0) {
                SDL_strlcpy(s_cfg.romDir, value, sizeof s_cfg.romDir);
            } else if (SDL_strcasecmp(key, "volume") == 0) {
                s_cfg.volume = atoi(value);
                s_cfg.volume = s_cfg.volume < 0 ? 0 : s_cfg.volume > 100 ? 100 : s_cfg.volume;
            } else if (SDL_strcasecmp(key, "text_speed") == 0) {
                int speed = find_name(k_text_speeds, 3, value);
                if (speed < 0) pc_warn("config: text_speed must be original, fast or instant, not '%s'", value);
                else s_cfg.textSpeed = speed;
            } else if (SDL_strcasecmp(key, "exp_all") == 0) {
                s_cfg.expAll = atoi(value) != 0;
            } else {
                pc_warn("config: unknown option '%s'", key);
            }
        } else if (SDL_strcasecmp(section, "multiplayer") == 0) {
            if (SDL_strcasecmp(key, "name") == 0) {
                SDL_strlcpy(s_cfg.mpName, value, sizeof s_cfg.mpName);
            } else if (SDL_strcasecmp(key, "address") == 0) {
                SDL_strlcpy(s_cfg.mpAddress, value, sizeof s_cfg.mpAddress);
            } else if (SDL_strcasecmp(key, "password") == 0) {
                SDL_strlcpy(s_cfg.mpPassword, value, sizeof s_cfg.mpPassword);
            } else {
                pc_warn("config: unknown multiplayer option '%s'", key);
            }
        } else if (SDL_strcasecmp(section, "display") == 0) {
            if (SDL_strcasecmp(key, "fullscreen") == 0) {
                s_cfg.fullscreen = atoi(value) != 0;
            } else if (SDL_strcasecmp(key, "layout") == 0) {
                if (SDL_strcasecmp(value, "stacked") == 0) s_cfg.layout = PC_LAYOUT_STACKED;
                else if (SDL_strcasecmp(value, "side_by_side") == 0) s_cfg.layout = PC_LAYOUT_SIDE_BY_SIDE;
                else if (SDL_strcasecmp(value, "large_top") == 0) s_cfg.layout = PC_LAYOUT_LARGE_TOP;
                else pc_warn("config: layout must be large_top, stacked or side_by_side, not '%s'", value);
            } else if (SDL_strcasecmp(key, "filter") == 0) {
                s_cfg.filter = -1;
                for (int f = 0; f < PC_FILTER_COUNT; f++) {
                    if (SDL_strcasecmp(value, pc_gfx_filter_name(f)) == 0) s_cfg.filter = f;
                }
                if (s_cfg.filter < 0) {
                    pc_warn("config: unknown filter '%s'", value);
                    s_cfg.filter = PC_FILTER_SHARP;
                }
            } else if (SDL_strcasecmp(key, "stretch") == 0) {
                s_cfg.stretch = atoi(value) != 0;
            } else if (SDL_strcasecmp(key, "window_scale") == 0) {
                s_cfg.windowScale = atoi(value);
                if (s_cfg.windowScale < 1) s_cfg.windowScale = 1;
                if (s_cfg.windowScale > 8) s_cfg.windowScale = 8;
            } else {
                pc_warn("config: unknown display option '%s'", key);
            }
        }
    }
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    if (buf != NULL) {
        n = (long)fread(buf, 1, (size_t)n, f);
        buf[n] = '\0';
    }
    fclose(f);
    return buf;
}

void pc_config_load(void) {
    static bool loaded;
    if (loaded) {
        return;   /* read once: before the window opens, then by input init */
    }
    loaded = true;
    memset(&s_cfg, 0, sizeof s_cfg);
    SDL_strlcpy(s_cfg.language, "auto", sizeof s_cfg.language);
    parse(s_default_ini);   /* defaults first, then the user's file on top */

    const char *candidates[3] = { getenv("PHG_CONFIG"), "config.ini", NULL };
    char exe_path[1024] = "";
    char *base = SDL_GetBasePath();
    if (base != NULL) {
        SDL_snprintf(exe_path, sizeof exe_path, "%sconfig.ini", base);
        SDL_free(base);
        candidates[2] = exe_path;
    }
    for (int i = 0; i < 3; i++) {
        if (candidates[i] == NULL || candidates[i][0] == '\0') continue;
        char *text = read_file(candidates[i]);
        if (text != NULL) {
            parse(text);
            free(text);
            SDL_strlcpy(s_path, candidates[i], sizeof s_path);
            pc_log("config: %s", s_path);
            return;
        }
    }
    /* none: write the defaults next to the executable */
    if (exe_path[0] != '\0') {
        FILE *f = fopen(exe_path, "wb");
        if (f != NULL) {
            fputs(s_default_ini, f);
            fclose(f);
            SDL_strlcpy(s_path, exe_path, sizeof s_path);
            pc_log("config: wrote defaults to %s", s_path);
        }
    }
}

const PcConfig *pc_config(void) {
    return &s_cfg;
}

int pc_text_speed(void) {
    return s_cfg.textSpeed;
}

int pc_exp_all(void) {
    return s_cfg.expAll;
}

/* -------------------------------------------------- changes from the game */

/* The new text of the file: `key = value` in [section], replacing the line
 * that was there, else at the end of the section, else in a new section. */
static char *with_setting(const char *text, const char *section, const char *key, const char *value) {
    const char *nl = strstr(text, "\r\n") != NULL ? "\r\n" : "\n";
    size_t size = strlen(text) + strlen(section) + strlen(key) + strlen(value) + 32;
    char *out = malloc(size);
    if (out == NULL) return NULL;
    const char *from = NULL, *to = NULL;   /* the part replaced */
    bool inside = false;
    for (const char *p = text; *p != '\0';) {
        const char *end = p + strcspn(p, "\r\n");
        const char *next = end + strspn(end, "\r");
        if (*next == '\n') next++;
        char line[512];
        SDL_strlcpy(line, p, SDL_min((size_t)(end - p) + 1, sizeof line));
        char *l = trim(line);
        if (*l == '[') {
            char *e = strchr(l, ']');
            if (e != NULL) *e = '\0';
            inside = SDL_strcasecmp(trim(l + 1), section) == 0;
            if (inside) from = to = next;
        } else if (inside && *l != '\0') {
            from = to = next;   /* after the last line that is not empty */
            char *eq = strchr(l, '=');
            if (eq != NULL && *l != ';' && *l != '#') {
                *eq = '\0';
                if (SDL_strcasecmp(trim(l), key) == 0) {
                    from = p;
                    break;
                }
            }
        }
        p = next;
    }
    if (from == NULL) {
        snprintf(out, size, "%s%s[%s]%s%s = %s%s", text, nl, section, nl, key, value, nl);
    } else {
        bool newline = from == text || from[-1] == '\n' || from[-1] == '\r';
        snprintf(out, size, "%.*s%s%s = %s%s%s", (int)(from - text), text, newline ? "" : nl, key, value, nl, to);
    }
    return out;
}

void pc_config_set(const char *section, const char *key, const char *value) {
    char line[256];
    snprintf(line, sizeof line, "[%s]\n%s = %s\n", section, key, value);
    parse(line);
    char *text = s_path[0] != '\0' ? read_file(s_path) : NULL;
    if (text == NULL) return;
    char *changed = with_setting(text, section, key, value);
    if (changed != NULL && strcmp(changed, text) != 0) {
        FILE *f = fopen(s_path, "wb");
        if (f != NULL) {
            fputs(changed, f);
            fclose(f);
        } else {
            pc_warn("config: %s cannot be written", s_path);
        }
    }
    free(changed);
    free(text);
}

/* ---------------------------------------------------------------- controls */

static const char *pad_name(int button) {
    return button == PC_PAD_TRIGGER_LEFT ? "lefttrigger" : button == PC_PAD_TRIGGER_RIGHT ? "righttrigger"
         : button >= 0 ? SDL_GameControllerGetStringForButton((SDL_GameControllerButton)button) : NULL;
}

/* Writes the bindings of one button or shortcut to config.ini. */
static void save_keys(bool hotkey, int index) {
    const int32_t *slots = hotkey ? s_cfg.hotkeys[index] : s_cfg.keys[index];
    char value[256] = "";
    for (int i = 0; i < PC_MAX_BINDINGS; i++) {
        if (slots[i] != 0) {
            if (value[0] != '\0') SDL_strlcat(value, ", ", sizeof value);
            SDL_strlcat(value, slots[i] == SDLK_COMMA ? "Comma" : SDL_GetKeyName(slots[i]), sizeof value);
        }
    }
    pc_config_set(hotkey ? "hotkeys" : "keyboard", hotkey ? s_hotkey_names[index] : s_button_names[index], value);
}

static void save_pad(int button) {
    char value[256] = "";
    for (int i = 0; i < PC_MAX_BINDINGS; i++) {
        const char *name = pad_name(s_cfg.pad[button][i]);
        if (name != NULL) {
            if (value[0] != '\0') SDL_strlcat(value, ", ", sizeof value);
            SDL_strlcat(value, name, sizeof value);
        }
    }
    pc_config_set("gamepad", s_button_names[button], value);
}

bool pc_config_bind_key(bool hotkey, int index, int32_t key) {
    const char *name = SDL_GetKeyName(key);
    if (key == 0 || (key != SDLK_COMMA && SDL_GetKeyFromName(name) != key)) {
        return false;   /* could not be read back from config.ini */
    }
    int32_t *slots = hotkey ? s_cfg.hotkeys[index] : s_cfg.keys[index];
    int32_t old = slots[0];
    for (int kind = 0; kind < 2; kind++) {
        for (int i = 0; i < (kind ? (int)PC_HOTKEY_COUNT : PC_BUTTON_COUNT); i++) {
            int32_t *other = kind ? s_cfg.hotkeys[i] : s_cfg.keys[i];
            for (int j = 0; other != slots && j < PC_MAX_BINDINGS; j++) {
                if (other[j] == key) {   /* the two exchange their keys */
                    other[j] = old;
                    old = 0;
                    save_keys(kind != 0, i);
                    break;
                }
            }
        }
    }
    memset(slots, 0, sizeof(int32_t) * PC_MAX_BINDINGS);
    slots[0] = key;
    save_keys(hotkey, index);
    return true;
}

void pc_config_bind_pad(int button, int pad) {
    int old = s_cfg.pad[button][0];
    for (int i = 0; i < PC_BUTTON_COUNT; i++) {
        for (int j = 0; i != button && j < PC_MAX_BINDINGS; j++) {
            if (s_cfg.pad[i][j] == pad) {
                s_cfg.pad[i][j] = old;
                old = -1;
                save_pad(i);
                break;
            }
        }
    }
    for (int j = 0; j < PC_MAX_BINDINGS; j++) s_cfg.pad[button][j] = j == 0 ? pad : -1;
    save_pad(button);
}

void pc_config_reset_controls(void) {
    PcConfig current = s_cfg;
    parse(s_default_ini);
    memcpy(current.keys, s_cfg.keys, sizeof current.keys);
    memcpy(current.pad, s_cfg.pad, sizeof current.pad);
    memcpy(current.hotkeys, s_cfg.hotkeys, sizeof current.hotkeys);
    s_cfg = current;
    for (int i = 0; i < PC_BUTTON_COUNT; i++) {
        save_keys(false, i);
        save_pad(i);
    }
    for (int i = 0; i < PC_HOTKEY_COUNT; i++) save_keys(true, i);
}
