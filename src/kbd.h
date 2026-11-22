/* kbd.c: an on-screen keyboard on the bottom screen, for typing a share's
 * address, a user name and a password on the 3DS itself. Keys are tapped, or
 * picked with the D-pad and A; B deletes, Y is shift, START is done, SELECT
 * cancels. */
#ifndef MUSICPLUS_KBD_H
#define MUSICPLUS_KBD_H

#include <stdint.h>

#define KBD_MAX 200 /* bytes of text, at most */

/* Starts typing `title` with `text` in the box (it may be ""); `max` bytes
 * at most; `secret` shows dots for what is typed. */
void kbd_open(const char *title, const char *text, int max, int secret);
/* This frame's buttons (and the touch screen): 0 while typing, 1 done, -1
 * cancelled. */
int kbd_input(uint32_t keys);
void kbd_draw(uint32_t accent);
const char *kbd_text(void);
int kbd_on(void);

#endif
