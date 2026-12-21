<!--
	Name:         drive.md
	Description:  The link between the SH-1 and the drive: frames, commands, reports, retries, timing (#466)
	Version:      0.1.0
	Created:      05-12-2026
	Modified:     05-12-2026
	Author:       Sebastian Toyos
-->
# The drive link

What passes between the CD block's SH-1 and the optical drive's own controller, and what the firmware
does with it: the wires, the frames, the reports and commands, the startup, how a seek or read is
judged done, what fails and what the host then sees, and how sectors come in from the decoder.

Inside the drive, a controller of its own handles the mechanism; the SH-1 hands it one command at
a time. The firmware never sees the laser or the motors: it sees a stream of reports and a stream
of sectors.

Host status below means the drive status the host reads in the high byte of CR1 (and in every
periodic status): busy is 0, paused 1, standby 2, play 3, seek 4, scan 5, tray open 6, no disc 7,
retry 8, error 9 and fatal 10.

## 1. The physical link

Five lines join the SH-1 to the drive connector, plus the shared reset [LW:board].

| Line | Direction | Use |
| --- | --- | --- |
| `COMCLK` | SH-1 to drive | Serial bit clock. The SH-1 is the clock master |
| `HDATA` | SH-1 to drive | Command bits |
| `CDATA` | Drive to SH-1 | Report bits |
| `COMREQ` | Drive to SH-1 | Byte strobe: a falling edge asks for one byte transfer |
| `COMSYNC` | Drive to SH-1 | Frame mark: low at the strobe of a frame's first byte, high for the others |
| `RESET` | Board to both | The board reset that resets the SH-1 resets the drive too |

- `CDATA`, `COMREQ` and `COMSYNC` have 4.7 kΩ pull-ups. One board revision puts about 300 Ω in
  series with `COMCLK` and `HDATA` [LW:board].
- Bytes move as 8-bit clocked synchronous serial, both ways at once: while the SH-1 shifts its
  command byte out on `HDATA` it shifts the drive's report byte in on `CDATA`, on the same 8 clocks.
- Rate: 50,000 bit/s, 20 µs a bit, 160 µs a byte (3,200 cycles of the SH-1's 20 MHz clock)
  [LW:drive] [LW:sh7034].
- Bit order: least significant bit first. //? This is how the SH-1's serial unit shifts in its
  synchronous mode; no capture of the line confirms it.
- The drive paces everything. Each falling edge of `COMREQ` makes the firmware start exactly one
  transfer, with the next command byte. The firmware never starts a transfer by itself.
- The byte the drive sent in transfer k is collected at the strobe of transfer k+1, without
  checking that the transfer has finished. The last byte of a frame is collected when its transfer
  completes. A strobe that comes while a byte is still shifting therefore
  hands the firmware a stale byte: the gap between strobes has to exceed a byte's 160 µs plus the
  firmware's answer time [LW:drive].
- The drive must have its own byte loaded before it strobes: the SH-1 clocks it out at once.
- On the 21-pin drives the controller's clock-synchronous serial port takes `COMCLK` as an external
  clock and signals each byte on its ready output [LW:board].
- The firmware also drives one output from the reports: the de-emphasis line to the audio DAC
  copies the Q control byte's emphasis flag while an audio track plays (track not 0),
  and is cleared otherwise, unless the MPEG card's audio owns it [LW:drive].

## 2. Frames

A frame is 13 byte transfers. Every frame carries a command out of the SH-1 and a report back
from the drive at the same time.

| Transfer | SH-1 sends | Drive sends |
| --- | --- | --- |
| 1 to 11 | Command bytes 0 to 10 | Report bytes 0 to 10 |
| 12 | Checksum of command bytes 0 to 10 | Checksum of report bytes 0 to 10 |
| 13 | Answer: `00` the drive's checksum matched, `01` it did not | Final byte: `00`, or anything else to have the same command sent again |

- Checksum, both ways: the 8-bit sum of bytes 0 to 10, inverted (`~sum & 0xff`) [measured].
- With nothing to send, the command is null: eleven `00`, checksum `ff` [measured].
- A command is sent once. The frames after it carry null commands until the firmware has another
  [measured].
- A command the firmware decides on goes out in the next frame that starts after the decision.
  With a report triggering it, that is the frame after the report's frame [measured: startup, TOC
  end, every seek].
- The drive's final byte not `00` makes the next frame repeat the same command bytes, as many
  times as the drive asks [measured: two `01` in a row, the TOC command went out three times].
- A report whose checksum does not match is dropped: the SH-1 answers `01` in transfer 13 and acts
  as if no report had come [measured: two bad reports, no reaction; the next good one is taken].
- `COMSYNC` low at a strobe inside a frame restarts the frame at byte 0. The checksum count is not
  restarted, so that frame's report fails its check [LW:drive].
- A frame whose first strobe comes with `COMSYNC` high is not a frame for the firmware: it shifts
  out zeros in all 13 transfers, and the next proper frame repeats the command sent in the frame
  before [measured]. //? Whether the report of such a frame is taken.
- After it sends a command, the firmware ignores the report that comes in the frame carrying the
  command, and treats the report after it as the first answer. Until then the host status reads 0
  (busy) [LW:drive] [measured: status 0 right after every request].

## 3. Reports

Each report has eleven bytes: status first, then ten more. Most reports carry the disc's Q subcode at the current
position, as the disc holds it.

| Byte | Position report | In the lead-in (TOC) |
| --- | --- | --- |
| 0 | Status | Status |
| 1 | Q control and ADR | Q control and ADR |
| 2 | Track number, BCD (`aa` in the lead-out) | `00` |
| 3 | Index, BCD | Point, BCD (`01`..`99` a track, `a0`, `a1`, `a2`, or `b0` with ADR 5) |
| 4 to 6 | Time in the track, minutes, seconds, frames, BCD | Lead-in running time |
| 7 | `00` | `00` |
| 8 to 10 | Absolute time, minutes, seconds, frames, BCD | The point's time, or for `a0`/`a1` a track number in byte 8 and for `a0` the disc type in byte 9 |

- The firmware turns the absolute time into a frame address as 4500 x minutes + 75 x seconds +
  frames. 00:02:00 is frame 150, the first frame of track 1 [LW:drive] [measured: reports at
  00:13:25 settle a seek to 1000].
- The status byte: bits 7 to 4 are the status code. Bit 2 set means bytes 1 to 10 hold a Q
  position; reports without it carry zeros there [LW:drive]. Bit 3 is counted separately for
  lead-in reports (disc authentication weighs the counts) and means nothing else to the firmware
  [LW:drive]. //? What bits 0, 1 and 3 mean to the drive. Bit 1 is set in the real drive's `36`,
  `12` and `02`.
- A real drive's report while reading data: `36 41 01 ..` with the absolute time in bytes 8 to 10
  [srg320:CDB/logs 40MHz/IRQH int.PNG] [srg320:CDB/logs 40MHz/DREQ0 (start).PNG].
- A real drive's reports `80`, `83`, `12` and `02` carry zeros in bytes 1 to 10 [LW:drive].

### Status codes

| Code | Meaning | What the firmware does with it |
| --- | --- | --- |
| 0 | Lead-in Q (TOC entry) | Collected while the TOC is read. Without bit 2 (a real drive sends `02` while it looks for a disc) it is not a TOC entry [LW:drive] |
| 1 | Stopped | While the TOC is read or the tray state is settling: start reading the TOC. While seeking, reading, playing, paused or scanning: fatal, host status 10, other status bytes `ff` [measured: `12` while paused]. Ignored in standby and stop |
| 2 | Seeking | Ignored, however long it lasts [measured] |
| 3 | Playing (audio or data) | A read has started; then the position while reading or playing |
| 4 | Paused | Settlement of a seek or a pause; the position while holding; the end of a scan |
| 5 | Scanning | The position while scanning |
| 8 | Tray or disc | Low nibble 0 tray open, 1 tray moving //?, 2 a disc found after the tray, 3 no disc, 8 to 15 drive error. See below |
| 9 | TOC end | Ends the TOC read with the sessions read so far |
| 11 | Ring-seek answer | Only after a ring seek (`02`): see disc authentication |
| 6, 7, 10, 12 to 15 | None known | Ignored [measured: `66`, `76`, `c6`, `d6`, `e6`, `f6` while paused change nothing] |

- Codes the firmware does not expect in its current state are ignored, not errors: `06`, `26`,
  `36`, `56` and `96` while paused changed nothing [measured]. Only code 1 and code 8 act in every
  state.
- Code 8, low nibble 0 to 2 or 4 to 7 while a disc is known: the disc is gone. The firmware
  forgets the TOC and the position, raises DCHG (and EFLS), and the host status becomes 6 with
  `ff` in the other status bytes [measured: `80`]. Low nibble 3 or 8 to 15 in a moving or paused
  state: host status 10 [LW:drive].

## 4. Commands

| Byte | Contents |
| --- | --- |
| 0 | Command code |
| 1 to 3 | Frame address, binary, big-endian. For `03`: byte 1 the session number |
| 4 | Index, for a track-and-index target |
| 5 to 7 | For a track-and-index target: the start frame of the next track, or the lead-out after the last track |
| 8 | Track number, binary, for a track-and-index target |
| 9 | `00` |
| 10 | Speed: 1 single, 2 double, 0 for commands that stop the disc |

| Code | Purpose | Sent when | Byte 10 |
| --- | --- | --- | --- |
| `00` | Null | Nothing to send | 0 |
| `02` | Ring seek, with a frame address | Disc authentication's seeks | 2 |
| `03` | Read the TOC of session n (byte 1) | After the first report, after the tray, for the next session of a multi-session disc | 2 [measured] |
| `04` | Stop | Host Seek (`11`) with position 0 | 0 [measured] |
| `05` | Standby | The standby timer expires after a pause | 0 [measured] |
| `06` | Play or read from a position | Host Play (`10`); a read sent again (retry, full buffer freed, lost position) | By track type |
| `08` | Pause where it is | Host pause; end of the play range; full buffer; a read given up | By track type |
| `09` | Seek to a position and pause there | Host Seek (`11`) with a position; the seek to the disc's start after the TOC; a pause asked while scanning or stopped | By track type |
| `0a`, `0b` | Scan forward, backward | Host Scan (`12`) | By track type |
| `0c` | Open the tray | Host Open Tray (`05`); any drive request while there is no disc | 0 [measured] |

- Byte 10 by track type: 2 for a data read and for anything on a data track; 1 on an audio track;
  1 for data too when the host's Initialize (`04`) asked for standard speed (bit 4 of the CR1 low
  byte) [measured: `06 .. 02`, audio `09 .. 01`, after `04` with that bit `06 .. 01`]. Whether the
  drive takes byte 10 as its speed is not known [LW:drive]. //? The firmware also expects the
  sector pulse at the matching rate, so in practice it must be.
