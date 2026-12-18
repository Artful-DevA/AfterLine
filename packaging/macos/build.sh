#!/usr/bin/env bash
# Builds AfterLine for macOS (Apple silicon) from Homebrew packages, which
# run on the macOS version they were built on and later, so the app does too.
# It lays out a self-contained, ad-hoc signed app in a DMG:
#   dist/AfterLine.app (Qt frameworks and libraries in Contents/Frameworks,
#   the engines in Contents/MacOS/engines/{transcriber,summarizer})
#   dist/AfterLine-<version>-mac.dmg
# Homebrew: qt opus libogg sqlite pkgconf ninja cmake
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
build=${BUILD_DIR:-build-macos}
dist=$root/dist
app=$dist/AfterLine.app
version=$(sed -n 's/^project(AfterLine VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
qt=$(brew --prefix qt)

cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$dist" \
  -DCMAKE_PREFIX_PATH="$qt" -DCMAKE_OSX_DEPLOYMENT_TARGET="$(sw_vers -productVersion | cut -d. -f1).0" \
  ${AFTERLINE_EXTRA_CMAKE:-}
cmake --build "$build" -- -k 0  # every error at once
if [ "${SKIP_TESTS:-0}" != 1 ]; then
  (cd "$build" && QT_QPA_PLATFORM=offscreen ctest --output-on-failure)
fi
rm -rf "$dist"
cmake --install "$build"

# Qt frameworks, plugins and the Homebrew libraries the app uses.
"$qt/bin/macdeployqt" "$app" -verbose=1

# The engines live in their own folders (each with its own ggml); point
# what they need from Homebrew at the copies in Contents/Frameworks.
fw=$app/Contents/Frameworks
fix() {  # Mach-O file, its path to Contents/Frameworks from @loader_path
  local file=$1 rpath=$2 dep rel
  chmod u+w "$file"
  otool -L "$file" | tail -n +2 | awk '{print $1}' | while read -r dep; do
    case "$dep" in
      /opt/homebrew/*|/usr/local/*) ;;
      *) continue ;;
    esac
    if [[ "$dep" == *.framework/* ]]; then
      rel=$(echo "$dep" | sed -E 's#^.*/([^/]+\.framework/)#\1#')
      [ -e "$fw/$rel" ] || { echo "missing framework for $dep" >&2; exit 1; }
    else
      rel=$(basename "$dep")
      if [ ! -e "$fw/$rel" ]; then
        cp "$dep" "$fw/$rel"
        chmod u+w "$fw/$rel"
        install_name_tool -id "@rpath/$rel" "$fw/$rel"
        fix "$fw/$rel" "@loader_path"
      fi
    fi
    install_name_tool -change "$dep" "@rpath/$rel" "$file"
  done
  install_name_tool -add_rpath "$rpath" "$file" 2>/dev/null || true
}
for dir in "$app"/Contents/MacOS/engines/*/; do
  for f in "$dir"*; do
    file "$f" | grep -q Mach-O || continue
    fix "$f" "@loader_path/../../../Frameworks"
  done
done

# macdeployqt points Qt's own libraries at @executable_path/../Frameworks,
# which for an engine (Contents/MacOS/engines/<name>/) is engines/Frameworks.
ln -s ../../Frameworks "$app/Contents/MacOS/engines/Frameworks"

# Ad-hoc signature: required on Apple silicon. Not notarised, so macOS asks
# the first time it is opened (see the website's Mac instructions).
find "$app" -type f -print0 | while IFS= read -r -d '' f; do
  if file "$f" | grep -q Mach-O; then
    codesign --force --sign - "$f"
  fi
done
codesign --force --deep --sign - "$app"
codesign --verify --deep --strict "$app"

# The disk image: the app, a shortcut to Applications, and how to open it.
stage=$(mktemp -d)
cp -R "$app" "$stage/"
ln -s /Applications "$stage/Applications"
cp packaging/macos/How-to-open-AfterLine.txt "$stage/How to open AfterLine.txt"
hdiutil create -volname AfterLine -srcfolder "$stage" -ov -format UDZO "$dist/AfterLine-$version-mac.dmg"
echo "Built $dist/AfterLine-$version-mac.dmg"
