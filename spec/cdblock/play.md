<!--
	Name:         play.md
	Description:  Moving and describing the disc: commands 02 03 05 10 11 12 20, status and report (#180)
	Version:      0.1.1
	Created:      05-12-2026
	Modified:     31-12-2026 (0.1.1: the conformance suite on the bench, #208)
	Author:       Sebastian Toyos
-->
# Moving and describing the disc

The host commands that read the disc's table of contents, move the pickup, play, seek, scan, open
the tray and read the subcode, as the host sees them through CR1-CR4, HIRQ and the periodic status
report. How the firmware talks to the drive is in drive.md; this file only says what reaches the
host.

Timings marked `[measured]` are the bench's ([README](README.md), "Sources"): cycles of the CD block's 20 MHz
clock (1 cycle = 50 ns). Where a figure is paced by the drive, the text says so: those are the model drive's.

## 1. Words used below

- **Status byte**: the high byte of CR1 in every answer and in the periodic report.
  - 0xff: the command was rejected.
  - Bit 7 (0x80): WAIT. The firmware cannot answer yet; the other words are the last known
    position.
  - Bit 6 (0x40): a data transfer is ready for this answer.
  - Bit 5 (0x20): set in the periodic report, clear in command answers.
  - Bits 3..0: the drive status.
- **Drive status**: 0 busy, 1 pause, 2 standby, 3 play, 4 seek, 5 scan, 6 tray open, 7 no disc,
  8 retry, 9 error, 10 fatal [LW:host-commands] [measured for 0-9].
- **Position words** (CR1 low byte to CR4), the same in the periodic report and in most answers:

  | Word | Bits 15..8 | Bits 7..0 |
  | --- | --- | --- |
  | CR1 | status byte | flags and repeat count |
  | CR2 | control/ADR of the current track | track number, binary |
  | CR3 | index, binary | FAD bits 23..16 |
  | CR4 | FAD bits 15..0 | |

  - CR1 low byte: bit 7 set while data sectors are being read; bits 3..0 the number of repeats
    already made by the current play [measured]. During a scan over data the byte is 0x00
    [measured].
  - When the position is unknown (tray open, no disc, stopped, startup TOC read) CR1 low byte to
    CR4 are all 0xff: `xxff ffff ffff ffff` [measured].
  - Track 0xaa means the lead-out [measured].
- **FAD**: frame address, 75 frames a second, 150 at time 00:02:00.
- **Play range**: the start, end and repeat limit kept from the last 10. Seeks and scans are judged
  against it too (section 9).
- **HIRQ bits** used here: CMOK 0x1, DRDY 0x2, CSCT 0x4, PEND 0x10, DCHG 0x20, EFLS 0x200,
  SCDQ 0x400.
- Sector period: 133,333 cycles at double speed, 266,667 at single speed (bench).

## 2. The periodic report

- With no command pending, CR1-CR4 hold the periodic report: status byte with bit 5 set, then the
  position words [LW:drive] [measured].
- A new report is written each time the drive reports to the firmware. In the bench that is
  once a sector period with a disc spinning, and once every 16.6 ms with the tray open, while the
  drive searches for a disc, or with no disc [measured]. //? A real drive's report rate in each
  state is not measured here.
- SCDQ is set with each new report [LW:drive] [measured].
- A command answer replaces the report until the next report overwrites it [measured].

## 3. Status transitions

What the host sees in the periodic report, as sequences of drive status [measured]:

| Action | Sequence |
| --- | --- |
| Disc goes in, tray closed | 0 with 0xff fields (TOC read), 0 at FAD 150 (seek), 1 at 150 |
| 10 play | 0 at the new start (about one report), 4 (seek), 3 (play), 0 for one or two reports at the end, 1 |
| 10 with repeats | as above; between plays 0, 0, 4, 3 again, the repeat count rising in CR1 low byte |
| 11 seek | 0, 4, 1 |
| 11 pause while playing | 0, 1 at the current frame |
| 11 stop | 0, 2 with 0xff fields |
| 12 scan from a pause | 0, 4, 5 |
| Pause held long enough | 1, then 2 with the position kept (section 10) |
| 05 open tray | 0 with 0xff fields, 6 |
| Tray closed on nothing | 0 with 0xff fields for about 3.24 s (bench's search), 7 |
| Read error | 4 for about 1.08 s, 0, 9 with 0xff fields (section 12) |
| Drive lands off target | 0, then 8 repeated while it re-reads, then on to 3 (section 12) |

- Status 10 (fatal) could not be produced on the bench. //? When it appears is known only
  from [LW:drive].

## 4. Interrupt flags in these commands

- **CMOK**: set when the answer is in CR1-CR4, as for every command.
- **DRDY**: set when a 02 or 20 transfer can be read, a few hundred cycles after CMOK (each
  command's Timing).
- **PEND**: set once when a play ends for good, and when any pause lands outside the play range
  with no repeat left (section 9). Not set by a stop or by an error [measured].
- **CSCT**: set for each data sector delivered by a play; not during audio [measured].
- **DCHG**: set when the disc goes away: the tray opens by command or by hand, or a drive request
  finds no disc [measured]. After 05 it comes about 1,800 cycles after CMOK, without waiting for a
  report; by hand, at the first report [measured]. Not set when the tray closes or at startup
  [measured].
- **EFLS**: after 05 it follows DCHG by about 10,000 cycles [measured]; when the tray is opened by
  hand it comes one report after DCHG [measured]. It marks that the file system state was reset. //? Whether EFLS
  can come later than one report on a real drive is not known.
- **SCDQ**: set at each periodic report (section 2).

## 5. Startup after a disc goes in

[measured, bench] [LW:drive]

1. Tray closes: status 0 with 0xff fields while the drive finds the disc and the firmware reads
   the TOC; about 6 reports in the bench.
2. Status 0 with the position of FAD 150 (track 1, index 1 on a disc whose first track is at 150)
   during the seek to 150; about 13 reports.
3. Status 1 at FAD 150. About 2.72M cycles from the close to the pause in the bench. A console took
   3.12 s from the signature to the pause [console]: the bench's drive is faster than a real one.

- If the first track starts after 150, the pause at 150 reports track 1, index 0 [measured].
- No DCHG and no EFLS at any step [measured].
- If the kept play range does not contain 150, the pause at 150 sets PEND (section 9) [measured].
- Drive requests (10, 11, 12, 05) sent before the drive's first report after power on are dropped:
  they answer, but nothing happens [measured].
- A drive request sent while the tray is open, or before the disc is read, is kept: after the close
  the TOC is read, the pickup seeks to 150, then the kept request runs [measured].
- While no TOC is held yet (before the first drive report and during the TOC read), 02 and 03
  answer WAIT: `80ff ffff ffff ffff`. During the seek to 150 they still answer WAIT, now with the
  position words: `8000 4101 0100 0096` [measured].

## 6. Commands

### 0x02 Get TOC

**Parameters**

- CR1 = 0x0200, CR2-CR4 = 0. Other bits are ignored. //? Not every bit was tried.

**Answer**

- CR1 = (0x40 | drive status) << 8 | 0x00, CR2 = 0x00cc (204 words), CR3 = 0, CR4 = 0
  [LW:host-commands] [measured].
- WAIT (`80..` with the position words) when no TOC is held yet (section 5) and while another
  transfer is still open [measured].

**HIRQ**

- CMOK, then DRDY when the words can be read.

**Effects**

- None on the drive or the play range.

**Data transfer**

- 102 longs (204 words, most significant word first). Each long's top byte is a control/ADR byte,
  as the disc's lead-in gives it [LW:host-commands] [measured].

  | Long | Content |
  | --- | --- |
  | 0..98 | Track 1..99: control/ADR << 24 \| start FAD. A track the disc lacks is 0xffffffff |
  | 99 | First track: control/ADR << 24 \| first track number << 16 \| two more bytes |
  | 100 | Last track: control/ADR << 24 \| last track number << 16 |
  | 101 | Lead-out: control/ADR << 24 \| lead-out FAD |

- Track numbers are binary (12 tracks gives 0x0c) [measured].
- Control/ADR bytes are passed as read, with any extra bits (pre-emphasis 0x11 kept) [measured].
- Longs 100 and 101 carry the control/ADR that the drive reports for those entries. The board
  model gives them the last track's, so a disc ending with audio shows 0x01 there [measured].
- The two low bytes of long 99 were 00 00 in every run. //? Per [LW:host-commands] one of them is
  the disc type from the lead-in; the bench always gives 0.
- Examples [measured]:
  - One data track at 150, lead-out 283,800: `41000096`, longs 1-98 `ffffffff`, `41010000`,
    `41010000`, `41045498`.
  - Two audio tracks at 150 and 4000, lead-out 9000: `01000096`, `01000fa0`, ..., `01010000`,
    `01020000`, `01002328`.
- Tray open or no disc: all 102 longs are 0xffffffff. The command is still accepted and the
  transfer still happens [measured].
- The host ends the transfer with 06 as usual.

**Rejection and errors**

- Never rejected in the runs.

**Timing** [measured]

- CMOK 190-400 cycles after the command (209-251 from an idle firmware); DRDY 419-758 cycles after
  CMOK.

**Sources**

- [LW:host-commands] [LW:drive] [measured].

### 0x03 Get Session Info

**Parameters**

- CR1 = 0x0300 | session; CR2-CR4 = 0.
- Session 0 asks for the whole disc; session n (1..) for session n.

**Answer**

- CR1 = drive status << 8, CR2 = 0.
- Session 0: CR3:CR4 = number of sessions << 24 | lead-out FAD. One session, lead-out 283,800:
  `0104 5498` [measured].
- Session 1 on a one-session disc: CR3:CR4 = first track number << 24 | (first track's start
  FAD - 150). First track at 300: `0100 0096` [measured]; first track at 150: `0100 0000`
  [measured].
- A session the disc lacks (2, 0x63, 0xff on a one-session disc): CR3 = 0xffff, CR4 = 0xffff
  [measured].
- Tray open or no disc: 0xffff 0xffff for sessions 0 and 1 [measured].
- WAIT before a TOC is held (section 5) [measured].

**HIRQ**

- CMOK.

**Effects**

- None.

**Data transfer**

- None.

**Rejection and errors**

- Not rejected for any session number tried (0, 1, 2, 0x63, 0xff) [measured].
- //? Multi-session discs: the bench cannot make one. Per [LW:host-commands] session 0 gives
  the session count and each session gives its first track and start. Not checked.

**Timing** [measured]

- CMOK 300-420 cycles after the command.

**Sources**

- [LW:host-commands] [measured].

### 0x05 Open Tray

**Parameters**

- CR1 = 0x0500, CR2-CR4 = 0.

**Answer**

- CR1 = drive status 0 << 8 | the old flags byte, CR2-CR4 the old position words [measured].

**HIRQ**

- CMOK at once.
- DCHG about 1,800 cycles later and EFLS about 10,000 cycles after it, at any point of the report
  period [measured].
- The report `20ff ffff ffff ffff` comes with the next periodic report, which may be before or after
  EFLS; CR1-CR4 keep the old words until then [measured].

**Effects**

- The tray opens. The periodic report then shows status 0 with 0xff fields, then 6 (OPEN) with
  0xff fields: `26ff ffff ffff ffff` [measured].
- The TOC is forgotten: 02 gives 0xffffffff longs and 03 gives 0xffff 0xffff [measured].
- 05 while the tray is already open answers `00ff ffff ffff ffff` and changes nothing; no second
  DCHG [measured].
- Closing the tray (the user, not a command) starts the startup of section 5, or the search that
  ends in 7 (no disc).
- Opened by hand during a play: DCHG at the first report, EFLS at the next one, status 0 with 0xff
  fields for about 2 reports, then 6 [measured].

**Data transfer**

- None.

**Rejection and errors**

- 05 is the one drive request taken while the firmware is busy with its own disc work
  [LW:host-commands]. //? Not measured.
- 05 before the drive's first report after power on is dropped (section 5) [measured].

**Timing**

- CMOK about 200-400 cycles. DCHG at the next report: up to one 16.6 ms frame in the bench.

**Sources**

- [LW:host-commands] [LW:drive] [measured].

### 0x10 CD Play

**Parameters**

| Field | Bits | Meaning |
| --- | --- | --- |
| Start | CR1 bits 7..0 : CR2 | 24 bits. Bit 23 set: bits 22..0 are a FAD. Bit 23 clear: CR2 = track << 8 \| index |
| Mode | CR3 bits 15..8 | Bit 7: do not move the pickup if it is already inside the new range. Bits 6..0: repeat |
| End | CR3 bits 7..0 : CR4 | 24 bits. Bit 23 set: bits 22..0 are a frame count. Bit 23 clear: CR4 = track << 8 \| index |

- Special values for start and end [LW:host-commands] [measured]:
  - 0xffffff: keep the current value.
  - 0 (both start and end, bit 23 clear): the default range, FAD 150 to the lead-out.
- Track form:
  - Index 0 in the end means the whole track: the play ends where the next track starts
    [measured].
  - A track above the last track is taken as the last track; as an end it means up to the
    lead-out [measured].
- Repeat (mode bits 6..0) [LW:drive] [measured]:
  - n = 0 to 14: the range plays n + 1 times.
  - 15: no end; the shown count stops at 14 (0x0e).
  - 0x7f: keep the repeat limit and the count already made (a count of 5 went on to 9).
  - 16 to 126: clear the count, keep the limit. Measured with 0x10 only; the rest is
    [LW:drive].

**Answer**

- CR1 = drive status 0 << 8 | old flags byte, CR2-CR4 the old position words [measured].

**HIRQ**

- CMOK.
- CSCT for each data sector delivered [measured].
- PEND when the play ends for good (below).

**Effects** [measured unless marked]

- The play range becomes start..end with the repeat limit, and the pickup seeks to the start.
  The report shows status 0 at the new start for about one report, 4 while seeking, then 3 with
  the FAD moving.
- Data tracks are read at double speed, audio at single speed.
- While reading data, CR1 low byte has bit 7 set and the reported FAD is the last frame delivered
  + 1. Audio shows the repeat count there.
- End of the play: one or two reports of status 0 at the end, then status 1 (pause) at the frame
  after the last one played. For a track range that is the next track's first frame (track 3 at
  FAD 20300 for a play of track 2).
- PEND: for audio, at the first report after the end (status 0 shown); for a data read, with the
  pause (status 1).
- Repeats: each new pass seeks back to the start (status 0, 0, 4, 3); the count in CR1 low byte
  goes 0, 1, 2, .... PEND only after the last pass.
- Keep-current encodings:
  - Start and end both 0xffffff: the current range plays again from its start.
  - Start 0xffffff, end given: the current start, the new end. With an end as a frame count, the
    count is taken from the current start.
  - End 0xffffff with a FAD start: the old end is kept as an absolute frame. If the new start is
    past it the range is empty (below).
- Empty range (start after end, by FAD or by track): the pickup seeks to the start, pauses there,
  and PEND is set.
- FAD start 0 with a frame count of 0 (bit 23 set on both): an empty range at 150: seek to 150,
  pause, PEND. Only start and end both 0 with bit 23 clear mean the default range.
- Mode bit 7 while already playing:
  - Position inside the new range: no seek, the play goes on and ends at the new end.
  - Position before the new start: pause where it is, PEND at the next report.
  - //? From a pause it was not tried.
- Mode bit 7 clear while playing: a seek to the new start, as from rest.
- A second 10 before the first one's first report replaces it; only the second runs.
- Past the lead-out:
  - A range running into the lead-out ends there: pause at the lead-out with track 0xaa
    (`01aa`) and PEND. (FAD 20990 for 50 frames with the lead-out at 21000 plays to 20999.)
  - A start at or past the lead-out: seek to the lead-out, pause, PEND.
- Into a pregap (index 0 of the next track):
  - A data read whose range runs into an audio track's pregap: data is delivered up to the last
    frame before the pregap. Then the play jumps over the pregap to index 1 of the audio track,
    drops to single speed and plays audio to the range end. PEND at the end.
  - An audio play running into a data track's pregap: jumps to the data track's index 1 and reads
    data from there with CSCT. The pregap's frames are never played.
  - //? On a real disc the pregap of a mode change has no readable sectors of the new kind; the
    jump is what the firmware does with the bench's Q. Not checked with other pregap
    lengths.

**Data transfer**

- None from the command. Data sectors go to the buffer as set by the sector-read commands.

**Rejection and errors**

- Start and end of different kinds (one a FAD, one a track), both nonzero: rejected, `ff00` with
  the old position words [measured] [LW:host-commands].
- Tray open: the answer is normal; status 0 briefly, then DCHG and EFLS and status 6 again. The
  request is kept and runs after the close (section 5) [measured].
- No disc (status 7): the answer is `00ff ffff ffff ffff`; then DCHG and EFLS and the tray opens
  (status 6) [measured].
- A 10 followed at once by 02 or 20 is lost (section 11).

**Timing** [measured]

- CMOK about 230-430 cycles.
- Bench: about one report at status 0, then a seek of about 9 sector periods at single
  speed or 16 at double, then play.
- First R-W pack after a 10: about 2.9M cycles (section 8).

**Sources**

- [LW:host-commands] [LW:drive] [LW:bugs-and-oddities] [measured].

### 0x11 CD Seek

**Parameters**

- Position in CR1 bits 7..0 : CR2, coded as the start of 10:
  - bit 23 set: a FAD;
  - bit 23 clear: CR2 = track << 8 | index;
  - 0xffffff: pause;
  - 0: stop.
- CR3, CR4: 0.

**Answer**

- CR1 = drive status 0 << 8 | old flags byte, CR2-CR4 the old position words [measured].

**HIRQ**

- CMOK. PEND when the pause lands outside the play range (section 9).

**Effects** [measured]

- **To a FAD**: status 0, 4, then 1 at the FAD. FAD 0 goes to 150. A FAD past the lead-out goes to
  the lead-out (track 0xaa) and sets PEND.
- **To a track and index**:
  - Track n index 1: the track's start.
  - Index 2 or higher: the firmware looks for that index in the Q. Track 3 index 2 landed at
    20400, where the index begins. The first report after the seek showed the track start with
    index 2, then the real position.
  - Index 0 of an audio track: lands on index 1, the track start.
  - Index 0 of a data track whose start is 300: lands at 300.
  - A track above the last track: the last track.
- **Pause (0xffffff)**:
  - While playing: status 0, then 1 at the current frame; the repeat count is kept.
  - While scanning: a seek back to the current frame, then 1.
  - From standby: a seek to the kept position, then 1.
  - From a stop: a seek to 150, then 1.
- **Stop (0)**: status 0, then 2 with the position unknown, `22ff ffff ffff ffff`. Command answers
  carry `00ff ffff ffff ffff` until the stop is reported and `02ff ffff ffff ffff` after it
  [measured].
- The play range is not changed by a seek. PEND is set only if the pause lands outside it with no
  repeat left.

**Data transfer**

- None.

**Rejection and errors**

- Not rejected for any position tried.
- A seek followed at once by 02 or 20 is lost (section 11).

**Timing** [measured]

- CMOK about 200-430 cycles. Bench: about one report at 0, a seek of about 9 sector periods
  at single speed, then 1.

**Sources**

- [LW:host-commands] [LW:drive] [measured].

### 0x12 CD Scan

**Parameters**

- CR1 = 0x1200 | direction: 0 forward, 1 backward. CR2-CR4 = 0.

**Answer**

- CR1 = drive status 0 << 8 | old flags byte, CR2-CR4 the old position words [measured].

**HIRQ**

- CMOK. PEND if the scan leaves the play range (below).

**Effects** [measured]

- Status 5 with the FAD jumping; track and index follow the disc's Q.
- From a pause: status 4 (seek) first, then 5.
- From a stop: a seek to 150, then the range check. If 150 is outside the range, it pauses there
  with PEND.
- Reaching the range end (forward) or the range start (backward): pause, PEND.
- Over data the CR1 low byte is 0x00 (no sector delivery during a scan).
- 11 0xffffff ends a scan (section on 11).
- The scan's speed is the drive's. The bench moves 15 frames a sector period; //? a real
  drive's scan rate is not measured.

**Data transfer**

- None.

**Rejection and errors**

- Direction 2 and 0xff: rejected, `ff..` with the old position words [measured].

**Timing** [measured]

- CMOK about 200-430 cycles.

**Sources**

- [LW:host-commands] [LW:drive] [measured].

### 0x20 Get Subcode

**Parameters**

- CR1 = 0x2000 | type: 0 the Q channel, 1 one R-W pack. CR2-CR4 = 0.

**Answer**

- Type 0: CR1 = (0x40 | drive status) << 8, CR2 = 0x0005, CR3 = 0, CR4 = 0 [measured].
- Type 1 with a pack ready: CR1 = (0x40 | drive status) << 8, CR2 = 0x000c, CR3 = 0, CR4 = flags
  [LW:subcode] [measured]:
  - bit 0: the pack still had errors after correction;
  - bit 1: packs were lost because the host read too late.
- Type 1 with no pack ready: WAIT with zeros, `8x00 0000 0000 0000`, x the drive status. This
  differs from the usual WAIT, which carries the position [measured].
- WAIT with the position words while another transfer is open [measured].

**HIRQ**

- CMOK, then DRDY.

**Effects**

- Type 1 takes the oldest pack from the queue.

**Data transfer** [measured]

- Type 0, five words:

  | Word | Bits 15..8 | Bits 7..0 |
  | --- | --- | --- |
  | 0 | control/ADR | track number, binary |
  | 1 | index, binary | relative frames bits 23..16 |
  | 2 | relative frames bits 15..8 | relative frames bits 7..0 |
  | 3 | 0 | absolute FAD bits 23..16 |
  | 4 | absolute FAD bits 15..8 | absolute FAD bits 7..0 |

- Relative frames, binary: frames since the track's start. In a pregap (index 0), and before track
  1, it counts down and reaches 0 at the last frame before the start.
- Example: at FAD 19900, in the pregap of audio track 2 (start 20000), the words were
  `0102 0000 0063 0000 4dbc`: control 0x01, track 2, index 0, 99 frames to go, FAD 19900.
- While playing the values move with the play. In standby they keep the last position. Stopped,
  tray open or no disc: all five words 0xffff.
- Type 1, twelve words: the 24 symbols of one pack, two per word, first symbol in the high byte
  [LW:subcode] [measured].
  - R-W packs are collected only after 04 turned on R-W subcode (CR1 bit 1). See
    section 8 here and 04 in [`interface.md`](interface.md#0x04-initialize-cd-block).
  - Four packs a sector reach the host.
  - Packs are corrected before they are queued (Reed-Solomon over the pack, [LW:subcode]). A pack
    that could not be corrected is still delivered, with CR4 bit 0 set.
  - Bits 7..6 of symbol 0 are always cleared; the test packs gave 0x09 there, damaged or not.
  - Queue: if the host reads nothing for 40 sector periods, the first pack read then has CR4 bit 1
    set. The packs that follow go on from the oldest one kept.
  - //? The queue's size in packs is not measured exactly; 40 unread sectors overflowed it.

**Rejection and errors**

- Type 2 or higher: rejected [measured].

**Timing** [measured]

- Type 0: CMOK about 216-431 cycles; DRDY about 613 cycles after CMOK.
- Type 1: the first pack about 2.9M cycles after a 10 in the bench (seek plus the firmware's
  pack sync).

**Sources**

- [LW:host-commands] [LW:subcode] [LW:bugs-and-oddities] [measured].

## 7. Requests while a transfer is open

- While a 02 or 20 transfer has not been closed with 06, a new 02 or 20 answers WAIT with the
  position words (for example `8100 4101 0100 0096`) [measured].
- Drive requests are still taken [measured]. //? Not tried for every command.

## 8. R-W timing

- R-W packs reach the host only while the disc turns under a play. The first pack after a 10 came
  about 2.9M cycles later in the bench: the seek, then the firmware finding the pack
  boundaries [measured]. //? A real drive's time to first pack is not measured.

## 9. PEND and the play range

- A pause sets PEND when it lands outside the play range and no repeat is left [measured]:
  - the end of a play (section 6, 0x10);
  - a seek (11) to a frame outside the range;
  - a scan crossing a range end;
  - the pause at 150 after startup when the kept range does not contain 150;
  - a play or seek clamped to the lead-out.
- A pause inside the range (an 11 pause, a seek inside the range) does not set it [measured].
- A stop (11 0) does not set it. An error (status 9) does not set it [measured].
- A pause (11 `ffffff`) sent while already paused outside the range does not set it again
  [measured: after a play past its end and after a seek outside the range].

## 10. Standby

- After a pause the firmware starts a timer. When it runs out, the drive spins down and the
  status goes from 1 to 2 with the position kept, for example `2280 ...` [measured] [LW:drive].
- The time is set by 04 CR2 in seconds; 0 means 180 s [LW:drive] [measured]:
  - 04 with CR2 = 3: standby 60.27M cycles (3.01 s) after the pause.
  - Default: 3,600,257,008 cycles (180.01 s) after the pause.
- The timer starts from a pause only. A stop goes straight to status 2 with the position unknown
  [measured].
- From standby, 11 0xffffff or a 10 seeks back and goes on [measured].

## 11. A request followed at once by 02 or 20

- A 10 or 11 followed at once by a 02 or a 20 type 0 can be lost. It depends on where in the report
  period they come: on the bench the request was lost when written 83 to 333 cycles before the next
  periodic report, and ran at every other point tried (57 of 59 tries ran, for 10 and for 11) [measured]. When
  it is lost:
  - the drive gets no command;
  - the status stays 0 with the old position, report after report (41 reports seen);
  - this lasts until the next drive request, which works normally.
- A host cannot know where it is in the period, so this is a risk after any 10 or 11. //? The window
  on a console.
- Controls [measured]:
  - 10 alone, and 10 followed at once by 03, run normally;
  - 10 followed by 02 after one report runs normally;
  - two 10s at once: the second runs.
- //? Not tried with 12 or with 20 type 1.
- Host rule that follows: after 10, 11 or 12, wait for one periodic report (SCDQ) before 02 or 20.

## 12. Errors and retries

- Read error: a play into frames the drive cannot find showed status 4 for about 1.08 s in the
  bench, then 0, then 9 with the position unknown (`29ff ffff ffff ffff`) [measured]. No
  PEND. The next 10 clears it and plays normally [measured].
- Retry: when the drive lands too late to read the first frame, the report shows 8 while the
  firmware asks for a re-read. In the bench with no early landing: status 0, then 8 for about
  14 reports, three times over, then 3 [measured] [LW:drive].
- //? How many retries the firmware makes before giving up on a landing, and what a real drive's
  landing error looks like, are in drive.md's area.

## 13. Open questions

- //? Multi-session 03 answers.
- //? The disc type byte in long 99 of the TOC.
- //? Status 10 (fatal).
- //? Which commands are refused while the firmware is busy with its own disc work, and with what
  answer. Per [LW:host-commands] only 05 is taken then; not measured.
- //? The rate of the periodic report and the scan speed on a real drive.
- //? Mode bit 7 of 10 from a pause.
