<!--
	Name:         board.md
	Description:  The board as the firmware uses it: memory map, interface chip, decoder, DMA, startup (#466)
	Version:      0.1.0
	Created:      05-12-2026
	Modified:     05-12-2026
	Author:       Sebastian Toyos
-->
# The board

The hardware the CD block's firmware runs on, as the firmware uses it: the SH-1's memory map, the
buffer DRAM, the interface chip that stands between the SH-1, the Saturn (the host) and the drive's
data streams, the interrupts and DMA requests it raises, the SH-1's own peripherals, and what the
board shows from reset until commands are taken. Someone writing a new firmware for the same board
should be able to bring it up from this page and the drive page.

The firmware's own RAM variables and its internal structure are not part of this page. Where the
firmware chose a layout (the DRAM regions), the page says what each region holds and its size, and
that the choice is free unless another page says the host or an extension depends on it.

Hex numbers are `0x..`. "Cycles" are cycles of the SH-1's 20 MHz clock unless said otherwise.

## 1. Parts and clock

| Part | Role |
| --- | --- |
| SH-1 (SH7034 with 64 KB mask ROM, 4 KB RAM) | Runs the firmware, 20 MHz crystal, on-chip ROM mode |
| Interface chip (YGR019 class) | Host registers and transfer FIFO, the drive's data and subcode streams, the bus to the MPEG card |
| Buffer DRAM | 512 KB, 256K x 16 |
| Optical drive | Its own controller, on a serial link to the SH-1 (drive page) |
| MPEG card connector | Optional card (extensions page) |

- The SH-1 and the drive share the main board's reset: both start at once. The interface chip has
  a reset of its own, driven by an SH-1 port pin (PA7). The pin comes up low after reset, so the
  chip stays in reset until the firmware releases it [LW:board] [measured].
- The SH-1's clock output feeds the interface chip's clock input, so the chip runs at the SH-1's
  20 MHz [LW:board].
- NMI is tied high and the watchdog output is not connected [LW:board].
- On boards with a 21-pin drive, port pin PC0 is grounded. One firmware revision reads it as a drive
  strap (the boards with the 20-pin drive tie it high) [LW:board] [LW:firmware-revisions]. All
  other Port C pins are grounded and no revision reads them.

## 2. The SH-1's memory map

| Range | Area | What is there |
| --- | --- | --- |
| `0x00000000..0x0000ffff` | 0 | Mask ROM inside the SH-1 (the firmware). Area 0 repeats it |
| `0x05fffe00..0x05ffffff` | 5 | The SH-1's on-chip peripheral registers (repeated through `0x05000000..0x05ffffff`) |
| `0x09000000..0x0907ffff` | 1 | Buffer DRAM, 512 KB, 16 bits wide |
| `0x0a000000..0x0a00001f` | 2 | Interface chip registers (section 4) |
| `0x0a100000..`, `0x0a180000..` | 2 | MPEG card registers through the interface chip (extensions page) |
| `0x0e000000..` | 6 | MPEG card ROM, 16-bit, through CS6. The card sees address lines up to A18 only, so its 512 KB repeats |
| `0x0f000000..0x0f000fff` | 7 | 4 KB on-chip RAM (repeated through `0x0f000000..0x0fffffff`); the firmware's stack starts at its top |

Sources: [LW:board] [LW:sh7034] [LW:structure].

- Areas 3 and 4 have no device: their chip select pins are used as DRAM CAS and as a timer input.
  Area 0's chip select is not connected [LW:board].
- The SH-1's WAIT input is not used: its pin is a port input tied high. No device stretches an SH-1
  access [LW:sh7034].

### Access times the firmware sets up

The firmware programs the bus state controller once, at reset, for this map [LW:sh7034] [measured]:

| Access | States per 16-bit access |
| --- | --- |
| On-chip ROM and RAM | 1 (32 bits wide) |
| On-chip peripherals | 3 |
| Interface chip and card registers (area 2) | 2: one, plus one wait state |
| Card ROM (area 6) | 5: one, plus four wait states |
| Buffer DRAM, same 512-byte row as the last DRAM access | 2 |
| Buffer DRAM, another row | 5 |

- DRAM: area 1 set as DRAM, row and column multiplexed with 9 column bits (512-byte rows), RAS kept
  down between accesses (burst mode, the row stays open across other areas' accesses until a
  refresh), CAS-before-RAS refresh every 256 cycles (12.8 µs) with one wait state per refresh
  [LW:sh7034]. The refresh clock is started only after the rest is set, then a first probe touches
  one word every 512 bytes (section 8).
- A 32-bit access to a 16-bit area is two accesses.

## 3. The buffer DRAM

512 KB at `0x09000000`. The host never addresses it: it reaches it only through transfers (section
4.4). The interface chip writes into it through the SH-1's DMA channel 0; everything else in it is
written by the SH-1.

### Sector slots

- A slot is one raw sector: 2352 bytes (`0x930`), laid out as the disc sector: 12 sync bytes, the
  4-byte header (minute, second, frame in BCD, then the mode byte), then the mode's fields up to byte
  2351 [LW:structure] [LW:data-transfer].
- The firmware keeps 202 slots, one after another. Two of them are always held for the read in
  progress (the slot the chip is writing and the next one), so the host sees a 200-sector buffer
  [LW:sector-buffer]. 202 x 2352 = 475,104 bytes, 90.6% of the DRAM.
- A sector read writes 2340 bytes into a slot, from the header on (slot byte 12 to 2351). The 12
  sync bytes of a slot are never written by a read [LW:sector-reads] [measured: the channel's
  destination is slot + 12 and its count 1170 words].
  //? What a host gets in those 12 bytes when it asks for whole 2352-byte sectors: whatever the slot
  held before (zero after the startup memory test, which leaves the whole DRAM zero). Not checked by
  running.
- A sector the host puts into the buffer has its first 24 bytes (sync, header, subheader) cleared
  first [LW:data-transfer].
- Which part of a slot the host moves is set by the sector length setting (Set Sector Length,
  host-commands page): 2048 bytes of user data (from byte 16 for mode 1, from byte 24 for mode 2,
  2324 bytes for a mode 2 form 2 sector), 2336 from byte 16, 2340 from byte 12, or all 2352
  [LW:data-transfer].

### The other regions

The firmware uses the 36 KB the slots leave for these, in this order around the slots. Their places
are the firmware's choice; only their size and use are given [LW:structure].

| Region | Size | Holds |
| --- | --- | --- |
| Disc tables (before the slots) | 560 bytes | Session table, the TOC (one longword per point: control/ADR over a frame address, 99 tracks plus A0, A1, lead-out), the A0..A2 extras, two Q records of the current position |
| File system table | 3072 bytes | 256 file records of 12 bytes (file-system page) |
| Subcode ring | 768 bytes | 32 R-W packs of 24 six-bit symbols, one per byte (section 10) |
| MPEG request state | about 24 bytes | Card request bookkeeping (extensions page) |
| Disc extension | 9 KB | Code decoded from an authenticated disc, and its encoded form while it is collected (extensions page) |
| Authentication buffers | about 11.5 KB | A re-scrambled sector and interleaved frames for the disc check (authentication page) |
| Disc request state | about 36 bytes | The disc check's parameters and progress |
| Card extension | 20 KB, the last 20 KB of the DRAM | Code decoded from the MPEG card (extensions page) |

- //? Whether a disc or card extension depends on where these regions are: the extensions page has
  to say. If it does, those places become interface facts.
- The startup memory test rewrites the whole DRAM, so nothing survives a reset or a restart in it
  [LW:structure].

## 4. The interface chip

### 4.1 The SH-1's register window

All registers are 16-bit, at `0x0a000000 + offset`. Bit names in the last column are srg320's
sheet's where it names them [srg320:CDB/YGR.xlsx]; "firmware use" is what the firmware does with the
register [LW:board] [measured].

| Offset | Register | Bits | Firmware use |
| --- | --- | --- | --- |
| `0x00` | Data port | 16 | DMA channel 1's device address in both directions; read by the CPU only for words left in the FIFO when the host ends a transfer from the host, and at the startup check |
| `0x02` | Transfer control | 0 direction (1 from the host), 1 FIFO reset, 2 transfer enable / FIFO state, 3 unknown | Written around each transfer (4.4) |
| `0x04` | Command flags ("CDIRQL") | 0 command written (host wrote CR4), 1 response read (host read the fourth response word) | Cleared by writing 0 at each command; bit 1 read by the periodic status |
| `0x06` | Decoder flags ("CDIRQU") | 4 sector header found, 5 subcode frame, 6 subcode block start | Read in the IRQ7 handler; a write clears the bits written as 0 |
| `0x08` | Command flag enables ("CDMSKL") | as `0x04`, 1 = enabled | 1 (command only) from startup on |
| `0x0a` | Decoder flag enables ("CDMSKU") | as `0x06` | `0x10` while locking onto a read, `0x20` while R-W subcode is on, else 0 |
| `0x0c` | Unknown ("REG0C") | 1..0 | Written 3 at startup and at every transfer-state reset; the MPEG card's code writes 3 and 8 //? |
| `0x0e` | Unknown | | Never used |
| `0x10..0x16` | CR1..CR4 | 16 each | Read: the host's command. Written: the response (4.2) |
| `0x18` | Subcode symbol | 5..0 | The current frame's R-W symbol (section 10) |
| `0x1a` | Decoder control | 0..2 read mode, 4, 6, 7 "DWE", 8 and 12 unknown | 4.5 |
| `0x1c` | Decoder status | 7..0, read only | Read once per sector (4.5) |
| `0x1e` | Host interrupt flags (HIRQ) | 13..0 | The SH-1 sets bits by writing 1s (4.3) |

- The command registers have two latches each: what the host writes the SH-1 reads, and what the
  SH-1 writes the host reads. The SH-1 never reads back its own response, and the host never reads
  back its own command [LW:board]. The firmware relies on it: it reads a new command while its last
  response is still in the registers. //? Separate latches are the emulators' model; the sheet lists
  the SH-1 side as response registers only [srg320:CDB/YGR.xlsx].
- The startup check (section 8) writes and reads back the two enable registers: `0x0a000008` takes
  3 and 0, `0x0a00000a` takes `0x70` and 0, each read back. So both hold at least those bits
  [measured].

### 4.2 Commands and responses

The host side (Saturn A-bus, CS2) [LW:host-commands] [srg320:CDB/logs 40MHz]:

| Host address | Register | SH-1 side |
| --- | --- | --- |
| `0x25890000` | Data port | `0x00` |
| `0x25890008` | HIRQ, the host interrupt flags | `0x1e` |
| `0x2589000c` | HIRQ mask | not visible to the SH-1 //? |
| `0x25890018`, `0x2589001c`, `0x25890020`, `0x25890024` | CR1..CR4 | `0x10..0x16` |

- The board's connector carries only host address lines AA2..AA5 and AA12..AA14, so the chip
  cannot tell apart addresses that differ in other bits: `0x25818000` and `0x25898000` reach the
  data port too, and Sega's library uses both [LW:board] [LW:host-commands].
- A host command is four word writes, CR1 to CR4. The write of CR4 sets the command flag (bit 0 of
  `0x04`), and with its enable set the chip asserts IRQ6 [LW:board] [srg320:BUSA command GetTOC].
- The firmware takes a command like this [measured]:
  1. IRQ6 entry.
  2. Write 0 to `0x04`: clears the command flag, which releases IRQ6, and the response-read flag.
  3. Read CR4, CR3, CR2, CR1, in that order.
  4. For a command answered at once: write CR1, CR2, CR3, CR4, then write `0x0001` (CMOK) to HIRQ.
     Ten word accesses in all, no polling.
  Command `01` took 175 cycles (8.8 µs) from the host's CR4 write to the CMOK write, `00` 333
  cycles [measured].
- The response-read flag: the chip sets bit 1 of `0x04` when the host has read the response
  registers [srg320:CDB/YGR.xlsx]. //? Which read sets it: the bench sets it at the read of
  CR4, the last word, and not for CR1..CR3 alone.
- The firmware's periodic status (drive page) writes CR1..CR4 and SCDQ only while bit 1 is set, and
  the next command's flag write clears it, so an answer the host has not read is never overwritten
  [LW:host-commands] [measured: with the response unread, no CR4 write in 50 ms; with all four
  words read, 8 periodic writes in 50 ms]. The firmware does not enable this flag as an interrupt.
- A host that writes CR4 while the previous command is still being taken overwrites the command
  latch. //? What the chip does with two CR4 writes before the SH-1 clears the flag: one command is
  taken, with the second's words. Not measured.

### 4.3 Host interrupt flags (HIRQ)

| Bit | Name | Bit | Name |
| --- | --- | --- | --- |
| 0 | CMOK | 7 | EHST |
| 1 | DRDY | 8 | ECPY |
| 2 | CSCT | 9 | EFLS |
| 3 | BFUL | 10 | SCDQ |
| 4 | PEND | 11 | MPED |
| 5 | DCHG | 12 | MPCM |
| 6 | ESEL | 13 | MPST |

- The SH-1 can only set bits: a write sets the bits written as 1 and leaves the others. The host can
  only clear bits: its write clears the bits written as 0 [srg320:CDB/YGR.xlsx] [LW:host-commands].
  The firmware relies on it: it writes single-bit masks such as `0x0001`, `0x0002`, `0x0400`
  [measured], never a read-modify-write.
- At the end of startup the firmware writes `0x0be1`: CMOK, DCHG, ESEL, EHST, ECPY, EFLS, MPED
  [measured]. Until then the host reads what the chip holds after its reset (0 on the bench
  //? not measured on a console for this window).
- Which event sets which bit is in the pages that own the events.
- The chip drives the host's interrupt line from HIRQ and the HIRQ mask. //? The rule (any bit set
  in both) is the emulators' and the native's, not measured here.

### 4.4 The transfer FIFO and DMA channel 1

Everything bigger than a response (sectors, the TOC, file information, subcode) moves through the
data port. The chip holds a small FIFO between the host and DMA channel 1.

- FIFO depth: 6 to 8 words [srg320:CDB/YGR.xlsx]; Ymir and the bench use 6 [LW:board]. The
  firmware's end-of-transfer path copies at most six leftover words by hand [LW:data-transfer],
  which fits six.
- Transfer control `0x02` [srg320:CDB/YGR.xlsx] [LW:board] [measured]:
  - Bit 0, direction: 0 toward the host, 1 from the host.
  - Bit 1, FIFO reset.
  - Bit 2, transfer enable. Setting it toward the host makes the chip request DMA at once and fill
    the FIFO: on a console the first DREQ1 came about 50 ns after the SH-1's write of 4 and the
    first burst moved 5 words [srg320:CDB/logs 40MHz/data transfer to host (start)].
  - Bit 2 does not read back as written. On a console the SH-1 read the register as `0x0000` near
    the end of a transfer toward the host, after it had written 4 [srg320:CDB/logs 40MHz/data
    transfer to host 100,101 (end)]. The firmware reads bit 2 as "the FIFO is empty": when the host
    ends a transfer from the host it copies words from the data port while bit 2 reads 0 and the
    channel still had words to move [LW:data-transfer]. //? The exact rule (bit 2 reads 1 when the
    FIFO is empty, whatever was written) is the bench's; one console read agrees with it.
  - Bit 3: unknown. The firmware writes it with 8 at the end of every transfer.
