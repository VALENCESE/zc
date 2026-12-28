#!/bin/sh
# zc installer (Linux and macOS; on Windows use WSL).
#
#   From a checkout:   ./install.sh
#   From the internet: curl -fsSL https://raw.githubusercontent.com/VALENCESE/zc/master/install.sh | sh
#
# Installs `zc` (the compiler) and `zarc` (runs .zrc files like python runs .py files; it is
# the same binary under another name) into $PREFIX/bin (default ~/.local/bin, no sudo needed).
# It downloads a prebuilt binary from the latest GitHub release and, if there is none for
# this machine, builds from source (needs make and a C compiler).
#
# Settings:  PREFIX=/usr/local   install somewhere else (may need sudo)
#            ZC_REPO=owner/zc    GitHub repository to download from
#            ZC_FROM_SOURCE=1    never download a binary, always build

set -eu

REPO="${ZC_REPO:-VALENCESE/zc}"
PREFIX="${PREFIX:-$HOME/.local}"
BIN="$PREFIX/bin"

say() { printf '%s\n' "$*"; }
die() { printf 'install.sh: %s\n' "$*" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

os=$(uname -s | tr 'A-Z' 'a-z')
arch=$(uname -m)
case "$os" in
    linux|darwin) ;;
    *) die "unsupported system '$os': zc runs on Linux and macOS (on Windows, use WSL)" ;;
esac
case "$arch" in
    x86_64|amd64) arch=x86_64 ;;
    aarch64|arm64) arch=aarch64 ;;
    armv7l|armv8l) arch=armv7 ;;   # 32-bit ARM, e.g. a Raspberry Pi 3 running a 32-bit OS
    *) die "unsupported CPU '$arch' (zc supports x86_64, aarch64 and 32-bit ARMv7)" ;;
esac

build_from() { # $1 = directory containing the Makefile
    have make || die "'make' is needed to build zc from source"
    have "${CC:-cc}" || have gcc || have clang || die "a C compiler is needed to build zc (install gcc or clang)"
    make -C "$1" install PREFIX="$PREFIX"
}

download() { # $1 = url, $2 = output file
    if have curl; then curl -fsSL "$1" -o "$2"
    elif have wget; then wget -q "$1" -O "$2"
    else return 1; fi
}

mkdir -p "$BIN"

if [ -f "$0" ] && [ -f "$(dirname "$0")/Makefile" ] && [ -d "$(dirname "$0")/metal" ]; then
    say "Building zc from this checkout..."
    build_from "$(cd "$(dirname "$0")" && pwd)"
else
    installed=0
    if [ -z "${ZC_FROM_SOURCE:-}" ]; then
        url="https://github.com/$REPO/releases/latest/download/zc-$os-$arch"
        say "Downloading $url"
        if download "$url" "$BIN/zc.part" 2>/dev/null; then
            chmod +x "$BIN/zc.part"
            mv "$BIN/zc.part" "$BIN/zc"
            installed=1
        else
            rm -f "$BIN/zc.part"
            say "No prebuilt binary for $os-$arch; building from source instead."
        fi
    fi
    if [ "$installed" -eq 0 ]; then
        tmp=$(mktemp -d)
        trap 'rm -rf "$tmp"' EXIT
        download "https://github.com/$REPO/archive/refs/heads/master.tar.gz" "$tmp/zc.tar.gz" ||
            die "could not download the source (need curl or wget, and a correct ZC_REPO)"
        tar -xzf "$tmp/zc.tar.gz" -C "$tmp"
        dir=$(find "$tmp" -maxdepth 2 -name Makefile -exec dirname {} \; | head -n 1)
        [ -n "$dir" ] || die "downloaded source has no Makefile"
        build_from "$dir"
    fi
fi

ln -sf zc "$BIN/zarc"
"$BIN/zc" --version || die "installed, but '$BIN/zc' does not run"
"$BIN/zarc" --version

if ! have cc && ! have gcc && ! have clang; then
    say ""
    say "Note: zc compiles your programs through a C compiler, and none was found."
    say "      Install one (Debian/Ubuntu: sudo apt install build-essential; Fedora: sudo dnf install gcc;"
    say "      macOS: xcode-select --install)."
fi

case ":$PATH:" in
    *":$BIN:"*) ;;
    *) say ""
       say "Add zc to your PATH:"
       say "    echo 'export PATH=\"$BIN:\$PATH\"' >> ~/.profile    # then open a new terminal" ;;
esac
