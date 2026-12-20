#!/bin/bash
# Hearth (based on psp5 by 08Weber)
# Builds the launcher AND companion HW-accelerated MP4 player (PLAYER.PBP):
#   dist/PSP/GAME/PSP5/{EBOOT.PBP,PLAYER.PBP}        (ARK-5 version)
#   dist-ark4/PSP/GAME/PSP5/{EBOOT.PBP,PLAYER.PBP}   (ARK-4 version, "ark4")
# Both also work on PSP Go (auto-detects ef0:).
set -e
. /etc/profile.d/pspdev.sh
cd "$(dirname "$0")/.."

build_player() {
    local dest="$1"
    make -C player clean >/dev/null
    make -C player -j"$(nproc)"
    mkdir -p "$dest"
    cp player/EBOOT.PBP "$dest/PLAYER.PBP"
    make -C player clean >/dev/null
    ls -l "$dest/PLAYER.PBP"
}

if [ "$1" = "test" ]; then
    make clean >/dev/null
    make -j"$(nproc)" EXTRA=-DPSP5_TEST
    mkdir -p dist-test/PSP/GAME/PSP5
    cp EBOOT.PBP dist-test/PSP/GAME/PSP5/EBOOT.PBP
    make clean >/dev/null
    ls -l dist-test/PSP/GAME/PSP5/EBOOT.PBP
    exit 0
fi

if [ "$1" = "ark4" ]; then
    make clean >/dev/null
    make -j"$(nproc)" ARK=4
    mkdir -p dist-ark4/PSP/GAME/PSP5
    cp EBOOT.PBP dist-ark4/PSP/GAME/PSP5/EBOOT.PBP
    make clean >/dev/null
    build_player dist-ark4/PSP/GAME/PSP5
    ls -l dist-ark4/PSP/GAME/PSP5/EBOOT.PBP
    exit 0
fi

if [ "$1" = "player" ]; then
    build_player dist/PSP/GAME/PSP5
    exit 0
fi

if [ "$1" = "clean" ]; then
    make clean
    make -C player clean
    rm -rf dist dist-ark4 dist-test player/test-build
    exit 0
fi

make clean >/dev/null
make -j"$(nproc)"
mkdir -p dist/PSP/GAME/PSP5
cp EBOOT.PBP dist/PSP/GAME/PSP5/EBOOT.PBP
make clean >/dev/null
build_player dist/PSP/GAME/PSP5
ls -l dist/PSP/GAME/PSP5/EBOOT.PBP
