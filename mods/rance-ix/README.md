# Rance IX in 4K (Rance9Upscale)

A drop-in `d3d9.dll` that draws the game at your screen's size, with sharp text and better upscaling for the art.
The game files are left alone. The mod's settings file is called `RanceUpscale.ini`.

> **Languages:** ✅ English (`Rance9.exe`). ⚠️ Japanese is not tested: its exe is a different one, so sharp text would probably
> turn itself off and only the upscaling would work.
>
> The game is for adults (18+). This page shows harmless pictures only.

![A scene near the start, and one line enlarged: original and with the mod](pictures/compare.jpg)

![The same place a bit later, and a face enlarged, original and with the mod](pictures/art.jpg)

*A new game. "Original" is the game without the mod. Text gets sharp. Art gets cleaner edges, but no new detail.*

## Modes (F9 / Shift+F9 to cycle)

| # | Mode | Notes |
|---|------|-------|
| 0 | Game default | The game's own scaling (mod off) |
| 1 | Nearest neighbour | Blocky, pixel-exact |
| 2 | Bilinear | What the game's "STD" does |
| 3 | Bicubic (Catmull-Rom) | Sharper than bilinear |
| 4 | Lanczos-2 | Sharp, with anti-ringing |
| 5 | Lanczos-3 | Sharpest classic filter, with anti-ringing |
| 6 | **AMD FSR 1.0 (EASU + RCAS)** | Edge-aware upscale plus sharpening. **Default** |

## Hotkeys (only active when the game is maximized/fullscreen)

- **F9**: next mode (**Shift+F9** goes to the previous one)
- **F10**: sharpening +10% (**Shift+F10** −10%). Wraps from 100% back to 0%
- **F8**: compare, which switches between the mod and the game's own scaling
- **F12**: screenshot. Saves a PNG to `Pictures\Rance IX` (or `ScreenshotFolder=`) and copies it to the
  clipboard (`ScreenshotClipboard=0` to turn that off). `ScreenshotSize=1080` (default), `720`, or `0` for your
  full screen resolution. The short "Screenshot saved" message shows even with `OSD=0`
  (`ScreenshotNotify=0` hides it too). The image is shrunk on the GPU and saved on a background thread, so it causes
  no stutter, and the mod's on-screen messages are never in the picture
- Don't rebind anything to **F11**: the game uses it for fullscreen

Your choice is saved automatically to `RanceUpscale.ini` in the game folder. You can also edit that file
while the game is running, and changes apply within half a second.

## Native-resolution rendering (`RenderScale=1`, on by default)

When the game is maximized/fullscreen, the mod enlarges the game's internal 1280x720 render surfaces
(and their depth buffers) to your screen size, ×3 on a 4K screen. So:

- **3D scenes render natively at 3840x2160.** Geometry, edges and MSAA all run at full resolution.
- The whole 2D composition (UI, sprites, text) is assembled at 4K too.
- Each 2D image and text texture gets a one-time, high-quality (Lanczos-2, alpha-aware) 4K copy that is
  used in its place, so art stays smooth instead of turning blocky.

In this mode the final screen copy is 1:1, so the F9 upscaler modes and F8 compare have nothing to do.
Set `RenderScale=0` to go back to the plain 720p + FSR upscale.

**Native 4K text** (`NativeText=1`, on by default when the scale is a whole number, e.g. ×3 at 4K
and ×2 at 1440p). The game shows every character as its own small sprite. For each one, the mod asks
the engine's own glyph renderer to draw the same character at 3× size, with 3× bold and outline,
from the font file's oversampled bitmaps. That image replaces the sprite's texture, so font, colour
and outline match the original exactly, just with real 4K detail.

It is built to never slow the game down:
- Each character (font + size + colours + outline + letter) is rendered once and cached, in memory and
  in `RanceUpscale_text_x3.v3.cache` next to the game, so later sessions start fully warm.
- New characters are queued and rendered in spare frame time (up to ~3 ms per frame). A brand-new
  character may show its upscaled version for a frame or two before the 4K version appears.
- The 4K render uses 4× instead of 8× oversampling, about 4× less work with no visible difference at 4K.
- Deleting the cache file is safe; it rebuilds as you play.
- A character image is only replaced when every pixel of an inked glyph matches exactly. Blank
  characters such as spaces are never used for matching (an earlier build mistook images with a
  transparent corner for a space and hid them). Texture padding is not inspected, because the game
  reuses textures and the padding can hold leftovers.

