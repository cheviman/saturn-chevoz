# emu

The native LLE debugging emulator for the Sega Saturn. It implements the
[debugging contract](../docs/debug-contract.md) and uses
[htmlsaturn](https://github.com/cheviman/htmlsaturn) (plain JavaScript) as the reference.

## State

| chip | state | checked by |
|---|---|---|
| SH-2 (interpreter, on-chip modules, instruction cache) | ported line for line from `sh2.js` | the oracle: **6,770 / 6,770**; the differential against the JS on every opcode: **215,072 / 215,072** |
| the rest | not started | |

## Building and testing

The same three commands on every platform:

```
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build
```

On Windows, from a Visual Studio developer prompt (Build Tools are enough), using the CMake that
comes with Visual Studio: an MSYS2 CMake can't drive MSVC.

The differential cases are generated, not stored (48 MB):

```
node tests/sh2/export-differential.mjs <path to htmlsaturn> build/sh2-differential.txt
```

Configure again after generating them, and `ctest` picks them up.

## How a chip is accepted

1. **Against its specification**, where there is an oracle (the SH-2's, exported from htmlsaturn's
   `diag/sh2-oracle.mjs`): the expected values come from the reference pseudocode, never from
   running the JS, so they can't carry a JS bug.
2. **Against htmlsaturn**, for everything the oracle doesn't cover: the same inputs give the same
   state, cycles and memory writes.
3. **The whole machine:** the frame and state hash identical to htmlsaturn's on the ten test games.
