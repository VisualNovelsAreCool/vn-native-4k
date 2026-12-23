# vn-native-4k

Small drop-in mods that run old visual novels at your screen's real resolution. Text is drawn again by the game's own
font, so it is truly sharp. Art is upscaled with AMD FSR 1.0. One file per game, no game file is changed.

![Original and mod](mods/rance-x/pictures/title.png)

| Game | Made for | Sharp | Download |
|---|---|---|---|
| [Rance X](mods/rance-x/) | `Rance10.exe`, English-patched version | picture, text, art | `RanceX4K.zip` |
| [Rance IX](mods/rance-ix/) | `Rance9.exe`, English version | picture, text, art | `RanceUpscale.zip` |
| [Full Metal Daemon Muramasa](mods/muramasa/) | `muramasa_en_GOG.exe`, GOG, English, 1.04 | picture, text, art | `MuramasaUpscale.zip` |
| [Hentai Prison](mods/hentai-prison/) | `HENPRI.exe`, English version | picture, text, art | `HenpriUpscale.zip` |
| [The Shell Part I: Inferno](mods/the-shell/) | `TheShell.exe`, GOG | picture, text, art | `ShellUpscale.zip` |
| [Rewrite+](mods/rewrite-plus/) | `SiglusEngine_SteamEN.exe`, Steam with the Salvation Project patch | picture, text, art | `RewriteUpscale.zip` |
| [BLACK SHEEP TOWN](mods/black-sheep-town/) | `Bst.exe`, Steam | text only | `BstText.zip` |

Some of these games are for adults (18+). This project contains no game files, no translations and no explicit pictures.
You need your own copy of the game.

## How to use

1. Download the zip for your game from **Releases**.
2. Copy the DLL next to the game's exe.
3. Start the game. The page of each game lists the keys, settings and limits.

To remove a mod, delete the DLL and the files with the mod's name.

## Good to know

- Tested on one PC only (Windows 11, 3840x2160, RTX 3080). Other screens should work, but are not tested.
- The mods check the game's code first. With a different version, sharp text should turn itself off instead of crashing.
- Pictures and words painted into pictures can only be upscaled. No filter can add detail that was never there.
- Antivirus programs can warn about unknown DLLs that a game loads. The full source is here, and `CHECKSUMS.txt` has the
  SHA-256 of every download.
- General tools such as [Magpie](https://github.com/Blinue/Magpie) work with any game, but they enlarge the finished picture,
  so text stays an enlargement.

## How it was made

The mods were written with Claude (AI) and tried out in the games by a person.

## License

MIT, see [`LICENSE`](LICENSE). Code from others: [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
