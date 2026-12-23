# RewriteUpscale: native 4K for Rewrite+ (Steam, SiglusEngine)

A drop-in `d3d9.dll` for **Rewrite+** with the [Salvation Project](https://www.ayin-yesh.org/rpdownload) patch. Game files stay
untouched.

> **Version:** ✅ made for and tested with the English Steam version **plus the Salvation Project patch**. ❔ Plain English Steam
> should work too, because the patch does not change the exe, but it is not tested. ⚠️ With a Japanese version, sharp text would
> probably turn itself off.

![The game with the mod, and one line enlarged: original and with the mod](../../docs/pictures/hero.jpg)

## What it does

| Feature | Details |
|---|---|
| **Native-resolution rendering** | The game draws into 1280x720 surfaces. The mod makes them screen-sized (x3 on a 4K screen), so the whole picture is composed at 3840x2160. |
| **Native 4K text** | Dialogue, names, backlog, save/load and menu text is re-drawn by the game's own glyph code from the Windows font at 3x size, with the same colours, outline, drop shadow and placement. It is not an upscale. |
| **Upscaled art** | Backgrounds, sprites and UI images get a one-time FSR 1.0 (or Lanczos/bicubic...) copy at screen size. |
| **No "file not found" pop-ups** | The Salvation Project build looks for a few images and a movie that aren't shipped (`mn_tt_menu07`, `mn_tt_war01`, `mn_tt_rpa_sz02.omv`). The game works fine without them. The mod hides those warnings (and only those) and logs them. |
| **Fast intro** | The start-up logos and notice run 10x faster, up to the title screen, where normal speed resumes. Any click or key press ends the fast-forward early. |
| **DPI fix** | The game becomes DPI-aware, so Windows scaling (e.g. 150%) no longer blurs it a second time. |
| Extras | Frame-rate cap, screenshot key, on-screen messages. |

## Install

1. Copy `d3d9.dll` from the download into the game folder, next to `SiglusEngine_SteamEN.exe`.
2. In the game: **Config > System > Display mode > Fullscreen** (borderless at your desktop resolution).
   This gives the native 4K picture and text. In the default 1920x1080 window the art is upscaled x1.5 and
   text is drawn at 2x from the font and scaled down to 1.5x, so it stays sharp there too.

Uninstall: delete `d3d9.dll`, `RewriteUpscale.ini`, `RewriteUpscale.log` and `RewriteUpscale_shaders.cache`.

## Hotkeys

- **F9** / Shift+F9: art upscaler (FSR 1.0 default, Lanczos-3/2, bicubic, bilinear, nearest, game default).
  Text always stays native.
- **F10** / Shift+F10: sharpening strength.
- **F8**: compare. Shows the game without the mod's art and text replacement.
- **F12**: screenshot (PNG in `Pictures\Rewrite+`, also copied to the clipboard).

## Settings (`RewriteUpscale.ini`, created on first run, re-read live)

| Key | Default | Meaning |
|---|---|---|
| `Mode` | 6 | Art upscaler (0 game, 1 nearest, 2 bilinear, 3 bicubic, 4 Lanczos-2, 5 Lanczos-3, 6 FSR) |
| `Sharpen` | 50 | RCAS sharpening 0-100 |
| `NativeText` | 1 | Native-resolution text |
| `HideMissingFileErrors` | 1 | Hide the missing image/movie pop-ups |
| `IntroSpeed` | 10 | Start-up fast-forward factor (1 = off) |
| `RenderScale` | 1 | 0 = no native-resolution rendering |
| `FpsLimit` | 165 | Frame cap (0 = off) |
| `DpiAware` | 1 | Make the game DPI-aware |
| `OSD` | 1 | On-screen message on hotkeys |
| `ScreenshotSize` | 1080 | Screenshot height (0 = full resolution) |

## Tested

One PC only: Windows 11, 3840x2160 screen, RTX 3080. Title, story text, backlog, save and load screens, full screen and
the 1920x1080 window were checked with the Steam version plus the Salvation Project patch. Without that patch it is not
tested.

The newest build also contains a fix for solid pictures that could turn black. The fix itself was checked with a test
program. The build was then tried in the game for a few minutes: loading a save, story text, log, settings and
switching the filter. No black pictures or other problems showed up, but none of the pictures seen is known to be one
the old build got wrong.

## If your antivirus complains

Windows or your antivirus may warn about a small unknown DLL that a game loads. Compare the SHA-256 of your download with
[`CHECKSUMS.txt`](../../CHECKSUMS.txt), or build the DLL yourself from the source here.

## Limits

- Words painted into images (title logo, buttons, some menu labels) are pictures; they are upscaled, not re-drawn.
- The opening monologue lines are images too.

## How it works (for modders)

- Siglus draws every sprite with pre-transformed (XYZRHW) vertices into 1280x720 render targets, then
  stretches the result to the back buffer. The mod enlarges those targets, scales the pixel coordinates in a
  small vertex shader, and reports the original 1280x720 size from `GetDesc` to the game.
- Each character is its own texture, made by `0x6F4EF0`
  `char __thiscall MakeGlyph(TexObj*, ch, size, color, mode, flag, HDC)` (GetGlyphOutlineW gray8). Outline/shadow glyphs (mode 1-3) are thickened by a box max filter;
  the mod renders mode 0 at 3x and applies the same filter at 3x so the outline keeps its width.
  The mod hooks it, calls it again with `size*3` and a 3x font on its own DC, and binds the result in
  place of the 1x texture. The exe uses ASLR, so the address is rebased. The hook checks the original bytes
  and turns itself off on a different build.
- Missing-file pop-ups come through `MessageBoxW` (IAT hook, text match on "...ファイル ... が見つかりませんでした").

## Building

Needs [llvm-mingw](https://github.com/mstorsjo/llvm-mingw), Python 3 and a POSIX shell such as Git Bash.
`TC=/path/to/llvm-mingw/bin sh build.sh` makes `build/d3d9.dll`.
