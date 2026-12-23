# HenpriUpscale: native 4K for Hentai Prison

A drop-in `d3d11.dll` for **Hentai Prison (HENPRI.exe, Artemis engine, 64-bit)**. The game draws its
1600x900 composition at your monitor's resolution. All text is re-rasterized from the game's own
font at that resolution, and painted 2D art is upscaled with FSR 1.0 or Lanczos. It runs as a
borderless window. No game files are changed.

> **Languages:** ✅ English. ❔ Chinese is in the same game and should work, but is not tested. The tested version has no Japanese.
>
> The game is for adults (18+). This page shows harmless pictures only.

![The game with the mod, and one line enlarged: original and with the mod](pictures/compare.jpg)

*From the first minutes of a new game. The background moves in this scene, so it is not the same in both.*

| Feature | What you get |
|---|---|
| Native resolution | Every render target is created at screen size (2.4x on a 4K monitor), so the composition, fades and effects are rendered at 4K rather than stretched. |
| Native text | Dialogue, names, backlog, menus and save/load text are rendered by the game's font at 4K, with the same outline and colours, placed on the same baseline. |
| Art upscaling | 1600x900-sized backgrounds, sprites and UI art get FSR 1.0 (default), Lanczos-2/3, bicubic, bilinear or nearest, with optional RCAS sharpening. CGs that already ship at 2880x1620 are used as they are. |
| Borderless window | Covers the chosen monitor. It is DPI aware, and mouse input is mapped to the game. The game's own Window/Fullscreen setting keeps working. |
| Intro skip | The startup logos are fast-forwarded to the title menu in about one second. Hold **Shift** while the game starts to watch them. |
| On-screen messages | A small message confirms every setting change (F6 turns them off). |
| No speed cost | Upscaled art is cached, shaders compile in the background and are cached on disk, and text advance and skip stay instant. |

## Install
1. Copy `d3d11.dll` from the download into the game folder, next to `HENPRI.exe`.
2. Start the game. `HenpriUpscale.ini` is created with default settings on first run.

Keep the game in **windowed** mode in its own Config screen (the mod makes the window borderless
and full-screen). If you use the game's Fullscreen option, it also works.

## Hotkeys
| Key | Action |
|---|---|
| F9 / Shift+F9 | Next / previous art upscaler |
| F10 / Shift+F10 | More / less sharpening (steps of 10, wraps 100 -> off) |
| F8 | Compare: toggle the unmodded look (original text and art) on/off |
| F6 | On-screen messages on/off |
| F7 | (Verbose=1 only) log one frame's draw calls |

Filter, sharpening and OSD changes are saved to the ini.

## Settings (`HenpriUpscale.ini`, section `[Henpri]`)
| Key | Default | Meaning |
|---|---|---|
| Borderless | 1 | Borderless window covering the monitor |
| Monitor | 0 | 0 = primary monitor, 1/2/3... = that monitor |
| RenderScale | 1 | Render at screen resolution (0 = 1600x900, stretched) |
| NativeText | 1 | Re-rasterize text at screen resolution |
| ArtFilter | 6 | 0 game default, 1 nearest, 2 bilinear, 3 bicubic, 4 Lanczos-2, 5 Lanczos-3, 6 FSR 1.0 |
| Sharpen | 25 | RCAS sharpening on upscaled art, 0-100 |
| BlockExclusiveFullscreen | 1 | Stay borderless if exclusive fullscreen is requested |
| SkipIntro | 1 | Fast-forward the startup logos (hold Shift at launch to watch them) |
| OSD | 1 | On-screen messages |
| Hotkeys | 1 | Enable F6-F10 |
| Verbose | 0 | Detailed `HenpriUpscale.log` |

New settings from later versions are added to an existing ini without touching your values.

## Tested

One PC only: Windows 11, 3840x2160 screen, RTX 3080. Title, story text, backlog, menus, loading, movies and skipping
were checked with one version of `HENPRI.exe`. Other versions are not tested.

The newest build also contains a fix for solid pictures that could turn black. The fix itself was checked with a test
program. The build was then tried in the game for a few minutes: loading a save, story text, backlog, settings, the
filter and the compare key. No black pictures or other problems showed up, but none of the pictures seen is known to
be one the old build got wrong.

**Fixed in version 1.1:** the portrait of the main character had no eyes and a hole around the mouth on a 4K screen. The same
scene was checked again with the new build.

## If your antivirus complains

Windows or your antivirus may warn about a small unknown DLL that a game loads. Compare the SHA-256 of your download with
[`CHECKSUMS.txt`](../../CHECKSUMS.txt), or build the DLL yourself from the source here.

## Limitations
- Painted art has no higher-resolution source. FSR makes it clean and sharp, but it can't add real
  detail. The same applies to words painted into images (logos, title art, some UI labels).
- Movies fill the screen but play at their encoded resolution (the video player stretches them).
- The window always covers the whole monitor. To get a normal window, set `Borderless=0`.

## Uninstall
Delete `d3d11.dll` (and optionally `HenpriUpscale.ini`, `HenpriUpscale.log` and
`HenpriUpscale_shaders.cache`) from the game folder.

## How it works
- **Proxy.** The DLL forwards to the system `d3d11.dll`. It only hooks devices created by
  `HENPRI.exe`.
- **Native resolution.** Render targets (1600x900, bind RT|SRV) are created 2.4x larger.
  Viewports and scissors are scaled, getters report the logical sizes, and copies between scaled and
  unscaled resources are resampled.
- **Art.** When a 2D texture is bound, an upscaled shadow copy (FSR/Lanczos plus RCAS) is substituted.
  Shadow copies are made within a per-frame budget and cached.
- **Text.** Artemis rasterizes each glyph with FreeType and caches it in 512x512 BGRA atlas pages.
  The engine's glyph cache function is hooked. After it runs, the same glyph is rasterized again at
  2.4x by temporarily changing the FreeType size request. A hi-res copy of each atlas page is kept,
  composed with the game's outline rule (square max filter of radius = edge width, colour = lerp(edge,
  fill, coverage)) at 2.4x, and uploaded in place of the original page. The fill and edge colours are
  sampled from the game's own atlas, and a self-check compares the placement with the game's 1x glyph.
- **Window.** The game window is subclassed so it stays on the monitor. Window and cursor queries
  are virtualized, so the engine still sees a 1600x900 client area. The one exception is the movie
  player, which draws straight into the window and gets the real size so movies fill the screen.
- **Intro skip.** The engine's clock (QueryPerformanceCounter/GetTickCount/timeGetTime imports) runs
  25x faster from start-up until the title menu's images load, then returns to real time.

Inline hooks check the exact code bytes first. With a different game build they disable themselves,
and the mod falls back to upscaling, so the game doesn't crash.

## Building

Needs [llvm-mingw](https://github.com/mstorsjo/llvm-mingw), Python 3 and a POSIX shell such as Git Bash.
`TC=/path/to/llvm-mingw/bin sh build.sh` makes `build/d3d11.dll`.
