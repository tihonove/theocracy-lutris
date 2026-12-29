#!/usr/bin/env python3
"""Распаковать данные игры с CD1 (tdat.pck): то же, что делает родной linux/inst.linux.

    python3 unpck.py <tdat.pck> <выходная папка>

Формат: gzip; внутри «PHLS», u32 — длина каталога в байтах, каталог из записей по 64 байта
(имя[60], u32 размер), затем содержимое файлов подряд в порядке каталога. Старший бит размера —
вход в папку; запись «..» с тем же битом — выход из неё.
Только стандартная библиотека Python 3.
"""
import gzip, os, struct, sys

DIR = 0x80000000


def main(src, out):
    with gzip.open(src, 'rb') as f:
        magic, size = struct.unpack('<4sI', f.read(8))
        if magic != b'PHLS' or size % 64:
            sys.exit(f'{src}: не похоже на архив Theocracy')
        table, path, count = f.read(size), [], 0
        for off in range(0, size, 64):
            name, n = struct.unpack('<60sI', table[off:off + 64])
            name = name.split(b'\0')[0].decode('latin-1')
            if n & DIR and name == '..':
                if not path:
                    sys.exit(f'{src}: лишний выход из папки')
                path.pop()
                continue
            if name in ('', '.', '..') or '/' in name:
                sys.exit(f'{src}: недопустимое имя {name!r}')
            if n & DIR:
                path.append(name)
                os.makedirs(os.path.join(out, *path), exist_ok=True)
                continue
            data = f.read(n)
            if len(data) != n:
                sys.exit(f'{src}: архив обрывается на {name}')
            os.makedirs(os.path.join(out, *path), exist_ok=True)
            with open(os.path.join(out, *path, name), 'wb') as g:
                g.write(data)
            count += 1
        if f.read(1):
            sys.exit(f'{src}: лишние данные в конце')
    print(f'файлов игры: {count}')


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(*sys.argv[1:])
