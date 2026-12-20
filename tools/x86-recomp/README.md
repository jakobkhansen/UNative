# tools/x86-recomp -- lifting an x86-64 Linux program to C++

Static recompilation of a native game's program for the device: every
function of the x86-64 ELF becomes a C++ function over the registers in
`Ctx` (`core/x86-recomp/include/recomp.h`), compiled with the runtime in
`core/x86-recomp` into the game's `libgame.so`. Its output is derived from
the game: it is never committed and never leaves the device.

| | |
| --- | --- |
| `lifter/` | the lifter: a framework-dependent .NET 8 tool (Iced decodes the instructions), so the same build runs on a PC and, under the launcher's .NET, on the device -- where the lift of the user's own copy happens (`recomp-lift`, `Recomp.kt`) |
| `ondevice/build-recomp.sh` | the compile on the device: the lifted units, the runtime, the second screen and the port's own code, into `libgame.so` with the device's clang (`recomp-build`) |

```
make recomp                                    # dotnet build -c Release; Gradle stages it into the APK
x86-recomp lift <elf> --out <dir> [--chunk N] [--replace F]... [--fields F]... [--trace F]
x86-recomp info <elf>                          # functions, imports, needed libraries, problems
x86-recomp layout <elf> <Class>...             # a class's members and offsets, from DWARF
```

`x86-recomp` is `dotnet tools/x86-recomp/lifter/bin/Release/net8.0/X86Recomp.dll`.

## lift

Functions are found from the symbol table and the `.eh_frame` FDEs (so a
stripped binary still has its functions, unnamed); jump tables from
`cmp; ja` bounds; setjmp return points and C++ landing pads from the call
sites and the LSDA. Output:

| | |
| --- | --- |
| `code_NNN.cpp` | the program, about `--chunk` instructions (default 40000) per unit so a compile can be shared out; a unit whose code did not change is not rewritten, so an incremental compile skips it |
| `funcs.h` | every function's declaration |
| `imports.cpp` | the PLT imports, bound by name to the runtime's answers when the program starts |
| `table.cpp` | the program's description: function addresses and names, relocations, landing pads, replacements, its build id; it registers itself with the runtime |
| `fields.h` | what the port's code reads (below) |
| `report.txt` | functions, instructions, units, imports, instructions with no semantics (none, for a port that is done), problems |

Manifests, one entry per line, `#` comments; every name must resolve in the
binary or the lift fails, so a manifest written for another version of the
game never silently does nothing:

- `--replace`: functions, by symbol, whose callers reach a replacement
  registered with `REPLACEMENT(cname, "symbol")` instead (`f_<va>_orig` stays
  callable). The runtime's own (`core/x86-recomp/linux/replace.txt`), then the game's.
- `--fields`: what a port's code reads and calls, written into `fields.h`:
  - `Class::member.member` -> `FIELD_Class__member_member`, the byte offset,
    bases included, from the binary's DWARF;
  - `sizeof Class` -> `SIZEOF_Class`;
  - `fn <name> <symbol>` -> `FN_<name>`, the function's address.
- `--trace`: functions (or `prefix*`) whose arguments and results are logged,
  to measure what the program asked an import for and got. A diagnostic,
  never for a shipped build.

## What it covers

The integer, SSE/SSE2 and x87 instructions a GCC-built game uses, with x86
semantics where they differ from C's (flags, shifts, conversions, division,
NaN comparisons), atomics, string instructions. An instruction it has no
semantics for is reported and stops the program if it is ever reached.
Not yet: AVX, C++ exceptions thrown by the program, self-modifying code;
other formats (PE, Mach-O) and CPUs are other front ends over the same
runtime.
