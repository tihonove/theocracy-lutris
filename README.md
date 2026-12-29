# Theocracy (2000) on modern Linux

Play the original **native Linux version** of Theocracy (Philos Laboratories / Ubi Soft) on a modern 64-bit
distro. No Wine, no containers, no 32-bit system packages: everything lives in one folder.

**Want to play in the browser instead?** Try the web version: **[theocracy.tihonove.dev](https://theocracy.tihonove.dev/)**
([source](https://github.com/tihonove/theocracy)). This Linux build was made to help reverse-engineer the game for it.

## Install

```sh
git clone https://github.com/tihonove/theocracy-lutris.git
cd theocracy-lutris
./install.sh                # or ./install.sh /some/other/folder
~/games/theocracy/theocracy
```

The script downloads both CD images from [archive.org](https://archive.org/details/theocracy-disc-2) (772 MB)
and builds the game in `~/games/theocracy`. Allow about 4 GB of free disk space while it runs. The finished
game takes 830 MB, and you can delete the cloned folder afterwards.

You need an x86-64 PC, `python3`, `curl`, `gcc` and `binutils`, plus X11 or XWayland.
Sound uses `pacat` or `pw-cat`; most desktops already have one.

## Options

```sh
WINDOW=1 ./theocracy    # windowed instead of fullscreen
SPEED=0.6 ./theocracy   # game speed, default 0.4 (1 = original timer, far too fast)
MOVIES=0 ./theocracy    # skip the videos
NOSOUND=1 MOVIES=0 ./theocracy   # no sound (videos hang without it)
```

Saves are in `game/save/`. If something breaks, open an issue and attach `game/theocracy.log`.

## Good to know

- This repository contains **no game files**, only the tools that make the original run.
- How it works (display, sound, CD music, ARM): [docs/INTERNALS.md](docs/INTERNALS.md), in Russian.
