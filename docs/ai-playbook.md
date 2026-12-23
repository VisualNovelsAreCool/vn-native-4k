# Playbook for the AI

For a coding agent that builds a native-resolution mod for an older 2D game or visual novel. People: see
[Make your own](make-your-own.md).
These are lessons from the seven mods in [`mods/`](../mods/). Read the source of the closest one before you write code.

## What the person usually wants

- **Native resolution, not upscaling.** The whole picture is drawn at the screen's size. Upscaling is only for painted art.
- **Inside the game**, as one proxy DLL. No overlay, no external tool, no changed game files.
- **No loss of speed.** Text, skipping and filter switches stay instant.
- If the request says "upscaling", ask once whether they mean this.

## Ground rules

- Work in a test copy. Find where the saves are (often `%APPDATA%` or Documents, shared by all copies) and back them up first.
  Load, never save.
- Test with a new game or a save the person picked, so you don't spoil the story.
- Offline single-player games only. Don't touch copy protection.
- Check the exact bytes before you hook game code. If they differ, skip the hook and log it. A guarded read comes first: the
  address may not exist in another build.

## Order of work

1. **Inventory.** 32 or 64 bit, imports (d3d9, d3d11, opengl32), fixed address or ASLR, engine name, save folder, picture size.
2. **Probe.** A proxy that only logs: textures and render targets with size and flags, draws per frame, how text arrives, the
   last copy to the screen.
3. **Small win.** Replace the final stretch with FSR 1.0 or Lanczos. This proves that the proxy loads.
4. **Native picture.** Scale render targets by S = screen height / game height.
5. **Window and input.** DPI awareness, borderless window, mouse position scaled back.
6. **Native text.**
7. **Extras.** Compare key, on-screen messages, intro skip. Then readme, zip and checksums.

## Native picture

- Create **every** render target and depth buffer S times larger, not only those with the screen's size. Message windows often
  have their own.
- Scale viewports and scissor rectangles by the factor of the target that is bound.
- **Lie consistently.** Every getter must report the original size, or the engine scales things twice. Typical sign: the picture
  sits in a corner.
- Copies between scaled and unscaled textures need a resampling pass. Save thumbnails show this first.
- Direct3D 11 can rewrite the function table of the immediate context, so patched slots stop firing. Hand the game a full
  wrapper object instead.
- Upscale art once per texture and bind the copy at draw time. Limit the number built per frame.
- Filter in premultiplied alpha, but **keep the colour where alpha is 0**. Some engines draw such pictures solid, and they turn
  black otherwise.
- Never release a Direct3D object while you hold your own texture lock.

## Native text

- List every text path before you promise "all text": GDI (`GetGlyphOutline`, `TextOut`), FreeType, DirectWrite, the engine's
  own font format, and plugin DLLs.
- Two ways that worked:
  - Have the engine's own letter function draw at S times the size.
  - Catch the system's glyph call, ask for the same letter at S times the size, and keep a large copy of the glyph page.
- Keep the original widths, line breaks, baseline, outline, shadow and colours.
- Tell text and painted words apart early, and say that painted words can only be upscaled.
- Remember finished letters and draw new ones in the background.

## Find facts, don't guess

- From the first day, log every texture that looks like text but didn't match, and why. Save the unknown ones as pictures and
  look at them all on one sheet.
- Round sizes, never cut them off. 424 pixels became 1018 at 4K, came back as 1017.9999 and was cut to 1017. The copy then failed
  without any error, and a portrait lost its eyes. Turn on the Direct3D debug layer to see such errors.
- Compare your letter positions with the original pixels in numbers, not by eye.
- Judge sharpness on a full-size screenshot. Scaled-down ones hide the difference.
- After every change, check the same list: title, story text, backlog, menus, choices, save and load, skipping, window and
  full screen, and every screen the person reported.
- Compare odd things with the game without the mod. Some bugs were there before.

## Where to look in this project

| Need | File |
|---|---|
| Logging-only proxy, Direct3D 9 | `mods/rance-ix/src/probe.cpp` |
| Logging-only proxy, Direct3D 11 | `mods/muramasa/src/probe.cpp` |
| Forwarding wrapper for the D3D11 context | `mods/muramasa/tools/gen_ctx.py`, `src/ctx_wrap_gen.h` |
| FSR 1.0, Lanczos and sharpening shaders | `mods/rance-ix/src/shaders.hlsl` (D3D9), `mods/rance-x/src/shaders.hlsl` (D3D11) |
| Letters through GDI | `mods/muramasa/src/mod.cpp`, `h_GetGlyphOutlineW` |
| Calling the engine's letter function again | `mods/rewrite-plus/src/mod.cpp`, `Hook_MakeGlyph` |
| Letters through FreeType inside the exe | `mods/the-shell/src/mod.cpp`, near `FT_Request_Size` |
| Text through copies between pictures | `mods/rance-x/src/text.h` |
| Unity (IL2CPP) text | `mods/black-sheep-town/src/mod.cpp` |

The addresses in these files fit one build of one game. Take the method, not the numbers.

## Before sharing

- No game files, saves or translations in the package.
- Search the source, the DLL and the zip for names, emails, folder paths and build times. `tools/privacy_check.py` does this.
- Write down what was tested and what was not.
- Write a short file with what you learned about the engine, for the next mod.