- Frame targets: 0 becomes 150, `ffffff` the lead-out [LW:drive].
- A data read is sent one frame before its target: Play from 2000 sends `06 00 07 cf` (1999)
  [measured]. A read sent again sends the next frame it still needs, minus 1, adjusted as in
  section 7 [measured]. Seeks and audio plays send the target itself [measured].
- Track and index targets (`06` and `09`). The full form fills five fields: where the track
  begins (bytes 1 to 3), the index wanted (byte 4), where the following track begins, or the
  lead-out if none follows (bytes 5 to 7), and the track number (byte 8). The firmware uses it for
  every index of an audio track (asking index 0 there becomes index 1), and on data tracks only
  for index 2 and up. Data tracks at index 0 or 1 get a plain frame target, the track's first
  frame [measured: seek track 2 index 1 sends `09 00 27 10 01 00 2e e0 02 00 01`; track 3
  index 0 sends index 1 with the lead-out in bytes 5 to 7; track 1 index 1 sends `09 00 00 96`].
  //? How the drive finds an index above 1.
- `0a`/`0b`: byte 1 is 1 when the scan starts from a settled seek or pause, otherwise 0 [LW:drive]
  [measured: 0 from play].

## 5. Startup

### After reset

- After reset the SH-1 does not answer strobes until its link is set up, about 0.4 s after reset on
  a real board. A real drive starts strobing about 0.1 s after reset and sends about 20 frames of a
  single strobe each meanwhile [LW:drive]. The firmware must not depend on those frames.
