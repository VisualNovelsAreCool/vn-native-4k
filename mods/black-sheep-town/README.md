# BstText for BLACK SHEEP TOWN

Sharp native-resolution text, and no more minimizing when you tab out. One file, no game files changed.
This mod is for text only: the art is not upscaled.

> **Languages:** ✅ English, tested with the Steam version and an English fan patch. ❔ The original Japanese should work too,
> because the mod changes how the engine draws letters, but it is not tested.

![The game with the mod, and one line enlarged: original and with the mod](pictures/compare.jpg)

- **Install:** copy `version.dll` from the download next to `Bst.exe`.
- **Uninstall:** delete `version.dll`, `BstText.ini` and `BstText.log`.
- **Settings** (`BstText.ini`, created on first launch, read at startup):
  - `Enabled=1` sharp text (0 = original look)
  - `KeepOpen=1` stay open when tabbing out (0 = original behaviour)
  - `Scale=0` match the monitor (4K = 2), or force 1 to 4
  - `Verbose=0` detailed log
- **Limits:** words painted into images (logo, title menu, settings labels) cannot be sharpened.

## Tested

One PC only: Windows 11, 3840x2160 screen, RTX 3080. Title, story text, backlog, settings, load screen and tips were
checked with the Steam version and an English fan patch. The original Japanese text is not tested.

## If your antivirus complains

Windows or your antivirus may warn about a small unknown DLL that a game loads. Compare the SHA-256 of your download with
[`CHECKSUMS.txt`](../../CHECKSUMS.txt), or build the DLL yourself from the source here.

## How it works

 Unity hands its engine functions to the game through `il2cpp_add_internal_call`. The DLL substitutes
`Font.RequestCharactersInTexture`, `Font.GetCharacterInfo` and `Canvas.scaleFactor` there, so glyphs are drawn at
screen size while original letter widths (and line breaks) are kept. It also ignores the engine's own
`ShowWindow(SW_MINIMIZE)` calls.

## Building

Needs [llvm-mingw](https://github.com/mstorsjo/llvm-mingw), Python 3 and a POSIX shell such as Git Bash.
`TC=/path/to/llvm-mingw/bin sh build.sh` makes `build/version.dll`.
