#!/system/bin/sh
#
# Build libil2cpp.so ON AN ANDROID DEVICE from IL2CPP-generated C++ -- the
# Unity 2017.4 line (core/engines/2017.4.json names it as its buildScript).
#
# tools/ondevice-il2cpp/build-il2cpp.sh's sibling, for a libil2cpp that predates everything that
# script is written around: there is no baselib, no Bee build graph, no
# precompiled header in libil2cpp/pch, no brotli and no external/zlib (zlib
# lives inside libil2cpp/external here and is built with it). What is left is
# what Unity 2017.4's own il2cpp builder did (Unity.IL2CPP.Building:
# IL2CPPOutputBuildDescription and AndroidToolChain), recovered from its code:
#
#   every .c/.cpp under libil2cpp/, recursively, and the generated sources:
#     -DLINUX -DANDROID -DPLATFORM_ANDROID -D__linux__ -D__STDC_FORMAT_MACROS
#     -DNDEBUG -DGC_NOT_DLL -DRUNTIME_IL2CPP, include libil2cpp and
#     external/boehmgc/include (and the generated directory for its own files)
#   Boehm, as the one amalgamated external/boehmgc/extra/gc.c, with the
#     collector's own defines (GC 7.4) and libatomic_ops on the include path.
#     krait_signal_handler.c, and the -Wl,--wrap,sigaction that goes with it,
#     are for 32-bit Krait CPUs only and are left out.
#
# Unity compiled C++ as -std=c++98 against GNU libstdc++ (NDK r13b). Here it
# is C++11 against the NDK's libc++, which every generated and runtime file of
# the first game built with this compiles with; libil2cpp exposes a C API to the
# engine, so which C++ library is linked inside it is invisible to libunity.
#
# Same environment, logs and incremental object cache as build-il2cpp.sh:
#   ROOT     build root (obj/, err.log, the output libil2cpp.so)
#   USR      Termux toolchain     SYSROOT  NDK sysroot
#   LIBIL2CPP, EXTERNAL           il2cpp/libil2cpp and il2cpp/external
#   CPPDIR   the generated C++
#   OPT, BUILD_JOBS, FULL         as in build-il2cpp.sh
ROOT="${ROOT:-/data/local/tmp/tx}"
cd "$ROOT" || exit 1

USR="${USR:-$ROOT/usr}"
SYSROOT="${SYSROOT:-$ROOT/sysroot}"
LIBIL2CPP="${LIBIL2CPP:-$ROOT/libil2cpp}"
EXTERNAL="${EXTERNAL:-$ROOT/external}"
CPPDIR="${CPPDIR:-$ROOT/cpp}"
BOEHM="$EXTERNAL/boehmgc"

for _p in "$USR" "$SYSROOT" "$LIBIL2CPP" "$BOEHM" "$CPPDIR"; do
    [ -e "$_p" ] || { echo "missing: $_p" >&2; exit 1; }
done

export LD_LIBRARY_PATH="$USR/lib"
CLANG="$USR/bin/clang"

# Compile parallelism: cores, capped by memory -- see build-il2cpp.sh.
JOBS=$(nproc)
_avail=$(sed -n 's/^MemAvailable: *\([0-9]*\) kB$/\1/p' /proc/meminfo 2>/dev/null)
if [ -n "$_avail" ]; then
    _fit=$(( (_avail - 524288) / 409600 ))
    [ "$_fit" -lt 1 ] && _fit=1
    [ "$_fit" -lt "$JOBS" ] && JOBS=$_fit
fi
JOBS="${BUILD_JOBS:-$JOBS}"

# API 21: the level Unity 2017.4 built its arm64 libil2cpp for, and the one the
# PC check of this build used. A newer level declares bionic functions that
# this libil2cpp also declares for itself.
TGT="--target=aarch64-linux-android21 --sysroot=$SYSROOT -stdlib=libc++ --unwindlib=none"
DEF="-DNDEBUG -DLINUX -DANDROID -DPLATFORM_ANDROID -D__linux__ -D__STDC_FORMAT_MACROS \
     -DGC_NOT_DLL -DRUNTIME_IL2CPP"
INC="-I$CPPDIR -I$LIBIL2CPP -I$BOEHM/include"
OPT="${OPT:--O2}"
# Warnings off: this is 2017's code under a 2025 compiler, and the errors that
# matter are errors. The -Wno-error= ones are diagnostics newer clang promotes
# to errors in C that the old sources trip without being wrong at run time.
COMMON="-march=armv8-a $OPT -fPIC -funwind-tables -fvisibility=hidden \
     -fno-strict-aliasing -fno-strict-overflow -ffunction-sections -fdata-sections \
     -fstack-protector -no-canonical-prefixes -w"
CXXFLAGS="$COMMON -std=c++11 -fexceptions -fno-rtti -fvisibility-inlines-hidden"
CFLAGS="$COMMON -std=gnu99 -Wno-error=implicit-function-declaration -Wno-error=int-conversion \
     -Wno-error=incompatible-pointer-types -Wno-error=incompatible-function-pointer-types"
