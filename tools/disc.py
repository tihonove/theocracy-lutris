#!/usr/bin/env python3
"""Разобрать сырой образ CD Theocracy: файлы с дорожки данных, музыку с аудиодорожек, таблицу дорожек.

    python3 disc.py <образ.cue | образ.mds> <выходная папка>

Понимает:
  * .cue + .bin  — как на archive.org (theocracy-disc-2: THEOCRACY_DISC2.zip → .bin/.cue);
  * .mds + .mdf  — Alcohol 120% (как в раздаче, с которой всё начиналось).
Сектора — сырые, 2352 байта. Дорожка данных — Mode 1: из каждого сектора берутся 2048 байт с 16-го.

Выход:
  files/          — содержимое дорожки данных (ISO 9660, имена Joliet — как при монтировании)
  cdaudio.raw     — все аудиодорожки подряд (CD-DA: 44100 Гц, стерео, s16le)
  cdtracks.txt    — «номер тип LBA смещение_в_cdaudio.raw секторов» — читает theoshim.so
Только стандартная библиотека Python 3.
"""
import os, re, struct, sys

SECTOR = 2352


# ------------------------------------------------------------------ разметка дорожек
class Track:
    def __init__(self, num, audio, lba, file_off, nsec):
        self.num, self.audio, self.lba, self.file_off, self.nsec = num, audio, lba, file_off, nsec


def parse_cue(path):
    """Однофайловый .cue: позиция INDEX 01 в .bin = LBA дорожки (файл начинается с LBA 0)."""
    text = open(path, encoding='latin-1').read()
    m = re.search(r'FILE\s+"([^"]+)"\s+BINARY', text, re.I)
    if not m:
        sys.exit(f'{path}: не нашёл FILE "...” BINARY')
    if len(re.findall(r'^\s*FILE\s', text, re.I | re.M)) != 1:
        sys.exit(f'{path}: поддерживается только один .bin на образ')
    binpath = os.path.join(os.path.dirname(path), m.group(1))
    raw, cur = [], None
    for line in text.splitlines():
        t = re.match(r'\s*TRACK\s+(\d+)\s+(\S+)', line, re.I)
        if t:
            cur = {'num': int(t.group(1)), 'mode': t.group(2).upper(), 'idx': {}}
            raw.append(cur)
            continue
        i = re.match(r'\s*INDEX\s+(\d+)\s+(\d+):(\d+):(\d+)', line, re.I)
        if i and cur is not None:
            mm, ss, ff = int(i.group(2)), int(i.group(3)), int(i.group(4))
            cur['idx'][int(i.group(1))] = (mm * 60 + ss) * 75 + ff
    total = os.path.getsize(binpath) // SECTOR
    tracks = []
    for n, t in enumerate(raw):
        start = t['idx'][1]
        nxt = raw[n + 1]['idx'] if n + 1 < len(raw) else None
        end = (nxt.get(0, nxt[1]) if nxt else total)
        if t['mode'] not in ('AUDIO', 'MODE1/2352'):
            sys.exit(f'{path}: дорожка {t["num"]} в режиме {t["mode"]} — не поддерживаю')
        tracks.append(Track(t['num'], t['mode'] == 'AUDIO', start, start * SECTOR, end - start))
    return binpath, tracks


