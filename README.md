<div align="center">

# vn-native-4k

**Visual novels with truly sharp text on a 4K screen**

Small mods for seven games. The text is not upscaled. The game draws it again, at your screen's full resolution.

[Download](#games) · [What each mod does](#what-each-mod-does) · [Why it matters](#why-it-matters-for-visual-novels) · [Not just an upscaler](#not-just-an-upscaler) · [Make your own](docs/make-your-own.md)

<img src="docs/pictures/hero.jpg" alt="Rewrite+ with the mod. Below, one line enlarged: soft in the original, sharp with the mod." width="830">

<sub>Rewrite+ on a 4K screen</sub>

</div>

## Why it matters for visual novels

A visual novel is mostly reading, often for dozens of hours. But many were made for 1280x720. On a 4K screen, that is one real
dot for every nine your screen can show. The other eight are filled in by stretching, so every letter gets a soft, blurry edge.

With these mods:

- **Text is as sharp as your screen allows,** like in a good e-reader. Names, story text, backlog and most menus.
- **It still looks like the same game.** Same font, colours and outlines, and the lines sit where they did before.
- **Reading and skipping stay fast.**
- **Art looks cleaner too.** Backgrounds and characters are upscaled with AMD FSR 1.0 (not in BLACK SHEEP TOWN).
- **Small comforts,** depending on the game: skipping the logos at the start, hiding false error messages, borderless full
  screen, a screenshot key. [See the full list](#what-each-mod-does).

## More examples

<img src="mods/rance-ix/pictures/compare.jpg" alt="Rance IX, near the start. One line enlarged: soft in the original, sharp with the mod." width="830">

<sub>Rance IX, a new game</sub>

<img src="mods/muramasa/pictures/compare.jpg" alt="Full Metal Daemon Muramasa, first scene. Text and a helmet enlarged, original and with the mod." width="830">

<sub>Full Metal Daemon Muramasa, a new game. The text gets sharp. The art gets cleaner edges, but no new detail.</sub>

More pictures are on the page of each game.

## Games

| Game | English | Japanese | Played with the mod | Download |
|---|---|---|---|---|
| **[Rance X](mods/rance-x/)** | ✅ 1.04 with this [English patch](https://github.com/narwalstonesun/rance10-english) | ❔ should work | playing now | [RanceX4K.zip](../../releases/latest/download/RanceX4K.zip) |
| **[Rance IX](mods/rance-ix/)** | ✅ `Rance9.exe` | ⚠️ text may stay soft | **whole game** | [Rance9Upscale.zip](../../releases/latest/download/Rance9Upscale.zip) |
| **[Full Metal Daemon Muramasa](mods/muramasa/)** | ✅ GOG 1.04 | ❌ not made for it | quick look | [MuramasaUpscale.zip](../../releases/latest/download/MuramasaUpscale.zip) |
| **[Hentai Prison](mods/hentai-prison/)** | ✅ `HENPRI.exe` | ❌ not in this version | quick look | [HenpriUpscale.zip](../../releases/latest/download/HenpriUpscale.zip) |
| **[The Shell Part I: Inferno](mods/the-shell/)** | ✅ GOG | ❔ should work | quick look | [ShellUpscale.zip](../../releases/latest/download/ShellUpscale.zip) |
| **[Rewrite+](mods/rewrite-plus/)** | ✅ Steam with the [Salvation Project](https://www.ayin-yesh.org/rpdownload) | ⚠️ text may stay soft | quick look | [RewriteUpscale.zip](../../releases/latest/download/RewriteUpscale.zip) |
| **[BLACK SHEEP TOWN](mods/black-sheep-town/)** | ✅ Steam with an English fan patch | ❔ should work | quick look | [BstText.zip](../../releases/latest/download/BstText.zip) |

✅ tested · ❔ not tested, but there is a good reason to think it works · ⚠️ not tested, sharp text probably turns itself off ·
❌ don't expect it to work, or not in the game

- **Rance X:** the code the mod needs is the same in the Japanese exe.
- **Hentai Prison:** the tested version offers English and Chinese, no Japanese. Chinese should work, but is not tested.
- **The Shell:** all languages, Chinese too, are in the same game, so the mod is loaded either way.
- **Rewrite+:** made for the **Salvation Project version**. That patch doesn't change the exe, so plain English Steam should work
  too, but that is not tested.
- **BLACK SHEEP TOWN:** the mod changes how the game engine draws letters, not one language.
- **Played with the mod:** I finished Rance IX with it. I'm playing Rance X now. The others only got a quick look, so they may
  still have bugs.

## What each mod does

| | Rance X | Rance IX | Mura&shy;masa | Hentai Prison | The Shell | Rewrite+ | BLACK SHEEP TOWN |
|---|:-:|:-:|:-:|:-:|:-:|:-:|:-:|
| Sharp text at full resolution | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| The game's own picture size | 1920x1080 | 1280x720 | 1024x576 | 1600x900 | 1280x720 | 1280x720 | |
| ...now drawn at your screen's size | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | |
| Better art (FSR 1.0 and 5 other filters, sharpening) | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | |
| **Skips the logos at the start** | | | ✅ | ✅ | ✅ | ✅ | |
| **Hides false error messages** | | | | | | ✅ | |
| Borderless full screen | ✅ | | ✅ | ✅ | ✅ | | |
| No longer minimizes when you click another window | | | | | | | ✅ |
| Key to compare with the original | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | |
| Screenshot key | | ✅ | | | | ✅ | |
| Frame limit, for a cooler and quieter PC | | ✅ | | | | ✅ | |
| Not blurred by Windows display scaling | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ | |

An empty box means the mod adds nothing there. The game may still have its own option, such as full screen in Rance IX and
Rewrite+.

- **Skipping the start:** Muramasa goes from about 40 seconds to 3, Hentai Prison takes about 1 and The Shell about 2. Rewrite+
  runs its logos 10 times faster. In Muramasa, a new opening still plays once. Hold Shift to watch the start (not in Rewrite+,
  where a setting turns the skip off).
- **Error messages:** the Salvation Project version of Rewrite+ looks for a few pictures and a video that don't exist and shows
  warnings. The game is fine without them, so the mod hides those warnings, and only those.
- **Rance IX:** the 3D battles are really drawn in 4K too, with clearer ground textures at an angle.
- **Rance X:** the mod has no frame limit, so turn on V-sync in the game's settings.
- **Muramasa:** the game itself offers 1920x1080 at most. Don't combine this mod with the
  [HD patch](https://github.com/GGouda/Full-Metal-Daemon-Muramasa-HD-Patch), because both use the same DLL name.
- Everything can be changed or turned off in a small settings file next to the game. The page of each game lists it all.

## Install and remove

**Install:** copy the DLL from the zip next to the game's exe and start the game. If a DLL with that name is already there,
keep a copy of it first.<br>
**Screen mode:** use full screen in Rance IX and Rewrite+, they are not in 4K in a small window. In Muramasa, keep "Windowed" in
the launcher, the mod makes it full screen by itself.<br>
**Remove:** delete the DLL and the files with the mod's name. No game file is changed.<br>
**Keys and settings:** on the page of each game.

> [!NOTE]
> Some of these games are for adults (18+). There are no game files, translations or explicit pictures here. You need your own
> copy of the game.

## Not just an upscaler

I made these because I felt they were missing. Tools like [Magpie](https://github.com/Blinue/Magpie) are great and work with
almost any game, but they only get the finished picture. The letters in it are already small, so even a good filter has to guess
what the edges looked like. These mods work inside the game and draw the letters big from the start.

<img src="docs/pictures/three-ways.png" alt="The same line three times. Original: soft. Upscaler: harder but rough edges. These mods: clean and sharp." width="830">

<sub>One line from The Shell, enlarged. The middle one is the game's own small picture put through FSR 1.0, one of the filters in
Magpie. Its other filters look different, but they also start from the small letters.</sub>

**What the mods can't do:** pictures, and words painted into pictures, can only be upscaled. No mod for your game? Magpie is a
good choice, or [make your own](docs/make-your-own.md).

## Make your own

These mods were written by an AI and tried out in the games by a person. You can do that with a game you love:

- **[Tutorial](docs/make-your-own.md):** how such a mod works, each step with a message to copy, and fixes for common problems
- **[Playbook](docs/ai-playbook.md):** a file to hand to your AI, with the lessons from these seven mods

## Good to know

- Tested on one PC only: Windows 11, 3840x2160, RTX 3080.
- With a different version of a game, sharp text should turn itself off instead of crashing.
- "Original" in the pictures is the game without the mod for Rance X, Rance IX, Muramasa and BLACK SHEEP TOWN. For
  Hentai Prison, The Shell and Rewrite+ it is the mod's own compare key, which is very close to it.
- Antivirus programs can warn about unknown DLLs. The full source is here, and [`CHECKSUMS.txt`](CHECKSUMS.txt) has the SHA-256
  of every download.

[MIT license](LICENSE) · [Code from others](THIRD_PARTY_NOTICES.md)
