# The debugging contract (draft, #2)

What the native emulator's core exposes to everything that drives it: the window, the command line,
the MCP, the gdb stub, the VS Code extension and, one day, the real console through the link. **It is
written at the hardware level** (registers, memory, events of the Saturn), never at the level of the
implementation, so the port can organize its insides as it wants and the console can answer the same
questions.

Sources: htmlsaturn's code, mapped chip by chip (64 maps, 16-11-2026, names cross-checked against the
source), its `diag/` probes and its debug panels. The JS hooks the port keeps are listed at the end.

## 1. Principles

- **Observing never changes the machine.** Reading state, tracing, alerts and dumps leave the state
  and frame hash identical to a run without them. Checked in CI: the same run with every probe on and
  off gives the same hash.
- **Everything is deterministic.** Same disc, BIOS, inputs and settings give the same frames. That is
  what makes breakpoints reproducible, save states exact and time travel possible.
- **One contract, many faces.** The window, `--user`, the command line, the MCP, gdb and the
  extension are clients of the same calls. Nothing is reachable from one face only.
- **The emulator says what it doesn't model.** An access to something not emulated is an alert of
  its own (section 5.3), never a silent zero.

## 2. Running it

```
saturn [options] <disc.cue | disc.iso | program.elf | program.bin>
```

