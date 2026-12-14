#!/bin/bash
# Package the release app using the Qt installation it was built against.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
build="$(cd "${1:-$root/build}" && pwd)"
dist="${2:-$root/dist}"
mkdir -p "$dist"
dist="$(cd "$dist" && pwd)"
stage="$(mktemp -d "$dist/.frameviewer.XXXXXXXX")"
trap 'rm -rf "$stage"' EXIT
app="$stage/FrameViewer.app"
cache_path() { sed -n "s,^$1:[^=]*=,,p" "$build/CMakeCache.txt" | head -1; }
qt="$(cd "$(cache_path Qt6_DIR)/../../.." && pwd)"
fflib="$(dirname "$(cache_path FFMPEG_AVFORMAT_LIBRARY)")"
ditto "$build/FrameViewer.app" "$app"
contents="$app/Contents"
mkdir -p "$contents/Resources"
ditto "$root/packaging/licenses" "$contents/Resources/licenses"
cp "$root/packaging/THIRD-PARTY.txt" "$contents/Resources/"
for module in qtbase qtmultimedia; do
    for manifest in "$qt/sbom/$module"-*.spdx.json; do
        if [[ -f "$manifest" ]]; then cp "$manifest" "$contents/Resources/licenses/"; fi
    done
done
# The same artwork is used by the widget and Finder.
QT_QPA_PLATFORM=offscreen "$build/FrameViewer.app/Contents/MacOS/FrameViewer" --export-icon "$stage/original.png"
mkdir "$stage/FrameViewer.iconset"
for size in 16 32 128 256 512; do
    for scale in 1 2; do
        suffix=""; if [[ $scale == 2 ]]; then suffix="@2x"; fi
        sips -z "$((size * scale))" "$((size * scale))" "$stage/original.png" \
            --out "$stage/FrameViewer.iconset/icon_${size}x${size}${suffix}.png" >/dev/null
    done
done
iconutil -c icns "$stage/FrameViewer.iconset" -o "$contents/Resources/FrameViewer.icns"

# The app uses Cocoa widgets and Darwin audio. Include these plugins explicitly
# so an alternate Qt FFmpeg build cannot shadow the review decoder.
plugin_args=()
for plugin in platforms/libqcocoa.dylib styles/libqmacstyle.dylib multimedia/libdarwinmediaplugin.dylib tls/libqsecuretransportbackend.dylib; do
    mkdir -p "$contents/PlugIns/$(dirname "$plugin")"
    cp "$qt/plugins/$plugin" "$contents/PlugIns/$plugin"
    plugin_args+=("-executable=$contents/PlugIns/$plugin")
done
"$qt/bin/macdeployqt" "$app" -no-plugins "-libpath=$fflib" "-libpath=$qt/lib" \
    "${plugin_args[@]}" -always-overwrite -codesign=-
mkdir -p "$contents/Helpers"
cp "$build/FrameViewerUpdater" "$contents/Helpers/"
codesign --force --sign - "$contents/Helpers/FrameViewerUpdater"
cat >"$contents/Resources/qt.conf" <<'QTCONF'
[Paths]
Plugins=PlugIns
QTCONF
codesign --force --sign - "$app"
codesign --verify --deep --strict "$app"

# Check every transitive Mach-O dependency after relocation, including plugins.
python3 "$root/scripts/check-macos-bundle.py" "$app"
out="$dist/FrameViewer.app"
if [[ -e "$out" ]]; then
    [[ "$(/usr/libexec/PlistBuddy -c 'Print CFBundleIdentifier' "$out/Contents/Info.plist")" == local.frameviewer.player ]]
    mv "$out" "$stage/previous.app"
fi
if ! mv "$app" "$out"; then
    if [[ -e "$stage/previous.app" ]]; then mv "$stage/previous.app" "$out"; fi
    exit 1
fi
echo "$out"
