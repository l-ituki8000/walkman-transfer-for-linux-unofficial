#!/usr/bin/env bash
# 使い方: packaging/build-rpm.sh (rpmbuild が必要。Fedora系: dnf install rpm-build)
set -euo pipefail
cd "$(dirname "$0")/.."
V=$(python3 -c "import re;print(re.search(r'VERSION = \"(.+?)\"',open('walkman_transfer.py').read()).group(1))")
T=$(mktemp -d)
mkdir -p "$T/SOURCES" "$T/walkman-transfer-$V"
cp -r walkman_transfer.py gtk_ui.py AppRun icons walkman-transfer.desktop walkman-transfer.svg "$T/walkman-transfer-$V/"
tar -C "$T" -czf "$T/SOURCES/walkman-transfer-$V.tar.gz" "walkman-transfer-$V"
rpmbuild --define "_topdir $T" --define "ver $V" -bb packaging/walkman-transfer.spec
mkdir -p dist && cp "$T"/RPMS/noarch/*.rpm dist/
