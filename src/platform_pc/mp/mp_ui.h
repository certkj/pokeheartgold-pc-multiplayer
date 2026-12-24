/* mp_ui.h - what the player sees of the multiplayer: messages such as "Player
 * joined: Red" and the connection panel (F6), drawn over the top screen. */
#ifndef PHG_MP_UI_H
#define PHG_MP_UI_H

#include <stdbool.h>
#include <stdint.h>

#include <SDL.h>

/* Opens or closes the panel. The game keeps running behind it. */
void mp_ui_toggle(void);
/* True when the open panel used the event: the game must not see it. */
bool mp_ui_event(const SDL_Event *ev);
/* Once per displayed frame: reports what happened on the network, and says
 * whether there is anything to draw. */
bool mp_ui_update(void);
/* Draws over a 256x192 picture (same format as pc_gfx_framebuffer). */
void mp_ui_draw(uint32_t *fb);

#endif /* PHG_MP_UI_H */
