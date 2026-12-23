# Rance X in 4K (RanceX4K)

A drop-in mod: one file, `d3d11.dll`, next to `Rance10.exe`. No game file is changed.

> **Languages:** ✅ English, tested with version 1.04 and this [English patch](https://github.com/narwalstonesun/rance10-english).
> ❔ Japanese should work too, because the code the mod needs is the same in the original exe, but it is not tested.
>
> The game is for adults (18+). This page shows harmless pictures only.

| | Original | With the mod |
|---|---|---|
| Picture | drawn at 1920x1080, then enlarged | drawn at your screen's size (3840x2160) |
| Text | enlarged, soft | drawn by the game's own font at 4K |
| Art | enlarged with bicubic | FSR 1.0 upscaling plus light sharpening |
| Window | remembers window or full screen | starts borderless full screen |

![First adventure, two spots enlarged: original and with the mod](pictures/adventure.jpg)

![First story scene, text enlarged: original and with the mod](pictures/story.jpg)

![Squad cards, one card enlarged: original and with the mod](pictures/cards.jpg)

![Title screen, original and mod](pictures/title.png)

![Skill cards, original and mod](pictures/skills.png)

## Install

1. Close the game.
2. Copy `d3d11.dll` from the download next to `Rance10.exe`. If a `d3d11.dll` is already there, it belongs to another
   mod: keep a copy of it first.
3. Start the game. It opens in borderless full screen.

## Keys

| Key | What it does |
|---|---|
| Home / Shift+Home | next / previous art upscaler |
| End / Shift+End | sharpening up / down by 10% |
| Insert | compare with roughly the original look |
| Pause | sharp text on / off |
| Delete | on-screen messages on / off |
| Alt+Enter | window / full screen (the game's own key) |

F11 stays the game's own key.
Choices are saved in `RanceX4K.ini`, where the keys can also be changed.

## Settings (`RanceX4K.ini`, made at the first start)

| Setting | Default | Meaning |
|---|---|---|
| Borderless | 1 | start in borderless full screen |
| RenderScale | 1 | draw at screen size instead of 1920x1080 |
| ArtFilter | 6 | 0 game default, 1 nearest, 2 bilinear, 3 bicubic, 4 Lanczos-2, 5 Lanczos-3, 6 FSR 1.0 |
| Sharpen | 25 | sharpening of art, 0-100 |
| NativeText | 1 | sharp text |
| DpiAware | 1 | use real screen pixels when Windows scaling is on |
| OSD | 1 | on-screen messages |
| Hotkeys | 1 | the keys above |
| Verbose | 0 | 1 = detailed log for finding problems |

## Best upscaler settings

Tested on still scenes: FSR 1.0 is the crispest filter (about 30% crisper edges than the game's default). Sharpening
50% adds a little more without visible side effects; from about 70% bright outlines and rough edges appear. The
default is 25%.

## Tip

The game has no frame limit by default. In the opening video that meant about 330 frames a second and
240 W on the graphics card. Turn on **Config > Window > Use V-sync to avoid tearing**; it works with the
mod and holds the game to the monitor's rate.

## Uninstall

Delete these files next to `Rance10.exe`; the game is then back to normal:

- `d3d11.dll`
- `RanceX4K.ini`
- `RanceX4K.log`
- `RanceX4K_shaders.cache`

## Limits

- Words painted into pictures ("LOAD", "Shortcut", place names on maps) and words in videos can only be
  upscaled. They get cleaner, not truly sharp.
- Made with the Japanese version 1.04 and this [English patch](https://github.com/narwalstonesun/rance10-english). The patch is a
  separate project and is not included here.
- The exe used for testing has a few small changes of its own. The code that the sharp text uses is identical in the original
  exe, so it should work the same there, but that has not been tried. With a version that does not match, sharp text turns
  itself off and text is upscaled.
- "Compare" (Insert) is close to the original look but not exact.
- Needs Windows 10 (1809) or newer.

## Tested

One PC only: Windows 11, 3840x2160 screen, RTX 3080. Title, menus, settings, story text, names, backlog, saving and
loading with thumbnails, dungeon map, a full battle with effects, results and treasure, both openings, Alt+Enter during a
battle, start from window mode, V-sync, squad screens with all card views. A full playthrough is still going on. Not tested:
the ending video, other screen sizes, other graphics cards, the original exe without changes.

**Version 1.1** has a small rounding fix for the same kind of bug that broke a portrait in Hentai Prison. It was never seen in this
game. With the new build, only the start up to the title screen was checked.

## If your antivirus complains

Windows or your antivirus may warn about a small unknown DLL that a game loads. Compare the SHA-256 of your download with
[`CHECKSUMS.txt`](../../CHECKSUMS.txt), or build the DLL yourself from the source here.

## How it works

- Source in `src`: `mod.cpp` (main), `text.h` (sharp text), `shaders.hlsl`. `probe.cpp` is a logging-only version.
- The game composes the picture in 2048x2048 surfaces; the mod makes them 4096x4096, so the stage is 3840x2160.
- The game's last step is its own bicubic scaler (marked `ClampMaxSrcPos`). The mod replaces it with an exact copy.
- Some shaders cut by pixel position (`ClipAreaRect`). The mod enlarges that area for those draws.
- Solid pictures often carry alpha 0 and are drawn anyway (the cards' skill view): never weight their colours with
  alpha. The game dims pictures with a pattern of alternating pixels; `RemoveDither` in `text.h` evens it out.
- Sharp text: each character is also rendered at 2x by the engine, and every copy between images is repeated on
  the 2x version. A self-check falls back to upscaling if the result does not match.

## Building

Needs [llvm-mingw](https://github.com/mstorsjo/llvm-mingw), Python 3 and a POSIX shell such as Git Bash.
`TC=/path/to/llvm-mingw/bin sh build.sh` makes `build/d3d11.dll`.
