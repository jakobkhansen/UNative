#!/usr/bin/env bash
# build.sh -- DXVK's Direct3D 9 for Android: libdxvk_d3d9.so, which a
# recompiled Windows game draws with (core/x86-recomp/windows/win_d3d9.cpp).
#
#   tools/dxvk/build.sh            (or: make dxvk)
#
# Fetches DXVK at the pinned release into $DXVK_ROOT (default
# ~/.cache/unative/dxvk, outside the checkout), applies android.patch (a
# window system on the host's ANativeWindow, and 8-bit swap chains on
# Android's surfaces) and cross-compiles only Direct3D 9 with the NDK.
# Needs git, meson, ninja, glslang (glslangValidator) and the Android NDK
# (ANDROID_NDK_HOME, or the newest under $ANDROID_HOME/ndk).
#
# The result is $DXVK_ROOT/libdxvk_d3d9.so.

set -euo pipefail

VERSION=v2.6.2   # the last DXVK for Vulkan 1.3 without VK_KHR_maintenance5 (Adreno's drivers)
API=33
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="${DXVK_ROOT:-$HOME/.cache/unative/dxvk}"
SRC="$ROOT/src-$VERSION"

ndk="${ANDROID_NDK_HOME:-}"
if [ -z "$ndk" ] && [ -n "${ANDROID_HOME:-}" ] && [ -d "$ANDROID_HOME/ndk" ]; then
    ndk="$ANDROID_HOME/ndk/$(ls "$ANDROID_HOME/ndk" | sort -V | tail -1)"
fi
[ -n "$ndk" ] && [ -d "$ndk" ] || { echo "dxvk: set ANDROID_NDK_HOME (or ANDROID_HOME with an ndk/)" >&2; exit 1; }
for tool in git meson ninja; do command -v "$tool" >/dev/null || { echo "dxvk: $tool is needed" >&2; exit 1; }; done
command -v glslang >/dev/null || command -v glslangValidator >/dev/null || { echo "dxvk: glslang is needed" >&2; exit 1; }

case "$(uname -s)" in
    Linux*) host=linux-x86_64; exe= ;;
    Darwin*) host=darwin-x86_64; exe= ;;
    *) host=windows-x86_64; exe=.exe ;;
esac
bin="$ndk/toolchains/llvm/prebuilt/$host/bin"
# Meson on Windows wants Windows paths in its cross file.
native() { if command -v cygpath >/dev/null; then cygpath -m "$1"; else echo "$1"; fi; }

mkdir -p "$ROOT"
if [ ! -d "$SRC/.git" ]; then
    git -c core.autocrlf=false clone --quiet --depth 1 --branch "$VERSION" --recurse-submodules --shallow-submodules \
        https://github.com/doitsujin/dxvk.git "$SRC"
    git -C "$SRC" config core.autocrlf false
fi
# The patch applied, again whenever it changes.
stamp="$SRC/.unative-patch"
want="$(git hash-object "$HERE/android.patch")"
if [ "$(cat "$stamp" 2>/dev/null)" != "$want" ]; then
    git -C "$SRC" checkout --quiet -- .
    git -C "$SRC" clean -fdq -e build-android -e .unative-patch
    git -C "$SRC" apply "$HERE/android.patch"
    echo "$want" > "$stamp"
fi

cross="$ROOT/android-arm64.txt"
cat > "$cross" <<EOF
[binaries]
c = '$(native "$bin")/clang$exe'
cpp = '$(native "$bin")/clang++$exe'
ar = '$(native "$bin")/llvm-ar$exe'
strip = '$(native "$bin")/llvm-strip$exe'

[built-in options]
c_args = ['--target=aarch64-linux-android$API', '-march=armv8.2-a+rcpc', '-fPIC']
cpp_args = ['--target=aarch64-linux-android$API', '-march=armv8.2-a+rcpc', '-fPIC']
c_link_args = ['--target=aarch64-linux-android$API', '-Wl,-z,max-page-size=16384']
cpp_link_args = ['--target=aarch64-linux-android$API', '-Wl,-z,max-page-size=16384']

[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8'
endian = 'little'
EOF

build="$SRC/build-android"
if [ ! -f "$build/build.ninja" ]; then
    meson setup --cross-file "$(native "$cross")" --buildtype release \
        -Denable_d3d8=false -Denable_d3d10=false -Denable_d3d11=false -Denable_dxgi=false -Denable_d3d9=true \
        "$(native "$build")" "$(native "$SRC")"
fi
ninja -C "$build"
"$bin/llvm-strip$exe" -o "$ROOT/libdxvk_d3d9.so" "$build/src/d3d9/libdxvk_d3d9.so"
echo "dxvk: $ROOT/libdxvk_d3d9.so ($VERSION)"
