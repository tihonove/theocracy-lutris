#!/bin/sh
# Из образа CD2 собрать папку с игрой:   ./build.sh <THEOCRACY_DISC2.cue | THEOCRACY_DISC2.mds> <папка> [x86_64|aarch64]
# Издание с archive.org: данные и Linux-порт на CD1, ролики и музыка на CD2 — тогда CD1=<THEOCRACY_DISC1.cue> ./build.sh ...
#
#   1. tools/fetch-deps.sh  — glibc 2.3.6 (etch), X-библиотеки 2002 (woody), заголовки — из archive.debian.org
#   2. shim/build.sh        — theoshim.so (если нет готового $SHIM)
#   3. tools/disc.py        — файлы диска, музыка (cdaudio.raw), таблица дорожек
#   4. данные игры: tools/unwise.py — из setup.EXE (Wise Installation System) либо tools/unpck.py — из tdat.pck на CD1
#   5. сборка папки: lib/, game/, cd/, bin/qemu-i386 (для aarch64), запуск ./theocracy
#
# Нужно: python3, curl|wget, sha256sum, dpkg-deb|ar; для шага 2 — gcc на x86-64 (или BUILD_HOST, или готовый SHIM).
set -eu
R=$(dirname "$(realpath "$0")")
IMG=$(realpath "${1:?образ .cue или .mds}")
DST=${2:?куда собирать}
[ -z "${CD1:-}" ] || CD1=$(realpath "$CD1")
ARCH=${3:-$(uname -m)}
CACHE=${CACHE:-$R/.cache}
export CACHE

"$R/tools/fetch-deps.sh"
SHIM=${SHIM:-$CACHE/theoshim.so}
[ -f "$SHIM" ] || "$R/shim/build.sh" "$SHIM"

W=$CACHE/disc; rm -rf "$W"
python3 -I "$R/tools/disc.py" "$IMG" "$W"
PORT=$W/files/linux
if [ -n "${CD1:-}" ]; then
  python3 -I "$R/tools/disc.py" "$CD1" "$W/cd1"
  python3 -I "$R/tools/unpck.py" "$W/cd1/files/tdat.pck" "$W/install"
  printf '[vmachine]\ndirectx=yes\n[game]\nlanguage=english\n' > "$W/install/mvos.cfg"
  PORT=$W/cd1/files/linux
elif [ -f "$W/files/setup.EXE" ] && [ -d "$PORT" ]; then
  python3 -I "$R/tools/unwise.py" "$W/files/setup.EXE" "$W/install"
else
  echo "На этом диске нет данных игры или Linux-порта. Укажите и первый диск: CD1=<THEOCRACY_DISC1.cue> $0 ..." >&2; exit 1
fi

mkdir -p "$DST/lib" "$DST/game/save" "$DST/game/movie" "$DST/cd"
E=$CACHE/etch/lib X=$CACHE/woody/usr/X11R6/lib L=$PORT
# glibc 2.3.6 (NPTL) — загрузчик, libc, pthread из /lib/tls; libm, libdl — как в проверенной сборке
cp -L "$E/tls/ld-linux.so.2" "$E/tls/libc.so.6" "$E/tls/libpthread.so.0" "$E/libm.so.6" "$E/libdl.so.2" "$DST/lib/"
for l in libX11.so.6 libXext.so.6 libXmu.so.6 libXt.so.6 libSM.so.6 libICE.so.6; do cp -L "$X/$l" "$DST/lib/"; done
for l in libmvos libmvos_vvc_x libmvos_keyboard_x libmvos_mouse_x libmvos_pointer_x; do
  cp "$L/$l.so.0.9" "$DST/lib/"; ln -sf "$l.so.0.9" "$DST/lib/$l.so"
done
cp "$L/libsmpeg.so.1.0" "$DST/lib/"; ln -sf libsmpeg.so.1.0 "$DST/lib/libsmpeg.so"
cp "$SHIM" "$DST/lib/theoshim.so"
cp "$L/theocracy.real" "$DST/game/"; chmod +x "$DST/game/theocracy.real" "$DST/lib/ld-linux.so.2"
cp "$W/install/mvos.cfg" "$DST/game/"
rm -rf "$DST/game/data"; cp -a "$W/install/data" "$DST/game/data"
cp "$W/files/cd.key" "$DST/cd/"
rm -rf "$DST/cd/movie.all"; cp -a "$W/files/movie" "$DST/cd/movie.all"; mkdir -p "$DST/cd/movie.none"
cp "$W/cdaudio.raw" "$W/cdtracks.txt" "$DST/"
if [ "$ARCH" = aarch64 ]; then
  # статический qemu-i386 из пакета qemu-user (Ubuntu/Debian), без установки в систему
  Q=${QEMU:-}
  if [ -z "$Q" ]; then
    t=$(mktemp -d); (cd "$t" && apt-get download qemu-user >/dev/null && dpkg-deb -x qemu-user_*.deb x) && Q=$t/x/usr/bin/qemu-i386
  fi
  mkdir -p "$DST/bin"; cp "$Q" "$DST/bin/qemu-i386"
fi
cp "$R/bundle/theocracy" "$DST/theocracy"; chmod +x "$DST/theocracy"
cp "$R/bundle/README.md" "$DST/README.md"
du -sh "$DST"