- The firmware's sequence [measured, on the bench]:
  - Toward the host: write 2 (FIFO reset), write 0; program channel 1 (source the DRAM, device the
    data port, word count, then its control); write 4 (enable); write `0x0002` (DRDY) to HIRQ.
  - From the host: write 3, write 1; program channel 1 (device the data port, destination the
    DRAM); write 5; write DRDY.
  - At each channel end with more sectors: channel 1 is reprogrammed for the next slot without
    touching the transfer control. At the last: write 8 (toward the host) or 9 (from the host).
  - When the host sends End Data Transfer: read the channel's remaining count, read the transfer
    control, write 8.
  - The firmware never clears DRDY: a host that waits for it must clear it before the command that
    opens the transfer [LW:data-transfer].
- DMA channel 1: single address between the DRAM and the data port with DACK, request on DREQ1
  low level, burst mode, 16-bit units, end interrupt on. One sector or block per programming; the
  end interrupt chains the next sector [LW:sh7034] [measured].
- On a console the chip asks for words when the FIFO has room, and the SH-1 answers each DREQ1
  with a burst of 4 or 5 words, 100 ns each (one DRAM column cycle) [srg320:CDB/logs 40MHz/BUS-A
  read by DMA] [srg320:CDB/logs 40MHz/BUS-A read by CPU].
