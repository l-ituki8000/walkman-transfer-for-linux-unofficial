#!/usr/bin/env bash
# AppImage: 同梱Pythonは使わず、システムの python3 + PyGObject(GTK4) を利用する軽量版 (無ければ python3-tk)。
# 使い方: packaging/build-appimage.sh  (appimagetool が PATH に必要)
set -euo pipefail
cd "$(dirname "$0")/.."
A=build/AppDir; rm -rf "$A"
install -Dm755 walkman_transfer.py "$A/usr/lib/walkman-transfer/walkman_transfer.py"
install -Dm644 gtk_ui.py "$A/usr/lib/walkman-transfer/gtk_ui.py"
install -Dm644 walkman-transfer.desktop "$A/walkman-transfer.desktop"
install -Dm644 walkman-transfer.svg "$A/walkman-transfer.svg"
install -Dm644 icons/sun.svg "$A/usr/lib/walkman-transfer/icons/sun.svg"
install -Dm644 icons/moon.svg "$A/usr/lib/walkman-transfer/icons/moon.svg"
install -Dm755 AppRun "$A/usr/lib/walkman-transfer/AppRun"
printf '#!/bin/sh\nexec "$(dirname "$(readlink -f "$0")")/usr/lib/walkman-transfer/AppRun" "$@"\n' > "$A/AppRun"
chmod 755 "$A/AppRun"
mkdir -p dist
ARCH=x86_64 appimagetool "$A" dist/Walkman_Transfer-x86_64.AppImage
