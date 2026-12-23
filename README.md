<div align="center">

# vn-native-4k

**Old visual novels, sharp on a 4K screen**

Small mods that make the game itself draw at your screen's real resolution.<br>
The text is not enlarged. It is drawn again, by the game's own font.

[Download](#games) · [Why](#why) · [Make your own with an AI](docs/make-your-own.md)

<img src="docs/pictures/closeup.png" alt="Close-ups of text in Rewrite+, The Shell and BLACK SHEEP TOWN. Left: the original, soft. Right: with the mod, sharp." width="830">

<sub>Close-ups from a 4K screen: Rewrite+, The Shell, BLACK SHEEP TOWN</sub>

</div>

## Games

| Game | Made for | Download |
|---|---|---|
| **[Rance X](mods/rance-x/)** | `Rance10.exe`, 1.04 with this [English patch](https://github.com/narwalstonesun/rance10-english) | [RanceX4K.zip](../../releases/latest/download/RanceX4K.zip) |
| **[Rance IX](mods/rance-ix/)** | `Rance9.exe`, English | [Rance9Upscale.zip](../../releases/latest/download/Rance9Upscale.zip) |
| **[Full Metal Daemon Muramasa](mods/muramasa/)** | `muramasa_en_GOG.exe`, GOG, English, 1.04 | [MuramasaUpscale.zip](../../releases/latest/download/MuramasaUpscale.zip) |
| **[Hentai Prison](mods/hentai-prison/)** | `HENPRI.exe`, English | [HenpriUpscale.zip](../../releases/latest/download/HenpriUpscale.zip) |
| **[The Shell Part I: Inferno](mods/the-shell/)** | `TheShell.exe`, GOG | [ShellUpscale.zip](../../releases/latest/download/ShellUpscale.zip) |
| **[Rewrite+](mods/rewrite-plus/)** | `SiglusEngine_SteamEN.exe`, Steam with the Salvation Project patch | [RewriteUpscale.zip](../../releases/latest/download/RewriteUpscale.zip) |
| **[BLACK SHEEP TOWN](mods/black-sheep-town/)** (text only) | `Bst.exe`, Steam | [BstText.zip](../../releases/latest/download/BstText.zip) |

**Install:** copy the DLL from the zip next to the game's exe and start the game. If a DLL with that name is already there,
keep a copy of it first.<br>
**Remove:** delete the DLL and the files with the mod's name. No game file is changed.<br>
**Keys and settings:** on the page of each game.

> [!NOTE]
> Some of these games are for adults (18+). There are no game files, translations or explicit pictures here. You need your own
> copy of the game.

## Why

I made these because I felt they were missing. Tools like [Magpie](https://github.com/Blinue/Magpie) are great and work with
almost any game, but they only get the finished picture. The letters in it are already small, so the tool has to guess the
rest. These mods work inside the game, so the letters are drawn big from the start.

<img src="docs/pictures/letters.png" alt="A tool gets a small letter, enlarges it and has to guess the edges. These mods take the shape from the game's font and draw it at full size, so it is sharp." width="830">

<sub>The drawing uses a simple filter. Magpie's better ones look sharper than this, but they still have to guess.</sub>

## Make your own

These mods were written by an AI and tried out in the games by a person. You can do that with a game you love:

- **[Tutorial](docs/make-your-own.md):** how such a mod works, each step with a message to copy, and fixes for common problems
- **[Playbook](docs/ai-playbook.md):** a file to hand to your AI, with the lessons from these seven mods

## Good to know

- Tested on one PC only: Windows 11, 3840x2160, RTX 3080.
- Rance IX was played all the way through with the mod. Rance X is being played now. The others only got a quick look, so
  they may still have bugs.
- With a different version of a game, sharp text should turn itself off instead of crashing.
- Words painted into pictures can only be upscaled, so they stay softer.
- Antivirus programs can warn about unknown DLLs. The full source is here, and [`CHECKSUMS.txt`](CHECKSUMS.txt) has the SHA-256
  of every download.

[MIT license](LICENSE) · [Code from others](THIRD_PARTY_NOTICES.md)