- The startup check shows one more chip fact: after the SH-1 sends four words toward the host by
  DMA, a FIFO reset and a change of direction to "from the host", the SH-1 reads the same four words
  back at the data port [measured, the check's sequence]. A console passes this check: its
  Get Hardware Info answered hardware flag 0, no failed check [srg320:CDB/logs 40MHz/BUSA response
  GetHardwareInfo] [LW:structure]. So a FIFO reset does not erase the words it held.

### 4.5 The CD-ROM decoder side

The drive's data stream (bit clock, word clock, data and the C2 error flag) and its subcode stream
go to the interface chip, not to the SH-1 [LW:board]. The chip finds sector headers, hands each
sector to the SH-1's DMA channel 0, and reports a status per sector. Sync detection, descrambling
and the per-form error checks are the chip's: the firmware does none of them on a normal read.

- **Header found.** When the chip finds a sector's sync and header it sets bit 4 of `0x06` (and
  asserts IRQ7 if `0x0a` enables it), and sets bit 7 of the decoder control, which opens DREQ0
  [srg320:CDB/YGR.xlsx: "DWE, set by hardware when the CD block header is detected, enables DREQ0"]
  [srg320:CDB/logs 40MHz/IRQH int]. On a console the SH-1 cleared the flag about 3 µs after IRQ7
  rose.
