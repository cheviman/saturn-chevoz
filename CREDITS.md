# Third-party credits and licenses

HTMLSATURN is distributed under the **GPL v2 or later** (see LICENSE), because it incorporates
and/or ports the following GPL components.

## EstyJS — Motorola 68000 CPU core

- File: `vendor/estyjs-processor.js`
- Use: core of the Saturn's 68EC000 sound coprocessor (wrapped by `m68k.js`).
- Original author (2013-2024): Darren Coles
- Maintainer (since 2024): Kai Eckert
- Repo: https://github.com/kaiec/EstyJS
- License: GNU GPL v2 or later (UAE/WinUAE lineage).
- **HTMLSATURN's modifications** (marked in the file):
  - Interrupts are delivered at the level returned by `mfp.doInterrupts()` (the original delivered
    them fixed at level 6). The Saturn's sound driver uses level 2 (Timer B via SCILV1).
  - `exII()`: the 68EC000 is a 68000 and does NOT have the "full extension index" (that is
    68020+). The original aborted with `Fatal(SAEE_CPU_68020_Required, ...)`, a constant that
    isn't even defined in the core, so it blew up with a ReferenceError. It now always decodes as
    a brief extension.
  - `getRegs()`: a new read-only accessor to the register bank (`regs`). The original core only
    exposed `setSnapshotRegs()` (write) and kept `regs` locked inside the closure, so it was
    impossible to observe the 68000's state from outside: neither to debug the BIOS's sound driver
    nor to write tests for the core (see `m68k.test.mjs`). It doesn't change any execution logic.
  - `setRowCycles(n)`: a new method to set `frameRowCycles`, the size of the block `runCode()`
    executes. The original had it hard-wired at 512, which is one scanline of the Atari ST (the
    machine EstyJs emulates). The Saturn's 68EC000 has no scanlines: its clock hangs off the audio
    crystal (11.2896 MHz) and has to mesh with the SH-2, so we need blocks of exactly N cycles. It
    doesn't change the logic of `runCode()`: the `tot_cycles` carry the core already had means the
    leftover from the last instruction is neither lost nor duplicated even if N changes between
    calls.

## Yabause — ports of several chips

- Repo: https://github.com/Yabause/yabause
- License: GNU GPL v2 or later.
- Authors: (c) 2004 Stephane Dallongeville, (c) 2004-2007 Theo Berkau,
  (c) 2006 Guillaume Duhamel, (c) 2012 Chris Lord, and contributors.
- HTMLSATURN files with code ported from Yabause:
  - `scsp.js` — the SCSP's audio engine: synthesis core of the 32 slots (phase/pitch, EG
    envelope, 8/16-bit PCM reading, key-on/off, TL, panning and stereo mixing). Port of the
    "classic" engine (`slot_t`) from `scsp.c`.
  - `vdp1.js` — sprite/polygon renderer: color formats, Gouraud, clipping, half-transparency,
    mesh, end codes and affine texture mapping. Ported from `vdp1.c` / `vidsoft.c`.
  - `vdp2.js` — background renderer: NBG0-3 (tiles and bitmap), priorities, scroll, backdrop and
    rotated RBG0 (parameter and coefficient tables). Ported from `vdp2.c` / `vidsoft.c` /
    `vidshared.c`.
  - `cd.js` — disc image reader: offsets of the Saturn CD-ROM header (`Cs2GetIP` from `cs2.c`)
    and cue/bin parsing (`LoadBinCue` from `cdbase.c`).
  - `scu.js` — the SCU's DSP: instruction set and control registers, ported from `scudsp.c`.

## Mednafen / Beetle Saturn — reference and ports of the SMPC, CD block and SCU

- Repo: https://mednafen.github.io/ — libretro port:
  https://github.com/libretro/beetle-saturn-libretro
