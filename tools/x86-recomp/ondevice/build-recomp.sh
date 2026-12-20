#!/system/bin/sh
# build-recomp.sh -- compiles a game that runs natively into libgame.so, on the device.
#
# Run by the launcher's recomp-build step (Recomp.kt) with the toolchain's
# environment. The pieces are in different storage areas, so each is named:
#
#   ROOT        where obj/, the logs and libgame.so go (external storage)
#   USR         the toolchain: clang, lld and their libraries
#   SYSROOT     the NDK sysroot: bionic's headers and stub libraries
#   GEN         the program, lifted to C++ by tools/x86-recomp
#   RUNTIME     core/x86-recomp: include/, src/ (the CPU core), android/
#   PLATFORM    the system the program was written for: the runtime's layer
#               for it, $RUNTIME/$PLATFORM (linux)
#   DUALSCREEN  core/dualscreen
#   STEAM       core/steam: a game's Steam achievements, beside RUNTIME so the
#               runtime includes it by a relative path (no -I, no flag change)
#   GAMESRC     the game's own recomp/ folder, which may hold no sources
#
# Phases are announced on ### lines with their translation-unit counts, which
# the launcher turns into progress. The compilers' diagnostics go to err.log,
# and a unit that failed is named there on a "### unit failed" line.
#
# Incremental by time stamps: an object is rebuilt when its source, or a
# header it can include, is newer, or when the flags changed. The lift
# rewrites only units whose code changed, and the launcher stages the runtime
# writing only files that changed, so the times say what is new. A lifted unit
# includes only the lift's headers and core/x86-recomp/include, so a change to the
# runtime's own sources recompiles the runtime and not the program.

ROOT="${ROOT:?ROOT is not set}"
cd "$ROOT" || exit 1
GAMESRC="${GAMESRC:-}"
PLATFORM="${PLATFORM:-linux}"
for _p in "$USR" "$SYSROOT" "$GEN" "$RUNTIME" "$RUNTIME/$PLATFORM" "$DUALSCREEN" "$STEAM"; do
    [ -e "$_p" ] || { echo "missing: $_p" >&2; exit 1; }
done

export LD_LIBRARY_PATH="$USR/lib"
CLANG="$USR/bin/clang++"

# Cores, capped by memory: a lifted unit is a few megabytes of C++, and one
# compile of it can hold most of a gigabyte. Half a gigabyte is left for
# everything that is not this; BUILD_JOBS overrides.
JOBS=$(nproc)
_avail=$(sed -n 's/^MemAvailable: *\([0-9]*\) kB$/\1/p' /proc/meminfo 2>/dev/null)
if [ -n "$_avail" ]; then
    _fit=$(( (_avail - 524288) / 786432 ))
    [ "$_fit" -lt 1 ] && _fit=1
    [ "$_fit" -lt "$JOBS" ] && JOBS=$_fit
fi
JOBS="${BUILD_JOBS:-$JOBS}"

# The NDK's sysroot, so the library depends only on what Android has.
# Exceptions on: the runtime unwinds a guest longjmp with one. The unwinder is
# bionic's (--unwindlib=none, as libil2cpp is built). The lifted code reads and
# writes the program's memory through every type: no strict aliasing.
TGT="--target=aarch64-linux-android33 --sysroot=$SYSROOT -stdlib=libc++ --unwindlib=none"
OPT="${OPT:--O2}"
CXXFLAGS="-std=c++17 $OPT -fPIC -fno-strict-aliasing -fexceptions -funwind-tables -w"
INC="-I$RUNTIME/include -I$RUNTIME/src -I$DUALSCREEN -I$GEN"
export CLANG TGT CXXFLAGS INC GEN RUNTIME PLATFORM DUALSCREEN STEAM

rm -f err.log; : > err.log
mkdir -p obj

