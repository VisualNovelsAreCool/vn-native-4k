# ShellUpscale: native 4K for The Shell Part I: Inferno

A drop-in `d3d11.dll` for **The Shell Part I: Inferno (TheShell.exe, Artemis engine, 64-bit)**. The
game draws its 1280x720 composition at your monitor's resolution. All text is re-rasterized from the
game's own font at that resolution, and painted 2D art is upscaled with FSR 1.0 or Lanczos. It runs
as a borderless window. No game files are changed.

> **Languages:** ✅ English. ❔ Japanese and Chinese are in the same game and should work, but they are not tested.
>
> The game is for adults (18+). This page shows harmless pictures only.

![The game with the mod, and one line enlarged: original and with the mod](pictures/compare.jpg)

| Feature | What you get |
|---|---|
| Native resolution | Every render target is created at screen size (3x on a 4K monitor, 2x at 1440p, 1.5x at 1080p), so the composition, fades and effects are rendered at full resolution rather than stretched. |
| Native text | Dialogue, names, backlog, location names and save/load text are rendered by the game's font at full resolution, with the same outline and colours, placed on the same baseline. |
| Art upscaling | Backgrounds, sprites, CGs and UI art get FSR 1.0 (default), Lanczos-2/3, bicubic, bilinear or nearest, with optional RCAS sharpening. |
| Borderless window | Covers the chosen monitor. It is DPI aware, and mouse input is mapped to the game. |
| Intro skip | The startup logos and the title animation are fast-forwarded: the title menu is ready about 2 seconds after launch. Hold **Shift** while the game starts to watch them. |
| On-screen messages | A small message confirms every setting change (Delete turns them off). |
| No speed cost | Upscaled art is cached, shaders compile in the background and are cached on disk, and text advance and skip (Ctrl) stay instant. |

## Install
1. Copy `d3d11.dll` from the download into the game folder, next to `TheShell.exe`.
2. Start the game. `ShellUpscale.ini` is created with default settings on first run.

## Hotkeys
The game itself uses every F-key (F1-F12: voice, auto, skip, quick save/load, save, load, backlog,
config...), so the mod uses keys the game leaves free. They can be changed in the ini.

| Key | Action |
|---|---|
| Home / Shift+Home | Next / previous art upscaler |
| End / Shift+End | More / less sharpening (steps of 10, wraps 100 -> off) |
| Insert | Compare: toggle the unmodded look (original text and art) on/off |
| Delete | On-screen messages on/off |
| Pause | (Verbose=1 only) log one frame's draw calls |

Filter, sharpening and OSD changes are saved to the ini.

## Settings (`ShellUpscale.ini`, section `[Shell]`)
| Key | Default | Meaning |
|---|---|---|
| Borderless | 1 | Borderless window covering the monitor |
| Monitor | 0 | 0 = primary monitor, 1/2/3... = that monitor |
| RenderScale | 1 | Render at screen resolution (0 = 1280x720, stretched) |
| NativeText | 1 | Re-rasterize text at screen resolution |
| ArtFilter | 6 | 0 game default, 1 nearest, 2 bilinear, 3 bicubic, 4 Lanczos-2, 5 Lanczos-3, 6 FSR 1.0 |
| Sharpen | 25 | RCAS sharpening on upscaled art, 0-100 |
| BlockExclusiveFullscreen | 1 | Stay borderless if exclusive fullscreen is requested |
| SkipIntro | 1 | Fast-forward the startup logos (hold Shift at launch to watch them) |
| OSD | 1 | On-screen messages |
| Hotkeys | 1 | Enable the mod's hotkeys |
| KeyArtFilter / KeySharpen / KeyCompare / KeyOSD | Home / End / Insert / Delete | Hotkey for each action: F1-F24, Home, End, Insert, Delete, Pause, ScrollLock, PageUp, PageDown, a letter or digit, or a virtual-key code |
| Verbose | 0 | Detailed `ShellUpscale.log` |

New settings from later versions are added to an existing ini without touching your values.

## Tested

One PC only: Windows 11, 3840x2160 screen, RTX 3080. Title, story text, backlog, map, menus, loading and skipping were
checked with the GOG version. The Steam version and Parts II and III are not tested.

The newest build also contains a fix for solid pictures that could turn black. The fix itself was checked with a test
program. The build was then tried in the game for a few minutes: loading a save, story text, backlog, skipping, the
map screen and switching the filter. No black pictures or other problems showed up, but none of the pictures seen is
known to be one the old build got wrong.

**Version 1.1** has a small rounding fix for the same kind of bug that broke a portrait in Hentai Prison. It was never seen in this
game. With the new build, only the start up to the title screen was checked.

## If your antivirus complains

Windows or your antivirus may warn about a small unknown DLL that a game loads. Compare the SHA-256 of your download with
[`CHECKSUMS.txt`](../../CHECKSUMS.txt), or build the DLL yourself from the source here.

## Limitations
- Painted art has no higher-resolution source. FSR makes it clean and sharp, but it can't add real
  detail. The same applies to words painted into images (the title logo, menu labels, the
  destination map, config screen labels, the bottom-bar buttons).
- Movies play at their encoded resolution.
- The window always covers the whole monitor. To get a normal window, set `Borderless=0`.

## Uninstall
Delete `d3d11.dll` (and optionally `ShellUpscale.ini`, `ShellUpscale.log` and
`ShellUpscale_shaders.cache`) from the game folder.

## How it works
- **Proxy.** The DLL forwards to the system `d3d11.dll`. It only hooks devices created by
  `TheShell.exe`.
- **Native resolution.** Render targets (1280x720 and the smaller effect targets) are created S
  times larger (S = 3 at 4K). Viewports and scissors are scaled, getters report the logical sizes,
  and copies between scaled and unscaled resources are resampled.
- **Art.** When a 2D texture is bound, an upscaled shadow copy (FSR/Lanczos plus RCAS) is substituted.
  Shadow copies are made within a per-frame budget and cached.
- **Text.** Artemis rasterizes each glyph with FreeType and caches it in 512x512 BGRA atlas pages.
  The engine's glyph cache function is hooked. After it runs, the same glyph is rasterized again at
  S times the size by temporarily changing the FreeType size request. A hi-res copy of each atlas
  page is kept, composed with the game's outline rule (square max filter of radius = edge width,
  colour = lerp(edge, fill, coverage)), and uploaded in place of the original page.
- **Window.** The game window is subclassed so it stays on the monitor. Window and cursor queries
  are virtualized, so the engine still sees a 1280x720 client area.
- **Intro skip.** The engine's clock (QueryPerformanceCounter/GetTickCount/timeGetTime imports) runs
  25x faster from start-up. The logos are all stage-sized images; when the title's images load
  (~38 s game time) the clock keeps running fast for another 14 s of game time so the menu's
  fade-in finishes, then returns to real time.

Inline hooks check the exact code bytes first. With a different game build they disable themselves,
and the mod falls back to upscaling, so the game doesn't crash.

## Building

Needs [llvm-mingw](https://github.com/mstorsjo/llvm-mingw), Python 3 and a POSIX shell such as Git Bash.
`TC=/path/to/llvm-mingw/bin sh build.sh` makes `build/d3d11.dll`.
