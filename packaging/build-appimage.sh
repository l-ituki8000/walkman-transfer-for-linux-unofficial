#!/usr/bin/env bash
# 手元でビルドする場合の AppImage (appimagetool が PATH に必要)。Qt6 は同梱せず、OS の Qt6 (KDE Plasma 6 なら入っている) を使う軽量版。
# ブラウザの AppImage ビルダーを使う場合はこのスクリプトは不要です (README の「1.0.0 の変更」を参照)。
set -euo pipefail
cd "$(dirname "$0")/.."
A=build/AppDir; rm -rf "$A" build/appimage-build
cmake -S . -B build/appimage-build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build/appimage-build -j"$(nproc)"
DESTDIR="$PWD/$A" cmake --install build/appimage-build
install -Dm755 packaging/AppRun "$A/AppRun"
install -Dm644 packaging/walkman-transfer.desktop "$A/walkman-transfer.desktop"
install -Dm644 packaging/walkman-transfer.svg "$A/walkman-transfer.svg"
cp "$A/walkman-transfer.svg" "$A/.DirIcon"
mkdir -p dist
ARCH="$(uname -m)" appimagetool "$A" "dist/Walkman_Transfer-$(uname -m).AppImage"
