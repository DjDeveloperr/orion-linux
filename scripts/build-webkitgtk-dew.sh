#!/usr/bin/env bash
set -euo pipefail

# Build custom WebKitGTK 2.54.3 with native obscuredContentInsets / topContentInset
# and underPageBackgroundColor support into an isolated prefix for Dew.

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WEBKIT_VERSION="${WEBKIT_VERSION:-2.54.3}"
WORK_DIR="${WORK_DIR:-$REPO_ROOT/../webkitgtk-dew-work}"
INSTALL_PREFIX="${INSTALL_PREFIX:-$REPO_ROOT/install/webkitgtk-dew}"
PATCH_FILE="$REPO_ROOT/patches/webkitgtk-2.54.3-obscured-content-insets.patch"
JOBS="${JOBS:-12}"

mkdir -p "$WORK_DIR"
TARBALL="$WORK_DIR/webkitgtk-$WEBKIT_VERSION.tar.xz"
SRC_DIR="$WORK_DIR/webkitgtk-$WEBKIT_VERSION"
BUILD_DIR="$WORK_DIR/build"

if [[ ! -f "$TARBALL" ]]; then
    echo "Downloading webkitgtk-$WEBKIT_VERSION.tar.xz..."
    curl -fL "https://webkitgtk.org/releases/webkitgtk-$WEBKIT_VERSION.tar.xz" -o "$TARBALL"
fi

if [[ ! -d "$SRC_DIR" ]]; then
    echo "Extracting webkitgtk-$WEBKIT_VERSION..."
    tar -xf "$TARBALL" -C "$WORK_DIR"
    echo "Applying $PATCH_FILE..."
    patch -d "$SRC_DIR" -p1 < "$PATCH_FILE"
fi

LINKER_FLAGS=""
if command -v mold >/dev/null 2>&1; then
    LINKER_FLAGS="-fuse-ld=mold"
elif command -v ld.lld >/dev/null 2>&1; then
    LINKER_FLAGS="-fuse-ld=lld"
fi

CCACHE_ARGS=()
if command -v ccache >/dev/null 2>&1; then
    CCACHE_ARGS=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
fi

cmake -S "$SRC_DIR" -B "$BUILD_DIR" \
    -G Ninja \
    -DPORT=GTK \
    -DUSE_GTK4=ON \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$INSTALL_PREFIX" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_INSTALL_RPATH="$INSTALL_PREFIX/lib" \
    -DCMAKE_C_FLAGS="-O2 -g0" \
    -DCMAKE_CXX_FLAGS="-O2 -g0" \
    -DCMAKE_EXE_LINKER_FLAGS="$LINKER_FLAGS" \
    -DCMAKE_SHARED_LINKER_FLAGS="$LINKER_FLAGS" \
    -DCMAKE_MODULE_LINKER_FLAGS="$LINKER_FLAGS" \
    "${CCACHE_ARGS[@]}" \
    -DENABLE_DOCUMENTATION=OFF \
    -DENABLE_INTROSPECTION=OFF \
    -DENABLE_MINIBROWSER=OFF \
    -DENABLE_GAMEPAD=OFF \
    -DENABLE_SPEECH_SYNTHESIS=OFF \
    -DENABLE_JOURNALD_LOG=OFF \
    -DUSE_SYSTEM_SYSPROF_CAPTURE=NO \
    -DUSE_LIBBACKTRACE=OFF \
    -DENABLE_WAYLAND_TARGET=ON \
    -DENABLE_X11_TARGET=ON \
    -DENABLE_BUBBLEWRAP_SANDBOX=ON \
    -DENABLE_VIDEO=ON \
    -DENABLE_WEB_AUDIO=ON \
    -DENABLE_WEBGL=ON \
    -DUSE_AVIF=ON \
    -DUSE_JPEGXL=ON \
    -DUSE_GBM=ON

ninja -C "$BUILD_DIR" -j "$JOBS"
ninja -C "$BUILD_DIR" install

echo "Installed custom WebKitGTK to $INSTALL_PREFIX"
