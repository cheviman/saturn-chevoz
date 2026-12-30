# chevoz: a Sega Saturn emulator

chevoz is a low-level emulator: it runs the programs of the two SH-2s, the 68000 and the DSPs instruction by
instruction, over the Saturn's own chips and registers. It is for playing, and for making games: it shows what each
chip is doing, stops where you ask, and lets gdb or an AI agent drive it. Windows, Linux and macOS.

It is the emulator of [Janus](https://github.com/cheviman/saturn-fullset), the open SDK for the Saturn, and what every
Janus program is tested on. With [saturn-bios](https://github.com/cheviman/saturn-bios), an open boot ROM, it needs no BIOS from
a console.

![chevoz's gallery with three games: Diablo, Sonic 2 and Sonic Rush](docs/img/gallery.png)

| Playing | Development panels |
|---|---|
| ![Sonic 2's title screen in chevoz's window](docs/img/playing.png) | ![Sonic Rush with chevoz's machine and log panels open](docs/img/development.png) |

*The games are ports being made with Janus. chevoz comes with no game and no BIOS.*

## Get it

- **On its own:** [chevoz 0.1.0](https://github.com/cheviman/saturn-chevoz/releases/tag/v0.1.0), for Windows, Linux and
  macOS (Intel). Unpack it and open `chevoz`.
- **With Janus:** [the SDK's package](https://github.com/cheviman/saturn-fullset/releases/tag/v0.1.0) has chevoz inside,
  in the `bin` folder, with `chevoz_headless`. Its window is older than the one above.
- **From this repository:** in [Building](#building), with `chevoz_headless` and the libretro core.

You need a BIOS: [saturn-bios](https://github.com/cheviman/saturn-bios), [our own](#a-bios-of-our-own), or an image dumped from your
console. The first time it opens, chevoz asks for it and for the folder of your discs.

### A BIOS of our own

**[saturn-bios](https://github.com/cheviman/saturn-bios)** is an open boot ROM for the Saturn, with none of Sega's code in it. It
starts discs of every region, and has a menu of its own: saves, controllers, a music player and settings, in six languages.
Download [`saturn-bios.bin`](https://github.com/cheviman/saturn-bios/releases) and give it to chevoz as its BIOS.

![saturn-bios's menu in chevoz: six cubes on the water, the controllers' one raised](docs/img/saturn-bios.png)

It is new: one commercial game has been tried on it, and [its page](https://github.com/cheviman/saturn-bios#what-starts-on-it) says what
starts. **chevoz 0.1.0 takes it only in `chevoz_headless`:** its window and the libretro core say it isn't a Saturn BIOS. This
repository's code takes it in the three, and so will the next version.

## Playing

- **A gallery of your discs:** `.cue`, `.iso`, `.bin`, `.img` and `.chd`. The pictures are yours, the game's own frame,
  or downloaded when you ask for it.
- **Pads:** any gamepad, with its buttons mapped as you like, or the keyboard. Each port can be a digital pad, a 3D
  Control Pad or an Arcade Racer.
- **Eight save states** a game, and settings of its own for each game.
- **Cartridges:** backup memory, 1 MB and 4 MB of RAM, and the Action Replay.
- **RetroArch:** the build also makes a libretro core
  ([how to use it](docs/reference.md#the-libretro-core)).

## Making games

- **In the window (F12):** pause and go frame by frame, take away a VDP2 screen or the sprites, and see the VDP1's
  command list, the VDP2's cycle patterns, the video memory and the program's heaps.
- **gdb:** breakpoints, watchpoints and stepping, with the two SH-2s as threads.
- **Going back:** a step back of a frame, or of one instruction.
- **Without a window:** `chevoz_headless` runs a disc for a number of frames and writes the picture, the sound, the
  memories or a hash of every frame, for tests and continuous integration.
- **With an AI agent:** an MCP server to load a disc, run it, read memory and look at the screen:

  ```
  claude mcp add chevoz -- <path to chevoz_headless> --mcp --bios <bios file>
  ```

With Janus nothing has to be set up: `janus run --window` opens your disc here, and every new project has gdb and the
MCP server ready.

## How close it is to the console

The rule is that **the console is right**. What a real Saturn does wins over any manual and over any other emulator, and
where it was measured, the test says so. The [reference](docs/reference.md#state) has each chip, how it stands and what
checked it.

It isn't the console yet. Some of what is known to differ:

- The CD block answers its commands at a high level. `chevoz_headless` can run it on its own SH-1, with a firmware image
  you give it.
- The vertical counter goes from 0 to 262, and the console's reaches 511 in the vertical blank
  ([#170](https://github.com/cheviman/saturn-chevoz/issues/170)).
- A slanted line of the VDP1 falls on other dots than the console's
  ([#175](https://github.com/cheviman/saturn-chevoz/issues/175)).
- A program of the SCU's DSP takes no time
  ([#224](https://github.com/cheviman/saturn-chevoz/issues/224)).
- The wait settings of the cartridge's bus are not modelled
  ([#228](https://github.com/cheviman/saturn-chevoz/issues/228)).
- The CD block never answers "wait", as the console's does while the drive plays
  ([#285](https://github.com/cheviman/saturn-chevoz/issues/285)).

The rest is in the [issues](https://github.com/cheviman/saturn-chevoz/issues). If a game looks or sounds wrong, please
open one with the game, the place and a picture. Never attach a disc or a BIOS.

## Building

```
git clone --recursive https://github.com/cheviman/saturn-chevoz
cd saturn-chevoz
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build
```

On Windows, from a Visual Studio developer prompt (the Build Tools are enough), with the CMake that comes with Visual
Studio. The programs are `build/chevoz`, the window, and `build/chevoz_headless`.

Every option, the tests and how to make a package are in [the reference](docs/reference.md#building-and-testing).

## In this repository

| Folder | What |
|---|---|
| `src/` | the chips, the machine, the window (`app/`), the program without one (`headless/`) and the debugger (`debug/`) |
| `tests/` | the tests, one folder a chip, and the comparisons of whole games |
| `docs/` | [the reference](docs/reference.md) and [the debugging contract](docs/debug-contract.md) |
| `spec/`, `firmware/` | the specification of the CD block, and open firmware for the emulated machine |
| `tools/`, `cmake/` | the package, and what the build uses |
| `third_party/` | the libraries it carries, with their licences |

## Supporting it

chevoz is free and stays free. If you want to help the work go on, there is
[Patreon](https://www.patreon.com/ChevimanPorts) and [GitHub Sponsors](https://github.com/sponsors/cheviman).

## Licence and credits

GPL v2 or later ([`LICENSE`](LICENSE)). chevoz is a port of htmlsaturn, by the same author, which has code from
[EstyJS](https://github.com/kaiec/EstyJS) (the 68000), [Yabause](https://github.com/Yabause/yabause) and Mednafen. Each
part and its authors are in [`CREDITS.md`](CREDITS.md). It also uses SDL, Dear ImGui and libchdr.

chevoz is a program of its own: a game you make, and what talks to chevoz through gdb or MCP, don't take its licence.
Janus is MIT. The pictures of games in `docs/img` show their owners' work and are not under this licence.