- Until the first valid report the firmware drops the host's drive requests (all but a reset
  Initialize) and the host status is 0 [LW:host-commands].
- The first valid report decides [measured for `46`, `80` and `83`]:

| First report | Host status | Next |
| --- | --- | --- |
| `80` tray open | 6 | Wait for the tray |
| `81` | 0 | Wait for the tray //? what a drive means by it |
| `83` no disc | 7 | Wait |
| `88` to `8f` | 10 | Fatal |
| Anything else | 0 | Send `03`, session 1: read the TOC |

### Reading the TOC

- After `03` the drive reads the lead-in and reports its Q entries, one per report, over and over.
  The firmware collects reports with bit 2 set and track byte 0 [LW:drive] [measured].
- ADR 1, points 1 to 99: the track's control/ADR and its start frame (bytes 8 to 10). Point `a0`:
  the first track number (byte 8, BCD) and the disc type (byte 9). Point `a1`: the last track
  number. Point `a2`: the lead-out's start frame [LW:drive] [measured].
- ADR 5, point `b0`: a further session exists. `03` with the session number raised by one goes
  out next. Once a `b0` has been seen, the TOC read ends only at a report with status code 9
  [LW:drive].
- Entries with any other ADR or point are tallied but not stored [LW:drive].
- Completion needs four things: `a0`, `a1` and `a2` all received, a last-track number no smaller
  than the first-track number, and an entry for each track in that span. One exception: a
  disc-type `0x10` disc whose single track is data skips the track entries [LW:drive]. The order
  the entries arrive in does not matter [measured: complete after reports `01`, `a0`, `a1`, `a2`].
