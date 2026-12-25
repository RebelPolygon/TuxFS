#!/bin/bash
# Builds the .deb in a copy of the source: packaging/build-deb.sh [OUTPUT-FOLDER [ARCHITECTURE]]
# Needs: build-essential debhelper libgtk-4-dev qt6-base-dev libssl-dev python3
# For another processor (arm64, riscv64) setup-cross.sh installs what it takes. Its self-test is
# left out, as it cannot run here.
set -e
top=$(cd "$(dirname "$0")/.." && pwd) out=$(mkdir -p "${1:-dist}" && cd "${1:-dist}" && pwd)
work=$(mktemp -d)
mkdir "$work/tuxfs"
tar -C "$top" --exclude-vcs --exclude='./build*' --exclude=./dist --exclude=./packaging -cf - . | tar -C "$work/tuxfs" -xf -
cp -r "$top/packaging/debian" "$work/tuxfs/debian"
cd "$work/tuxfs"
arch=${2:-$(dpkg --print-architecture)}
if [ "$arch" = "$(dpkg --print-architecture)" ]; then
    dpkg-buildpackage -b -us -uc -rfakeroot
else
    DEB_BUILD_OPTIONS=nocheck dpkg-buildpackage -b -us -uc -rfakeroot -d -a"$arch" -Pcross,nocheck
fi
cp ../*.deb "$out/"
echo "Built in $out:"; ls "$out"/*.deb
