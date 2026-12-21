# core/x86-recomp -- the runtime for games recompiled from their own machine code

A native game (game.json `"recomp"`; see `games/README.md`) is a desktop
program, lifted to C++ on the device by `tools/x86-recomp` and compiled there
with this runtime into `libgame.so`. The runtime stands in for the machine and
the system the program was written for: a CPU core shared by every program,
and a layer per system. Nothing here knows which game it runs.

```
include/recomp.h     what lifted code sees: Ctx (the registers), memory
                     access, flags, x87/SSE helpers, the program description
src/                 the CPU core, the same for every system:
  rt.h               the runtime's own interface: HLE(), REPLACEMENT(), calls
                     into the program (rt_guest_call), input, logging
  rt_core.cpp        dispatch, import binding, thunks, fatal errors and the
                     fault handler (what the program was doing, its stack)
  hle_gl.cpp         desktop OpenGL on GLES
  rt_host.h          what a host provides: the EGL display and window, frames, audio
linux/               a Linux program's system, answered by name: the ELF loader,
                     threads/TLS and setjmp/longjmp (linux_rt.cpp), libc/libm/
                     pthread, printf, the C++ ABI, X11, GLX, ALSA, dl*; Steamworks
                     (hle_steam.cpp: the C++ interface objects, answered from
                     core/steam, which it includes as ../../steam); and
                     replace.txt, the program functions it replaces
windows/             a 32-bit Windows program's system: its modules (the PE
                     loader, DllMain), its 4 GB of memory (VirtualAlloc, heaps),
                     threads (TEB at fs:, TLS, waits, events, critical sections),
                     files (drive C: on host folders), structured exceptions,
                     kernel32, user32 (windows and messages on the host's
                     surface), Direct3D 9 (drawn by DXVK, tools/dxvk),
                     DirectSound 8 (win_dsound.cpp: the program's buffers
                     mixed to the host's output), XInput (the host's
                     controller), DirectInput 8, Steamworks (win_steam.cpp:
                     the interface objects, MSVC thiscall, answered from
                     core/steam), and the smaller DLLs (win_misc.cpp); COM
                     objects the runtime makes are a vtable of thunks in the
                     program's memory, and CoCreateInstance makes those
                     registered with WinComClass
android/             the host in NativeGameActivity (JNI, Surface, input, AAudio)
test/                the host for an adb shell: offscreen, frame dumps, scripted input
```

The build compiles `src/`, the layer for the program's system (`PLATFORM`,
`Recomp.platform`) and the host.

## How a program runs

- **Its own memory layout.** The program's segments are mapped at the
  addresses it was linked for (an `ET_EXEC` at 0x400000 is free in an Android
  process), from the user's own file, and checked against the build id the
  lift recorded. Pointers in the program are real pointers: host code reads
  its objects directly (`LD64(addr)`), and passes host memory to it. A 32-bit
  program's 4 GB are a window at a fixed host address (the low 4 GB of an
  app's process hold its Java runtime): `G2H`/`H2G` convert, and arm64 adds
  the base in the load itself. Its modules are mapped at the bases the lift
  gave them, relocated as the Windows loader would.
- **x86's memory order.** x86 keeps loads and stores in order (TSO) and
  programs count on it: data published with plain stores and a flag or
  pointer after (MSVC's `volatile`, C++ acquire/release, ring buffers between
  threads). arm64 does not. A program lifted with `--tso` (the default for a
  Windows program) reads and writes what other threads can see with
  load-acquire/store-release (`LDO`/`STO`); its thread's stack and TEB stay
  plain. Build it with `-march=armv8.2-a+rcpc` or later so those are
  `ldapr`/`stlr`. A multithreaded program that crashes on all cores and runs
  under `taskset` on one has this problem.
- **One C++ function per program function.** Calls between them are direct;
  a call through a pointer goes through a dispatch table built from the
  program's function list. Host code the program may call through a pointer
  (a GL entry point, a vtable slot) gets an address from `rt_thunk`.
- **Imports by name.** Every PLT import is bound when the program starts to
  the `HLE(name)` that answers it; one with no answer stops the program
  loudly when it is called (`rt_missing_import`), never earlier.
- **Threads** are host threads with a guest stack and TLS (fs:0 and the
  stack-protector canary at fs:0x28) each.
- **setjmp/longjmp** unwind with a host exception (`GuestUnwind`); a function
  that calls setjmp gets a dispatcher that resumes it at the right return.
  A Linux program's C++ `throw` is not supported yet (landing pads are
  recorded, nothing raises into them): a program that throws stops with a
  message.
- **A Windows program's exceptions** (C++ `throw`, `__try`/`__except`) are
  dispatched as Windows does: `RaiseException` asks each frame on the
  thread's chain (`fs:[0]`) in turn, inside a frame of the dispatcher's own,
  and `RtlUnwind` runs the frames a handler unwinds. The C runtime's own
  lifted handlers do the rest -- finding the catch, destructors, the catch
  block -- and end by jumping into the middle of the catching function, at
  the code after the catch (or an `__except` block). That jump is a
  `GuestUnwind` to the lifted function that resumes there: the lift finds
  every such place from the program's exception tables (see
  `tools/x86-recomp/README.md`).
- **Direct3D 9** is DXVK's, on Vulkan: the program's Direct3D objects are
  COM objects in its memory that forward to DXVK's (`win_d3d9.cpp`), each
  host object with one guest object; a lock hands the program a staging copy
  in its own 4 GB, written back on unlock. DXVK is `libdxvk_d3d9.so`
  (`make dxvk`), beside the runner or among the app's libraries
  (`RECOMP_D3D9_LIBRARY` names another). Such a program draws into the
  host's window (`rt_host_window`), not an EGL surface.

