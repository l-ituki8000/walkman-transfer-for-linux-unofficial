#!/usr/bin/env bash
# 使い方: packaging/build-deb.sh  -> dist/walkman-transfer_<ver>_<arch>.deb
# 必要: cmake, g++ (または clang++), qt6-base-dev (Debian / Ubuntu 22.04 以降)
set -euo pipefail
cd "$(dirname "$0")/.."
VER=$(sed -n 's/^static const char \*const VERSION = "\(.*\)";/\1/p' src/main.cpp)
ARCH=$(dpkg --print-architecture)
rm -rf build/deb-build build/deb
cmake -S . -B build/deb-build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build/deb-build -j"$(nproc)"
DESTDIR="$PWD/build/deb" cmake --install build/deb-build
install -d build/deb/DEBIAN
cat > build/deb/DEBIAN/control <<C
Package: walkman-transfer
Version: $VER
Section: sound
Priority: optional
Architecture: $ARCH
Depends: libqt6widgets6 (>= 6.2), libqt6gui6 (>= 6.2), libqt6core6 (>= 6.2), libc6, libstdc++6
Recommends: ffmpeg, qt6-svg-plugins, gvfs-backends, gvfs-fuse, fonts-noto-cjk
Maintainer: Ituki
Description: Lightweight Walkman transfer tool (MTP / USB mass storage)
 Copies audio (and video/images on supported models) to a Sony Walkman.
 Can also extract the audio track from video files with the system ffmpeg.
 C++ / Qt6 Widgets.
C
mkdir -p dist
dpkg-deb --root-owner-group --build build/deb "dist/walkman-transfer_${VER}_${ARCH}.deb"
