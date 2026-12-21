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
                     files (drive C: on host folders), kernel32, user32 (windows
                     and messages on the host's surface), Direct3D 9, DirectInput
                     8, and the smaller DLLs (win_misc.cpp); COM objects the
                     runtime makes are a vtable of thunks in the program's memory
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

A Windows program is lifted with its DLLs (`--module`, see
`tools/x86-recomp/README.md`) and compiled with `windows/` in place of
`linux/` and `-march=armv8.2-a+rcpc`; it runs from the depot's root, its
program named by its path there:

```sh
adb shell 'cd /data/local/tmp/game && RECOMP_ROOT=$PWD RECOMP_HOME=/data/local/tmp/game-home RECOMP_STDERR=1 ./recomp-run Binaries/Win32/Game.exe'
```

| Variable | |
| --- | --- |
| `RECOMP_STDERR` | Echo the runtime's log to stderr (it always goes to logcat, tag `recomp`). |
| `RECOMP_LOG` | Also write the log to this file. |
| `RECOMP_SCREEN` | The X screen size the program sees (`1280x720`). |
| `RECOMP_DUMP_EVERY` | Write every Nth frame to `frames/fNNNNNN.ppm`. |
| `RECOMP_INPUT` | Scripted input, `;`-separated `<frame>:<action>`: `click:x,y`, `rclick:x,y`, `move:x,y`, `key:<evdev code>`. |
| `RECOMP_MAX_FRAMES` | Exit after N frames. |
| `RECOMP_DUMP_STACK` | On a crash, write the guest thread's whole stack to this file (its bounds first), to find the return addresses on it offline. |
| `RECOMP_ROOT` | A Windows program's `C:\Game`: the depot's root (else the program's folder). |
| `RECOMP_HOME` | A Windows program's `C:\Users\Player`, its Documents and AppData (else `HOME`). |

`x86-recomp lift --trace <manifest>` logs the arguments and results of the
functions a manifest names, which is how a wrong answer from an import is
found: measure what the program asked for and got, then fix the import.

## Known gaps

- C++ exceptions thrown by the program (see above), and a Windows program's
  structured exceptions (SEH): `RaiseException` and `RtlUnwind` stop it.
- A Windows program: Direct3D 9 creates its device but does not render yet
  (the device's first other method stops the program, naming it); no
  DirectSound or WASAPI (the program finds no audio device); XInput has no
  controller; DirectInput's mouse and keyboard report no input.
- x86's memory order is kept only for a program lifted with `--tso`; an ELF
  program lifted without it relies on the C++ compiler's ordering, which is
  enough for programs that synchronise through their threading library.
- The program's audio clock runs at the rate it writes; it is not slaved to
  the device's output clock.
