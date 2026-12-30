# Lunar: The Silver Star for New 3DS / New 2DS

<img src="docs/cover.png" width="260" align="right" alt="Cover of Lunar: The Silver Star">

The Sega CD game Lunar: The Silver Star as a program for the New Nintendo 3DS and New Nintendo 2DS XL.
It reads your own disc from the SD card. **No game data and no BIOS is in this repository or in the downloads**, and no BIOS is needed.

![Map with the red dot, a battle, items and the save page](docs/screens.png)

## What it does

- The whole game with its CD music, voices and films
- 1x, 2x and 4x speed
- Bottom screen: map with the party and their faces beside it, items, enemy names and health in battles
- **NEXT**: where the story goes on, from Burg to the ending. A small red dot on the map shows where to go
- START skips the dialogue on the screen. It stops at a question and never answers it
- Save and load at any moment in 3 slots; the game's own saves work too
- Screen size: Original, 4:3 or Full

## Install

1. **[Download LunarSilverStar-3DS-v1.0.zip](https://github.com/MercuryUwU/lunar-the-silver-star-3ds/releases/download/v1.0/LunarSilverStar-3DS-v1.0.zip)** and unzip it. Install `LunarSilverStar.cia` with FBI, or copy `LunarSilverStar.3dsx` to
   `/3ds/LunarSilverStar/` for the Homebrew Launcher.
2. Copy the `.cue` and all `.bin` files of your own disc (US version, unpacked, about 500 MB) to `/3ds/LunarSilverStar/`
   on the SD card.
3. For sound the console needs `/3ds/dspfirm.cdc` (Rosalina menu, "Miscellaneous options", "Dump DSP firmware").

A New 3DS, New 3DS XL or New 2DS XL is needed. The old models are too slow.

## Buttons

| Button | Does |
| --- | --- |
| A | talk, look, yes |
| B | back |
| X, Y | the game's menu |
| START | skips dialogue; otherwise the game's START |
| R, ZR | hold for 4x speed |

On the map page, touch the map for a wider or closer view, and touch a person for gear and spells.

## Known limits

- Tested in an emulator and by a script that follows the guide. The story has not been played from start to end yet.
- After a fresh start, a slot that was saved in a battle shows no faces, items or map until that battle ends.

## Report a bug

Open a [bug report](../../issues/new?template=bug_report.yml) with your 3DS model, the app version, `/3ds/LunarSilverStar/log.txt` and a photo of the screen.

## Build

You need devkitARM with libctru, citro2d and citro3d, and `bannertool` and `makerom` in the PATH.

    platform/build_3ds.sh lunar out       # out/LunarSilverStar.3dsx and .cia

A test build for a Linux PC, with gcc and g++:

    GAME=lunar tools/build_host.sh ./host
    ./host "Lunar - The Silver Star (US).cue" 600 -shot 100 shots

How it works: both 68000 processors run in an interpreter, and loops in which the game only waits are recognised and skipped.
`runtime/bios.c` does the work of the BIOS. `runtime/rpg.c` draws the bottom screen, `runtime/guide.c` finds the way.
The story steps are in `games/lunar/guide/goals.txt`; `gen_guide.py` turns them and a list of the maps' exits into `guide_data.h`.

## Credits and licences

This project is MIT (see LICENSE); the parts below keep their own licences (texts in [licenses](licenses)), and the game's art belongs to its owners.

- 3DS port and testing: [MercuryUwU](https://github.com/MercuryUwU)
- [Musashi](https://github.com/kstenerud/Musashi) by Karl Stenerud (68000), `musashi/`
- [ymfm](https://github.com/aaronsgiles/ymfm) by Aaron Giles (FM and PSG sound), BSD 3-Clause, `ext/ymfm/`
- z80, MIT, `ext/z80/`
- OpenDSP by Cellenseres, BSD 2-Clause, `ext/opendsp/`
- DejaVu Sans font, Bitstream Vera licence
- Cover scan from the libretro thumbnails

Lunar: The Silver Star is by Game Arts and Studio Alex, published in English by Working Designs. This is a fan project and
not connected to them.
