<!--
	Name:         native.md
	Description:  Where the native's high-level CD block differs from the firmware, for the implementation side (#180)
	Version:      0.1.3
	Created:      05-12-2026
	Modified:     01-01-2027 (0.1.3: files 17; the conformance disc's limits, #208), 26-12-2026 (0.1.2: the items the native no longer differs in; 0.1.1: the items the conformance suite found, #208)
	Author:       Sebastian Toyos
-->
# Where the native's CD block differs from the firmware

The native emulates the CD block at the command level (`src/system_bus/system_bus.cpp`, `_cdCommand` to
`_cdExecute` and the file system coroutine). Each item below is a behaviour of the firmware, what the native does
instead, where (function and line at cheviman/saturn-fullset@1129befd), and the evidence. The behaviour is the reference: the native
follows it when it is fixed, and #180's firmware does it by construction. Items are grouped by the file that
describes the behaviour in full.

## Fixed in the native (#208, 26-12-2026)

The items below describe the native as it was. These no longer differ, and their cases pass in `cd_conformance`:

- interface 1, 2, 4, 7, 8, 11, 14, 17, 19;
- play 1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 15, 17, 18, 19, 21, 22, 23, 24, 28, 29, 30; interface 10;
- buffer 1, 2, 3, 5 to 11, 18, 19 (8: not for a get that deletes);
- files 2, 3, 4, 5, 8, 9, 10; 6 for ID 0, 1 and the window's first, which read nothing (its EFLS comes with CMOK;
  the bench's 750 to 2,000 cycles aren't modelled), any other ID still reading the directory again;
- auth 1, 2, 5, 7, 15.

The drive's search for a disc in an empty, closed tray (status 0, 3.26 s in the bench's model) isn't modelled: the
empty drive reads 7 from the start.

Found while fixing them: the native went on reading after a directory request, where the drive is paused
(files.md). Fixed.

The items still different are the ones `tests/cd/conformance_known.txt` lists, and those no case reaches.

## interface: see [interface.md](interface.md)

File: `src/system_bus/system_bus.cpp` (lines as of this worktree) and `system_bus.h`. Each item:
the firmware's behaviour, what the native does instead, the evidence.

### Boot and the signature

1. **Signature time.** The firmware publishes `0x0be1` in HIRQ and NUL `CDBLOCK` in CR1..CR4 about
   8,661,650 cycles (433 ms) after the CD block's reset; before that the registers hold the
   interface's own values. The native presents both at construction, time 0 (constructor, ~line 150
   `cdHirq = ...`, line 363 `_cdPresentSignature()`). Its CDON path (`_cdRelease`, `_cdBootEnd`,
   27 fields, ~450 ms) agrees with the measured time within a few fields. [measured] [native]
2. **When the signature is replaced.** The firmware keeps the signature until the host reads CR4;
   the first drive report after that read replaces it with a periodic report, command or not. The
   native keeps it until the host's first command (`_cdCommand` line 1658 clears
   `cdSignaturePresent`; `cdPeriodic` line 2712 skips the report while it is set). A host that reads
   all four words and then polls 00's report without sending a command sees the signature forever
   on the native. [measured: kept through 30 reports with CR4 unread, replaced at the next report
   after the CR4 read] [native]
3. **Reset button.** The CD block's reset line is held by power-on, SYSRES and CDOFF only; the reset
   button leaves it alone, so the firmware runs on and does not present the signature again. The
   native's `resetCdBlock` (line 2204, called from `machine.cpp` line 510 on every machine reset)
   presents it again at once. [LW:board] [native] //? Which console resets reach `machine.reset()`.

### Commands with no disc

4. **No disc is not a separate protocol.** With no disc the firmware runs every command as usual
   and reports status 7 with `0xff` position bytes (`07ff ffff ffff ffff`); before the drive's
   first report the status is 0 (`00ff ffff ffff ffff`), with the tray open 6. 01 answers its hardware
   info, rejected codes answer `ffff...`, 03 answers `0700 0000 ffff ffff`. The native's
   `_cdCommand` (lines 1662-1686) answers every command with `0700 ffff ffff ffff` (CR1 low byte 0,
   not `ff`) and sets CMOK **and DRDY**, without running it. The firmware sets DRDY only when a
   transfer is armed. [measured] [native]

### The handshake

5. **Answer latency.** The firmware answers in 136..370 cycles of its 20 MHz clock (7..19 µs) from
   idle, plus up to ~157 cycles when the previous command is still finishing. The native waits
   `CD_CMD_LATENCY` = 0.05 of a sector period (`system_bus.h` line 230), about 333 µs, for every
   command. [measured] [native]