**Art filter (F9):** in native mode, F9 picks how the 2D art (CGs, sprites, UI images) is upscaled:
FSR 1.0 with sharpening (F10 sets the strength), Lanczos-3/2, bicubic, bilinear, nearest, or
"Game default" (the game's own sampling). Text always stays native 4K. F8 compares against the game
with no art or text replacement.

**Words painted into images** (event names on the Events tab, buttons like "System",
"Convert to Gold", "NEXT CHAPTER") are pictures, not text, so they can't be re-rendered.
`UiTextFilter=1` (default) gives short, wide images (labels/buttons: at most 64 px tall, at least
twice as wide) a crisp-edge filter: Lanczos-3, then each edge is pulled into a thin contour so
3× enlarged lettering stays sharp instead of getting a soft 3-pixel halo. Set `UiTextFilter=0`
to use the normal art filter for them too.

**3D scenes** (battles) render natively at 4K: geometry, edges and the 4096x4096 shadow maps
are the game's own, just drawn at full resolution. `Anisotropic=16` (default) turns on anisotropic
texture filtering. The ground still looks soft up close because its textures are low-resolution;
no filter can add detail that isn't in them.

**Frame rate cap** (`FpsLimit=165`, `0` = off). Without it, menus and text run at about 490 FPS at 4K,
keeping the graphics card at full load for nothing. A high-resolution timer sleeps between frames, so the
cap also cuts CPU use (measured: 24% to 9% of one core) while pacing stays even.
`FpsLog=1` logs the measured frame rate every 2 seconds.

## Smoothness

- All shader variants are compiled once on a background thread and stored in
  `RanceUpscale_shaders.cache` (rebuilt automatically when the shaders change). Compiling the big
  art shaders took 0.5–1.4 s each, which used to freeze the game on a mode switch.
- Rebuilding upscaled art copies is limited to ~4 ms per frame. After a filter change, each image keeps
  its previous copy until its new one is ready.

## What else it does

- **DPI fix** (`DpiAware=1`): with Windows display scaling (e.g. 150% on a 4K screen) the game used
  to render at 2560x1440, which Windows then blurred up to 4K. The mod makes the game render at the
  real monitor resolution, so the upscale happens once, cleanly. Side effect: the small *windowed*
  1280x720 mode now shows at its true pixel size, so it looks smaller on a high-DPI screen.
  Maximize the window or use Fullscreen as normal. Set `DpiAware=0` to get the old behaviour back.
- `SharpenAllModes=1` applies the RCAS sharpening pass to the bicubic and Lanczos modes too.
- In a plain 1280x720 window nothing is scaled, so the mod stays out of the way.

## Install / uninstall

- Install: copy `d3d9.dll` from the download next to `Rance9.exe`, then maximize the game or use full screen.
- Uninstall: delete `d3d9.dll` and every file that starts with `RanceUpscale` from the game folder.

## Tested

The whole game was played through with an earlier build of this mod.

One PC only: Windows 11, 3840x2160 screen, RTX 3080. Dialogue, backlog, menus, battle setup and 3D battles were
checked with an English `Rance9.exe` that already had small changes by someone else. Untouched versions of the exe are not
tested; sharp text turns itself off if the code does not match.

The newest build also contains a fix for solid pictures that could turn black. The fix itself was checked with a test
program. The build was then tried in the game for a few minutes: starting a new game, story text, backlog, settings, a
battle, the filter and the compare key. No black pictures or other problems showed up, but none of the pictures seen
is known to be one the old build got wrong.

## If your antivirus complains

Windows or your antivirus may warn about a small unknown DLL that a game loads. Compare the SHA-256 of your download with
[`CHECKSUMS.txt`](../../CHECKSUMS.txt), or build the DLL yourself from the source here.

## Why not FSR 2/3 or DLSS?

Those are *temporal* upscalers. They need per-pixel motion vectors, depth and a jittered camera from
the engine. This 2014 System 4 engine has none of these, and most of the screen is flat 2D art,
so FSR 1.0 is the right FSR for this game.

## Native 4K text: reverse-engineering notes

`Rance9Font.fnl` ("FNA" header) has 6 fonts × 21 faces, heights 64–224 in steps of 8. These are
1-bit glyph bitmaps at 8× the text size (8–28px), zlib-compressed per glyph; index = codepoint − 0x20
for ASCII. Engine code in Rance9.exe (no ASLR, image base 0x400000):

| Address | What it is |
|---|---|
| `0x5C3E70` | load glyph: (font, face height, char) → 1-bit bitmap (thiscall, `ret 0x14`) |
| `0x5C5210` | expand glyph to an 8-bit buffer at 8× size; `[this+0x44]` = oversampling factor (8) |
| `0x5C4DA0` | render one character: font-file path (type ≥ 0x100) or GDI `TextOut` path, bold dilation, then `0x5C56F0` shrinks ×8 |
| `0x5C6090` | glyph cache lookup/insert (`ret 8`) |
| `0x4F99C0` | builds a character image from the cache; called from `0x4EE410` (text layout) |
| `0x5EDB10` | zlib `uncompress` (register-passing calling convention, so hooks must preserve registers) |

How native text works:
- `0x4F99C0(spriteId, std::string* ch)` puts one character on its own sprite, using the font settings at
  `[0x74544C]+0x190` (+4 font, +8 size, +0xC colour, +0x10 bold, +0x14 outline, +0x18 outline colour).
- The mod hooks it, calls `0x5C4DA0` (thiscall on `engine+0x3C`) at 1× and at 3×, and remembers both images.
- The font has no faces above 224px, so a hook on `0x5C3E70` loads the 8×size face and enlarges the
  1-bit bitmap 3× (resized with the game's own `vector::resize` at `0x447DD0`).
- When a managed texture's pixels match a remembered 1× image, its hi-res copy is filled with the 3× image.

## Building

Needs [llvm-mingw](https://github.com/mstorsjo/llvm-mingw), Python 3 and a POSIX shell such as Git Bash.
`TC=/path/to/llvm-mingw/bin sh build.sh` makes `build/d3d9.dll`.

The shaders are embedded in the DLL and compiled at startup by Windows' own `d3dcompiler_47.dll`. `src/probe.cpp` is a
logging-only version.
