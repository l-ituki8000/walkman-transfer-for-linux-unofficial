#!/usr/bin/env bash
# 使い方: packaging/build-deb.sh  -> dist/walkman-transfer_<ver>_all.deb
set -euo pipefail
cd "$(dirname "$0")/.."
VER=$(python3 -c "import re;print(re.search(r'VERSION = \"(.+?)\"',open('walkman_transfer.py').read()).group(1))")
ROOT=build/deb; rm -rf "$ROOT"
install -Dm755 walkman_transfer.py "$ROOT/usr/lib/walkman-transfer/walkman_transfer.py"
install -Dm644 gtk_ui.py "$ROOT/usr/lib/walkman-transfer/gtk_ui.py"
install -Dm644 icons/sun.svg "$ROOT/usr/lib/walkman-transfer/icons/sun.svg"
install -Dm644 icons/moon.svg "$ROOT/usr/lib/walkman-transfer/icons/moon.svg"
install -Dm755 AppRun "$ROOT/usr/lib/walkman-transfer/AppRun"
install -d "$ROOT/usr/bin"
printf '#!/bin/sh\nexec /usr/lib/walkman-transfer/AppRun "$@"\n' > "$ROOT/usr/bin/walkman-transfer"
chmod 755 "$ROOT/usr/bin/walkman-transfer"
install -Dm644 walkman-transfer.desktop "$ROOT/usr/share/applications/walkman-transfer.desktop"
install -Dm644 walkman-transfer.svg "$ROOT/usr/share/icons/hicolor/scalable/apps/walkman-transfer.svg"
install -d "$ROOT/DEBIAN"
cat > "$ROOT/DEBIAN/control" <<C
Package: walkman-transfer
Version: $VER
Section: sound
Priority: optional
Architecture: all
Depends: python3 (>= 3.8), python3-gi, gir1.2-gtk-4.0
Recommends: gir1.2-adw-1, gvfs-backends, gvfs-fuse, ffmpeg
Suggests: python3-tk
Maintainer: Ituki
Description: Lightweight Walkman transfer tool (MTP / USB mass storage)
 Copies audio (and video/images on supported models) to a Sony Walkman.
 Can also extract the audio track from video files with the system ffmpeg.
C
mkdir -p dist
dpkg-deb --root-owner-group --build "$ROOT" "dist/walkman-transfer_${VER}_all.deb"
