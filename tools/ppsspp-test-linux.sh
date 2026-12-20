#!/bin/bash
# Linux/Hyprland port of tools/ppsspp-test.ps1.
# Runs the PSP5_TEST build in PPSSPP with a scripted test and grabs each
# screenshot when the app writes ms0:/PSP5/shots/<name>.req.
#   tools/ppsspp-test-linux.sh tools/tests/settings.txt /tmp/opencode/shots/stock
# Options (env): TIMEOUT=120 STARTMARK=0 MEMSTICK=~/.config/ppsspp/PSP EXE=PPSSPPSDL
set -u
SCRIPT="$1"; OUT="$2"
TIMEOUT="${TIMEOUT:-120}"
STARTMARK="${STARTMARK:-0}"
MEMSTICK="${MEMSTICK:-$HOME/.config/ppsspp}"  # ms0: root: ms0:/PSP/GAME -> $MEMSTICK/PSP/GAME
EXE="${EXE:-PPSSPPSDL}"
PROJECT="$(cd "$(dirname "$0")/.." && pwd)"
SHOTS="$MEMSTICK/PSP5/shots"
mkdir -p "$OUT" "$MEMSTICK/PSP/GAME/PSP5" "$SHOTS"

cp -f "$PROJECT/dist-test/PSP/GAME/PSP5/EBOOT.PBP" "$MEMSTICK/PSP/GAME/PSP5/EBOOT.PBP"
cp -f "$SCRIPT" "$MEMSTICK/PSP5/test.txt"
# PPSSPP rejects flash0 font opens (invalid flag), so the build falls back to ms0:/PSP5/font/
mkdir -p "$MEMSTICK/PSP5/font"
for f in ltn0 ltn4 jpn0; do
    cp -f "/usr/share/ppsspp/assets/flash0/font/$f.pgf" "$MEMSTICK/PSP5/font/" 2>/dev/null
done
rm -rf "$SHOTS"/*.req
if [ "$STARTMARK" -gt 0 ]; then
    echo "$STARTMARK" > "$MEMSTICK/PSP5/starting"
else
    rm -f "$MEMSTICK/PSP5/starting"
fi

mapfile -t NAMES < <(grep -E '^[[:space:]]*shot[[:space:]]' "$SCRIPT" | awk '{print $2}')

"$EXE" "$MEMSTICK/PSP/GAME/PSP5/EBOOT.PBP" >/dev/null 2>&1 &
PID=$!
sleep 1.5

done_count=0
t0=$SECONDS
while [ "$done_count" -lt "${#NAMES[@]}" ] && [ $((SECONDS - t0)) -lt "$TIMEOUT" ]; do
    name="${NAMES[$done_count]}"
    req="$SHOTS/$name.req"
    if [ -f "$req" ]; then
        sleep 0.25
        geom=$(hyprctl clients -j 2>/dev/null | jq -r ".[] | select(.pid==$PID) | \"\(.at[0]),\(.at[1]) \(.size[0])x\(.size[1])\"" | head -1)
        if [ -n "$geom" ]; then
            grim -g "$geom" "$OUT/$name.png" 2>/dev/null
        else
            grim "$OUT/$name.png" 2>/dev/null
        fi
        rm -f "$req"
        done_count=$((done_count + 1))
    else
        sleep 0.2
    fi
done

kill -9 "$PID" 2>/dev/null
wait "$PID" 2>/dev/null
rm -f "$MEMSTICK/PSP5/test.txt"
echo "$done_count of ${#NAMES[@]} shots in $OUT"