| option | what |
|---|---|
| `--bios <file \| region>` | BIOS file, or the region to pick it (`us`, `eu`, `jp`); default: the disc's region |
| `--region <us\|eu\|jp>` | console region (also PAL or NTSC) |
| `--cart <none\|ram1m\|ram4m\|backup\|rom:file\|ours>` | cartridge; `ours` is our emulated cartridge (#9) |
| `--frames <n>` | run n frames and exit (with `--headless`) |
| `--headless` | no window, no audio device; for CI, tests and the MCP |
| `--paused` | start frozen at the first instruction |
| `--script <file>` | run debugger commands from a file (breakpoints, alerts, dumps, inputs per frame) |
| `--input <file>` | replay recorded inputs |
| `--break <expr>` / `--alert <name>` | set breakpoints and alerts from the command line |
| `--dump-on <alert\|exit>` / `--dump-dir <dir>` | when to dump and where |
| `--state <file>` | load a save state before running |
| `--hash` | print the state and frame hash at exit (the CI criterion) |
| `--gdb <port>` | open the gdb remote protocol on a TCP port |
| `--mcp` | speak MCP over stdio |
| `--files <folder>` | `--mcp`'s: the folder the files a client names are in |
| `--link <addr>` | connect the emulated link cable or our cartridge's network to another emulator |
| `--user` | the full-fledged emulator for playing: library, controller mapping, full screen, save states; the contract stays underneath, hidden |

## 3. Execution control

- **Run, pause, resume** at any moment, from any face.
- **Step**: one instruction of a chosen processor (master SH-2, slave SH-2, 68k, SCU DSP, SCSP DSP),
  stepping over or into calls; one scanline; one frame; until an event (next V blank, next VDP1
  draw end, next interrupt of a given vector, next CD command).
- **Run to**: an address, a source line (with the ELF's debug info), a frame number, a cycle count.
- **Time travel**: step back one instruction or one frame, run back to the last write of an address.
  Built on save states taken every N frames plus deterministic replay.
- **Speed**: unthrottled, real time, slow motion, frame advance.

## 4. Breakpoints and watchpoints

| kind | on |
|---|---|
| execution | an address on a chosen processor, or any processor |
| memory | read, write or both, on an address or a range, on any bus (work RAM high and low, VRAM, CRAM, sound RAM, cartridge, backup RAM) |
| MMIO | a register of any chip (VDP1, VDP2, SCU, SMPC, SCSP, CD block, the SH-2's on-chip modules), by name |
| value | a write of a given value, or a change of a given bit |
| interrupt | the entry of an interrupt by vector or level, on either SH-2 or the 68k |
| exception | illegal instruction, address error, TRAPA, RTE, NMI, reset |
| chip event | a VDP1 command of a given type or at a given address, a framebuffer swap, an erase, a DMA start or end (SCU or SH-2 DMAC), a CD command, an SMPC command, a slave SH-2 start |

Every breakpoint can carry a **condition** (an expression on registers and memory), a **hit count**,
and an **action** instead of stopping: log, dump, take a screenshot, run a script line.

## 5. Hardware alerts

An alert is a condition on the hardware, not on an address. Each one can be off, logged, or set to
**stop and dump** (section 7). They come in three kinds, because they mean different things.

### 5.1 Illegal for the hardware (the program is wrong)

| alert | condition |
|---|---|
| `illegal-opcode` | an SH-2 or the 68k executes an undefined instruction (htmlsaturn halts the CPU; the native SH-2 takes vector 4 or 6, as the console does, #16) |
| `address-error` | an access of the SH7604 manual's table 4.6 (a misaligned word or long, a byte or long in the wrong half of the on-chip modules, an odd fetch...), or an access to a reserved area; the native SH-2 takes vector 9 or 10 (#16) |
| `vdp1-bad-command` | a VDP1 command of an undefined type, or a command list that loops (the guard counter trips) |
| `vdp2-bad-pattern` | an illegal VRAM access pattern in the cycle pattern registers |
| `vram-out-of-range` | a plane, character, coefficient table, line or back screen address that falls outside VRAM |
| `scu-dsp-undefined` | an undefined SCU DSP operation, load condition or jump condition |
| `dma-bad-transfer` | an SCU DMA with a zero count, an unaligned count, an unrecognized pattern, or an A-Bus address overflow |
| `rom-write` | a write to a ROM cartridge, the BIOS or a read-only register |
| `sound-ram-overrun` | the 68k or the SCSP DSP addressing outside sound RAM |
| `cd-command-overlap` | a CD command issued while the previous one is still pending (the handshake broken) |
| `watchdog-reset` | the SH-2 watchdog overflows with reset enabled |

The native SH-2 has the core side of the first two (#16): `Sh2::alertIllegal` and `Sh2::alertAddressError`,
each `Off`, `Log` (the dump on stderr, then the exception; the default) or `Stop` (the dump, and the CPU
halts instead of taking the exception). Off and Log leave the machine as the console leaves it.

### 5.2 Suspicious for a game (the program may be wrong)

From htmlsaturn's probes, which find these without knowing which game it is:

| alert | condition | from |
|---|---|---|
| `stuck-wait` | a CPU polls an address whose value nobody is going to change | `diag/stuck-waits.mjs`, `what-waits.mjs` |
| `pulse` | a register written and reverted within the same frame | `diag/pulses.mjs` |
| `self-modifying-code` | a write to code that sits in the SH-2's instruction cache | `sh2.js`, `_icInvalidate` |
| `vdp1-overload` | the VDP1 command list doesn't finish within the frame | `vdp1.js`, the pixel budget |
| `cd-buffer-full` | the CD block runs out of sectors while reading (BFUL) | `bus.js`, the CD partitions |
| `cpu-halted-or-asleep` | a CPU stops (halt, SLEEP with no wake-up, the slave never started) | `diag/health.mjs` |
| `68k-dead` | the sound 68k jumps outside sound RAM or stops | `diag/68k-alive.mjs`, `68k-jump.mjs` |
| `audio-underrun` | the SCSP or CD audio output runs dry | `scsp.js` |
| `dsp-ring-overwrite` | the SCSP's DSP writes its ring buffer over sound RAM a CPU or the SCU's DMA wrote since its program or its ring were set | #328 |
| `divergence` | the run departs from a reference run (another build, Sega's SGL against ours) at a given event | `diag/divergence-since.mjs` |

The native emulator has `dsp-ring-overwrite` as `chevoz_headless --dsp-ring-notices` and `load`'s `dsp_ring_notices` (#328,
`src/scsp/ring_watch.h`): off or logged, once for each program and ring; it doesn't stop the run.

The native emulator sets each kind below to off, log or stop: `--alert <kind>=<mode>`, the MCP's `alerts` with `kind`
and `mode`, or the window's Debugger panel (#92). Stop ends the run at that frame's end, pausing a debugging session,
and writes a folder under `--alert-dump`'s (`alert.txt`, `screen.png`, the chips' memories and both work RAMs). Every
kind is `log` by default but `pulse`, which a program does on purpose. A condition the machine meets is told four
times a kind at most.

| kind | raised when |
|---|---|
| `stuck-wait` | below |
| `illegal-opcode` | an SH-2's or the 68000's code no instruction has |
| `address-error` | an SH-2's, by its own access (a DMAC's is `dma-bad-transfer`) |
| `watchdog-reset` | as above |
| `unknown-write` | `unknown-mmio`, for writes alone (reads: `--log-source mmio`) |
| `vdp1-bad-command` | a command of type CH-FH ends the list, or a list loops past the VRAM's tables |
| `vdp1-overload` | the frame buffer changes with the list's end not fetched |
| `dma-vdp1-list` | an SCU or SH-2 DMA starts into a command table the drawing in progress has still to read (#2) |
| `vram-out-of-range` | the back screen's, the line screen's or the rotation parameters' table starts past a 4 Mbit VRAM |
| `scu-dsp-undefined` | an ALU operation, a load or jump condition or a command there is none of |
| `dma-bad-transfer` | an SCU DMA the engine refuses (DMA-illegal, or an indirect entry's hold), a DMAC address error |
| `rom-write` | a write to the boot ROM, or to EDSR, LOPR, COPR, MODR, TVSTAT, HCNT or VCNT |
| `sound-ram-overrun` | the 68000 or the SCSP's DSP addresses past the 512 KB |
| `cd-command-overlap` | a CD block command written before the one before it was answered |
| `cd-buffer-full` | HIRQ's BFUL rises |
| `unknown-command` | an SMPC or CD block command outside the emulated table |
| `cpu-halted-or-asleep` | an SH-2 halted, or asleep for the stuck wait's frames with no data access |
| `68k-dead` | the sound 68000 halted, or running past sound RAM |
| `pulse` | a VDP1 or VDP2 register written and put back within a frame |

Left out, each for what isn't known or isn't an event of one run:

- `vdp2-bad-pattern`: which cycle patterns the chip cannot serve is a set of timing rules this emulator does not
  model and nobody has measured; an alert would be a guess.
- #2's VRAM access out of the drawing window: neither #2 nor the manuals define an access that is not allowed (the
  chips make the CPU wait).
- `self-modifying-code`: it needs a mark on each cache line of whether the CPU fetched from it, on the fetch's path.
- `audio-underrun`: the host's audio device running dry, not the machine.
- `dsp-ring-overwrite`: exists apart (`--dsp-ring-notices`), logged once, with no stop.
- `divergence`: needs a reference run; `--frame-hashes` compares two.
- `orphan`: a property of the emulator's source.
- The planes', characters' and coefficients' addresses past VRAM, the zero or unaligned DMA count (both legal to the
  SCU) and a ROM cartridge's writes (none is emulated).

The native emulator has `stuck-wait` for the SH-2s as `chevoz_headless --alerts` (#8, `src/debug/event_watch.h`): one
instruction reading one address that gives the same value for 300 frames (`--alert-wait-frames`), in passes all alike
(the same registers at each read, the same accesses and the same values written between two). So a loop that counts, in
a register or in memory, walks an array or sees its value change is not one. 300 is past the longest wait of a device
measured on the console (the CD block's Auth Device, 268-283 fields). The event names the chip and the register, or
the memory. It also tells each undefined instruction of an SH-2 (`illegal-opcode`) and each write no device takes
(`unknown-mmio`), one for each PC and address, 32 at most. It doesn't stop the run. An alert is a line of the run's one
log (§10), from the emulator's source: stderr with `--log`, the window's Log panel, the MCP's `log` and `alerts`, and
Saturn Explorer's log section (which cuts a line at 95 bytes). A wait is not a fault by itself, and one is
left out as no fault: the slave SH-2 reading its own FRT's FTCSR (FFFFFE11) with ICF (bit 7) clear is waiting for
work, which the master gives by writing to the slave's input capture area; programs park the slave there on purpose.
The slave's interrupt mask changes nothing, and the whole loop is left out, whatever else it reads. The master's wait
on its own FTCSR (for the slave to finish) is told, and so is the slave's on anything else.
//? Not looked at: the 68000's and the SCU DSP's waits, and a loop on a stale cached line of an address another master
//? writes (the value compared is the memory's).

### 5.3 Not modeled (the emulator is the one missing something)

| alert | condition | from |
|---|---|---|
| `unknown-mmio` | an access to a register the emulator doesn't consume | `bus.mmioUnknown`, `diag/radar-onchip.mjs` |
| `unknown-command` | an SMPC or CD command outside the emulated table | `diag/smpc-commands.mjs`, `cd-commands.mjs` |
| `orphan` | a value the emulator computes and nobody reads | `orphans.mjs` |

These are not the program's fault: each one is a candidate issue for the emulator (the rule "when
something is missing, it becomes an issue").

## 6. Inspectable state

Read everything; write what is marked **W** (writes are logged, and a write breaks determinism
against a recorded run, which the emulator says).

| chip | state |
|---|---|
| **SH-2 (each)** | R0-R15, PC, PR, GBR, VBR, SR (T, S, Q, M, IMASK), MACH, MACL **W**; sleep, halt, pending interrupts with level and vector; the on-chip modules: DIVU, DMAC (two channels), FRT, WDT, SCI, BSC, interrupt controller, cache control and the instruction cache contents and tags; cycle count; PC history |
| **Memory** | work RAM high and low, the cartridge, backup RAM **W**; a memory map that names each region |
| **SCU** | registers, interrupt mask and status, the three DMA channels with their activation factors, timers 0 and 1; the DSP: program RAM, data RAM, registers, PC, flags **W** |
| **VDP1** | TVMR, FBCR, PTMR, EWDR, EWLR, EWRR, ENDR, EDSR, LOPR, COPR, MODR; VRAM **W**; both framebuffers (displayed and drawn); the command list decoded command by command, with the clipping and local coordinates in force at each one; commands and pixels drawn in the last frame |
| **VDP2** | every register, decoded (screen mode, each plane's configuration, priorities, color calculation, windows, line and back screens, rotation parameters, cycle patterns); VRAM and CRAM **W**; each plane rendered alone |
| **SMPC** | command and status registers, IREG and OREG, the real-time clock, the peripherals as last read |
| **SCSP and 68k** | the 32 slots with their parameters and envelope state, the DSP's program and memory, timers and interrupts, sound RAM **W**; the 68k's registers **W**, PC, SR |
| **CD block** | CR1-CR4, HIRQ and its mask, the drive state (position, phase, seek), the sector buffers, partitions and filters, the TOC, the last commands with their timing |
| **Cartridge** | its type, its registers; ours, its full state (#9) |

**Disassembly** of each processor around the PC, with symbols from the ELF and the PC-relative
literals already resolved (`diag/disassemble.mjs` does it today).

## 7. Dumps, screenshots and save states

- **A dump** is a folder: every memory region as a raw binary, every chip's state as JSON, the
  disassembly around each PC, the trace ring, the screenshot, and the alert or breakpoint that
  caused it. It loads back into the emulator's viewers.
- **Screenshots**: the composed frame, each VDP2 plane alone, the VDP1 framebuffer alone, with or
  without the visual controls applied.
- **Save states**: the whole machine, exact; they load on any of the three platforms and between
  builds of the same version.

## 8. Visual controls

None of them changes the emulated state: they act on how the frame is composed for the viewer.

- **Layers**: each VDP2 plane (NBG0-NBG3, RBG0, RBG1), the back and line screens, and the VDP1
  sprite layer, on or off.
- **VDP1**: textures off (**wireframe**: the edges of each command), Gouraud off, half-transparency
  and mesh off, a single command type only (sprites, polygons, lines), the clipping rectangles and the
  local origin drawn on top, each command highlighted when hovered in the list.
  Built in the window (#92): textures, Gouraud, mesh and half transparency, as view-only switches: the frame's
  list, as VRAM holds it, is drawn again without them for the screen and the chips are put back. The rest is not.
- **VDP2**: priorities shown as colors, color calculation off, windows drawn, the rotation's
  coefficient table shown.
- **Timing**: interlace off for viewing, VDP1 drawn in one go.

## 9. Trace

- A ring of the last N instructions of each processor, with registers before and after.
- A log of MMIO accesses, filterable by chip, register and frame, with the PC that made each one
  (`diag/address-trace.mjs`, `path-to-write.mjs`).
- Events on a timeline per frame: interrupts, DMAs, VDP1 draw start and end, swaps, CD and SMPC
  commands, at the scanline and cycle where they happen.

## 10. Faces

| face | what it uses |
|---|---|
| window | everything, with the panels |
| `--user` | run, pause, save states, screenshots |
| command line and `--script` | everything, as text commands |
| MCP (#7) | everything, plus filing what is missing as an issue |
| gdb remote (`--gdb`) | execution control, breakpoints and memory on the SH-2s, so any gdb client (VS Code included) debugs the C source |
| Saturn Explorer's live tap (`--se-live`, #34) | its panels on the running machine: VRAMs, CRAM, registers, work and sound RAM, the SH-2s, breakpoints, tracepoints, pokes and the pad |
| VS Code extension (cheviman/saturn-fullset#45) | the panels inside the editor |
| a model (#8) | the alerts' context, read only (below) |
| the real console, over the link | the subset the console can answer (memory, registers through a stub, breakpoints by trap) with the same calls |

### A model's notes on the alerts (`--annotate <url>`, #8)

Off unless the caller names a server: an OpenAI-style `/v1/chat/completions` on this machine (`http://127.x.y.z` or
`http://localhost`; any other host is refused, so no context leaves the PC). Each alert is sent from a thread of its
own with a time limit (`--annotate-timeout`, 120 s), so the frames never wait; the run's end waits that long at most.
The answer goes to the run's log, each line marked as the model's, and is given by the MCP's `alerts`. It is text: nothing
in it is run or obeyed. A server that is absent, slow or answers rubbish costs one line.

What is sent: the alert's line; for a stuck wait, what the register's bits say and which are 1 in the value read (SF, EDSR, TVSTAT,
HIRQ, FTCSR, CHCR) or, for memory, what can write it; both SH-2s' registers with the interrupt mask (a slave that is off is said to be), the
last PCs, the last 64 data accesses (address, register, value written; equal ones in a row counted) and the screen as a
PNG (`--annotate-no-image` leaves it out; a server that refuses it is asked again without).
**With a commercial game loaded, its screen, registers and data are in it.** The instructions around the PC are the
game's own code and are not sent unless `--annotate-code` says so (with a game, only to a model on this PC, and nothing
of it goes into the repository). The emulator's own log never has them.

### The MCP's tools (`chevoz_headless --mcp`)

- **`alerts`** (#8) lists the alerts since the power-on, each with a model's note when one was asked. The server is
  started with `--alerts` or `--annotate <url>`; a client can't set the address. A breakpoint's stop is one too.
- **`read_memory` gives what a program's read gives** at that point, registers computed at the read included, and
  leaves the machine as it was: what such a read would consume or clear stays (#166). The SH-2s' cache arrays and
  on-chip modules are each CPU's own, chosen by `cpu`. A register with no read free of effects is refused with the
  reason.
- **`vram_map` says who wrote each region** (#321) when `load` asked for it (`record_writes`, off by default): the
  master, the slave, the 68000 or an SCU DMA level, with the program's function (or the PC), and `sound-ram` lists the
  runs each wrote. It only observes. Not recorded: what the SCSP's DSP writes in its ring.
- **`cd_drive` gives the CD block's drive** (#320, `debug::cdDrive`), of either model: status, the FAD the pickup is
  at, whether that is audio, and the last Play command's range. The board's response registers and drive are read
  without marking CR4 read. `load`'s `cdblock_firmware` runs the block on its SH-1 board with that 64 KB image.
- **`sound_slots` gives the SCSP's 32 slots as the chip runs them** (#319, `debug::soundSlots`): the envelope's segment
  and level and the sample each plays, which no register holds, beside the registers. Reading changes nothing.
- **`load` takes a program just built** besides a disc (#165): an ELF, or a bare binary with its `address`. It is put
  on a disc of its own (the SDK's `<name>.cd` beside it with its 1st-read file replaced, or an IP.BIN and the
  program), and the BIOS boots it as any disc: nothing of the boot is skipped.
- **`load` with `dsp_ring_notices`** (#328) watches the SCSP's DSP write its ring over the program's sound RAM. What it
  finds is in every answer that gives the status, as `dsp_ring_notices`: `frame`, `address`, `ring_start` and `ring_end`
  in sound RAM's own addresses, `writer` (`master`, `slave`, `m68k`, `scu-dma`, `scu-dsp`), and the writer's `pc` or,
  for the SCU's DMA, its `level`. It lasts until the next `load`. After a state loaded or a step back the notices given stay, none is given twice,
  and what was written before that point is not known.
- **`log` gives the run's one log** (#92, `debug/log_stream.h`): each SH-2's SCI lines, what a program prints
  (cheviman/saturn-fullset#26), as `sci master f=N: text`, with the emulator's own lines in the window; each with its
  number, frame, level and source, oldest first, the last 2000. `after` reads on from a number, `source` keeps one.
  The same lines are in the window's "Log" panel and file, in Saturn Explorer's log block, and on
  `chevoz_headless --log`'s stderr.
- **The files a client names are inside one folder** (#357), the client being an agent that may have read text that
  isn't the user's: the current folder when it holds a `CMakeLists.txt`, or `--files <folder>`, else no file is taken.
  A path is relative to that folder or absolute under it; refused are `..`, a link on the way or at the end (on
  Windows any reparse point), network and device paths, file streams, device names and names ending in a dot or a
  space, the same on every system (`janus run --mcp --port`'s rule, cheviman/saturn-fullset#900). It holds for `load`'s
  `bios`, `disc`, `cdblock_firmware` and `ip`, every `elf`, and the `file` of `screenshot`, `save_state`, `load_state`
  and `heaps`; what is written is a new file, created exclusively. The server's own options (`--bios`, `--proposals`,
  `--gh`) are the user's. The same rule holds for what `load` opens because of a path, asked just before each
  open: a cue's `FILE`s, the image or cue a folder or a loose image leads to, a disc folder with everything in it, and
  a program's `<name>.cd`, `<name>.ip/IP.BIN` and `IP.BIN` beside it. A link made between the check and the open is
  still followed.
- **The window serves the same tools** (#92): `chevoz --mcp`, on the machine the player is playing
  (`app/mcp_window.h`, `debug::Session` hosted on the window's core thread). Its differences from the headless:
  `load` takes `disc` alone and starts it as the player does, paused (the BIOS, cartridge and region are the
  window's settings); runs and steps make the window's frames, with its pads until `input` sets a port; no history,
  so no `step_back` or `run_back_to_write`; past the audio lead a run's sound isn't kept. The window closes when
  stdin does.
  `alerts` is the window's own: `chevoz --alerts` or `--annotate <url>` (§5, §10) watches every game the window
  runs from its first frame, with a debugger attached for that, client or none; without them nothing is attached
  and nothing is added to a frame. Closing the window waits for the notes still due.
- **`disassemble` and `trace` give an SH-2's code** (#92, `debug/sh2_disasm.h`, decoding by the table the core
  dispatches on): each line its `address`, `word` and `text` in GNU as's syntax, with `note` (the value a PC-relative
  load reads, the function a branch goes to) and `function` when there is an ELF. `disassemble` starts six
  instructions before the PC unless `address` says where; `trace` is the last 16 PCs, oldest first. In the window's
  server the ELF is checked against the BIOS and the disc's 1st-read file.
- **A writer in `vram_map` is named as the source names it** (#321): the functions the compiler inlined at the
  writing instruction, innermost first, then the symbol's (`_sprites_set in _main`); and `from` the caller, where the
  SH-2's PR says the function returns to, when that is another function (`_memcpy from _ponesound_load_driver in
  _main`). A function that has called another since has no caller to tell. With no ELF, the address alone.
- **`propose_issue` writes what is missing** (#7): a title, a milestone, what was needed, where it came up and its
  Done when, in a new folder with the evidence of the moment (both SH-2s' registers and last PCs, a screenshot, the
  memory ranges asked for). With `file`, and only in a server started with `--gh <full path of gh> --gh-repo <owner/name>`,
  it files it with GitHub's CLI; gh attaches no files, so the body carries the text evidence and the folder keeps the
  binaries.
- **`step` runs one instruction of a processor or one line** besides a frame (#164): `what` is `frame`, `line`,
  `master`, `slave`, `m68k` or `scu-dsp`. A stop inside a frame (a step, a breakpoint, a watchpoint) holds the frame
  there: every tool reads the machine at that point, and the next `run` or `step` goes on from it. `status` gives the
  last stop. `save_state` and `screenshot` are refused inside a held frame; `run 1` ends it.
- **`add_breakpoint`, `add_watchpoint`, `remove_point`, `list_points`** (#164): an execution breakpoint per processor;
  a watchpoint on an SH-2's data accesses (read, write or both) over an address range, on either SH-2 or both. An
  SH-2's cached and cache-through addresses are one. Each counts the times it was reached, and with `nth` stops from
  the nth on. Set and never hit, they change nothing in the run.
- **`registers` and `write_register` serve the 68000 and the SCU DSP too** (#164), each in a fixed order
  (`debug::registerLayout`): gdb's for the SH-2 and the 68000.
- **`input`** sets a controller on an SMPC port, now or before a given frame (#164); **`save_state` and `load_state`**
  are the window's save states, in files (#164); `save_state` writes only a new file ending in `.state`, as
  `screenshot` writes only a new `.png`.
- **`step_back`** goes back one frame (to the start of the frame held, or of the frame before) or undoes one
  processor's last instruction, standing where a step that ran it started (#6). **`history`** sets the states it
  needs: one every `interval` frames at a frame's start, `keep` of them, deflated; the server starts with 60 and 32.
  The machine is never run backwards: the nearest state at or before the point is loaded and the frames run forward
  to it, with the scheduled inputs; each processor's instructions are counted from its frame's start in every run
  that can stop, which is how a point inside a frame is found again. A write, an input set now or a state loaded
  begins the history again. **`run`** with `hashes` gives each frame's picture hash (`--frame-hashes`' number) and the
  whole state's.
- **`heaps`** (#263) reads the program's heaps from outside it, by its ELF's symbols and Janus's `mm/mm_layout.h`:
  per heap (high and low work RAM, the RAM cartridge) the used and free bytes, the largest free block and the block
  counts, and each block in use with the function that asked for it (seen at the allocator's entry and return, from
  the first call on). With `video`, the bytes of VDP1 VRAM, VDP2 VRAM and colour RAM the chips read, and of sound RAM written since the write record began (`soundRam`; the record only observes). `file` writes
  the record as JSON. The headless's `--heaps` writes the same record for a run.
- **The window's "Heaps" panel** (development layer, #263) graphs the same figures frame by frame and lists the blocks
  by the function that asked. Open, a reader on the core's thread gathers every frame (the video memories only with
  its box, which slows the game); closed, nothing is read.

### The gdb stub (`chevoz_headless --gdb <port>`, cheviman/saturn-fullset#688)

- **The program is loaded and held before its first frame**; it runs when gdb says `continue`. Only 127.0.0.1 listens
  unless `--host` names another address: whoever connects reads and writes the machine. One client; `kill` or
  `detach` ends the process.
- **The two SH-2s are threads 1 (master) and 2 (slave)**; a stop names the one that stopped. The other SH-2 runs while
  one steps: both are one machine's, so gdb's scheduler-locking means nothing here. `info threads` says "off" for a
  slave SSHON hasn't started.
- **Registers in sh-tdep's order** (R0-R15, PC, PR, GBR, VBR, MACH, MACL, SR); the target description names the
  architecture `sh2`, so gdb doesn't take the ELF's generic `sh`. Memory through `read_memory`'s reads, which change
  nothing, of the thread's SH-2.
- **`Z0` and `Z1` are one breakpoint**, on both SH-2s (the core compares the PC, it writes nothing into memory, so ROM
  breaks as RAM does); `Z2`-`Z4` a watchpoint on both SH-2s' data accesses, reported with the address gdb set.
- **Ctrl-C** stops a `continue` between two frames. `monitor frame`, `monitor run-to <frame>` (gdb isn't told the
  machine ran: `maint flush register-cache` after it) and `monitor hash` (the frame's PNG and the state, FNV-1a)
  are for tests and launch configurations; a long `run-to` sends its progress as console output, which keeps gdb
  waiting past its `remotetimeout`.

### Saturn Explorer's live tap (`chevoz_headless --se-live [endpoint]`, #34)

- **Saturn Explorer's released client attaches unchanged**: the tap speaks its live protocol, version 25 (its release
  v1.4, `SeLiveProtocol.h`), on the endpoint it opens by default (`\\.\pipe\SaturnExplorer` on Windows,
  `/tmp/saturn_explorer.sock` elsewhere) or another one named. One client at a time; the pipe refuses remote clients, and
  the pipe (its DACL) and the socket (0600) are the user's alone, since whoever connects writes the machine. `--paused` holds the machine before its
  first frame until the client says RUN or STP; frames go at the machine's rate unless `--max-speed`.
- **Every snapshot is read through `readMemory` and `readRegisters`**, so a run with a client polling gives the frames
  of the run without it. Where the protocol carries a Yabause layout (its 288-byte VDP2 struct, CRAM and work RAM in
  host order), the tap builds it from the hardware-order reads; the core stays at the hardware level.
- **Served:** pause, run, frame steps, instruction steps of the halted SH-2, execution breakpoints on both SH-2s, data
  watchpoints, tracepoints with their repeat policy, pokes through `writeMemory` (what section 6 marks W), the pad on
  either port, the log block, the SCSP's 32 voices (#319), the CD drive's position, play range and status (#320).
  **Left out, as empty blocks:** the shadow call stack, the host keyboard map, the rewind stream and save slots (LST and ELS answer failed).
  `src/debug/se_live.h` lists them.

## 11. htmlsaturn's hooks the port keeps

PC history per SH-2 (`histPc`), the halt and sleep flags, idle-loop detection, the interrupt queue
with levels, the VDP1 counters (commands and pixels per frame, plot, erase and swap of the last
frame), the MMIO radar (`bus.mmioUnknown`), the frame log, and every `diag/` probe as a built-in query.
The idle-loop skipping is a speed technique, not a debugging one: the port keeps it only if the hash
stays identical.