6. **A command written before CMOK.** The firmware has one command latch read once per command
   interrupt: a second command written before the firmware has read the first replaces it (one
   answer, the second's); written after, both run in order and the second's answer replaces the
   first's. The native's `_cdCommandRequest` (line 6367) always runs the pending one first with its
   captured words and then the new one, so a replaced command still runs. [measured] [native]

### The report

7. **Periodic rate.** The firmware writes the report after each drive report: every 6.667 ms with
   a disc turning at double speed in the bench (1/75 s at single speed), every 16.6 ms with
   the tray open or no disc. The native's `cdPeriodic` (line 2681) runs once a video field, 60 Hz,
   in every state. [measured] [LW:drive] [native]
8. **CR1's low byte.** The firmware's byte 1 is the repeat count in bits 3..0; bit 7 was 1 only
   while a data read was marked (after a pause it read 0: `0100 4101 0100 0096`), and the byte is
   `ff` when no position is known. The native's `_cdMakeReport` (line 2168) puts `isCdrom << 7` there
   always. [measured] [native] //? meaning of bit 7.

### 01 Get Hardware Info

9. **The words.** The firmware (no MPEG card) answers CR1 = status << 8 (low byte 0), CR2 =
   `0x0001` (hardware flag 0: no card; version 1), CR3 = `0x0000`, CR4 = drive information << 8 |
   revision: `0xff00` before the drive's first lead-in report, then that report's byte 7 (`0x0000`
   with the board's drive). The native answers CR2 `0x0201` (flag bit 1: an MPEG card present) and
   CR4 `0x0400` (line 3217). Its comment says the BIOS needs these values; the firmware the BIOS
   ships with answers the others. [measured] [native] //? Recheck the native's BIOS claim against a
   run of the BIOS on the firmware's answers.

### 04 Initialize CD Block

10. **Settings not taken.** The firmware stores the flags (unless bit 7), the standby time (CR2,
    unless `ffff`), the ECC and retry counts (CR4 bytes, unless `ff`), and starts a standby timer
    at every pause: standby 2 put the drive in STANDBY 2.0 s after the pause. The native's `case
    0x04` (lines 3239-3252) reads only CR1 bit 0 and has no standby time. [measured] [native]
11. **Bit 7.** With bit 7 set the firmware never resets, even with bit 0. The native resets on bit 0
    alone (line 3246). [measured: `0481` kept the partition's 10 sectors] [native]
12. **The reset's flags.** The firmware sets CMOK with the answer and `0x0bc1` about 15,500 cycles
    later. The native sets them together with the answer (line 3249). Same bits. [measured] [native]
13. **The reset discards the same command's settings.** With the reset bit the standby time, ECC
    and retry counts and flags go back to 0 (180 s standby), also those given in the command.
    The native has none of these settings (see 10). [measured] [native]
14. **Tray open or no disc.** With drive status 0, 6 or 7 the firmware's 04 only answers: the status
    stays (6 with the tray open). The native sets `pos.status = BUSY` and `phase = "paused"` in
    every state (lines 3243-3244). [measured: 04 reset with the tray open kept `26ff` reports]
    [LW:drive] [native]

### 06 End Data Transfer

15. **The count.** The firmware counts the words it handed to the interface, which run ahead of the
    host by the interface's FIFO: 100 words read answered 106 in the bench, nothing read
    answered 6. The native counts the words the host read (`dt.total`, line 3285). [measured]
    [native] //? The FIFO depth on a console: the six words are an emulator's.
16. **EHST timing.** The firmware sets EHST 341 cycles (get) or 745 cycles (put, one sector) after
    06's CMOK. The native sets it with the answer (lines 3295, 3301). [measured] [native]

### FF

17. **Diagnostics.** The firmware answers FF without a status byte: subcode 0 echoes CR3:CR4 into
    CR1:CR2 and CR3:CR4, subcode 1 gives the startup check words and the program sum (`0000 00f0
    0000 0000` with no card), others zeros. The native has no case for `0xFF`: it falls to `default`
    (line 4061) and answers REJECT. [measured] [native]

### Refused while something runs

18. **05 during a disc check.** The firmware rejects every command but 05 while a disc check or a
    card request runs; 05 is taken (answer `00ff ffff ffff ffff`), opens the tray and ends the check
    with result 0, DCHG and EFLS. The native rejects everything while `fls.active && fls.doAuth`
    (line 3186), 05 included. [measured] [native]

### Found by the conformance suite (#208, 26-12-2026)

19. **With no disc a command is never answered.** The firmware answers every command without a disc. The
    native's command is resolved from `cdTick`, which returns before it when no disc is mounted (also after
    `ejectDisc`): no CMOK until a second command comes and resolves the first. [native, `cd_conformance`]
20. **DRDY with the answer of 02.** The firmware sets DRDY some 419 cycles after CMOK; the native sets it with
    the answer. [measured] [native]

### Agreements checked (no item)

- REJECT answers: status `ff` over the cached report, CMOK set: native `_cdRespStatus(true, 0)`.
- WAIT for 02, 20, 61, 63, 64, 73 while a transfer is open, 62 accepted: native lines 3221, 3373,
  3751, 3795, 3944.
- 06 with nothing open answers `ffffff` with CR3, CR4 = 0: native line 3280.
- HIRQ writes from the host clear the bits written 0: native line 1732.
- The periodic report waits for the host's CR4 read: native `resultsRead`, lines 1719 and 2713.
- A put delivers every slot it took when 06 ends it early: native line 3293.

## play: see [play.md](play.md)

Each item: the behaviour (from play.md), what the native does instead, where, and the evidence.
File: src/system_bus/system_bus.cpp. Line numbers are those of the worktree read on 05-12.

### TOC and session info

1. **02 and 03 answer WAIT until a TOC is held** (before the drive's first report, during the TOC
   read and the seek to 150). The native answers them at once at any time: 0x02 at 3220 waits only
   if a transfer is already open, 0x03 at 3227 never waits. [measured]
2. **The TOC is forgotten when the tray opens**: 02 gives 102 longs of 0xffffffff and 03 gives
   0xffff 0xffff. The native keeps the old TOC and with no disc answers every command
   `0700 ffff ffff ffff` (_cdCommand, 1662-1687). [measured]
3. **Control/ADR bytes are passed as the disc gives them** (0x11 kept), and the first/last/lead-out
   longs carry the drive's control bytes. The native rebuilds each control as 0x41 or 0x01 from a
   data/audio choice, and the lead-out uses the last track's (_cdBuildToc, 2041). [measured]
4. **03 session 1 gives first track << 24 | (first track's start - 150)** (`0100 0096` for a track
   at 300). The native always gives 0x01 << 24 with 0 (0x03 at 3227). [measured]

### Tray and disc presence

5. **05 answers status 0 with the old position**; DCHG and EFLS come at the next report; the
   report goes 0 with 0xff fields, then 6. The native goes to OPEN at once and raises DCHG | EFLS
   in the command itself (0x05 at 3254). [measured]
6. **05 while open changes nothing and sets no second DCHG.** The native raises DCHG again on each
   05 (0x05 at 3254). [measured]
7. **No DCHG or EFLS at tray close or at the end of startup.** The native raises DCHG when the
   disc is mounted (mountDisc, 1813) and EFLS at the end of its starting phase (_cdDriveStep,
   2764). [measured]
8. **Startup: status 0 with 0xff fields during the TOC read, then 0 at FAD 150 during the seek,
   then 1 at 150; index 0 at 150 if track 1 starts later.** The native shows BUSY for a fixed 150
   sector periods, then PAUSE (mountDisc, 1775; _cdDriveStep, 2742). [measured]
9. **A drive request while the tray is open is kept and runs after the close**; status 6
   meanwhile, DCHG and EFLS again. The native, with the tray open, either answers `07..` (no disc)
   or starts the play on the open tray (0x10 at 3306). [measured]
10. **A drive request with no disc opens the tray** (DCHG, EFLS, status 6). The native answers
    `0700 ffff ffff ffff` and stays (_cdCommand, 1662-1687). [measured]

### Play

11. **Each repeat is a new seek**: status 0, 0, 4, 3 between passes. The native restarts at the
    start with no seek and keeps status PLAY (_cdDriveStep, 2805-2811). [measured]
12. **Repeat 0x7f keeps the count already made.** The native resets the count on every play
    (_cdInitSeek, 2549, called from 0x10 at 3306). [measured]
13. (Agrees, kept for the record.) **Repeat 0x10..0x7e clears the count and keeps the limit.** The
    native keeps the limit when mode bits 6..4 are not 0 (0x10 at 3324) and its seek clears the
    count (_cdInitSeek, 2549). Only 0x7f differs (item 12).
14. **Track positions go through an index search**: index 2 lands where that index starts; index 0
    of an audio track lands on index 1. The native takes the track's start for any index and
    reports the index given, and FAD positions always report index 1 (_cdPositionFrom, 2505).
    [measured]
15. **A play running into a pregap jumps over it** to the next track's index 1, changing speed and
    sector kind. The native plays the pregap's frames (_cdDriveStep, 2742; _cdEndReached, 2605).
    [measured]
16. **The CR1 low byte has bit 7 set while data sectors are read and shows the repeat count**;
    0x00 during a scan over data. The native sets bit 7 whenever the disc is a CD-ROM
    (_cdMakeReport, 2164). [measured]
17. **The end of a play shows one or two reports of status 0 at the end before the pause, and an
    audio play sets PEND at the first of them** (a data read sets it with the pause). The native
    goes from PLAY to PAUSE at once and sets PEND with the pause for both (_cdDriveStep,
    2796-2804). [measured]

### PEND

18. **PEND is set by any pause outside the play range with no repeat left**: seeks, scans, the
    startup pause, lead-out clamps. The native sets it only at the end of a 10's range (_cdInitSeek,
    2549; _cdEndReached, 2605). [measured]

### Seek and scan

19. **11 0xffffff from a stop seeks to 150 and pauses.** The native pauses in place with the
    position still 0xff (0x11 at 3331). [measured]
20. **11 0xffffff during a scan seeks back to the current frame, then pauses.** The native pauses
    at once (0x11 at 3331). [measured]
21. **A seek past the lead-out lands at the lead-out (track 0xaa) with PEND.** The native clamps
    the position (_cdPositionFrom, 2505) and sets no PEND (0x11 at 3331). [measured]

### Standby

22. **A pause turns into standby (status 2, position kept) after the time set by 04 CR2, 180 s by
    default.** The native has no standby timer: STANDBY appears only for a stop (_cdDriveStep,
    2746), and 04 does not keep the time (0x04 at 3239). [measured]

### Subcode

23. **20 type 1 gives one corrected R-W pack with CR4 flags (bit 0 uncorrectable, bit 1
    overrun), or WAIT with zero words when no pack is ready.** The native gives twelve words of
    0xff, never WAIT, CR4 0 (0x20 at 3371). [measured]
24. **20 type 0 when stopped, tray open or no disc gives five words of 0xffff.** The native gives
    0x00ff in word 3 (_cdUpdateSubQ, 2935; 0x20 at 3371). [measured]

### Report and timing

25. **The periodic report follows the drive's reports** (one per sector period while the disc
    turns in the bench; 16.6 ms without one). The native writes it at a fixed 60 Hz
    (cdPeriodic, 2681). [measured, bench]
26. **Retry (8) and error (9) statuses exist**: a read into frames the drive cannot find ends in
    status 9 after about 1.08 s; landing errors show 8. The native never produces 8 or 9 (no
    path in _cdDriveStep, 2742). [measured]

### Command ordering

27. **A 10 or 11 followed, before the next report, by 02 or 20 type 0 is lost**: no drive
    command, status 0 until the next request. The native resolves each command on its own and
    runs the play (_cdExecute, 3168). This is a firmware quirk. Whether the native should copy it
    is a decision for the implementation side; a host that waits for a report is safe on both.
    [measured]

### Found by the conformance suite (#208, 26-12-2026)

28. **A tray opened by hand raises DCHG, and EFLS one report later.** The native raises both at once. [measured]
    [native]
29. **The Q of a pregap is the next track's, index 0.** At FAD 800, before an audio track at 900, the native's
    20 answers the previous track (control 0x41, track 1). [measured] [native]
30. **12 from a pause seeks, then scans (status 4, 5).** The native never shows status 5: it pauses again at
    the play range's start, forward and backward. A scan from a play does show 5. [measured] [native]

## buffer: see [buffer.md](buffer.md)

The native is src/system_bus/system_bus.cpp (lines as of this draft). Each item: the firmware's
behaviour, what the native does instead, and the evidence.

### Model and delivery

1. 32 names a partition. The firmware answers the partition the last drive sector reached (filter 0
   with its true output on partition 5 answers 5). The native stores the filter that accepted it:
   `_cdFilterBuffer` returns `cur` (line 2492) and the sector path keeps it as `lastDest` (line 2902),
   which `0x32` answers (line 3402). [measured]
2. Before disc authentication the firmware drops each sector and clears the drive's connection, so
   `31` answers `ff` after such a play and the host must send `30` again. The native skips the
   buffer while `authType` is 0 (line 2897) but keeps `driveConn`. [measured]
3. On the sector that makes 200, the firmware sets BFUL before that sector's CSCT, and sets BFUL
   once per fill. The native sets CSCT then BFUL (lines 2904-2905) and, while the buffer stays full,
   sets BFUL again at every sector period it tries to read (line 2833). [measured]
4. After a pause on a full buffer the firmware resumes only after a new seek, ~2.35 million board
   cycles after the freeing command, from the next undelivered sector. The native resumes at once
   (`_cdVerifyResume`, line 2629). Order and contents agree (no loss, no repeat). [measured, board
   model timing]
5. Get length 0 treats a sector as form 2 only when its mode byte is 2 and submode bit 5 is set;
   any other mode byte gives 2048 bytes from byte 24. The native's get checks submode bit 5 for
   every sector whose mode byte is not 1 (`_cdDtConfigureBuf`, line 3041), so a mode 0 sector (as a
   put leaves it) with byte 18 bit 5 sends 2324 bytes, while its own `0x52` (line 3605) counts 2048:
   the native's `52` and get disagree with each other. [measured: put length 1 sectors with byte 18
   = `0x28` get 2048 bytes each and `52` agrees]
6. A put clears bytes 0..23 of each sector before taking the host's words, so put lengths 0..2
   leave a zero header (FAD 0, mode 0) and length 0 a zero subheader. The native writes only the
   host's words (`_cdDtConfigureBufWrite` line 3128, `_cdDtWriteWord` line 3140): those bytes keep
   whatever the buffer held before, and filters, `54` and `55` see a stale header. [measured]

### Commands

7. `48` bit 3 disconnects every partition's reader: an open get ends with `06` answering `ffffff`,
   a running copy or move ends with `67` = 1. The native ignores bit 3 (lines 3535-3546). [measured]
8. `52` at get length 0 disconnects the partition's reader (an open get from it ends with `06`
   answering `ffffff`). The native's `0x52` (line 3569) does not. [measured]
9. `52` is accepted while a transfer is open, a put included. The native answers WAIT while a put
   is open (line 3584). [measured]
10. `54` and `55` on an empty partition, or with a position at or past the count, answer WAIT. The
    native REJECTs (lines 3646, 3678). [measured]
11. `65` and `66` are accepted while a transfer is open. The native answers WAIT when `dt.active`
    (line 3834). [measured]
12. `65` and `66` run after the answer, sector by sector, and end with ECPY ~12,300 cycles for a
    one-sector copy (+~11,000 per sector) and ~2,300 for a move (+~450 per sector). The native does
    the whole copy or move inside the command and sets ECPY at once (lines 3853-3867). [measured,
    bench timing]
13. `67` answers `ff` while a copy or move waits or runs and 1 after one was cut short (a reader or
    input taken meanwhile), until the next copy or move. The native always answers 0 (line 3871).
    [measured]
14. A move cut short frees the sectors it had not filed: they end in no partition. The native
    cannot be cut short (item 12). [measured]
15. The settings and searches (`40`, `42`, `44`, `46`, `48`, `52`, `55`) answer WAIT when sent before
    the previous one has been carried out; so do `61..64` among themselves and `65`/`66`. The native
    carries every command out inside the command, so it never waits for this reason. [measured]
16. ESEL after a setting comes ~620..1200 cycles after the command (up to ~9,800 for `48` `0xfc`);
    EHST after `62` ~1,300; DRDY after `61` ~1,500. The native raises them inside the command (for
    example lines 3413, 3547, 3763, 3782). Only `60` sets ESEL before CMOK in the firmware too.
    [measured, bench timing]
17. `06` after a get answers the words taken out of the buffer, which include what the interface
    holds ahead of the host (6 words on the bench: 1000 read, `0x3ee` answered; none read, 6
    answered). The native answers the words the host read (`dt.total`, line 3285). //? the real
    interface depth is not known, so the size of the difference is not known either. [measured on
    the bench]
18. `62` deleting the positions after the next sector an open get will send ends that get after
    that sector (`06` answers `ffffff`); deleting from the next sector on does not stop it, and the
    deleted sectors are still sent. The native keeps its own list of buffers for the transfer
    (`_cdDtInit`, line 3095) and sends every listed buffer whatever `62` removed. [measured]

19. **32 answers `ff` before any sector.** The native answers 0. [measured] [native, `cd_conformance`, #208]

### Where they agree (worth keeping)

- Filter tests: range not inverted, bit 4 inverting the AND of bits 0..3 only when one of them is
  set, mode 2 subheader only (`_cdTestFilter`, line 2451). [measured]
- `42`/`43` field order: CR1 low byte channel, CR3 low byte file. The firmware settles the native's
  open question at line 3445: the order in the native is the firmware's. [measured]
- `55`/`56`: the first exact match, else the highest FAD below the target, first of equals;
  `ffff`/0 when none. [measured]
- `46` rejection only for the output whose flag is set; `48` with flags 0 rejecting partition 24+,
  with other flags accepting any; `60` rejecting 4..`fe`; `64` and `65` waiting on count 0 or above
  the free count. [measured]

## files: see [files.md](files.md)

Native = src/system_bus/system_bus.cpp as of 05-12-2026 (`_cdExecute` cases 0x70-0x75 at
~3881-3999, the file system machine `_cdFlsCoroutine` ~6490, `_cdFlsStep` ~6637, `_cdReadRecord` ~2969,
`_cdFlsBuildFilter` ~3003, `_cdFlsReset` ~2018). One item each: the firmware's behaviour, what the native
does instead, the evidence.

1. Volume descriptor only at frame 166. Firmware: frame 166 must itself be a primary volume descriptor (type
   0x01, "CD001"); otherwise no table, after one sector. Native: `_cdFlsCoroutine` case 2 (~6542) scans
   sectors from 166 on, skipping other descriptor types until a type 1 or the terminator, so a boot record at
   166 with the primary at 167 gives a table. [measured]

2. Directory length rounded down. Firmware: a directory's sectors are its data length / 2048 rounded down
   (root and subdirectories; 3,000 bytes read 1 sector, 4,097 read 2). Native: `_cdFlsCoroutine` dirStart
   (~6570) builds the filter with `(size + 2047) >> 11` and walks `totalMax = size` bytes, i.e. rounds up.
   [measured]

3. The directory rule of 0x70. Firmware: a record with any of attribute bits 3..7 is a directory only by bit 7
   (XA directory); otherwise by bit 1. Native: `_cdExecute` 0x70 (~3890) tests only `CD_FATTR_DIR` (bit 1),
   so an XA directory without the ISO flag is rejected and an XA form 1 record with the ISO flag is accepted.
   [measured]

4. XA area detection. Firmware: any bytes after the identifier and its pad make an XA area; the "XA"
   signature is not checked, and a short area still yields a file number from byte 8 (past the record).
   Native: `_cdReadRecord` (~2992) needs at least 14 bytes and the "XA" signature, else attributes and file
   number 0. [measured]

5. 0x70 0xFFFFFF during a directory read. Firmware: accepted, the root request replaces the running read.
   Native: `_cdExecute` 0x70 (~3893) answers wait whenever `fls.active`, whatever the ID. [measured]

6. 0x71 is a window move, not a full re-read. Firmware: ID 0, 1 or the first ID only set EFLS; an ID in the
   window moves records and reads on from the kept next record only if more remain; an ID past the window reads
   on from the kept record; only an ID before the window re-reads the directory; past the end with nothing
   left, only EFLS. Native: `_cdExecute` 0x71 (~3914) always starts a full re-read from the directory's
   start with `fioffs = max(ID, 2)`, so ID 0 and 1 move the window back to 2 and every 0x71 costs a whole
   directory read. [measured]

7. 0x71 read-on keeps Read File's filter mode (the stuck read). Firmware: after 0x74 of a file with file number
   n != 0, a 0x71 past the window leaves filter mode 0x41 with number n, so on mode 2 directory sectors
   (number 0) the read never ends; 0x72/0x73/0x74 answer wait until 0x75 or 0x70 0xFFFFFF. Native: every
   directory read builds the filter again with mode 0x40 (`_cdFlsBuildFilter` from dirStart), so it ends.
   [measured]

8. 0x74 offset check. Firmware: rejects an offset not below the file's sectors. Native: `_cdExecute` 0x74
   (~3970) has no such check, and `secCount = sectors - offset` (~3980) underflows for a too-large offset.
   [measured]

9. 0x74 offset on interleaved files. Firmware: start = frame + (offset / unit) x (unit + gap) + offset mod
   unit. Native: `fadStart = frame + offset` (~3979), ignoring unit and gap. [measured]

10. 0x74 end. Firmware: the request ends when count sectors have reached partition f; if the file number filter
    lets fewer through, it never ends (no EFLS) until 0x75 or another request, and the drive reads on past
    the range. Native: `_cdInitSeek(..., end, ..., CD_HIRQ_EFLS)` (~3986) sets EFLS when the drive's play
    reaches the range end, whatever reached the partition. [measured]

11. 0x75 during a Read File. Firmware: the read ends (drive paused), EFLS, sectors kept, table ready. Native:
    0x74 does not set `fls.active`, so 0x75 (~3997) goes through `_cdFlsStep` with only `fls.abort`: EFLS is
    set, but the play started by 0x74 is not stopped; `_cdFlsStep` (~6650) clears `playEnd`/`playEndIrq`, so
    the drive reads on with no end and no EFLS. [measured firmware; native from the code]

12. A 0x71 that only sets EFLS during a Read File. Firmware: the file read goes on, but at its end partition f
    is empty (its sectors lost). Native: the 0x71 starts a directory read (`fls.active`) which replaces the
    file read's filter. Both lose the file's sectors, differently. [measured firmware; native from the code]

13. A command taken up late. Firmware: a file system command is taken up some hundred cycles after its
    answer; a second one sent before that replaces it (0x70 followed at once by 0x73: the 0x70 never ran, no
    EFLS). Native: each command runs at once in `_cdExecute`; both happen. [measured firmware]

14. 0x73 HIRQ and answer. Firmware: DRDY some 640-1,700 cycles after the answer; 0x06 after a 0x73
    transfer does not set EHST. Native: DRDY in the same command (~3961). //? whether the native's 0x06 sets
    EHST for a file info transfer was not checked. [measured firmware]

15. During the descriptor read. Firmware: the state is still "no table" (0x72 rejects); before E0 the read
    never ends. Native: `fls.active` makes 0x72 answer wait; the native has no delivery gate for this read.
    [measured firmware, before E0]

16. Timing. Firmware: 0x70 ID 0 / 0x71 EFLS-only paths take ~750-2,000 cycles to EFLS, 0x75 idle ~1,900-2,450;
    the native sets EFLS in the same command for 0x70 ID 0 and 0x75 (~3898, ~3998) and runs directory work
    once per drive tick (`cdTick` ~2675). [measured firmware]

17. The end of Read File against the drive's pause. Firmware: EFLS comes before the drive's pause is reported,
    so the answer right after it still says busy. Native: the report says pause by then. [measured]
    [native, `cd_conformance` `fs-read-file`]

Agreements checked (no item): the 12-byte record layout and its big-endian sources; 0x72's answer layout,
count 0 / first ID 0 for an empty directory; reject with no table; 0x73 one/all, reject outside the window or
on an empty window, wait while a transfer is open; 0x74 filter mode 0x41 with the record's file number, range
= file sectors less the offset (the interleaved shortfall included), partition emptied first; 0x71 reads use
record 0 of the table; table full at 254 files.

## auth: see [auth.md](auth.md)

Native code: src/system_bus/system_bus.cpp (as of 05-12-2026). Line numbers as of this draft.

1. 0xE0 subcode is not decoded.
   - Firmware: CR2's low byte is the subcode; 1 is the MPEG card request (rejected without a card), 2 and
     above are rejected [measured].
   - Native: `case 0xE0` (system_bus.cpp:4001-4030) never reads CR2, so E0 subcode 1 (and any other) starts a
     disc check. [native]

2. 0xE0 answers WAIT instead of running and ending with result 0.
   - Firmware: E0 has no wait answer. With the drive not ready it is accepted, ends at once with result 0 and
     EFLS [measured: no disc, 948 cycles], and the gate is left as it was [LW:disc-authentication].
   - Native: answers WAIT while the drive is in its "starting" phase or while a file system operation is
     active (system_bus.cpp:4003-4015). [native]

3. The disc check is a single-sector header test.
   - Firmware: scans up to 15 sectors from 00:02:00 for the header (a header in the 11th or 15th sector passes),
     ends with 2 at the first non-mode-1 sector, then makes four special seeks with scored answers and three
     ring passes scored 85 of 106 columns, 2 of 3 passes [measured]. Results 3 and 0 (timeout, drive not
     ready, tray) exist.
   - Native: `_cdFlsCoroutine` case 0/1 (system_bus.cpp:6498-6535) reads one sector at frame 150 and gives 4 if
     its data starts with `SEGA SEGASATURN `, else 2. It never gives 3 or 0 after a start, so a CD-R copy or a
     disc without the ring is accepted (firmware: 3), and a header in sectors 2-15 is refused (firmware: 4).
     [native]

4. No 20 s limit, no drive-stop or tray handling inside the check.
   - Firmware: 20 s timer (result 0 before the header, 3 after); tray opened by hand during the check gives
     DCHG, EFLS and result 0; 0x05 during it gives result 3 after the header [measured].
   - Native: nothing ends the check but the sector arriving; 0x05 during it is rejected (next item). [native]

5. 0x05 is rejected during the check.
   - Firmware: while E0 or E2 runs, 0x05 is the one command still accepted [measured].
   - Native: the block at system_bus.cpp:3184-3190 answers every command, 0x05 included, with
     `FFFF FFFF FFFF FFFF` while `fls.doAuth` is set. (For all other commands this matches the firmware.)
     [native]

6. No `SEGASYSTEM` memory.
   - Firmware: after a `SEGASYSTEM` disc passes, 0xE1 reports 0x01 in CR2's high byte until CD block reset,
     and discs of the same maker are accepted from the header after about 3.5 s [measured].
   - Native: `authType` is one byte (system_bus.cpp:1883, 4034, 6533), no high byte, no shortcut. [native]

7. 0xE1 subcode is not decoded.
   - Firmware: subcode 1 answers the card status words (zeros without a card), subcode 2 and above are
     rejected [measured].
   - Native: `case 0xE1` (system_bus.cpp:4032-4035) answers the disc result for any subcode. [native]

8. Tray open versus the result.
   - Firmware: a tray opened after a check sets the result's low byte to 0 and keeps the high byte; a disc
     closed in is not delivered until a new E0 [measured]. 0x05 during a check leaves result 3 [measured].
   - Native: `case 0x05` sets `authType = 0` (system_bus.cpp:3266) and `mountDisc` builds a new state with 0
     (system_bus.cpp:1781, 1883). Matches for the low byte; the high byte does not exist (item 6). Opening by
     hand (`ejectDisc`, system_bus.cpp:1817) drops the whole state. [native]

9. The delivery gate opens on any nonzero result.
   - Firmware: the gate opens when E0 starts with the drive ready, stays open for 1, 2, 4, closes for 3 and the
     timeouts, survives 0x04 reset [measured: 2, 3, 4, 0x04].
   - Native: `_cdDriveStep` delivers when `authType` is nonzero (system_bus.cpp:2893-2905), including the
     0xFF it sets during its check. Matches for 2 and 4 and for 0x04 (`_cdSoftReset`, system_bus.cpp:1974, does
     not touch `authType`); there is no result 3 to close it. [native]

10. 0x01 reports an MPEG card that is not there.
    - Firmware without a card: CR2 = 0x0001 (hardware flag 0, version 1), CR3 = 0x0000 (MPEG version 0), CR4 =
      drive information byte << 8 | CD block revision (`FF00` before the table of contents, `0000` after it with
      the board's drive) [measured]. Bit 1 of the hardware flag means a card was found.
    - Native: `case 0x01` (system_bus.cpp:3207-3216) answers CR2 = 0x0201 and CR4 = 0x0400, so it reports a
      card present while every MPEG command is rejected. Its comment says the BIOS needs these values to boot;
      that was not checked here, and the firmware without a card does not give them. //? Which drive
      information byte a real drive leaves in CR4 is unknown here. [native]

11. MPEG commands without a card: reject form.
    - Firmware: all of 0x90..0xAF rejected; the reject is status 0xFF over the rest of the status report
      (`FF00 4101 0100 0096` with a disc paused) [measured].
    - Native: rejects the same commands (system_bus.cpp:4054-4058 and the default at 4061), with status 0xFF
      over its own position report (`_cdMakeReport`, system_bus.cpp:2164-2171). Same shape; agrees. Listed so
      nobody "fixes" it. [native]

12. 0xE2 without a card: agrees (rejected, system_bus.cpp:4057). With a card the native has no card support at
    all, so 0xE0 subcode 1, 0xE2 and 0x93 never succeed there (firmware with a card: measured in auth_05).
    [native]

13. Agreements worth keeping (no change needed): periodic status during the check `20FF FFFF FFFF FFFF`
    (system_bus.cpp:2715-2717); answers to other commands during the check `FFFF FFFF FFFF FFFF`
    (3184-3190); E0 partition above 23 rejected (4003); audio first track gives 1 at once with EFLS (4016-4022);
    after the check the drive is disconnected and sent back to frame 150 (6535-6536); E1 layout CR1 = status,
    CR2 = result, CR3 = CR4 = 0 (4034). [measured, native]

### Found by the conformance suite (#208, 26-12-2026)

14. **The disc check's time.** On a disc without a Saturn header the firmware's check ends about 4.22 M cycles
    after E0 (2.35 M on a mode 2 first sector), with the bench's model drive. The native takes about 92 M (4.6 s):
    it waits `CD_AUTH_WAIT_CONSOLE_MS`, fitted to the console's 268 to 283 fields (cd_auth, #254).
    //? The console's figure is the drive's: the cases hold the bench's until the spec side decides.
15. **Partition p keeps the sectors it held before E0.** The native empties it. [measured] [native]

## drive: see [drive.md](drive.md)

Our native emulator's CD block is high level: it has no drive link, no frames, no reports and no
drive commands. Its drive is a state machine stepped once per sector's worth of time
(`_cdDriveStep`, `src/system_bus/system_bus.cpp` 2742-2933). The items below compare what the
host can observe: host status sequences, timing in sectors, retries and flags. Line numbers are of
`system_bus.cpp` as of 05-12-2026.

### Seek and read timing

1. **A seek takes the drive's time, and settles on two reports.** The firmware sends the seek, shows
   host status 0 then 4 for as long as the drive reports seeking, and shows 1 only after a settled
   report and a report at the target. Instead the native's `_cdInitSeek` (2549-2585) sets one step
   of seek whatever the distance (`seekRemaining = 1`, 2581), and `_cdDriveStep` (2772-2790)
   positions the pickup on the next step. [measured] [LW:drive]
2. **A data read lands early and loses two sectors to the lock.** The firmware sends a data read to
   the target minus 1, and takes no sector until two sector pulses have locked; the host status is
   4 until the target sector is taken, then 3. Instead the native goes from seek straight to
   playing at the target (`_cdPositionFrom`, 2778) and shows play after two sector steps
   (`sectorsAfterSeek`, 2817-2821) with no landing before the target. [measured] [LW:sector-reads]
3. **The speed follows the command, and Initialize's standard-speed bit.** The firmware asks for
   single speed on audio tracks and for data when Initialize's CR1 bit 4 is set, double speed for
   data otherwise, and the sector pulse is expected at the same rate. Instead `_cdCostSector`
   (2735-2738) picks the rate from the Q control's data bit only, and Initialize (case `0x04`,
   3239-3252) ignores bit 4. [measured]
4. **Resuming after a full buffer is a new read.** The firmware pauses the drive (`08`, host status
   1, BFUL) at 200 buffered sectors and, once sectors are freed, sends the read again for the next
   frame minus 1: host status 0, 4, then 3, a seek's time later. Instead `_cdVerifyResume`
   (2629-2638) flips the phase back to playing with no seek. [measured]
5. **The startup reads the TOC and seeks to frame 150, and raises no EFLS.** The firmware shows host
   status 0 from the first report until the drive is paused at frame 150, a time set by the
   drive's TOC read and seek, and raises only SCDQ. Instead `mountDisc` (1806-1813) runs a fixed
   "starting" phase of 150 sector steps, raises DCHG at the mount and EFLS at its end
   (`_cdDriveStep` 2755-2766). [measured]
6. **DCHG comes with the opening, not the closing.** The firmware raises DCHG (and EFLS) when the
   drive reports the tray open, and nothing but SCDQ when it closes on a disc. Instead the native
   raises DCHG at the mount (1813) as well as at Open Tray (3271), and a disc taken out
   (`ejectDisc`, 1817-1824) goes straight to host status 7, where the firmware shows 6 (tray open)
   and gives 7 only after the tray closes on no disc and the drive has searched. [measured]
7. **Open Tray waits for the drive.** The firmware shows host status 0 until the drive reports the
   tray open, then 6 with `ff` in the other status bytes. Instead case `0x05` (3263-3272) shows the
   open status at once. [measured]
8. **Pause is a drive command, and from a scan it is a seek.** The firmware sends `08` from play or
   pause and a seek to the current position from a scan; the host status is 1 only once the drive
   reports paused. Instead case `0x11` with `ffffff` (3344-3348) pauses in place at once, from any
   phase. [measured]
9. **The standby timer.** After every pause the firmware starts a timer (Initialize CR2 seconds,
   180 s by default) and then stops the disc with host status 2, keeping the position. Instead the
   native has no standby timer; Initialize's CR2 is not stored (3239-3252). [measured] [LW:drive]
10. **Track and index targets go to the index.** The firmware passes the index and the next track's
    start to the drive and takes the target reached at that track and index. Instead
    `_cdPositionFrom` (2529-2545) puts the pickup at the track's start for any index. [measured
    the command] [LW:drive for the target check]
11. **No disc: a drive request opens the tray.** With no disc the firmware answers any drive
    request by opening the tray (host status 0, then 6). Instead the native has no no-disc drive
    state; without a reader it reports no disc (2158) and drive commands do not open anything.
    [measured]

### Retries and errors

12. **Decoder errors follow Initialize's retry and correction counts.** The firmware retries a bad
    sector up to the retry count (host status 8 each time), then reports a read error (host status
    9, other bytes `ff`) and pauses; `0x80` retries without end; with correction on, a sector the
    correction finds whole is delivered. Instead `_cdDriveStep` (2892-2906) delivers every sector,
    and Initialize ignores CR4 (3239-3252). The native never shows host status 8, 9 or 10.
    [measured]
13. **Missing sectors are read again up to 16 times.** The firmware re-reads from one frame earlier
    each time, host status 8, and the 17th failure is a read error. Instead the native has no
    missing sector. [measured]
14. **A read that never locks fails after 150 reports.** About 1 s at double speed, host status 9.
    Instead the native always reads. [measured]
15. **A stopped or failed drive is fatal.** A stopped report while the firmware expects motion or a
    pause gives host status 10. Instead the native has no fatal state. [measured]

### The same in both

- A stop gives host status 2 with `ff` in the other status bytes (case `0x11` with 0, 3336-3343,
  and `_cdDriveStep` 2746). The firmware shows it after the drive's stopped report, the native on
  its next step. [measured]
- An audio sector takes a single-speed sector period in both (`_cdCostSector`, 2737). [measured]

## board: see [board.md](board.md)

Our native emulator models the CD block at a high level: no SH-1, no interface chip, no FIFO. What
the host can compare is the A-bus window: which addresses reach which register, what a word or a
longword access does, and how long it takes. Line numbers are of
`src/system_bus/system_bus.cpp` (and `system_bus.h`) as of 05-12-2026.

### Disagreements

1. **A word read of the data port at `0x25818000` is two A-bus cycles on a console.** The SCU made
   two 16-bit cycles (address bit 1 at 0, then 1) for a word read there, while a word write made
   one; the chip does not see address bit 1, so both cycles reach the data port. Instead the
   native's read at `0x05818000` takes one word of the transfer for a word read (`_mmioRead`
   5685-5686, `_cdReadDtr` 3075-3081). //? Whether the chip then gives two FIFO words and which the
   SH-2 receives is not settled: the capture's data was 0. [srg320:CDB/logs 40MHz/0x25818000 read
   word] [srg320:CDB/logs 40MHz/0x25818000 write word,0x25818004 write long] [LW:board]
2. **The data port's window at `0x25818000` is more than four bytes.** The connector carries only
   AA2..AA5 and AA12..AA14, so every CS2 address with AA12..AA14 at 0 reaches one of the chip's 16
   host registers by AA5..AA2: `0x25818008` is HIRQ, `0x25818018` CR1, and so on, as at
   `0x25890000`. Instead the native maps only `0x05818000..0x05818003`, to the data register, and
   only with a disc (5685, 6323); the rest of `0x0581xxxx` reads 0 as an unknown register (5697).
   The `0x0589xxxx` window decodes as the board does (`_cdDecodes` 1691-1694, `_cdRegister`
   1701-1704). [LW:board] [LW:host-commands] [srg320:CDB/logs 40MHz/0x25818004 read long]
3. **CD register accesses cost the SH-2 time.** On a console a word read of a command register took
   about 750 ns at the SH-2 (about 21 cycles at 28.6 MHz), a longword read of the data port about
   1 µs (about 28 cycles), with the SCU's posted writes about 130 ns each but a following read
   waiting for them (about 1 µs). Instead the native charges nothing for the A-bus: the wait table
   has no row for it ("Not measured, so charged nothing: ... the A-bus", 5210-5212; `WAIT_AREAS`
   5222-5236). [srg320:SCU/logs/CD register read word @85MHz] [srg320:SCU/logs/CD data read long
   @85MHz] [srg320:SCU/logs/CD registers write @85MHz] [srg320:SCU/logs/CD registers access @85MHz]
4. **The data port can hold the host.** On a console the chip asserts AWAIT on each data-port cycle
   (about 150 ns) and longer while its FIFO is empty, and the SH-1 refills the FIFO in bursts of 4
   or 5 words; a host reading faster than the refill waits. Instead the native's data register gives
   its next word at once (`_cdDtReadWord` 3048-3071), and 0 when no transfer is open (3051).
   //? What a console's data port returns when no transfer is open. [srg320:CDB/logs 40MHz/BUS-A
   read by DMA] [srg320:CDB/logs 40MHz/data transfer to host 100,101 (end)]

### Agreements checked (no action)

- **Register select.** The native picks the register by A5..A2 and ignores A1 (`_cdRegister`
  1701-1704); a host longword is two cycles to the same register, upper half first (5651-5656,
  6288-6292). A console's longword write at `0x2589800c` made two cycles at offsets `0x0c` and
  `0x0e`, which the chip cannot tell apart. [srg320:CDB/logs 40MHz/0x25898008 write word,0x2589800C
  write long] [LW:board]
- **Separate command and response latches** (`cdHostCr`, 1745) and **the response-read flag set by
  the host's CR4 read** (`resultsRead`, 1719): as the bench has them. [LW:board]
  [srg320:CDB/YGR.xlsx]
- **HIRQ**: the host clears with zeros (1732), the block sets; startup value `0x0be1`. [measured]
  [srg320:CDB/YGR.xlsx]
- **Startup time.** The native brings the block up 27 fields after CDON (`CD_BOOT_FIELDS`,
  `system_bus.h` 555; `_cdRelease` 2340-2343), drops host writes meanwhile and reads 0 (1713, 1728).
  The firmware takes commands about 433 ms after reset on the bench, 26 NTSC fields, a few
  percent more on a console; a command written earlier gets no answer and the response registers
  hold 0 until the signature. The same within a field. [measured]

## The conformance disc's limits

`sdk/tests/cd_conformance` (cheviman/saturn-fullset) runs the same cases from an SH-2 program. Two of them fail
there and pass in `cd_conformance`, for what the program takes between two accesses. Neither is a difference of
the native's, and their expected values stay.

- `connect-behind-a-reset-keeps-both-esel`: the program prints its time line over SCI between the first ESEL and
  the clear, about 1.27 million SH-2 cycles (47 ms). The second ESEL, some 1,100 cycles after the first, has
  risen by then and the clear takes both. The case without its `about` line passes on the disc.
- `send-replaced-command-does-not-run`: the program writes the second command's CR4 176 SH-2 cycles (about 131
  of the block's) after the first's. The replacement window ends at about 52 and from about 77 both commands
  run (interface.md 2), so both do: the runner's loop is what stands between them.

The disc prints the case's times and doesn't judge them.