- For a disc of several sessions the TOC the host gets spans them all: its first track comes from
  session one, its last track and lead-out from the final session [LW:drive].
- Status codes 3 and 5 while the TOC is read are fatal (host status 10) [LW:drive].

### The seek to the start

- With the TOC complete the firmware sends `09` to frame 150 at double speed, in the frame after
  the report that completed it [measured]. On a multi-session disc the seek goes to a later
  session's start plus 150 [LW:drive]. //? The exact rule for discs of three or more sessions is
  in LW's guide and not checked here.
- The host status stays 0 through the TOC and this seek. The drive reports seeking (code 2), then
  paused with a position. The first paused report settles the seek; the next report at the target
  makes the host status 1, at frame 150, track 1, index 1 [measured: `0100 4101 0100 0096`].
- The startup raises no host interrupt flag besides SCDQ with each status [measured].
- Drive requests the host makes during the TOC read are answered (the busy status clears) and the
  last one is kept; it is carried out right after the seek to the start settles. Open Tray acts at
  once [LW:drive] [measured: a seek asked while the tray was open ran after the close, the TOC and
  the startup seek].

### The tray

- Host Open Tray (`05`): the firmware sends `0c`. The host status is 0 until the drive reports
  `80`; then it is 6, with `ff` in the other status bytes, DCHG and EFLS are raised and the TOC is
  forgotten [measured]. A tray opened by hand gives the same on the `80` report [measured].
- While the tray is open, a drive request makes the firmware send `03` (which an open drive does
  not obey) and keep the request. The host status goes to 0, and back to 6 at the next `80`
  report [measured].
- The tray closes on a disc: on the first report that is not `80`, `81`, `83` or `88`..`8f` the
  firmware sends `03` and runs the startup above. Closing raises no DCHG [measured: with a drive
  that reports paused at 150 right after the close]. //? What a real drive reports between the
  close and its first position: `82` is taken as "disc found, read the TOC".
- The tray closes on no disc. A real drive reports `12` for two frames, `02` for about 3.2 s while
  it looks for a disc, then `83` [LW:drive]. The firmware sends `03` at the first `12` (the drive
  does not obey it), keeps host status 0 through the search and sets 7 at `83` [measured].