- License: GNU GPL v2.
- Authors: Mednafen Team (Ryphecha and contributors).
- HTMLSATURN files with code/layout ported from Mednafen:
  - `bus.js` — SMPC: the INTBACK's two-phase handshake, the exact layout of the status block, RTC
    (date/time in BCD) and the SETTIME command (from `smpc.c`).
  - `bus.js` — CD block: command codes and their dispatch, drive states, HIRQ flags, the 200
    sector buffers, the 24 partitions and the filter chain (conditions and true/false
    connections), the TOC format, the transfer to the host (DTR) and disc authentication (from
    `cdb.cpp`).
  - `bus.js` — SCU: interrupt table (bits/levels/vectors) and the 3 DMA channels (from
    `scu.inc`).
  - `scsp.js` — SCSP: timers, interrupts (SCIPD/SCIEB/SCILV, MCIPD/MCIEB) and the IRQ level
    delivered to the 68k, plus the effects DSP (from `scsp.inc` / `scsp.h`).
- chevoz file taken from Mednafen's idea (#205):
  - `src/sh2/sh2.cpp` — the DIVU's result after an overflow: three non-restoring steps on the
    64-bit dividend (`DIVU64_Partial` in `ss/sh7095.inc`), written anew and checked against the
    console's run of `sdk/tests/sh2_divu` (08-12-2026). The overflow test is not Mednafen's.

## Dexie.js — IndexedDB wrapper

- File: `dexie.min.js`
- Use: persistence of the BIOS and the backup RAM (memory card) in the browser.
- Repo: https://github.com/dexie/Dexie.js
- License: Apache-2.0 (GPL-compatible).

## SDL3, Dear ImGui and the fonts of `chevoz`'s window (#88)

Not GPL: each keeps its own licence, all of them compatible with distribution inside a GPL program.

