#!/bin/sh
# Собрать theoshim.so (i386) обычным gcc на x86-64 Linux: -m32, заголовки woody, компоновка с libc/libdl etch.
# Пакеты gcc-multilib и 32-битные библиотеки не нужны: -nostdlib -nostdinc, всё берётся из .cache (tools/fetch-deps.sh).
#   shim/build.sh [выходной файл]                    — на x86-64
#   BUILD_HOST=<ssh-хост x86-64> shim/build.sh [...]  — с другой архитектуры: сборка уедет туда во временную папку
set -eu
S=$(dirname "$(realpath "$0")")
R=$S/..
CACHE=${CACHE:-$R/.cache}
OUT=${1:-$CACHE/theoshim.so}
[ -d "$CACHE/woody/usr/include" ] && [ -f "$CACHE/etch/lib/tls/libc.so.6" ] || "$R/tools/fetch-deps.sh"

# sysroot для сборки: include (libc 2.2 + X11), gccinc (stddef.h и т. п. от gcc 2.95), lib (libc/libdl etch)
SR=$CACHE/sysroot
if [ ! -f "$SR/.ok" ]; then
  rm -rf "$SR"; mkdir -p "$SR/include" "$SR/gccinc" "$SR/lib"
  cp -a "$CACHE/woody/usr/include/." "$SR/include/"
  cp -a "$CACHE/woody/usr/X11R6/include/." "$SR/include/"
  cp -a "$CACHE/woody/usr/lib/gcc-lib/i386-linux/2.95.4/include/." "$SR/gccinc/"
  cp -L "$CACHE/etch/lib/tls/libc.so.6" "$CACHE/etch/lib/libdl.so.2" "$SR/lib/"
  touch "$SR/.ok"
fi

# __thread в заголовках glibc 2.2 — имя параметра, а в современном gcc это ключевое слово
CFLAGS="-m32 -O2 -fPIC -shared -std=gnu89 -w -nostdlib -nostdinc -fno-stack-protector -fcf-protection=none
  -D__NO_STRING_INLINES -D__NO_MATH_INLINES -D__thread=__thread_arg -isystem sysroot/gccinc -isystem sysroot/include"
# старый ld.so (glibc 2.3) не знает DT_GNU_HASH — только sysv
LDFLAGS="-Wl,--hash-style=sysv -Wl,-z,norelro -Wl,--no-as-needed sysroot/lib/libdl.so.2 sysroot/lib/libc.so.6"

if [ -n "${BUILD_HOST:-}" ]; then
  T=$(ssh "$BUILD_HOST" mktemp -d)
  tar -C "$CACHE" -cf - sysroot -C "$S" theoshim.c | ssh "$BUILD_HOST" "cd $T && tar -xf - && gcc $(echo $CFLAGS) -o theoshim.so theoshim.c $LDFLAGS"
  scp -q "$BUILD_HOST:$T/theoshim.so" "$OUT"
  ssh "$BUILD_HOST" rm -rf "$T"
else
  [ "$(uname -m)" = x86_64 ] || { echo "Нужна x86-64 машина (или BUILD_HOST=...)" >&2; exit 1; }
  T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
  ln -s "$SR" "$T/sysroot"; cp "$S/theoshim.c" "$T/"
  (cd "$T" && gcc $CFLAGS -o theoshim.so theoshim.c $LDFLAGS)
  cp "$T/theoshim.so" "$OUT"
fi
echo "собрано: $OUT"
