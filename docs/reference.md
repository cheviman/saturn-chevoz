# chevoz: the reference

How each chip stands and what checked it, every option of the programs, the tests, and the debugging server. The
[README](../README.md) is the short version. The commands are run from the repository's folder.

## State

| chip | state | checked by |
|---|---|---|
| SH-2 (interpreter, on-chip modules, cache) | ported line for line from `sh2.js`, its instructions one handler each (`sh2-ops.def`, `sh2-ops.h`), which `recomp/`'s translated code calls too (cheviman/saturn-recomp#4); the SCI's transmitter follows the SH7604 manual where `sh2.js` doesn't: the next character starts where the last one ended, and the idle skip stops before an end (#31), and it asks for its TXI and TEI interrupts at the cycle of their event (#138); a program's errors take their exception as the manual's section 4 says, where `sh2.js` reads through and halts: address errors vectors 9 (CPU) and 10 (DMAC), undefined code vectors 4 and 6 (#16); the user break controller, which `sh2.js` doesn't have, is the manual's section 6: both channels on the CPU's fetches and data accesses and the DMAC's cycles, the break at level 15, vector 12 (#67); what the bus holds a CPU for each access that reaches it, from the console's figures: each area's reads and writes, a write's buffer, an uncached fetch, a cache miss's fill, the slave's bus request and the other SH-2's share of the bus (#23); the cache holds data as well as instructions, as the manual's section 8 says: each CPU's own, write-through, with the pseudo-LRU, OD, ID, TW, the purge and address arrays, and a CCR write that lands one instruction late as on the console (#22); VDP2 VRAM with the display on waits for a CPU timing of its bank's cycle pattern or for a blanking, its writes through the VDP2's buffer (#76); a sequential longword fetch from the cache three instructions after a data access through it, or a write, waits a cycle, as the console's cache_timing run gives it (#75) | the oracle: **6,770 / 6,770**; the differential against the JS on every opcode: **215,072 / 215,072**; the SCI against the manual's bit-rate formula and its interrupt rules: `tests/sh2/sci.cpp` (#31, #138); the exceptions against the manual, and the 65,536 codes against its instruction codes: `tests/sh2/exceptions.cpp` (#16); the user break controller against the examples of the manual's 6.3.6: `tests/sh2/ubc.cpp` (#67); the bus's waits against the console's: `sdk/tests/bus_timing.py` (#23); the cache against the manual's section 8 and the console's sh2_cache run: `tests/sh2/cache.cpp` (#22); a cached access's cost at different spacings against the console's: `sdk/tests/cache_timing.py` (#75) |
| 68000 (EstyJS core) | ported from htmlsaturn's EstyJS | the differential against the JS on every opcode: **262,144 / 262,144** on Windows and Linux, with the JS's two faults against the 68000 mended in the generator's copy (#73) |
| bus, scheduler, SCU, VDP1, VDP2, SCSP, CD block, cartridge | ported from htmlsaturn | the whole machine against htmlsaturn (BIOS 1.00a (U)): SH-2 PCs and cycles, WRAM, VDP1 and VDP2 VRAM, sound RAM and the SCSP's output identical every frame, Sonic 3D Blast for 1200 frames and Sega Rally to frame 863: at 864 the BIOS sends on the SCI, which the native times by the manual and htmlsaturn doesn't (#29, #21, #31; `docs/decisions.md`) |
| disc folder (#15) | the SDK's `<name>.cd` (A.BIN, the root's files and its IP.BIN) boots with no image step: `chevoz_headless` builds in memory the image satdisc would write from it, with satdisc's own builder (`tools/disc/satdisc_iso.c`, MIT), and the CD block reads it sector by sector as any image; dated `SOURCE_DATE_EPOCH` or a fixed date; `--full-names` gives its primary volume full ISO 9660 names, for a disc built with `ISO9660_FULL_NAMES` (cheviman/saturn-fullset#248), which the folder doesn't say | the image and every sector the reader serves against satdisc's `.iso` of the same folder and date, in Level 1 and in full names, with a day later and the other names as the controls: `tests/cd/disc_folder.py` |
| VDP2 character cells (NBG0 and RBG0; 8x8 and 16x16; no flip, H, V, HV) | ported from htmlsaturn | the frame against htmlsaturn's, pixel by pixel: **16 / 16** scenes (#11) |
| VDP2 rotation planes: the parameter table read on every line with RPRCTL, screen-over 1, the line colour from the coefficient | the VDP2 manual where htmlsaturn freezes the table at the frame's end, draws screen-over 1 as 0 and has no coefficient line colour (#26; `docs/decisions.md`) | the manual's rules: `tests/vdp2/rotation.cpp`, **7 / 7** scenes, three of them fail on the build before |
| VDP2 sprite window, color offset, normal window end (#27) | follows ST-058-R2 where `vdp2.js` doesn't: the sprite window from the VDP1 bank's MSB, the color offset after color calculation with the top image's bits, a WPEYx of 1FCH-1FFH in interlaced hi-res invalid | frames worked out by hand from the manual: `tests/vdp2/window_offset.cpp`, **20 / 20** (11 fail before #27) |
| SCU DSP DMAs (DMA01-08; A-Bus and WRAM-H; address steps 1 and 2) | ported from htmlsaturn, but where the SCU manual and bulletin say otherwise: the data RAM to bus step (#197) and a work RAM-H read at add 1, one long word a step (#213) | the bus accesses, Data RAM and registers against htmlsaturn's: **25 / 25** programs compared, 8 left out (#10); the manual's rules: `tests/scu/dma_step.cpp` and `dma_read.cpp` |
| SCU DMA levels 0-2: their time | a transfer ends, and raises its end interrupt, when it has made its writes, one a cycle (the best case; the SCU manual p. 43, Figure 2.1 p. 16), and a level started while another runs waits on standby (p. 47; the SCU bulletin, item 22) (#128) | `tests/scu/dma_timing.cpp` against those pages |

## The libretro core

The build also makes `chevoz_libretro.dll`, `.so` or `.dylib` with `chevoz_libretro.info` beside it (#93,
`CHEVOZ_LIBRETRO`, on by default): the same machine for RetroArch and the frontends built on libretro. Copy a 512 KB
Saturn BIOS, under any name, into the frontend's system folder; the core takes the one for the disc's area, and without
one saturn-bios, which starts discs of every area. It loads
`.cue`, `.iso`, `.bin`, `.img`, `.chd` and `.m3u` (multi-disc, changed with the frontend's disk control), with two
digital pads (RetroPad B, A, R, Y, X, L, L2, R2 are the Saturn's A, B, C, X, Y, Z, L, R), save states, the backup
memory in the frontend's saves and, for a backup cartridge, in `<content>.cart.bkr` beside it. Core options: region,
cartridge and BIOS. No MCP, gdb or other sockets. ctest `libretro_core` drives it with a host of its own.

In RetroArch the core goes in its `cores` folder and `chevoz_libretro.info` in its `info` folder. Copy both: with no
`.info`, RetroArch 1.22.2 itself closes when it is asked for its status over the network. Checked with that release on
Windows, Linux and macOS (#93).

## Building and testing

The same three commands on every platform:

```
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build
```

On Windows, from a Visual Studio developer prompt (Build Tools are enough), using the CMake that
comes with Visual Studio: an MSYS2 CMake can't drive MSVC.

A clone needs nothing beside it but its submodules (`git clone --recursive`): the files it takes from
saturn-fullset are in `third_party/saturn-fullset`, byte for byte, and `py tools/fullset_copies.py check|update
<saturn-fullset tree>` compares them with a saturn-fullset tree or takes them again from one (#300). Inside
saturn-fullset, as its `emu/`, the ctest `fullset_copies` fails while they differ.

The package of the window given to people is one command, built with profile-guided optimisation from training runs
on your discs (#374); the folder and its `.zip` come out in `build-package/package`, with `FILES.txt` (size and
SHA-256 of each file), and no disc or BIOS in them. On Windows the MSVC runtime is inside the program, so it needs no
redistributable. A window that can't start says why in a message box and in `logs/chevoz.log`.

```
py tools/window_package.py --bios <bios> --train <disc> [--train <disc>...]
```

The differential cases are generated, not stored (48 MB), and so are the VDP2 scenes with
htmlsaturn's frames (7.5 MB) and the SCU DSP programs with what htmlsaturn left (120 KB):

```
node tests/sh2/export-differential.mjs <path to htmlsaturn> build/sh2-differential.txt
node tests/vdp2/export-cells.mjs <path to htmlsaturn> build/vdp2-cells.txt
node tests/scu/export-dma.mjs <path to htmlsaturn> build/scu-dsp-dma.txt
```

Configure again after generating them, and `ctest` picks them up.

The whole machine is compared with htmlsaturn frame by frame: `chevoz_headless --trace` and
`tests/compare/trace.mjs` print the same fields per frame, which must be identical up to `au=`, where the JS
line ends: `an=` the SCSP's stereo samples of the frame and `au=` their hash, the mix of htmlsaturn's
`diag/audio-hash.mjs` (#21). The native line then gives `cr=`, color RAM's hash, and `r2=`, the hash of
VDP2's 0x200 register bytes, the blocks `--dump` writes as `cram.bin` and `vdp2-regs.bin` (#95), so each of
the image's memories has a hash every frame. `--trace <frame>` writes the hashed blocks at that frame as
`<field>_cpp_<frame>.bin`. `--audio <file.wav>` writes that output as a 32-bit float
stereo WAV at 44,100 Hz, and `tests/compare/audio_hash.py` reads it back as `audio-hash.mjs` hashes the
same run (`--silence` gives its first audible sample):

```
build/chevoz_headless <disc> 1200 <bios> --trace --audio rally.wav > native.txt
node tests/compare/trace.mjs <path to htmlsaturn> <disc> 1200 <bios> > js.txt
py tests/compare/audio_hash.py rally.wav rally 1200
```

`--scsp-keys <file>` writes every key on and key off the SCSP's slots take (#61), one text line each:
`<frame> <sample> <on|off> <slot>` and the slot's 16 register words as they were written, four hex digits each,
`sample` being the index in `--audio`'s WAV of the first sample after it. A key on while the slot is on, or a key off
while it is released, is ignored by the chip and writes nothing. A `set` line is a write of a sounding slot's pitch,
level or place (cheviman/saturn-fullset#203): keyed on, or released until its release ends (cheviman/saturn-fullset#208), which an `end` line marks. The sequence
test of the sound driver (cheviman/saturn-fullset#107) checks every note against it.

`--dsp-ring-notices` says on stderr when the SCSP's DSP writes its ring buffer over sound RAM that a CPU or the SCU's
DMA wrote since the DSP's program (MPRO) or its RBP and RBL were set (#328), once for each program and ring, in a line like this one:

```
HEADLESS: frame 12: the SCSP's DSP wrote its ring buffer over sound RAM 0x3F2A4, written by the master SH-2 at PC 0x06004012 (ring 0x30000-0x3FFFF)
```

The boot ROM leaves the DSP a program whose ring is 0x30000 to 0x3FFFF, and SNDOFF stops the 68000 and not the DSP: a
program that loads its samples there loses them unless it clears MPRO first. The addresses are sound RAM's own, from 0;
an SH-2's PC is the instruction that wrote or that started its DMAC. The run's last line says how many there were. It
changes nothing in the machine, and without it neither the DSP nor the writes to sound RAM do anything more
(`src/scsp/ring_watch.h`; `ctest`'s `machine_dsp_ring_watch`). A driver that sets its program first and clears the ring
after gets one too: a 0 written is a byte written. The native emulator only.

The console's settings go in through the SMPC's SMEM, the 4 bytes of battery-backed memory the BIOS keeps
the language and the rest in (#33): `--smem <8 hex digits>` gives them at power-on, SMEM1 first as INTBACK
returns them, and `--smem-file <file>` is the battery, read at power-on (a missing file is 0) and written
with SMEM as the run left it after the last frame, so what SETSMEM wrote reaches the next run. Without
either, SMEM is 0, a console with no battery. `sdk/tests/smem_intback.py` checks both on a disc that reads
SMEM through INTBACK and writes it with SETSMEM:

```
py ../sdk/tests/smem_intback.py <repository's build of the sdk>
```

The backup memories go in and out as images (#32): `--cart backup-4m|backup-8m|backup-16m|backup-32m`
puts that cartridge in the slot, `--backup <file>` and `--cart-backup <file>` load the internal and the
cartridge's memory at power-on when the file exists and write them back after the last frame,
`--unformatted` starts both as nothing has formatted them, and `--dump` adds `backup.bin` and
`cart-backup.bin`. `tests/compare/backup_images.py` runs two Daytona USA discs that save by themselves,
loads what run 1 wrote in run 2, and checks the controls against images it computes:

```
py tests/compare/backup_images.py build/chevoz_headless <bios> <roms dir> <work dir>
```

`--cart ar` puts the Action Replay in the slot, and `--cart-flash <file>` loads its 256 KB of flash from the
image at power-on when the file exists, the even byte chip 0, and writes it back when a program cycle changed it
(#316). The byte order against a cartridge's dump is not checked.

`--cart ram-4m-saroo` puts the 4 MB RAM cartridge as a SAROO serves it (#228): `ram-4m`, with the FPGA's line of
8 bytes and its SDRAM's refresh, so that with the SCU's external wait of CS0 off (ASR0, A0EWT) a few reads take the
word the cartridge gave before. How it is timed, and what of it is chosen and not known: `src/cart/saroo_ram.h`.

`--backup-keep` loads those three images and never writes them, so a check that starts from a given memory starts
from it every time (#358). Without it, a run that changes an image says so on stderr.

`--comms-link <port>` puts a PC program on the Action Replay's Comms Link (#317): the run listens on TCP
127.0.0.1 (port 0: the system picks one, said on stderr) and waits for it to connect. Each byte the program sends is
one the PC writes to the card, given at INPUT once the Saturn has answered the one before; each byte the Saturn writes
to OUTPUT is sent to the program.

`--cart netlink` puts the NetLink modem in the slot (#355): a 16550 UART at 0x25895001 that the SMPC's command 0x0A
powers, with a modem behind it that takes Hayes AT commands. `--modem-line <port>` is its phone line: whatever number
is dialled is answered by the PC program listening on TCP 127.0.0.1:<port>, and the call's bytes are that
connection's. `--modem-rate <bit/s>` (28800) and `--modem-lag <ms>` (0, each way) set the line, a byte taking 10 bit
times. `--modem-call <port>` (0: the system picks one, said on stderr) is a call that comes in (#364): the PC program
that connects to 127.0.0.1:<port> is the caller, which the run waits for before it starts. The modem says RING and
raises RI for 2 s of every 6 while the connection stays open, answers on `ATA` or at S0's count, and the call's bytes
are that connection's, what the caller sent while it rang first. The caller closing the connection is its hang up;
when it does is the host's time. Without `--modem-line` and `--modem-call` there is no line (NO DIALTONE). The registers, the power command and the AT table come
from third parties' open code, named in `src/cart/netlink.h`; Sega publishes no manual, and none of it is measured
here on a console. A save state taken in a call, loaded with no line, gives NO CARRIER.

The window and `--frame-hashes` compose each frame on a thread apart from the core (#162, `src/vdp2_worker`): the
thread gets a copy of what the composition reads at the frame's end, so the frames, the trace and the save state are
the ones of composing in line, which `chevoz_headless --compose-inline` still does, for measuring the thread.

`chevoz` powers the machine on again in the same process for each disc (#130). Run without a window it takes several
discs, each `--disc` with its own `--frame-hashes`, and `--end-state <file>` writes one line a disc: its last frame's
`--trace` fields from `f=` to `rt=` (both CPUs, the memories' hashes, the clock). `tests/compare/power_on_again.py`
runs the discs in turn and the first one again, all in one process, and compares each one's hashes and end state
with its run in a fresh `chevoz_headless`, itself run twice as the control. `ctest`'s `machine_power_on_again_ab`
and `_ba` check the same without a disc or a BIOS, on two SH-2 programs written in the test:

```
py tests/compare/power_on_again.py --chevoz build/chevoz --headless build/chevoz_headless --bios <bios> --frames 1200 --out <work dir> <disc> <disc> <disc>
```

`--sci-out <file>` writes each character the SH-2s' SCI shifts out, one line `<frame> <master|slave> <cycle>
<byte>`: the cycle on that CPU's counter (`mc=`/`sc=` above) at which its last stop bit ended, the byte in hex
(#31). `sdk/tests/sci_out.py` checks it with a disc that sends a known text at two bit rates. The native
emulator only: htmlsaturn stays as it is.

`--sci-until <line>`, with `--sci-out`, stops the run at the end of the frame in which either SH-2's SCI first sends
that line whole: the characters up to a `\n`, a `\r` before it being part of the end, each CPU's line apart from the
other's (cheviman/saturn-fullset#621). Nothing in the machine changes: it is the same run cut sooner, every character of that frame in the
file, and `<frames>` is only the cap. A `HEADLESS: --sci-until:` line on stderr (where `--sci-out` sends the run's
log) says which ended the run, the line, with its frame, or the cap. A run that reaches the cap exits as one without
the option does, so the test that reads the file judges the line that never came. The SDK's checks that
read nothing but that file pass their program's last line (`sdk/tests/sci_project.py`'s `until_args`);
`sdk/tests/sci_until.py` checks the option on the SCI disc, `ctest`'s `headless_sci_until` the line's rule.

A last line that isn't one exact text is still a wait (#257). `--sci-until-prefix <start>` waits for a line that
begins with that text, for a program whose last line ends on the values it measured. `--sci-until-then <line>` is
the line that must come right after the last wait's, on the same CPU, for a last line the program also sends before
its end (Unity's summary and then its `OK`, where each case may print `OK` too). Each `--sci-until` or
`--sci-until-prefix` is a wait of its own, and the run stops at the end of the frame in which every wait has come:
a program whose CPUs race to their ends gives each CPU's last line. A line completes one wait at most, so a wait
given twice (both CPUs end on the same line) needs that line twice. With more than one wait, or a start, the log
says each wait's frame and then which ended the run.

The SH-2s' SCI receives too (#348), by section 13 of the SH7604 manual: RDRF, ORER, FER and PER with RXI and ERI,
each character at the rate SMR and BRR give. Nothing is received unless something is put on the line, by one of:

- `--sci-in <file>`: the bytes and when each comes, in `--sci-out`'s lines, `<frame> <master|slave> <cycle> <byte>`:
  the cycle on that CPU's counter at which the character's last stop bit ends, and the frame that cycle falls in, or
  any earlier one (a line is looked at from the frame before its own, and it is the cycle that says when it comes; a
  CPU's reset takes no line of an earlier frame back). A character is sent as the receiver is set up
  to take it; `bit=<cycles>`, `format=<7|8><N|E|O><1|2>`, `mpb=1` and `stop=0` after the byte send it otherwise,
  for a test of the errors. A run repeats exactly.
- `--sci-port master:<port>[,slave:<port>]`, in the headless and the window: a TCP port on 127.0.0.1 per SH-2, raw
  bytes both ways (0: the system picks one, said on stderr as `SCI: master listening on 127.0.0.1:<port>`). The
  machine never waits for the PC program: a byte it sends goes on the line when the line is free, at the receiver's
  own format, and is lost if the receiver is off; a byte of TxD reaches it at the frame's end. With no client, or
  once it has gone, the run is the one without the option, and another client may come.
- `--sci-link listen:<port>` in one `chevoz_headless` and `--sci-link connect:<port>` in another joins them, each
  SH-2's TxD to the other's same SH-2's RxD. They run in step a scanline at a time, each waiting for the other, and
  a character arrives one line after it was sent, so a run repeats exactly. What a shorter time than a line decides
  can't be shown: an answer to a character within its line, or two lines driven against each other. The clocked
  synchronous mode isn't joined, SCK not being carried, and which mode the console's link cable uses isn't known
  here; nor which SH-2's SCI reaches the rear connector.

The clocked synchronous mode receives from `--sci-in`: with the external clock at the sender's bit time, with the
internal one at BRR's, each bit read mid way. The clock a receive-only SCI puts on SCK isn't modeled.

A DMAC channel with AR = 0 and DRCR at RXI or TXI moves one byte a request, from RDR or to TDR (#352; 9.2.6, 9.3 and
13.4), when RIE or TIE is set: the transfer clears RDRF or TDRE, and the CPU doesn't take that interrupt. The DMAC's
own bus cycles and latency aren't modeled, as for its other transfers.

`ctest`'s `sh2_sci_rx` checks the receiver and those requests against the manual; `headless_sci_echo`,
`headless_sci_port`, `headless_sci_link` and `headless_sci_dma` (registered when the toolchain has gcc) run a program
of our own.

`--mednafen-debug <file>` writes every byte the SH-2s write to CS0's 0x02100001 (0x22100001 cache-through), raw
and in order: the text libjanus's `DBGIO_DEV_MEDNAFEN_DEBUG` device and libyaul-examples' gamemath send there a
byte at a time (#62). Only byte writes at that address; the write still goes to the A-bus, so the program sees the
same machine with or without the option (`docs/decisions.md`). The native emulator only.

`--vdp2-reads <file>` writes, after every frame, each screen the VDP2's cycle pattern registers or ZMCTL leave
without the VRAM reads it needs, one line `<frame> <screen> <read> <drawn|left-out> <detail>` (#25). A screen
short of reads is left out of the frame (`docs/decisions.md` says why); `tests/vdp2/cycles.cpp` checks the rules
against ST-058-R2's tables. The native emulator only.

`--counts <file>` writes, after every frame, two lines `<frame> <master|slave> <instructions> <cycles> <fetch-misses>
<uncached-fetches> <idle> <exceptions>` (#292), and `--profile <frame>:<file>` the cycles each SH-2 spent at each PC
in that frame, one line `<master|slave> <pc> <instructions> <cycles> <fetch-misses> <idle> <exceptions>` (#229); the
frame is `--frame-hashes`'s number. Both come from one set of counters (`src/sh2/sh2_counters.h` says where each cycle
goes: an instruction's states, its fetch, its misses and the bus's waits at the instruction they hold, a delay slot at
its own address, the cycles no instruction runs in as idle); a CPU's cycles at all its PCs add up to its counter's
(`mc=`/`sc=`) in the frame. `tools/profile_symbols.py <profile> <program.elf> --nm <nm>` sums a profile by the ELF's
symbols. The counters observe: every frame's `--trace` line and hash is the same with them and without them.
`ctest`'s `sh2_counts` checks them on loops whose states the SH7604 manual's tables give, a loop one NOP longer as the
control, and a loop whose fetches miss by construction; saturn-fullset's `sdk/tests/cpu_profile.py` on a disc. The
native emulator only.

The SCU DSP (cheviman/saturn-fullset#49): `--dump <dir>` also writes its state after the last frame, `scu-dsp.json` (the registers and
flags), `scu-dsp-program.bin`, `scu-dsp-data.bin` and `scu-dsp.txt`, its program as `satdsp` disassembles it.
`--scu-dsp-trace <file>` writes a line for each command it executes (`--scu-dsp-trace-max <lines>` of them, 100,000
unless it says otherwise), and `--scu-dsp-break <pc>[:<word>]` the same four files each time it reaches an address,
for the first 16, into `--dump`'s folder; `--scu-dsp-from <frame>` starts both at a frame. The BIOS runs a DSP program
of its own while it boots, so a breakpoint usually names the command's word too. Watching it changes nothing
(`tests/scu/step_hook.cpp`); `scu_dsp_out.h` has the formats. The native emulator only.

## The debugging core and MCP (#7)

`src/debug/debugger.h` is the debugging contract as calls: load, run, pause, resume, memory, the screenshot; and
(#164) a step of one instruction of either SH-2, the 68000 or the SCU DSP or of one line, breakpoints and
watchpoints, every processor's registers read and written in a fixed order (gdb's for the SH-2 and the 68000), input
and save states. `chevoz_headless --mcp` serves them as MCP tools over stdio (`load`, `status`, `run`, `step`,
`resume`, `pause`, `memory_map`, `read_memory`, `write_memory`, `registers`, `write_register`, `add_breakpoint`,
`add_watchpoint`, `remove_point`, `list_points`, `input`, `save_state`, `load_state`, `screenshot`; and (#6)
`step_back`, `history` and `run`'s frame hashes). A stop inside a frame holds it there, and the next run goes on from
it. A step back, of a frame or of one processor's instruction, loads the nearest of the states kept every 60 frames and
runs forward to the point (`tests/debug/rewind.py` measures it). Reading, shooting, stepping and breakpoints that never hit
change nothing (`docs/decisions.md`). `screenshot` writes only a new `.png`, and `load` takes only a 512 KB BIOS.
`load` with `dsp_ring_notices` true gives `--dsp-ring-notices`' in every answer that has the status (#328).
Every file a call names (`load`'s `bios`, `disc`, `cdblock_firmware` and `ip`, any `elf`, the `file` of `screenshot`,
`save_state`, `load_state` and `heaps`) is inside one folder (#357): the current one when it holds a `CMakeLists.txt`, or
`--files <folder>`; with neither, a call takes no file. `--bios` and the other options are yours and go anywhere.
To use it from Claude Code, with the paths of your build and BIOS (started in your project's folder, or with
`--files`):

```
claude mcp add chevoz -- <path to chevoz_headless> --mcp --bios <bios file>
```

`tests/debug/mcp.py` drives it as a client does, with its own boot ROM; `--bios <file> --disc <path> --frames <n>`
runs the same checks on a game.

`chevoz_headless --gdb <port> --bios <file> [--disc <disc, folder or ELF>]` serves gdb's remote protocol on that TCP
port of 127.0.0.1 (0: the system picks one, said on stderr as `GDB: listening on 127.0.0.1:<port>`), the program held
before its first frame; the SH-2s are threads 1 and 2 (`src/debug/gdb_stub.h`, `docs/debug-contract.md`). With the
SDK toolchain's gdb:

```
sh2eb-elf-gdb -ex "target remote 127.0.0.1:<port>" <program.elf>
```

`tests/debug/gdb.py` (ctest `debug_gdb`, registered when the toolchain has gcc and gdb) drives it with gdb in batch
mode over `tests/debug/gdb/target.c`, built as a boot ROM.

## How a chip is accepted

1. **Against its specification**, where there is an oracle (the SH-2's, exported from htmlsaturn's
   `diag/sh2-oracle.mjs`): the expected values come from the reference pseudocode, never from
   running the JS, so they can't carry a JS bug.
2. **Against htmlsaturn**, for everything the oracle doesn't cover: the same inputs give the same
   state, cycles and memory writes.
3. **The whole machine:** the frame and state hash identical to htmlsaturn's on the ten test games.