FLAGS="$TGT $CXXFLAGS $INC"
if [ "$(cat obj/.flags 2>/dev/null)" != "$FLAGS" ]; then
    [ -f obj/.flags ] && echo "### flags changed, full rebuild"
    rm -f obj/*.o
    printf '%s' "$FLAGS" > obj/.flags
fi

# The newest header each kind of unit can include; an object older than it is rebuilt.
newest() { _h=$(find -L "$@" \( -name '*.h' -o -name '*.inc' \) 2>/dev/null); [ -n "$_h" ] && ls -t $_h | head -1; }
NEWEST_GEN=$(newest "$GEN" "$RUNTIME/include")
NEWEST_ALL=$(newest "$GEN" "$RUNTIME" "$DUALSCREEN" "$STEAM" $GAMESRC)
export NEWEST_GEN NEWEST_ALL

# Object names, by where the source is: g for the lifted program, r..._ for the rest.
cat > obj/.objname <<'NAME'
objname() {
    case "$1" in
        "$GEN"/*) _p=g ;;
        "$RUNTIME"/src/*) _p=rs_ ;;
        "$RUNTIME/$PLATFORM"/*) _p=rl_ ;;
        "$RUNTIME"/android/*) _p=ra_ ;;
        "$DUALSCREEN"/*) _p=rd_ ;;
        "$STEAM"/*) _p=rst_ ;;
        *) _p=rp_ ;;
    esac
    printf 'obj/%s%s.o' "$_p" "$(basename "$1" .cpp)"
}
NAME
. obj/.objname

# One unit, run by the pool with the source path as its argument.
cat > obj/.cc <<'WORKER'
#!/system/bin/sh
. obj/.objname
f="$1"
out=$(objname "$f")
case "$out" in obj/g*) dep="$NEWEST_GEN" ;; *) dep="$NEWEST_ALL" ;; esac
if [ -f "$out" ] && [ "$out" -nt "$f" ] && { [ -z "$dep" ] || [ "$out" -nt "$dep" ]; }; then
    exit 0
fi
rm -f "$out"
$CLANG $CXXFLAGS $INC $TGT -c "$f" -o "$out" 2>>err.log
st=$?
if [ "$st" -ne 0 ]; then
    rm -f "$out"
    if [ "$st" -gt 128 ]; then
        echo "### unit failed: $f: clang killed by signal $((st - 128)) (9 = the low memory killer)" >>err.log
    else
        echo "### unit failed: $f: clang exit $st" >>err.log
    fi
fi
exit "$st"
WORKER
chmod +x obj/.cc

# xargs -P where the device has it (toybox from Android 11); otherwise the
# list is dealt into $JOBS lanes that run side by side.
if xargs -P 1 true < /dev/null > /dev/null 2>&1; then XARGS_P=1; else XARGS_P=0; fi
run_pool() {
    if [ "$XARGS_P" = 1 ]; then
        xargs -P "$JOBS" -n 1 sh obj/.cc < "$1"
        return
    fi
    rm -f obj/.lane.*
    _i=0
    while read -r f; do
        printf '%s\n' "$f" >> "obj/.lane.$((_i % JOBS))"
        _i=$((_i + 1))
    done < "$1"
    for lane in obj/.lane.*; do
        [ -f "$lane" ] || continue
        ( while read -r f; do sh obj/.cc "$f" < /dev/null; done < "$lane" ) &
    done
    wait
    rm -f obj/.lane.*
}

T0=$(date +%s)
echo "### device: $(getprop ro.product.model), $(nproc) cores, $JOBS parallel compiles"
echo "### clang: $($CLANG --version 2>/dev/null | head -1)"

# Every unit, largest first so the long ones start first and the pool drains evenly.
{
    find -L "$GEN" "$RUNTIME/src" "$RUNTIME/$PLATFORM" "$RUNTIME/android" "$DUALSCREEN" "$STEAM" -maxdepth 1 -name '*.cpp'
    [ -n "$GAMESRC" ] && [ -d "$GAMESRC" ] && find -L "$GAMESRC" -maxdepth 1 -name '*.cpp'
} 2>/dev/null > obj/.list.all
if xargs stat -c '%s %n' < obj/.list.all 2>/dev/null | sort -rn | cut -d' ' -f2- > obj/.list && [ -s obj/.list ]; then
    :
else
    cp obj/.list.all obj/.list
fi
TOTAL=$(wc -l < obj/.list)
echo "### PHASE A: compiling ($TOTAL TUs)"
run_pool obj/.list

failed=0
while read -r f; do
    [ -f "$(objname "$f")" ] || failed=$((failed + 1))
done < obj/.list
echo "  $(( $(date +%s)-T0 ))s"
if [ "$failed" -gt 0 ]; then
    echo "### FAILED: $failed of $TOTAL translation units produced no object" >&2
    grep -m 10 '^### unit failed' err.log >&2
    grep -m 5 'error:' err.log >&2 || tail -5 err.log >&2
    exit 1
fi

# Only this build's objects: one an earlier build left for a source that has
# gone would define its functions twice.
T1=$(date +%s)
echo "### PHASE B: linking libgame.so"
: > obj/.objs
while read -r f; do objname "$f" >> obj/.objs; echo >> obj/.objs; done < obj/.list
rm -f libgame.so.part
# max-page-size 16 KB: a library aligned for 4 KB cannot be mapped on a
# device whose pages are 16 KB. --no-undefined turns a short link into a
# failure here rather than a crash at load.
"$CLANG" $TGT -shared -fPIC -fuse-ld=lld -nostdlib++ \
    -Wl,-soname,libgame.so \
    -Wl,-z,max-page-size=16384 \
    -Wl,--no-undefined \
    -o libgame.so.part $(cat obj/.objs) \
    -lc++_static -lc++abi -lEGL -lGLESv3 -landroid -laaudio -llog -lm -ldl -lc \
    -Wl,--allow-shlib-undefined >>err.log 2>&1
link_status=$?
echo "  $(( $(date +%s)-T1 ))s"
if [ "$link_status" -ne 0 ] || [ ! -s libgame.so.part ]; then
    echo "### LINK FAILED (exit $link_status)" >&2
    tail -20 err.log >&2
    rm -f libgame.so.part
    exit 1
fi
mv -f libgame.so.part libgame.so
ls -la libgame.so
echo "### RESULT: $(( $(date +%s)-T0 ))s"
