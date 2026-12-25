#!/bin/bash
# Prepares an Ubuntu 24.04 for building the .deb packages for another processor, as root:
# packaging/setup-cross.sh arm64|riscv64. The packages for two of them do not fit side by side.
set -e
[ "$(id -u)" = 0 ] && [ $# = 1 ] || { echo "usage, as root: $0 arm64|riscv64"; exit 1; }
export DEBIAN_FRONTEND=noninteractive
native=$(dpkg --print-architecture)
cat > /etc/apt/sources.list.d/ubuntu.sources <<EOT
Types: deb
URIs: http://archive.ubuntu.com/ubuntu
Suites: noble noble-updates noble-security
Components: main universe
Architectures: $native
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg

Types: deb
URIs: http://ports.ubuntu.com/ubuntu-ports
Suites: noble noble-updates noble-security
Components: main universe
Architectures: $1
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
EOT
dpkg --add-architecture "$1"
apt-get update -q
# Without qemu, GLib would want a Python for the other processor, which cannot be installed.
apt-get install -y --no-install-recommends build-essential debhelper fakeroot pkgconf python3 file \
    libglib2.0-dev-bin gtk-update-icon-cache qt6-base-dev-tools qemu-user-static
apt-get install -y --no-install-recommends "crossbuild-essential-$1" "libgtk-4-dev:$1" \
    "qt6-base-dev:$1" "libssl-dev:$1"