- With no disc, any drive request (Play, Seek, Initialize without reset) makes the firmware send
  `0c`. Host status: 0 at once, then 6 once the drive reports `80` [measured: Play].
- After reset with the tray open the first report is `80`: host status 6. After reset with an
  empty closed tray it is `83`: host status 7 [measured].

## 6. Moving: seek, play, pause, stop, scan

### Seek (host `11` with a position)

1. `09` with the target goes out in the next frame. Host status 0, then 4 (seek) while the drive
   reports code 2 [measured].
2. The first paused report (code 4) with a position settles the seek [measured].
3. Arrival: a frame target counts as reached once a reported frame equals or exceeds it; a track
   target, once the reported Q track and index equal or exceed the requested pair. Then host status 1 [measured: frame
   target; LW:drive for the track target].
- There is no time limit. A drive that reports seeking forever leaves the host status at 4
  forever [measured: 3 s]. Only disc authentication has a time limit of its own, 20 s for its
  whole check [LW:drive].
- A seek from a stopped drive is sent as is, with no command to start the motor first
  [measured].

### Play and read (host `10`)

1. `06` goes out: the target for audio and track forms, the target minus 1 for a data read
   [measured]. Host status 0, then 4.
2. The drive reports seeking, then code 3 (playing) from where it lands. The first code 3 report
   means the read has started: for a data read the firmware starts taking sectors (section 8)
   [LW:drive] [measured].
3. The position then follows each report: a report with a position gives the frame; a report
   without one moves a known frame on by one [LW:drive]. //? So the firmware assumes one report per
   sector while reading.
4. The target is reached when the last sector taken (data) or the reported frame (audio) reaches
   it. Host status 3 [measured].
- Before the target, each report counts. The 150th report without reaching the target is a read
  error: host status 9 with `ff` in the other status bytes, and `08` [measured: a drive whose
  sector rate the firmware cannot lock to reported 150 playing reports, then the error, about
  1 s at double speed].
- A reported frame that goes backwards, or jumps more than 75 frames ahead, sends the read again
  from the frame before the jump plus 30, with host status 8 [LW:drive]. //? Not run.
