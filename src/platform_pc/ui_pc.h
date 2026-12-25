/* ui_pc.h - the settings area: below the touch screen with the large_top
 * layout, over the top screen (F6) with the others. Used with the mouse. */
#ifndef PHG_UI_PC_H
#define PHG_UI_PC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <SDL.h>

/* The area is a picture of the size of a DS screen, in the same format. */

#define UI_GLYPH 8
#define UI_RGB(r, g, b) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | 0xFF000000u)
#define UI_TEXT  UI_RGB(255, 255, 255)
#define UI_DIM   UI_RGB(170, 180, 200)
#define UI_TITLE UI_RGB(255, 210, 90)
#define UI_BOX   UI_RGB(16, 22, 40)
#define UI_FIELD UI_RGB(44, 56, 92)
#define UI_EDGE  UI_TITLE

typedef struct { int x, y, w, h; } UiRect;
bool ui_inside(const UiRect *r, int x, int y);
void ui_fill(uint32_t *fb, int x0, int y0, int w, int h, uint32_t c);
/* At most n characters. */
void ui_print(uint32_t *fb, int x, int y, const char *s, size_t n, uint32_t c);
void ui_box(uint32_t *fb, int x, int y, int w, int h);
/* `lit`: chosen, or the main button. */
void ui_button(uint32_t *fb, const UiRect *r, const char *label, bool lit);

/* True when the area used the event: the game must not see it. */
bool ui_event(const SDL_Event *ev);
/* F6: goes to the Online tab, ready to type; again: back to the game. */
void ui_toggle_online(void);
/* The area must be drawn over the top screen (layouts without room for it). */
bool ui_over_top(void);
void ui_draw(uint32_t *fb);

#endif /* PHG_UI_PC_H */
