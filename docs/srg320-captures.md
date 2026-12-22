# srg320's logic-analyser captures, read against the native emulator

Version 0.1.2, 22-12-2026 (created 05-12-2026; 0.1.2: #189, the low work RAM line fill measured on our console).
Sebastian Toyos.

srg320 (the author of the Saturn core for MiSTer) published, in
[srg320/Saturn_hw](https://github.com/srg320/Saturn_hw) (read at commit `ee329ee81be4`), screenshots of a
logic analyser on a real Saturn's buses: `SCU/logs` (33), `DCC/logs` (6) and `CDB/logs 40MHz` (26). This
document reads all 65 into numbers and puts each access beside the rule the native emulator (`emu/src`)
uses for it.

**A capture is someone else's measurement.** It moves nothing in the native by itself: where a capture
and the native disagree, the native changes only after a control of ours (a console probe, or a capture
of our own) gives the same answer (`docs/decisions.md`, #23's method). Each access below names that
control.

Only the screenshots were read. The repository also holds disassemblies of Sega's firmware; none was
opened, and nothing here comes from them.

## Method

- **Sample clocks.**
	- SCU and DCC captures: 85.000 MHz, 11.765 ns a sample. Their MCLK row measures 3.162 to 3.171
	  samples a period over 80 periods; 85 / 26.8466 = 3.166, so the console ran at 26.8466 MHz (the
	  320-dot mode) and **1 MCLK = 37.25 ns = 3.166 samples**. Our own `bus_timing` ran in the same mode
	  (`sdk/tests/bus_timing/main.c`, `VDP2_TVMD_HORZ_NORMAL_A`), so cycles compare directly.
	- The 2024 and 2025 captures with no MCLK row (SCSP register read and word write, VDP2 register
	  read, LWRAM write, ROM read, SRAM read) are taken at 85 MHz too: their file names say so and their
	  strobes come out in the same lengths as the others'. `//?` no clock row to prove it.
	- The two `SSH2 IRL` captures sample at 85/16 MHz (188 ns): their V_CNT steps every 336.5 samples,
	  which is one line (63.5 us) only at that rate.
	- CDB captures: 40 MHz, 25 ns. Confirmed by the CD serial bit clock (9.36 samples a bit, 234 ns, a
	  2x drive at 48 bit clocks a stereo sample) and by a 16-bit CD word every 226 to 227 samples (5.66 us).
- **Cursors.** A cursor's label is its distance in samples from the bold reference cursor. The scale
  (px a sample: 12.44 at the 2x zoom, 6.22 at 1x, 8.71 for the 2024 captures, 4.357 for the 2025 VDP2
  register read, 6.2 to 6.9 for the CDB captures) is taken from one labelled cursor against the
  reference; every other cursor of the capture then reproduces its own label to 0.1 sample.
- **Levels.** A row's level is read from where its red trace sits in the row's band, so an edge is
  placed to about 0.1 sample at 12.4 px a sample and 0.2 at 6.2. The figures below are rounded to that.
- **Conversions.** ns = samples x 11.765 (85 MHz) or x 25 (40 MHz); MCLK = samples / 3.166. A
  percentage is the difference over the native's figure.
- **The native's figures** are `WAIT_AREAS` in `emu/src/system_bus/system_bus.cpp` (hundredths of a
  cycle, the access state included), measured on our console by `bus_timing` (#23). A **read** figure is
  what the CPU waits; a **write** figure is what the CPU waits for a write with the bus free; a **hold**
  figure is how long the bus stays busy after a write, so the next access waits for it.

The full pulse table is the appendix. The sections below take the accesses one by one.

## The short list

| Access | Native | Capture | Verdict | Issue |
|---|---|---|---|---|
| CD block register word read (A-bus CS2) | nothing charged | 49.1 samples on the C-bus, 15.5 MCLK | disagree | #186 |
| CD block data port long read | nothing charged | 81.1 to 84.1 samples, 25.6 to 26.6 MCLK | disagree | #186, #179 |
| CD block register writes | nothing charged | 11 samples on the C-bus, A-bus strobes 22 to 23 apart | disagree (small) | #186 |
| Sound RAM read long | 49.43 | 50.6 MCLK | agree (2.4%) | |
| Sound RAM writes back to back | hold 34.30 | 32.9 to 33.2 MCLK apart | agree (3.6%) | |
| Sound RAM write with the bus free | 15.24 | 3.5 MCLK on the C-bus | disagree | #193 |
| SCSP register write word | nothing charged | B-bus 5.7 MCLK, then the SCSP busy 8.5 to 12.0 | disagree | #187 |
| SCSP register read word | nothing charged | 64.5 MCLK behind a write | disagree | #187 |
| SMPC register read | 9.32 | 7.5 MCLK on the C-bus | agree | |
| SCU register write | 1.00 | 3.5 MCLK on the C-bus | disagree (about 1 cycle, unmeasured) | #192 |
| VDP1 VRAM read long | 46.21 | 46.4 MCLK | agree (0.4%) | |
| VDP1 VRAM write long / word | hold 12.20 / 11.12 | 11.1 / 10.2 MCLK | agree (10%) | |
| VDP1 register write word | hold 0 | same B-bus cycle as a VRAM word write | disagree | #192 |
| VDP2 VRAM read long | 40.97 (display off) | 37.6 MCLK | disagree (8%) | #76 |
| VDP2 VRAM writes back to back | hold 6.07 | 5.7 to 6.0 MCLK apart, and stalls of 7.9 to 9.2 | agree; stalls not modelled | #76 |
| VDP2 VRAM write word | hold 5.37 | about 4.9 MCLK | agree | |
| VDP2 register write word | hold 0 | 5.0 MCLK apart back to back | disagree | #192 |
| VDP2 register read | 40.59 | 35.1 to 35.4 MCLK | disagree (13.5%; another register) | |
| B-bus read: the C-bus held for all of it | one CPU held | CS2 low through the whole B-bus access | agree | #78 |
| SCU indirect DMA C-bus to B-bus | the CPU never leaves the bus | the master off the C-bus about 45 MCLK an entry | no counterpart | #190, #123 |
| SCU direct DMA C-bus to B-bus | start immediate | first source read 14.2 MCLK after the start | disagree | #190, #123 |
| SCU DMA from the A-bus | 1 cycle a unit, source free | one A-bus word every 25 to 29 samples, 15.8 to 17.7 MCLK a long to VDP1/VDP2 | disagree | #190, #123 |
| Low work RAM word read / writes back to back | 8.38 / hold 7.34 | 6.95 MCLK a word | agree | |
| Low work RAM line fill | 57.0 since #189 (0 when this was read) | 55.6 MCLK a line | agree (2.5%) | #189 |
| BIOS ROM read word / long | 9.32 / 17.50 | 7.8 / 15.6 MCLK | agree | |
| Backup RAM read | nothing charged | 7.5 MCLK | disagree | #188 |
| Slave SH-2 interrupt levels | the slave gets no interrupt | IRL changes at HBLANK, VBLANK-IN, VBLANK-OUT | no counterpart | #191 |
| CD block side (gate array, SH-1 DMA, A-bus waits) | the board is not on this branch | see below | no counterpart | #179, #182 |
| Get Hardware Info's answer | 0201/0000/0400 | CR2 0002, CR3 0000 | disagree (CR2) | #173 |

## The C-bus side of A-bus accesses (SCU captures)

The native charges **nothing** for an access to the A-bus's CS2 area (the CD block's registers at
`0x25890000` and its data port at `0x25818000`): `WAIT_AREAS` has no row for it.

- **Register word read** (`CD register read word`, `CD registers read`). The C-bus CS2 stays low
  49.0 to 49.1 samples (578 ns, **15.5 MCLK**) in all four reads (0 to 49.1, 66.2 to 115.0, 190.1 to 239.2).
  Inside it the SCU runs one A-bus cycle: ARD low 22 samples (+12.1 to +34.0), ACS2 low 16 samples
  (+15 to +31.1, 188 ns); the SCU releases CWAIT 45 samples after CS2 falls.
- **Data port long read** (`CD register read long`, `CD data read long`). C-bus 81.1 and 84.1 samples
  (954 and 989 ns, **25.6 and 26.6 MCLK**); a read loop takes 111 samples a long. The SCU runs two ACS2
  strobes of 22 samples with 6 high between (+16 to +38, +44 to +64/66), ARD low 54 to 57 samples,
  CWAIT released at +77/+80. In `CD registers access`, a long read at CA 1890008h takes 84 samples
  (109.2 to 193.2), the same length.
- **Register writes** (`CD registers write`, `CD registers access`). Posted: the C-bus strobe is
  11 to 12 samples (3.5 MCLK) and the CPU goes on. The A-bus write (ACS2/AWR0 low 16 samples) starts
  15 samples after the C-bus write; back-to-back A-bus writes come 22 to 23 samples apart (7.0 to 7.3
  MCLK), so a third write in a row waits for the first two.
- **Verdict: disagree.** A CS2 register read costs 15.5 MCLK on this console and a data port long
  read 25.6 to 26.6; the native charges neither. The CD block's own side of the same accesses is
  below (CDB captures).
- **Control:** a `bus_timing` kernel reading HIRQ (`0x25890008`) and the data port, and a run of
  back-to-back register writes, on our console (the A-bus settings of Janus's start in force, since the
  strobe length depends on them: see the CDB section).

## Sound RAM and the SCSP

- **Sound RAM read long** (`SCSP RAM read long`). C-bus 3.1 to 163.2 = 160.1 samples = 1.88 us =
  **50.6 MCLK**; the SCU runs two B-bus cycles (BCSS 19.2 to 73.2 and 79.2 to 145.2: 54 and 66 samples).
  Native 49.43: **agree** (2.4%).
- **Sound RAM write long** (`SCSP RAM write long`, `... 2`). One B-bus cycle a long, BCSS low 56.9 to
  60.2 samples. Back-to-back B-bus writes 104.1 and 105.0 samples apart = **32.9 to 33.2 MCLK**; native
  hold 34.30: **agree** (3.6%).
	- A write that finds the B-bus free takes 11.1 samples on the C-bus (**3.5 MCLK**); a write that
	  finds the previous one still on the B-bus is held 68 and 106 samples.
	- The native charges 15.24 for a write with the bus free. That figure is our console's write
	  followed by 15 NOPs (15.37, #23): with writes 33 MCLK apart on the B-bus, 15 NOPs don't free the
	  bus, so the figure carries part of the hold. **Disagree on the split** (the total of a run of
	  writes agrees).
	- Control: one sound RAM write between more than 40 NOPs, timed by the FRT.
- **SCSP register write word** (`SCSP register write`, `SCSP register write word`). C-bus 10 to 11
  samples; BCSS low 18 samples (**5.7 MCLK**); after it the SCSP holds BRDYS high (busy) 27 to 38 samples
  (8.5 to 12.0 MCLK). Back-to-back B-bus writes come 50 to 63 samples apart (**15.8 to 19.9 MCLK**); the
  C-bus side of a held write lasts 40 and 61 samples. In the single-write capture: BCSS -17.8 to +1.0
  (18.8 samples), BRDYS high -0.9 to +36.9.
- **SCSP register read word** (`SCSP register read`). C-bus CS2 low -80.0 to +124.2 = 204.2 samples =
  2.40 us = **64.5 MCLK**, behind a posted write (C-bus -92.0 to -81.1). The B-bus: the write's BCSS
  -60 to -41.9, then the read's two cycles, 0.1 to 44.1 (44 samples) and 50.1 to 107.1 (57); BRDYS high
  -43 to -8, +10 to +37.1 and +60.1 to +99.2; CWAIT released at +120.2. Counted from the end of the
  write's busy time (-8) the read takes about 132 samples (**41.7 MCLK**). `//?` a read with the bus
  free was not captured.
- **Verdict for the registers: disagree.** The native does not time SCSP register accesses
  (`system_bus.cpp`, the comment over the SCSP area says it won't be modelled); on this console a
  register write keeps the SCSP busy about 16 to 20 MCLK and a read costs about 42 MCLK.
- **Control:** `bus_timing` kernels for an SCSP register read, a register write between NOPs, and
  register writes back to back.
- The same `SCSP register write word` capture holds an SMPC read (CA 0100062h): CCS0 low -20.7 to
  +3.1 = 23.8 samples = **7.5 MCLK**; native 9.32 with the access state: **agree**.

## SCU registers, VDP1, VDP2

- **SCU register long write** (`SCU register write`, IMS). C-bus 3.1 to 14.1 = 11 samples (3.5 MCLK),
  CWAIT +10.1 to +16.2. The VDP1 VRAM write's C-bus strobe is the same 11 samples, and our console times
  that write at 2.06 cycles; the native charges an SCU register write 1.00. Probably one cycle short;
  `//?` our console has no SCU register write figure.
- **VDP1 VRAM read long** (`VDP1 VRAM read long`). C-bus -11.8 to +135.2 = 147.0 samples = **46.4 MCLK**;
  two BCS1 cycles, 0.1 to 54.1 and 60.2 to 117.2. Native 46.21: **agree** (0.4%). Word and byte reads
  were not captured; our console times every size the same, which fits two B-bus cycles for any size.
- **VDP1 VRAM writes** (`VDP1 VRAM write long`, `... word`). Long: C-bus 11.1 samples, BCS1 22.1 (13
  address, 10 data), the CPU paced every 38 samples. From the C-bus start to the B-bus end: 35.1 samples
  = 11.1 MCLK, against the native's hold of 12.20. Word: C-bus 12.2, BCS1 19.2 (12.2 address, 7 data);
  32.4 samples = 10.2 MCLK against 11.12. **Agree** within 10% (the native is about one cycle longer;
  back-to-back writes were not captured, so the hold itself is not seen).
- **VDP1 register word write** (`VDP1 register write word`). The B-bus cycle is the VRAM word write's,
  BCS1 19.2 samples. The native holds a VDP1 register write 0. **Disagree**; control: VDP1 register
  writes back to back (`bus_timing`).
- **VDP2 VRAM read long** (`VDP2 VRAM read long`). C-bus -11.8 to +107.2 = 119.0 samples = 1.40 us =
  **37.6 MCLK**; BCS2 1.0 to 39.2 and 48.2 to 89.2, BRDY2 wait +5.1 to +34.2 and +53.1 to +84.2. Native
  with the display off 40.97: **disagree** (8%). The display state of the capture is unknown; with it
  on, the native (#76's slots) would only be longer. Informs **#76**.
- **VDP2 VRAM write long** (`VDP2 VRAM write long`). B-bus 13 samples (6 address, 7 data); back to back
  every 18 to 19 samples = **5.7 to 6.0 MCLK**; native hold 6.07: **agree** (1%). Every 4 to 6 writes the
  VDP2 holds BRDY2 high 29.2 samples (33.0 to 62.2, **9.2 MCLK**) and 25 (138.2 to 163.1, **7.9 MCLK**),
  and the C-bus writes behind them last 46 and 42 samples instead of 11 to 18. The native's display-off
  model has no such stall. `//?` whether it is the slots the display's cycle pattern leaves or something
  else (refresh): informs **#76**.
- **VDP2 VRAM write word** (`VDP2 VRAM write word`, scale 6.524, no cursors). C-bus 11 to 12 samples,
  B-bus 9 to 10, the CPU paced every 31 to 32. The hold is bounded at 15 to 16 samples (**4.9 MCLK**);
  native 5.37: **agree**.
- **VDP2 register word write** (`VDP2 register write word`). BCS2 10 samples; back to back every 15.9
  samples (**5.0 MCLK**); C-bus 11. Native hold 0: **disagree**; control: VDP2 register writes back to
  back.
- **VDP2 register read** (`VDP2 register read`, 2025, CA 1F80002h). C-bus 111.1, 111.3 and 112.2
  samples = **35.1 to 35.4 MCLK**; two B-bus cycles a read (36 and 38.1 samples) with BRDY2 waits of 26
  and 30. The native's 40.59 is our console's VCNT read: **disagree** by 13.5%, but on another register.
  Control: our `bus_timing` reading this capture's register and VCNT in one run.
- **The C-bus held for the whole B-bus access** (#78). In every B-bus read here (sound RAM, VDP1 VRAM,
  VDP2 VRAM, VDP2 register, SCSP register) the C-bus CS2 stays low from the start to the end of the
  B-bus cycles. That is the native's rule for one CPU. A capture with one CPU can't show the pair #78
  is about.

## SCU DMA

The native: `SCU_DMA_WRITE_CYCLES = 1`, one cycle a B-bus 16-bit unit or a C-bus long; the source read is
free and the start immediate; the CPU is never held off the bus (the comments over the DMA code say item 08's
hold, the level priorities and the table entry reads are not modelled).

- **Indirect DMA, C-bus to B-bus** (`indirect DMA CBUS-BBUS 0` to `5`).
	- The SCU asks the master for the C-bus (CBREQ_N low); the master grants it (CBACK_N low) 65.1
	  samples later (**20.6 MCLK**) in capture 0 and 27.1 (**8.6 MCLK**) in capture 4. The SCU's first
	  SDRAM access comes 19 samples after the grant.
	- The SCU gives the bus back: CBREQ_N rises, CBACK_N follows 10 to 11 samples later (68.0 to 79.0,
	  68.1 to 78.1, 31.1 to 41.1).
	- The master is off the C-bus about 143 samples (**45 MCLK**) for an entry (grant at 0, release at
	  143 across captures 0 and 1); the next request comes about 21 samples after the release.
	- The VDP2 write on the B-bus: address 7 samples, data 6. In capture 3, while BDTEN_N is low with
	  data on BD, BRDY2_N toggles every 6 to 7 samples (about 2 MCLK). `//?` what one toggle carries.
	- **No counterpart**: the native never holds the master off the C-bus.
- **Direct DMA, C-bus to B-bus (VDP2)** (`run DMA CBUS-BBUS`). The D0EN write ends at +11.1; the SCU's
  first SDRAM access is at +56.1 (45 samples, **14.2 MCLK** after the start); the B-bus address at +81.1,
  data at +88.2; BRDY2 held +102.2 to +115.2. The capture is too short for a rate. **Disagree** on the
  start (the native starts at once).
- **DMA from the A-bus** (`run DMA ABUS-BBUS (SCSP/VDP1/VDP2)`, `run DMA ABUS-CBUS`).
	- The source: one A-bus word every 25 to 29 samples (295 to 340 ns): to VDP1 about 28, to VDP2
	  25 to 26, to the C-bus 25.7, to the SCSP 25 with a stall of 54 when the SCSP is busy. ARD stays low
	  through the run; ACS2 low 19 to 22 a word.
	- The start: from the end of the D0EN write to the first ARD, 37 to 38 samples (to the B-bus) or
	  63.1 (to the C-bus); the first ACS2 at +41.1 / +66.1. The first B-bus address comes at +104 to
	  +107, after three source words, and the B-bus side follows the A-bus with BDTEN pauses.
	- To the SCSP: BCSS 104.2 to 167.2 (63 samples), the next at 211.3 (107 apart, **33.8 MCLK** a
	  long).
	- So a long takes about 50 to 56 samples (**15.8 to 17.7 MCLK**) to VDP1 or VDP2, about 107
	  (**33.8**) to the SCSP and about 51 (**16.1**) to the C-bus; the native takes 2 cycles (1 to the
	  C-bus). **Disagree.**
- Informs **#123** (X-Men's attract misses tiles in timing windows: a DMA that ends 8 to 17 times
  later in the native's world changes which window it lands in).
- **Control:** `bus_timing` kernels timing (FRT) SCU DMA from the A-bus to VDP1, to VDP2 and to the
  C-bus, and C-bus to B-bus direct and indirect, with the CPU counting its own progress during the
  transfer (how long the master is held off).

## Low work RAM, BIOS ROM, backup RAM (DCC captures)

- **Low work RAM read** (`LWRAM read`) is a cache line fill: the address wraps 34, 36, 38, 3A, 3C, 3E,
  30, 32; one word every 22.0 samples (**6.95 MCLK**); the 16-byte line takes 176 samples = **55.6 MCLK**.
  A word read agrees with the native's 8.38 (with the access state). When this was read the native charged
  a low work RAM line fill, and a fetch there, nothing: **disagree**. The control, cached loads over low
  work RAM's lines timed by the FRT on our console (21-12-2026), gives 57 a line, which the native charges
  since #189. A loop running from it with the cache off is not measured, and its fetches charge nothing.
- **Low work RAM word writes** (`LWRAM write`) back to back every 22.0 samples = **6.95 MCLK**; native
  hold 7.34: **agree** (5%).
- **BIOS ROM read** (`ROM read`): word cycles of 25.0, 25.0 and 24.0 samples (**7.8 MCLK**); a long is two
  (15.6). Native 9.32 / 17.50 with the access state: **agree**.
- **Backup RAM read** (`SRAM read`, CA 0180000h): CCS0 0.1 to 24.0 and 88.1 to 112.1, 24 samples
  (**7.5 MCLK**). The native charges nothing: **disagree**. Control: a `bus_timing` kernel reading backup
  RAM.

## The slave SH-2's interrupt lines (`SSH2 IRL on vbin`, `SSH2 IRL on vbout`)

The native gives the slave no interrupt at all (`system_bus.cpp`: SCU interrupts do not go to the
slave). The captures show the slave's IRL lines move:

- BIRL_N (two bits shown) is 3h normally and 2h while VDP2_IRQH_N is low (HBLANK: low 90 to 91 samples
  = 17 us, every 336.5 samples = one line).
- At VBLANK-IN (VDP2_IRQV_N falls, 27.9 samples after IRQH) it goes 0h and stays there through the
  V-blank whatever HBLANK does.
- At VBLANK-OUT (VDP2_IRQV_N rises) it goes 1h until the next HBLANK-IN, then 2h/3h again.
- The master's CIRL_N goes 0h for 15 samples (2.8 us) at VBLANK-IN and about 11 at VBLANK-OUT.
- `//?` if the two bits are IRL2_N and IRL1_N, the levels are 0, 2 (HBLANK), 6 (V-blank) and 4 (after
  VBLANK-OUT). The captures don't name the bits.
- **No counterpart.** Control: a slave program with its interrupt mask low, counting by vector the
  interrupts it takes in a frame.

## The CD block's side (CDB captures, 40 MHz)

The native's CD block is high level (`CD_CMD_LATENCY` = 0.05 sectors); the SH-1 board (#178) is not on
this branch. So nothing here has a counterpart yet. It informs **#179** (the board's A-bus waits and gate
array) and **#182** (the SH-1's DMA cycles).

- **The A-bus strobe on the CD block's side.**
	- Data port word read (`0x25818000 read word`): ACS2 0 to 11.2 and 15.3 to 26.2; AWAIT low 6.4 and
	  5.9 samples inside the strobes, which they don't lengthen; ARD -0.8 to 27.1 (680 ns).
	- `0x25818004 read long`: ACS2 10.8 and 11, 4 apart, ARD 27.8, no AWAIT.
	- Data port word write: ACS2/AWR held **46.5 samples (1.16 us)**, AWAIT low 7.5 at its start.
	  Writes to `0x25818004/6`: about 10.6 samples.
	- Register writes (`0x25898008` word, `0x2589800C` long, the `0x2589xxxx` mirror): strobes 11.3 and 10
	  samples, about 2 apart. Register reads: HIRQ (0D81h) ACS2 12 samples (300 ns), ARD 15.5, no AWAIT;
	  `0x2589800C` (CDEFh) ACS2 10.8.
	- The strobe's length depends on the program: 7.5 samples (188 ns), 29.4 apart, in the 2021-05 BIOS and
	  game captures; 10 to 11 in the 2021-07 tests; 16 (register) and 22/20 (data port) at 85 MHz in the
	  SCU captures (188 / 259 ns). The SCU's A-bus settings differ between those programs.
- **The CPU reading the data port word by word** (`BUS-A read by CPU`): one word every 40 to 43 samples
  (1.0 to 1.08 us); ARD 13 to 14, ACS2 10, AWAIT 4 to 6.
- **The SCU's DMA reading the data port** (`BUS-A read by DMA`, `2`, `3`): one word every 12 samples
  (300 ns), 14 (350 ns) while the SH-1's DMA1 refills the gate array's buffer from its DRAM. A refill is
  SDREQ1 to SDACK1, then 4 to 5 page-mode words at **4 samples (100 ns)** each. In `DMA 3`, AWAIT is low
  6 samples at the start of each strobe. Informs **#182** and **#179**.
- **Data transfer to the host** (`data transfer to host (start)` to `100,101 (end)`). The words come at
  +1203, +1244, +1284, +1324, +1367 (words 0 to 4) and +9389, +9430, +9470, +9513, +9553 (words 97 to
  101), ARD 13 to 14 each, 40 to 43 apart. Words 4 to 97 are 8,022 samples apart (86 a word on average):
  the transfer pauses where no capture looks. The gate array asks DMA1 (SDREQ1) at the end of a word's
  read and DMA1 starts 13 samples later; at the start DMA1 moves bursts of 5 words, 4 samples each; at the
  end the SH-1 reads and writes the gate array's register 02h.
- **The CD drive's words** (`DREQ0 (start)`, `IRQH int`, `REG1A disable DREQ0`). The gate array asks
  DMA0 once a CD word (every 227 samples = 5.67 us at 2x); DREQ0 to DACK0 10 to 12 samples. SIRQH_N stays
  low 113 samples (2.8 us) until the SH-1's write clears it. The SH-1 reads gate array register 1Ah
  (11C7h) and writes 1147h: bit 7 is the DREQ0 enable (observed: the requests stop). SH-1 read strobe
  about 2.9 samples, write 2.
- **Commands and answers.**
	- `BUSA command GetTOC`: HIRQ written FFFEh, then CR1 0200h, CR2 to CR4 0000h; register writes 5 to
	  6 samples, CR1 to CR4 in about 38 samples (950 ns); HIRQ polled about every 42 samples, reading 0FC0h.
	- `BUSA command GetFileInfo`: CR1 7300h, CR4 0002h; HIRQ polled about every 68 samples, reading 0FD4h.
	- `BUSA read TOC start`: 4100h, 0096h. `BUSA read TOC end`: 4101h, 0000h, 0100h, 0295h. `BUSA read
	  File Info`: 00AEh, 0001h, E810h, ... `BUSA read GetThenDeleteSectorData start`: 5345h, 4B41h, ...
	  All about one word a microsecond.
	- `BUSA response GetHardwareInfo` (2021-05-11): CR1 0100h, CR2 0002h, CR3 0000h, and a fourth read
	  whose address isn't labelled, 0000h (`//?` CR4). Our console answered CR2 to CR4 0002/0000/FF00 with
	  no disc; the native answers 0201/0000/0400. **CR2 0002h agrees with our console and disagrees with
	  the native**: informs **#173**. Control: Get Hardware Info on our console with a disc in the drive.

## What this proposes

**Issues opened** (each a native gap the captures show, waiting for its control; milestone Emulator,
label needs-console):

1. #186: the native charges nothing for A-bus CS2 accesses (CD block registers and data port): 15.5 MCLK a
   register word read, 25.6 to 26.6 a data port long read on srg320's console.
2. #187: the native does not time SCSP register accesses: a write keeps the SCSP busy 16 to 20 MCLK, a read
   costs about 42.
3. #188: backup RAM reads cost nothing in the native (7.5 MCLK in the capture).
4. #189: a low work RAM line fill cost nothing in the native (55.6 MCLK a line; 57 since our console's figure); a
   fetch from low work RAM with the cache off still does.
5. #190: SCU DMA: the source read, an SCSP destination, the start latency and the master's hold off the
   C-bus (with #123).
6. #191: the slave SH-2 gets no interrupt in the native; its IRL moves at HBLANK, VBLANK-IN and VBLANK-OUT.
7. #192: VDP1, VDP2 (and SCU) register writes hold the B-bus 0 in the native.
8. #193: the sound RAM write's split: 3.5 MCLK with the bus free in the capture, 15.24 in the native, with
   the total of a run of writes right.

**Controls** (ours, on our console; the native changes on their answer, not on these captures):

- `bus_timing` kernels: CS2 register and data port reads and back-to-back register writes; SCSP register
  read, write and writes back to back; backup RAM read; cached loads a line apart in low work RAM and a
  loop running from it; one sound RAM write between more than 40 NOPs; VDP1 and VDP2 register writes back
  to back; the VDP2 register of the 2025 capture beside VCNT; a word-size B-bus read.
- SCU DMA timed by the FRT: A-bus to VDP1, VDP2 and the C-bus; C-bus to B-bus direct and indirect, with
  the master counting its own progress during the transfer.
- A slave interrupt probe: the slave with its mask low, counting the interrupts it takes in a frame by
  vector.
- The CD block: Get Hardware Info with a disc in our console's drive; for the board (#179, #182), the
  A-bus strobe and AWAIT under Janus's A-bus settings, which needs a capture of our own.

## Appendix: every pulse of the SCU and DCC captures

Every low pulse of the strobe, select, wait and ready rows of the 39 SCU and DCC captures (the MCLK row
and the SCU's SDRAM rows CRAS, CCAS, CRW and CCS3 left out), in samples from the reference cursor. A
pulse that runs off the screen shows only its known end ("open"). 85 MHz, so ns = samples x 11.765 and
MCLK = samples / 3.166; the two `SSH2 IRL` captures at 85/16 MHz (188.2 ns a sample).

The CDB captures were read by hand, by their cursors: their numbers are in the section above.

| Capture | Signal | Low from | to | Samples | ns | MCLK |
|---|---|---:|---:|---:|---:|---:|
| CD register read word | CRD_N | +2.1 | +49.1 | 47.0 | 553 | 14.8 |
| CD register read word | CCS2_N | +0.0 | +49.1 | 49.1 | 578 | 15.5 |
| CD register read word | CWAIT_N | open | +45.1 | | | |
| CD register read word | CWAIT_N | +51.1 | open | | | |
| CD register read word | ACS2_N | +15.1 | +31.1 | 16.0 | 188 | 5.1 |
| CD register read word | ARD_N | +12.0 | +35.1 | 23.1 | 272 | 7.3 |
| CD registers read | CRD_N | +1.0 | +49.1 | 48.1 | 566 | 15.2 |
| CD registers read | CRD_N | +68.1 | +115.0 | 46.9 | 552 | 14.8 |
| CD registers read | CRD_N | +191.1 | +239.2 | 48.1 | 566 | 15.2 |
| CD registers read | CCS2_N | +0.1 | +49.1 | 49.0 | 576 | 15.5 |
| CD registers read | CCS2_N | +66.2 | +115.0 | 48.8 | 574 | 15.4 |
| CD registers read | CCS2_N | +190.1 | +239.2 | 49.1 | 578 | 15.5 |
| CD registers read | CWAIT_N | open | +45.1 | | | |
| CD registers read | CWAIT_N | +51.0 | +111.2 | 60.2 | 708 | 19.0 |
| CD registers read | CWAIT_N | +118.1 | +235.1 | 117.0 | 1376 | 37.0 |
| CD registers read | CWAIT_N | +241.1 | open | | | |
| CD registers read | ACS2_N | +15.0 | +31.1 | 16.1 | 189 | 5.1 |
| CD registers read | ACS2_N | +82.1 | +98.2 | 16.1 | 189 | 5.1 |
| CD registers read | ACS2_N | +205.1 | +221.2 | 16.1 | 189 | 5.1 |
| CD registers read | ARD_N | +12.1 | +34.0 | 21.9 | 258 | 6.9 |
| CD registers read | ARD_N | +79.0 | +101.1 | 22.1 | 260 | 7.0 |
| CD registers read | ARD_N | +202.2 | +224.2 | 22.0 | 259 | 6.9 |
| CD register read long | CRD_N | +2.1 | +81.1 | 79.0 | 929 | 25.0 |
| CD register read long | CCS2_N | +0.0 | +81.1 | 81.1 | 954 | 25.6 |
| CD register read long | CWAIT_N | open | +77.1 | | | |
| CD register read long | CWAIT_N | +83.1 | open | | | |
| CD register read long | ACS2_N | +16.0 | +38.1 | 22.1 | 260 | 7.0 |
| CD register read long | ACS2_N | +44.1 | +64.0 | 19.9 | 234 | 6.3 |
| CD register read long | ARD_N | +13.1 | +67.1 | 54.0 | 635 | 17.1 |
| CD data read long | CRD_N | +2.0 | +84.2 | 82.2 | 967 | 26.0 |
| CD data read long | CRD_N | +112.2 | +195.2 | 83.0 | 976 | 26.2 |
| CD data read long | CRD_N | +223.1 | open | | | |
| CD data read long | CCS2_N | +0.1 | +84.2 | 84.1 | 989 | 26.6 |
| CD data read long | CCS2_N | +111.2 | +195.2 | 84.0 | 988 | 26.5 |
| CD data read long | CCS2_N | +222.2 | open | | | |
| CD data read long | CWAIT_N | open | +80.2 | | | |
| CD data read long | CWAIT_N | +86.1 | +191.1 | 105.0 | 1235 | 33.2 |
| CD data read long | CWAIT_N | +197.3 | open | | | |
| CD data read long | ACS2_N | +16.0 | +38.0 | 22.0 | 259 | 6.9 |
| CD data read long | ACS2_N | +44.1 | +66.2 | 22.1 | 260 | 7.0 |
| CD data read long | ACS2_N | +126.2 | +149.2 | 23.0 | 271 | 7.3 |
| CD data read long | ACS2_N | +155.1 | +177.1 | 22.0 | 259 | 6.9 |
| CD data read long | ACS2_N | +237.3 | open | | | |
| CD data read long | ARD_N | +13.1 | +70.0 | 56.9 | 669 | 18.0 |
| CD data read long | ARD_N | +123.1 | +180.2 | 57.1 | 672 | 18.0 |
| CD data read long | ARD_N | +234.2 | open | | | |
| CD registers access | CRD_N | +111.1 | +193.2 | 82.1 | 966 | 25.9 |
| CD registers access | CCS2_N | +2.0 | +13.0 | 11.0 | 129 | 3.5 |
| CD registers access | CCS2_N | +21.0 | +32.1 | 11.1 | 131 | 3.5 |
| CD registers access | CCS2_N | +109.2 | +193.2 | 84.0 | 988 | 26.5 |
| CD registers access | CWAIT_N | open | +9.1 | | | |
| CD registers access | CWAIT_N | +15.0 | +28.1 | 13.1 | 154 | 4.1 |
| CD registers access | CWAIT_N | +34.0 | +189.3 | 155.3 | 1827 | 49.1 |
| CD registers access | CWAIT_N | +195.3 | open | | | |
| CD registers write | CCS2_N | +0.1 | +11.0 | 10.9 | 128 | 3.4 |
| CD registers write | CCS2_N | +79.0 | +90.1 | 11.1 | 131 | 3.5 |
| CD registers write | CCS2_N | +95.1 | +106.1 | 11.0 | 129 | 3.5 |
| CD registers write | CCS2_N | +107.2 | +119.1 | 11.9 | 140 | 3.8 |
| CD registers write | CCS2_N | +161.2 | +172.2 | 11.0 | 129 | 3.5 |
| CD registers write | CWAIT_N | open | +7.0 | | | |
| CD registers write | CWAIT_N | +13.1 | +86.1 | 73.0 | 859 | 23.1 |
| CD registers write | CWAIT_N | +92.1 | +102.0 | 9.9 | 116 | 3.1 |
| CD registers write | CWAIT_N | +108.2 | +114.1 | 5.9 | 69 | 1.9 |
| CD registers write | CWAIT_N | +121.2 | +168.1 | 46.9 | 552 | 14.8 |
| CD registers write | CWAIT_N | +174.1 | open | | | |
| CD registers write | ACS2_N | +15.0 | +31.1 | 16.1 | 189 | 5.1 |
| CD registers write | ACS2_N | +94.2 | +110.1 | 15.9 | 187 | 5.0 |
| CD registers write | ACS2_N | +116.2 | +132.1 | 15.9 | 187 | 5.0 |
| CD registers write | ACS2_N | +139.2 | +155.1 | 15.9 | 187 | 5.0 |
| CD registers write | ACS2_N | +177.1 | +192.1 | 15.0 | 176 | 4.7 |
| CD registers write | AWR0_N | +15.0 | +31.1 | 16.1 | 189 | 5.1 |
| CD registers write | AWR0_N | +94.2 | +110.1 | 15.9 | 187 | 5.0 |
| CD registers write | AWR0_N | +117.2 | +132.1 | 14.9 | 175 | 4.7 |
| CD registers write | AWR0_N | +139.2 | +155.1 | 15.9 | 187 | 5.0 |
| CD registers write | AWR0_N | +177.1 | +192.1 | 15.0 | 176 | 4.7 |
| SCSP RAM read long | CRD_N | +5.1 | +163.2 | 158.1 | 1860 | 49.9 |
| SCSP RAM read long | CCS2_N | +3.1 | +163.2 | 160.1 | 1884 | 50.6 |
| SCSP RAM read long | CWAIT_N | open | +159.2 | | | |
| SCSP RAM read long | CWAIT_N | +165.2 | open | | | |
| SCSP RAM read long | BADDT_N | open | +19.2 | | | |
| SCSP RAM read long | BADDT_N | +31.1 | +79.2 | 48.1 | 566 | 15.2 |
| SCSP RAM read long | BADDT_N | +91.2 | open | | | |
| SCSP RAM read long | BCSS_N | +19.2 | +73.2 | 54.0 | 635 | 17.1 |
| SCSP RAM read long | BCSS_N | +79.2 | +145.2 | 66.0 | 776 | 20.8 |
| SCSP RAM read long | BRDYS_N | open | +30.1 | | | |
| SCSP RAM read long | BRDYS_N | +64.2 | +90.1 | 25.9 | 305 | 8.2 |
| SCSP RAM read long | BRDYS_N | +137.2 | open | | | |
| SCSP RAM write long | CCS2_N | -16.1 | -4.0 | 12.1 | 142 | 3.8 |
| SCSP RAM write long | CCS2_N | +29.0 | +40.0 | 11.0 | 129 | 3.5 |
| SCSP RAM write long | CCS2_N | +73.0 | +84.0 | 11.0 | 129 | 3.5 |
| SCSP RAM write long | CCS2_N | +133.0 | +182.1 | 49.1 | 578 | 15.5 |
| SCSP RAM write long | CCS2_N | +231.1 | open | | | |
| SCSP RAM write long | CWAIT_N | open | -9.0 | | | |
| SCSP RAM write long | CWAIT_N | -2.1 | +36.0 | 38.1 | 448 | 12.0 |
| SCSP RAM write long | CWAIT_N | +42.0 | +80.1 | 38.1 | 448 | 12.0 |
| SCSP RAM write long | CWAIT_N | +86.0 | +178.0 | 92.0 | 1082 | 29.1 |
| SCSP RAM write long | CWAIT_N | +184.2 | open | | | |
| SCSP RAM write long | BADDT_N | open | +0.0 | | | |
| SCSP RAM write long | BADDT_N | +11.9 | +101.0 | 89.1 | 1048 | 28.1 |
| SCSP RAM write long | BADDT_N | +114.0 | +221.2 | 107.2 | 1261 | 33.9 |
| SCSP RAM write long | BADDT_N | +234.2 | open | | | |
| SCSP RAM write long | BDTEN_N | +11.9 | +56.9 | 45.0 | 529 | 14.2 |
| SCSP RAM write long | BDTEN_N | +114.0 | +161.2 | 47.2 | 555 | 14.9 |
| SCSP RAM write long | BDTEN_N | +234.2 | open | | | |
| SCSP RAM write long | BCSS_N | +0.0 | +56.9 | 56.9 | 669 | 18.0 |
| SCSP RAM write long | BCSS_N | +101.0 | +161.2 | 60.2 | 708 | 19.0 |
| SCSP RAM write long | BCSS_N | +221.2 | open | | | |
| SCSP RAM write long | BRDYS_N | open | +17.0 | | | |
| SCSP RAM write long | BRDYS_N | +49.1 | +55.0 | 5.9 | 69 | 1.9 |
| SCSP RAM write long | BRDYS_N | +93.0 | +118.1 | 25.1 | 295 | 7.9 |
| SCSP RAM write long | BRDYS_N | +153.1 | +159.1 | 6.0 | 71 | 1.9 |
| SCSP RAM write long | BRDYS_N | +213.1 | open | | | |
| SCSP RAM write long 2 | CCS2_N | -15.0 | -3.9 | 11.1 | 131 | 3.5 |
| SCSP RAM write long 2 | CCS2_N | -2.0 | +9.1 | 11.1 | 131 | 3.5 |
| SCSP RAM write long 2 | CCS2_N | +10.1 | +78.1 | 68.0 | 800 | 21.5 |
| SCSP RAM write long 2 | CCS2_N | +80.0 | +186.2 | 106.2 | 1249 | 33.5 |
| SCSP RAM write long 2 | CWAIT_N | open | -8.0 | | | |
| SCSP RAM write long 2 | CWAIT_N | -2.0 | +5.1 | 7.1 | 84 | 2.2 |
| SCSP RAM write long 2 | CWAIT_N | +11.0 | +74.1 | 63.1 | 742 | 19.9 |
| SCSP RAM write long 2 | CWAIT_N | +81.1 | +182.1 | 101.0 | 1188 | 31.9 |
| SCSP RAM write long 2 | CWAIT_N | +188.1 | open | | | |
| SCSP RAM write long 2 | BADDT_N | open | +0.1 | | | |
| SCSP RAM write long 2 | BADDT_N | +12.9 | +105.1 | 92.2 | 1085 | 29.1 |
| SCSP RAM write long 2 | BADDT_N | +117.2 | +209.2 | 92.0 | 1082 | 29.1 |
| SCSP RAM write long 2 | BADDT_N | +222.2 | open | | | |
| SCSP RAM write long 2 | BDTEN_N | +12.9 | +57.0 | 44.1 | 519 | 13.9 |
| SCSP RAM write long 2 | BDTEN_N | +117.2 | +165.1 | 47.9 | 564 | 15.1 |
| SCSP RAM write long 2 | BDTEN_N | +222.2 | open | | | |
| SCSP RAM write long 2 | BCSS_N | +0.1 | +57.0 | 56.9 | 669 | 18.0 |
| SCSP RAM write long 2 | BCSS_N | +105.1 | +165.1 | 60.0 | 706 | 19.0 |
| SCSP RAM write long 2 | BCSS_N | +209.2 | open | | | |
| SCSP RAM write long 2 | BRDYS_N | -11.0 | +18.1 | 29.1 | 342 | 9.2 |
| SCSP RAM write long 2 | BRDYS_N | +49.0 | +56.0 | 7.0 | 82 | 2.2 |
| SCSP RAM write long 2 | BRDYS_N | +97.1 | +122.2 | 25.1 | 295 | 7.9 |
| SCSP RAM write long 2 | BRDYS_N | +157.1 | +163.2 | 6.1 | 72 | 1.9 |
| SCSP RAM write long 2 | BRDYS_N | +201.1 | +226.2 | 25.1 | 295 | 7.9 |
| SCSP register read | CCS2_N | -92.0 | -81.1 | 10.9 | 128 | 3.4 |
| SCSP register read | CCS2_N | -80.0 | +124.2 | 204.2 | 2402 | 64.5 |
| SCSP register read | CCS2_N | +143.1 | open | | | |
| SCSP register read | CWAIT_N | open | -85.0 | | | |
| SCSP register read | CWAIT_N | -79.0 | +120.2 | 199.2 | 2344 | 62.9 |
| SCSP register read | CWAIT_N | +126.2 | open | | | |
| SCSP register read | BCSS_N | open | -98.0 | | | |
| SCSP register read | BCSS_N | -60.0 | -41.9 | 18.1 | 213 | 5.7 |
| SCSP register read | BCSS_N | +0.1 | +44.1 | 44.0 | 518 | 13.9 |
| SCSP register read | BCSS_N | +50.1 | +107.1 | 57.0 | 671 | 18.0 |
| SCSP register read | BRDYS_N | open | -100.0 | | | |
| SCSP register read | BRDYS_N | -67.0 | -43.0 | 24.0 | 282 | 7.6 |
| SCSP register read | BRDYS_N | -8.0 | +10.0 | 18.0 | 212 | 5.7 |
| SCSP register read | BRDYS_N | +37.1 | +60.1 | 23.0 | 271 | 7.3 |
| SCSP register read | BRDYS_N | +99.2 | open | | | |
| SCSP register write | CRD_N | -19.8 | +3.1 | 22.9 | 269 | 7.2 |
| SCSP register write | CCS0_N | -20.7 | +3.1 | 23.8 | 280 | 7.5 |
| SCSP register write | CCS2_N | -33.7 | -22.8 | 10.9 | 128 | 3.4 |
| SCSP register write | CWAIT_N | open | -26.8 | | | |
| SCSP register write | CWAIT_N | -20.7 | -1.8 | 18.9 | 222 | 6.0 |
| SCSP register write | CWAIT_N | +5.0 | open | | | |
| SCSP register write | BADDT_N | open | -18.8 | | | |
| SCSP register write | BADDT_N | -5.8 | open | | | |
| SCSP register write | BDTEN_N | -5.8 | +0.1 | 5.9 | 69 | 1.9 |
| SCSP register write | BCSS_N | -17.8 | +1.0 | 18.8 | 221 | 5.9 |
| SCSP register write | BRDYS_N | open | -0.9 | | | |
| SCSP register write | BRDYS_N | +36.9 | open | | | |
| SCSP register write word | CCS2_N | -14.1 | -4.0 | 10.1 | 119 | 3.2 |
| SCSP register write word | CCS2_N | -2.0 | +8.0 | 10.0 | 118 | 3.2 |
| SCSP register write word | CCS2_N | +36.1 | +47.0 | 10.9 | 128 | 3.4 |
| SCSP register write word | CCS2_N | +48.0 | +88.0 | 40.0 | 471 | 12.6 |
| SCSP register write word | CCS2_N | +90.1 | +151.1 | 61.0 | 718 | 19.3 |
| SCSP register write word | CCS2_N | +152.0 | open | | | |
| SCSP register write word | CWAIT_N | -34.0 | -8.0 | 26.0 | 306 | 8.2 |
| SCSP register write word | CWAIT_N | -2.0 | +4.0 | 6.0 | 71 | 1.9 |
| SCSP register write word | CWAIT_N | +10.0 | +43.1 | 33.1 | 389 | 10.5 |
| SCSP register write word | CWAIT_N | +49.0 | +84.0 | 35.0 | 412 | 11.1 |
| SCSP register write word | CWAIT_N | +90.1 | +147.1 | 57.0 | 671 | 18.0 |
| SCSP register write word | CWAIT_N | +153.1 | open | | | |
| SCSP register write word | BCSS_N | +0.1 | +18.1 | 18.0 | 212 | 5.7 |
| SCSP register write word | BCSS_N | +50.1 | +68.1 | 18.0 | 212 | 5.7 |
| SCSP register write word | BCSS_N | +113.0 | +131.0 | 18.0 | 212 | 5.7 |
| SCSP register write word | BCSS_N | +172.1 | +190.1 | 18.0 | 212 | 5.7 |
| SCSP register write word | BRDYS_N | open | +16.0 | | | |
| SCSP register write word | BRDYS_N | +43.1 | +67.0 | 23.9 | 281 | 7.5 |
| SCSP register write word | BRDYS_N | +105.0 | +129.1 | 24.1 | 284 | 7.6 |
| SCSP register write word | BRDYS_N | +165.1 | +188.1 | 23.0 | 271 | 7.3 |
| SCU register write | CCS2_N | +3.1 | +14.1 | 11.0 | 129 | 3.5 |
| SCU register write | CWAIT_N | open | +10.1 | | | |
| SCU register write | CWAIT_N | +16.2 | open | | | |
| VDP1 VRAM read long | CRD_N | -10.9 | +135.2 | 146.1 | 1719 | 46.1 |
| VDP1 VRAM read long | CCS2_N | -11.8 | +135.2 | 147.0 | 1729 | 46.4 |
| VDP1 VRAM read long | CWAIT_N | open | +131.3 | | | |
| VDP1 VRAM read long | CWAIT_N | +137.3 | open | | | |
| VDP1 VRAM read long | BADDT_N | open | +0.1 | | | |
| VDP1 VRAM read long | BADDT_N | +12.1 | +60.2 | 48.1 | 566 | 15.2 |
| VDP1 VRAM read long | BADDT_N | +76.2 | open | | | |
| VDP1 VRAM read long | BCS1_N | +0.1 | +54.1 | 54.0 | 635 | 17.1 |
| VDP1 VRAM read long | BCS1_N | +60.2 | +117.2 | 57.0 | 671 | 18.0 |
| VDP1 VRAM read long | BRDY1_N | +4.1 | +11.2 | 7.1 | 84 | 2.2 |
| VDP1 VRAM read long | BRDY1_N | +49.1 | +54.1 | 5.0 | 59 | 1.6 |
| VDP1 VRAM read long | BRDY1_N | +68.3 | +74.2 | 5.9 | 69 | 1.9 |
| VDP1 VRAM read long | BRDY1_N | +112.2 | +118.3 | 6.1 | 72 | 1.9 |
| VDP1 VRAM write long | CCS2_N | -12.0 | -0.9 | 11.1 | 131 | 3.5 |
| VDP1 VRAM write long | CCS2_N | +26.1 | +37.1 | 11.0 | 129 | 3.5 |
| VDP1 VRAM write long | CCS2_N | +64.1 | +75.0 | 10.9 | 128 | 3.4 |
| VDP1 VRAM write long | CCS2_N | +102.0 | +113.1 | 11.1 | 131 | 3.5 |
| VDP1 VRAM write long | CCS2_N | +140.2 | +151.1 | 10.9 | 128 | 3.4 |
| VDP1 VRAM write long | CCS2_N | +178.1 | +189.2 | 11.1 | 131 | 3.5 |
| VDP1 VRAM write long | CCS2_N | +216.2 | +227.2 | 11.0 | 129 | 3.5 |
| VDP1 VRAM write long | CWAIT_N | open | -4.9 | | | |
| VDP1 VRAM write long | CWAIT_N | +2.0 | +33.0 | 31.0 | 365 | 9.8 |
| VDP1 VRAM write long | CWAIT_N | +40.1 | +71.2 | 31.1 | 366 | 9.8 |
| VDP1 VRAM write long | CWAIT_N | +78.1 | +109.1 | 31.0 | 365 | 9.8 |
| VDP1 VRAM write long | CWAIT_N | +115.1 | +147.1 | 32.0 | 376 | 10.1 |
| VDP1 VRAM write long | CWAIT_N | +153.2 | +185.2 | 32.0 | 376 | 10.1 |
| VDP1 VRAM write long | CWAIT_N | +191.1 | +223.1 | 32.0 | 376 | 10.1 |
| VDP1 VRAM write long | CWAIT_N | +229.2 | open | | | |
| VDP1 VRAM write long | BADDT_N | open | +0.1 | | | |
| VDP1 VRAM write long | BADDT_N | +13.1 | +38.0 | 24.9 | 293 | 7.9 |
| VDP1 VRAM write long | BADDT_N | +51.1 | +76.1 | 25.0 | 294 | 7.9 |
| VDP1 VRAM write long | BADDT_N | +89.2 | +114.1 | 24.9 | 293 | 7.9 |
| VDP1 VRAM write long | BADDT_N | +127.1 | +152.2 | 25.1 | 295 | 7.9 |
| VDP1 VRAM write long | BADDT_N | +165.1 | +190.2 | 25.1 | 295 | 7.9 |
| VDP1 VRAM write long | BADDT_N | +203.2 | +228.1 | 24.9 | 293 | 7.9 |
| VDP1 VRAM write long | BDTEN_N | open | -15.0 | | | |
| VDP1 VRAM write long | BDTEN_N | +13.1 | +23.1 | 10.0 | 118 | 3.2 |
| VDP1 VRAM write long | BDTEN_N | +51.1 | +60.1 | 9.0 | 106 | 2.8 |
| VDP1 VRAM write long | BDTEN_N | +89.2 | +98.2 | 9.0 | 106 | 2.8 |
| VDP1 VRAM write long | BDTEN_N | +127.1 | +136.1 | 9.0 | 106 | 2.8 |
| VDP1 VRAM write long | BDTEN_N | +165.1 | +174.1 | 9.0 | 106 | 2.8 |
| VDP1 VRAM write long | BDTEN_N | +203.2 | +212.2 | 9.0 | 106 | 2.8 |
| VDP1 VRAM write long | BCS1_N | open | -15.0 | | | |
| VDP1 VRAM write long | BCS1_N | +1.0 | +23.1 | 22.1 | 260 | 7.0 |
| VDP1 VRAM write long | BCS1_N | +39.0 | +61.0 | 22.0 | 259 | 6.9 |
| VDP1 VRAM write long | BCS1_N | +76.1 | +99.1 | 23.0 | 271 | 7.3 |
| VDP1 VRAM write long | BCS1_N | +114.1 | +137.1 | 23.0 | 271 | 7.3 |
| VDP1 VRAM write long | BCS1_N | +152.2 | +175.2 | 23.0 | 271 | 7.3 |
| VDP1 VRAM write long | BCS1_N | +190.2 | +213.2 | 23.0 | 271 | 7.3 |
| VDP1 VRAM write long | BCS1_N | +228.1 | open | | | |
| VDP1 VRAM write long | BRDY1_N | open | -13.9 | | | |
| VDP1 VRAM write long | BRDY1_N | +5.1 | +12.0 | 6.9 | 81 | 2.2 |
| VDP1 VRAM write long | BRDY1_N | +15.0 | +23.1 | 8.1 | 95 | 2.6 |
| VDP1 VRAM write long | BRDY1_N | +43.0 | +50.1 | 7.1 | 84 | 2.2 |
| VDP1 VRAM write long | BRDY1_N | +53.1 | +61.0 | 7.9 | 93 | 2.5 |
| VDP1 VRAM write long | BRDY1_N | +81.1 | +88.0 | 6.9 | 81 | 2.2 |
| VDP1 VRAM write long | BRDY1_N | +91.1 | +99.1 | 8.0 | 94 | 2.5 |
| VDP1 VRAM write long | BRDY1_N | +119.1 | +126.2 | 7.1 | 84 | 2.2 |
| VDP1 VRAM write long | BRDY1_N | +128.1 | +137.1 | 9.0 | 106 | 2.8 |
| VDP1 VRAM write long | BRDY1_N | +157.2 | +163.1 | 5.9 | 69 | 1.9 |
| VDP1 VRAM write long | BRDY1_N | +166.2 | +175.2 | 9.0 | 106 | 2.8 |
| VDP1 VRAM write long | BRDY1_N | +195.1 | +201.1 | 6.0 | 71 | 1.9 |
| VDP1 VRAM write long | BRDY1_N | +204.2 | +213.2 | 9.0 | 106 | 2.8 |
| VDP1 VRAM write long | BRDY1_N | +233.3 | open | | | |
| VDP1 VRAM write word | CCS2_N | -13.2 | -1.0 | 12.2 | 144 | 3.9 |
| VDP1 VRAM write word | CWAIT_N | open | -6.0 | | | |
| VDP1 VRAM write word | CWAIT_N | +1.0 | open | | | |
| VDP1 VRAM write word | BADDT_N | open | +0.0 | | | |
| VDP1 VRAM write word | BADDT_N | +12.2 | open | | | |
| VDP1 VRAM write word | BDTEN_N | +12.2 | +19.2 | 7.0 | 82 | 2.2 |
| VDP1 VRAM write word | BCS1_N | +0.0 | +19.2 | 19.2 | 226 | 6.1 |
| VDP1 VRAM write word | BRDY1_N | +4.1 | +11.0 | 6.9 | 81 | 2.2 |
| VDP1 VRAM write word | BRDY1_N | +14.1 | +20.1 | 6.0 | 71 | 1.9 |
| VDP1 register write word | CCS2_N | -13.2 | -1.0 | 12.2 | 144 | 3.9 |
| VDP1 register write word | CWAIT_N | open | -6.0 | | | |
| VDP1 register write word | CWAIT_N | +1.0 | open | | | |
| VDP1 register write word | BADDT_N | open | +0.0 | | | |
| VDP1 register write word | BADDT_N | +12.2 | open | | | |
| VDP1 register write word | BDTEN_N | +12.2 | +19.2 | 7.0 | 82 | 2.2 |
| VDP1 register write word | BCS1_N | +0.0 | +19.2 | 19.2 | 226 | 6.1 |
| VDP1 register write word | BRDY1_N | +4.1 | +11.0 | 6.9 | 81 | 2.2 |
| VDP1 register write word | BRDY1_N | +14.1 | +19.2 | 5.1 | 60 | 1.6 |
| VDP2 VRAM read long | CRD_N | -9.9 | +107.2 | 117.1 | 1378 | 37.0 |
| VDP2 VRAM read long | CCS2_N | -11.8 | +107.2 | 119.0 | 1400 | 37.6 |
| VDP2 VRAM read long | CCS2_N | +124.2 | +136.1 | 11.9 | 140 | 3.8 |
| VDP2 VRAM read long | CWAIT_N | open | +103.1 | | | |
| VDP2 VRAM read long | CWAIT_N | +109.1 | +131.1 | 22.0 | 259 | 6.9 |
| VDP2 VRAM read long | CWAIT_N | +138.2 | open | | | |
| VDP2 VRAM read long | BADDT_N | open | +0.1 | | | |
| VDP2 VRAM read long | BADDT_N | +7.2 | +48.2 | 41.0 | 482 | 12.9 |
| VDP2 VRAM read long | BADDT_N | +54.1 | +136.1 | 82.0 | 965 | 25.9 |
| VDP2 VRAM read long | BADDT_N | +143.2 | open | | | |
| VDP2 VRAM read long | BDTEN_N | +143.2 | +146.2 | 3.0 | 35 | 0.9 |
| VDP2 VRAM read long | BCS2_N | +1.0 | +39.2 | 38.2 | 449 | 12.1 |
| VDP2 VRAM read long | BCS2_N | +48.2 | +89.2 | 41.0 | 482 | 12.9 |
| VDP2 VRAM read long | BCS2_N | +137.2 | +146.2 | 9.0 | 106 | 2.8 |
| VDP2 VRAM read long | BRDY2_N | open | +5.1 | | | |
| VDP2 VRAM read long | BRDY2_N | +34.2 | +40.1 | 5.9 | 69 | 1.9 |
| VDP2 VRAM read long | BRDY2_N | +43.2 | +53.1 | 9.9 | 116 | 3.1 |
| VDP2 VRAM read long | BRDY2_N | +84.2 | +91.1 | 6.9 | 81 | 2.2 |
| VDP2 VRAM read long | BRDY2_N | +94.1 | open | | | |
| VDP2 VRAM write long | CCS2_N | -12.0 | -0.9 | 11.1 | 131 | 3.5 |
| VDP2 VRAM write long | CCS2_N | +1.0 | +12.1 | 11.1 | 131 | 3.5 |
| VDP2 VRAM write long | CCS2_N | +13.1 | +31.1 | 18.0 | 212 | 5.7 |
| VDP2 VRAM write long | CCS2_N | +32.1 | +50.1 | 18.0 | 212 | 5.7 |
| VDP2 VRAM write long | CCS2_N | +51.1 | +97.2 | 46.1 | 542 | 14.6 |
| VDP2 VRAM write long | CCS2_N | +99.1 | +116.2 | 17.1 | 201 | 5.4 |
| VDP2 VRAM write long | CCS2_N | +118.1 | +135.2 | 17.1 | 201 | 5.4 |
| VDP2 VRAM write long | CCS2_N | +137.2 | +154.1 | 16.9 | 199 | 5.3 |
| VDP2 VRAM write long | CCS2_N | +156.2 | +198.2 | 42.0 | 494 | 13.3 |
| VDP2 VRAM write long | CCS2_N | +200.3 | +217.2 | 16.9 | 199 | 5.3 |
| VDP2 VRAM write long | CCS2_N | +219.3 | open | | | |
| VDP2 VRAM write long | CWAIT_N | open | -4.9 | | | |
| VDP2 VRAM write long | CWAIT_N | +1.0 | +8.1 | 7.1 | 84 | 2.2 |
| VDP2 VRAM write long | CWAIT_N | +14.1 | +27.1 | 13.0 | 153 | 4.1 |
| VDP2 VRAM write long | CWAIT_N | +33.0 | +46.1 | 13.1 | 154 | 4.1 |
| VDP2 VRAM write long | CWAIT_N | +52.2 | +93.2 | 41.0 | 482 | 12.9 |
| VDP2 VRAM write long | CWAIT_N | +99.1 | +112.2 | 13.1 | 154 | 4.1 |
| VDP2 VRAM write long | CWAIT_N | +118.1 | +131.1 | 13.0 | 153 | 4.1 |
| VDP2 VRAM write long | CWAIT_N | +137.2 | +150.1 | 12.9 | 152 | 4.1 |
| VDP2 VRAM write long | CWAIT_N | +156.2 | +194.2 | 38.0 | 447 | 12.0 |
| VDP2 VRAM write long | CWAIT_N | +200.3 | +213.2 | 12.9 | 152 | 4.1 |
| VDP2 VRAM write long | CWAIT_N | +219.3 | open | | | |
| VDP2 VRAM write long | BADDT_N | open | +0.1 | | | |
| VDP2 VRAM write long | BADDT_N | +6.0 | +19.1 | 13.1 | 154 | 4.1 |
| VDP2 VRAM write long | BADDT_N | +25.2 | +67.1 | 41.9 | 493 | 13.2 |
| VDP2 VRAM write long | BADDT_N | +73.1 | +85.1 | 12.0 | 141 | 3.8 |
| VDP2 VRAM write long | BADDT_N | +92.2 | +104.1 | 11.9 | 140 | 3.8 |
| VDP2 VRAM write long | BADDT_N | +111.2 | +123.1 | 11.9 | 140 | 3.8 |
| VDP2 VRAM write long | BADDT_N | +130.2 | +168.1 | 37.9 | 446 | 12.0 |
| VDP2 VRAM write long | BADDT_N | +174.2 | +187.3 | 13.1 | 154 | 4.1 |
| VDP2 VRAM write long | BADDT_N | +193.2 | +206.2 | 13.0 | 153 | 4.1 |
| VDP2 VRAM write long | BADDT_N | +212.2 | open | | | |
| VDP2 VRAM write long | BDTEN_N | +6.0 | +13.1 | 7.1 | 84 | 2.2 |
| VDP2 VRAM write long | BDTEN_N | +25.2 | +32.1 | 6.9 | 81 | 2.2 |
| VDP2 VRAM write long | BDTEN_N | +73.1 | +79.2 | 6.1 | 72 | 1.9 |
| VDP2 VRAM write long | BDTEN_N | +92.2 | +98.2 | 6.0 | 71 | 1.9 |
| VDP2 VRAM write long | BDTEN_N | +111.2 | +117.1 | 5.9 | 69 | 1.9 |
| VDP2 VRAM write long | BDTEN_N | +130.2 | +136.1 | 5.9 | 69 | 1.9 |
| VDP2 VRAM write long | BDTEN_N | +174.2 | +180.2 | 6.0 | 71 | 1.9 |
| VDP2 VRAM write long | BDTEN_N | +193.2 | +199.2 | 6.0 | 71 | 1.9 |
| VDP2 VRAM write long | BDTEN_N | +212.2 | +218.3 | 6.1 | 72 | 1.9 |
| VDP2 VRAM write long | BCS2_N | +0.1 | +13.1 | 13.0 | 153 | 4.1 |
| VDP2 VRAM write long | BCS2_N | +19.1 | +32.1 | 13.0 | 153 | 4.1 |
| VDP2 VRAM write long | BCS2_N | +67.1 | +79.2 | 12.1 | 142 | 3.8 |
| VDP2 VRAM write long | BCS2_N | +86.1 | +98.2 | 12.1 | 142 | 3.8 |
| VDP2 VRAM write long | BCS2_N | +105.1 | +117.1 | 12.0 | 141 | 3.8 |
| VDP2 VRAM write long | BCS2_N | +123.1 | +136.1 | 13.0 | 153 | 4.1 |
| VDP2 VRAM write long | BCS2_N | +168.1 | +180.2 | 12.1 | 142 | 3.8 |
| VDP2 VRAM write long | BCS2_N | +187.3 | +199.2 | 11.9 | 140 | 3.8 |
| VDP2 VRAM write long | BCS2_N | +206.2 | +218.3 | 12.1 | 142 | 3.8 |
| VDP2 VRAM write long | BRDY2_N | open | +33.0 | | | |
| VDP2 VRAM write long | BRDY2_N | +62.2 | +138.2 | 76.0 | 894 | 24.0 |
| VDP2 VRAM write long | BRDY2_N | +163.1 | open | | | |
| VDP2 VRAM write word | CCS2_N | -12.9 | -0.8 | 12.1 | 142 | 3.8 |
| VDP2 VRAM write word | CCS2_N | +19.2 | +30.2 | 11.0 | 129 | 3.5 |
| VDP2 VRAM write word | CCS2_N | +51.2 | +62.2 | 11.0 | 129 | 3.5 |
| VDP2 VRAM write word | CCS2_N | +82.3 | +94.3 | 12.0 | 141 | 3.8 |
| VDP2 VRAM write word | CCS2_N | +114.2 | +125.2 | 11.0 | 129 | 3.5 |
| VDP2 VRAM write word | CCS2_N | +146.2 | +157.3 | 11.1 | 131 | 3.5 |
| VDP2 VRAM write word | CCS2_N | +177.3 | +188.2 | 10.9 | 128 | 3.4 |
| VDP2 VRAM write word | CCS2_N | +209.2 | +220.3 | 11.1 | 131 | 3.5 |
| VDP2 VRAM write word | CWAIT_N | open | -5.8 | | | |
| VDP2 VRAM write word | CWAIT_N | +1.2 | +26.2 | 25.0 | 294 | 7.9 |
| VDP2 VRAM write word | CWAIT_N | +32.2 | +58.2 | 26.0 | 306 | 8.2 |
| VDP2 VRAM write word | CWAIT_N | +64.2 | +89.2 | 25.0 | 294 | 7.9 |
| VDP2 VRAM write word | CWAIT_N | +96.3 | +121.2 | 24.9 | 293 | 7.9 |
| VDP2 VRAM write word | CWAIT_N | +127.2 | +153.3 | 26.1 | 307 | 8.2 |
| VDP2 VRAM write word | CWAIT_N | +159.3 | +184.2 | 24.9 | 293 | 7.9 |
| VDP2 VRAM write word | CWAIT_N | +191.3 | +216.3 | 25.0 | 294 | 7.9 |
| VDP2 VRAM write word | CWAIT_N | +222.3 | open | | | |
| VDP2 VRAM write word | BADDT_N | open | +0.2 | | | |
| VDP2 VRAM write word | BADDT_N | +6.1 | +31.3 | 25.2 | 296 | 8.0 |
| VDP2 VRAM write word | BADDT_N | +38.2 | +63.2 | 25.0 | 294 | 7.9 |
| VDP2 VRAM write word | BADDT_N | +69.3 | +94.3 | 25.0 | 294 | 7.9 |
| VDP2 VRAM write word | BADDT_N | +101.3 | +126.3 | 25.0 | 294 | 7.9 |
| VDP2 VRAM write word | BADDT_N | +132.3 | +158.3 | 26.0 | 306 | 8.2 |
| VDP2 VRAM write word | BADDT_N | +164.3 | +189.3 | 25.0 | 294 | 7.9 |
| VDP2 VRAM write word | BADDT_N | +196.4 | +221.3 | 24.9 | 293 | 7.9 |
| VDP2 VRAM write word | BADDT_N | +227.3 | open | | | |
| VDP2 VRAM write word | BDTEN_N | +6.1 | +9.2 | 3.1 | 36 | 1.0 |
| VDP2 VRAM write word | BDTEN_N | +38.2 | +41.2 | 3.0 | 35 | 0.9 |
| VDP2 VRAM write word | BDTEN_N | +69.3 | +72.2 | 2.9 | 34 | 0.9 |
| VDP2 VRAM write word | BDTEN_N | +101.3 | +104.2 | 2.9 | 34 | 0.9 |
| VDP2 VRAM write word | BDTEN_N | +132.3 | +136.3 | 4.0 | 47 | 1.3 |
| VDP2 VRAM write word | BDTEN_N | +164.3 | +167.2 | 2.9 | 34 | 0.9 |
| VDP2 VRAM write word | BDTEN_N | +196.4 | +199.3 | 2.9 | 34 | 0.9 |
| VDP2 VRAM write word | BDTEN_N | +227.3 | open | | | |
| VDP2 VRAM write word | BCS2_N | +0.2 | +9.2 | 9.0 | 106 | 2.8 |
| VDP2 VRAM write word | BCS2_N | +31.3 | +41.2 | 9.9 | 116 | 3.1 |
| VDP2 VRAM write word | BCS2_N | +63.2 | +72.2 | 9.0 | 106 | 2.8 |
| VDP2 VRAM write word | BCS2_N | +95.2 | +104.2 | 9.0 | 106 | 2.8 |
| VDP2 VRAM write word | BCS2_N | +126.3 | +136.3 | 10.0 | 118 | 3.2 |
| VDP2 VRAM write word | BCS2_N | +158.3 | +167.2 | 8.9 | 105 | 2.8 |
| VDP2 VRAM write word | BCS2_N | +189.3 | +199.3 | 10.0 | 118 | 3.2 |
| VDP2 VRAM write word | BCS2_N | +221.3 | open | | | |
| VDP2 register read | CCS2_N | open | -68.0 | | | |
| VDP2 register read | CCS2_N | -10.9 | +100.2 | 111.1 | 1307 | 35.1 |
| VDP2 register read | CCS2_N | +120.1 | +231.4 | 111.3 | 1309 | 35.2 |
| VDP2 register read | CCS2_N | +250.3 | +362.5 | 112.2 | 1320 | 35.4 |
| VDP2 register read | CCS2_N | +381.5 | open | | | |
| VDP2 register read | CWAIT_N | open | +96.3 | | | |
| VDP2 register read | CWAIT_N | +102.2 | +227.3 | 125.1 | 1472 | 39.5 |
| VDP2 register read | CWAIT_N | +233.3 | +358.3 | 125.0 | 1471 | 39.5 |
| VDP2 register read | CWAIT_N | +364.5 | open | | | |
| VDP2 register read | BADDT_N | -68.0 | +0.1 | 68.1 | 801 | 21.5 |
| VDP2 register read | BADDT_N | +6.1 | +45.1 | 39.0 | 459 | 12.3 |
| VDP2 register read | BADDT_N | +51.1 | +131.2 | 80.1 | 942 | 25.3 |
| VDP2 register read | BADDT_N | +137.4 | +175.2 | 37.8 | 445 | 11.9 |
| VDP2 register read | BADDT_N | +181.2 | +261.3 | 80.1 | 942 | 25.3 |
| VDP2 register read | BADDT_N | +267.5 | +306.5 | 39.0 | 459 | 12.3 |
| VDP2 register read | BADDT_N | +312.5 | +392.5 | 80.0 | 941 | 25.3 |
| VDP2 register read | BADDT_N | +398.5 | +436.6 | 38.1 | 448 | 12.0 |
| VDP2 register read | BADDT_N | +442.6 | open | | | |
| VDP2 register read | BCS2_N | open | -68.0 | | | |
| VDP2 register read | BCS2_N | +0.1 | +36.1 | 36.0 | 424 | 11.4 |
| VDP2 register read | BCS2_N | +45.1 | +83.2 | 38.1 | 448 | 12.0 |
| VDP2 register read | BCS2_N | +131.2 | +166.3 | 35.1 | 413 | 11.1 |
| VDP2 register read | BCS2_N | +175.2 | +214.2 | 39.0 | 459 | 12.3 |
| VDP2 register read | BCS2_N | +261.3 | +297.3 | 36.0 | 424 | 11.4 |
| VDP2 register read | BCS2_N | +306.5 | +344.4 | 37.9 | 446 | 12.0 |
| VDP2 register read | BCS2_N | +392.5 | +428.6 | 36.1 | 425 | 11.4 |
| VDP2 register read | BCS2_N | +436.6 | open | | | |
| VDP2 register read | BRDY2_N | open | +5.2 | | | |
| VDP2 register read | BRDY2_N | +31.1 | +34.1 | 3.0 | 35 | 0.9 |
| VDP2 register read | BRDY2_N | +40.3 | +49.2 | 8.9 | 105 | 2.8 |
| VDP2 register read | BRDY2_N | +79.3 | +82.3 | 3.0 | 35 | 0.9 |
| VDP2 register read | BRDY2_N | +88.2 | +135.3 | 47.1 | 554 | 14.9 |
| VDP2 register read | BRDY2_N | +162.4 | +165.3 | 2.9 | 34 | 0.9 |
| VDP2 register read | BRDY2_N | +171.3 | +180.3 | 9.0 | 106 | 2.8 |
| VDP2 register read | BRDY2_N | +209.4 | +212.4 | 3.0 | 35 | 0.9 |
| VDP2 register read | BRDY2_N | +218.4 | +266.3 | 47.9 | 564 | 15.1 |
| VDP2 register read | BRDY2_N | +293.4 | +295.5 | 2.1 | 25 | 0.7 |
| VDP2 register read | BRDY2_N | +301.4 | +310.4 | 9.0 | 106 | 2.8 |
| VDP2 register read | BRDY2_N | +340.4 | +343.4 | 3.0 | 35 | 0.9 |
| VDP2 register read | BRDY2_N | +349.4 | +396.4 | 47.0 | 553 | 14.8 |
| VDP2 register read | BRDY2_N | +423.5 | +426.5 | 3.0 | 35 | 0.9 |
| VDP2 register read | BRDY2_N | +432.5 | +441.4 | 8.9 | 105 | 2.8 |
| VDP2 register write word | CCS2_N | -12.1 | -1.1 | 11.0 | 129 | 3.5 |
| VDP2 register write word | CCS2_N | +4.0 | +15.0 | 11.0 | 129 | 3.5 |
| VDP2 register write word | CCS2_N | +58.1 | +69.1 | 11.0 | 129 | 3.5 |
| VDP2 register write word | CCS2_N | +74.1 | +85.2 | 11.1 | 131 | 3.5 |
| VDP2 register write word | CCS2_N | +124.1 | +135.3 | 11.2 | 132 | 3.5 |
| VDP2 register write word | CCS2_N | +140.2 | +151.2 | 11.0 | 129 | 3.5 |
| VDP2 register write word | CWAIT_N | open | -5.0 | | | |
| VDP2 register write word | CWAIT_N | +1.0 | +10.9 | 9.9 | 116 | 3.1 |
| VDP2 register write word | CWAIT_N | +16.9 | +65.1 | 48.2 | 567 | 15.2 |
| VDP2 register write word | CWAIT_N | +71.0 | +80.0 | 9.0 | 106 | 2.8 |
| VDP2 register write word | CWAIT_N | +87.1 | +131.2 | 44.1 | 519 | 13.9 |
| VDP2 register write word | CWAIT_N | +137.2 | +147.2 | 10.0 | 118 | 3.2 |
| VDP2 register write word | CWAIT_N | +153.3 | open | | | |
| VDP2 register write word | BADDT_N | open | +0.0 | | | |
| VDP2 register write word | BADDT_N | +6.9 | +15.9 | 9.0 | 106 | 2.8 |
| VDP2 register write word | BADDT_N | +22.1 | +70.0 | 47.9 | 564 | 15.1 |
| VDP2 register write word | BADDT_N | +76.2 | +86.1 | 9.9 | 116 | 3.1 |
| VDP2 register write word | BADDT_N | +92.1 | +136.2 | 44.1 | 519 | 13.9 |
| VDP2 register write word | BADDT_N | +143.1 | +152.2 | 9.1 | 107 | 2.9 |
| VDP2 register write word | BADDT_N | +158.3 | open | | | |
| VDP2 register write word | BDTEN_N | +6.9 | +10.0 | 3.1 | 36 | 1.0 |
| VDP2 register write word | BDTEN_N | +22.1 | +25.9 | 3.8 | 45 | 1.2 |
| VDP2 register write word | BDTEN_N | +76.2 | +79.1 | 2.9 | 34 | 0.9 |
| VDP2 register write word | BDTEN_N | +92.1 | +95.2 | 3.1 | 36 | 1.0 |
| VDP2 register write word | BDTEN_N | +143.1 | +146.2 | 3.1 | 36 | 1.0 |
| VDP2 register write word | BDTEN_N | +158.3 | +162.3 | 4.0 | 47 | 1.3 |
| VDP2 register write word | BCS2_N | +0.0 | +10.0 | 10.0 | 118 | 3.2 |
| VDP2 register write word | BCS2_N | +15.9 | +25.9 | 10.0 | 118 | 3.2 |
| VDP2 register write word | BCS2_N | +70.0 | +79.1 | 9.1 | 107 | 2.9 |
| VDP2 register write word | BCS2_N | +86.1 | +95.2 | 9.1 | 107 | 2.9 |
| VDP2 register write word | BCS2_N | +136.2 | +146.2 | 10.0 | 118 | 3.2 |
| VDP2 register write word | BCS2_N | +152.2 | +162.3 | 10.1 | 119 | 3.2 |
| VDP2 register write word | BRDY2_N | open | +100.2 | | | |
| VDP2 register write word | BRDY2_N | +103.2 | open | | | |
| indirect DMA CBUS-BBUS 0 (start) | CBREQ_N | -65.1 | open | | | |
| indirect DMA CBUS-BBUS 0 (start) | CBACK_N | +0.0 | open | | | |
| indirect DMA CBUS-BBUS 1 | BADDT_N | open | +25.1 | | | |
| indirect DMA CBUS-BBUS 1 | BADDT_N | +32.0 | open | | | |
| indirect DMA CBUS-BBUS 1 | BDTEN_N | +32.0 | +38.1 | 6.1 | 72 | 1.9 |
| indirect DMA CBUS-BBUS 1 | BCS2_N | +25.1 | +34.1 | 9.0 | 106 | 2.8 |
| indirect DMA CBUS-BBUS 1 | CBREQ_N | open | +68.0 | | | |
| indirect DMA CBUS-BBUS 1 | CBREQ_N | +100.1 | open | | | |
| indirect DMA CBUS-BBUS 1 | CBACK_N | open | +79.0 | | | |
| indirect DMA CBUS-BBUS 2 | BADDT_N | open | +70.1 | | | |
| indirect DMA CBUS-BBUS 2 | BADDT_N | +77.1 | open | | | |
| indirect DMA CBUS-BBUS 2 | BDTEN_N | +77.1 | open | | | |
| indirect DMA CBUS-BBUS 2 | BCS2_N | +71.1 | open | | | |
| indirect DMA CBUS-BBUS 2 | BRDY2_N | open | +91.1 | | | |
| indirect DMA CBUS-BBUS 2 | BRDY2_N | +101.1 | open | | | |
| indirect DMA CBUS-BBUS 2 | CBACK_N | -18.9 | open | | | |
| indirect DMA CBUS-BBUS 3 | BDTEN_N | -32.0 | +38.1 | 70.1 | 825 | 22.1 |
| indirect DMA CBUS-BBUS 3 | BCS2_N | -32.0 | +38.1 | 70.1 | 825 | 22.1 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | open | -32.0 | | | |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | -31.0 | -26.9 | 4.1 | 48 | 1.3 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | -24.0 | -21.0 | 3.0 | 35 | 0.9 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | -17.9 | -15.0 | 2.9 | 34 | 0.9 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | -10.9 | -8.0 | 2.9 | 34 | 0.9 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | -4.9 | -1.9 | 3.0 | 35 | 0.9 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | +1.0 | +4.1 | 3.1 | 36 | 1.0 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | +8.0 | +11.1 | 3.1 | 36 | 1.0 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | +14.1 | +17.0 | 2.9 | 34 | 0.9 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | +20.1 | +23.1 | 3.0 | 35 | 0.9 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | +27.1 | +30.1 | 3.0 | 35 | 0.9 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | +33.0 | +36.1 | 3.1 | 36 | 1.0 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | +40.1 | +43.1 | 3.0 | 35 | 0.9 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | +46.1 | +49.1 | 3.0 | 35 | 0.9 |
| indirect DMA CBUS-BBUS 3 | BRDY2_N | +52.1 | open | | | |
| indirect DMA CBUS-BBUS 3 | CBREQ_N | open | +68.1 | | | |
| indirect DMA CBUS-BBUS 3 | CBACK_N | open | +78.1 | | | |
| indirect DMA CBUS-BBUS 4 | BADDT_N | open | +116.1 | | | |
| indirect DMA CBUS-BBUS 4 | BADDT_N | +122.1 | open | | | |
| indirect DMA CBUS-BBUS 4 | BDTEN_N | +123.1 | open | | | |
| indirect DMA CBUS-BBUS 4 | BCS2_N | +116.1 | open | | | |
| indirect DMA CBUS-BBUS 4 | CBREQ_N | +0.1 | open | | | |
| indirect DMA CBUS-BBUS 4 | CBACK_N | +27.1 | open | | | |
| indirect DMA CBUS-BBUS 5 (end) | BDTEN_N | -1.0 | +0.1 | 1.1 | 13 | 0.3 |
| indirect DMA CBUS-BBUS 5 (end) | BCS2_N | -1.0 | +0.1 | 1.1 | 13 | 0.3 |
| indirect DMA CBUS-BBUS 5 (end) | CBREQ_N | open | +31.1 | | | |
| indirect DMA CBUS-BBUS 5 (end) | CBACK_N | open | +41.1 | | | |
| run DMA ABUS-BBUS (SCSP) | CCS2_N | +3.1 | +14.1 | 11.0 | 129 | 3.5 |
| run DMA ABUS-BBUS (SCSP) | CWAIT_N | open | +10.1 | | | |
| run DMA ABUS-BBUS (SCSP) | CWAIT_N | +16.2 | open | | | |
| run DMA ABUS-BBUS (SCSP) | BCSS_N | +104.2 | +167.2 | 63.0 | 741 | 19.9 |
| run DMA ABUS-BBUS (SCSP) | BCSS_N | +211.3 | open | | | |
| run DMA ABUS-BBUS (SCSP) | BRDYS_N | open | +121.2 | | | |
| run DMA ABUS-BBUS (SCSP) | BRDYS_N | +159.3 | +165.3 | 6.0 | 71 | 1.9 |
| run DMA ABUS-BBUS (SCSP) | BRDYS_N | +203.3 | +228.3 | 25.0 | 294 | 7.9 |
| run DMA ABUS-BBUS (SCSP) | ACS2_N | +41.1 | +60.2 | 19.1 | 225 | 6.0 |
| run DMA ABUS-BBUS (SCSP) | ACS2_N | +66.2 | +85.2 | 19.0 | 224 | 6.0 |
| run DMA ABUS-BBUS (SCSP) | ACS2_N | +91.1 | +110.3 | 19.2 | 226 | 6.1 |
| run DMA ABUS-BBUS (SCSP) | ACS2_N | +116.2 | +135.2 | 19.0 | 224 | 6.0 |
| run DMA ABUS-BBUS (SCSP) | ACS2_N | +170.3 | +192.3 | 22.0 | 259 | 6.9 |
| run DMA ABUS-BBUS (SCSP) | ACS2_N | +199.2 | +221.3 | 22.1 | 260 | 7.0 |
| run DMA ABUS-BBUS (SCSP) | ARD_N | +37.1 | +139.2 | 102.1 | 1201 | 32.2 |
| run DMA ABUS-BBUS (SCSP) | ARD_N | +167.2 | +224.3 | 57.1 | 672 | 18.0 |
| run DMA ABUS-BBUS (VDP1) | CCS2_N | +3.0 | +14.1 | 11.1 | 131 | 3.5 |
| run DMA ABUS-BBUS (VDP1) | CWAIT_N | open | +10.0 | | | |
| run DMA ABUS-BBUS (VDP1) | CWAIT_N | +16.0 | open | | | |
| run DMA ABUS-BBUS (VDP1) | BADDT_N | open | +107.1 | | | |
| run DMA ABUS-BBUS (VDP1) | BADDT_N | +119.0 | open | | | |
| run DMA ABUS-BBUS (VDP1) | BDTEN_N | +120.0 | +129.0 | 9.0 | 106 | 2.8 |
| run DMA ABUS-BBUS (VDP1) | BDTEN_N | +161.1 | +167.1 | 6.0 | 71 | 1.9 |
| run DMA ABUS-BBUS (VDP1) | BDTEN_N | +218.1 | +224.2 | 6.1 | 72 | 1.9 |
| run DMA ABUS-BBUS (VDP1) | BCS1_N | +107.1 | open | | | |
| run DMA ABUS-BBUS (VDP1) | BRDY1_N | +112.1 | +118.1 | 6.0 | 71 | 1.9 |
| run DMA ABUS-BBUS (VDP1) | BRDY1_N | +121.1 | +137.0 | 15.9 | 187 | 5.0 |
| run DMA ABUS-BBUS (VDP1) | BRDY1_N | +146.0 | open | | | |
| run DMA ABUS-BBUS (VDP1) | ACS2_N | +41.1 | +63.1 | 22.0 | 259 | 6.9 |
| run DMA ABUS-BBUS (VDP1) | ACS2_N | +69.0 | +91.1 | 22.1 | 260 | 7.0 |
| run DMA ABUS-BBUS (VDP1) | ACS2_N | +98.1 | +120.0 | 21.9 | 258 | 6.9 |
| run DMA ABUS-BBUS (VDP1) | ACS2_N | +126.1 | +145.1 | 19.0 | 224 | 6.0 |
| run DMA ABUS-BBUS (VDP1) | ACS2_N | +151.0 | +174.0 | 23.0 | 271 | 7.3 |
| run DMA ABUS-BBUS (VDP1) | ACS2_N | +180.1 | +202.1 | 22.0 | 259 | 6.9 |
| run DMA ABUS-BBUS (VDP1) | ACS2_N | +208.1 | +230.1 | 22.0 | 259 | 6.9 |
| run DMA ABUS-BBUS (VDP1) | ACS2_N | +237.0 | open | | | |
| run DMA ABUS-BBUS (VDP1) | ARD_N | +38.0 | open | | | |
| run DMA ABUS-BBUS (VDP2) | CCS2_N | +3.1 | +15.0 | 11.9 | 140 | 3.8 |
| run DMA ABUS-BBUS (VDP2) | CWAIT_N | open | +10.1 | | | |
| run DMA ABUS-BBUS (VDP2) | CWAIT_N | +17.1 | open | | | |
| run DMA ABUS-BBUS (VDP2) | BADDT_N | open | +104.1 | | | |
| run DMA ABUS-BBUS (VDP2) | BADDT_N | +110.1 | open | | | |
| run DMA ABUS-BBUS (VDP2) | BDTEN_N | +110.1 | +117.2 | 7.1 | 84 | 2.2 |
| run DMA ABUS-BBUS (VDP2) | BDTEN_N | +155.1 | +161.2 | 6.1 | 72 | 1.9 |
| run DMA ABUS-BBUS (VDP2) | BDTEN_N | +205.2 | +212.2 | 7.0 | 82 | 2.2 |
| run DMA ABUS-BBUS (VDP2) | BCS2_N | +104.1 | open | | | |
| run DMA ABUS-BBUS (VDP2) | ACS2_N | +41.1 | +63.1 | 22.0 | 259 | 6.9 |
| run DMA ABUS-BBUS (VDP2) | ACS2_N | +70.0 | +89.2 | 19.2 | 226 | 6.1 |
| run DMA ABUS-BBUS (VDP2) | ACS2_N | +95.1 | +114.1 | 19.0 | 224 | 6.0 |
| run DMA ABUS-BBUS (VDP2) | ACS2_N | +120.2 | +139.2 | 19.0 | 224 | 6.0 |
| run DMA ABUS-BBUS (VDP2) | ACS2_N | +145.2 | +164.1 | 18.9 | 222 | 6.0 |
| run DMA ABUS-BBUS (VDP2) | ACS2_N | +171.2 | +190.2 | 19.0 | 224 | 6.0 |
| run DMA ABUS-BBUS (VDP2) | ACS2_N | +196.2 | +218.2 | 22.0 | 259 | 6.9 |
| run DMA ABUS-BBUS (VDP2) | ACS2_N | +224.3 | +247.3 | 23.0 | 271 | 7.3 |
| run DMA ABUS-BBUS (VDP2) | ARD_N | +38.0 | open | | | |
| run DMA ABUS-CBUS | CCS2_N | +0.1 | +11.2 | 11.1 | 131 | 3.5 |
| run DMA ABUS-CBUS | CWAIT_N | open | +7.2 | | | |
| run DMA ABUS-CBUS | CWAIT_N | +13.1 | open | | | |
| run DMA ABUS-CBUS | ACS2_N | +66.1 | +88.1 | 22.0 | 259 | 6.9 |
| run DMA ABUS-CBUS | ACS2_N | +94.1 | +113.2 | 19.1 | 225 | 6.0 |
| run DMA ABUS-CBUS | ACS2_N | +120.1 | +139.1 | 19.0 | 224 | 6.0 |
| run DMA ABUS-CBUS | ACS2_N | +145.2 | +164.1 | 18.9 | 222 | 6.0 |
| run DMA ABUS-CBUS | ACS2_N | +170.1 | +189.1 | 19.0 | 224 | 6.0 |
| run DMA ABUS-CBUS | ACS2_N | +195.2 | +214.1 | 18.9 | 222 | 6.0 |
| run DMA ABUS-CBUS | ACS2_N | +221.2 | +240.2 | 19.0 | 224 | 6.0 |
| run DMA ABUS-CBUS | ACS2_N | +246.1 | open | | | |
| run DMA ABUS-CBUS | ARD_N | +63.1 | open | | | |
| run DMA CBUS-BBUS | CCS2_N | open | -2.0 | | | |
| run DMA CBUS-BBUS | CCS2_N | +0.0 | +11.1 | 11.1 | 131 | 3.5 |
| run DMA CBUS-BBUS | CWAIT_N | open | +7.1 | | | |
| run DMA CBUS-BBUS | CWAIT_N | +13.1 | open | | | |
| run DMA CBUS-BBUS | BADDT_N | open | +81.1 | | | |
| run DMA CBUS-BBUS | BADDT_N | +88.2 | open | | | |
| run DMA CBUS-BBUS | BDTEN_N | +88.2 | open | | | |
| run DMA CBUS-BBUS | BCS2_N | +82.1 | open | | | |
| run DMA CBUS-BBUS | BRDY2_N | open | +102.2 | | | |
| run DMA CBUS-BBUS | BRDY2_N | +115.2 | open | | | |
| LWRAM read | CRD_N | open | -7.8 | | | |
| LWRAM read | CRD_N | +1.2 | +20.2 | 19.0 | 224 | 6.0 |
| LWRAM read | CRD_N | +24.2 | +43.2 | 19.0 | 224 | 6.0 |
| LWRAM read | CRD_N | +46.2 | +65.2 | 19.0 | 224 | 6.0 |
| LWRAM read | CRD_N | +68.1 | +87.2 | 19.1 | 225 | 6.0 |
| LWRAM read | CRD_N | +90.1 | +109.3 | 19.2 | 226 | 6.1 |
| LWRAM read | CRD_N | +112.2 | +131.1 | 18.9 | 222 | 6.0 |
| LWRAM read | CRD_N | +134.2 | +153.2 | 19.0 | 224 | 6.0 |
| LWRAM read | CRD_N | +156.2 | +175.2 | 19.0 | 224 | 6.0 |
| LWRAM read | CRD_N | +185.2 | +204.3 | 19.1 | 225 | 6.0 |
| LWRAM read | CRD_N | +207.2 | +226.3 | 19.1 | 225 | 6.0 |
| LWRAM read | CCS0_N | open | -7.8 | | | |
| LWRAM read | CCS0_N | +0.1 | +21.1 | 21.0 | 247 | 6.6 |
| LWRAM read | CCS0_N | +22.1 | +43.2 | 21.1 | 248 | 6.7 |
| LWRAM read | CCS0_N | +44.1 | +65.2 | 21.1 | 248 | 6.7 |
| LWRAM read | CCS0_N | +66.2 | +87.2 | 21.0 | 247 | 6.6 |
| LWRAM read | CCS0_N | +88.2 | +109.3 | 21.1 | 248 | 6.7 |
| LWRAM read | CCS0_N | +111.2 | +131.1 | 19.9 | 234 | 6.3 |
| LWRAM read | CCS0_N | +133.2 | +153.2 | 20.0 | 235 | 6.3 |
| LWRAM read | CCS0_N | +155.3 | +176.2 | 20.9 | 246 | 6.6 |
| LWRAM read | CCS0_N | +183.2 | +204.3 | 21.1 | 248 | 6.7 |
| LWRAM read | CCS0_N | +205.3 | +226.3 | 21.0 | 247 | 6.6 |
| LWRAM read | CCS0_N | +228.3 | open | | | |
| LWRAM read | CWAIT_N | open | -11.8 | | | |
| LWRAM read | CWAIT_N | -5.9 | +16.2 | 22.1 | 260 | 7.0 |
| LWRAM read | CWAIT_N | +23.1 | +39.2 | 16.1 | 189 | 5.1 |
| LWRAM read | CWAIT_N | +45.1 | +61.2 | 16.1 | 189 | 5.1 |
| LWRAM read | CWAIT_N | +67.1 | +83.2 | 16.1 | 189 | 5.1 |
| LWRAM read | CWAIT_N | +89.2 | +105.2 | 16.0 | 188 | 5.1 |
| LWRAM read | CWAIT_N | +111.2 | +127.3 | 16.1 | 189 | 5.1 |
| LWRAM read | CWAIT_N | +133.2 | +149.1 | 15.9 | 187 | 5.0 |
| LWRAM read | CWAIT_N | +156.2 | +171.2 | 15.0 | 176 | 4.7 |
| LWRAM read | CWAIT_N | +178.3 | +200.3 | 22.0 | 259 | 6.9 |
| LWRAM read | CWAIT_N | +206.2 | +222.3 | 16.1 | 189 | 5.1 |
| LWRAM read | CWAIT_N | +228.3 | open | | | |
| LWRAM write | CCS0_N | -22.9 | -1.9 | 21.0 | 247 | 6.6 |
| LWRAM write | CCS0_N | +0.1 | +20.1 | 20.0 | 235 | 6.3 |
| LWRAM write | CCS0_N | +22.1 | +42.2 | 20.1 | 236 | 6.3 |
| LWRAM write | CCS0_N | +44.1 | +65.1 | 21.0 | 247 | 6.6 |
| LWRAM write | CCS0_N | +120.2 | +140.2 | 20.0 | 235 | 6.3 |
| LWRAM write | CCS0_N | +142.2 | +163.2 | 21.0 | 247 | 6.6 |
| LWRAM write | CCS0_N | +164.2 | +185.2 | 21.0 | 247 | 6.6 |
| LWRAM write | CCS0_N | +186.3 | open | | | |
| LWRAM write | CCS2_N | open | -40.0 | | | |
| LWRAM write | CWAIT_N | open | -43.9 | | | |
| LWRAM write | CWAIT_N | -37.9 | -5.9 | 32.0 | 376 | 10.1 |
| LWRAM write | CWAIT_N | +0.1 | +16.1 | 16.0 | 188 | 5.1 |
| LWRAM write | CWAIT_N | +22.1 | +38.2 | 16.1 | 189 | 5.1 |
| LWRAM write | CWAIT_N | +44.1 | +60.2 | 16.1 | 189 | 5.1 |
| LWRAM write | CWAIT_N | +67.2 | +86.1 | 18.9 | 222 | 6.0 |
| LWRAM write | CWAIT_N | +92.2 | +136.3 | 44.1 | 519 | 13.9 |
| LWRAM write | CWAIT_N | +142.2 | +158.2 | 16.0 | 188 | 5.1 |
| LWRAM write | CWAIT_N | +165.3 | +180.2 | 14.9 | 175 | 4.7 |
| LWRAM write | CWAIT_N | +187.2 | open | | | |
| ROM read | CCS0_N | open | -49.0 | | | |
| ROM read | CCS0_N | -48.1 | -27.0 | 21.1 | 248 | 6.7 |
| ROM read | CCS0_N | -26.0 | -25.0 | 1.0 | 12 | 0.3 |
| ROM read | CCS0_N | -23.9 | -1.9 | 22.0 | 259 | 6.9 |
| ROM read | CCS0_N | +0.1 | +23.1 | 23.0 | 271 | 7.3 |
| ROM read | CCS0_N | +25.1 | +49.1 | 24.0 | 282 | 7.6 |
| ROM read | CCS0_N | +50.1 | +74.1 | 24.0 | 282 | 7.6 |
| ROM read | CCS0_N | +145.3 | +169.3 | 24.0 | 282 | 7.6 |
| ROM read | CCS0_N | +170.3 | +194.3 | 24.0 | 282 | 7.6 |
| ROM read | CCS0_N | +196.4 | open | | | |
| ROM read | CWAIT_N | open | -54.0 | | | |
| ROM read | CWAIT_N | -47.0 | -32.0 | 15.0 | 176 | 4.7 |
| ROM read | CWAIT_N | -23.9 | -5.9 | 18.0 | 212 | 5.7 |
| ROM read | CWAIT_N | +0.1 | +19.1 | 19.0 | 224 | 6.0 |
| ROM read | CWAIT_N | +25.1 | +44.1 | 19.0 | 224 | 6.0 |
| ROM read | CWAIT_N | +51.2 | +70.2 | 19.0 | 224 | 6.0 |
| ROM read | CWAIT_N | +76.2 | +165.3 | 89.1 | 1048 | 28.1 |
| ROM read | CWAIT_N | +171.4 | +190.3 | 18.9 | 222 | 6.0 |
| ROM read | CWAIT_N | +196.4 | open | | | |
| SRAM read | CCS0_N | +0.1 | +24.0 | 23.9 | 281 | 7.5 |
| SRAM read | CCS0_N | +88.1 | +112.1 | 24.0 | 282 | 7.6 |
| SRAM read | CWAIT_N | open | +19.1 | | | |
| SRAM read | CWAIT_N | +26.1 | +108.1 | 82.0 | 965 | 25.9 |
| SRAM read | CWAIT_N | +114.1 | open | | | |
| SSH2 IRL on vbin | VDP2_IRQH_N | -672.9 | -581.6 | 91.3 | 17186 | 461.4 |
| SSH2 IRL on vbin | VDP2_IRQH_N | -335.8 | -245.3 | 90.5 | 17035 | 457.3 |
| SSH2 IRL on vbin | VDP2_IRQH_N | -0.5 | +90.9 | 91.4 | 17205 | 461.9 |
| SSH2 IRL on vbin | VDP2_IRQH_N | +336.7 | +427.2 | 90.5 | 17035 | 457.3 |
| SSH2 IRL on vbin | VDP2_IRQH_N | +672.9 | +764.3 | 91.4 | 17205 | 461.9 |
| SSH2 IRL on vbin | VDP2_IRQV_N | +27.9 | open | | | |
| SSH2 IRL on vbout | VDP2_IRQH_N | -676.5 | -586.3 | 90.2 | 16979 | 455.8 |
| SSH2 IRL on vbout | VDP2_IRQH_N | -338.9 | -247.9 | 91.0 | 17129 | 459.9 |
| SSH2 IRL on vbout | VDP2_IRQH_N | +0.5 | +91.5 | 91.0 | 17129 | 459.9 |
| SSH2 IRL on vbout | VDP2_IRQH_N | +338.0 | +429.1 | 91.1 | 17148 | 460.4 |
| SSH2 IRL on vbout | VDP2_IRQH_N | +677.4 | +768.4 | 91.0 | 17129 | 459.9 |
| SSH2 IRL on vbout | VDP2_IRQV_N | open | +27.1 | | | |