- **Sector data.** One DREQ0 per 16-bit word, answered by one DMA cycle (cycle steal), at the
  drive's data rate [srg320:CDB/logs 40MHz/DREQ0 (start)]. DMA channel 0: single address from the
  chip with DACK to the DRAM, destination incremented, request on the DREQ0 falling edge, cycle
  steal, 16-bit units, end interrupt on, 1170 words (2340 bytes, header to the end of the sector)
  [LW:sh7034] [measured].
- **Decoder control `0x1a`.**
  - Bits 2..0: 2 when a read starts (the firmware is waiting for steady headers), 7 once the
    headers come one sector period apart (sectors are being taken), 0 when stopped [LW:sector-reads]
    [measured: `0x40` -> `0x42` -> `0x47`].
  - Bit 7 (DWE): set by the chip at each header; the firmware clears it before it arms each sector
    transfer. A console read `0x11c7` and wrote back `0x1147` [srg320:CDB/logs 40MHz/REG1A disable
    DREQ0].
  - Bit 6: set by the firmware's drive setup and kept set ever after. Bit 4: cleared at that setup;
    the firmware copies the MPEG card's audio-transfer setting into it at every periodic status
    [LW:drive]. //? What bits 4 and 6 do in the chip.
  - Bits 8 and 12: unknown. One revision writes them (`0x1100`) on boards with the 20-pin drive
    [LW:firmware-revisions]; the console capture above shows them set and written back.
  - Startup writes 0 to the whole register when it releases the chip.
