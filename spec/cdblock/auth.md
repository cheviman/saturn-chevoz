<!--
	Name:         auth.md
	Description:  Disc and MPEG card authentication (E0 E1 E2) and the MPEG commands (#180)
	Version:      0.1.1
	Created:      05-12-2026
	Modified:     31-12-2026 (0.1.1: the conformance suite on the bench, #208)
	Author:       Sebastian Toyos
-->
# Authentication: disc check, MPEG card check and the MPEG commands

What the host sees of group E (0xE0 Authenticate Device, 0xE1 Get Authentication Result, 0xE2 Get MPEG ROM),
of the disc check that 0xE0 subcode 0 runs (as the host and the drive see it), and of the MPEG commands
0x90-0xAF with and without a card.

Conventions:
- CR1..CR4 are the four command/response words. "Status byte" is the high byte of CR1 in an answer.
- "Status report" is the four-word answer that 0x00 Get CD Status would give at that moment: status byte, then
  the position fields. Most answers below are a status report with the status byte replaced.
- "Reject" is status byte 0xFF over the rest of the status report the firmware last built. With a disc in and
  nothing running it reads `FF00 4101 0100 0096` (for example); after reset with no disc, and while a request
  of this area runs, it reads `FFFF FFFF FFFF FFFF` [measured].
- Timings marked `[measured]` are the bench's ([README](README.md), "Sources"): cycles of the CD block's 20 MHz
  clock (1 cycle = 50 ns). Where a figure is paced by the drive, the text says so: those are the model drive's.
  The firmware's own timers (the 20 s limit, the 3.5 s delay) are the firmware's figures, not the drive's.

## The busy rule

While an 0xE0 request (either subcode) or an 0xE2 request runs, the firmware accepts only command 0x05 Open
Tray. Every other command, 0x00 Get CD Status included, is answered with the reject `FFFF FFFF FFFF FFFF`
and does nothing [measured: 0x00, 0x01, 0x10, 0x51, 0xE0, 0xE1 subcodes 0 and 1 during a disc check; 0x00
and 0xE1 during the card check and during 0xE2]. CMOK is still set for each of these answers. The rule ends
when the request completes, at the EFLS (disc) or MPED (card) that ends it.

0x05 sent during a disc check is accepted: its answer is a status report with status 0x00 BUSY
(`00FF FFFF FFFF FFFF` was seen), the tray opens, and the check ends at once (see 0xE0, Rejection and errors)
[measured].

The periodic status the firmware writes during a disc check (with SCDQ) reads `20FF FFFF FFFF FFFF`: the
periodic bit, status 0x00 BUSY, no position [measured].

## The authenticated state

The firmware keeps one result word for the disc and acts on it in two ways: 0xE1 subcode 0 reports it, and a
gate decides whether sectors from the drive reach the buffer partitions at all.

Delivery gate:
- After power-on or a CD block reset, sectors the drive reads do not reach any partition: a 0x10 read into a
  connected filter leaves the partition empty, although CSCT and PEND are still set as for a normal read
  [measured].
- The gate opens when an 0xE0 subcode 0 request starts with the drive ready (see the result 0 case below).
  It stays open when the check ends with result 1, 2 or 4 [measured for 2 and 4; for 1 by LW:disc-authentication,
  not checked: an audio track delivers no data sectors to test it with].
- It closes again when the check ends with result 3, when a check runs out of its 20 s before the header was
  recognized or after it, and when the drive stops during the check [measured: results 3 and the timeout;
  LW:disc-authentication for the rest]. An 0xE0 refused because the drive is not ready leaves it as it was
  [LW:disc-authentication].
- Opening the tray closes it, and a disc closed in afterwards is not delivered until a new 0xE0 [measured].
- Command 0x04 with the reset bit keeps it: after an accepted check and an 0x04 reset, a read is delivered
  [measured].

Result word (0xE1 subcode 0, CR2):
- Low byte: the result of the last disc check, 0 to 4 (values under 0xE1). 0 after power-on or a CD block
  reset [measured].
- High byte: 0x01 once a disc whose product number is `SEGASYSTEM` has passed the full check, otherwise 0x00.
  It stays 0x01 until the CD block is reset (power-on, the SMPC's SYSRES, CDOFF then CDON), whatever results
  follow (0x0103, 0x0104 were seen) [measured: kept by 0x04 reset, tray open, disc change; LW:disc-authentication
  for what clears it].
- Opening the tray (the drive reporting it open, by hand or after 0x05 with no request running) sets the low
  byte to 0 and keeps the high byte: 0x0004 becomes 0x0000, 0x0104 becomes 0x0100 [measured].
- 0x04 with the reset bit keeps both bytes [measured: 0x0004 and 0x0104 survive it].

Remembered maker (after a `SEGASYSTEM` disc):
- When a disc with product number `SEGASYSTEM` (header data bytes 0x20..0x29) passes the full check, the
  firmware remembers the first 8 bytes of its maker ID (header data bytes 0x10..0x17).
- From then on, any disc whose maker ID starts with the same 8 bytes is accepted from its header alone:
  no special seeks, no ring reads, result 4 after a fixed delay of about 3.5 s [measured: a third-party disc
  with failing seek answers, and one with no ring at all, both gave 0x0104 after 73.6 million cycles (3.68 s)
  from E0, with only the header read sent to the drive; a disc with another maker ID, `SEGA ENTERPRISES`,
  still took the full check and failed with 0x0103].
- Since every third-party disc's maker ID starts `SEGA TP `, a `SEGASYSTEM` disc of that maker opens the
  shortcut for every third-party disc [LW:disc-authentication].
- The memory lasts as long as the high byte above: 0x04 reset and tray changes keep it [measured].
- A `SEGASYSTEM` disc that also has a 30-track table of contents, read with a particular mix of lead-in
  reports, makes any maker ID pass the shortcut [LW:disc-authentication]. //? the lead-in report bit it weighs
  is unknown and the board's drive does not model it, so this was not checked.

## The disc check, as the host and the drive see it

Order of events for 0xE0 subcode 0 with partition p, on a disc that passes [measured, drive log]:

1. Ready test. If the drive is not ready (its status is BUSY, OPEN or NO DISC, as before the table of contents
   has been read), the request ends at once with result 0, EFLS, and nothing is sent to the drive. Measured
   with no disc after reset: EFLS 805 to 950 cycles after E0, by the point of the report period.
2. Data track test. If the first track's control field does not mark data, the request ends at once with
   result 1 and EFLS, nothing sent to the drive [measured: 893 cycles].
3. The gate opens and a 20 s timer starts.
4. Header read. One read is sent to the drive from the start of the data area, 00:02:00 (on a disc of several
   sessions, the start of the last session's first track [LW:disc-authentication], //? not checked: the board
   models one session). Filter p is set to pass a 15-frame range from there and is fed by the drive; each
   sector that arrives sets CSCT and goes into partition p.
5. Header scan. Each sector is tested in arrival order. A header is a mode 1 sector whose data starts with the
   16 bytes `SEGA SEGASATURN `. The first sector that is not mode 1 ends the request with result 2 at once
   [measured: a mode 2 first sector gave 2 after one sector, 2.35 million cycles]. If none of 15 sectors is a
   header, result 2 [measured: no header gave 2 after 15 sectors, 4.22 million cycles; a header in the 11th or
   15th sector passed, in the 16th gave 2]. Sectors that are not the header are released from the partition
   as they are scanned.
6. When the header is found, the sectors after it are released, the drive is disconnected from filter p, and
   the maker ID and product number are kept. If the remembered-maker shortcut applies, the request waits about
   3.5 s and ends with result 4 (above). Otherwise:
7. Special seeks. Four seeks of a kind used only here (the "ring seek"), one at a time. Each is answered by the
   drive with a report word and four report bytes. The first two go to two fixed positions, the third to a
   position a fixed distance beyond the first check position, the fourth to the first check position itself
   [measured, drive log]. //? The fixed targets and the distance belong to the check and are not written
   here: take them from the drive link of a real console during an E0. Scoring:
   - Seek 1's word must be within 18 of seek 0's word (signed difference, either way) [measured: 18 passes,
     19 fails, on both sides].
   - Seek 3's word must be within 20 of seek 2's word [measured: 20 passes, 21 fails].
   - Seeks 2 and 3 also test their bytes a, b, c, d: half of a, rounded down, is the least b may be, and
     the same holds for d against c (unsigned) [measured: b = a/2 rounded down passes, one less fails; d < c/2 on seek 3 fails]. Seek 0's
     and seek 1's bytes are not tested [measured].
   - A kept word of 0x8000 or more (seek 0 or seek 2) makes the pair fail whatever the second word is, because
     the kept word is taken as signed and the new one as unsigned [measured: 0x8000 twice failed; mechanism
     LW:disc-authentication].
   - A report word of 0x0000 or 0xFFFF is not scored: the same seek is sent again 206 frames further on, and
     after the third such answer the request ends with result 3 [measured: 3 tries 206 frames apart, also on
     seek 3; one or two retries followed by good answers pass].
   - Any failed test ends the request with result 3 at once, before the ring reads.
   - //? What a real drive measures to produce the word and bytes is unknown. A drive that cannot make these
     seeks, or a disc without the ring, has to be characterised on a console.
8. Ring reads. Three passes, each one read of 3 consecutive sectors at a check position, in increasing order
   [measured]. The three check positions change from one request to the next (taken from a free-running timer
   when the header is recognized); they lie inside the band of the disc where pressed Saturn discs are
   reported to carry a visible ring, roughly LBA 297,700 to 328,300, beyond the 63-minute data limit
   [LW:disc-authentication, community observation]. Filter p is set to a 3-frame range for each pass; each
   sector sets CSCT, goes into partition p and is released after it is examined. Scoring:
   - Each pass compares its three sectors against an expected pattern that depends on where the pass reads:
     the sectors are put back into the form the bytes had on the disc (the ECMA-130 CD-ROM scrambler applied
     again, then the three sectors interleaved into one frame stream), the stream is divided into 106 columns,
     and each column is compared with one bit of the expected pattern.
   - A pass is good when at least 85 of the 106 columns match; 84 is not enough [measured: 84 good columns in
     every row gave result 3, 85 gave 4]. The walk stops early after 11 bad columns in a row, keeping the count
     so far [LW:disc-authentication].
   - The disc is accepted when at least 2 of the 3 passes are good [LW:disc-authentication; measured only in
     the all-good, all-84 and all-bad (no ring) cases].
   - //? The expected pattern for each position, the column sizes, the per-column tolerance and the two byte
     values a set and a clear bit stand for are data the check carries. They are properties of real discs and
     are not written here: they must come from reading the ring of a real pressed disc on the console, not
     from this document.
9. Classification. Fewer than 2 good passes: result 3. Otherwise result 4; a `SEGASYSTEM` product number also
   sets the high byte to 0x01 and remembers the maker (above) [measured: 0x0104].
10. Extension. When an accepted disc's header names a disc extension (header data bytes 0xF8..0xFF nonzero),
    the firmware reads it before completing, still under the same 20 s timer, and the result stays 4 whatever
    happens [LW:extensions]. //? Not checked; whether any released disc carries one is unknown. This belongs
    to the extensions area.
11. Completion. Filter p's range and mode are cleared, the drive stays disconnected from every filter, the
    settings of command 0x04 that the check overrode are restored, the busy rule ends and EFLS is set once
    [measured: 31 answers no connection after E0 even when the host had connected the drive to another filter
    before; filter p's range 0x1234 frames became 0; partition p keeps sectors it held before E0 and none of
    the check's]. The drive is sent back to pause at 00:02:00 (status PAUSE at frame 150 0.1 s later on the
    bench) [measured].

The drive during the check:
- Every read and seek of the check asks for double speed [measured, drive log], whatever 0x04 set.
- The check's reads run with no R-W subcode, the maximum error correction effort and the firmware's retry
  limit for reads [LW:disc-authentication]; the settings 0x04 had are back after completion.
- The drive goes from the header read straight to the first special seek, without a pause command between
  [measured].
- A read error the drive cannot recover after the header, or a sector that never arrives, ends the check with
  result 3 [measured: sectors missing after the header area gave 3 after 30.4 million cycles (1.52 s)]. During
  the header scan, a read error counts the sector as scanned and the read is asked again from the next frame
  [LW:disc-authentication, not checked].

The 20 s limit:
- The timer starts at step 3 and runs 20 s (400,003,093 cycles measured from E0 to EFLS on the bench).
- Ending before the header is recognized gives result 0 [measured: header area missing]. Ending after it gives
  result 3 [measured: frames past the header area unreachable]. During an extension read it keeps result 4
  [LW:disc-authentication].
- //? A timer expiry that arrives as the check finishes is reported to overwrite a finished result with 3 and
  close the gate [LW:bugs-and-oddities]; whether a console ever gets that close to 20 s is unknown, and it was
  not reproduced here.

HIRQ during a check [measured]:
- CMOK for E0's own answer.
- CSCT once for each sector the check takes into partition p: the scanned header sectors and the ring sectors
  (11 on a passing disc: 1 header sector, then 3, 3 and 4 ring sectors; one sector more than asked can arrive
  at the end of a pass). None of them stay in the partition.
- SCDQ with every periodic status, as always.
- EFLS once, when the request ends, whatever the result.
- No ESEL, PEND, BFUL or DRDY from the check.
- DCHG, then EFLS, if the tray opens during the check.

What other discs give [measured unless marked]:

| Disc | Result | Board time |
| --- | --- | --- |
| Pressed Saturn disc (header, ring, good seek answers) | 4 | 16.9 M cycles (0.85 s) |
| Saturn header but no ring (a CD-R copy, a pressed disc without the ring) | 3, after all three passes | 16.8 M cycles |
| Same, maker remembered from a `SEGASYSTEM` disc | 4 (0x0104), from the header alone | 73.6 M cycles (3.68 s) |
| Seek answers 0x0000 or 0xFFFF three times | 3 | 7.2 M cycles (0.36 s) |
| Data disc without a Saturn header in its first 15 sectors | 2 | 4.2 M cycles (0.21 s) |
| First data sector mode 2 (Video CD and the like) | 2 | 2.35 M cycles (0.12 s) |
| First track audio | 1 | under 1,000 cycles |
| No disc, or drive not ready | 0 | under 1,000 cycles |

//? A CD-R in a real drive: what the drive answers to the special seeks, and whether it can reach and read the
ring band at all, is not known here. If the seeks fail, or the band cannot be read, the result is still 3
(unreadable sectors end in 3, unreachable ones at the 20 s limit in 3).

## Commands

### 0xE0 Authenticate Device

Parameters:
- CR1: bits 15..8 = 0xE0. Bits 7..0 not used.
- CR2: bits 7..0 = subcode: 0 = check the disc, 1 = check and load the MPEG card. Bits 15..8 not used
  [measured: CR2 = 0x0100 runs subcode 0].
- CR3: bits 15..8 = partition (and filter) number p for subcode 0, 0..23. Bits 7..0 not used.
- CR4: not used.

Answer: when accepted, the status report as 0x00 would give it at that moment, e.g. `0100 4101 0100 0096`
with the drive paused at 00:02:00, `00FF FFFF FFFF FFFF` after reset with no disc [measured]. The status byte is
the status before the request, not BUSY.

HIRQ: CMOK with the answer. Subcode 0: EFLS when the check ends, CSCT for each sector the check takes (above).
Subcode 1: MPED when the card request ends [measured]. Rejections set only CMOK.

Effects, subcode 0: the disc check above. The result is read with 0xE1 subcode 0 after EFLS.

Effects, subcode 1 (summary; card details are out of scope):
- The firmware runs its card checks: it sends a video sequence header through the card's video data request
  line, a few words through its audio data request line, and writes and reads back the card's memory. All
  checks run even after one fails [LW:extensions].
- When every check passes, it decodes the card's SH-1 code from the start of the card ROM (a length word,
  then encoded code of at most 20 KB) into its RAM and calls its entry. The code's first byte becomes the
  MPEG version that 0x01 reports [measured: 0x01's MPEG byte 0 before, the code's version byte 1 after].
- The outcome goes to the card status words read with 0xE1 subcode 1: low byte of CR2 = 2 when the checks
  passed, even if the code then failed to decode (the MPEG version then stays 0); a failed check sets CR2 to
  0x0001 and CR4 to 0 [measured: 0x0002 after a good load; failures LW:extensions, not checked].
- A failed check also discards card code loaded earlier [LW:extensions].
- Loaded card code is discarded again by the next disc that passes the check (0x01's MPEG byte back to 0,
  0x93 rejected as with nothing loaded, the 0xE1 subcode 1 CR2 cleared) [measured]. A failed or refused disc
  check keeps it [LW:extensions].

Data transfer: none. Subcode 0 moves sectors into partition p and releases them (above); nothing is left for
the host.

Rejection and errors (reject answer, nothing else happens) [measured]:
- While a request of this area runs (the busy rule).
- Subcode 2 or above.
- Subcode 0 with p above 23.
- Subcode 1 when no MPEG card was found at power-on.
- Either subcode while the card is on (0x93 turned it on).
- There is no WAIT answer: a drive that is not ready gives an accepted E0 that ends with result 0.

Errors during a subcode 0 check end it with a result (0xE1), never with an error status:
- Tray opened by hand during the check: DCHG, then EFLS, result 0 [measured at three points of the check].
- 0x05 during the check: DCHG, then EFLS; result 0 if the header had not yet been recognized, else 3, and that 3
  stays while the tray is open [measured]. (Unlike a tray opened after a check, which sets the low byte to 0.)
- The other errors are in the check description (results 0, 2, 3, timeouts).

Timing [measured, bench]:
- Answer: about 150-250 SH-1 instructions after CR4 is written, as for any command.
- Subcode 0: see the check and the table above. On the passing disc: first header sector 2.35 M cycles after
  E0, ring passes at 11.15 M, 13.82 M and 16.48 M, EFLS at 16.92 M (0.846 s). Each retried special seek adds
  about 1.6 M cycles. The 20 s limit and the 3.5 s remembered-maker delay are the firmware's own; the rest
  scales with the drive's seek and sector timing.
- On a console the whole disc check took 268 to 283 video fields (about 4.5 to 4.7 s) [console],
  against 0.85 s on the bench: the bench's seeks and reads are the model drive's. //? Which of its
  steps take the difference.
- Subcode 1: MPED 10.06 M cycles (0.50 s) after E0 with the board's card model; the card checks take nearly
  all of it. //? A real card's timing is unknown.

Sources: LW:disc-authentication, LW:host-commands (Group E), LW:extensions (MPEG card requests, Lifetime),
LW:bugs-and-oddities, [measured] (notes: auth_01, 02, 03, 04, 05, 06, 07, 08, 09, 10, 11, 12).

### 0xE1 Get Authentication Result

Parameters:
- CR1: bits 15..8 = 0xE1. Bits 7..0 not used.
- CR2: bits 7..0 = subcode: 0 = disc, 1 = MPEG card.
- CR3, CR4: not used.

Answer, subcode 0:
- CR1 = status byte << 8 (low byte 0x00). The status byte is the drive status as in a status report (for
  example 0x01 PAUSE, 0x03 PLAY just after a check, 0x06 OPEN, 0x00 BUSY) [measured].
- CR2 = result word: high byte 0x01 after a `SEGASYSTEM` disc (above), low byte the result.
- CR3 = 0x0000, CR4 = 0x0000.

Result values (low byte):

| Value | Meaning | When |
| --- | --- | --- |
| 0 | Not checked, or nothing to report | After power-on or a CD block reset; after the tray opens (by hand, or by 0x05 with no request running); E0 with the drive not ready or no disc; the tray opened by hand during a check; 0x05 or a drive stop during the header scan; the 20 s limit reached before the header was found [all measured] |
| 1 | Not a data disc | The first track's control field does not mark data [measured] |
| 2 | Not a Saturn disc | No header among the first 15 sectors of the data area, or a sector that is not mode 1 met before one [measured] |
| 3 | Refused | A special seek failed its test or got three unusable answers, fewer than 2 good ring passes, a read error or a missing sector after the header, the 20 s limit after the header, 0x05 during the check after the header [all measured] |
| 4 | Accepted | The full check passed, or the remembered-maker shortcut [measured] |

- The firmware also uses an internal value 0x11 (disc gone during the check), which it clears to 0 at once
  [LW:disc-authentication]; it was never seen by the host in these runs.

Answer, subcode 1 [measured]:
- CR1 = status byte << 8.
- CR2 = card status: high byte = outcome of the last 0xE2 (3 every page filed, 2 the buffer ran out of free
  sectors first, 1 a card check failed, 0 none since the last clear); low byte = outcome of the last 0xE0
  subcode 1 (2 checks passed, 1 a check failed, 0 none since the last clear). An 0xE0 subcode 1 whose check
  fails sets the whole word to 0x0001 [LW:extensions].
- CR3 = 0x0000.
- CR4 = pages filed by the last 0xE2. It is kept by later 0xE0 subcode 1 loads and by disc checks, and set to
  0 when a card check fails [measured: kept 0x00C6 across a load and an accepted disc; failure
  LW:extensions].
- Without a card, or before any request: `ss00 0000 0000 0000` [measured].
- An accepted disc sets CR2 to 0x0000 and keeps CR4 [measured].

HIRQ: CMOK only.

Effects: none. It does not end or change the busy rule and posts nothing.

Data transfer: none.

Rejection and errors [measured]:
- Either subcode while a request of this area runs: `FFFF FFFF FFFF FFFF`.
- Subcode 2 or above.
- Subcode 1 while the card is on. (Subcode 0 is accepted while the card is on.)

Timing: answered at once, about 115-230 SH-1 instructions after CR4 is written [measured].

Sources: LW:host-commands (Group E), LW:disc-authentication (Results, Classification), LW:extensions (MPEG card
requests), [measured] (auth_01, 02, 05, 06, 07, 08, 11, 12).

### 0xE2 Get MPEG ROM

Parameters:
- CR1: bits 15..8 = 0xE2; bits 7..0 = bits 23..16 of the first page.
- CR2: bits 15..0 of the first page. The first page (24 bits) is 0..0x7FF.
- CR3: bits 15..8 = filter number f, 0..23. Bits 7..0 not used.
- CR4: page count n. First page + n must not exceed 0x800.
- A page is 2048 bytes of the card ROM: page k is card ROM offset 0x5000 + 2048 k, so page 0 starts with the
  card's Saturn header [measured: pages 0 and 1 equal card ROM 0x5000..0x5FFF].

Answer: when accepted, the status report as 0x00 would give it (`00FF FFFF FFFF FFFF` was seen) [measured].

HIRQ: CMOK with the answer, MPED when the request ends [measured]. Each page filed is a delivery into a
partition like any sector, so BFUL comes when the buffer fills [LW:extensions].

Effects:
- The firmware first runs the same card checks as 0xE0 subcode 1. A failed check sets the high byte of the
  0xE1 subcode 1 CR2 to 1 and CR4 to 0 and keeps loaded card code [LW:extensions].
- Then, for each page from the first, it takes a free buffer sector, fills it as a 2352-byte sector of 24 zero
  bytes, the 2048 bytes of the page and 280 zero bytes (so it reads as a mode 0 sector), and files it through
  filter f as a host put would. The page reaches whatever partition filter f's chain sends it to [measured:
  filter 0 put 2 pages in partition 0; LW:extensions for the layout].
- When the free sectors run out, the pages filed so far stay and the request ends with outcome 2 [measured:
  250 pages asked, 198 filed with 198 free sectors, CR2 high byte 2, CR4 0x00C6]. Otherwise outcome 3 with
  CR4 = n [measured].
- The page source is not wrapped by the firmware; the card ROM repeats every 512 KB on the card's bus, so high
  pages read the card ROM from its start again [LW:extensions].
- The drive side keeps device 3 (the source the pages come from) paired with filter f after the request
  [LW:extensions]. //? Not checked.

Data transfer: none during 0xE2. The host reads the pages afterwards with 0x61 (get sector length 0 gives
exactly the 2048 page bytes) [measured with 0x61].

Rejection and errors (reject answer, nothing else happens) [measured]:
- No MPEG card found at power-on, or no card code loaded (MPEG version 0), or the card on.
- f above 23; first page above 0x7FF; first page + n above 0x800.
- While a request of this area runs.

Timing [measured, bench]: MPED 10.03 M cycles after 0xE2 for 2 pages, 12.36 M for 198 pages: the card
checks dominate, then about 12,000 cycles a page. //? A real card's timing is unknown.

Sources: LW:host-commands (Group E), LW:extensions (Get MPEG ROM, MPEG card requests), LW:mpeg-cards (ROM
layout), [measured] (auth_05).

### 0x90-0xAF MPEG commands

Parameters: CR1 bits 15..8 = the command. The parameter layouts follow Sega's MPEG functions; they matter only
with a card loaded and on, and belong to the MPEG area.

Answer and behaviour without a card [measured, every command 0x90..0xAF]:
- No MPEG card found at power-on: every command, 0x93 included, is rejected (`FFFF FFFF FFFF FFFF` after reset
  with no disc, `FF00 4101 0100 0096` with a disc paused at 00:02:00).
- Card found but no card code loaded: 0x93 answers `FF00 0000 0000 0000` (status 0xFF, the rest 0); every other
  command is rejected as above.
- Card code loaded but the card off (0x93 not yet sent): 0x93 turns the card on; every other command is
  rejected.

With the card on (summary; the card's own code is out of scope):
- 0x93 with CR2 bit 0 set turns the loaded card on: answer status report of the MPEG part
  (`0000 0000 0000 0000` was seen), MPED about 1,500 cycles later [measured]. With bit 0 clear it turns the
  card off; with bit 0 set while on it resets the card [LW:host-commands].
- 0x90, 0x91, 0x92 are answered by the firmware itself (MPEG status, MPEG interrupt flags, interrupt mask)
  [measured: 0x90 and 0x91 answered once on].
- 0x93, 0xAE, 0xAF are always the firmware's own.
- Every other command of 0x90..0xAF is routed into a table in the loaded card code. On the known cards, 0x95,
  0x99, 0x9B, 0x9C, 0x9E, 0x9F, 0xA2, 0xA3, 0xA4 and 0xA6 run firmware routines the card code points back to,
  and 0x94, 0x96, 0x97, 0x98, 0x9A, 0x9D, 0xA0, 0xA1, 0xA5 and 0xA7..0xAD run card code [LW:host-commands,
  LW:mpeg-cards].
- While the card is on: 0xE0 (both subcodes), 0xE1 subcode 1 and 0xE2 are rejected; 0xE1 subcode 0 still
  answers [measured].
- 0x04 with the reset bit turns the card off but keeps its code loaded (0x01's MPEG byte unchanged, 0x90
  rejected again, 0x93 needed again) [measured].
- //? Card code calls back into the firmware through a fixed interface (entry points and RAM it expects).
  A firmware that is to run the real cards' code has to offer that same interface. That is a separate spec
  (extensions area) and is not described here.

HIRQ: CMOK for every answer. With the card on, MPED, MPCM and MPST as the MPEG area describes.

Effects without a card: none.

Data transfer: none without a card.

Rejection and errors: as above.

Timing: answered at once, about 190-230 SH-1 instructions [measured].

Sources: LW:host-commands (Groups 9 and A), LW:extensions (Card activation, Lifetime), LW:mpeg-cards,
[measured] (auth_01, 05, 12).

## Command 0x01: what its MPEG fields reflect

(The command itself belongs to another area; only the fields this area drives.)
- CR2 high byte, the hardware flag: bit 1 set when an MPEG card was found at power-on, clear otherwise
  [measured: 0x0001 without a card, 0x0201 with one].
- CR3 low byte, the MPEG version: 0 until card code is loaded by 0xE0 subcode 1, then the first byte of that
  code (1 for the code used here). Kept by 0x04 reset and by 0x93. Back to 0 when a disc passes the check, when
  a card check for 0xE0 subcode 1 fails, or when the code fails to decode; and at CD block reset [measured:
  load, 0x04, disc; LW:extensions for the rest].
- The firmware does not compute it from the card; it is what the loaded code says.

## Firmware revisions

The four known revisions run the same authentication and card code; they differ in the version byte 0x01
reports [LW:firmware-revisions]. Measured on one revision only.
