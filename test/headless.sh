#!/bin/sh
# Проверка собранной папки без экрана: Xvfb 24 бит → игра → снимок через WAIT секунд → test/out-*/shot.png.
#   test/headless.sh <папка с игрой>
# Xvfb: системный (пакет xvfb) или своя команда в XVFB (например, через qemu), xwd — системный или XWD.
# Не запускается, если в этой папке игра уже работает (общие game/ и журнал).
set -u
D=$(realpath "${1:?папка с игрой}")
T=$(dirname "$(realpath "$0")")
WAIT=${WAIT:-50}; N=${N:-77}
XVFB=${XVFB:-Xvfb}; XWD=${XWD:-xwd}
if pgrep -f "$D/game/theocracy.real" >/dev/null; then echo "Игра уже запущена из $D — тест не запускаю." >&2; exit 1; fi
OUT=$T/out-$(date +%Y%m%d-%H%M%S); mkdir -p "$OUT"
$XVFB :$N -screen 0 1024x768x24 >"$OUT/xvfb.log" 2>&1 &
XV=$!
sleep 4
# 127.0.0.1, а не localhost: старая glibc игры не разрешает имена без своего /etc/hosts
DISPLAY=127.0.0.1:$N NOSOUND=1 "$D/theocracy" >"$OUT/launcher.log" 2>&1 &
G=$!
sleep "$WAIT"
$XWD -display 127.0.0.1:$N -root -silent >"$OUT/shot.xwd" 2>>"$OUT/xvfb.log"
kill $G 2>/dev/null; sleep 2; kill $XV 2>/dev/null
cp "$D/game/theocracy.log" "$OUT/" 2>/dev/null
python3 -I "$T/xwd2png.py" "$OUT/shot.xwd" "$OUT/shot.png" && rm -f "$OUT/shot.xwd"
grep -E '^theoshim:|Fatal|qemu:' "$OUT/theocracy.log" 2>/dev/null
echo "$OUT/shot.png"