- **Decoder status `0x1c`.** Read once per sector, at the channel end, before the next sector is
  armed [measured]. Only the low byte is used. How the firmware reads it [LW:sector-reads]:
  - `0x01` an error in a mode 1 sector, `0x02` in a mode 2 form 1 sector, `0x04` in a form 2 sector,
    `0x20` an error in any mode. The form 2 bit is ignored when the sector's EDC field is zero,
    which is how a form 2 sector says it carries no EDC. So these are the chip's EDC (or CRC)
    checks per form //? (the chip's own definition is not known).
  - `0x40`: the header's mode byte is unreliable; the firmware replaces it with the mode it saw when
    it locked.
  - //? Whether any bit reports the drive's C2 flag directly.
- **Correction.** The chip does not correct. The firmware corrects mode 1 and form 1 sectors itself
  with their P and Q parity (sector-reads page).
- **Once locked**, the firmware disables the header interrupt and runs the read on DMA channel 0's
  end interrupt alone: one interrupt per sector [measured].

### 4.6 Access timing seen from the host

From logic analyser captures of a console [srg320:SCU/logs] [srg320:CDB/logs 40MHz]:

- A word read of a command register: one A-bus cycle of about 190-270 ns, no AWAIT from the chip;
  the SH-2 access takes about 750 ns (about 21 cycles of a 28.6 MHz SH-2) [srg320:SCU/logs/CD
  register read word @85MHz] [srg320:CDB/logs 40MHz/BUSA response GetHardwareInfo].