- At the end of the play range (the frame count of a frame play, or the end track and index) the
  firmware sends `08`; once the drive reports paused the host status becomes 1 and PEND is raised
  [measured: Play of 10 frames from 2000 ends with `08` after frame 2010's report].
- When a play runs into the pregap (index 0) of a track whose type differs from the one playing
  (data after audio, or audio after data), the firmware restarts the play at that track's start
  [LW:drive].
- While it plays, the firmware never times out: a drive that loses its place and reports seeking
  leaves the host status at 3 with no sectors and no error [measured: 3 s]. //? What a real drive
  does at a place it cannot read.

### Pause (host `11` with `ffffff`, or Initialize without reset)

- From play or read, or when already paused: `08`. The host status is 1 from the drive's paused
  report [measured].
- From scan: `09` to the current position, then paused as after a seek [measured].
- From standby or stop: a seek to the last target [LW:drive]. //? Not run; a stop forgets the
  target, so what a pause asked after a stop seeks to is open.

### Stop (host `11` with 0)

- `04`. The drive reports `12`; host status 2 with `ff` in the other status bytes [measured].

### Standby timer

- Each time the drive comes to a pause, a timer starts: the seconds given in CR2 of the host's
  Initialize, or 180 s when none was given. When it runs out the firmware sends `05`; host status 2,
  with the position kept [measured: 2 s gave `05` exactly 2 s after the pause; LW:drive for the
  default]. Any other command cancels it [LW:drive].
- PEND for a finished play range is raised as this timer starts [LW:drive].

### Scan (host `12`, 0 forward, 1 backward)

- `0a` or `0b`. Host status 5. Reports are code 5 with a position [measured].
- Asked from pause or standby, the scan waits: the firmware first seeks to a frame target and
  sends the scan command after that seek arrives [LW:drive].
- A scan that crosses from data to audio or back is sent again (new speed byte). Past the play
  range the drive is paused. Code 4 from the drive ends the scan where it is [LW:drive].
- How far the drive moves per report while scanning is the drive's own. //?

### Full buffer

- When 200 sectors wait in the buffer the firmware sends `08`, raises BFUL and the host status
  becomes 1 [measured].
- When the host frees sectors, the firmware sends `06` again for the next frame it needs, minus 1.
  The host status goes 0, 4, then 3 when the drive is back at that frame [measured: 200 buffered,
  50 deleted, `06 00 08 97` for 2200].

## 7. Errors and retries

| Event | What the firmware does | Host sees |
| --- | --- | --- |
| Report checksum wrong | Answers `01`, drops the report. No count, no limit | Nothing [measured] |
| Drive's final byte not `00` | Sends the same command again. No limit | Nothing [measured] |
| No frames at all | Waits. No timeout | The status of the moment, 0 if a request was pending [measured: 3 s silence] |
| Unknown or unexpected status code | Ignored | Nothing [measured] |
| Code 1 (stopped) while moving, reading or paused | Fatal | 10, other bytes `ff` [measured] |
| Code 8 low nibble 3 or 8..15 while moving | Fatal | 10 [LW:drive] |
| Code 8 otherwise | Disc gone | 6, DCHG [measured] |
| Seek never settles | Waits | 4 forever [measured] |
| Read: 150 reports without reaching the target | Read error, `08` | 9, other bytes `ff` [measured] |
| Read: sectors out of sequence (missing) | Sends the read again, up to 16 times, from one frame earlier each time; the 17th failure is a read error and `08` | 8 during each retry, then 9 [measured: 17 `06` commands, about 2.9 s] |
| Read: decoder error in a sector | By the retry count set by Initialize (CR4 low byte): see below | 8 during retries, 9 at the end [measured] |
| Drive loses its place mid-read | Nothing | 3 forever [measured] |

- After a fatal status the firmware stays there. //? What leaves it: an Initialize with reset, or
  the tray, is the likely way; not run.
- A read error ends with the drive paused at the position reached. //? Whether the host status 9
  stays until the next drive request; in the runs it stayed.
- Retry count from Initialize [LW:sector-reads] [measured for 0 and 3]:
  - 0: the first bad sector is a read error (status 9, `08`).
  - n from 1 to 15: the sector is read again up to n times (each time `06` to that sector minus 1,
    host status 8), then a read error. With bit 6 also set, the sector is delivered as it is
    instead of the error.
  - `0x80`: read again without limit.
  - `0xff`: keep the setting.
- Error correction count (Initialize CR4 high byte): `0x80` turns correction off, so decoder errors
  go straight to the retry rule. Otherwise mode 1 and mode 2 form 1 sectors with errors go through
  P and Q correction first, and the correction's result decides, not the decoder status: a sector
  the passes find whole is delivered [LW:sector-reads] [measured: a sector with decoder status
  `0x01` and intact data, delivered with correction on and retry count 0, a read error with
  correction off].
- Errors in a form 2 sector do not stop it: it goes to the host as read, except when Initialize
  bit 3 is set, which applies the retry rule to form 2 too [LW:sector-reads].

## 8. Sectors from the decoder

The decoder in the interface chip receives the drive's data stream, finds each sector's sync,
raises a sector-header pulse (an interrupt to the SH-1) and offers the sector for DMA with a decoder
status word.

- Locking on. When a data read starts, the firmware enables the sector pulse and waits for two
  pulses one sector period apart: 13,333 µs ± about 11 µs at single speed, 6,667 µs ± about 5.6 µs at
  double speed [LW:sector-reads]. Those first two sectors are not taken [measured: the two sectors
  after the landing are never moved]. A pulse train outside the tolerance never locks, and the read
  ends with the 150-report error [measured: a sector period 1.25% long]. Once locked the pulse is
  not checked again until the next read [LW:drive].
- Each sector after the lock is moved by DMA: the 2,340 bytes from the header on; the 12 sync bytes
  are not kept [LW:sector-reads] [measured: 1,170 words a sector].
- Headers. The header's time (BCD) gives the sector's frame. Sectors must follow each other by one.
  Before the target the firmware lets sectors pass (up to 48 frames before it); the sector at the
  target starts delivery; a sector past the target, or one out of sequence, sends the read again
  (section 7) [LW:sector-reads].
- The lock eats two sectors, so the drive has to arrive ahead of the target for the read to work
  at once: arriving some frames early leaves those two sectors before the target. A drive that
  arrives exactly where it was sent misses the target, and the firmware keeps re-sending the read
  until one attempt arrives early enough [LW:drive]. A real drive lands before it: the first sector DMA of a read on a console
  came with the drive reporting 00:01:72, three frames before track 1 [srg320:CDB/logs 40MHz/DREQ0
  (start).PNG]. //? Where a real drive lands for other targets.
- Decoder status checks, by the sector's mode [LW:sector-reads]:

| Sector | Error bits |
| --- | --- |
| Mode 1 | `0x01`, `0x20` |
| Mode 2 form 1 (submode bit 5 clear) | `0x02`, `0x20` |
| Mode 2 form 2 (submode bit 5 set) | `0x04`, `0x20` (`0x20` alone when the sector's EDC word is 0) |
| Other modes, or mode 2 with the subheader check off (Initialize bit 2) | `0x20` |

- Mode 2 sectors have their two subheader copies compared first, unless Initialize bit 2 is set;
  copies that differ go to the retry rule [LW:sector-reads].
- The firmware does not check the EDC itself [LW:sector-reads].
- //? What each decoder status bit reports in the chip, and what decoder status bit 6 means (the
  firmware rewrites the header's mode byte with the mode seen at the lock when it is set)
  [LW:sector-reads].
- Audio plays take no sectors. With R-W subcode asked for by Initialize bit 1, the subcode is
  collected instead [LW:drive].

## 9. Timing

| What | Value | Source |
| --- | --- | --- |
| Bit rate | 50,000 bit/s, 160 µs a byte | [LW:drive] [LW:sh7034] |
| Strobe spacing the firmware tolerates | More than about 170 µs; at most what lets 13 strobes fit in one frame period | [LW:drive] (from runs of the firmware, not hardware) |
| Frame period, tray open, no disc, looking for a disc | 16.6 ms (about 60 a second), reference JVC drive | [LW:drive] |
| Frame period with a disc turning | //? not measured on hardware. On the 21-pin drive the `COMSYNC` line is reported to pulse at 60 Hz with the drive idle and at the disc's rate while playing | [LW:board] |
| Power-on | Reset is released about 0.8 s into power-on. Strobes begin about 0.1 s after the release; the SH-1 answers its first frame about 0.4 s after the release | [LW:drive] |
| Empty tray closed | `12` two frames, `02` about 3.2 s, then `83` | [LW:drive] |
| Sector period | 1/75 s single speed, 1/150 s double; lock tolerance about ±0.084% | [LW:sector-reads] |
| Read start limit | 150 reports, about 1 s at one report a sector at double speed | [measured] |
| Missing-sector retries | 16 re-reads, then error | [measured] |
| Standby | Initialize CR2 seconds, 180 s by default | [LW:drive], [measured] for 2 s |
| Seek | The drive's own; the firmware sets no limit | [measured] |
| Disc authentication | One 20 s limit over its whole check, header reads, four ring seeks and three passes | [LW:drive] |

- The firmware keeps no clock of its own for the drive. Apart from the standby timer, it counts
  reports. So everything above that is counted in reports scales with how often the drive reports.

## 10. Open questions

- //? Bit order on the wire (taken as least significant bit first).
- //? Report status bits 0, 1 and 3, and what `81` and `82` mean to a drive (no real drive has been
  seen sending them).
- //? How often a real drive starts frames while a disc turns, and how far its reports lag its
  sectors.
- //? What a real drive reports after its tray closes on a disc, before its first position.
- //? Whether the drive takes byte 10 as its speed.
- //? Where a real drive lands for a read, how long its seeks take, how it finds an index above 1,
  how far it moves per scan step.
- //? What a real drive does at a sector it cannot reach or read (here: reports seeking forever).
- //? What the ring-seek report's word and bytes measure (disc authentication's area).
- //? How the firmware leaves the fatal status.
