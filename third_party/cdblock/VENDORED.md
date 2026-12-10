# The vendored CD block board

Our note, not the library's. The rest of this folder is LysergicWarp's **Sega-Saturn-CDB-Emulator**
(https://github.com/LysergicWarp/Sega-Saturn-CDB-Emulator, BSD-3-Clause: `LICENSE`, `CREDITS.md`,
`MAME-NOTICE.txt`), copied on 05-12-2026 (#464) from commit **303de90f1c328f23ceb1102645183b402802d131**
(30-11-2026, "Accept a decided request at the end of another's entry, and test the wait's corner cases").

## Why a copy and not a submodule

The other libraries in `emu/third_party` are submodules. This one is not, because of the clean room
(`docs/cleanroom.md`): the upstream tree holds, beside the board, material about Sega's CD block firmware itself
(its Python harness carries per-revision code listings of the firmware, `cdblock/cdb10[456]-code.txt` and
`ygr022-code.txt`; its firmware tests and example extensions work on that firmware; its README's terms come from
it). A submodule would check all of that out on the implementation side, where our own firmware (#466) is written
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
  to run it). They are the library's, not `spec/`'s: #466 does not take the firmware's behaviour from them.

## Local changes

- `tests/emulator/board.cpp`: the helper `exchange(const Board &, const std::vector<cdblock_strobe> &)` is
  `link_exchange`. With MSVC (19.50) the unqualified call `exchange(b, standard)` finds `std::exchange` by
  argument-dependent lookup (a `std::vector` argument), whose template is the better match for a non-const
  `Board`, and the file does not compile (C2679). Renamed, the 146 tests pass. Offered upstream as LysergicWarp/Sega-Saturn-CDB-Emulator#23.
- Comments only (#472): the clock's list in `include/cdblock.h`, the multiplier in `src/cpu/pipeline.cpp`, the
  interrupt controller in `src/sh7034/sh7034.h`, `bus_states` and `entry_states` in `src/board/board.cpp` name the
  manual page of what was read, or what stays unconfirmed (`docs/decisions.md`). No value changes. Not offered
  upstream.
- DMA transfers take bus cycles (#469): `src/sh7034/{sh7034.h,sh7034.cpp,registers.h}` hold the bus for each
  unit's cycles and move a cycle-steal auto-request one unit at a time, `src/board/{board.h,board.cpp}` make the CPU
  wait and give a sleeping CPU an event a unit; `include/cdblock.h` says so; `tests/emulator/cycles.cpp` has the
  tests. The save state gains the bus's hold
  (`tests/emulator/state.cpp` takes the modules' new size). Offered upstream as LysergicWarp/Sega-Saturn-CDB-Emulator#24 (the
  issue); this change is not sent.

- The BSC's refresh (#470): `src/sh7034/{sh7034.h,sh7034.cpp,registers.h}` count RTCNT and take the CAS-before-RAS
  cycles, `src/board/{board.h,board.cpp}` hold the CPU's and the DMAC's cycles for them; `include/cdblock.h` says so;
  `tests/emulator/cycles.cpp` has the tests. The save state gains the timer's, and a load refuses times no board
  reaches (`tests/emulator/state.cpp`). Offered upstream as
  LysergicWarp/Sega-Saturn-CDB-Emulator#25 (the issue); this change is not sent.

- Comments only (#471): `src/drive/disc.h`'s drive times say which the captures of the CD block give (the double
  speed sector) and mark the rest `//?` (`docs/decisions.md`). No value changes. Not offered upstream.

## Updating

Copy the same folders from a newer commit, apply the local changes above unless upstream has them, update the
commit here, and run `ctest -R cdblock` on the three platforms.