- Host writes to the registers are posted by the SCU: the SH-2 side takes about 130 ns, but a read
  right after them waits for them, about 1 µs [srg320:SCU/logs/CD registers write @85MHz]
  [srg320:SCU/logs/CD registers access @85MHz].
- The data port: the chip holds AWAIT on each data-port cycle, about 150 ns, longer while it has no
  word to give (about 250 ns at the end of a transfer) [srg320:CDB/logs 40MHz/0x25818000 read
  word] [srg320:CDB/logs 40MHz/data transfer to host 100,101 (end)].
- A longword read at `0x25818000` is two 16-bit A-bus cycles of about 260 ns each; the SH-2
  access takes about 1 µs, and a CPU copy loop moved a longword every 1.32 µs, about 3 MB/s
  [srg320:SCU/logs/CD data read long @85MHz].
- A word read at `0x25818000` also made two A-bus cycles (address bit 1 at 0 and then 1), while a
  word write there made one [srg320:CDB/logs 40MHz/0x25818000 read word] [srg320:CDB/logs
  40MHz/0x25818000 write word,0x25818004 write long]. Since the chip does not see address bit 1,
  both read cycles reach the data port. //? Whether the chip then gives two FIFO words and which
  one the SH-2 gets: the capture's data was 0 in both. The library reads sector data at
  `0x25818000` by longwords and the TOC at `0x25898000` by words [LW:host-commands], which fits a
  word read at `0x25818000` costing two words.
- SCU DMA reading the data port: one word every 300-375 ns, about 5.3-6.7 MB/s, the SH-1 refilling
  the FIFO in bursts behind it [srg320:CDB/logs 40MHz/BUS-A read by DMA]. A CPU loop read one word
  every 1.0-1.4 µs [srg320:CDB/logs 40MHz/BUS-A read by CPU].

## 5. Interrupts into the SH-1

| Source | SH-1 input | Raised when | Priority | What the firmware does |
| --- | --- | --- | --- | --- |
| Interface chip "IRQ L" | IRQ6 | An enabled bit of `0x04`: the host wrote CR4 | 6 | Takes the command (4.2) |
| Interface chip "IRQ H" | IRQ7 | An enabled bit of `0x06`: a sector header, a subcode frame | 8 | Times the headers while locking; collects a subcode symbol |
| DMA channel 0 end | DEI0 | A sector is in its slot | 8 | Reads the decoder status, arms the next sector |
| DMA channel 1 end | DEI1 | A transfer's sector or block has moved | 8 | Arms the next sector, or ends the transfer |
| ITU3 input capture B | IMIB3 | Falling edge of the drive's byte strobe COMREQ | 6 | Starts the next link byte (drive page) |
| SCI0 receive | RXI0 | The last byte of a link frame | 6 | Ends the link frame (drive page) |
| ITU4 compare A, compare B, overflow | IMIA4, IMIB4, OVI4 | Timer deadline, posted work, time base wrap | 6 | Section 7 |
| ITU2 captures A and B | IMIA2, IMIB2 | The MPEG card's interrupts | 6 | Extensions page |
| DMA channels 2 and 3 end | DEI2, DEI3 | MPEG card transfers | 6 | Extensions page |

- Both IRQ inputs are level-sensed: the chip holds its line while an enabled flag is set, and the
  firmware's flag write releases it [LW:board] [LW:sh7034] [measured].
- Higher number is higher priority. The firmware's idle level masks only levels 0..2, so every
  source above interrupts the idle loop [LW:structure].
- Every other interrupt source is left at priority 0 or has its enable clear [LW:structure].
- IRQ6 is enabled last of all at startup (section 8). IRQ7's priority is set when the read machinery
  is set up, just before.

## 6. DMA requests

