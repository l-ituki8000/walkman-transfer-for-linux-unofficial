#!/usr/bin/env bash
# 使い方: packaging/build-rpm.sh (rpmbuild が必要。Fedora: sudo dnf install rpm-build cmake gcc-c++ qt6-qtbase-devel)
set -euo pipefail
cd "$(dirname "$0")/.."
V=$(sed -n 's/^static const char \*const VERSION = "\(.*\)";/\1/p' src/main.cpp)
T=$(mktemp -d)
mkdir -p "$T/SOURCES" "$T/walkman-transfer-$V"
cp -r CMakeLists.txt src packaging icons README.md "$T/walkman-transfer-$V/"
tar -C "$T" -czf "$T/SOURCES/walkman-transfer-$V.tar.gz" "walkman-transfer-$V"
rpmbuild --define "_topdir $T" --define "ver $V" -bb packaging/walkman-transfer.spec
mkdir -p dist && cp "$T"/RPMS/*/*.rpm dist/
