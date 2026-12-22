#!/usr/bin/env bash
# Builds build/dist/EchoRecomp-<version>-x86_64.AppImage (or stops with a ready AppDir
# if appimagetool is not installed).
# Contains NO game code, assets, saves, or libecho_game.so.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
VERSION="${1:-$(git -C "$ROOT" describe --tags --abbrev=0 2>/dev/null || echo v0.1.0)}"
ARCH="$(uname -m)"
BUILD_DIR="$ROOT/build"
DIST_DIR="$BUILD_DIR/dist"
APPDIR="$DIST_DIR/EchoRecomp.AppDir"
OUT_APPIMAGE="$DIST_DIR/EchoRecomp-${VERSION}-${ARCH}.AppImage"

EXE="$BUILD_DIR/echo_recomp"
if [ ! -x "$EXE" ]; then
    echo "ERROR: $EXE not found. Build echo_recomp first:"
    echo "  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --target echo_recomp -j\$(nproc)"
    exit 1
fi

echo "==> Preparing AppDir at $APPDIR"
rm -rf "$APPDIR"
mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/lib" "$APPDIR/usr/share/echo-recomp"

install -m 755 "$EXE" "$APPDIR/usr/bin/echo_recomp"
install -m 755 "$ROOT/tools/linux/AppRun" "$APPDIR/AppRun"
install -m 644 "$ROOT/tools/linux/echo-recomp.desktop" "$APPDIR/io.github.patrickksmdev.EchoRecomp.desktop"
mkdir -p "$APPDIR/usr/share/applications"
install -m 644 "$ROOT/tools/linux/echo-recomp.desktop" "$APPDIR/usr/share/applications/io.github.patrickksmdev.EchoRecomp.desktop"
install -m 644 "$ROOT/tools/linux/echo-recomp.svg" "$APPDIR/echo-recomp.svg"
if [ -f "$ROOT/tools/linux/echo-recomp.png" ]; then
    install -m 644 "$ROOT/tools/linux/echo-recomp.png" "$APPDIR/echo-recomp.png"
    mkdir -p "$APPDIR/usr/share/icons/hicolor/256x256/apps"
    install -m 644 "$ROOT/tools/linux/echo-recomp.png" "$APPDIR/usr/share/icons/hicolor/256x256/apps/echo-recomp.png"
    ln -sf echo-recomp.png "$APPDIR/.DirIcon"
fi
if [ -f "$ROOT/tools/linux/echo-recomp.appdata.xml" ]; then
    mkdir -p "$APPDIR/usr/share/metainfo"
    install -m 644 "$ROOT/tools/linux/echo-recomp.appdata.xml" "$APPDIR/usr/share/metainfo/io.github.patrickksmdev.EchoRecomp.appdata.xml"
fi
if [ -f "$ROOT/recomplauncher.json" ]; then
    install -m 644 "$ROOT/recomplauncher.json" "$APPDIR/recomplauncher.json"
fi

# Ship the generator scripts and minimal headers (no game files or generated C sources)
cp -a "$ROOT/tools" "$APPDIR/usr/share/echo-recomp/tools"
rm -rf "$APPDIR/usr/share/echo-recomp/tools/__pycache__" \
       "$APPDIR/usr/share/echo-recomp/tools/linux"
mkdir -p "$APPDIR/usr/share/echo-recomp/runtime/src"
cp -a "$ROOT"/runtime/src/*.h "$APPDIR/usr/share/echo-recomp/runtime/src/"
cp -a "$ROOT/CMakeLists.txt" "$APPDIR/usr/share/echo-recomp/CMakeLists.txt"

# Bundle pure-Python packages with ctypes native libs (unicorn, capstone) from .venv
# so users don't need to install them manually. Do NOT bundle lz4: it is a CPython
# extension tied to the build Python ABI; tools/nso.py falls back to pure-Python LZ4.
SITE_PKGS="$(ls -d "$ROOT"/.venv/lib/python*/site-packages 2>/dev/null | head -n 1 || true)"
if [ -n "$SITE_PKGS" ]; then
    echo "==> Bundling Python packages (unicorn, capstone)"
    mkdir -p "$APPDIR/usr/share/echo-recomp/pylibs"
    for pkg in unicorn capstone; do
        if [ -d "$SITE_PKGS/$pkg" ]; then
            cp -a "$SITE_PKGS/$pkg" "$APPDIR/usr/share/echo-recomp/pylibs/"
        fi
    done
    find "$APPDIR/usr/share/echo-recomp/pylibs" -name '__pycache__' -type d -exec rm -rf {} + 2>/dev/null || true
else
    echo "WARNING: .venv site-packages not found; AppImage users will need unicorn/capstone installed."
fi

# Copy non-system shared libraries needed by echo_recomp (SDL2, FFmpeg, etc.).
# Core system/graphics libs stay on the host for driver compatibility.
skip_lib() {
    case "$1" in
        libc.so*|libm.so*|libdl.so*|librt.so*|libpthread.so*|libresolv.so*|libgcc_s.so*|libstdc++.so*|\
        ld-linux*.so*|libvulkan.so*|libGL*.so*|libEGL*.so*|libwayland*.so*|libX11*.so*|libXext*.so*|\
        libXcursor*.so*|libXi*.so*|libXrandr*.so*|libXss*.so*|libXfixes*.so*|libxcb*.so*|libxkb*.so*|\
        libdrm*.so*|libgbm*.so*|libasound*.so*|libpulse*.so*|libpipewire*.so*|libdbus*.so*|\
        libfontconfig*.so*|libfreetype*.so*|libudev*.so*|libsystemd*.so*)
            return 0 ;;
        *) return 1 ;;
    esac
}

echo "==> Bundling portable shared libraries"
ldd "$EXE" | awk '/=> \// { print $1, $3 }' | while read -r soname path; do
    if skip_lib "$soname"; then
        continue
    fi
    if [ -f "$path" ]; then
        cp -L "$path" "$APPDIR/usr/lib/$soname" 2>/dev/null || true
    fi
done

echo "==> AppDir ready: $APPDIR"
du -sh "$APPDIR"

APPIMAGETOOL=""
if command -v appimagetool >/dev/null 2>&1; then
    APPIMAGETOOL="appimagetool"
elif [ -x "$ROOT/tools/linux/appimagetool-${ARCH}.AppImage" ]; then
    APPIMAGETOOL="$ROOT/tools/linux/appimagetool-${ARCH}.AppImage"
fi

if [ -n "$APPIMAGETOOL" ]; then
    echo "==> Building $OUT_APPIMAGE"
    APPIMAGE_EXTRACT_AND_RUN=1 ARCH="$ARCH" "$APPIMAGETOOL" "$APPDIR" "$OUT_APPIMAGE"
    ls -lh "$OUT_APPIMAGE"
else
    echo ""
    echo "NOTE: appimagetool not found. AppDir is ready at:"
    echo "  $APPDIR"
    echo ""
    echo "To pack it into an AppImage, install appimagetool or run:"
    echo "  curl -fL -o $ROOT/tools/linux/appimagetool-${ARCH}.AppImage \\"
    echo "    https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-${ARCH}.AppImage"
    echo "  chmod +x $ROOT/tools/linux/appimagetool-${ARCH}.AppImage"
    echo "  ./tools/linux/appimage.sh"
fi
