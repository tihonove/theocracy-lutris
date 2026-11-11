#!/bin/sh
# Скачать пакеты из deps.lock (с проверкой sha256) и распаковать: $CACHE/woody, $CACHE/etch.
# Нужны только curl (или wget), sha256sum и dpkg-deb (или ar + tar).
set -eu
R=$(dirname "$(realpath "$0")")/..
CACHE=${CACHE:-$R/.cache}
mkdir -p "$CACHE/debs" "$CACHE/woody" "$CACHE/etch"

extract() {  # extract <deb> <куда>
  if command -v dpkg-deb >/dev/null; then dpkg-deb -x "$1" "$2"; return; fi
  t=$(mktemp -d); (cd "$t" && ar x "$1" && tar -xf data.tar.* -C "$2"); rm -rf "$t"
}

grep -vE '^\s*(#|$)' "$R/deps.lock" | while read -r sum url; do
  f=$CACHE/debs/$(basename "$url")
  if [ ! -f "$f" ] || ! echo "$sum  $f" | sha256sum -c --status; then
    echo "скачиваю $(basename "$url")"
    if command -v curl >/dev/null; then curl -sfL -o "$f" "$url"; else wget -qO "$f" "$url"; fi
    echo "$sum  $f" | sha256sum -c --status || { echo "sha256 не совпал: $f" >&2; exit 1; }
  fi
  case $url in *etch*) extract "$f" "$CACHE/etch" ;; *) extract "$f" "$CACHE/woody" ;; esac
done
echo "зависимости: $CACHE/woody, $CACHE/etch"
