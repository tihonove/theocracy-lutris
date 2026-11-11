# theocracy-lutris

Оригинальная **Linux-версия Theocracy** (Philos Laboratories / UBI Soft, 2000) на современном Linux —
самодостаточной папкой, без контейнеров и без 32-битных пакетов в системе. Цель — установщик для **Lutris**,
который сам берёт образ диска с archive.org.

**В репозитории нет файлов игры** — ни образов, ни бинарников, ни данных. Только наша работа: скрипты разбора
диска, подменная библиотека `theoshim`, сборка папки, скрипт запуска.

## Быстрый старт

```sh
# образ CD2 (на нём и данные игры, и Linux-порт): archive.org/details/theocracy-disc-2
curl -LO https://archive.org/download/theocracy-disc-2/THEOCRACY_DISC2.zip
unzip THEOCRACY_DISC2.zip                       # THEOCRACY_DISC2.bin + .cue
./build.sh THEOCRACY_DISC2.cue ~/games/theocracy  # x86-64; для ARM третьим аргументом aarch64
~/games/theocracy/theocracy                       # WINDOW=1 — в окне; см. bundle/theocracy
```
Сборке нужны: `python3`, `curl`/`wget`, `sha256sum`, `dpkg-deb` (или `ar`+`tar`), `gcc` на x86-64
(для `theoshim.so`; без multilib — всё берётся из `.cache`). Готовая папка в системе требует только
X-сервер (Xwayland/X.org) и `pacat` или `pw-cat` для звука.

## Что где

| Путь | Что |
|---|---|
| `build.sh` | образ → папка с игрой (шаги — в шапке файла) |
| `deps.lock`, `tools/fetch-deps.sh` | 5 пакетов из archive.debian.org с sha256: glibc 2.3.6 (etch, NPTL) — рантайм; X-библиотеки 2002 (woody) — рантайм; заголовки woody и gcc 2.95 — только для сборки shim |
| `tools/disc.py` | сырой образ (`.cue`+`.bin` или `.mds`+`.mdf`) → файлы дорожки данных (свой разбор ISO 9660/Joliet), `cdaudio.raw` (CD-дорожки 2–8) и `cdtracks.txt`. Только стандартная библиотека |
| `tools/unwise.py` | данные игры из `setup.EXE` (Wise Installation System): 7204 файла, CRC32 у всех сходятся |
| `shim/theoshim.c`, `shim/build.sh` | `LD_PRELOAD`-библиотека (ниже); сборка обычным `gcc -m32 -nostdlib`, с не-x86 — `BUILD_HOST=<ssh-хост>` |
| `bundle/theocracy` | скрипт запуска в папке игры (Xwayland, звук, журнал, одно ядро) |
| `test/headless.sh` | проверка без экрана: Xvfb 24 бит → игра → `shot.png` через 50 с |

## Как это работает

Игра — i386 ELF 2000 года (egcs 1.1.1), движок MVOS в `libmvos.so`, видео/ввод — подключаемые драйверы X11.
- **glibc 2.3.6 (NPTL)**, а не родная 2.2: под qemu-user `clone()` из LinuxThreads не работает, и не создаются потоки
  (в том числе звуковой). Запуск — загрузчиком из папки: `lib/ld-linux.so.2 --library-path lib game/theocracy.real`.
- **theoshim.so** (`LD_PRELOAD`):
  - **экран:** драйвер умеет только 16 бит (RGB565). Игре подсовывается «16-битный» Display, её кадры переводятся
    в формат настоящего X-сервера и масштабируются с полями по бокам. MIT-SHM, а если не дают — XPutImage;
  - **мышь:** координаты пересчитываются обратно. На весь экран указатель запирается в области картинки
    (`XGrabPointer` с `confine_to` + перестановка — Xwayland включает относительный режим);
  - **звук:** OSS `/dev/dsp` → FIFO → `pacat`/`pw-cat`. Ioctl звуковой карты отвечают «да», буфер 8 КБ (~90 мс);
  - **музыка:** игра играет CD-audio через ioctl `/dev/cdrom` (READTOCHDR, PLAYTRKIND, SUBCHNL, STOP…) — это
    эмулируется. Звук пишет процесс-проигрыватель, запущенный при загрузке библиотеки, до появления потоков игры:
    `fork()` из многопоточной игры мог вешать её на старте;
  - **пути:** `/mnt/cdrom` → `cd/` (там `cd.key` и ролики), `/dev/cdrom` → `/dev/null`, `/dev/dsp` → FIFO;
  - **скорость:** `THEO_SPEED=k` делит игровой такт (`ITIMER_REAL`, 33 мс). По умолчанию 0.4 — на глаз как Windows-версия.
- **Одно ядро** (`taskset`): игра не готова к по-настоящему параллельным потокам — на многоядерном ARM под qemu
  падала с `Fatal:cMemBlock_::GetAddress(): object is not locked`.
- **ARM (aarch64):** в папку кладётся статический `qemu-i386` из пакета `qemu-user` (без установки в систему).

## Образы

| Источник | Файлы | Размер | md5 |
|---|---|---|---|
| archive.org `theocracy-disc-2` | `THEOCRACY_DISC2.zip` → `.bin`/`.cue` | 646748603 (zip), 720243552 (bin) | zip: `b247d7cb6e4d04b7fc2748f7f5bc6a09` |
| archive.org `theocracy-disc-2` | `THEOCRACY_DISC1.zip` → `.bin`/`.cue` | 162818240 (zip), 178154592 (bin) | zip: `744ce799c3059442570c519385fec0c5` |
| раздача, с которой всё начиналось (7Wolf) | `THEOCRACY_DISC2.mdf` / `.mds` | 765053856 / 1116 | mdf: `223efdf241ad717736cc1bb09bc0193d` |

Проверено пока только на `.mdf`/`.mds`: файлы диска, музыка и таблица дорожек совпадают с ручной сборкой,
путь `.cue` проверен на том же образе. Дамп с archive.org — **другой**: на 19052 сектора короче
(вероятно, без пауз между дорожками или не все дорожки) — проверить.

## Состояние

Работает на X13s (aarch64, sway, только `xwayland` в системе): меню, кампания и провинции, сохранения, звук,
CD-музыка, мышь в широкоформатном режиме. Без экрана проверено на Xvfb 24 бит.

## План (на x86-64 машине)
1. Скачать оба zip с archive.org, сверить md5 (выше), распаковать.
2. `./build.sh THEOCRACY_DISC2.cue …` — сборка с нуля; сравнить с нашим дампом: дорожка данных
   (`disc.py` → `files/`), число и длины аудиодорожек.
3. Нативный запуск на x86-64 (ещё не делался — весь опыт под qemu на ARM): `test/headless.sh`, затем вживую.
   Проверить, нужны ли там `taskset` и `SPEED=0.4`, идут ли ролики (`MOVIES=1` — на x86 по умолчанию).
4. CD1 с archive.org: что на нём (у нас его не было) и нужен ли он.
5. Разобрать дамп ядра мгновенного падения на старте (`game/qemu_ld-linux.so.2_*.core`, лежит на ноутбуке —
   случился, когда рядом шла вторая копия игры).
6. Lutris: архив инструментов в GitHub Releases (скрипты + готовый `theoshim.so`; пакеты Debian — по `deps.lock`
   при установке), установщик `lutris/theocracy.yaml` (черновик), прогон через `lutris -i`.
7. Открытые вопросы игры: почему верная скорость — при такте ~12 Гц, клавиша консоли разработчика
   (`ExtiKey set as (14:0x02)`), русская локализация (нет на CD2).
