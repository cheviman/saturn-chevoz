<!--
	Name:         files.md
	Description:  File system: commands 70-75 (#180)
	Version:      0.1.1
	Created:      05-12-2026
	Modified:     31-12-2026 (0.1.1: the conformance suite on the bench, #208)
	Author:       Sebastian Toyos
-->
# File system: commands 0x70-0x75

What the host sees of the CD block's ISO 9660 support: 0x70 Change Directory, 0x71 Read Directory, 0x72 Get
File System Scope, 0x73 Get File Info, 0x74 Read File and 0x75 Abort File, what the firmware reads from the
disc for them, the file table and its window, the error answers and the timing.

Conventions:
- CR1..CR4 are the four command/response words. "Status byte" is the high byte of CR1 in an answer.
- "Status report" is the four-word answer 0x00 Get CD Status would give at that moment. 0x70, 0x71, 0x74 and
  0x75 answer it unchanged.
- "Reject" is status byte 0xFF over the rest of the status report (`FF80 4101 0100 00B7` was seen).
  "Wait" is the status report with bit 7 of the status byte set (`8380 4101 0100 0160` was seen). A command
  answered with reject or wait is not carried out. CMOK is set for every answer.
- f is a filter number, 0..23. The file system always uses filter f and partition f with the same number.
- A file ID numbers the records of the current directory in disc order from 0: 0 is the directory's own record
  (".") and 1 its parent (".."), 2 the first file or subdirectory. A file ID is 24 bits, in the CR3 low byte
  (bits 23..16) and CR4. ID 0xFFFFFF has special meanings below.
- A frame is a frame address (FAD): the ISO 9660 logical block plus 150.
- Timings marked `[measured]` are the bench's ([README](README.md), "Sources"): cycles of the CD block's 20 MHz
  clock (1 cycle = 50 ns). Where a figure is paced by the drive, the text says so: those are the model drive's.

## The file system state

The firmware keeps one file system state for the whole disc. The host sees it only through the answers:

| State | Seen as |
| --- | --- |
| No table | 0x71, 0x72, 0x73, 0x74 and 0x70 with an ID other than 0xFFFFFF answer reject |
| Reading a directory | 0x70 (but ID 0xFFFFFF), 0x71, 0x72, 0x73 and 0x74 answer wait |
| Table ready | Everything is accepted (each command's own checks still apply) |
| Aborting | Every file system command but 0x75 answers wait [LW:file-system] |

- After reset and after a disc goes in there is no table. There is no default directory: the host must send
  0x70 with ID 0xFFFFFF first [measured: 0x70-0x74 answered reject after the disc went in and after E0].
- A Read File (0x74) keeps the table ready: the other commands are served while it runs [measured].
- While the volume descriptor is being read (the first 0x70 0xFFFFFF on a disc) the state is still "no table":
  0x72 answers reject, not wait [measured, with the read held before E0].
- A command is only seen by the state once the firmware takes it up, a few hundred cycles after its answer.
  A second file system command sent in that gap is checked against the old state, and if it posts work of its
  own it replaces the first. What happens to the first depends on the file ID of the second and on the
  moment [measured, 0x70 into a directory followed at once by 0x73; followed by 0x72 the 0x70 ran
  normally]:
  - at one point of the report period neither ran: the old table and no EFLS for 1.5 s;
  - elsewhere the pending 0x70 ran with the 0x73's file ID, without the directory check: with ID 0 it
    read nothing and set EFLS about 1,100 cycles after the 0x70; with ID 1, 2 or 9 it read at that
    record's frames, a file's too;
  - with ID 0xFFFFFF the 0x70 ran as sent.
  //? How long the gap is on hardware. On the bench the 0x70 was taken up after its answer and before
  ~1,000 cycles.

## The file table and the window

The firmware reads a directory into a table of 256 records of 12 bytes:

- Record 0 is the directory's own record and record 1 its parent, taken from the directory's first two
  records on the disc, whatever their names.
- Records 2..255 hold up to 254 files, a run of consecutive IDs: the window. The window is "first ID, count".
- The host never sees names: the table keeps none.

Each record, as 0x73 sends it (6 words, big-endian):

| Bytes | Word | Field |
| --- | --- | --- |
| 0..3 | 1, 2 | Frame: the record's extent (the big-endian copy) plus 150 |
| 4..7 | 3, 4 | Data length in bytes (the big-endian copy) |
| 8 | 5 high | File unit size, the record's byte 26 |
| 9 | 5 low | Interleave gap size, the record's byte 27 |
| 10 | 6 high | File number from the XA area, 0 without one |
| 11 | 6 low | Attributes |

Attributes [measured on 14 records]:

| Bit | Meaning |
| --- | --- |
| 1 | The directory flag (bit 1) of the record's ISO 9660 file flags |
| 3..7 | Bits 3..7 of the XA attribute word's high byte: form 1, form 2, interleaved, CD-DA, directory |
| 0, 2 | Always 0 |

- The other ISO 9660 flags (hidden, associated, record, protection, multi-extent) are dropped: a record with
  flags 0x80 or 0x01 gives attributes 0x00 [measured].
- A record carries an XA area when it is longer than its identifier plus the pad byte (a pad byte comes after
  an identifier of even length). The attribute byte is byte 4 of that area and the file number byte 8.
  The "XA" signature at bytes 6..7 is not checked: an area with "ZZ" there gave the same attributes and file
  number [measured]. An area shorter than 9 bytes still gives a file number: the byte 8 past the area's start,
  which lies in the next record [measured: a 6-byte area gave file number 0x1E, the next record's length].
- The little-endian copies of the extent and the length, the date, the volume sequence number and the
  identifier are not used [measured for the root record: little-endian fields pointing elsewhere changed
  nothing].

Example (measured): a file at logical block 30 of 4,196 bytes gives `0000 00B4 0000 1064 0000 0000`; a
directory at block 21 with the ISO flag gives `0000 00AB 0000 0800 0000 0002`; an interleaved XA file (unit 1,
gap 1, file number 1, XA high byte 0x2D) gives `0000 00BE 0000 2000 0101 0128`.

## What counts as a directory

0x70 accepts a record as a directory by this rule [measured on four records, LW:file-system]:

- If any of attribute bits 3..7 is set (the record has XA bits), the record is a directory when bit 7 (XA
  directory) is set. The ISO flag is ignored.
- Otherwise it is a directory when bit 1 (the ISO flag) is set.

So an XA record with the XA directory bit and no ISO flag is a directory, and an XA record with the ISO flag
and form 1 but no XA directory bit is not.

## Directory sectors and records

- A directory read takes the directory's frame from a record and its length in sectors as the data length
  divided by 2048, rounded down [measured: lengths of 3,000 and 4,097 bytes read 1 and 2 sectors, and the
  records in the following sector were not seen]. A Read File rounds up (below).
- Each sector is parsed from its start. A record length of 0 ends the sector: the parse goes on at the next
  sector's start. Records never cross a sector.
- The data of a sector starts at byte 24 of a mode 2 sector and byte 16 of a mode 1 sector (the mode byte of
  the header decides) [LW:file-system].
- The first two records of the directory's first sector are records 0 and 1. Every later record is a file,
  even one named "." or ".." in a later sector [measured].
- The table fills at 256 records. The firmware then keeps the position (sector and offset) of the next
  record, so that 0x71 can read on from there, and ends the read without reading the remaining sectors
  [measured: a 7-sector directory of 300 files was read up to its sixth sector].

## The volume descriptor and the root

- The first 0x70 with ID 0xFFFFFF reads one sector at frame 166 (logical block 16).
  //? On a disc of more sessions the frame is 166 past a session start that comes from the TOC; LW describes
  which session that is and when it is not the last one. Not measured here [LW:file-system].
- That sector must hold a primary volume descriptor: type byte 0x01 followed by "CD001". Otherwise the request
  ends with EFLS and no table [measured: no descriptor, type 0x00 at 166 with the primary at 167, type 0x02,
  "CD002"]. The firmware does not look at later descriptors. The version byte is not checked [measured:
  version 0 was accepted].
- The root's frame is the big-endian extent of the root directory record (descriptor byte 156) plus 150, and
  its length in sectors the record's big-endian data length divided by 2048, rounded down [measured].
- The root is then read like any directory, with the window at first ID 2.
- The root's frame and length are kept. A later 0x70 with ID 0xFFFFFF reads the root directly, without the
  descriptor [measured]. A failed descriptor read keeps nothing: the next 0x70 0xFFFFFF reads frame 166 again
  [measured].
- //? When the kept root is forgotten (disc change, 0x04 reset). Not measured here.
- Before an E0 disc check has opened the delivery gate (see the authentication area), no sector reaches the
  partition: the descriptor read never ends and sets no EFLS, until 0x75 or another request replaces it
  [measured: 2 s without EFLS, CD device disconnected, then 0x75 gave EFLS]. After E0 the same disc worked.

## The reads and the filter

Every directory read and every Read File uses filter f and partition f, and leaves them so [measured with
0x31, 0x41, 0x43, 0x45, 0x47 after each request]:

- The CD device is connected to filter f, and stays connected after the request ends.
- Filter f's true output goes to partition f; its false output is disconnected (0xFF).
- Partition f is emptied when the request starts.
- Volume descriptor read: filter mode 0 (every sector passes) [LW:file-system]; after a failed descriptor read
  0x41 and 0x45 answered start 0, count 0, mode 0 [measured].
- Directory read: mode 0x40 (frame range), start = the first frame read, count = the sectors from there to the
  directory's end. After a 0x70 the range is the whole directory [measured: start 350, count 7].
- Read File: mode 0x41 (frame range and file number), the range below, and the file number from the file's
  record. Channel, submode and coding masks and values are 0 (0x43 answered `0300 0000 0401 0000` for file
  number 1) [measured].
- When a directory request ends, partition f is empty: the firmware consumed the sectors. After a Read File
  the sectors stay in partition f for the host.
- The drive is told to read from the start frame on. It is not stopped at the end of the range: if the request
  has not ended there, the drive goes on reading sectors that fail the filter [measured: frames past the
  range were delivered while a Read File waited for sectors that never passed].
- At the end of every request the drive is paused [LW:file-system]. EFLS comes before the pause is
  reported: after a directory read or a Read File, answers kept status 0 (busy; or 4 and 3 while the
  drive still moved) for about 300,000 cycles after EFLS, then showed 1 [measured, paced by the drive].
- CSCT is set for each sector that reaches the partition, as for any read [measured].

## Commands

### 0x70 Change Directory

Parameters:
- CR1: 0x70 in the high byte. The low byte is not used.
- CR2: not used.
- CR3: bits 15..8 the filter number f; bits 7..0 bits 23..16 of the file ID.
- CR4: bits 15..0 of the file ID.
- File ID 0xFFFFFF: the root. Any other ID: a record of the current table (0 the directory itself, 1 its
  parent, 2.. the window).

Answer: the status report.

HIRQ: CMOK. EFLS when the request ends, also when it fails.

Effects:
- ID 0xFFFFFF: reads the volume descriptor if the root is not known yet, then the root, into the table from
  record 0, window at first ID 2. Accepted in any state but "aborting": during a directory read it replaces
  that read (the new request starts over, filter f is set up again) [measured, 120 ms to EFLS]; during a Read
  File it replaces the file read and partition f is emptied [measured].
- ID 0: reads nothing. Only EFLS; the table and window stay [measured, about 610 cycles from the CR4
  write to EFLS with the drive paused, ~1,900-2,000 while it still reads].
- ID 1 or an ID in the window: reads the directory that record names (its frame and its length rounded down)
  into the table from record 0, window at first ID 2 [measured: ID 1 returns to the parent].
- After the read the window holds the directory's first files: count = min(254, files), first ID 2. A
  directory with no files gives count 0 and first ID 0 [measured].
- The new directory's own record 0 is the one in its first sector, not the record 0x70 was given [measured:
  a "." record whose length differs from the parent's record for the same directory changes later 0x71 reads,
  see 0x71].

Data transfer: none.

Rejection and errors:
- Reject: f of 24 or more [measured, with ID 0xFFFFFF]; no table and an ID other than 0xFFFFFF [measured];
  an ID outside 0, 1 and the window (as 0x73); a record that is not a directory by the rule above [measured:
  a plain file, an XA form 1 record with the ISO flag only, a multi-extent file].
- Wait: during a directory read (but ID 0xFFFFFF) [measured]; while aborting [LW:file-system].
- A disc without a primary volume descriptor at frame 166: answered normally, EFLS after the one sector, and
  no table (0x72 and the others answer reject) [measured].
- Sent during a Read File: accepted, and the file read is dropped (see above).

Timing (bench):
- CMOK: 250-560 cycles after the command.
- First 0x70 0xFFFFFF on a disc: ~4.77 M cycles (238 ms) to EFLS for a one-sector root: two requests of
  ~2.38 M cycles each (descriptor, then root).
- 0x70 0xFFFFFF with the root known, or 0x70 to a one-sector directory: ~2.38-2.40 M cycles (119-120 ms).
- 0x70 to a directory read up to its sixth sector (table full): ~3.06 M cycles (153 ms).
- Descriptor missing: ~2.36 M cycles (118 ms).

Sources: [LW:file-system] Commands, The volume descriptor and the root, Parsing a directory;
[LW:host-commands] Responses, Interrupt flags; [measured] files_a, files_b, files_d, files_e, files_f,
files_g, files_h, files_i.

### 0x71 Read Directory

Parameters:
- CR1: 0x71 in the high byte. CR2: not used.
- CR3: bits 15..8 the filter number f; bits 7..0 bits 23..16 of the file ID.
- CR4: bits 15..0 of the file ID: the first ID the window should hold.

Answer: the status report.

HIRQ: CMOK. EFLS when the request ends, in every case below.

Effects: the current directory stays; only the window moves. Where the ID lies decides [measured on a
directory of 300 files, IDs 0..301, 7 sectors]:

| ID | What happens |
| --- | --- |
| 0, 1, or the window's first ID | Nothing is read. Only EFLS; the table stays |
| In the window, past its first ID | The records from that ID move to the table's start (record 2) and the ID becomes the first ID. If the window already held the directory's last record, nothing is read. Otherwise the firmware reads on from the kept next record to fill the table |
| Before the window (2 up to the first ID less 1) | The whole directory is read again from its first sector, counting records from ID 0, and the table is filled from that ID |
| Past the window, the window not at the directory's end | The firmware reads on from the kept next record, counting IDs from the window's end, and fills the table from that ID |
| Past the window, the window at the directory's end | Nothing is read. Only EFLS; the table stays |
| Past the directory's last record (with a read) | The read reaches the directory's end without finding the ID: the table and the window stay as they were |

- Measured examples, window 2..255 after 0x70: ID 100 gave 100..301 (202 files, last-record flag 1); ID 256
  gave 256..301; ID 290 gave 290..301 (12 files); ID 302 left 2..255. Window 290..301: ID 20 gave 20..273
  (254 files, flag 0); ID 2 gave 2..255; ID 302 changed nothing and read nothing.
- The reads take the directory's frame and length from record 0 of the table (its own "." record), not from
  the parent's record [measured: with a "." record of length 0 the read-on read two frames before the
  directory and the re-read never ended].
- Records 0 and 1 stay as they are in every case.
- A read-on sets filter f's range from the kept record's sector to the directory's end (mode 0x40 for a
  re-read); a read-on does not set the filter mode or file number (see Rejection and errors).

Data transfer: none.

Rejection and errors:
- Reject: no table [measured]; f of 24 or more [LW:file-system].
- Wait: during a directory read [measured]; while aborting [LW:file-system].
- During a Read File, 0x71 is accepted:
  - A case that only sets EFLS sets it at once, but the file read goes on and at its end partition f is
    empty: the file's sectors are lost [measured: 3 sectors in the partition after the 0x71's EFLS, 0 after
    the read's own EFLS 380 ms later; without the 0x71, 60].
  - //? A case that reads (read-on or re-read) during a Read File. Not measured.
- A read-on after a Read File of a file whose file number is not 0, on a disc whose directory sectors are
  mode 2 with file number 0: the filter keeps mode 0x41 and the file's number, no directory sector passes,
  and the request never ends. 0x72, 0x73 and 0x74 then answer wait. 0x75 ends it (EFLS, no table after), and
  so does 0x70 0xFFFFFF, which replaces it [measured; control: the same after a file with number 0 worked].
  A new firmware may keep this; it is the firmware's behaviour.

Timing (bench):
- CMOK: 250-470 cycles.
- Only EFLS: about 590 cycles from the CR4 write with the drive paused (up to ~1,100 when a drive
  report comes meanwhile), 750-2,000 while it still reads.
- Moving the window without a read: 11,500-15,000 cycles.
- Read-on from the kept record (the last two sectors): ~2.53-2.54 M cycles (127 ms).
- Re-read of the whole directory: ~3.05-3.19 M cycles (153-160 ms).

Sources: [LW:file-system] Read Directory, Bugs and oddities; [LW:bugs-and-oddities]; [measured] files_b,
files_c, files_d, files_e, files_g.

### 0x72 Get File System Scope

Parameters: CR1 0x72 in the high byte. CR2..CR4 not used.

Answer:
- CR1: the status byte; low byte bits 23..16 of the file count.
- CR2: bits 15..0 of the file count (the window's count, 0..254).
- CR3: high byte 1 if the directory's final record is inside the window, 0 if records follow it; low byte
  bits 23..16 of the first file ID.
- CR4: bits 15..0 of the first file ID.
- With no files in the window the first ID is 0 (the whole word is 0) [measured: `0400 0000 0100 0000`].
- Examples: `0300 00FE 0000 0002` (254 files from ID 2, more follow), `0300 000C 0100 0122` (12 files from
  ID 290, the last) [measured].

HIRQ: CMOK only.

Effects: none.

Data transfer: none.

Rejection and errors:
- Reject: no table (before the first 0x70, after a failed descriptor read, after 0x75 aborted a directory
  read) [measured].
- Wait: during a directory read [measured]; while aborting [LW:file-system].
- Answered normally during a Read File [measured].
- //? The last-record flag when a directory holds exactly 254 files. Not measured.

Timing: CMOK 200-450 cycles after the command (bench).

Sources: [LW:file-system] Commands; [measured] files_a, files_b, files_c.

### 0x73 Get File Info

Parameters:
- CR1: 0x73 in the high byte. CR2: not used. CR3 high byte: not used.
- CR3 low byte and CR4: a file ID (0, 1 or in the window) for one record, or 0xFFFFFF for every file in the
  window.

Answer:
- CR1: the status byte with bit 6 set (data transfer request); low byte bits 23..16 of the word count.
- CR2: bits 15..0 of the word count: 6 for one record, 6 per file for 0xFFFFFF.
- CR3, CR4: 0.
- Example: `4400 0006 0000 0000` [measured].

HIRQ: CMOK; DRDY once the transfer is armed. No EFLS. Ending the transfer with 0x06 does not set EHST
[measured: a wait for EHST after 0x06 never ended].

Effects: none on the table.

Data transfer:
- The host reads the words from the data port: per record the 12 bytes above as 6 big-endian words.
- For 0xFFFFFF: the window's files in ID order, from its first ID (records 2.. of the table), count x 6 words.
- For one ID: that record; ID 0 gives the directory's own record, ID 1 its parent [measured].
- The host ends the transfer with 0x06, which answers the words moved (6 x n) [measured].
- While the transfer is open, every data command (0x73 included) answers wait [measured]; 0x72 is answered.

Rejection and errors:
- Reject: no table; an ID outside 0, 1 and the window [measured: one past the window's end]; 0xFFFFFF with an
  empty window [measured].
- Wait: during a directory read [measured]; while a data transfer is open [measured]; while aborting
  [LW:file-system].
- Accepted during a Read File [measured].

Timing (bench): CMOK 260-530 cycles; DRDY 640-1,700 cycles after the answer (the longer figure for
0xFFFFFF).

Sources: [LW:file-system] Get File Info; [LW:host-commands] Data commands; [measured] files_a, files_b,
files_d, files_e.

### 0x74 Read File

Parameters:
- CR1: 0x74 in the high byte; low byte bits 23..16 of the offset.
- CR2: bits 15..0 of the offset: the first sector of the file to read, counted in file sectors.
- CR3: bits 15..8 the filter number f; bits 7..0 bits 23..16 of the file ID.
- CR4: bits 15..0 of the file ID (0, 1 or in the window).

Answer: the status report.

HIRQ: CMOK; CSCT for each sector; EFLS when the last sector of the count has reached partition f.

Effects:
- The file's length in sectors is its data length divided by 2048, rounded up [measured: 4,196 bytes = 3].
- Start frame: the offset is added to the file's frame. With interleave (unit u > 0, gap g) the offset is
  counted in whole units: start = frame + (offset / u) x (u + g) + (offset mod u) [measured: unit 2, gap 1, offset
  3 started at frame + 4].
- Filter f: mode 0x41, start frame, count = file sectors less the offset, file number = the record's file
  number. Partition f is emptied first.
- The request ends when count sectors have reached partition f. They stay there; the host takes them with
  0x61-0x63 like any sectors [measured: the right sectors in order].
- The frame range counts only the file's own sectors, not the gaps. So an interleaved file's range is too
  short: its end falls before the file's end, a mode 1 disc lets the gaps inside that range through the filter,
  and the sectors past the range never arrive [measured: unit 2, gap 1, 6 sectors at frames 260..267 gave 260..265, gaps 262 and 265 included,
  266 and 267 missing; with offset 3, 264..266]. This is how the firmware behaves, and a compatible one does the same.
  That example has file number 0. With a file number, mode 0x41 passes no mode 1 sector (it has no
  subheader): the read never ends [measured: a file with number 1 on a mode 1 disc, no sector and no
  EFLS in 2 s].
- On mode 2 sectors the file number filter drops other files' sectors. When fewer than count sectors in the
  range pass, the request never ends (no EFLS) until 0x75 or another request [measured: a file of 4 sectors
  whose range held two sectors of its number and two of another number: 2 sectors, no EFLS in 1.5 s, then
  0x75 gave EFLS and kept them]. The same holds for an interleaved file whose range takes in other files'
  sectors.
- A record that is a directory is read like a file [measured].
- The table stays ready during the read and after it: the other commands are served [measured].

Data transfer: none by this command; 0x61-0x63 on partition f.

Rejection and errors:
- Reject: no table; f of 24 or more; an ID outside 0, 1 and the window; an offset not below the file's
  sectors [all measured].
- Wait: during a directory read [measured]; while aborting [LW:file-system].
- Sent during a Read File: accepted; the new read replaces the old one, partition f is emptied and holds the
  new file's sectors [measured].
- //? A rejected 0x74 still records the file's length and index [LW:file-system]; nothing the host sees was
  found to depend on it.

Timing (bench): CMOK 340-560 cycles. EFLS ~2.39 M cycles (119 ms) for one sector, ~2.66 M (133 ms)
for 3, ~3.06 M (153 ms) for 6, ~7.60 M (380 ms) for 60.

Sources: [LW:file-system] Read File, Bugs and oddities; [LW:bugs-and-oddities]; [measured] files_a,
files_b, files_d, files_e, files_g.

### 0x75 Abort File

Parameters: CR1 0x75 in the high byte. CR2..CR4 not used.

Answer: the status report.

HIRQ: CMOK, then EFLS.

Effects:
- Nothing running: only EFLS; the state stays [measured: with no table, and after a finished request].
- During a directory read (or the descriptor read): the read ends, EFLS, and there is no table: 0x72 and the
  others answer reject until a new 0x70 0xFFFFFF [measured]. Filter f keeps its range and mode, the CD device
  stays connected to it, partition f is empty [measured].
- During a Read File: the read ends, EFLS, the sectors read so far stay in partition f, and the table stays
  ready [measured: 3 and 6 sectors kept, 0x72 answered].
- The drive is paused [LW:file-system].
- Accepted in every state [measured: idle, during a directory read, during a Read File, during the stuck
  read].

Data transfer: none.

Rejection and errors: none seen. //? 0x75 while an abort is in progress posts nothing more
[LW:file-system]; the abort is too short to probe on the bench.

Timing (bench): CMOK 220-340 cycles. EFLS, from the CR4 write: about 520 cycles with nothing running
and the drive paused (up to ~1,150 when a drive report comes meanwhile), ~1,900-2,450 with nothing
running while the drive still reads; ~960-1,400 during a Read File, ~7,400-7,600 during a directory
read.

Sources: [LW:file-system] Ending and aborting; [measured] files_a, files_b, files_d, files_e, files_i.

## Not covered or not settled

- //? Multi-session discs: which session's descriptor is read (LW describes it from the TOC). Not measured.
- //? Whether a real drive's timing lets a directory sector arrive while the previous one is parsed. LW
  describes a race in that case; the bench never showed it.
- //? What a disc change or 0x04 does to the kept root and the table.
- //? 0x71 read-on or re-read sent during a Read File.