def parse_mds(path):
    """Alcohol 120% .mds (одна сессия): блоки дорожек по 80 байт, смещения в .mdf — явные."""
    d = open(path, 'rb').read()
    if d[:16] != b'MEDIA DESCRIPTOR':
        sys.exit(f'{path}: не .mds')
    mdf = os.path.splitext(path)[0] + '.mdf'
    soff = struct.unpack_from('<I', d, 0x50)[0]
    nblk = d[soff + 10]
    toff = struct.unpack_from('<I', d, soff + 0x14)[0]
    raw = []
    for i in range(nblk):
        b = d[toff + 80 * i: toff + 80 * i + 80]
        if 1 <= b[4] <= 99:
            raw.append((b[4], b[0] == 0xa9, struct.unpack_from('<I', b, 0x24)[0], struct.unpack_from('<Q', b, 0x28)[0]))
    size = os.path.getsize(mdf)
    tracks = []
    for n, (num, audio, lba, off) in enumerate(raw):
        end = raw[n + 1][3] if n + 1 < len(raw) else size
        tracks.append(Track(num, audio, lba, off, (end - off) // SECTOR))
    return mdf, tracks


# ------------------------------------------------------------------ ISO 9660 / Joliet
class Iso:
    def __init__(self, f, base, nsec):
        self.f, self.base, self.nsec = f, base, nsec

    def block(self, lba, n=1):
        """n логических блоков по 2048 байт с дорожки данных (Mode 1 внутри сырых секторов)."""
        out = bytearray()
        for k in range(n):
            self.f.seek(self.base + (lba + k) * SECTOR)
            s = self.f.read(SECTOR)
            if len(s) < SECTOR or s[15] != 1:
                raise IOError(f'сектор {lba + k}: не Mode 1')
            out += s[16:16 + 2048]
        return bytes(out)

    def read_extent(self, lba, size):
        data = self.block(lba, (size + 2047) // 2048)
        return data[:size]

    def root(self):
        """Корень Joliet (дополнительный дескриптор с escape %/@ , %/C, %/E), иначе — основной."""
        pvd = None
        for n in range(16, 32):
            vd = self.block(n)
            t = vd[0]
            if t == 255:
                break
            if t == 1 and pvd is None:
                pvd = (vd[156:156 + 34], False)
            if t == 2 and vd[88:91] in (b'%/@', b'%/C', b'%/E'):
                return vd[156:156 + 34], True
        return pvd

    def walk(self, rec, joliet, path=''):
        lba, size = struct.unpack_from('<I', rec, 2)[0], struct.unpack_from('<I', rec, 10)[0]
        data = self.read_extent(lba, size)
        pos = 0
        while pos < len(data):
            ln = data[pos]
            if ln == 0:               # конец записей в этом блоке — к следующему
                pos = (pos // 2048 + 1) * 2048
                continue
            r = data[pos:pos + ln]
            pos += ln
            nlen = r[32]
            ident = r[33:33 + nlen]
            if ident in (b'\x00', b'\x01'):
                continue
            name = ident.decode('utf-16-be') if joliet else ident.decode('latin-1')
            name = name.split(';')[0]
            if not joliet and name.endswith('.'):
                name = name[:-1]
            full = f'{path}/{name}' if path else name
            if r[25] & 2:
                yield full, None, None          # папка (в том числе пустая)
                yield from self.walk(r, joliet, full)
            else:
                yield full, struct.unpack_from('<I', r, 2)[0], struct.unpack_from('<I', r, 10)[0]


def main():
    src, out = sys.argv[1], sys.argv[2]
    ext = os.path.splitext(src)[1].lower()
    img, tracks = parse_cue(src) if ext == '.cue' else parse_mds(src) if ext == '.mds' else sys.exit('нужен .cue или .mds')
    os.makedirs(out, exist_ok=True)
    data = [t for t in tracks if not t.audio]
    if not data:
        sys.exit('нет дорожки данных')
    with open(img, 'rb') as f:
        # файлы с дорожки данных
        iso = Iso(f, data[0].file_off, data[0].nsec)
        rec, joliet = iso.root()
        n = 0
        for rel, lba, size in iso.walk(rec, joliet):
            dst = os.path.join(out, 'files', rel)
            if lba is None:
                os.makedirs(dst, exist_ok=True)
                continue
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with open(dst, 'wb') as w:
                left, cur = size, lba
                while left > 0:
                    chunk = min(left, 2048 * 256)
                    w.write(iso.read_extent(cur, chunk))
                    cur += chunk // 2048
                    left -= chunk
            n += 1
        print(f'файлов на дорожке данных: {n} ({"Joliet" if joliet else "ISO 9660"})')
        # музыка: аудиодорожки подряд + таблица
        pos = 0
        with open(os.path.join(out, 'cdaudio.raw'), 'wb') as a, open(os.path.join(out, 'cdtracks.txt'), 'w') as tab:
            for t in tracks:
                if t.audio:
                    f.seek(t.file_off)
                    left = t.nsec * SECTOR
                    while left > 0:
                        b = f.read(min(left, SECTOR * 1024))
                        if not b:
                            break
                        a.write(b)
                        left -= len(b)
                    tab.write(f'{t.num} audio {t.lba} {pos} {t.nsec}\n')
                    pos += t.nsec * SECTOR
                else:
                    tab.write(f'{t.num} data {t.lba} 0 {t.nsec}\n')
        print(f'дорожек: {len(tracks)}, музыки: {pos // 176400} с')


if __name__ == '__main__':
    main()
