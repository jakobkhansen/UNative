# tools/x86-recomp -- lifting an x86 program to C++

Static recompilation of a native game's program for the device: every
function of an x86-64 Linux program (ELF), or of a Windows program (PE32 or
PE32+) and the DLLs it ships, becomes a C++ function over the registers in
`Ctx` (`core/x86-recomp/include/recomp.h`), compiled with the runtime in
`core/x86-recomp` into the game's `libgame.so`. Its output is derived from
the game: it is never committed and never leaves the device.

| | |
| --- | --- |
| `lifter/` | the lifter: a framework-dependent .NET 8 tool (Iced decodes the instructions), so the same build runs on a PC and, under the launcher's .NET, on the device -- where the lift of the user's own copy happens (`recomp-lift`, `Recomp.kt`) |
| `ondevice/build-recomp.sh` | the compile on the device: the lifted units, the runtime, the second screen and the port's own code, into `libgame.so` with the device's clang (`recomp-build`) |

```
make recomp                                    # dotnet build -c Release; Gradle stages it into the APK
x86-recomp lift <program> [--module <dll>]... --out <dir> [--chunk N] [--replace F]... [--fields F]... [--trace F] [--tso | --no-tso]
x86-recomp info <program> [--module <dll>]...  # functions, imports, needed libraries or modules, problems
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

`--tso` keeps x86's memory order (`core/x86-recomp/README.md`): every integer
load and store not through `esp`/`rsp` or `fs:` becomes a load-acquire or
store-release (`LDO`/`STO`); vector, x87 and string-instruction accesses stay
plain. It is the default for a Windows program, whose compilers give
`volatile` that meaning on x86 (`--no-tso` turns it off), and an option for an
ELF program.

## A Windows program

The program is lifted together with the DLLs it ships (`--module`, its own
copy of the C runtime among them when it has one): a call through one
module's import slot to another's export is a direct call, and what is left
are the imports the runtime answers (`kernel32.dll!CreateFileW`, ...).

- **Addresses.** They are compiled into the lifted code, so each module's is
  decided here: the program at its preferred base, a DLL at its own when that
  is free, else after the modules placed so far, in name order -- the same
  files always land in the same places. The runtime maps each module from its
  file at that base, relocating it as the Windows loader would.
- **Functions.** A PE has no symbols and, in 32 bits, no unwind tables. Code
  is followed from what is certainly code -- entry points, TLS callbacks,
  direct call targets, switch cases -- and from every pointer into a code
  section: relocated values in data (vtables, callbacks, handlers), relocated
  immediates, exports, pointers held in a code section. Those may be data
  (Microsoft's own DLLs keep strings, vtables and tables in `.text`), so one
  is believed only when the code at its target checks out: nothing a
  compiler does not emit (port I/O, segment loads, BCD arithmetic...), no
  relocated address inside an instruction other than as its operand, nothing
  the code reads as data, nothing out of step with known code. A function is
  what its code reaches; a branch to another function's start is a tail call.
  Names: `module!export`, `module!entry`, else `sub_<va>`.
- **Switches.** MSVC's jump tables, bounded by the check before the jump --
  `cmp`/`ja`, a `jbe` to the jump, a constant in a register (`mov`, or
  `push N; pop r`), an `and` mask, the stack slot the index was loaded from;
  through a byte table; counted down (`neg`); a bound found for one jump
  through a table serves the others. Hand-written ones (the C runtime's
  `memcpy`) may skip indexes their arithmetic never makes (a hole is no case)
  or index below the table's address (`sub ecx, 4; jb` then
  `[ecx*4 + table+16]`, found by reading the table downwards).
- **Where exceptions go on.** Exception handling ends in a jump into the
  middle of a function: the code after a C++ catch (the address the catch
  block's funclet returns) or an `__except` block. Those places are found
  from the program's own tables -- every FuncInfo (magic `0x1993052x`, its
  try blocks' catch handlers, the `mov eax, offset continuation` each one
  returns), every SEH scope table a frame registers (`push -2; push table;
  push handler`, `push -1` for `_except_handler3`, or `push table; call
  __SEH_prolog4`) -- and become resume points of the function that registers
  the frame (a C++ frame by its handler, `mov eax, offset FuncInfo; jmp
  __CxxFrameHandler3`), which is followed from them too: code after a catch
  may be reached by nothing else. They are never functions of their own.
- **Calls that never return**: imports and lifted exports by name
  (`ExitProcess`, the C runtime's `exit`, `abort`, `_CxxThrowException`...),
  the rest found from the code.
- **Imports the runtime answers** each have an address in a range after the
  modules (the import's `plt`), which the runtime writes into every import
  slot, so a pointer to an import is called like one to a function. The stub
  pops the return address; a callee-cleans (stdcall) answer pops its own
  arguments.
- `table.cpp` also lists the modules (file relative to the program's folder,
  base, preferred base, size, entry, build id), the word size and the imports'
  range. `--fields` takes `fn` lines only (there is no debug information).

`report.txt` adds the modules, what the exception tables gave (FuncInfo
records, catch blocks, continuations, SEH frames, `__except` blocks, and the
functions that resume after one) and two measures: relocations in code that
nothing reached (dead code, typically: libraries linked whole) and
relocations inside instructions other than at an operand, which must be 0 --
anything else is data decoded as code.

## What it covers

The integer, SSE/SSE2, MMX and x87 instructions GCC- and MSVC-built games
use, 32- and 64-bit, with x86 semantics where they differ from C's (flags,
shifts, conversions, division, NaN comparisons, the direction flag), atomics,
string instructions. x87 runs on host doubles, its compares through the
status word (`fcom`/`fnstsw`), its transcendentals through libm; `cpuid`
reports the features the lifter translates and no more. An instruction it
has no semantics for is reported and stops the program if it is ever
reached. Not yet: AVX, a Linux program's C++ exceptions, self-modifying
code; Mach-O and other CPUs are other front ends over the same runtime.
