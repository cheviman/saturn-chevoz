<!--
	Name:         README.md
	Description:  What spec/cdblock is: the CD block firmware's behaviour, as the host and the board see it (#180)
	Version:      0.1.2
	Created:      05-12-2026
	Modified:     31-12-2026 (0.1.2: the [console] tag, #208)
	Author:       Sebastian Toyos
-->
# spec/cdblock: the CD block's firmware, as behaviour

What the CD block's firmware does, as the Saturn (the host) sees it through the CD block's registers and as the
CD block's own board sees it: the drive, the interface chip, the buffer DRAM. Our firmware for the CD block's SH-1
(#180) is written from this folder, as saturn-fullset's `sdk/` is written from its `spec/sgl`: the implementation side reads this folder,
the hardware manuals and the board's documented hardware, and never the sources cited here
([saturn-fullset's `docs/cleanroom.md`](https://github.com/cheviman/saturn-fullset/blob/main/docs/cleanroom.md)). Nothing here is code: it gives answers, register values, flags,
buffer effects, order and timing, in our words. Where the firmware is built one way and could be built another, the
spec says only what is seen from outside.

## The files

| File | What it covers |
| --- | --- |
| [`interface.md`](interface.md) | The host registers (CR1-CR4, HIRQ and its mask, the data register), the command handshake, the status byte and the periodic report, boot and the signature, commands `00` `01` `04` `06` `FF`, the codes that are rejected, and the rules every data transfer follows |
| [`play.md`](play.md) | Commands `02` `03` `05` `10` `11` `12` `20`: the TOC, sessions, the tray, play, seek, scan, subcode; the status the host sees while the disc moves, PEND, DCHG, standby, errors and retries |
| [`buffer.md`](buffer.md) | The 200-sector buffer, the 24 filters and 24 partitions, the device connection, how a sector is routed, and commands `30`-`32` `40`-`48` `50`-`56` `60`-`67`, with the sector layouts at each sector length |
| [`files.md`](files.md) | Commands `70`-`75`: the volume descriptor, directories, the file table and its window, file reads and aborts |
| [`auth.md`](auth.md) | `E0` `E1` `E2`: the disc check and the MPEG card check, the state they keep, and the MPEG commands `90`-`AF` |
| [`drive.md`](drive.md) | The link between the SH-1 and the drive: lines, frames, reports, commands, startup and the TOC read, seeks and reads, errors and retries, sector intake, timing |
| [`board.md`](board.md) | The board as the firmware uses it: memory map, buffer DRAM, the interface chip's registers, the decoder, interrupts, DMA, the other SH-1 peripherals, the startup timeline, the serial monitor, R-W subcode |
| [`native.md`](native.md) | Where the native's high-level CD block (`src/system_bus/system_bus.cpp`) differs from the firmware, item by item, for the implementation side to fix |

Each command section has the same parts: Parameters (CR1-CR4 bit fields), Answer (CR1-CR4), HIRQ, Effects, Data
transfer, Rejection and errors, Timing, Sources.

## Conventions

- Register values are hexadecimal, `0x..`; command codes are written as two hex digits (`10` is CD Play).
- CR1 to CR4 are the four 16-bit command and response registers. The status byte is CR1's high byte.
- FAD is a frame address, the position on the disc counted in sectors from 00:00:00 (the LBA plus 150).
- `//?` marks what no source settles, at the exact spot, with what is known (`CLAUDE.md`).

## Sources

Every fact carries its source in brackets:

- `[measured]`: measured by the spec side on the bench (below). The record of each measurement stays on the spec
  side.
- `[LW:<guide>]`: LysergicWarp's documentation of the CD block (saturn-fullset's `docs/research.md`, "The CD block's SH-1"): the guide
  of that name, `[LW:board]` and `[LW:overview]` for its board page and its front page. Spec side only.
- `[srg320:<file>]`: a logic analyser capture or a sheet of srg320's Saturn_hw (saturn-fullset's `docs/research.md`), taken on a
  console. Spec side only.
- `[console]`: measured on a console by the project's test programs. Where it disagrees with the
  bench, the console is right and the text says both.
- `[native]`: our emulator's code, at cheviman/saturn-fullset@1129befd. Only in `native.md` and the disagreements.

When a guide and a measurement disagree, the measurement wins, and the sentence says so.

**The bench** is a model of the CD block's board with a model drive, not a console. Its SH-1 timing leaves out
DRAM refresh and DMA bus cycles and ran 2 to 4% faster than a console where the two were compared. Its drive takes
1/15 s for a seek, reads at double speed (one sector each 1/150 s, 133,333 cycles), lands 4 frames before the frame
it is sent to, and reports once a sector period while the disc turns and every 16.6 ms otherwise. So a figure
paced by the drive (seek, startup, report rate, scan) is the model drive's, and the text says so; the firmware's
own times (command answers, its timers) are the firmware's. Every timing here is a `//?` for a console until a
console run confirms it (#208).

## What is open

The `//?` in each file say what is missing there. The larger gaps:

- **The disc check's reference data.** The disc check compares the security ring against data it carries. That
  data is not here: it is a property of real pressed discs and has to come from reading them on the console
  (`auth.md`).
- **The MPEG card.** Card code calls back into the firmware at places it expects; that interface is not
  specified, so a card's code cannot yet run on our firmware (`auth.md`).
- **Console timing**: report rate, seek and search times, landing, scan step, the FIFO's depth, boot time.
- **Multi-session discs**, the fatal drive status, and a few register bits of the interface chip (`board.md`).
