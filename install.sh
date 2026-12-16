#!/bin/sh
# Install NestZip for Apple Silicon from the latest GitHub release.
set -eu

fail() {
    echo "NestZip: $*" >&2
    exit 1
}

[ "$(uname -s)" = Darwin ] && [ "$(sysctl -n hw.optional.arm64)" = 1 ] || fail '需要 Apple Silicon Mac。'
apps=${NESTZIP_APP_DIR:-/Applications}
if [ -z "${NESTZIP_APP_DIR:-}" ] && [ ! -w "$apps" ] && [ ! -e "$apps/NestZip.app" ]; then
    apps="$HOME/Applications"
fi
mkdir -p "$apps"
app="$apps/NestZip.app"
if [ -e "$app" ] || [ -L "$app" ]; then
    [ ! -L "$app" ] && [ "$(plutil -extract CFBundleIdentifier raw "$app/Contents/Info.plist")" = com.nowaterisenough.7zipcontext ] || fail "目标已被占用：$app"
    echo "NestZip 已安装，可在设置中检查更新。"
    exec open "$app"
fi

work=$(mktemp -d "$apps/.NestZip-install.XXXXXXXX")
mount="$work/image"
cleanup() {
    if [ -d "$mount" ]; then
        hdiutil detach "$mount" -quiet || return
    fi
    rm -rf "$work"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
fetch() {
    curl --proto '=https' --proto-redir '=https' -fsSL --retry 2 -o "$2" "$1"
}
fetch 'https://api.github.com/repositories/1112014166/releases/latest' "$work/release.json"
tag=$(plutil -extract tag_name raw "$work/release.json")
case "$tag" in *[!v0-9.]*|'') fail '无效的版本号。' ;; esac
echo "$tag" | grep -Eq '^v[0-9]+\.[0-9]+\.[0-9]+$' || fail '无效的版本号。'
version=${tag#v}
file="NestZip-$version-macos-arm64.dmg"
base="https://github.com/Nowaterisenough/NestZip/releases/download/$tag"
echo "正在下载 NestZip ${tag}…"
fetch "$base/SHA256SUMS.txt" "$work/SHA256SUMS.txt"
expected=$(awk -v file="$file" '$2 == file {print $1}' "$work/SHA256SUMS.txt")
[ "${#expected}" -eq 64 ] || fail '找不到唯一的安装包校验值。'
fetch "$base/$file" "$work/$file"
actual=$(shasum -a 256 "$work/$file" | awk '{print $1}')
[ "$actual" = "$expected" ] || fail '安装包校验失败。'
hdiutil attach -readonly -nobrowse -noautoopen -quiet -mountpoint "$mount" "$work/$file"
ditto "$mount/NestZip.app" "$work/NestZip.app"
plist="$work/NestZip.app/Contents/Info.plist"
[ "$(plutil -extract CFBundleIdentifier raw "$plist")" = com.nowaterisenough.7zipcontext ] || fail '应用标识不符。'
[ "$(plutil -extract CFBundleShortVersionString raw "$plist")" = "$version" ] || fail '应用版本不符。'
codesign --verify --deep --strict "$work/NestZip.app"
mv -n "$work/NestZip.app" "$apps/"
[ ! -e "$work/NestZip.app" ] || fail '安装目录已被占用。'
echo "已安装到 $app"
open "$app"
