// rt_host.h -- what the runtime needs from whatever hosts it (an adb shell
// runner, an Android activity). Weak defaults live in host_default.cpp.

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
