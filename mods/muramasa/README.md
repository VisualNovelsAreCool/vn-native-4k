# MuramasaUpscale: borderless 4K mod for Full Metal Daemon Muramasa

A drop-in `d3d11.dll` for the English GOG release of *Full Metal Daemon Muramasa* (v1.04,
`muramasa_en_GOG.exe`). The game files are not modified.

> **Languages:** ✅ English, GOG version 1.04. ❌ The Japanese game is a different program. This mod is not made for it.

![The game with the mod, and one line enlarged: original and with the mod](pictures/compare.jpg)

There is also a bigger [HD patch](https://github.com/GGouda/Full-Metal-Daemon-Muramasa-HD-Patch) by someone else with
AI-upscaled art. It uses a `d3d11.dll` too, so use one or the other.

## What it does

| Feature | Details |
|---|---|
| **Borderless fullscreen** | The game window covers the whole monitor at its real resolution (DPI aware). Mouse, menus, backlog wheel scrolling and the game's own *Toggle Fullscreen* (F) all keep working. |
| **Native-resolution rendering** | The engine composes everything at 1024x576. The mod creates all of its render targets at your screen size (x3.75 on a 4K screen), so the whole picture is assembled at 4K instead of being stretched at the end. |
| **Native 4K text** | Every character is drawn again by Windows at 3.75x size, from the game's own font, into a hi-res copy of the engine's glyph cache. Text is genuinely sharp at 4K. |
| **Art upscaling** | Each 2D image (CGs, sprites, portraits, UI) gets a one-time high-quality hi-res copy: FSR 1.0 (default), Lanczos-3/2, bicubic, bilinear or nearest, with optional RCAS sharpening. Alpha edges stay clean. |
| **Screen transitions** | Snapshots the engine takes for transitions keep full resolution. Save thumbnails are resampled correctly. |
| **Intro skip** | The warnings, logo and opening before the title menu are fast-forwarded (about 3 s instead of about 40 s). A **new or changed opening** (e.g. after finishing a route) is detected and plays normally once, then it's skipped too. |
| **On-screen messages** | A small message in the top-left corner shows the upscaler and sharpening when you change them, and reports intro skips. F6 turns it on/off. |

What it can't do: the art itself is 1024x576-era material, so the upscaler makes it smooth and clean
but cannot invent detail. Words painted into images (button labels, title logo) are art, not text.

## Install

1. Copy `d3d11.dll` from the download next to `muramasa_en_GOG.exe`.
2. Start the game as usual. In the launcher keep **Screen Mode: Windowed** (any resolution; 1024x576 is fine).
   The mod turns the window into borderless fullscreen.

On first start the mod writes `MuramasaUpscale.ini` and compiles its shaders (about 2 s, once; cached in
`MuramasaUpscale_shaders.cache`).

**Uninstall:** delete `d3d11.dll` and the `MuramasaUpscale*` files (`.ini`, `.log`,
`_shaders.cache`, `_intro.dat`).

## Tested

One PC only: Windows 11, 3840x2160 screen, RTX 3080. Launcher, intro skip, story text, backlog, menus and full screen
were checked with the GOG version 1.04. Other versions are not tested. One freeze of about a second was reported while
reading and could not be repeated.

The newest build also contains a fix for solid pictures that could turn black. The fix itself was checked with a test
program. The build was then tried in the game for a few minutes: loading two saves (one with the battle display),
story text, backlog, menu, the filter and the compare key. No black pictures or other problems showed up, but none of
the pictures seen is known to be one the old build got wrong.

**Version 1.1** has a small rounding fix for the same kind of bug that broke a portrait in Hentai Prison. It was never seen in this
game. With the new build, only the start up to the title screen was checked.

## If your antivirus complains

Windows or your antivirus may warn about a small unknown DLL that a game loads. Compare the SHA-256 of your download with
[`CHECKSUMS.txt`](../../CHECKSUMS.txt), or build the DLL yourself from the source here.

## Hotkeys

| Key | Action |
|---|---|
| F9 / Shift+F9 | Next / previous art filter (saved to the ini) |
| F10 / Shift+F10 | Sharpening +10% / -10% (wraps around) |
| F8 | Compare: show the unmodded text and art (toggle). The art looks blockier here than in the real game without the mod |
| F6 | On-screen messages on/off (saved to the ini) |
| Shift (held while clicking Start Game) | Watch the intro this time |
| F7 | (Verbose=1 only) log every draw of one frame, for debugging |

## Settings (`MuramasaUpscale.ini`, section `[Muramasa]`)

| Key | Default | Meaning |
|---|---|---|
| `Borderless` | 1 | Borderless window over the whole monitor |
| `Monitor` | 0 | 0 = primary monitor, 1/2/3... = that monitor |
| `RenderScale` | 1 | Render at screen resolution (0 = the game's 1024x576, stretched) |
| `NativeText` | 1 | Re-render text at screen resolution |
| `ArtFilter` | 6 | 0 game default, 1 nearest, 2 bilinear, 3 bicubic, 4 Lanczos-2, 5 Lanczos-3, 6 FSR 1.0 |
| `Sharpen` | 25 | RCAS sharpening on upscaled art, 0-100 |
| `BlockExclusiveFullscreen` | 1 | Stay borderless even if exclusive fullscreen is requested |
| `SkipIntro` | 1 | Fast-forward the startup sequence when it's one you've already seen |
| `OSD` | 1 | On-screen messages (F6 toggles) |
| `Verbose` | 0 | Detailed log, F7 frame trace |

Non-16:9 monitors get black bars, and the mouse is mapped accordingly.

## If the game stutters

Every frame that takes longer than 120 ms is written to `MuramasaUpscale.log` as a `hitch:` line,
with the time the mod itself spent in it (art, text, texture creation) and the time spent in the
game. The game itself pauses for about 0.15 s when it loads a new scene image, with or without the
mod, and those pauses show up as hitches where the mod's share is a few ms.

## How the intro skip decides what to skip

- **First start with the mod:** the intro plays normally while the mod learns it. Every image the
  startup sequence loads is fingerprinted and stored in `MuramasaUpscale_intro.dat`.
- **Later starts:** the game's clock runs 25x faster until the title menu is ready, so the warnings,
  logo and opening go by in about 3 seconds. Nothing is skipped in the game's scripts. They just run
  fast, so the game ends up in exactly the state it normally would.
- **A new opening:** if the startup sequence loads an image the mod hasn't seen, e.g. the opening
  changed after you finished a route, fast-forwarding stops right there. You see the new opening
  at normal speed, with a short "New opening detected" message. It's remembered, so from the next
  start on it's skipped too.
- **Watch it anyway:** hold Shift while clicking *Start Game*, or set `SkipIntro=0`. Deleting
  `MuramasaUpscale_intro.dat` makes the mod relearn from scratch.
- **Safety:** fast-forwarding never runs for more than 20 seconds.

## How it works (engine notes)

Engine: Nitroplus "Diesel" (`Mware.dll`, fixed base 0x10000000), Direct3D 11, 32-bit.

- **Context wrapper.** The D3D11 runtime rewrites the immediate context's per-object function
  table as state changes, so vtable patching misses calls such as Draw and UpdateSubresource.
  The mod gives the game a full wrapper context instead. The 149 forwarding methods are generated
  from the SDK header by `tools/gen_ctx.py`.
- **Render targets.** Created larger; `RSSetViewports`/`RSSetScissorRects` are scaled. The getters
  (`RSGetViewports`, `ID3D11Texture2D::GetDesc`, `IDXGISwapChain::GetDesc`) report the game's own
  sizes, because the engine reads them back. Copies between textures of different scales go through
  a resampling pass.
- **Text.**
  - The exe's glyph cache `0x4A3AF0` (thiscall `(char, italic)`, `ret 8`; image base 0x400000, ASLR)
    returns a record `{page object, x, y}`. Glyph pages are 1024 x (font size + 16) RGBA textures,
    white with alpha coverage, one row of cells.
  - The page object's D3D11 texture is at `+0x7c`, its CPU copy at `+0x80`. Unlock uploads it with
    a full `UpdateSubresource`.
  - Mware's glyph fetch (`0x100501E0`) uses `GetGlyphOutlineW(GGO_GRAY8_BITMAP)`. The mod hooks
    that import, renders the same glyph with a 3.75x copy of the HFONT, and places it in the
    page's hi-res copy, aligned on the pen/baseline position.
  - A built-in check compares the predicted 1x placement with the engine's real page data. The
    mean error is below 1/255.
- **Window.**
  - `CreateWindowExA`/`SetWindowPos`/`SetWindowLongA` are forced to a popup covering the monitor.
  - `GetClientRect`, `ScreenToClient`, `ClientToScreen`, `GetWindowRect`, `GetSystemMetrics` and
    `GetMonitorInfo` are answered in the game's logical size. Mouse messages are rescaled in
    `PeekMessageA`.
  - The swap chain is created at monitor size.

- **Intro skip internals.**
  - The scripts are Squirrel. `SQVM::CallNative` is at `0x412AC0` and invokes natives at
    `0x412D42`.
  - The binding for `isButtonDown` (`0x4F5D40`) is first called when the title menu starts polling
    input. That is the "intro over" signal.
  - The clock warp hooks `QueryPerformanceCounter`, `GetTickCount`, `timeGetTime` and
    `GetMessageTime` in the exe and Mware, and presents without v-sync while warping.
  - Startup images are fingerprinted at `CreateTexture2D` (RGBA, at least 64x64, with initial data)
    and compared as a set, because loading order varies between runs.
- **Hotkeys** are read from the game window's own key messages, so taps are never missed and
  keys pressed in other windows are ignored.

## Building

Needs [llvm-mingw](https://github.com/mstorsjo/llvm-mingw), Python 3 and a POSIX shell such as Git Bash.
`TC=/path/to/llvm-mingw/bin sh build.sh` makes `build/d3d11.dll`.

`sh build.sh probe` builds a logging-only version.
