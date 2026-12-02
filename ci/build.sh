#!/usr/bin/env bash
# Builds and packages WT Plotter inside a CI container.
# Usage: ci/build.sh linux|windows
# Output: dist/wtplotter-<target>/ (and dist/WT_Plotter-x86_64.AppImage on Linux).
set -euo pipefail

target="${1:?usage: ci/build.sh linux|windows}"
src="$(cd "$(dirname "$0")/.." && pwd)"
build="$src/build/ci-$target"
dist="$src/dist/wtplotter-$target"
jobs="${CI_JOBS:-$(nproc)}"

case "$target" in
    linux) toolchain=() ;;
    windows) toolchain=(-DCMAKE_TOOLCHAIN_FILE="$src/ci/mingw-toolchain.cmake") ;;
    *) echo "unknown target '$target'" >&2; exit 2 ;;
esac

echo "== Configuring $target (jobs: $jobs)"
cmake -S "$src" -B "$build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DWTPLOTTER_DISCORD=OFF \
    -DWTPLOTTER_BUILD_TOOLS=ON \
    "${toolchain[@]}"

echo "== Building $target"
# CI_KEEP_GOING=1 reports every compile error in one run
keep_going=()
[ "${CI_KEEP_GOING:-0}" = 1 ] && keep_going=(-- -k 0)
cmake --build "$build" --parallel "$jobs" "${keep_going[@]}"

if [ "$target" = linux ]; then
    # Every map image must decode with the app's SDL_image
    echo "== Checking assets"
    "$build/check_assets" "$src/assets"
fi

echo "== Packaging $target"
rm -rf "$dist"
mkdir -p "$dist"
if [ "$target" = windows ]; then
    cp "$build/wtplotter.exe" "$dist/"
else
    cp "$build/wtplotter" "$dist/"
fi
cp -r "$src/assets" "$dist/assets"
file "$dist"/wtplotter*

if [ "$target" = linux ]; then
    # The app looks for assets/ next to its executable
    echo "== Building AppImage"
    appdir="$build/AppDir"
    rm -rf "$appdir"
    mkdir -p "$appdir/usr/bin"
    cp "$build/wtplotter" "$appdir/usr/bin/"
    cp -r "$src/assets" "$appdir/usr/bin/assets"
    rm -f "$src"/dist/WT_Plotter-*.AppImage
    # No FUSE in containers: linuxdeploy extracts and runs
    (cd "$src/dist" && APPIMAGE_EXTRACT_AND_RUN=1 \
        OUTPUT=WT_Plotter-x86_64.AppImage LDAI_OUTPUT=WT_Plotter-x86_64.AppImage \
        linuxdeploy --appdir "$appdir" \
            --executable "$appdir/usr/bin/wtplotter" \
            --desktop-file "$src/ci/appimage/wtplotter.desktop" \
            --icon-file "$src/ci/appimage/wtplotter.png" \
            --output appimage)
    file "$src"/dist/WT_Plotter-*.AppImage
fi
echo "== Done: $dist"