| Channel | Request | Moves | Mode |
| --- | --- | --- | --- |
| 0 | DREQ0 from the chip, falling edge | Sector data, chip to DRAM, 1170 words per sector | Single address, cycle steal, 16-bit |
| 1 | DREQ1 from the chip, low level | Transfers between DRAM and the data port, either way | Single address, burst, 16-bit |
| 2 | ITU1 capture A (the card's video data request) | Words to a card register | Dual address, cycle steal, 16-bit, no interrupt |
| 3 | ITU0 capture A (the card's audio data request) | Words to a card register | Dual address, cycle steal, 16-bit, no interrupt |

[LW:board] [LW:sh7034] [measured].

- The DMA controller is stopped and every channel cleared at startup, then enabled with fixed
  priority [measured].
- A DMA address error stops all channels and writes 8 to the transfer control; nothing tells the
  waiting work, so a read or transfer in progress stalls until the host restarts it
  [LW:structure].

## 7. The SH-1's other peripherals

| Peripheral | Use | Set up as |
| --- | --- | --- |
| ITU4 | The firmware's time base | Free-running at φ/8 = 2.5 MHz, overflow interrupt on (a wrap every 26.2 ms extends the count); compare A for its software timers, compare B to post work from interrupt handlers a moment later [LW:kernel] [LW:sh7034] [measured] |
| ITU3 | Drive link strobe | Capture B on COMREQ's falling edge, interrupt on [LW:sh7034] [measured] |
| ITU0, ITU1 | MPEG card data requests | Capture A on falling edges as DMA requests for channels 3 and 2 |
| ITU2 | MPEG card interrupts | Captures A and B on falling edges |
| SCI0 | Drive link | Clocked synchronous, internal clock out on SCK0, 50,000 bit/s (a byte in 160 µs), transmit and receive on [LW:sh7034] [measured] |
| SCI1 | Test pads only | Section 9 |
| Port A | PA7 interface chip reset (output), PA9 unused output | Other Port A pins are bus, DMA and timer functions |
| Port B | PB6 de-emphasis output `DEMP` (from the current track's pre-emphasis bit), PB2 COMSYNC input, PB10 TEST input | Others are serial, IRQ and timer functions |
| Port C | PC0 strap on one revision only | Inputs, unused by the firmware |
| BSC | Section 2 | Once at reset |

- At reset the firmware first puts every module in a quiet state: interrupt priorities 0, user
  break cleared, watchdog stopped, timer pulse output off, both SCIs off (synchronous mode, 50,000
  bit/s), A/D off, all five ITU channels stopped with their counters 0, compare registers `0xffff`,
  flags and enables cleared, the DMA controller stopped [measured].
- ITU4 is started near the end of startup, just before the read and link setup; the drive link's SCI0
  and ITU3 capture are switched on after it [measured].
- The A/D converter, the watchdog and the timer pulse output are not used.

## 8. From reset until commands are taken

The board's view of a reset, from the bench with the firmware's instruction timing
[measured: board_s01]. Times are from the end of reset at 20 MHz.

| Time | What the board sees |
| --- | --- |
| 0 | Reset. Interrupts masked, on-chip RAM cleared |
| 0.39 ms | On-chip modules quieted (section 7), bus state controller set, ports programmed with PA7 low, then PA7 high: the interface chip leaves reset. The firmware then resets the chip's registers: transfer control 2 then 8, both enable registers 0, both flag registers 0, decoder control 0, `0x0c` = 3 |
| 0.39 ms | DRAM refresh started; one word written and read back every 512 bytes, up to and including the word just past the 512 KB (`0x09080000`) //? how the board decodes that word |
| 0.4..395 ms | DRAM test: address lines, byte lanes, two complementary patterns over the whole buffer, then zero. Three attempts at most; a failure is recorded, startup goes on |
| 395.3 ms | Interface checks: the two enable registers written and read back (4.1); the FIFO data check (4.4) |
| 395.3..432.2 ms | MPEG card check, about 37 ms (extensions page). Without a card every check fails and the card is marked absent |
| 432.2 ms | Checksum of the mask ROM (kept for command `ff` and the monitor, not acted on) and the TEST pad read: high, normal start; grounded, the monitor (section 9) |
| 432.2..433.0 ms | Transfer state reset (channel 1 off, transfer control 8, `0x0c` = 3), ITU4 started |
| 433.0 ms | Read and link set up: decoder enables 0, decoder flags 0, decoder control 0 then `0x40`, IRQ7 priority 8, SCI0 on, COMREQ capture on |
| 433.08 ms | Command flags cleared (`0x04` = 0), IRQ6 priority 6, command interrupt enabled (`0x08` = 1), HIRQ `0x0be1`, then CR1..CR4 = `0x0043 0x4442 0x4c4f 0x434b`, the bytes NUL `CDBLOCK` |

- Commands are taken from the signature on: about 433 ms after reset, 3.6 million instructions.
  //? On a console, probably a few percent more: the model leaves out the DRAM refresh cycles.
- A command the host writes before then is lost: the chip latches it and sets its flag, but the
  flag is cleared just before the command interrupt is enabled, and no answer comes; the response
  registers keep the signature [measured: commands at 200 ms and 30 µs before the signature got no
  IRQ6 and no answer; the control, the same command after the signature, was answered].
- Until the signature the response registers read what the chip holds after its reset (0 on the
  bench) //?.
- The firmware has no other readiness signal for the host: the signature in CR1..CR4 is it.
- Failed self-tests do not stop startup. They set the hardware error bit that command `01` returns
  (host-commands page).
- A software restart (an exception, or the reset part of Initialize CD System) runs the same
  checks again, DRAM test included, except that the hardware reset of the SH-1 and drive does not
  happen [LW:structure].

## 9. The test pads and the serial monitor

TP3 is the TEST input (PB10, pulled high), TP2 SCI1's transmit and TP1 its clock. With TP3
grounded at reset the firmware does not start normally. It sends a two-byte report on SCI1 in
clocked synchronous mode at 50,000 bit/s: the low byte of the firmware's checksum (0 when the mask ROM is intact), then a byte of
self-test results (bit 0 address lines or byte lanes, bit 1 patterns, bits 4..6 the card checks;
bit 2 is set on a passing board) [LW:structure] [measured: `00 74` on a board without a card, the
card bits set]. It then waits for TP3 to read high continuously for 200,000 polls, switches SCI1 to
asynchronous 8N1 at about 9600 bit/s (9470) with PB10 as the receive line on TP3, and runs a
monitor: every byte echoed, `:` as the prompt, and three commands on a line ended by CR, `R
address` (answers `>` and four hex digits), `W address value` and `L address [value]` (one access
repeated until the next CR), refused for the mask ROM past its first 32 bytes, the on-chip RAM past its
first eight bytes and the on-chip peripherals [LW:structure] [measured: `R 9000100` answered `>1234`
for a DRAM word `0x1234`]. The report's second byte is sent once more at 9600 bit/s before the
first prompt [measured on the bench; LW:structure says whether a board does it is unknown].
The kernel never starts in this mode and the host gets no signature.

## 10. The R-W subcode path

- The drive's subcode stream goes to the interface chip. For each subcode frame (7350 a second at
  single speed, 98 per sector) the chip sets bit 5 of `0x06`, and with it bit 6 at the first frame
  of a 98-frame block, and presents the frame's R..W bits as a six-bit symbol in bits 5..0 of
  `0x18` [LW:subcode] [srg320:CDB/YGR.xlsx: `0x18` holds six bits] [measured].
- The P and Q bits do not come this way: the firmware gets Q from the drive's link reports (drive
  page).
- The firmware enables the subcode frame interrupt (`0x0a` = `0x20`) only while an audio track plays
  with the R-W setting of Initialize CD System on, and disables it at a pause [LW:sector-reads]
  [measured: with the setting, 1490 IRQ7 for a 16-sector play and 1392 symbol reads; without it,
  none past the first].
- Per frame interrupt: read the flags and their enables, write `0xff9f` to `0x06` (clears bits 5
  and 6), read the symbol at `0x18` [measured].
- Frames between two interrupts leave no symbol: the firmware counts the frames it missed by time
  (340 counts of ITU4 per frame at single speed) and keeps its packs in step [LW:subcode].
- The symbols go into the DRAM ring (section 3); the decoding and the host's side are on the
  subcode page.

## 11. Open questions

- `0x0c`, `0x0e`, transfer control bit 3, decoder control bits 4, 6, 8 and 12: no known function.
- The decoder status bits' exact definitions; whether the C2 flag shows in them.
- The rule behind transfer control bit 2's reads; the FIFO's depth (6 assumed, 6-8 in the sheet).
- What a word read at `0x25818000` does to the FIFO (4.6).
- Which host-side register numbers other than 0, 2, 3 and 6..9 exist.
- How the board decodes the DRAM probe's word at `0x09080000`.
- The response registers' and HIRQ's contents between the chip's reset and the signature.
- Boot time on a console.
