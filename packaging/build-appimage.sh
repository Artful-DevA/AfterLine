#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# Builds a portable AppImage in ./dist/. Run as root in the oldest Ubuntu you
# want to support (the AppImage needs a glibc at least as new as the build's):
#
#   docker run --rm -v "$PWD:/src" -w /src ubuntu:22.04 packaging/build-appimage.sh
#
# The AppImage still needs the system's PipeWire audio service (it talks to
# it like every other application); it bundles Qt and the AI engines.

set -eu

export DEBIAN_FRONTEND=noninteractive
apt-get update -q
apt-get install -y -q --no-install-recommends build-essential cmake pkg-config git ca-certificates \
    qt6-base-dev qt6-base-dev-tools libqt6svg6-dev qt6-wayland libgl-dev libpipewire-0.3-dev libopus-dev \
    libogg-dev libsqlite3-dev wget file patchelf libfuse2 squashfs-tools
git config --global --add safe.directory '*' 2>/dev/null || true
. packaging/vulkan-tools.sh

ARCH=$(uname -m)
fetch() {
    wget -q --tries=6 --waitretry=10 --retry-connrefused \
        --retry-on-http-error=404,429,500,502,503,504 -O "$1" "$2"
}
TOOLS=/tmp/appimage-tools
mkdir -p "$TOOLS"
for tool in linuxdeploy linuxdeploy-plugin-qt; do
    if [ ! -x "$TOOLS/$tool-$ARCH.AppImage" ]; then
        fetch "$TOOLS/$tool-$ARCH.AppImage" \
            "https://github.com/linuxdeploy/$tool/releases/download/continuous/$tool-$ARCH.AppImage"
        chmod +x "$TOOLS/$tool-$ARCH.AppImage"
    fi
done
if [ ! -f "$TOOLS/runtime-$ARCH" ]; then
    fetch "$TOOLS/runtime-$ARCH" "https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-$ARCH"
fi
export LDAI_RUNTIME_FILE="$TOOLS/runtime-$ARCH"
export APPIMAGE_EXTRACT_AND_RUN=1
export PATH="$TOOLS:$PATH"

BUILD=build-appimage
cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DAFTERLINE_BUILD_TESTS=OFF \
    -DAFTERLINE_VULKAN=ON
cmake --build "$BUILD" -j"$(nproc)"
rm -rf "$BUILD/AppDir"
DESTDIR="$PWD/$BUILD/AppDir" cmake --install "$BUILD"

VERSION=$(sed -n 's/^project(AfterLine VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
export QMAKE=/usr/lib/qt6/bin/qmake
[ -x "$QMAKE" ] || QMAKE=$(command -v qmake6)
export EXTRA_QT_PLUGINS="svg;iconengines;imageformats"
# offscreen: lets "afterline --version" and checks run without a display.
export EXTRA_PLATFORM_PLUGINS="libqwayland-egl.so;libqwayland-generic.so;libqoffscreen.so"
export LDAI_OUTPUT="AfterLine-${VERSION}-${ARCH}.AppImage"
export LINUXDEPLOY_OUTPUT_VERSION="$VERSION"

cd "$BUILD"
# The engines' private libraries (ggml, whisper, llama) sit next to them with
# RPATH $ORIGIN; listing the engines lets linuxdeploy bundle their system deps.
ENGINES=""
for e in $(find AppDir/usr -type f -path '*/afterline/*/afterline-*'); do
    ENGINES="$ENGINES --executable $e"
done
[ -n "$ENGINES" ] || { echo "engines missing from AppDir" >&2; exit 1; }
# shellcheck disable=SC2086
"linuxdeploy-$ARCH.AppImage" --appdir AppDir $ENGINES \
    --desktop-file AppDir/usr/share/applications/io.github.Artful_DevA.AfterLine.desktop \
    --icon-file AppDir/usr/share/icons/hicolor/256x256/apps/io.github.Artful_DevA.AfterLine.png \
    --plugin qt
# linuxdeploy fixes the copies it puts in usr/bin, but AfterLine starts the
# engines from their own folders: point those at the bundled libraries (Qt,
# Opus, ...) in usr/lib too, and drop the unused copies.
for e in $(find AppDir/usr -type f -path '*/afterline/*/afterline-*'); do
    dir=$(dirname "$e")
    rel=$(realpath --relative-to="$dir" AppDir/usr/lib)
    patchelf --set-rpath "\$ORIGIN:\$ORIGIN/$rel" "$e"
    rm -f "AppDir/usr/bin/$(basename "$e")"
done
# Check: every engine resolves all its libraries from the AppDir alone.
for e in $(find AppDir/usr -type f -path '*/afterline/*/afterline-*'); do
    if ldd "$e" | grep -q "libQt6Core.so.6 => /usr/lib\|not found"; then
        echo "engine $e does not use the bundled libraries:" >&2
        ldd "$e" >&2
        exit 1
    fi
done
"linuxdeploy-$ARCH.AppImage" --appdir AppDir --output appimage
cd ..
mkdir -p dist
mv "$BUILD/$LDAI_OUTPUT" dist/
echo "Built dist/$LDAI_OUTPUT"
