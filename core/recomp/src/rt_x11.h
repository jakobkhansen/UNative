// rt_x11.h -- the emulated X server's interface to the host that feeds it.

#pragma once

#include <stdint.h>

/* An XEvent: Xlib's union is 24 longs on x86-64. */
struct XEventBlob { uint8_t b[192]; };

/* The screen the program sees (DisplayWidth/DisplayHeight). */
void x11_set_screen_size(int w, int h);
/* The size of the window the program created and mapped, if any. */
bool x11_game_window_size(int* w, int* h);

/* Input, in the game window's coordinates. Buttons are X's: 1 left, 2 middle,
 * 3 right, 4/5 wheel. Keycodes are X keycodes: Linux evdev code + 8. */
void x11_push_motion(int x, int y);
void x11_push_button(int x, int y, int button, bool down);
void x11_push_key(unsigned keycode, bool down, unsigned modifiers);
void x11_push_focus(bool focused);
/* The window manager's close button (WM_DELETE_WINDOW). */
void x11_push_close();

/* The keysym for an X keycode at a shift level (0 plain, 1 shifted). */
uint64_t x11_keysym_for(unsigned keycode, int level);
