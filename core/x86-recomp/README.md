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
                     into the program (rt_guest_call), logging
  rt_core.cpp        loading, relocations, dispatch, threads/TLS, setjmp/longjmp,
                     the program's start
  hle_gl.cpp         desktop OpenGL on GLES
  rt_host.h          what a host provides: the EGL display and window, frames, audio
linux/               a Linux program's system, answered by name: libc/libm/pthread,
                     printf, the C++ ABI, X11, GLX, ALSA, dl*; Steamworks
                     (hle_steam.cpp: the C++ interface objects, answered from
                     core/steam, which it includes as ../../steam); and
                     replace.txt, the program functions it replaces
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
  its objects directly (`LD64(addr)`), and passes host memory to it.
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
  C++ `throw` in the program is not supported yet (landing pads are recorded,
  nothing raises into them): a program that throws stops with a message.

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

| Variable | |
| --- | --- |
| `RECOMP_STDERR` | Echo the runtime's log to stderr (it always goes to logcat, tag `recomp`). |
| `RECOMP_LOG` | Also write the log to this file. |
| `RECOMP_SCREEN` | The X screen size the program sees (`1280x720`). |
| `RECOMP_DUMP_EVERY` | Write every Nth frame to `frames/fNNNNNN.ppm`. |
| `RECOMP_INPUT` | Scripted input, `;`-separated `<frame>:<action>`: `click:x,y`, `rclick:x,y`, `move:x,y`, `key:<evdev code>`. |
| `RECOMP_MAX_FRAMES` | Exit after N frames. |

`x86-recomp lift --trace <manifest>` logs the arguments and results of the
functions a manifest names, which is how a wrong answer from an import is
found: measure what the program asked for and got, then fix the import.

## Known gaps

- C++ exceptions thrown by the program (see above).
- x86 memory ordering is stronger than arm64's: lifted code relies on the
  C++ compiler's ordering, which is enough for programs that synchronise
  through their threading library, not for lock-free code that relies on TSO.
- The program's audio clock runs at the rate it writes; it is not slaved to
  the device's output clock.