- **SDL3** (submodule `third_party/SDL`, `release-3.4.20`): window, audio, gamepads, file dialogs and SDL_GPU.
  https://github.com/libsdl-org/SDL, zlib licence. **Altered** (zlib's third condition): chevoz's build applies one
  patch, `third_party/patches/SDL/0001-d3d12-warp-adapter.patch` (#293), so SDL_GPU's Direct3D 12 backend takes
  Windows' software adapter (WARP) when chevoz asks and doesn't read through NULL on a lost device. The patch goes on
  a copy of `src/gpu/d3d12/SDL_gpu_d3d12.c` in the build folder, which the build compiles in place of the
  submodule's (#294); the copy's patched lines say so.
- **Dear ImGui** (submodule `third_party/imgui`, `v1.93.1-docking`): every menu and panel, with its SDL3 and
  SDL_GPU backends. https://github.com/ocornut/imgui, MIT licence. Altered: chevoz's build applies
  `third_party/patches/imgui/0001-sdlgpu3-lost-device.patch` (#293), so the SDL_GPU backend draws nothing instead of
  writing through NULL on a lost device. The patch goes on a copy of `backends/imgui_impl_sdlgpu3.cpp` in the build
  folder, which the build compiles in place of the submodule's (#294); the copy's patched lines say so.
- **Font Awesome Free 7.3.1** (`third_party/fonts/fontawesome`, `fa-solid-900.otf` and `fa-regular-400.otf`): the
  interface's icons. https://fontawesome.com, Fonticons, Inc.: fonts SIL OFL 1.1, icons CC BY 4.0 (`LICENSE.txt`).
- **Inter 4.1** (`third_party/fonts/inter`, Regular and SemiBold): the interface's text. https://rsms.me/inter,
  Rasmus Andersson, SIL OFL 1.1 (`LICENSE.txt`).
- **JetBrains Mono 2.304** (`third_party/fonts/jetbrains-mono`, Regular): numbers and addresses.
  https://github.com/JetBrains/JetBrainsMono, SIL OFL 1.1 (`OFL.txt`).
- **stb_image v2.27** (the SDK's copy, `tools/third_party/stb/stb_image.h`, built by `src/app/stb_image.c` with PNG
  and JPEG): the gallery's pictures (#90). https://github.com/nothings/stb, Sean Barrett, public domain or MIT.
- **curl** is not part of chevoz: the gallery runs the one on the system's PATH, and only when the user asks it to
  find covers (#90). The covers come from libretro-thumbnails and the Redump names from libretro-database's DAT,
  fetched by the user; chevoz ships no box art.

## libchdr — CHD disc images (#89)

Not GPL: BSD-3, compatible with distribution inside a GPL program, as are the codecs it carries.

- **libchdr** (submodule `third_party/libchdr`, tag `v0.3.0`, commit `93d8c23`): reads MAME's CHD images, every
  hunk's CRC checked, for `chevoz_headless` and `chevoz` through the one disc loader (`src/machine/chd_disc.cpp`).
  https://github.com/rtissera/libchdr, BSD-3-Clause (Romain Tisserand; its CHD code from MAME, Aaron Giles).
- Its codecs, built from the submodule's `deps/` and `include/`, not from the system:
  - **LZMA SDK 25.01** (Igor Pavlov): public domain.
  - **miniz 3.1.1** (deflate, in place of zlib): MIT.
  - **dr_flac** (David Reid, in `include/dr_libs`): public domain or MIT-0.
  - **zstd 1.5.7** (Meta): BSD (dual BSD / GPLv2).
  - The copies of miniz and zstd in libchdr's `deps/` carry no licence file: theirs, from each one's upstream tag,
    are in `third_party/licenses/libchdr/deps/` (cheviman/saturn-fullset#877), and the package ships them.

## Sega-Saturn-CDB-Emulator — the CD block's SH-1 board (#178)

Not GPL: BSD-3, compatible with distribution inside a GPL program.

- **Sega-Saturn-CDB-Emulator** (a vendored copy in `third_party/cdblock`, commit `303de90`): the CD block's board,
  the SH7034 with its on-chip modules, the interface chip, the buffer DRAM, the MPEG card, the drive link and a
  disc drive. https://github.com/LysergicWarp/Sega-Saturn-CDB-Emulator, BSD-3-Clause (LysergicWarp). Its instruction
  handlers derive from MAME's SH core, BSD-3 (David Haywood; Juergen Buchmueller, R. Belmont): its
  `MAME-NOTICE.txt`. Its `LICENSE`, `CREDITS.md` and `MAME-NOTICE.txt` are kept beside it; `VENDORED.md` says what
  was copied, what was left out and the one local change. Not linked into chevoz yet (#179).

## libretro API header (#93)

Not GPL: MIT, compatible with distribution inside a GPL program.

- **libretro.h** (`third_party/libretro`): the API between `chevoz_libretro` and a libretro frontend. From
  https://github.com/libretro/libretro-common, `include/libretro.h` at commit
  `0dba3604873f41c37cd166dfb700a335743cc343`, unchanged. MIT, Copyright (C) 2010-2024 The RetroArch team: the notice
  in the header, copied to `third_party/libretro/LICENSE`. Nothing of RetroArch is used.

## saturn-fullset — the disc image builder, the DSP disassembler and the build's stamp (#300)

- Files: `third_party/saturn-fullset/` (satdisc's image builder and `satdisc`, satdsp's disassembler,
  `sources_stamp.cmake`, saturn-fullset's copy of `stb_image.h`, two SDK test files and its PNG reader), with
  `SOURCE.txt` naming the commit they came from.
- Use: a disc folder boots as the image satdisc writes from it; the SCU DSP's program in the headless's dumps;
  `chevoz_headless.sources`; the window's gallery pictures; `tests/vdp1/draw_time.cpp` and
  `tests/compare/frame_png.py`.
- Author: Sebastian Toyos. Repo: https://github.com/cheviman/saturn-fullset
- License: MIT (`third_party/saturn-fullset/LICENSE`); `stb_image.h` is public domain or MIT (Sean Barrett).
- Byte for byte, never changed here: `tools/fullset_copies.py` takes them from a saturn-fullset tree and checks them
  against it.

## What is NOT distributed

The Sega Saturn **BIOS** and the **games' disc images** are the property of their respective owners
and **are not part of this repository** (see `.gitignore`). Everyone must use their own.
