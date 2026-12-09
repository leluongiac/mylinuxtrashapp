#!/usr/bin/env bash
set -euo pipefail

if [ -f /etc/os-release ]; then
    . /etc/os-release
else
    echo "Cannot detect Linux distribution (/etc/os-release missing)."
    exit 1
fi

echo "Detected distro: ${ID:-unknown} (like: ${ID_LIKE:-none})"

case "${ID:-}" in
    arch|manjaro|endeavouros|cachyos|garuda)
        sudo pacman -S --needed base-devel cmake glfw mesa pkgconf
        ;;
    ubuntu|debian|linuxmint|pop|elementary|zorin)
        sudo apt-get update
        sudo apt-get install -y build-essential cmake pkg-config libglfw3-dev libgl-dev
        ;;
    fedora|rhel|centos|rocky|almalinux)
        sudo dnf install -y gcc-c++ cmake make pkgconf-pkg-config glfw-devel mesa-libGL-devel
        ;;
    opensuse*|suse)
        sudo zypper install -y gcc-c++ cmake make pkg-config glfw-devel Mesa-libGL-devel
        ;;
    alpine)
        sudo apk add --no-cache g++ cmake make pkgconf glfw-dev mesa-dev
        ;;
    *)
        case "${ID_LIKE:-}" in
            *arch*)   sudo pacman -S --needed base-devel cmake glfw mesa pkgconf ;;
            *debian*) sudo apt-get update && sudo apt-get install -y build-essential cmake pkg-config libglfw3-dev libgl-dev ;;
            *fedora*|*rhel*) sudo dnf install -y gcc-c++ cmake make pkgconf-pkg-config glfw-devel mesa-libGL-devel ;;
            *)
                echo "Unsupported distro '${ID:-unknown}'. Please install: C++20 compiler, cmake, make, glfw3-dev, and OpenGL (libGL)."
                exit 1
                ;;
        esac
        ;;
esac

echo "Dependencies installed successfully!"
