<!--
	Name:         interface.md
	Description:  The host interface: registers, handshake, status report, boot, commands 00 01 04 06 FF (#180)
	Version:      0.1.1
	Created:      05-12-2026
	Modified:     31-12-2026 (0.1.1: the conformance suite on the bench, #208)
	Author:       Sebastian Toyos
-->
# CD block: the host interface

What the Saturn's SH-2 (the host) sees of the CD block: its registers, the command handshake, the
status report, boot, the commands 00, 01, 04, 06 and FF, the rejected codes, and data transfers in
general. The other commands are in their own areas; this one gives the rules they share.

Timings marked `[measured]` are the bench's ([README](README.md), "Sources"): cycles of the CD block's 20 MHz
clock (1 cycle = 50 ns). Where a figure is paced by the drive, the text says so: those are the model drive's.

## 1. Registers

The host reaches the CD block through a 16-bit interface on the A-bus. Only these registers matter
to the firmware's protocol.

| Register | Host address | Direction | Use |
| --- | --- | --- | --- |
| Data transfer (DTR) | `0x25818000` (also reached at `0x25898000`) | read or write | Bulk data of a transfer ([7](#7-data-transfers)) |
| HIRQ (HIRQREQ) | `0x25890008` | read; write clears | Event flags the firmware sets ([3](#3-hirq)) |
| HIRQ mask | `0x2589000c` | read, write | Which HIRQ bits interrupt the host ([3](#3-hirq)) |
| CR1..CR4 | `0x25890018`, `0x2589001c`, `0x25890020`, `0x25890024` | write: command; read: answer | Four 16-bit words each way |

- Write and read are separate: what the host writes to CR1..CR4 is the command and is not what it
  reads back. The host reads only the firmware's last answer or status report there.
  [LW:board] [measured: two commands written back to back are answered with the second's own
  answer, never with the words written]
- The interface decodes only some address lines, so the DTR addresses above are the same
  register. [LW:host-commands]
- The bus is 16 bits wide. A 32-bit host access is two 16-bit accesses, high word first. //? The
  firmware cannot see the difference: it moves 16-bit words through the interface either way.
  [LW:board]
- Before the firmware has started (after a CD block reset), the registers read as the interface
  chip leaves them. The bench reads CR1..CR4 = 0 and HIRQ = 0. //? A console's values in that
  window are the interface chip's, not the firmware's.

## 2. Sending a command

1. The host clears CMOK in HIRQ (writes HIRQ with bit 0 at 0 and the bits it wants to keep at 1).
   If it will wait for another flag the command raises (DRDY, EHST, ESEL...), it clears that flag
   in the same write: the firmware only ever sets HIRQ bits, so a flag left from an earlier event
   would end the wait at once.
2. It writes CR1, CR2, CR3, then CR4. Writing CR4 is what hands the command over; CR1..CR3 alone
   do nothing.
3. It waits for CMOK.
4. It reads CR1..CR4. Reading CR4 marks the answer as read ([4.3](#43-the-periodic-report)).

The firmware takes the command words once, when it starts handling the command: it first clears
the interface's "command written" flag, then reads CR4, CR3, CR2 and CR1. It writes its four answer
words to CR1..CR4 and then sets CMOK. [LW:host-commands] [measured]

A command written before CMOK: [measured, bench, first command 01, second 31, written N
cycles after the first]

| When the second command is written | What the host gets |
| --- | --- |
| Before the firmware has read the first (up to ~52 cycles after the first, from idle) | Only the second command runs. One CMOK, the second's answer. The first is lost |
| In the short window after the firmware cleared the command flag and before it read the words (~57 cycles) | The firmware reads the second command's words, answers it, and then takes the flag the second write raised: the second command runs twice, two CMOKs |
| After the firmware has read the first (from ~77 cycles on) | Both run, in order. The first's answer sets CMOK, then the second's answer replaces it in CR1..CR4 and sets CMOK again |

So a host that does not wait for CMOK can lose a command, run one twice, or read the wrong answer.
A new firmware must still behave this way at the interface: one command latch, read once per
command interrupt, the next interrupt taken after the current answer. //? The window boundaries
are the bench's; they depend on how fast the firmware reaches its reads.

Time to CMOK, from an idle firmware [measured, bench]:

| Command | Cycles from the CR4 write to CMOK |
| --- | --- |
| FF | 136..144 |
| Any command while a disc check (E0) or card request runs: rejected | 155 |
| 01 | 177 |
| 00 | 180..192 |
| 06 with nothing open | 207 |
| 07, 80, E3, 90 and other rejected codes | 212..223 (363..374 when sent right after an earlier CMOK) |
| 04 | 212..219 |
| 06 ending a transfer | 223..254 |
| Data command answered WAIT | 232..248 |
| 02, 20 accepted | 191..251 |
| 64 accepted | 331 |
| 61, 63 accepted | 368 |

- After CMOK the firmware still needs about 157 cycles to finish the command before it is idle
  again (about 820 for 04 without its reset bit, about 16,000 for 04 with it). A command sent in
  that time is taken as soon as the firmware can, and its CMOK comes later by that much: the
  rejected codes above took 363..374 cycles when sent right after the previous CMOK. [measured]
- An accepted data command keeps the firmware busy longer, arming the transfer: a second 02 sent
  as soon as the first was answered got its CMOK in 485 cycles, 232 once 2,000 cycles had passed.
  [measured]
- Commands that need more work (drive, buffer, transfer) answer first and finish later; the later
  events show in HIRQ and in the status report.

## 3. HIRQ

The firmware only sets HIRQ bits, by OR. The host clears a bit by writing 0 to it; a 1 written
leaves the bit as it is. [LW:references] [LW:host-commands]

| Bit | Name | The firmware sets it |
| --- | --- | --- |
| 0 | CMOK | After every answer to a command, once CR1..CR4 hold it. Also in the boot value |
| 1 | DRDY | When a data transfer is ready: the data are armed at the data register, or a sector transfer found nothing to move. Never cleared by the firmware ([7](#7-data-transfers)) |
| 2 | CSCT | For every sector the drive delivers into the buffer |
| 3 | BFUL | When the buffer is full (200 sectors) |
| 4 | PEND | When a play range ends and the drive pauses |
| 5 | DCHG | When the disc is gone: the tray opens (by the button or 05), or the drive reports a stop with the disc lost. Also in the boot value |
| 6 | ESEL | When a selector setting ends (filter, partition and connection commands), when 60 (set sector length) is taken, and in the 04 reset value. Also in the boot value |
| 7 | EHST | When a sector transfer with the host ends (after 06 for 61, 63, 64), after 62, and for a put that found too few free slots. Not after 02, 20 or 73. Also in the boot and 04 reset values |
| 8 | ECPY | When a copy or move (65, 66) ends. Also in the boot and 04 reset values |
| 9 | EFLS | When a file system request ends, when a disc check (E0 subcode 0) ends, and when the disc state is set up again (after the tray opens). Also in the boot and 04 reset values |
| 10 | SCDQ | At every status report ([4.3](#43-the-periodic-report)), whether or not CR1..CR4 were updated |
| 11 | MPED | When an MPEG card request (E0 subcode 1, E2) ends, and when 93 turns the card on or off. Also in the boot and 04 reset values |
| 12 | MPCM | MPEG card events ([extensions area]) |
| 13 | MPST | MPEG card interrupt flags under their mask ([extensions area]) |
| 14, 15 | - | Never set |

Group values:

- Boot: `0x0be1` (CMOK DCHG ESEL EHST ECPY EFLS MPED), written once, just before the signature.
  [LW:structure] [measured]
- 04 with its reset bit: `0x0bc1` (the same without DCHG), written about 15,500 cycles after
  04's CMOK. [LW:host-commands] [measured: 15,527 cycles]

HIRQ mask: the firmware never reads or writes it. It belongs to the interface chip's host side: a
HIRQ bit set while its mask bit is set raises the host's CD interrupt. //? Its reset value and
whether a mask write can itself raise the interrupt are the interface chip's, not settled by any
source here.

## 4. The status byte and the report

### 4.1 CR1's high byte

| Value | Meaning |
| --- | --- |
| `0xff` | REJECT. The command was not taken: unknown code, a field out of range, or any command but 05 while a disc check or card request runs |
| bit 7 (`0x80`) | WAIT. The command cannot run now and was not carried out. The host sends it again later |
| bit 6 (`0x40`) | Data transfer request. The answer opened a transfer ([7](#7-data-transfers)) |
| bit 5 (`0x20`) | Periodic. Set in the reports the firmware writes on its own; never in an answer to a command |
| bit 4 | 0: the drive status fits in bits 3..0 |
| bits 3..0 | Drive status |

Drive status codes [LW:drive] [LW:references]:

| Code | Name | When the firmware reports it |
| --- | --- | --- |
| 0 | BUSY | After reset until the drive's first report; while a drive request (04, 05, 10, 11, 12) has not been sent and answered by the drive; while the TOC is read; while the drive looks for a disc after the tray closes |
| 1 | PAUSE | Paused on a position, also after the TOC read and the first seek |
| 2 | STANDBY | Stopped: 11 with position 0, or the standby time ran out |
| 3 | PLAY | Playing or reading |
| 4 | SEEK | Moving to a position |
| 5 | SCAN | Scanning |
| 6 | OPEN | Tray open |
| 7 | NODISC | Tray closed, no disc |
| 8 | RETRY | No drive state of this firmware reports it [LW:drive]. //? Kept from Sega's format |
| 9 | ERROR | Read error |
| 10 | FATAL | Drive error |

- A drive request is answered with status 0 at once. The status changes only once the drive
  has taken the command and reported back: in the bench, 0 for one report, then the new
  state from the next one. [measured]
- An answer with WAIT or REJECT carries the cached report in CR1's low byte..CR4
  ([4.2](#42-the-report)); see [6.3](#63-rejection-and-wait) for the exceptions.

### 4.2 The report

The normal answer (00, the drive requests, most buffer requests, WAIT and REJECT) and the periodic
report carry the same eight bytes. [LW:drive] [measured]

| Word | High byte | Low byte |
| --- | --- | --- |
| CR1 | Status byte | Repeat count and flags |
| CR2 | Control/ADR of the current position | Track (binary: track 12 reads `0x0c`; `0xaa` for the lead-out) [measured] |
| CR3 | Index | Frame address (FAD) bits 23..16 |
| CR4 | FAD bits 15..8 | FAD bits 7..0 |

- The repeat count is in bits 3..0 of CR1's low byte. Bit 7 of that byte read 1 while a data read
  was marked, with the FAD then the last sector delivered. The pause at the end of a data play and a
  pause by 11 during one keep it; a seek to another position cleared it. [measured: `2180 4101 0100
  00d2` paused after a play of frames 200..209, `2100 4101 0100 02bc` after a seek to 700] //? What
  the other bits of that byte carry.
- The position comes from the drive's last report, or while the drive seeks, from the target:
  during an 11 seek to frame 20000 the report showed FAD `0x004e20` from the first report on.
  [measured]
- With no position known all six position bytes are `0xff`: before the drive's first report
  (`00ff ffff ffff ffff`), stopped (`02ff ...`), tray open (`06ff ...`), no disc (`07ff ...`), and
  while a disc check or card request runs. [measured]
- While a disc check (E0) or card request (E0 subcode 1, E2) runs, the cached report is `00ff ffff
  ffff ffff` and the periodic one `20ff ffff ffff ffff`. [LW:drive] [measured]

### 4.3 The periodic report

- The firmware writes a report to CR1..CR4 after every report it takes from the drive, with bit 5
  set in the status byte, then sets SCDQ. [LW:drive] [measured]
- It is driven by the drive, not by a timer of the firmware: one report per link frame. In the
  bench that is every 133,333 cycles (6.667 ms, one sector at double speed) with a disc in,
  playing, seeking, paused or stopped, and every 332,520 cycles (16.626 ms) with the tray open,
  while the drive looks for a disc and with no disc. [measured] At single speed the drive would
  report each 1/75 s. //? The board's drive follows a real drive only with the tray open (a JVC
  unit); with a disc turning a real drive's frame rate is not measured.
- The report goes to CR1..CR4 only once the host has read CR4 of the previous answer or report.
  Until then CR1..CR4 keep the answer unread, but SCDQ is still set at every report. [LW:drive]
  [measured: an 00 answer kept for four reports with CR4 unread, replaced at the first report
  after the CR4 read]
- The answer to a command is written whatever the host has read.
- The periodic report never carries the data transfer bit, also while a transfer is open.
  [measured: `26ff ...` with a TOC transfer open]

## 5. Boot

- After a CD block reset the firmware checks its RAM and the interface, sums its program and tests
  for an MPEG card, then starts. [LW:structure]
- It then sets HIRQ to `0x0be1` and writes the signature: CR1 `0x0043`, CR2 `0x4442`, CR3 `0x4c4f`,
  CR4 `0x434b`, the bytes NUL `CDBLOCK`. HIRQ comes first, the four words a few cycles later.
  [LW:structure] [measured]
- Time from reset [measured, bench, with and without a disc, no MPEG card]: HIRQ `0x0be1` at
  8,661,621 cycles, CR1..CR3 at 8,661,633, CR4 a few cycles later: about 8,661,650 cycles,
  433.1 ms. Most of it is the startup checks. //? A console's time differs by the bench's
  2..4% and the unmodelled refresh; the card test waits on the card, so a console with a card may
  differ more.
- From then on commands are taken. A command written before the signature is never answered: the
  CMOK seen then is the boot value's, and CR1..CR4 hold the signature. [measured]
- The signature stays in CR1..CR4 until the host has read CR4: drive reports meanwhile set SCDQ but
  do not overwrite it. The first report after the host read CR4 replaces it. [measured: signature
  kept through 30 reports, 196 ms; replaced at the next report after the CR4 read]
- Before the drive's first report every answer has status 0 and `0xff` position bytes: 00 answers
  `00ff ffff ffff ffff`, 02 and 03 answer WAIT. [measured]
- The disc is then found by the drive: with a disc, the firmware reads the TOC (status 0),
  seeks to the first data frame and pauses (status 1). In the bench, after a tray closed on
  a disc: `20ff ffff ffff ffff` until 50 ms, `2000 4101 0100 0096` (busy, with a position) until
  136.6 ms, then `2100 4101 0100 0096`. With the tray open the status is 6 from the drive's first
  report; with the tray closed on no disc it is 0 while the drive searches (3.26 s in the board
  model, after a JVC drive) and then 7. [LW:drive] [measured]

## 6. Commands

### 6.1 The general rules

- The command code is CR1's high byte.
- Accepted codes [LW:host-commands]: `00..06`, `10..12`, `20`, `30..32`, `40..48`, `50..56`,
  `60..67`, `70..75`, `E0..E2`, `FF`. `90..9F` and `A0..AF` are MPEG commands, rejected unless an
  MPEG card is present and its code loaded (only 93 needs the card present alone).
- Every other code is rejected: `07..0F`, `13..1F`, `21..2F`, `33..3F`, `49..4F`, `57..5F`,
  `68..6F`, `76..7F`, `80..8F`, `B0..DF`, `E3..FE`. [measured: 07, 08, 0F, 13, 1F, 21, 2F, 33, 3F,
  49, 4F, 57, 5F, 68, 6F, 76, 7F, 80, 8F, 90, 9F, A0, AF (no card), B0, BF, C0, D0, DF, E3, EF, F0,
  FE all answered REJECT]
- An accepted code with a field out of range is rejected the same way, for example 12 with a
  direction of 2 or more, 60 with a length from 4 to `fe`, 20 with a type of 2 or more, a filter
  or partition number of 24 or more, 10 with a frame position and a track position, E2 with no
  card loaded. [measured]

### 6.2 Refused while something runs

| While | Commands | Answer |
| --- | --- | --- |
| A disc check (E0 subcode 0) or an MPEG card request (E0 subcode 1, E2) runs | Every command but 05, including 00, 01, 06, E1 and FF | REJECT, `ffff ffff ffff ffff`, CMOK in 155 cycles [measured] |
| The same | 05 | Taken: answer `00ff ffff ffff ffff`, the tray opens, the check ends (result 0), DCHG and EFLS [measured] |
| A data transfer is open (from an answer with bit 6 until 06) | 02, 20, 61, 63, 64, 73 | WAIT: `0x80` OR the drive status, then the cached report. Nothing is done [LW:host-commands] [measured] |
| The same | Everything else, 62 included | Runs normally. [measured: 00, 01, 03, 10, 11, 31, 50, 51, 60 and 62 all ran during an open 61] |

Those are the only states that refuse commands as a class. Other WAIT answers are per command
(02 and 03 before the drive's first report, 61..64 whose request cannot be served yet, buffer
requests not yet taken, file system commands while a request runs) and are in their areas.

### 6.3 Rejection and WAIT

- REJECT: CR1's high byte is `0xff`; CR1's low byte..CR4 are the cached report, as 00 would
  answer it: `ff00 4101 0100 0096` paused at frame 150, `ffff ffff ffff ffff` before the first
  report or while a check runs. [LW:host-commands] [measured]
- WAIT: CR1's high byte is `0x80` OR the drive status; the rest is the cached report.
  [measured: `8180 4101 0100 00a0` for 02 during an open transfer, `80ff ffff ffff ffff` for 02 before
  the first report]
- Neither changes anything else, sets anything but CMOK, or starts anything.

### 0x00 Get CD Status

**Parameters.** CR1 low byte, CR2..CR4: ignored. [measured: `0000 1234 5678 9abc` answered as
`0000 0000 0000 0000`]

**Answer.** The cached report ([4.2](#42-the-report)), status byte without bit 5. The cached report
is the last report built from the drive, the same eight bytes the periodic report shows, with
status 0 while a drive request waits for the drive.

| State | Answer [measured] |
| --- | --- |
| Before the drive's first report | `00ff ffff ffff ffff` |
| Paused at frame 150 (data track 1, index 1) | `0100 4101 0100 0096` |
| After 10, before the drive has started | `0000 4101 0100 0096` |
| Seeking toward frame 20000 | `0400 4101 0100 4e20` |
| Stopped (11 with 0) | `02ff ffff ffff ffff` |
| Tray open | `06ff ffff ffff ffff` |
| Tray closed, no disc | `07ff ffff ffff ffff` |
| During a disc check | Rejected, `ffff ffff ffff ffff` |
| A transfer open, paused after a read | `0180 4101 0100 00a0`: no transfer bit |

**HIRQ.** CMOK only.

**Effects.** None.

**Data transfer.** None.

**Rejection and errors.** Rejected only while a disc check or card request runs.

**Timing.** 180..192 cycles to CMOK from idle [measured].

**Sources.** [LW:host-commands] [LW:drive] [measured]

### 0x01 Get Hardware Info

**Parameters.** Ignored.

**Answer.**

| Word | High byte | Low byte |
| --- | --- | --- |
| CR1 | Status byte (drive status rule of 4.1, no cached position) | 0 |
| CR2 | Hardware flag: bit 1 MPEG card present, bit 7 a RAM or interface check failed at startup | CD block version: 1 for this firmware |
| CR3 | 0 (left 0 unless loaded code sets it) | MPEG version: 0 until a card's code is loaded, then that code's version byte |
| CR4 | Drive information: `0xff` until the drive's first lead-in report, then byte 7 of the last lead-in report | CD block revision: 0 unless a disc's extension code sets it |

[LW:host-commands] [measured: `0000 0001 0000 ff00` before any report, `0100 0001 0000 0000`
paused on a disc, `0600 0001 0000 0000` tray open, no card]

A console does not answer the same CR2: with no disc and no card a US Model 2 answered `0002` in CR2
(hardware flag 0, version 2), `0000` in CR3 and `ff00` in CR4 [console], and a logic analyser capture
of another console shows CR2 `0002` too [srg320: Get Hardware Info capture]. The version is the
firmware's; the figures above are the firmware this spec follows.

- The version is the firmware's own: other revisions answer 0 or 2 there. [LW:firmware-revisions]
  A new firmware chooses its own and documents it. //? Which value the BIOS and games need: the
  firmware this spec follows answers 1.
- CR1's low byte is 0, not the repeat count.

**HIRQ.** CMOK only.

**Effects.** None.

**Data transfer.** None. Runs while a transfer is open.

**Rejection and errors.** Rejected only while a disc check or card request runs.

**Timing.** 177 cycles to CMOK from idle [measured].

**Sources.** [LW:host-commands] [LW:firmware-revisions] [measured]

### 0x04 Initialize CD Block

**Parameters.**

| Word | Bits | Field |
| --- | --- | --- |
| CR1 | 7..0 | Initialization flags. Bit 0: reset the CD block's software. Bit 1: decode R-W subcode. Bit 2: skip the Mode 2 subheader check. Bit 3: retry Form 2 sectors. Bit 4: read data at standard (single) speed. Bit 7: keep the flags as they are (and no reset) |
| CR2 | 15..0 | Standby time in seconds; 0 means 180 s; `ffff` keeps the current one |
| CR3 | 15..0 | Not used. //? No source gives it a meaning |
| CR4 | 15..8 | ECC count: `0x80` no correction, 0 one pass, 1..5 up to that many more passes; `ff` keeps |
| CR4 | 7..0 | Retry count: 0 no retry (read error), low nibble n up to n retries, bit 6 deliver after the retries, `0x80` retry without limit; `ff` keeps |

What bits 1..4 and the two counts do to a read is in the sector-read area. [LW:sector-reads]
[LW:references]

**Answer.** Status 0 (BUSY) over the cached report: `0000 4101 0100 0096`, `0080 4101 0100 00a0`
while a read was marked, `00ff ffff ffff ffff` with the tray open. [measured]

**HIRQ.**
- Without the reset: CMOK only. [measured]
- With the reset: CMOK, then `0x0bc1` (CMOK ESEL EHST ECPY EFLS MPED) about 15,500 cycles later
  (15,527 measured). DCHG is not set. [measured]

**Effects.**
- Without bit 7 the flags are stored. CR2 and the CR4 bytes are stored unless `ffff` / `ff`.
  Bit 7 keeps only the flags: CR2 is still taken. [measured: 04 with flags `0x80` and standby 1 went
  to standby 1.0 s after the pause]
- Bit 0 set and bit 7 clear: the reset.
  - All the settings are cleared, including those given in the same command: the standby time
    goes back to 180 s, the ECC and retry counts to 0, the flags to 0. [LW:drive] [measured: 04 with
    reset and standby 2 was still paused 3.5 s later; the control, 04 without reset and standby 2,
    went to standby 2.0 s after the pause]
  - The sector buffer is emptied (200 free sectors), every partition is empty, the filters and
    the CD device connection go back to their startup state (31 answers `ff`), both sector lengths
    go back to 0 (2048 bytes). [measured]
  - An open data transfer is closed: 02 is taken again at once. [measured]
  - The play range, repeat count and play mode are cleared. [LW:drive]
  - The MPEG card's state is cleared. [LW:kernel]
  - Kept: the drive state and position, the TOC, the disc check's result (E1 answered the same
    before and after). [LW:drive] [measured]
  - Then, unless the drive status is 0, 6 or 7, the drive pauses as without the reset. With the
    tray open the status stays 6. [LW:drive] [measured]
- Without the reset (or with bit 7): the drive pauses where it is (the status goes 0, then 1),
  or ends a marked read and pauses. In the bench the status read 0 at the first report and
  1 from the second, 13 ms after the command. [measured]
- The standby timer starts when the drive pauses: when it runs out the drive is stopped and the
  status becomes 2 (after one report with status 0). PEND is not set by this. [LW:drive] [measured:
  standby 2 at 2.007 s after the command]

**Data transfer.** None. With the reset, an open one is closed.

**Rejection and errors.** Rejected while a disc check or card request runs. Never WAIT.

**Timing.** 212..219 cycles to CMOK. Firmware busy after CMOK: ~820 cycles without the reset, ~16,000
with it. [measured]

**Sources.** [LW:host-commands] [LW:drive] [LW:sector-reads] [LW:kernel] [LW:references]
[measured]

### 0x06 End Data Transfer

**Parameters.** Ignored.

**Answer.**

| Word | Contents |
| --- | --- |
| CR1 high | Status byte (4.1 rule, no transfer bit) |
| CR1 low, CR2 | Word count, 24 bits: the words moved, or `ffffff` |
| CR3, CR4 | 0 |

The word count is the number of 16-bit words that went through the interface in the transfer's
direction. Toward the host it counts the words the firmware had handed to the interface, which run
ahead of what the host has read by the interface's FIFO ([7](#7-data-transfers)).

| Case | Answer [measured] |
| --- | --- |
| No transfer open | `ffffff`: `00ff ffff 0000 0000` before any report, `01ff ffff 0000 0000` paused |
| 06 again after 06 | `ffffff` |
| 61 of one sector, all 1024 words read | `0x000400` |
| 61 of two sectors, host stopped after 100 words | `0x00006a` (106) |
| 61 of two sectors, host stopped after 1500 words | `0x0005e2` (1506) |
| 61, nothing read | `0x000006` |
| 02 (TOC), all 204 words read | `0x0000cc` |
| 02, 10 words read | `0x000010` (16) |
| 20 type 0, 5 words read | `0x000005` |
| 64 of one sector, 1024 words written | `0x000400` |
| 64 of two sectors, 1030 words written | `0x000406` |
| A transfer that hit an error (its sectors changed under it, a 64 that found no free slots) | `ffffff` [LW:data-transfer] |

- //? The 6 extra words: the bench's interface keeps a six-word FIFO full ahead of the host.
  A console's interface may run ahead by a different amount; the count is what the interface took,
  not what the host read.

**HIRQ.**
- CMOK.
- After a 61, 63 or 64 transfer: EHST, 341 cycles after CMOK for a get and 745 for a put of one
  sector. [measured]
- After 02, 20 or 73: nothing else. [measured for 02 and 20]
- With nothing open: CMOK only.

**Effects.**
- The transfer is closed: the data commands are taken again.
- 61: the sectors stay in the partition. 63: the sectors sent are freed. 64: every sector the put
  took goes through its filter, also when the host wrote fewer words than asked, and also when the
  host wrote nothing. [LW:data-transfer] [measured: 1030 words into a put of two sectors, two
  sectors delivered]
- On a put, the words the host wrote that are still in the interface when 06 comes are stored too,
  within the current sector, and counted. [LW:data-transfer] [measured: 1030 words written, 1030
  counted]

**Data transfer.** Ends it.

**Rejection and errors.** Rejected while a disc check or card request runs. Never WAIT.

**Timing.** 207 cycles to CMOK with nothing open, 223..254 ending a transfer. [measured]

**Sources.** [LW:data-transfer] [LW:host-commands] [measured]

### 0xFF Diagnostics

**Parameters.** CR1 low byte: subcode. CR3, CR4: data for subcode 0.

**Answer.** Raw words, with no status byte in CR1.

| Subcode | CR1, CR2 | CR3, CR4 |
| --- | --- | --- |
| 0 | CR3, CR4 as sent | CR3, CR4 as sent |
| 1 | The startup check results: CR1 the buffer address-line result (bit k: the word at offset 2^k read back wrong), CR2 bit 0 byte lanes, bit 1 patterns, bit 2 interface registers, bit 3 interface data, bits 7..4 the MPEG card test (1 = failed; `0xf` with no card) | The program sum: 0 |
| Any other | 0 | 0 |

[LW:host-commands] [LW:structure] [measured: subcode 0 with `1234 5678` answered `1234 5678
1234 5678`; subcode 1 answered `0000 00f0 0000 0000` with no card; subcodes 2 and `0x80` answered
zeros]

- //? The program sum a new firmware returns is its own; the firmware followed here sums to 0.

**HIRQ.** CMOK only.

**Effects.** None.

**Data transfer.** None.

**Rejection and errors.** Rejected while a disc check or card request runs.

**Timing.** 136..144 cycles to CMOK. [measured]

**Sources.** [LW:host-commands] [LW:structure] [measured]

## 7. Data transfers

### 7.1 Opening

- A command answered with bit 6 set in the status byte (and bit 7 clear) opens a transfer: 02,
  20, 61, 63, 64, 73. The word count of the whole transfer is in the answer where the command says
  so (02: `0xcc` in CR1 low and CR2; 20 type 0: 5; 73: 6 per file); 61, 63 and 64 answer the cached
  report. [LW:host-commands] [measured]
- One transfer at a time. Until 06 the other data commands answer WAIT ([6.2](#62-refused-while-something-runs)).
- The firmware then arms the data, separately from the answer, and sets DRDY. [measured, cycles
  from CMOK to DRDY: 02 419..526, 20 429, 61 one sector 979, 64 one sector 1057]
- The host waits for DRDY before it touches the data register, and clears DRDY before it sends
  the command: the firmware never clears it, so one left from an earlier transfer would end the
  wait before the new data are armed. [LW:data-transfer]
- A 61/63/64 that is accepted but finds nothing to move when it starts (its sectors gone in the
  meantime, too few free slots for a put) still sets DRDY, or EHST for a put, and moves nothing;
  06 then answers `ffffff`. [LW:data-transfer]

### 7.2 Moving the words

- The host reads (or for 64 writes) the data register one 16-bit word at a time, or as 32-bit
  accesses that are two words, high first. The words come in order: a block (TOC, Q subcode, file
  records), or sector after sector from the partition (or into the free slots for a put).
  [LW:data-transfer]
- How much of each sector moves is set by 60: 2048 bytes (1024 words) of user data at length 0,
  2324 bytes (1162 words) for a Mode 2 Form 2 sector at length 0, 2336, 2340 or 2352 bytes at 1, 2,
  3. A put at length 0 takes 2048 bytes per sector. Both lengths are 0 after boot and after 04's
  reset. [LW:data-transfer] [measured: 1024 words at length 0; 04 reset brought length 3 back to
  1024 words]
- The firmware feeds the interface sector by sector as the host takes the words: the host does not
  wait between sectors.
- Between the firmware and the host the interface has a FIFO. In the bench it holds six
  words and the firmware keeps it full: right after DRDY six words are waiting.
  [measured] //? The depth on a console (the six-word figure is an emulator's, [LW:board]).
- Reading past the end: once the transfer's words are all handed over the firmware stops feeding
  the interface. In the bench further reads get nothing. //? What a console's interface
  returns to a host that reads past the end.
- Stopping early: the host may send 06 at any time; the firmware stops, counts and closes
  ([0x06](#0x06-end-data-transfer)).
- A 62 is taken while a transfer is open. Deleting sectors the transfer depends on, or changing
  their partition's connection, ends the transfer in error: 06 then answers `ffffff`.
  [LW:data-transfer] [measured: 62 during an open 61 answered normally]

### 7.3 Ending

- Always with 06. The firmware never closes a transfer by itself, also when every word has moved:
  the data commands keep answering WAIT until 06. [LW:data-transfer] [measured]
- 04 with its reset bit also closes it. [measured]
- EHST follows 06 for sector transfers ([0x06](#0x06-end-data-transfer)).

## 8. Open questions

- //? The interface chip's register values before the firmware's first write, and the HIRQ mask's
  reset value and behaviour.
- //? The real FIFO depth, which sets how far 06's count runs ahead of the host.
- //? What the host reads from the data register with no transfer open or past its end.
- //? The meaning of CR1 low byte bits 7..4 in the report (bit 7 seen while a read was marked).
- //? CR3 of 04.
- //? Boot and report timing on a console; all figures here are the bench's.
