<!--
	Name:         buffer.md
	Description:  Sector buffer, filters, partitions and connections: commands 30-32 40-48 50-56 60-67 (#180)
	Version:      0.1.1
	Created:      05-12-2026
	Modified:     31-12-2026 (0.1.1: the conformance suite on the bench, #208)
	Author:       Sebastian Toyos
-->
# Sector buffer, filters, partitions and connections

What the host sees of the CD block's sector buffer: how sectors from the disc or from the host reach
it, how filters sort them into partitions, and the commands `30..32`, `40..48`, `50..56` and `60..67`.

Timings marked `[measured]` are the bench's ([README](README.md), "Sources"): cycles of the CD block's 20 MHz
clock (1 cycle = 50 ns). Where a figure is paced by the drive, the text says so: those are the model drive's.

## The model

### The buffer

- The buffer holds 200 sectors as the host sees it. `50` answers 200 free sectors when every
  partition is empty, and 200 is the most sectors the partitions can hold together [measured].
- Each buffered sector is kept whole, 2352 bytes, whatever its source. What a get sends of it is
  chosen by the get sector length (`60`).
- A sector is in exactly one place: free, on its way in from the disc, or at some position of one
  partition. Deleting it (`62`, `63`, `48`, a move that no filter takes) makes it free again.
- The buffer counts as full when 200 sectors are in partitions. The sector that makes it 200 sets
  BFUL (`0x0008`). This holds for every way a sector arrives: from the disc, from a put (`64`), a
  copy (`65`) or a move (`66`) [measured]. BFUL is set again each time the count reaches 200
  again; it is not repeated while the count stays at 200 [measured].

### Filters and partitions

- There are 24 filters and 24 partitions, numbered 0..23. Every command that names a filter or a
  partition rejects 24 and above (REJECT) [measured: `41`, `40`, `46`, `48`, `51`, `52`, `55`, `61`,
  `62`, `64`, `65`, `66`].
- A partition is a queue. New sectors join at its end. Positions count from 0 at the oldest sector.
- A filter has one input, a true output and a false output.
  - The true output names a partition or nothing.
  - The false output names another filter (or the filter itself) or nothing.
  - Several filters may send their true output to the same partition [measured].
  - The input has at most one source at a time: the drive (`30`), another filter's false output
    (`46`), or the sectors of a put (`64`) or of a copy or move (`65`, `66`) aimed at this filter.
    Giving a filter a new source disconnects the old one [measured]: `30` to a filter cuts the false
    output that fed it, `46` pointing a false output at the filter the drive feeds leaves the drive
    connected to nothing (`31` answers `ff`), and a put, copy or move through the drive's filter
    also leaves the drive connected to nothing, after the command too.
- After startup (and after `48` with every flag): each filter's range, subheader condition and mode
  are 0, filter n's true output is partition n, its false output is nothing, the drive is connected
  to nothing (`31` answers `ff`) and every partition is empty [measured].

### How a sector travels

1. A sector enters at a filter: the filter the drive is connected to for a sector from the disc,
   the filter named by `64` for a put, the filter named by `65`/`66` for a copy or move.
2. The filter tests it (below). If it passes, it goes to the end of the partition the true output
   names. If that output names nothing, the sector is freed.
3. If it fails, it goes to the filter the false output names and is tested again there. If the false
   output names nothing, the sector is freed.
4. A sector no filter takes is freed at once; the host sees it only as a CSCT (for a disc sector),
   as `32` answering `ff`, and as no change in the counts [measured].

Chains of any length work [measured: three filters]. Because a filter's input has one source, a
chain cannot loop back on the filter the sector entered at: pointing a false output back at that
filter disconnects the source that fed it.

### What a filter tests

The mode byte (`44`) chooses the conditions. All chosen conditions must hold.

| Mode bit | Condition |
| --- | --- |
| 0 | Subheader file number equals the filter's file number |
| 1 | Subheader channel number equals the filter's channel number |
| 2 | Subheader submode AND submode mask equals the submode value |
| 3 | Subheader coding information AND coding mask equals the coding value |
| 4 | Inverts the result of bits 0..3 taken together |
| 5 | Stored and read back by `45`; no effect on filtering |
| 6 | The frame address is in the range: start <= FAD < start + count |
| 7 | Not stored. In `44` it initializes the filter instead (see `44`) |

- The result is: (bit 6 clear, or the FAD in range) AND (bits 0..3 result, inverted when bit 4 is
  set). With bits 0..3 the result is the AND of the chosen ones, so bit 4 gives NOT (all of them)
  [measured: file+channel with bit 4 passes a sector that misses either one].
- Bit 4 never inverts the range [measured: modes `0x50` and `0x40` select the same sectors; mode
  `0x51` passes sectors in range whose file differs].
- Bit 4 alone, or with only bit 6, has no effect [measured: mode `0x10` passes everything].
- Mode 0 (and mode `0x20`) passes every sector [measured].
- A range count of 0 passes nothing; start 0 with count `ffffff` passes every sector [measured].
- The FAD is the one in the sector's header, bytes 12..14 in BCD MSF: M * 4500 + S * 75 + F. It is
  what the sector says, not where the drive was. A put sector whose header the put left as zeros
  has FAD 0 [measured].
- The subheader is bytes 16..19 (file, channel, submode, coding) when the header's mode byte
  (byte 15) is 2. For any other mode byte the subheader compares as four zero bytes, so a mode 1
  sector passes "file 0", "channel 0" and masked tests whose value is 0 [measured: mode 1 and mode
  0 sectors]. //? Whether the second subheader copy (bytes 20..23) is ever tested is not measured;
  only the first is known to be used [LW:sector-buffer].

### Sectors from the disc

- During a play of a data track the drive hands one sector per sector period to the buffer. At
  double speed the bench delivers one every ~133,300 cycles (1/150 s); the first arrives
  ~2.3 to 2.5 million cycles after `10` on the bench (the seek) [measured].
- Every data sector that the read takes sets CSCT (`0x0004`), including sectors that no filter
  takes and sectors dropped because disc authentication has not run yet [measured]. When CSCT is
  set the sector is already in its partition: `51` and `50` already count it [measured].
- Only the sectors from the read's first frame on are delivered, in order. Sectors the drive passes
  before reaching the first frame are not [measured: the first sector of every play was the start
  frame].
- Audio tracks put nothing in the buffer and set no CSCT [measured].
- Before disc authentication (`E0`) has run on the disc, every sector is dropped, and the drive's
  connection is cleared: `31` answers `ff` after such a play, and the host must send `30` again
  [measured]. After authentication (result 2 measured, a disc without a Saturn header) sectors
  reach the filters. When the delivery opens and closes is in the disc authentication area.
- Sectors the host puts (`64`) do not depend on authentication: puts work with no disc at all
  [measured].

What reaches the buffer when the decoder flags a sector (the host's view; the decoder and the drive
are in the sector reads area):

- A form 2 sector (mode 2, submode bit 5) flagged as bad is delivered with its errors [measured].
- A mode 1 or form 1 sector flagged as bad is first repaired with its own parity, then re-read as
  the retry count of `04` (CR4 low byte) allows [LW:sector-reads]. When it still fails: with bit 6
  of that retry byte set it is delivered, otherwise the read stops with a read error: the status
  becomes 9 (ERROR), no PEND is set, the sectors before it stay delivered and neither it nor any
  later sector is [measured with ECC off and retry counts 0, 2 and `0x42`]. //? A sector the
  parity really repairs was not measured: the probe's sectors carried no valid parity.
- A sector with a decoder error that applies to every mode is handled the same way [measured:
  status `0x20` on a mode 1 sector].
- A missing sector (the drive finds nothing there) makes the firmware re-read; after its attempts
  it ends with the same read error [measured]. A sector out of order is re-sought, not delivered
  [LW:sector-reads].

### The full buffer and the drive

- The sector that makes the count 200 sets BFUL, and then its CSCT: on that sector BFUL comes
  first [measured].
- The drive pauses. Right after BFUL the status still reads PLAY (3); within the next sector period
  it reads PAUSE (1), with the frame of the next sector not yet delivered [measured].
- As soon as the host frees any sector (`62`, `63`, `48`, a move into nothing), the drive seeks
  back and goes on from that next sector. It delivers until the count is 200 again (BFUL again) or
  the play ends (PEND). No sector is lost or repeated across the pause [measured: 250 and 300
  sector plays through two and three pauses, partitions checked sector by sector].
- Freeing one sector lets exactly one more in, then BFUL again [measured].
- The first sector after a resume arrives ~2.35 million cycles after the freeing command on the
  bench (the seek) [measured].
- `64` and `65` ask for free sectors and answer WAIT while the buffer cannot hold them; `66` works
  in a full buffer [measured].

### Sector layout and sector lengths

A buffered sector is the 2352 bytes of a raw CD sector:

| Bytes | Mode 1 | Mode 2 form 1 | Mode 2 form 2 |
| --- | --- | --- | --- |
| 0..11 | Sync | Sync | Sync |
| 12..15 | Header: M, S, F in BCD, mode byte | Header | Header |
| 16..23 | User data begins at 16 | Subheader, twice: file, channel, submode, coding | Subheader, twice |
| 24.. | User data | 2048 bytes of user data | 2324 bytes of user data |

Form 2 is mode byte 2 with submode bit 5 (`0x20`) set. //? For a sector from the disc, bytes 0..11
are not known to be the sync: the read fills the sector from byte 12 on, and a get with length 3
sends whatever bytes 0..11 hold [LW:data-transfer]. Not measured.

`60` sets a get length and a put length, 0..3 each.

| Length | Get sends, per sector | Put takes, per sector |
| --- | --- | --- |
| 0 | Mode 1: 2048 bytes (`0x400` words) from byte 16. Mode 2 form 2: 2324 bytes (`0x48a` words) from byte 24. Any other mode byte (mode 2 form 1, mode 0, or a header left as zeros): 2048 bytes from byte 24 | 2048 bytes (`0x400` words), written from byte 24 |
| 1 | 2336 bytes (`0x490` words) from byte 16 | 2336 bytes, written from byte 16 |
| 2 | 2340 bytes (`0x492` words) from byte 12 | 2340 bytes, written from byte 12 |
| 3 | 2352 bytes (`0x498` words) from byte 0 | 2352 bytes, written from byte 0 |

- Each get length was checked by getting back put sectors and disc sectors, byte for byte, and with
  `52` [measured].
- Before taking the host's words a put clears bytes 0..23 of each of its sectors. So with put
  length 0 the header and subheader are zero (FAD 0, mode 0), with length 1 the header is zero,
  with length 2 the sync is zero, and only length 3 keeps a header and subheader the host wrote
  [measured]. A put sector with a zero mode byte gets 2048 bytes from byte 24 at get length 0.
- Words travel most significant byte first [measured].

## The commands

Common rules:

- The answer of the setting commands (`30`, `40`, `42`, `44`, `46`, `48`, `52`, `55`, `60`, `62`,
  `65`, `66`) is the standard status answer: the same four words `00` would give at that moment
  [measured]. The answers of the reading commands carry the plain status code (CR1 high byte) and
  their own fields.
- REJECT: CR1 high byte `ff`, the other bytes those of the standard status answer [measured: with
  a disc `ff00 4101 0100 0096`; with no disc the status answer is `00ff ffff ffff ffff`, so all four
  words read `ffff`]. A rejected command changes nothing.
- WAIT: the standard status answer with bit 7 set in the status byte (`8100 ...` with a disc,
  `80ff ffff ffff ffff` without) [measured]. A command answered WAIT is not carried out; the host
  sends it again later.
- Special values: a position of `ffff` means the last sector of the partition, and a count of `ffff`
  means every sector from the position to the end. So position `ffff` with count `ffff` is the last
  sector alone, and position `ffff` with count 2 waits [measured with `52`, `61`, `62`; `54`, `55`,
  `65`, `66` accept position `ffff` as the last].
- Position and count checks (`52`, `61`, `62`, `63`, `65`, `66`): an empty partition, a position at
  or past the count, a count of 0, or a position plus count past the end answer WAIT [measured].
- The settings and searches (`40`, `42`, `44`, `46`, `48`, `52`, `55`) are carried out after the
  answer, one at a time. One sent before the previous one has been taken answers WAIT [measured:
  `44` right after `40`, `55` right after `52`]. Likewise for `61..64` among themselves (`62` right
  after `62`) and for `65`/`66` (`66` right after `65`) [measured]. `60` right after `48` is
  accepted [measured]. So is `30` right after `44`, `46` or `48`: it is not answered WAIT and is
  carried out after them [measured].
- Data commands (`61`, `63`, `64`, with `02`, `20`, `73`) answer WAIT while a transfer is open,
  until `06` [measured]. Every other command of this area is accepted while a transfer is open:
  `30`, `40`, `48`, `52`, `54`, `55`, `60`, `62`, `65`, `66` [measured].
- The firmware only sets interrupt flags, never clears them [LW:host-commands]. A host waiting for
  DRDY, ESEL, EHST or ECPY clears it before sending the command.

### 0x30 Set CD Device Connection

Parameters
- CR1: `0x30` << 8. CR2: unused.
- CR3: bits 15..8 the filter the drive feeds, 0..23, or `ff` for none. CR4: unused.

Answer
- The standard status answer.

HIRQ
- CMOK, then ESEL when the connection is made.

Effects
- Connects the drive to the filter, replacing the filter's previous source: a filter whose false
  output pointed at it loses that output (`47` answers `ff` for it) [measured].
- `ff` disconnects the drive; its sectors then go nowhere (they still set CSCT).
- Connecting to the filter that a put, copy or move used gives that filter back to the drive.

Data transfer
- None.

Rejection and errors
- A filter from 24 to `fe`: REJECT [measured].
- Accepted while a transfer is open [measured].

Timing
- CMOK ~300..450 cycles. ESEL ~880..1240 cycles from the CR4 write with the drive idle, up to ~2400
  while a disc read runs [measured].

Sources
- [LW:host-commands], [LW:sector-reads], [measured].

### 0x31 Get CD Device Connection

Parameters
- CR1: `0x31` << 8. CR2..CR4: unused.

Answer
- CR1: status code << 8. CR2: 0. CR3: bits 15..8 the filter the drive feeds, `ff` for none; bits
  7..0 zero. CR4: 0.

HIRQ
- CMOK.

Effects
- None. The connection reads `ff` after startup, after `48` with bit 5, after a play before
  authentication, after `46` points a false output at the drive's filter, and after a put, copy or
  move through the drive's filter [measured].

Data transfer
- None.

Rejection and errors
- None.

Timing
- CMOK ~185..310 cycles [measured].

Sources
- [LW:host-commands], [measured].

### 0x32 Get Last Buffer Destination

Parameters
- CR1: `0x32` << 8. CR2..CR4: unused.

Answer
- CR1: status code << 8. CR2: 0. CR3: bits 15..8 the partition the last sector from the drive
  reached, `ff` when it reached none or before any sector; bits 7..0 zero. CR4: 0.

HIRQ
- CMOK.

Effects
- None. The value follows sectors from the drive only, including the sectors disc authentication
  reads (after `E0` it names the partition the check read into) [measured]. A last sector that no
  filter took gives `ff` [measured]. It is the partition, not the filter: with filter 0's true
  output on partition 5 it answers 5 [measured].

Data transfer
- None.

Rejection and errors
- None.

Timing
- CMOK ~185..340 cycles [measured].

Sources
- [LW:host-commands], [measured].

### 0x40 Set Filter Range

Parameters
- CR1: bits 7..0 start FAD bits 23..16. CR2: start FAD bits 15..0.
- CR3: bits 15..8 filter; bits 7..0 count bits 23..16. CR4: count bits 15..0.

Answer
- The standard status answer.

HIRQ
- CMOK, then ESEL once stored.

Effects
- Stores the start and count. They act only while mode bit 6 is set.

Data transfer
- None.

Rejection and errors
- Filter 24 or more: REJECT. WAIT while a previous setting is not yet taken [measured].

Timing
- CMOK ~245 cycles, ESEL ~620..730 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x41 Get Filter Range

Parameters
- CR1: `0x41` << 8. CR2: unused. CR3: bits 15..8 filter. CR4: unused.

Answer
- CR1: status code << 8 | start bits 23..16. CR2: start bits 15..0.
- CR3: filter << 8 | count bits 23..16. CR4: count bits 15..0 [measured].

HIRQ
- CMOK.

Effects
- None.

Data transfer
- None.

Rejection and errors
- Filter 24 or more: REJECT [measured].

Timing
- CMOK ~205..355 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x42 Set Filter Subheader Conditions

Parameters
- CR1: bits 7..0 channel number.
- CR2: bits 15..8 submode mask; bits 7..0 coding mask.
- CR3: bits 15..8 filter; bits 7..0 file number.
- CR4: bits 15..8 submode value; bits 7..0 coding value.

Answer
- The standard status answer.

HIRQ
- CMOK, then ESEL once stored.

Effects
- Stores the six values. Each acts only while its mode bit is set (0 file, 1 channel, 2 submode,
  3 coding). The field order was confirmed by filtering sectors: CR1 low byte is the channel and
  CR3 low byte the file [measured].

Data transfer
- None.

Rejection and errors
- Filter 24 or more: REJECT. WAIT while a previous setting is not yet taken.

Timing
- CMOK ~245 cycles, ESEL ~730 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x43 Get Filter Subheader Conditions

Parameters
- CR1: `0x43` << 8. CR2: unused. CR3: bits 15..8 filter. CR4: unused.

Answer
- CR1: status code << 8 | channel. CR2: submode mask << 8 | coding mask.
- CR3: filter << 8 | file. CR4: submode value << 8 | coding value [measured].

HIRQ
- CMOK.

Effects
- None.

Data transfer
- None.

Rejection and errors
- Filter 24 or more: REJECT.

Timing
- CMOK ~215..370 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x44 Set Filter Mode

Parameters
- CR1: bits 7..0 mode (table under "What a filter tests").
- CR2: unused. CR3: bits 15..8 filter. CR4: unused.

Answer
- The standard status answer.

HIRQ
- CMOK, then ESEL once stored.

Effects
- Bit 7 clear: stores the mode byte as given, bit 5 included [measured].
- Bit 7 set: initializes the filter instead: range start and count 0, the six subheader values 0
  and mode 0, whatever the other bits [measured: `0x81` leaves mode 0]. The connections are kept.

Data transfer
- None.

Rejection and errors
- Filter 24 or more: REJECT. WAIT while a previous setting is not yet taken [measured].

Timing
- CMOK ~245 cycles, ESEL ~730..840 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x45 Get Filter Mode

Parameters
- CR1: `0x45` << 8. CR2: unused. CR3: bits 15..8 filter. CR4: unused.

Answer
- CR1: status code << 8 | mode. CR2: 0. CR3: filter << 8. CR4: 0 [measured].

HIRQ
- CMOK.

Effects
- None.

Data transfer
- None.

Rejection and errors
- Filter 24 or more: REJECT.

Timing
- CMOK ~315..355 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x46 Set Filter Connection

Parameters
- CR1: bits 7..0 flags: bit 0 set the true output, bit 1 set the false output.
- CR2: bits 15..8 the true output's partition, `ff` for none; bits 7..0 the false output's
  filter, `ff` for none.
- CR3: bits 15..8 filter. CR4: unused.

Answer
- The standard status answer.

HIRQ
- CMOK, then ESEL once connected.

Effects
- Flag bit 0: the true output goes to the partition, or to nothing for `ff`. Other filters feeding
  the same partition keep it [measured].
- Flag bit 1: the false output goes to the filter, or to nothing for `ff`. That filter's previous
  source is disconnected: the drive (`31` then answers `ff`) or another filter's false output
  [measured]. The filter itself is allowed [measured: `47` answers it].
- Flags 0: nothing changes; ESEL is still set [measured].

Data transfer
- None.

Rejection and errors
- Filter (CR3) 24 or more: REJECT.
- A partition or filter in CR2 from 24 to `fe` rejects only when its flag bit is set; the other
  byte is not checked [measured].
- WAIT while a previous setting is not yet taken.

Timing
- CMOK ~260..390 cycles, ESEL ~740 (flags 0) to ~1200 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x47 Get Filter Connection

Parameters
- CR1: `0x47` << 8. CR2: unused. CR3: bits 15..8 filter. CR4: unused.

Answer
- CR1: status code << 8. CR2: true output's partition << 8 | false output's filter, each `ff` for
  none. CR3: filter << 8. CR4: 0 [measured].

HIRQ
- CMOK.

Effects
- None.

Data transfer
- None.

Rejection and errors
- Filter 24 or more: REJECT [measured, `ff` too].

Timing
- CMOK ~225..380 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x48 Reset Selector

Parameters
- CR1: bits 7..0 flags.
- CR2: unused. CR3: bits 15..8 partition (used only with flags 0). CR4: unused.

Answer
- The standard status answer.

HIRQ
- CMOK, then ESEL when done.

Effects
- Flags 0: empties the partition in CR3; its sectors become free [measured].
- Any nonzero flags: the partition in CR3 is ignored, even 24 and above [measured], and each set
  bit acts, in this order [LW:sector-buffer]:

| Bit | Effect |
| --- | --- |
| 0, 1 | Nothing [measured] |
| 2 | Empties every partition [measured] |
| 3 | Disconnects every partition's reader: an open get stops at its next sector (below); a running copy or move ends with error 1 (`67`). The sectors stay [measured] |
| 4 | Initializes every filter: range, subheader values and mode 0. Connections are kept [measured] |
| 5 | Disconnects every filter's input: the drive (`31` answers `ff`) and every false output, since each false output is the input of the filter it names (`47` answers `ff` for them) [measured] |
| 6 | Every filter's true output goes back to the partition of the same number [measured] |
| 7 | Every false output goes to nothing; the drive stays connected [measured] |

- Flags `0xfc` restore the startup state of filters, connections and partitions [measured].
- An open get cut by bit 3 (or by 52 at get length 0): `06` answers the words moved while the host is
  still inside the current sector (`00006a` after 100 words) and `ffffff` once the firmware has gone
  for the next one (after 1024 words) [measured].
- A copy or move that has not started is not cut: with 48 written right after 66's answer (within
  about 300 cycles) all 60 sectors moved and `67` answered 0; from 1,000 cycles on it was cut and
  answered 1 [measured].
- Freeing sectors this way lets a drive paused on a full buffer go on.

Data transfer
- None.

Rejection and errors
- Flags 0 with a partition of 24 or more: REJECT [measured].
- WAIT while a previous setting is not yet taken.
- Accepted while a transfer is open [measured].

Timing
- ESEL after: flags 0 or bits 0..1 only ~630..680 cycles; bit 2 ~1500 (three sectors to free);
  bit 4 ~950; bit 6 ~860; bits 3, 5, 7 ~3200 each; `0xfc` ~9700..9800 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x50 Get Buffer Size

Parameters
- CR1: `0x50` << 8. CR2..CR4: unused.

Answer
- CR1: status code << 8. CR2: free sectors, 0..200.
- CR3: 24 << 8 (`0x1800`), the number of partitions. CR4: 200 (`0xc8`), the buffer's size
  [measured].

HIRQ
- CMOK.

Effects
- None. The free count drops as each sector is filed and rises as sectors are freed [measured].

Data transfer
- None.

Rejection and errors
- None.

Timing
- CMOK ~190..420 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x51 Get Sector Number

Parameters
- CR1: `0x51` << 8. CR2: unused. CR3: bits 15..8 partition. CR4: unused.

Answer
- CR1: status code << 8. CR2: 0. CR3: 0. CR4: sectors in the partition [measured].

HIRQ
- CMOK.

Effects
- None.

Data transfer
- None.

Rejection and errors
- Partition 24 or more: REJECT. Answers while a transfer is open [measured].

Timing
- CMOK ~180..350 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x52 Calculate Actual Size

Parameters
- CR1: `0x52` << 8. CR2: position (`ffff` the last).
- CR3: bits 15..8 partition. CR4: count (`ffff` to the end).

Answer
- The standard status answer.

HIRQ
- CMOK, then ESEL once the size is computed.

Effects
- Computes how many words a get of those sectors would send at the current get length (table under
  "Sector layout"), and keeps it for `53` [measured for all four lengths, with form 2 sectors at
  length 0].
- The partition is read when the size is computed, shortly after the answer, not when the command
  arrives [LW:sector-buffer].
- At get length 0 (only) the computation also disconnects the partition's reader: an open get from
  that partition stops after the sector it is on and the one already prepared, and its `06` answers
  `ffffff` [measured; LW:sector-buffer for lengths 1..3 not doing it].

Data transfer
- None.

Rejection and errors
- Partition 24 or more: REJECT. Position and count checks as above: WAIT [measured].
- WAIT while a previous setting or search is not yet taken [measured].
- Accepted while a transfer is open (get or put) [measured].
- Bug [LW:sector-buffer]: accepted while a move out of the same partition runs, it can count past
  the partition's new end, so `53` answers one sector too many or `ffffff`. Not measured.

Timing
- ESEL ~740..850 cycles at lengths 1..3 whatever the count; at length 0 ~1000 cycles for one sector
  plus ~100..140 for each more [measured].

Sources
- [LW:sector-buffer], [LW:bugs-and-oddities], [measured].

### 0x53 Get Actual Size

Parameters
- CR1: `0x53` << 8. CR2..CR4: unused.

Answer
- CR1: status code << 8 | size bits 23..16. CR2: size bits 15..0, in words. CR3, CR4: 0
  [measured].

HIRQ
- CMOK.

Effects
- None. The size is 0 after startup and keeps its value when a `52` answers WAIT [measured].

Data transfer
- None.

Rejection and errors
- None.

Timing
- CMOK ~185..300 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x54 Get Sector Info

Parameters
- CR1: `0x54` << 8. CR2: position (`ffff` the last).
- CR3: bits 15..8 partition. CR4: unused.

Answer
- CR1: status code << 8 | FAD bits 23..16. CR2: FAD bits 15..0, from the sector's header.
- CR3: file << 8 | channel. CR4: submode << 8 | coding. CR3 and CR4 are 0 unless the header's
  mode byte is 2 [measured].

HIRQ
- CMOK.

Effects
- None.

Data transfer
- None.

Rejection and errors
- Partition 24 or more: REJECT. An empty partition, or a position at or past the count: WAIT
  [measured].
- Answers while a transfer is open [measured].

Timing
- CMOK ~460..590 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x55 Execute FAD Search

Parameters
- CR1: `0x55` << 8. CR2: position to start from (`ffff` the last).
- CR3: bits 15..8 partition; bits 7..0 target FAD bits 23..16. CR4: target FAD bits 15..0.

Answer
- The standard status answer.

HIRQ
- CMOK, then ESEL once the search is done.

Effects
- Looks at the sectors from the position to the end of the partition, by their headers. The first
  sector whose FAD equals the target is the result. Without one, the sector with the highest FAD
  below the target is, the first of equals. Sectors above the target are ignored. The partition
  need not be in FAD order [measured].
- Without any sector at or below the target the result is position `ffff` with FAD 0 [measured].
- The result is kept for `56`.

Data transfer
- None.

Rejection and errors
- Partition 24 or more: REJECT. An empty partition, or a position at or past the count: WAIT
  [measured].
- WAIT while a previous setting or search is not yet taken [measured].

Timing
- ESEL ~1360..1590 cycles for five sectors [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x56 Get FAD Search Results

Parameters
- CR1: `0x56` << 8. CR2..CR4: unused.

Answer
- CR1: status code << 8. CR2: position found, `ffff` for none.
- CR3: partition searched << 8 | FAD bits 23..16. CR4: FAD bits 15..0 [measured].

HIRQ
- CMOK.

Effects
- None. All fields are 0 after startup [measured].

Data transfer
- None.

Rejection and errors
- None.

Timing
- CMOK ~200..310 cycles [measured].

Sources
- [LW:sector-buffer], [measured].

### 0x60 Set Sector Length

Parameters
- CR1: bits 7..0 get length 0..3, `ff` keeps it.
- CR2: bits 15..8 put length 0..3, `ff` keeps it. CR3, CR4: unused.

Answer
- The standard status answer.

HIRQ
- ESEL, then CMOK: ESEL is already set when CMOK is [measured].

Effects
- Stores the lengths (table under "Sector layout"). Both are 0 after startup.
- The get length also sets what `52` computes.

Data transfer
- None.

Rejection and errors
- Either value from 4 to `fe`: REJECT, and neither length is stored [measured for the reject;
  LW:data-transfer for nothing stored].
- Not affected by pending settings; accepted while a transfer is open [measured].

Timing
- CMOK (with ESEL) ~230..400 cycles [measured].

Sources
- [LW:data-transfer], [measured].

### 0x61 Get Sector Data

Parameters
- CR1: `0x61` << 8. CR2: position (`ffff` the last).
- CR3: bits 15..8 partition. CR4: count (`ffff` to the end).

Answer
- The standard status answer with bit 6 (data transfer request) set in the status byte, e.g.
  `40ff ffff ffff ffff` with no disc [measured]. A transfer is then open.

HIRQ
- CMOK, then DRDY once the first sector is ready to read. At `06`, EHST.

Effects
- Sends the sectors, in partition order, at the get length. They stay in the partition (`62`
  deletes them).
- Becomes the partition's reader (see `62` and `48` bit 3 for what cuts it).

Data transfer
- To the host, through the data port: per sector the words of the get length, sectors back to back.
  The host ends it with `06`, which answers the words moved (CR1 low byte and CR2).
- `06` counts the words taken out of the buffer, which can exceed what the host read by what the
  interface holds ahead: reading 1000 words then `06` answered `0x3ee`; `06` with nothing read
  answered 6 [measured]. //? The bench's interface holds 6 words; the real depth is not known.
- If the reader is disconnected meanwhile (`62` on another partition, `48` bit 3, `52` at get
  length 0, a copy or move from another partition), the get sends nothing more after the sector it
  is on and the one already prepared, and `06` answers `ffffff` [measured with `62`, `48` bit 3 and
  `52`; LW:data-transfer for copy and move]. The sectors stay in the partition.
- `62` on the same partition does not disconnect the get, but it can cut its chain:
  - Deleting from the next sector to send onward does not stop the get: the host still receives
    those sectors, as they were [measured: 3-sector get, positions 2.. deleted after sector 0 was
    read; all three arrived, `06` answered `0xc00`].
  - Deleting the positions after the next sector to send ends the get after that sector, and `06`
    answers `ffffff` [measured: 4-sector get, positions 3.. deleted after sector 0; sectors 1 and 2
    arrived].

Rejection and errors
- Partition 24 or more: REJECT. Position and count checks: WAIT.
- WAIT while a transfer is open or a previous `61..64` is not yet taken [measured].

Timing
- CMOK ~370..490 cycles, DRDY ~1510..1640 cycles; EHST ~580..710 cycles after `06` [measured].

Sources
- [LW:data-transfer], [measured].

### 0x62 Delete Sector Data

Parameters
- CR1: `0x62` << 8. CR2: position (`ffff` the last).
- CR3: bits 15..8 partition. CR4: count (`ffff` to the end).

Answer
- The standard status answer.

HIRQ
- CMOK, then EHST once the sectors are freed.

Effects
- Removes the sectors from the partition and frees them; the later sectors move up [measured: every
  special combination].
- Becomes the partition's reader, which disconnects a get in progress from another partition
  [measured].
- Freeing lets a drive paused on a full buffer go on [measured].

Data transfer
- None.

Rejection and errors
- Partition 24 or more: REJECT. Position and count checks: WAIT [measured].
- Not stopped by an open transfer [measured]. WAIT while a previous `61..64` is not yet taken
  [measured].

Timing
- CMOK ~290..420 cycles, EHST ~1230..1370 cycles [measured].

Sources
- [LW:data-transfer], [measured].

### 0x63 Get Then Delete Sector Data

Parameters
- As `61`.

Answer
- As `61`: the status answer with the data transfer request bit [measured].

HIRQ
- CMOK, then DRDY. At `06`, EHST.

Effects
- The sectors leave the partition at once (`51` no longer counts them) and become free when `06`
  ends the transfer [measured]. All of them are freed, also when the host ended early and read
  only some [measured: 10 words read of two sectors, both deleted].

Data transfer
- As `61`.

Rejection and errors
- As `61` [measured].

Timing
- CMOK ~490..500 cycles, DRDY ~1760..1790 cycles; EHST ~750..840 cycles after `06` [measured].

Sources
- [LW:data-transfer], [measured].

### 0x64 Put Sector Data

Parameters
- CR1: `0x64` << 8. CR2: unused.
- CR3: bits 15..8 the filter the sectors enter at. CR4: count, 1..free count.

Answer
- The standard status answer with the data transfer request bit [measured].

HIRQ
- CMOK, then DRDY when the host may write. At `06`: BFUL when the count reaches 200, then EHST
  [measured].

Effects
- Takes count free sectors and clears bytes 0..23 of each [measured].
- At `06` every sector taken enters the filter, in order, and is filed like a disc sector. This
  happens also when the host wrote fewer words or none: the missing bytes stay as they were, with
  bytes 0..23 zero [measured: 6 words then `06`, three sectors filed].
- The filter's previous source is disconnected, after the command too: if it was the drive, `31`
  answers `ff` afterwards [measured].
- Sectors no filter takes are freed [measured].

Data transfer
- From the host, per sector the words of the put length (table under "Sector layout"). `06`
  answers the words taken [measured].

Rejection and errors
- Filter 24 or more: REJECT. Count 0, or above the free count: WAIT [measured].
- WAIT while a transfer is open or a previous `61..64` is not yet taken.

Timing
- CMOK ~330 cycles, DRDY ~1510..1730 cycles. EHST after `06` ~1440 cycles for one sector, ~1920
  for three [measured].

Sources
- [LW:data-transfer], [measured].

### 0x65 Copy Sector Data

Parameters
- CR1: bits 7..0 the filter the copies enter at. CR2: position (`ffff` the last).
- CR3: bits 15..8 source partition. CR4: count (`ffff` to the end).

Answer
- The standard status answer.

HIRQ
- CMOK, then ECPY when the copy ends. BFUL when a copy makes the count 200 [measured].

Effects
- Each source sector in order is tested through the destination filter's chain. A sector that
  passes is copied whole into a free sector and filed where the chain sends it; one that no filter
  takes is skipped, not copied [measured]. The source keeps its sectors.
- The copies may land in the source partition itself, at its end [measured].
- The destination filter's previous source is disconnected, after the command too; through the
  drive's filter, `31` answers `ff` afterwards [measured].
- The copy runs after the answer, sector by sector. If its source partition's reader or its
  destination filter's input is taken by something else meanwhile (`48` bit 3, `48` bit 5, a get or
  delete of that partition, a put, `30` or `46` into that filter), it stops and `67` answers 1
  [measured with `48` bit 3; LW:sector-buffer for the rest]. Copies already filed stay.

Data transfer
- None.

Rejection and errors
- Filter or partition 24 or more (filter `ff` too): REJECT [measured].
- Position and count checks: WAIT. A count above the free count: WAIT [measured].
- WAIT while a previous `65`/`66` has not been taken [measured]. Accepted while a transfer is open
  [measured].

Timing
- ECPY ~12,300 cycles for one sector, plus ~11,000 for each more [measured].

Sources
- [LW:sector-buffer], [LW:bugs-and-oddities], [measured].

### 0x66 Move Sector Data

Parameters
- As `65`, the destination filter in the CR1 low byte.

Answer
- The standard status answer.

HIRQ
- CMOK, then ECPY when the move ends. BFUL when the count reaches 200 [measured].

Effects
- The sectors leave the source partition and enter the destination filter in order, filed where the
  chain sends them. A sector that no filter takes is freed: it is lost from both partitions
  [measured].
- Needs no free sectors and works in a full buffer [measured].
- The destination filter's previous source is disconnected, as for `65`.
- Cut short as `65` is (`67` answers 1): the sectors not yet filed are freed, so they end up in no
  partition [measured: 60 sectors, 4 filed, 56 lost].

Data transfer
- None.

Rejection and errors
- As `65`, without the free-count check [measured].

Timing
- ECPY ~2,300 cycles for one sector, plus ~450 for each more [measured].

Sources
- [LW:sector-buffer], [LW:bugs-and-oddities], [measured].

### 0x67 Get Copy Error

Parameters
- CR1: `0x67` << 8. CR2..CR4: unused.

Answer
- CR1: status code << 8 | result: 0 no error, 1 the last copy or move was cut short, `ff` a copy or
  move is waiting or running. CR2..CR4: 0 [measured].

HIRQ
- CMOK.

Effects
- None. The result stays until the next copy or move [measured: 1 after an error, 0 after the next
  good copy].

Data transfer
- None.

Rejection and errors
- None.

Timing
- CMOK ~190..300 cycles [measured].

Sources
- [LW:sector-buffer], [measured].
