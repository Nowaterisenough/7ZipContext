#!/bin/bash
set -euo pipefail

source_app=$1
deploy_tool=$2
out=$3
updater=$4
repo=$(cd "$(dirname "$0")/../.." && pwd)
mkdir -p "$out"
work=$(mktemp -d "$out/.package.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
bundle="$work/NestZip.app"
ditto "$source_app" "$bundle"
resources="$bundle/Contents/Resources"
mkdir -p "$resources/licenses" "$work/AppIcon.iconset"
cp "$repo/LICENSE" "$repo/licenses/JX3DPS-MIT.txt" "$resources/licenses/"
cp "$repo/3rd/7zip/DOC/"{License,copying,unRarLicense}.txt "$resources/licenses/"
for size in 16 32 128 256 512; do
    sips -z "$size" "$size" "$repo/Package/Assets/icon.png" --out "$work/AppIcon.iconset/icon_${size}x${size}.png" >/dev/null
    sips -z "$((size * 2))" "$((size * 2))" "$repo/Package/Assets/icon.png" --out "$work/AppIcon.iconset/icon_${size}x${size}@2x.png" >/dev/null
done
iconutil -c icns "$work/AppIcon.iconset" -o "$resources/AppIcon.icns"
mkdir -p "$bundle/Contents/Helpers"
install -m 755 "$updater" "$bundle/Contents/Helpers/NestZipUpdate"
codesign --force --sign - "$bundle/Contents/Helpers/NestZipUpdate"
"$deploy_tool" "$bundle" -no-strip -codesign=-
codesign --verify --deep --strict "$bundle"
QT_QPA_PLATFORM=cocoa "$bundle/Contents/MacOS/NestZip" --smoke-test
version=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$bundle/Contents/Info.plist")
arch=$(lipo -archs "$bundle/Contents/MacOS/NestZip" | tr ' ' '-')
filename="NestZip-$version-macos-$arch.dmg"
mkdir "$work/image"
mv "$bundle" "$work/image/"
ln -s /Applications "$work/image/Applications"
hdiutil create -volname 'NestZip' -srcfolder "$work/image" -format UDZO "$work/$filename"
hdiutil verify "$work/$filename"
mv "$work/$filename" "$out/$filename"
if [[ -e "$out/NestZip.app" ]]; then
    mv "$out/NestZip.app" "$work/previous.app"
fi
mv "$work/image/NestZip.app" "$out/"
echo "$out/$filename"