GCDEF="-DHAVE_BDWGC_GC -DHAVE_BOEHM_GC -DALL_INTERIOR_POINTERS=1 -DGC_GCJ_SUPPORT=1 \
     -DJAVA_FINALIZATION=1 -DNO_EXECUTE_PERMISSION=1 -DGC_NO_THREADS_DISCOVERY=1 \
     -DIGNORE_DYNAMIC_LOADING=1 -DGC_DONT_REGISTER_MAIN_STATIC_DATA=1 \
     -DGC_VERSION_MAJOR=7 -DGC_VERSION_MINOR=4 -DGC_VERSION_MICRO=0 \
     -DGC_THREADS=1 -DUSE_MMAP=1 -DUSE_MUNMAP=1"

rm -f err.log; : > err.log
mkdir -p obj

# ── incremental build: content hashes, as in build-il2cpp.sh ────────────────
MANIFEST=obj/.hashes
FLAGSIG=obj/.flagsig
sig=$(printf '2017|%s|%s|%s|%s|%s|%s' "$TGT" "$DEF" "$INC" "$CXXFLAGS" "$CFLAGS" "$GCDEF" | sha256sum | cut -d' ' -f1)
if [ "${FULL:-0}" = 1 ] || [ ! -f "$FLAGSIG" ] || [ "$(cat "$FLAGSIG")" != "$sig" ]; then
    [ -f "$FLAGSIG" ] && echo "### flags changed — full rebuild"
    rm -rf obj; mkdir -p obj
    : > "$MANIFEST"
    printf '%s' "$sig" > "$FLAGSIG"
fi
[ -f "$MANIFEST" ] || : > "$MANIFEST"

obj_name() { printf 'obj/%s%s.o' "$1" "$(echo "${2#$3/}" | tr -c 'A-Za-z0-9._-' '_')"; }

: > obj/.seen
: > obj/.objs

# One translation unit; C or C++ by its extension.
cat > obj/.cc <<'WORKER'
#!/system/bin/sh
f="$1"
rel="${f#$CC_TREE/}"
out=$(printf 'obj/%s%s.o' "$CC_PREFIX" "$(echo "$rel" | tr -c 'A-Za-z0-9._-' '_')")
case "$f" in
    *.c) exec $CLANG -x c $CFLAGS $DEF $INC $TGT -c "$f" -o "$out" 2>>err.log ;;
    *)   exec $CLANG -x c++ $CXXFLAGS $DEF $INC $TGT -c "$f" -o "$out" 2>>err.log ;;
esac
WORKER
chmod +x obj/.cc
export CLANG CXXFLAGS CFLAGS DEF INC TGT

if xargs -P 1 true < /dev/null > /dev/null 2>&1; then
    XARGS_P=1
else
    XARGS_P=0
    echo "### xargs has no -P here; compiling in $JOBS fixed lanes"
fi

run_pool() {
    if [ "$XARGS_P" = 1 ]; then
        xargs -P "$JOBS" -n 1 sh obj/.cc < "$1"
        return
    fi
    rm -f obj/.lane.*
    i=0
    while read -r f; do
        k=$((i % JOBS))
        [ $(( (i / JOBS) % 2 )) -eq 1 ] && k=$((JOBS - 1 - k))
        printf '%s\n' "$f" >> "obj/.lane.$k"
        i=$((i + 1))
    done < "$1"
    for lane in obj/.lane.*; do
        [ -f "$lane" ] || continue
        ( while read -r f; do sh obj/.cc "$f" < /dev/null; done < "$lane" ) &
    done
    wait
    rm -f obj/.lane.*
}

# compile_all <tree> <object prefix> <find expression...>
compile_all() {
    tree="$1"; prefix="$2"; shift 2
    srcs=$(find -L "$tree" "$@" | sort)
    [ -z "$srcs" ] && return 0
    echo "$srcs" | xargs sha256sum > obj/.now
    cat obj/.now >> obj/.seen
    : > obj/.todo
    built=0
    while read -r hash f; do
        out=$(obj_name "$prefix" "$f" "$tree")
        echo "$out" >> obj/.objs
        old=$(grep -F "  $f" "$MANIFEST" 2>/dev/null | head -1 | cut -d' ' -f1)
        if [ -f "$out" ] && [ "$old" = "$hash" ]; then
            continue
        fi
        printf '%s\n' "$f" >> obj/.todo
        built=$((built+1))
    done < obj/.now

    if [ "$built" -gt 0 ]; then
        # Largest first, so the long ones do not finish last on their own.
        if xargs stat -c '%s %n' < obj/.todo 2>/dev/null | sort -rn | cut -d' ' -f2- > obj/.todo.sorted &&
           [ "$(wc -l < obj/.todo.sorted)" = "$(wc -l < obj/.todo)" ]; then
            mv obj/.todo.sorted obj/.todo
        else
            rm -f obj/.todo.sorted
        fi
        export CC_PREFIX="$prefix" CC_TREE="$tree"
        run_pool obj/.todo
        failed=0
        while read -r f; do
            [ -f "$(obj_name "$prefix" "$f" "$tree")" ] || failed=$((failed + 1))
        done < obj/.todo
        if [ "$failed" -gt 0 ]; then
            echo "### FAILED: $failed of $built translation units produced no object" >&2
            grep -m 5 'error:' err.log >&2 || tail -5 err.log >&2
            exit 1
        fi
    fi
    echo "  $built rebuilt, $(( $(wc -l < obj/.now) - built )) unchanged"
}

