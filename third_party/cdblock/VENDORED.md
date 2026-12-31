# The vendored CD block board

Our note, not the library's. The rest of this folder is LysergicWarp's **Sega-Saturn-CDB-Emulator**
(https://github.com/LysergicWarp/Sega-Saturn-CDB-Emulator, BSD-3-Clause: `LICENSE`, `CREDITS.md`,
`MAME-NOTICE.txt`), copied on 05-12-2026 (#178) from commit **303de90f1c328f23ceb1102645183b402802d131**
(30-11-2026, "Accept a decided request at the end of another's entry, and test the wait's corner cases"). Upstream's
**cc4b17461e9a747f5b3c9bae059e5f2da19437db** (09-12-2026) is that commit with our MSVC fix merged (its PR #23): the
copy is upstream's files at cc4b1746 and the local changes below.

## Why a copy and not a submodule

The other libraries in `emu/third_party` are submodules. This one is not, because of the clean room
(`docs/cleanroom.md`): the upstream tree holds, beside the board, material about Sega's CD block firmware itself
(its Python harness carries per-revision code listings of the firmware, `cdblock/cdb10[456]-code.txt` and
`ygr022-code.txt`; its firmware tests and example extensions work on that firmware; its README's terms come from
it). A submodule would check all of that out on the implementation side, where our own firmware (#180) is written
from `spec/cdblock` alone. A copy carries only what the native builds and tests.

## What is here, and what is left out

- Here, unchanged unless listed below: `include/`, `src/`, `tests/emulator/` (the C++ tests: hand-encoded SH-1
  programs, no firmware ROM), `CMakeLists.txt` (the static library `cdblock`, which `emu/CMakeLists.txt` adds),
  `.clang-format`, `LICENSE`, `CREDITS.md`, `MAME-NOTICE.txt`.
- Left out: `README.md`, `cdblock/` (the Python harness), `tests/firmware/`, `examples/`, `scripts/`, `dumps/`,
  `Makefile`, `Dockerfile`, `.clang-tidy`, `.gitignore`, `.gitattributes` (the repository's own applies: LF).
  The README documents the library's API and model and is read upstream at the commit above; `include/cdblock.h`
  documents every call itself.
- Comments in `src/` and `tests/emulator/` also describe, in places, what the firmware does (the library was made
  to run it). They are the library's, not `spec/`'s: #180 does not take the firmware's behaviour from them.

## Local changes

- No longer local: `tests/emulator/board.cpp`'s helper `exchange` renamed `link_exchange`, which MSVC (19.50)
  needs (argument-dependent lookup finds `std::exchange`, C2679). Merged upstream as
  LysergicWarp/Sega-Saturn-CDB-Emulator#23, in cc4b1746.
- Comments only (#185): the clock's list in `include/cdblock.h`, the multiplier in `src/cpu/pipeline.cpp`, the
  interrupt controller in `src/sh7034/sh7034.h`, `bus_states` and `entry_states` in `src/board/board.cpp` name the
  manual page of what was read, or what stays unconfirmed (`docs/decisions.md`). No value changes. Not offered
  upstream.
- DMA transfers take bus cycles (#182): `src/sh7034/{sh7034.h,sh7034.cpp,registers.h}` hold the bus for each
  unit's cycles and move a cycle-steal auto-request one unit at a time, `src/board/{board.h,board.cpp}` make the CPU
  wait and give a sleeping CPU an event a unit; `include/cdblock.h` says so; `tests/emulator/cycles.cpp` has the
  tests. The save state gains the bus's hold
  (`tests/emulator/state.cpp` takes the modules' new size). Upstream closed the issue we filed,
  LysergicWarp/Sega-Saturn-CDB-Emulator#24, as a duplicate of its own #17. The change is offered as
  LysergicWarp/Sega-Saturn-CDB-Emulator#28, with #242's fixes below.

- The BSC's refresh (#183): `src/sh7034/{sh7034.h,sh7034.cpp,registers.h}` count RTCNT and take the CAS-before-RAS
  cycles, `src/board/{board.h,board.cpp}` hold the CPU's and the DMAC's cycles for them; `include/cdblock.h` says so;
  `tests/emulator/cycles.cpp` has the tests. The save state gains the timer's, and a load refuses times no board
  reaches (`tests/emulator/state.cpp`). Issue LysergicWarp/Sega-Saturn-CDB-Emulator#25. The change is offered as
  the draft LysergicWarp/Sega-Saturn-CDB-Emulator#29, built on PR #28, since upstream takes its #25 after its #17.

- The CPU stands still during a DMA unit (#242): `src/board/{board.h,board.cpp}` make it wait for the DMAC before
  its states that have no bus cycle too, not only before its bus cycles. Without that, an on-chip loop beside a
  cycle-steal unit lost one cycle a word less than a console does. `tests/emulator/cycles.cpp` takes the console
  table of LysergicWarp/Sega-Saturn-CDB-Emulator#17, 20 cells, which all pass. The same commit has three fixes for
  upstream's `-Werror` (GCC 14.2): a useless cast in a test, `shifts` renamed `cks_shifts`, and an unsigned refresh
  length. It also writes the two `//?` of `src/sh7034/sh7034.cpp` as "unconfirmed", upstream's word. All of it is in
  upstream's PRs #28 and #29.

- Comments only (#184): `src/drive/disc.h`'s drive times say which the captures of the CD block give (the double
  speed sector) and mark the rest `//?` (`docs/decisions.md`). No value changes. Not offered upstream.

- Comments only (cheviman/saturn-fullset#660): the comment over `holds_interrupt` in `src/cpu/sh1.cpp` names the same eight instructions
  of the hardware manual's Table 4.9 in another order, since upstream's line matched the manual's wording and this
  repository goes public (cheviman/saturn-fullset#661). No code changes. Not offered upstream: an update from upstream keeps this line.

- MACH holds the SH-1's 10 bits (#245): `src/cpu/{sh1.h,sh1.cpp,instructions.cpp}` and `src/api.cpp` keep MACH's
  low 10 bits with bit 9 above them in LDS, LDS.L and `cdblock_set_cpu`, a saturating MAC.W's overflow sets
  MACH's bit 0, and a state load refuses any other MACH; `include/cdblock.h` says so; `tests/emulator/cpu.cpp`
  has the tests. Issue LysergicWarp/Sega-Saturn-CDB-Emulator#19, offered as
  LysergicWarp/Sega-Saturn-CDB-Emulator#30. Upstream's review (10-12) asked for the issue's acceptance in the tests
  (the console's LDS.L values, the negative overflow, bit 0 kept and CLRMAC, a state with MACH `0x12345678`
  refused) and for an overflow's other MACH bits to be marked unconfirmed: here too, as the PR's second commit.

- An exception that ends SLEEP stacks the instruction after it (#244): `src/cpu/{sh1.h,sh1.cpp,instructions.cpp}`
  move PC past the SLEEP at the entry and drop the `Woken` state, and `src/board/board.cpp` drops its untimed
  second pass of SLEEP; `tests/emulator/{cycles,exceptions,interrupts,state}.cpp` take the stacked A + 2 and a
  handler that drops its frame. Unconfirmed on a console. Issue LysergicWarp/Sega-Saturn-CDB-Emulator#27, offered
  as LysergicWarp/Sega-Saturn-CDB-Emulator#31.

- The MPEG card's requests on the clock (#247): with device timing and the clock, `src/board/{board.h,board.cpp}`
  make the card's video and audio data requests events of their own, each at its own period in cycles, in place of
  a tick counted in instructions; `src/board/{card.h,card.cpp}`, `src/api.cpp` and `include/cdblock.h` follow.
  `tests/emulator/timing.cpp` has the tests. The save state gains the two request times (`tests/emulator/state.cpp`
  takes the board's own 48 bytes). Issue LysergicWarp/Sega-Saturn-CDB-Emulator#16, offered as
  LysergicWarp/Sega-Saturn-CDB-Emulator#32.

- A multisession disc and the TOC's end (#248): `src/drive/{disc.h,disc.cpp}` read a disc's TOC by session, with
  B0 (the next session's program area) and the TOC's end, and `cdblock_drive_disc_sessions` (`src/api.cpp`,
  `include/cdblock.h`) gives the drive its sessions. `tests/emulator/drive.cpp` has "disc drive sessions". The save
  state gains the sessions and the session whose TOC is read. Issue LysergicWarp/Sega-Saturn-CDB-Emulator#10,
  offered as LysergicWarp/Sega-Saturn-CDB-Emulator#33.

- A DMA unit asked for inside a CPU bus cycle takes the bus as that cycle ends (#246): `src/sh7034/sh7034.{h,cpp}`
  keep the end of the CPU's bus cycle under way and `src/board/board.cpp`'s `cpu_cycle` sets it.
  `tests/emulator/cycles.cpp` has "a timer's unit after the CPU's bus cycle", which fails without it. Upstream's
  version also bounds the bus's hold in a loaded state; here the refresh's check (#183) already does. The second
  commit of LysergicWarp/Sega-Saturn-CDB-Emulator#28.

- A sector's words at the drive's pace (#246): `src/drive/{drive.h,disc.h,disc.cpp}` hand the board the sector with
  its period, `src/board/{board.h,board.cpp,interface.h,interface.cpp}` send its 1,170 words on DREQ0 at (k + 1) /
  1176 of the period, gated by bit 7 of `0x0a00001a`, and log the sector with its last word,
  `src/sh7034/sh7034.{h,cpp}` give the units left to the count's end; `include/cdblock.h` and
  `src/board/logbook.h` say so. `tests/emulator/drive.cpp` has the pace and cost tests, and its link frames run on
  to the end of the sector they started; `tests/emulator/state.cpp` takes the board's own 78 bytes. The console
  figures of upstream's issue give code in the DRAM 7.2% (a BT) and 3.9% (a word load) slower; the model gives 7.6%
  and 6.3%, and the load's gap is unconfirmed. Issue LysergicWarp/Sega-Saturn-CDB-Emulator#18, offered as
  LysergicWarp/Sega-Saturn-CDB-Emulator#34, stacked on #28.

- A short pitch DRAM write's silent cycle (#238): `src/sh7034/{sh7034.h,sh7034.cpp}` give the CPU's and a dual
  address DMA's writes in the row of the access before them the silent cycle of the hardware manual's p. 154
  (Figures 8.24 and 8.25), which only a single address DMA write took; `include/cdblock.h` says so.
  `tests/emulator/cycles.cpp` has "a short pitch write in its row takes the silent cycle": its short pitch checks
  fail without the change, its long pitch ones are the control. Not offered upstream yet.

- A DREQ's unit takes the bus 5 states after the request (#236): `src/sh7034/sh7034.h` holds the 5 states, the
  least of srg320's captures of DREQ0 to DACK0 on a console (the manual's two, p. 208, are a minimum), and
  `src/board/board.h` puts a sector word's unit that much after its DREQ0; `include/cdblock.h` says so.
  `tests/emulator/drive.cpp`'s pace test moves by them and fails without them. DREQ1's units take them too since
  #308 (next entry). Not offered upstream yet.

- DREQ1's units on the clock (#308): with device timing and the clock, `src/board/interface.{h,cpp}` ask a unit
  `Sh7034::dreq_states` after the transfer FIFO's request and move it as a board event (`src/board/board.cpp`,
  after DREQ0's word at one cycle), the next unit following on the bus while the request holds; a word toward the
  host enters the FIFO as its unit ends, and a unit due while one is still on the bus waits for it.
  `src/sh7034/sh7034.{h,cpp}` add `dreq_ready`; `include/cdblock.h` and `src/api.cpp` add `cdblock_host_fifo_due`,
  the cycle the FIFO next changes, for a host that waits on AWAIT. The interface's state has the next unit, the
  end of the one in flight and its word (`tests/emulator/state.cpp`'s offsets move by 18). `tests/emulator/timing.cpp`
  has "FIFO's DREQ1 units on the clock", which fails without the 5 states. Without the clock the units still move
  at the request. Not offered upstream yet.

- A sector's units spread over the sector (#237), a test only: `tests/emulator/drive.cpp` has "their cost spread over
  the sector", a loop in the DRAM that loses alike in each of eight windows of a double speed sector, which fails
  with the sector's units at one instant. Not offered upstream yet.

- Reads with no effect for a debugger (cheviman/saturn-chevoz#231): `include/cdblock.h`, `src/api.cpp` and
  `src/board/interface.{h,cpp}` add `cdblock_host_peek_response_word` and `cdblock_host_peek_fifo`, which leave CR4
  unread and the FIFO as it is. `emu/tests/cd/host_board.cpp` has the test. Not offered upstream yet.
- A read for a debugger (chevoz #320): `cdblock_drive_disc_position`, the drive's frame address: `src/drive/disc.h`,
  `src/api.cpp`, `include/cdblock.h`. It doesn't change the board. Not offered upstream.

- A state's parts named (chevoz #390): `cdblock_state_part` says which part of a saved state a byte belongs to, for
  a test that finds two states different: `include/cdblock.h`, `src/api.cpp`, `src/state.h` and
  `src/board/{board.h,board.cpp}`. The state is unchanged. Not offered upstream.
- Seek times from the caller (chevoz #354): `include/cdblock.h` and `src/api.cpp` add
  `cdblock_drive_disc_seek_provider`, and `src/drive/{disc.h,disc.cpp}` ask it as the drive starts a seek, play or
  ring seek, for the cycles until a play's target sector, or a seek's arrival; 0, or no provider, keeps
  `seek_cycles`, so the library's defaults and its other tests are unchanged. The state is unchanged: the provider
  is the caller's, as the ring provider. `tests/emulator/drive.cpp` has "disc drive seek provider". The times
  themselves are the native's (`src/cd/cd_drive_times.h`), given by `src/cd/cd_board.cpp`. Not offered upstream yet.

## Upstream's open issues

What upstream's tracker says the board does not do yet, each with our issue, so that work on the board (#179) and
on our firmware (#180) does not take one of these for a fault of its own. Checked on 10-12-2026; look again when
the copy is updated.

| Upstream | Ours | What | State here |
|---|---|---|---|
| #27 | #244 | An exception out of SLEEP stacks the SLEEP's address | Fixed locally; PR #31 closed by upstream's pre-review check (its issue needs a console measurement, which we can't take) |
| #19 | #245 | MACH holds 32 bits; a saturating MAC.W's overflow leaves it | Fixed locally, PR #30 |
| #17 | #182, #242 | DMA units take no bus time | Fixed locally, PR #28; upstream is updating #17 with newer console figures |
| #25 | #183, #243 | The DRAM refresh takes no cycles; a console's costs DRAM code 8, the model 7 | Fixed locally (7), draft PR #29 after #17; the 8th cycle is #243 |
| #18 | #246 | A sector's 1,170 words move on channel 0 at once, not at the drive's pace | Fixed locally, PR #34 on #28; a word load's cost is 6.3% here against the console's 3.9% |
| #16 | #247 | The MPEG card's requests are counted in instructions, not cycles | Fixed locally, PR #32 |
| #10 | #248 | The drive gives one session and never ends its TOC | Fixed locally; PR #33 closed by upstream's pre-review check (its issue needs a capture of the drive's link, which we can't take) |
| #20 | none | The Python harness takes no disc image | Not here: the harness is left out |
| #26 | none | The tests are built only against libstdc++ | Not ours: our build already compiles them with MSVC's library |

Upstream checks every pull request against its CONTRIBUTING.md before review: the output of `make test` and of
`make firmware-test` with the CDB105 dump, and, for an issue labelled `needs hardware`, the console measurements it
waits for, with the method. A manual, another emulator or a standard does not answer an issue's Unknown points.

## Updating

Copy the same folders from a newer commit, apply the local changes above unless upstream has them, update the
commit here, and run `ctest -R cdblock` on the three platforms.
