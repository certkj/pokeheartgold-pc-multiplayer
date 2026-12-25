/* mp_ui.h - what the player sees of the multiplayer: messages such as "Player
 * joined: Red" over the top screen, and the Online tab. */
#ifndef PHG_MP_UI_H
#define PHG_MP_UI_H

#include <stdbool.h>
#include <stdint.h>

#include <SDL.h>

/* The Online tab of the settings area (ui_pc.c). */
void mp_ui_draw_tab(uint32_t *fb);
void mp_ui_click(int x, int y);
/* Typing: the keyboard goes to the fields of the tab, not to the game. */
void mp_ui_set_typing(bool typing);
bool mp_ui_typing(void);
/* While typing. True when the tab used the event: the game must not see it. */
bool mp_ui_event(const SDL_Event *ev);

/* Once per displayed frame: reports what happened on the network, and says
 * whether there are messages to draw over the top screen. */
bool mp_ui_update(void);
void mp_ui_draw_messages(uint32_t *fb);

#endif /* PHG_MP_UI_H */