echo "### device: $(getprop ro.product.model), $(nproc) cores, $JOBS parallel compiles"
echo "### clang: $($CLANG --version 2>/dev/null | head -1)"

T0=$(date +%s)
# The phase names and "(N TUs)" are what NativeBuild reads for its progress bar.
echo "### PHASE A: compiling generated C++ ($(find -L "$CPPDIR" -name '*.cpp' | wc -l) TUs)"
compile_all "$CPPDIR" g -name '*.cpp'
echo "  objects: $(ls obj/g*.o 2>/dev/null | wc -l)  $(( $(date +%s)-T0 ))s"

T2=$(date +%s)
echo "### PHASE C: compiling libil2cpp runtime ($(find -L "$LIBIL2CPP" \( -name '*.cpp' -o -name '*.c' \) | wc -l) TUs)"
compile_all "$LIBIL2CPP" r \( -name '*.cpp' -o -name '*.c' \)
echo "  objects: $(ls obj/r*.o 2>/dev/null | wc -l)  $(( $(date +%s)-T2 ))s"

T2b=$(date +%s)
echo "### PHASE C2: compiling bdwgc (amalgamated)"
if [ ! -f obj/zgc_amalgam.o ]; then
$CLANG -x c $CFLAGS $GCDEF -DNDEBUG -DLINUX -DANDROID -DPLATFORM_ANDROID -D__linux__ -DGC_NOT_DLL \
       -I"$BOEHM/include" -I"$BOEHM/libatomic_ops/src" \
       $TGT -c "$BOEHM/extra/gc.c" -o obj/zgc_amalgam.o 2>>err.log
fi
echo "  $([ -f obj/zgc_amalgam.o ] && echo OK || echo FAILED)  $(( $(date +%s)-T2b ))s"
[ -f obj/zgc_amalgam.o ] || { tail -20 err.log >&2; exit 1; }

stale=0
for o in obj/g*.o obj/r*.o; do
    [ -f "$o" ] || continue
    grep -q "^$o\$" obj/.objs 2>/dev/null || { rm -f "$o"; stale=$((stale+1)); }
done
[ "$stale" -gt 0 ] && echo "### pruned $stale stale object(s)"

mv obj/.seen "$MANIFEST"
rm -f obj/.now obj/.objs

T3=$(date +%s)
echo "### PHASE D: linking libil2cpp.so"
# As build-il2cpp.sh's link (soname, 16 KB pages, --no-undefined, the static
# libc++, no pipe), less baselib.a; --gc-sections as Unity's own link had.
#
# Linked for API 33 although compiled for 21: with no libunwind in the
# toolchain, C++ exceptions unwind through bionic's own _Unwind_* (exported
# from API 30), as build-il2cpp.sh's API 33 objects do.
#
# __data_start: Boehm 7.4's Linux/AArch64 configuration names the symbol GNU
# ld's default script defines and lld does not. With
# GC_DONT_REGISTER_MAIN_STATIC_DATA it is never read, so it is pointed at
# anything in the library.
"$USR/bin/clang++" --target=aarch64-linux-android33 --sysroot=$SYSROOT -stdlib=libc++ --unwindlib=none \
    -shared -fPIC -fuse-ld=lld -nostdlib++ \
    -Wl,-soname,libil2cpp.so \
    -Wl,-z,max-page-size=16384 \
    -Wl,--no-undefined \
    -Wl,--gc-sections \
    -Wl,--defsym,__data_start=__dso_handle \
    -o "$ROOT/libil2cpp.so" obj/*.o \
    -lc++_static -lc++abi -llog -lm -ldl -lc \
    -Wl,--allow-shlib-undefined >>err.log 2>&1
link_status=$?
echo "  $(( $(date +%s)-T3 ))s"

echo "### RESULT"
if [ "$link_status" -ne 0 ]; then
    echo "### LINK FAILED (exit $link_status)" >&2
    tail -20 err.log >&2
    rm -f "$ROOT/libil2cpp.so"
    exit 1
fi
if [ ! -f "$ROOT/libil2cpp.so" ]; then
    echo "### LINK PRODUCED NOTHING" >&2
    tail -20 err.log >&2
    exit 1
fi
ls -la "$ROOT/libil2cpp.so"
echo "total build time: $(( $(date +%s)-T0 ))s"
