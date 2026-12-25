# Top Gear 3K Revival

https://github.com/user-attachments/assets/d3eaf53d-4374-4bfc-89b6-5a34f7b2ac25

A native PC version of the 1995 Super Nintendo racer *Top Gear 3000*: the game's own logic
translated to readable C, running on an SNES hardware layer written from scratch. Bring your own ROM.

> **Early release (0.11): expect bugs.** It's playable, but it may have glitches or crashes, and not
> everything is tested: two players and VS haven't been tried with real gamepads yet.
> Save often, and please report problems in Issues. Never attach a ROM or a save file.

![The start window: Enhanced or Original](docs/images/start-window.png)

**[Download the latest release](https://github.com/v3rtexart/top-gear-3k-revival/releases/latest)** (Windows 10 or later, 64-bit), or install it with [RecompLauncher](https://recomplauncher.com)

## Original and Enhanced, side by side

The same frame of the same race, in both looks. You can switch at any time.

### Cars

Nine cars of your choice in the enhanced look, each with its own stats. Race, level up and build your car. Rivals drive them and level up too.

![The nine cars of the enhanced look](docs/images/cars-0.10.jpg)
![Racing with the new cars](docs/images/race-0.10.jpg)
![The car selection with stats](docs/images/stats-0.11.jpg)
![Experience and points after a race](docs/images/levels-0.11.jpg)

### Stages

![MISK in both looks](docs/images/stage-misk.jpg)
![KHINSM in both looks](docs/images/stage-khinsm.jpg)
![ELARA in both looks](docs/images/stage-elara.jpg)
![RHEA in both looks](docs/images/stage-rhea.jpg)

<details>
<summary>More stages</summary>

![GREDHI in both looks](docs/images/stage-gredhi.jpg)
![BRITES in both looks](docs/images/stage-brites.jpg)

</details>

### Menus

![Title screen in both looks](docs/images/menu-title.jpg)
![Track briefing in both looks](docs/images/menu-briefing.jpg)
![Workshop in both looks](docs/images/menu-workshop.jpg)

### Two players and VS

Split-screen championship for two, and VS on its own tracks for up to four. Every view is wide, with its own map and speedometer.

![Two players in split screen](docs/images/split-screen.jpg)
![VS with four views](docs/images/vs.jpg)

## Features

**In both looks**

- Widescreen and ultrawide (21:9): the race view gets wider, nothing is stretched, in split screen and VS too
- Split screen for two, VS for up to four (the computer fills empty seats in VS)
- 14 achievements and a count of the 47 planets you have won on, also sent to RecompLauncher (Recomp Achievements)
- Save states: 9 slots, quick save and quick load
- Auto-save at the workshop before every race of a one-player championship
- Full screen, and window sizes from small to large
- Keyboard and Xbox-style gamepads, with every button remappable
- Rival speed: relaxed, normal, fast or ruthless
- Prize money: 50 % to 200 %
- Cheats: no damage, unlimited energy and nitro, and rewind for one player. A championship with cheats earns no achievements
- Fast forward, mute and volume
- Zipped ROMs work as they are

**Enhanced look (release download)**

- Redrawn title, driver setup, track briefing, workshop and results, for one or two players
- Nine new cars with a selection screen, for you and your rivals: turning wheels, exhaust smoke, a nitro fire in each car's own color, and every paint shop color (one-player races; split screen and VS still show the original cars)
- Car stats and levels in the one-player championship: eight stats per car, experience after every race, points to spend on your car, and rivals that level up too
- Menu sounds
- Redrawn roads, ground and skies, matched to each planet's weather: lava, ice, neon nights, acid rain and more
- A new race display with a speedometer, position, damage, energy and a clean track map, in every player's view
- HUD layout: drag, resize or hide every part of the race display, with a separate layout for one player, split screen and VS
- Drawn at your screen's own resolution, up to 4K
- Three styles for the menus and the race display
- Mix and match: menus, scenery and race display can each be enhanced or original

![The three styles](docs/images/themes.jpg)

![Moving the speedometer in the HUD layout screen](docs/images/hud-layout.jpg)

**Extras in the release download (any look)**

- A start window to choose the look and every setting before you play
- Pause menu with a save screen that shows a picture of each slot
- Cheats page: also adds credits and fits any part at any tier
- Music player for the game's own soundtrack
- Screen filters: CRT, bloom, chroma
- Desktop icon

![The save screen](docs/images/save-states.jpg)

![The cheats page](docs/images/cheats.jpg)

**Known limits:** the VS menus and results, and the two-player name and controls screens, still have the original look.

## What is open here, and what is not

This repository is open source (GPL-3.0-or-later), **except the enhanced interface.**

- **Open (in this repo):** the recomputed game, the SNES hardware layer (CPU, PPU, sound, DSP-4),
  the Windows front end, and the tools. Build it and you get the game with its **original Super
  Nintendo display** — the same menus and race screen as the cartridge — plus widescreen, save
  states, auto-save, full screen, remappable controls and two game tweaks (see below).
- **Closed (not in this repo):** the modern interface — the start window, shader menus, redrawn per-planet
  scenery, save/load and settings screens, themes and HUD. It ships only inside the official release download,
  as a separate component that is **free to use with the game but not open source and not for
  redistribution.** See [`LICENSE-UI.txt`](https://github.com/v3rtexart/top-gear-3k-revival/releases)
  in the download.

If you build from source you get the original-look game. If you want the enhanced version, use the
release download.

## Bring your own ROM

Apart from the screenshots on this page, no game graphics, sound or text are in this repository or
its releases, and nothing runs without your own copy:

| | |
|---|---|
| Version | Top Gear 3000 (USA) |
| Size | 1,048,576 bytes (a 512-byte copier header is fine) |
| SHA-1 | `058aadf1ee719cb9e0c7333e665797f990a6381d` |

A `.sfc`, `.smc`, or a `.zip` with the ROM inside all work.

## Play (release download)

Unzip a release and run `tg3k-revival.exe`. The start window opens: pick **Enhanced** (redrawn
graphics and menus) or **Original** (the Super Nintendo ones), press Play and choose your ROM once.
Widescreen, save states, auto-save, controls and the game options work in both looks, and you can
switch any time. More in the download's `README.txt`.

The download also carries a `recomplauncher.json`, so [RecompLauncher](https://recomplauncher.com)
can ask for the ROM and start the game for you.

## Build (this repo, original-UI version)

1. Unzip [w64devkit](https://github.com/skeeto/w64devkit) into `tools\w64devkit` (or put GCC on `PATH`).
2. `build.bat` makes `build\tg3k-revival.exe`. `build.bat dist` makes a zip. No ROM is needed to build.

## Controls and features of the open build

| Key | |
|---|---|
| Arrows | d-pad |
| Z, X, A, S | B, A, Y, X (in a race X accelerates and A fires a nitro) |
| Q, W | L, R |
| Enter, Right Shift | Start, Select |
| 1-9 | choose a save slot |
| F5 / F9 | save / load that slot |
| F8 | load the auto-save (made each time you reach the workshop in a one-player championship) |
| F7 | widescreen on / off; the view follows the window's shape |
| F11 or Alt+Enter | full screen |
| F1-F4 | window size |
| - / + | volume |
| Tab, P, M, Esc | fast forward (hold), pause, mute, quit |

Xbox-style gamepads work. Messages such as "Saved in slot 1" appear in the window title.

Everything is remembered in `tg3000.ini`, made next to the exe on the first run. Edit it while the
game is closed for the rest:

| Setting | |
|---|---|
| `autosave` | 1 on, 0 off |
| `rivals` | rival speed: 0 relaxed, 1 normal, 2 fast, 3 ruthless |
| `prize` | prize money: 0 = 50 %, 1 = 100 %, 2 = 150 %, 3 = 200 % |
| `cheat_damage`, `cheat_energy`, `cheat_nitro` | 1 = no damage, unlimited energy, unlimited nitro |
| `cheat_keys` | 1 = in a race: hold R to rewind (one player), N one nitro more, E full energy; on a gamepad the right stick left, up, down |
| `keys`, `pad`, `pad2` | 12 numbers for B, Y, Select, Start, Up, Down, Left, Right, A, X, L, R: Windows virtual-key codes, or XInput button numbers (16 = LT, 17 = RT, -1 = none) |

Saves and settings use the same files as the release download, so you can move them between the two.

## Layout

| | |
|---|---|
| `port/src` | the game in readable C, made by `tools/decomp.py` and checked routine by routine against the original |
| `emu` | the SNES hardware layer: PPU, sound, DSP-4, save states, and a 65816 interpreter as a safety net |
| `frontend` | Windows front end (`features.c`: save states, settings, remapping, tweaks; `achieve.c`: achievements, listed in `achievements.json`; `cheats.c`: cheats and rewind; `cartune.c`, `progress.c`: car stats and levels, used by the enhanced look; `uisfx.c`: menu sounds; `shortcut.c`: the desktop icon; `game_ui_stub.c`: stand-in for the closed interface) |
| `tools` | disassembler, decompiler and test tools |

## Tests

`tg3k-revival.exe --playtest 90000 log.txt` lets an automatic player start a championship, buy parts
and race, headless, and writes a report. `python tools/check_no_rom.py ROM FILES...` proves no ROM
content is in a package.

## Licence and notice

The open parts are GPL-3.0-or-later (the screenshots in `docs/images` are not covered by it); third-party parts are in [THIRD_PARTY.md](THIRD_PARTY.md). The
enhanced interface in the release download is a separate, closed component under its own terms
(`LICENSE-UI.txt`). An unofficial, free fan project, not made or endorsed by Kemco, Gremlin
Interactive, Nintendo or the BBC. All names belong to their owners. Do not ask for ROMs here.