## Extending it

- **A missing import:** add `HLE(name)` in the matching `hle_*.cpp`,
  written from the API's public documentation (never from GPL code). The
  arguments are `A0`..`A5` (System V AMD64), floats in `c->xmm[]`, the return
  in `RET()`/`RETF()`/`RETD()`.
- **A port's own code** (in `games/<name>/recomp/`, compiled with this
  runtime): `REPLACEMENT(cname, "symbol")` replaces one of the program's
  functions named in the game's `replace.txt`; the original stays callable
  (`rt_original`). `rt_guest_call(c, address, ...)` calls any program function;
  `fields.h`, written by the lift from the game's `fields.txt`, has the field
  offsets and function addresses that code uses, resolved from the user's
  binary (see `tools/x86-recomp/README.md`). A second screen comes from
  `core/dualscreen`.

## Bringing a port up from a PC

The shell host runs a lifted program from `adb shell`, offscreen, with no APK:

```sh
x86-recomp lift Game.amd64 --out gen --replace core/x86-recomp/linux/replace.txt [--replace games/<name>/recomp/replace.txt] [--fields ...]
# compile gen/*.cpp + core/x86-recomp/src/*.cpp + core/x86-recomp/linux/*.cpp + core/x86-recomp/test/*.cpp + core/steam/*.cpp (+ core/dualscreen, the game's recomp/*.cpp)
# with the NDK's clang for aarch64-linux-android33, -std=c++17 -O2 -fno-strict-aliasing; link -lEGL -lGLESv3 -llog -landroid
adb push recomp-run Game.amd64 <data> /data/local/tmp/game/
adb shell 'cd /data/local/tmp/game && RECOMP_STDERR=1 RECOMP_DUMP_EVERY=60 ./recomp-run Game.amd64'
```

A Windows program is lifted with its DLLs (`--module`, see
`tools/x86-recomp/README.md`) and compiled with `windows/` in place of
`linux/` and `-march=armv8.2-a+rcpc`, linked with `-lmediandk` too; it runs
from the depot's root, its program named by its path there, with
`libdxvk_d3d9.so` (`make dxvk`) beside the runner. Its window is an image
reader the size of `RECOMP_SCREEN`, which its frames are scaled to:

```sh
adb push recomp-run ~/.cache/unative/dxvk/libdxvk_d3d9.so /data/local/tmp/run/
adb shell 'cd /data/local/tmp/game && RECOMP_ROOT=$PWD RECOMP_HOME=/data/local/tmp/game-home RECOMP_STDERR=1 /data/local/tmp/run/recomp-run Binaries/Win32/Game.exe'
```

`kill -QUIT` on the runner logs what every guest thread is doing -- the
lifted function it last entered and the return addresses on its stack -- and
the program goes on: the way into a hang. A crash logs the same for the
thread that crashed.

| Variable | |
| --- | --- |
| `RECOMP_STDERR` | Echo the runtime's log to stderr (it always goes to logcat, tag `recomp`). |
| `RECOMP_LOG` | Also write the log to this file. |
| `RECOMP_SCREEN` | The X screen size the program sees (`1280x720`). |
| `RECOMP_DUMP_EVERY` | Write every Nth frame to `frames/fNNNNNN.ppm`. |
| `RECOMP_INPUT` | Scripted input, `;`-separated `<frame>:<action>`: `click:x,y`, `rclick:x,y`, `move:x,y`, `key:<evdev code>`; a controller's `pad:<RT_PAD_* buttons>,<frames held>`, `stick:x,y` and `rstick:x,y` (held until changed). Quote it in an adb shell: `;` ends a command there. |
| `RECOMP_PAD` | A controller is connected from the start (else from the first `pad` or `stick` action). |
| `RECOMP_AUDIO` | Write what the program plays to this file (raw interleaved S16, at its first rate and channels): the shell host has no speaker. |
| `RECOMP_MAX_FRAMES` | Exit after N frames. |
| `RECOMP_DUMP_STACK` | On a crash, write the guest thread's whole stack to this file (its bounds first), to find the return addresses on it offline. |
| `RECOMP_ROOT` | A Windows program's `C:\Game`: the depot's root (else the program's folder). |
| `RECOMP_HOME` | A Windows program's `C:\Users\Player`, its Documents and AppData (else `HOME`). |
| `RECOMP_D3D9_LIBRARY` | Direct3D 9 from this library rather than `libdxvk_d3d9.so`. |
| `RECOMP_TRACE_FILES` | Log each file a Windows program opens, looks at or searches for, and whether it was there. |
| `UNATIVE_GAME_FILES` | The game's files from the launcher (Steam's `achievements/game.txt`, `owned-dlc.txt`, `remote/`; see core/steam). Without it Steam is not running. |

`x86-recomp lift --trace <manifest>` logs the arguments and results of the
functions a manifest names, which is how a wrong answer from an import is
found: measure what the program asked for and got, then fix the import.

## Known gaps

- A Linux program's C++ exceptions (see above).
- A Windows program: a fault in its code (an access violation, a division by
  zero) ends it rather than raising an exception its handlers could take; no
  WASAPI or XAudio2 (DirectSound is the audio device there is); a
  controller's vibration is not felt; DirectInput's mouse and keyboard report
  no input (window messages carry them); in the app, a Vulkan
  program does not yet carry on into a new Surface after the background.
- A Linux program's controllers (SDL's, the joystick devices).
- x86's memory order is kept only for a program lifted with `--tso`; an ELF
  program lifted without it relies on the C++ compiler's ordering, which is
  enough for programs that synchronise through their threading library.
- A Linux program's audio clock runs at the rate it writes; it is not slaved
  to the device's output clock (a Windows program's DirectSound is).
