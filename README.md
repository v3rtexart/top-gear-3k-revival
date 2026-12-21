# Top Gear 3K Revival

A native PC version of the 1995 Super Nintendo racer *Top Gear 3000*: the game's own logic
translated to readable C, running on an SNES hardware layer written from scratch. Bring your own ROM.

> **Early release (0.9): expect bugs.** It's playable, but it may have glitches or crashes, and not
> everything is tested — the championship ending isn't confirmed yet, and it has only run on one PC.
> Save often, and please report problems in Issues. Never attach a ROM or a save file.

## What is open here, and what is not

This repository is open source (GPL-3.0-or-later), **except the enhanced interface.**

- **Open (in this repo):** the recomputed game, the SNES hardware layer (CPU, PPU, sound, DSP-4),
  save states, the Windows front end, and the tools. Build it and you get the game with its
  **original Super Nintendo display** — the same menus and race screen as the cartridge.
- **Closed (not in this repo):** the modern interface — the shader menus, redrawn per-planet
  scenery, save/load screens, themes and HUD. It ships only inside the official release download,
  as a separate component that is **free to use with the game but not open source and not for
  redistribution.** See [`LICENSE-UI.txt`](https://github.com/v3rtexart/top-gear-3k-revival/releases)
  in the download.

If you build from source you get the original-look game. If you want the enhanced version, use the
release download.

## Bring your own ROM

No game graphics, sound or text are in this repository or its releases, and nothing runs without
your own copy:

| | |
|---|---|
| Version | Top Gear 3000 (USA) |
| Size | 1,048,576 bytes (a 512-byte copier header is fine) |
| SHA-1 | `058aadf1ee719cb9e0c7333e665797f990a6381d` |

A `.sfc`, `.smc`, or a `.zip` with the ROM inside all work.

## Play (release download)

Unzip a release, run `tg3k-revival.exe`, choose your ROM once. Controls and settings are in the
download's `README.txt`.

## Build (this repo, original-UI version)

1. Unzip [w64devkit](https://github.com/skeeto/w64devkit) into `tools\w64devkit` (or put GCC on `PATH`).
2. `build.bat` makes `build\tg3k-revival.exe`. `build.bat dist` makes a zip. No ROM is needed to build.

Keyboard: arrows = d-pad, Z = B, X = A, A = Y, S = X, Q = L, W = R, Enter = Start, Right Shift =
Select. Save your progress with the in-game PASSWORD (the enhanced build adds save states).

## Layout

| | |
|---|---|
| `port/src` | the game in readable C, made by `tools/decomp.py` and checked routine by routine against the original |
| `emu` | the SNES hardware layer: PPU, sound, DSP-4, save states, and a 65816 interpreter as a safety net |
| `frontend` | Windows front end (`game_ui_stub.c` is the original-UI stand-in; the enhanced UI is the closed component) |
| `tools` | disassembler, decompiler and test tools |

## Tests

`tg3k-revival.exe --playtest 90000 log.txt` lets an automatic player start a championship, buy parts
and race, headless, and writes a report. `python tools/check_no_rom.py ROM FILES...` proves no ROM
content is in a package.

## Licence and notice

The open parts are GPL-3.0-or-later; third-party parts are in [THIRD_PARTY.md](THIRD_PARTY.md). The
enhanced interface in the release download is a separate, closed component under its own terms
(`LICENSE-UI.txt`). An unofficial, free fan project, not made or endorsed by Kemco, Gremlin
Interactive, Nintendo or the BBC. All names belong to their owners. Do not ask for ROMs here.
