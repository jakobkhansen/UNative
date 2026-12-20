// dualscreen.h -- a second screen for games that run on a native engine.
//
// Unity games draw their second screen with Unity (core/unity/patches/dualscreen).
// A game that runs natively -- recompiled from its own machine code
// (core/x64-recomp), or any other engine that renders with EGL -- gets it from
// here, whatever its engine and CPU were. The shell's DualScreenPanel shows a
// Presentation on the device's secondary display when it has one and the
// user has dual-screen on. A port's own code fills it in two layers:
//
//   * what the engine draws there itself: between ds_render_begin and
//     ds_render_end the second screen is the current EGL surface of the
//     calling thread's context, so the game's own render functions draw on it
//     with its own textures, shaders and fonts;
//   * above that, a description in a few primitives the shell draws, with
//     buttons whose taps come back by id (ds_next_tap), and regions whose
//     touches are forwarded to the game as pointer input in the game's own
//     coordinates (to the engine's DsPointerSink).
//
// The description is text, one primitive per line, in the panel's own
// coordinates; the shell scales the panel to fit the display, keeping its
// shape (ds_fit says where it lands):
//
//   panel <w> <h> <background>
//   rect <x> <y> <w> <h> <color>
//   frame <x> <y> <w> <h> <color> <stroke width>
//   text <x> <baseline y> <size> <color> <l|c|r> <text, to the end of the line>
//   button <id> <x> <y> <w> <h> <background> <foreground> <size> <label, to the end of the line>
//   pointer <x> <y> <w> <h> <game x> <game y> <game w> <game h>
//
// Colors are #aarrggbb; a transparent background shows what the engine drew.
// A button's id has no spaces.

#pragma once

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Whether the second screen is being shown: when not, describing or drawing it is wasted work. */
bool ds_wanted(void);
/* Replaces the second screen's description. */
void ds_publish(const char* description, size_t length);
/* The id of the oldest button tap not yet taken, copied into id; false when there is none. */
bool ds_next_tap(char* id, size_t capacity);

/* Touches in pointer regions, in game coordinates. action: 0 down, 1 up, 2 move; button 1 left, 3 right. */
typedef void (*DsPointerSink)(int action, float x, float y, int button);
void ds_set_pointer_sink(DsPointerSink sink);

/* Whether there is a second-screen surface to render into. */
bool ds_render_available(void);
/* Makes the second screen the current surface of the calling thread's EGL
 * context, cleared, with a viewport over all of its w x h pixels; false when
 * there is none. Every true is followed by ds_render_end, which shows it and
 * makes the context's previous surface and GL state current again. */
bool ds_render_begin(int* w, int* h);
void ds_render_end(void);

#ifdef __cplusplus
}

#include <string>

/* Builds a description. Colors are 0xaarrggbb. */
class DsPanel {
public:
    DsPanel(int w, int h, uint32_t background);
    void rect(float x, float y, float w, float h, uint32_t color);
    void frame(float x, float y, float w, float h, uint32_t color, float stroke);
    void text(float x, float baseline, float size, uint32_t color, char align, const char* fmt, ...)
        __attribute__((format(printf, 7, 8)));
    void button(const char* id, float x, float y, float w, float h, uint32_t background, uint32_t foreground,
                float size, const char* fmt, ...) __attribute__((format(printf, 10, 11)));
    void pointer(float x, float y, float w, float h, float game_x, float game_y, float game_w, float game_h);
    void publish() const { ds_publish(s.data(), s.size()); }
    const std::string& str() const { return s; }

private:
    void line_text(const char* fmt, va_list ap);
    std::string s;
};

/* Where the shell puts a panel_w x panel_h panel on a w x h screen: panel
 * coordinates times scale, plus (x, y), are the screen's pixels from its top left. */
struct DsFit { float scale, x, y; };
inline DsFit ds_fit(float panel_w, float panel_h, int w, int h) {
    float sx = w / panel_w, sy = h / panel_h, scale = sx < sy ? sx : sy;
    return {scale, (w - panel_w * scale) / 2, (h - panel_h * scale) / 2};
}
#endif
