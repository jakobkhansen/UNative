// rt_host.h -- what the runtime needs from whatever hosts it (an adb shell
// runner, an Android activity). Every host implements all of it.

#pragma once

#include <EGL/egl.h>

/* The EGL display the program's GL runs on. */
EGLDisplay rt_host_egl_display();
/* A surface for the program's window, [w] x [h] as the program created it. */
EGLSurface rt_host_egl_surface(EGLDisplay dpy, EGLConfig config, int w, int h);
/* Called before every buffer swap, with the program's context current and
 * its frame in [current]. Returns the surface to swap and draw the next frame
 * into: [current], or -- when the host's window changed -- a new one the host
 * has made current (the frame in [current] is then dropped). */
EGLSurface rt_host_frame_done(int w, int h, EGLSurface current);
/* The program's audio: called for every block it writes (interleaved S16). */
void rt_host_audio(const int16_t* frames, int count, int channels, int rate);
/* Frames given to rt_host_audio and not played yet: what a program that
 * paces itself by its output's clock (a sound card's play cursor) keeps
 * topped up. */
int rt_host_audio_queued();

struct ANativeWindow;
/* A program that draws with Vulkan (a Windows program's Direct3D, through
 * DXVK) draws into the host's window rather than an EGL surface: [w] x [h]
 * is the size of its frames, which the host may scale. Waits for a window. */
ANativeWindow* rt_host_window(int w, int h);
/* After every frame such a program presents: the host's per-frame work. */
void rt_host_presented(int w, int h);
