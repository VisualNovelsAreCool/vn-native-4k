# Make your own with an AI

[Back to the start](../README.md) · [Playbook for the AI](ai-playbook.md)

This is the way these seven mods were made. You don't need to be able to code. You send the right messages in the right order,
play the game, and say what you see.

- [How such a mod works](#how-such-a-mod-works)
- [Get ready](#get-ready)
- [The steps, with messages to copy](#the-steps-with-messages-to-copy)
- [When something looks wrong](#when-something-looks-wrong)
- [Start from the closest mod](#start-from-the-closest-mod)

## How such a mod works

An older game draws a small picture, for example 1280x720, and stretches it to your screen at the end. The mod changes that in
four places:

1. **It gets loaded.** The game asks Windows for a graphics file such as `d3d9.dll` or `d3d11.dll`. A file with that name next
   to the exe is loaded first. That is the mod. It passes everything on to the real one, so no game file has to change.
2. **The canvas gets bigger.** When the game asks for a 1280x720 canvas, the mod makes one of 3840x2160, and tells the game it
   is still 1280x720.
3. **The text is drawn again.** The mod finds the place where the game draws a letter and draws the same letter three times as
   big, from the same font.
4. **The art is upscaled.** There is no bigger version of the art, so it gets a good filter once and is then reused.

## Get ready

- **An AI that can run programs on your PC.** These mods were made with Claude Code. A chat window that only gives you code to
  copy is much harder.
- **An offline, single-player game you own.** Online games can ban you for this.
- **A copy of the game folder** for the AI to work in, and **a backup of your saves**. Many games keep saves in Documents or
  AppData, shared by every copy of the game.
- **A save on a normal line of story text.** Every test starts there.
- **The source of the [closest mod](#start-from-the-closest-mod)** and [`ai-playbook.md`](ai-playbook.md). Green **Code** button,
  then **Download ZIP**.

The mods here are built with [llvm-mingw](https://github.com/mstorsjo/llvm-mingw), a free compiler. The AI can set that up.

## The steps, with messages to copy

### 1. Explain the goal

```text
I want a mod for [game]. My test copy is in [folder]. The game runs at [1280x720] and my screen is [3840x2160].

Make one DLL next to the game's exe, so the game itself draws at my screen's resolution. No overlay, and no tool that
enlarges the finished picture. Draw the text again with the game's own font, so it is really sharp. Upscale the art with
FSR 1.0. Reading and skipping must stay as fast as before.

Don't change any game file. Work only in the test copy, back up my saves first and never save over them.

Read ai-playbook.md and the source in [closest mod] first. Don't build the mod yet. Tell me the engine, 32 or 64 bit, which
graphics DLL the game uses, and what you think is possible.
```

Say "drawn at 4K", not "upscaled". Those are two different jobs, and the AI will do the one you name.

### 2. Let it look

```text
Build a probe first: a DLL that changes nothing and only logs. I want to know which canvas sizes the game creates, how each
letter gets to the graphics card, and what the last step to the screen is. Then run the game, read the log and explain it.
```

This decides everything after it. Examples from these mods:

| Game | What the probe found | So the mod |
|---|---|---|
| Rance IX | everything is drawn on one canvas, then stretched once | could replace that one stretch first |
| Muramasa | the message window has its own 512x512 canvas | has to enlarge every canvas, not only the big one |
| Rewrite+ | every letter is its own small picture | can swap letters one by one |
| The Shell | letters are collected on shared 512x512 sheets | keeps a big copy of each sheet |

### 3. Get one visible change

```text
Now replace only the last step to the screen with an FSR 1.0 filter, and add a key that switches between the original look and
the mod. Nothing else yet.
```

If this works, the game accepts the mod. The compare key is useful until the very end.

### 4. Enlarge the canvas

```text
Now create the game's canvases at my screen's size and keep telling the game the old sizes. Check the title screen, story
text, menus, and saving and loading. Mouse clicks must still land in the right place.
```

Edges and 3D scenes get sharp here. Text is still soft.

### 5. Draw the text again

```text
Now the text. First list every way this game draws text, and tell me which words are real text and which are painted into
pictures. Then hook the function that makes one letter, draw the same letter at the bigger size, and use that one. Keep the
spacing, line breaks, outline, shadow and colours exactly as they were.
```

This is the hard part, so expect a few rounds. Painted words, such as logos and some buttons, can only be upscaled.

### 6. Make it fast

```text
Skipping text must be as fast as without the mod. Measure the slowest frame. Keep finished letters in memory, and prepare new
ones in the background.
```

In Rance IX the slowest frame went from about 1 second to about 10 milliseconds this way.

### 7. Play it properly

Look at the title, story text, backlog, menus, choices, saving and loading, skipping, full screen and window. Do it after every
change, because fixing one screen can break another.

### 8. Extras and wrapping up

```text
Add a key to turn the messages on and off, and skip the logos at the start. Then write down what you learned about this engine
in a file, so I can give it to you for the next game.
```

That last file saves the most time. The first mod took over three hours, a later one less than one.

## When something looks wrong

Say **where** you are, **what** you see and **what you did just before**. "In the backlog, the shadow behind the text is missing"
helps. "The text is broken" doesn't. These are problems that really came up:

| You see | Likely reason to give the AI |
|---|---|
| The picture sits in a corner, or is much too big | the game found out the real size, so something was scaled twice |
| Only some of the text is sharp | another canvas or another way of drawing text was missed |
| The last few words stay soft | they may be painted into a picture |
| Letters or pictures disappear | the mod takes a picture for a letter |
| Some pictures turn black | the filter throws away colour where the picture is marked as see-through |
| Save pictures look wrong | a big canvas was copied into a small one without resizing |
| The movie fills only a corner | the movie player needs the real window size |
| Clicks land in the wrong place | the mouse position isn't scaled back |
| Short hangs while reading | letters or art are made at the moment they are needed |

If the same bug keeps coming back:

```text
Don't guess again. Make the mod log everything it sees on this screen, why it skips it, and save the unknown pictures as files.
I'll go there once, then you read the log.
```

## Start from the closest mod

| Engine | Graphics | Mod | How it gets sharp letters |
|---|---|---|---|
| AliceSoft System 4 | Direct3D 9 | [Rance IX](../mods/rance-ix/) | asks the game's own letter function for a bigger one |
| AliceSoft System 4, newer | Direct3D 11 | [Rance X](../mods/rance-x/) | same, and repeats every copy between pictures in big |
| Nitroplus | Direct3D 11 | [Muramasa](../mods/muramasa/) | asks Windows for the same letter in big |
| Siglus | Direct3D 9 | [Rewrite+](../mods/rewrite-plus/) | calls the game's letter function a second time, with a bigger font |
| Artemis | Direct3D 11 | [The Shell](../mods/the-shell/), [Hentai Prison](../mods/hentai-prison/) | has the game's font library draw it again in big |
| Unity | any | [BLACK SHEEP TOWN](../mods/black-sheep-town/) | asks Unity for a bigger font size, text only |

[VNDB](https://vndb.org) lists the engine of many games. If yours isn't here, take a mod with the same graphics. Some games are
much harder, for example when the exe is packed.

**Before you share your mod:** include only your own files, never game files, saves or translations. Have the AI search the zip
and the DLL for your name, email and folder paths, and say what you tested.
