/**
 *    Name:         system_bus.cpp
 *    Description:  Ported from htmlsaturn (comments kept).
 *    Version:      0.3.50
 *    Created:      17-11-2026
 *    Modified:     31-12-2026 (0.3.50: #228, a cartridge that holds WAIT read under ASR0's external wait), 31-12-2026 (0.3.49: #390, the backup RAM zeroed before its signature), 28-12-2026 (0.3.48: #375, a Play sent in a play's report of status 0 seeks as from the pause), 27-12-2026 (#365: a CD setting behind another is taken), 27-12-2026 (#359: beamLineBegins and the VDP2 memory writes under the display), 27-12-2026 (0.3.46: #180, the CD block's command times, late flags of the file system, the disc check and Initialize, a replaced command, a 10 or 11 lost to 02 or 20, DRDY, ESEL, EHST and the copy after the answer), 27-12-2026 (#355: the NetLink modem's UART, SMPC 0AH/0BH and interrupt), 27-12-2026 (0.3.45: #354, the seek table in cd/cd_drive_times.h and the board's drive's --drive ode), 27-12-2026 (0.3.44: #351, the 3-line handshake in SH-2 direct mode), 26-12-2026 (0.3.43: #333, a SAROO's command answers), 26-12-2026 (0.3.42: #313, the SCU's DMA and the DMAC at the CD block board), 26-12-2026 (0.3.41: #337, the CPUs write TEMP and MEMS, their words' order; #332, a change of MSLC takes a while
 *                  to show), 22-12-2026 (0.3.40: #189, the line fills outside high work RAM and the 4 MB RAM cartridge's accesses, the console's;
 *                  0.3.39: #329, the V blank's erase is made at V-Blank-OUT, comments; 0.3.38: #329, VBE's level is the one it had at the first H-Blank-IN after V-Blank-IN;
 *                  0.3.37: #284, #253, the console drive's seek by its distance, its FAD and BUSY, and the same start again
 *                  seeks; 0.3.36: #328, who writes sound RAM, told to a RingWatch), 21-12-2026 (0.3.35: #314, a DMA end passed as it rises leaves IST, and one still waiting in the SH-2 when its level starts again comes back when the level stops; 0.3.34: #299, the drive's second disc put in at the first CDOFF; 0.3.26: #256, a clock change hands the SCSP's samples not yet drained to the new engine;
 *                  0.3.27: #273, HCNT's layout in the line: the console's 870 and 872 at VCNT 226;
 *                  0.3.28: #161, the manual erase's FBCR write taken at V-Blank-OUT; 0.3.29: #268, the A-bus's CS2 row in WAIT_AREAS, the console's CD block word read; 0.3.30: #269, SETTIME's day of the week kept as sent; 0.3.31: #271, the SR's port modes after a batch; 0.3.32: #171, an SMPC command's end an event at its own cycle; 0.3.33: #270, the INTBACK's status at the console's time, later on V-BLANK-IN; 0.3.34: #295, the cartridge's clock for the Action Replay's flash),
 *                  18-12-2026 (0.3.25: #297, V-Blank-OUT's interrupt in the blank's last line), 17-12-2026 (0.3.23: #280, a rise's IST bit stands until the SH-2 takes its request, as
 *                  smpc_intback_when's console run; 0.3.24: main's 0.3.21 merged, #285, a Play's PEND 1.23 sector
 *                  periods after the step that ends it, as the console's own CD block), 16-12-2026 (#260: the 3D pad's format as the console sends it;
 *                  0.3.20: #280, the SCU's request to the
 *                  CPU as the console: passing it clears the IST bit, a 0 written to IST leaves it, a source taken is
 *                  held until IMS is written; 0.3.21, 0.3.22: #281, a stretch's first long word at the address asked,
 *                  then off a long word each byte in its place, the long words counted by the destination's places, as
 *                  scu_dma_off's console rows), 15-12-2026 (#232: OREG31 by its name; #251: the SCSP hooks a clock
 *                  change carries over; #250: the DSP's DMA waits for the SCU DMA engine; 0.3.15: #142, a Play with the
 *                  same start while it still reads keeps the pickup; 0.3.16: #252, the data sector's gate on Auth Device,
 *                  measured on a console; 0.3.17: cheviman/saturn-fullset#688, the doorbell burst's slave steps go through the frame loop's
 *                  hooks; 0.3.18: #272, a write add of 2 into work RAM-H writes each long word at its address rounded
 *                  down to 4, as the console; 0.3.19: #204, AIACK reads its write back and an A-bus request takes it to
 *                  0, as the console's own CD block; #173: Get Hardware Info answers as the console's CD block, CR4 by
 *                  whether a disc is in)
 *    Author:       Sebastian Toyos
 */
#include "sh2/sh2.h"
#include "cart/cart.h"
#include "scu/abus.h"
#include "cd/cd.h"
#include "m68k/m68k.h"
#include "m68k_core/m68k_core.h"
#include "scheduler/scheduler.h"
#include "scsp/ring_watch.h"
#include "system_bus/write_record.h"
#include "scsp/scsp.h"
#include "scu/scu.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp1_worker/vdp1_worker.h"
#include "vdp2/vdp2.h"
#include "vdp2_worker/vdp2_worker.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <cstring>
#include <cmath>
#include <cctype>
#include <algorithm>
#include <string>
#include <vector>
#include <array>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <memory>
#include <regex>
#include <map>

namespace saturn
{

// ---------- The CPU's access to VDP2 VRAM with the display on (#76): the block by SystemBus::slotWait ----------
#define SDRAM_SINCE		0x06000000	// high work RAM, the console's SDRAM, and its mirrors (SCU User's Manual, Figure 1.5)
#define SDRAM_UNTIL		0x08000000
#define VDP2_VRAM_SINCE		0x05E00000	// VDP2 VRAM in the SCU's map (SCU User's Manual, Figure 1.5)
#define VDP2_VRAM_UNTIL		0x05E80000
#define VDP2_VRAM_OFFSET_MASK	0x7FFFF		// 4 Mbits (ST-058-R2 p. 27, Figure 3.1)
#define VDP2_VRAM_BANK_SHIFT	17		// four banks of 128 KB, A0, A1, B0, B1 (p. 27, Figure 3.1)
#define VDP2_BANK_A0		0		// the bank order of Vdp2::PatternsCycle::cmd
#define VDP2_BANK_A1		1
#define VDP2_BANK_B0		2
#define VDP2_BANK_B1		3
#define VDP2_BANKS		4
#define VDP2_CPU_REG_TVMD	0x00		// TVMD (p. 16)
#define VDP2_CPU_TVMD_DISP	0x8000		// DISP, bit 15: the display on (p. 16)
#define VDP2_CPU_REG_RAMCTL	0x0E		// RAMCTL (p. 29)
#define VDP2_CPU_RAMCTL_VRAMD	0x100		// bit 8: VRAM-A split in A0 and A1 (p. 29)
#define VDP2_CPU_RAMCTL_VRBMD	0x200		// bit 9: VRAM-B split in B0 and B1 (p. 29)
#define VDP2_CPU_REGS_END	0x22		// TVMD (0x00) to BGON (0x20): what Vdp2::_readPatternsCycle reads
#define VDP2_CPU_ACCESS_CMD	0xE		// access command 1110, CPU read/write (p. 40, Table 3.5)
//? How long a timing lasts is not in the manual: here a dot of the 320 family, four cycles (#60's clock), so that
//? the normal mode's eight timings take eight dots and hi-res's four the same time. The console's runs don't tell it:
//? no bank had a CPU timing. Where in the line the first timing starts is not known either: here at the line's start.
#define VDP2_TIMING_CYCLES	4
// The write buffer's depth is VDP2_WRITE_BUFFER_WORDS, in system_bus.h (the save state's bound reads it too).
#define VDP2_LONG_WORDS		2
// Fitted (#76): the cycles at the end of each displayed line in which a bank with no CPU timing lets the CPU in, the
// part of the horizontal blanking the VDP2 doesn't read in. Not in the manual. Fitted to the console (US Model 2) with
// the buffer above: sdk/tests/bus_timing's four display-on figures (27-11-2026: 238.75, -8.07, 105.87, 5.62) pass from
// 255 to 272 cycles (250 fails all four) and the compress trace disc's memcpy into VDP2 VRAM (29-11-2026, 28.16 cycles
// a longword) gives 29.56 at 255, 28.46 at 258, 27.75 at 259 to 261, 25.82 at 270: 258 is the closest to it. The
// native's HBLANK (FRAC_ACTIVE_LINE) is 342 cycles: the VDP2 reads in its first 84, the next line's data.
//? A fit of where the native's line starts against the VDP2's: the window's place and length are not read anywhere.
#define VDP2_CPU_HBLANK_WINDOW	258


// ==== chunk system_bus_00 ====
saturn::SystemBus::SystemBus() {
	// --- RAM/ROM type memories (each with its own buffer, big-endian) ---
	// this.bootRom   = new Uint8Array(0x80000);   // 512 KB - BIOS (read only)
	// this.wramLow   = new Uint8Array(0x100000);  // 1 MB   - Work RAM Low  (0x00200000)
	// this.wramHigh  = new Uint8Array(0x100000);  // 1 MB   - Work RAM High (0x06000000)
	// this.backupRam = new Uint8Array(0x10000);   // 64 KB  - Backup RAM (bytes at odd addresses)
	// this.backupDirty = false;                   // set when the backup is written -> persist
	// Sectors the drive still needs before it is ready after a disc is inserted (see
	// mountDisc and cdTick): while it is > 0 the block answers BUSY.
	// this.cdBootRest = 0;
	// Freshly created it is all zeros, which for a game is "unformatted memory". It is made
	// usable by formatBackup(), which is what the BIOS does at boot.
	// The zeros are written here: formatBackup() writes only the signature, and a bus built on the heap kept in the
	// other 65,472 bytes what the memory held before, and saved it in its states (#390). The machine's bus is in zeroed
	// storage (buildAnew), so it read zeros already.
	this->backupRam.fill(0);
	formatBackup();
	// THE RAMS' POWER-ON CONTENT (#118). The std::array members have no initializer, so a bus built anywhere but in
	// static storage (a test's make_unique, a frontend's heap) got whatever the allocator handed back: dma_levels.cpp
	// passed on Windows and failed 5 cases on Linux, where each case's bus got the previous one's memory (#98). The
	// machine's bus never saw it (static storage, and powerOff's buildAnew clears it), so a run's frames don't move.
	// The BIOS ROM is zero until applyBios loads it. VDP1 and VDP2 VRAM, the framebuffer and the colour RAM are
	// created zeroed below (createCompBuffer), as htmlsaturn's typed arrays were.
	//? Zero is htmlsaturn's and a fresh process's, not the console's: what the SDRAM (work RAM-H), the DRAM (work
	//? RAM-L), the sound RAM and the VRAMs hold at power on is not in the manuals and not measured (a disc that dumps
	//? them before writing them, on the console, would say; until then no pattern is made up).
	this->wramLow.fill(0);
	this->wramHigh.fill(0);
	this->soundRam.fill(0);
	this->bootRom.fill(0);
	// this.soundRam  = new Uint8Array(0x80000);   // 512 KB - Sound RAM (SCSP, 68000)
	// The buffers that the VDP1 worker will rasterize in parallel (VRAM/framebuffer/
	// VDP1 registers + the CRAM and the VDP2 registers that rasterization reads for
	// the sprite color) are created on a SharedArrayBuffer when the context is
	// cross-origin-isolated, to share them with the worker without copying. If it is not
	// (COOP/COEP missing, or it is file://), they fall back to a normal ArrayBuffer and the emulator runs just the same
	// on the main thread, without a worker. Node reports crossOriginIsolated undefined -> SAB.
	// const comp = (n) => (typeof SharedArrayBuffer !== "undefined" && globalThis.crossOriginIsolated !== false)
	//	? new Uint8Array(new SharedArrayBuffer(n)) : new Uint8Array(n);
	vdp1Vram = createCompBuffer(0x80000);             // 512 KB - VDP1 VRAM
	vdp1Fb = createCompBuffer(0x40000);             // 256 KB - VDP1 framebuffer (2 banks)
	vdp2Vram = createCompBuffer(0x80000);   // 512 KB - VDP2 VRAM
	cram = createCompBuffer(0x1000);              // 4 KB   - Color RAM (palette)

	// --- MMIO registers (small arrays per device) ---
	vdp2Regs = createCompBuffer(0x200);                // VDP2 registers (0x05F80000)
	cramMirror = true;                     // CRMD=0 (default after reset) mirrors CRAM into the upper bank
	vdp1Regs = createCompBuffer(0x20);                 // VDP1 registers (0x05D00000)

	// VDP1 bank change and bank erase requests (Vdp1External.manualchange
	// and manualerase in Yabause). They are EDGE-triggered: they are raised by the write hook
	// for FBCR in _mmioWrite and consumed (and cleared) by vdp1.js exactly once. They live
	// here and not in vdp1.js because the one that sees the write is the bus.
	vdp1ChangeManual = false;
	vdp1EraseManual = false;
	vdp1EraseDisplayManual = false;
	// VDP1 PLOT request. Same pattern and same reason as the two above:
	// starting a draw with PTM=01B is EDGE-triggered (drawing begins when the
	// register is written); it is raised by the write hook
	// for PTMR in _mmioWrite and consumed (and cleared) by vdp1.js exactly once.
	vdp1PlotRequest = false;

	// true while the doorbell burst (see _mmioWrite) runs the slave: prevents
	// re-entering if the burst itself rings the doorbell again. Declared here for the hidden class.
	_doorbellInBurst = false;

	// this.scuRegs  = new Uint8Array(0x100);      // SCU registers  (0x05FE0000)
	// IMS (0x25FE00A0) DOES NOT START AT ZERO. Its initial value is
	// 0000BFFFH, and the register masks with 1 (a 0 does not mask the
	// interrupt, a 1 masks it).
	// So the SCU starts with EVERYTHING masked except bit 14, and it is the
	// program that opens up what it needs.
	// Starting at zero -which is what the freshly created Uint8Array left- we had the
	// opposite state: ALL sources open from power-on, until the BIOS
	// wrote the register. Any interrupt the SCU raised in that window
	// we delivered to the SH-2 when the hardware blocks it.
	_writeRegBE(scuRegs.data(), 0xA0, 0x0000BFFF, 4);
	// this.smpc     = new Uint8Array(0x80);       // SMPC registers (0x00100000)
	// this.cdRegs   = new Uint8Array(0x40);       // CD block registers (0x05890000)
    
    // Freshly powered-on CD block (no disc: status NODISC=0x07).
    // The power-on HIRQ of the real hardware comes with ALL the "operation
    // finished" flags already raised (reset branch of the command coprocessor in
    // Mednafen's cdb.cpp). ESEL is essential: the BIOS keeps an accumulator
    // of HIRQ in RAM (0x060003A4) and requires ESEL to be in it BEFORE sending
    // any selector command (filters/partitions). Without ESEL its
    // "send command" routine returns an error, retries, times out and restarts the
    // disc check forever ("checking disc format" in a loop).
    cdHirq = (CD_HIRQ_CMOK | CD_HIRQ_DCHG | CD_HIRQ_ESEL | CD_HIRQ_EHST |
                  CD_HIRQ_MPED | CD_HIRQ_ECPY | CD_HIRQ_EFLS);

    // The freshly powered-on CD block presents its SIGNATURE "CDBLOCK" in CR1-CR4 (see
    // _cdPresentSignature). If the BIOS does not see it (for example if there is no CD block and NEVER sends it a command -> it does not authenticate the
    // disc, does not read the filesystem and does not load the game.
    cdSignaturePresent = false;

    // Mounted disc (CdReader instance from cd.js) and CD block state.
    // null = no disc: the block answers NODISC as always (see _cdCommand).
    cdReader = nullptr;
    cd = nullptr;

    cpuMaster = nullptr;                      // reference to the SH-2 for IRQs
    cpuSlave = nullptr;                       // reference to the second SH-2 (SSHON)

    // SCU internal interrupt table: IST/IMR bit -> level + vector.
    scuInts = {
        { 0,  0xF, 0x40 },   // VBlank-IN
        { 1,  0xE, 0x41 },   // VBlank-OUT
        { 2,  0xD, 0x42 },   // HBlank-IN
        { 3,  0xC, 0x43 },   // Timer 0
        { 4,  0xB, 0x44 },   // Timer 1
        { 5,  0xA, 0x45 },   // DSP End
        { 6,  0x9, 0x46 },   // Sound Request
        { 7,  0x8, 0x47 },   // System Manager (SMPC)
        { 8,  0x8, 0x48 },   // PAD
        { 9,  0x6, 0x49 },   // Level 2 DMA End
        // PAD (bit 8) is not fired by anyone ON PURPOSE, it is not an oversight: it is NOT
        // "the end of the peripheral INTBACK" (that is the System Manager one, bit 7,
        // which we do fire). It is a hardware PIN: bit 6 of the peripheral
        // port, and only if the game enabled it with EXLE1/EXLE2 (SMPC 0x7F).
        // EXLE sets whether bit 6 of peripheral port 1 (P1) is used as a PAD interrupt
        // or as the VDP2 external latch input, and writing '1'
        // enables it; the power-on default is 0 = "PAD interrupt,
        // VDP2 external latch disabled". The SCU's interrupt source
        // list confirms it from the other side: the SOURCE of bit 8 is
        // "P.A.D.", not the SMPC (bit 7 does say "SMPC").
        // It is the SAME signal that latches the VDP2's HV (see EXLTEN in _mmioRead):
        // that is, the LIGHT GUN, which we do not emulate. Mednafen is explicit
        // (smpc.c:258-260, UpdateIOBus):
        //     bool tmp = (!(IOBusState[0] & 0x40) & ExLatchEn[0]) |
        //                (!(IOBusState[1] & 0x40) & ExLatchEn[1]);
        //     SCU_SetInt(SCU_INT_PAD, tmp);  VDP2_SetExtLatch(timestamp, tmp);
        // With a digital pad it is NEVER asserted, and Yabause never fires it either
        // (ScuSendPadInterrupt exists in scu.c:3994 and nobody calls it).
        // Firing it from the INTBACK would be INVENTING a level 8 interrupt that
        // the hardware does not send. Without a model of the port bus (our pad is
        // two bytes, pad1a/pad1b) there is no signal that could assert it.
        // //!wip, 16-07-2026
        { 10, 0x6, 0x4A },   // Level 1 DMA End
        { 11, 0x5, 0x4B },   // Level 0 DMA End
        { 12, 0x3, 0x4C },   // illegal DMA
        { 13, 0x2, 0x4D },   // Sprite Draw End (VDP1)
        { 16, 0x7, 0x50 },   // CD block (A-bus external 0)
        // The NetLink modem (#355), A-bus external 12 (netlink.h).
        { NETLINK_IST_BIT, NETLINK_LEVEL, NETLINK_VECTOR }
    };
    // Line counter for SCU Timer 0: reset at VBlank-OUT and incremented on
    // every HBlank-IN (ScuSendVBlankOUT/ScuSendHBlankIN in Yabause, scu.c).
    scuTimer0 = 0;
    // SCU Timer 1 countdown, IN DOTS. The SCU loads T1S when the timer
    // is STOPPED and an HBlank-IN arrives, and counts down one dot per count; on reaching 0
    // it fires and stops. See _scuTimer1Check.
    scuTimer1Count = 0;
    scuTimer1Stopped = true;
    // The SCU's sources taken since the last IMS write, and those passed at their rise and not taken yet (#280).
    scuHeld = 0;
    scuRisePassed = 0;
    scuDmaEndKept = 0;   // no level's end kept behind its next transfer (#314)
    cdHirqMask = 0x0000;   // which bits of the CD HIRQ fire the interrupt
    // Command requested and not yet answered, in time sectors (see the CD block
    // timing model above). -1 = none pending.
    cdCmdPending = -1;
    cdCmdCr = {0, 0, 0, 0};        // captured parameters of the pending command

    // SCU DSP (scu.js): the SCU's VLIW processor. The BIOS uses it when it detects a
    // disc, so without the DSP the boot with a disc keeps spinning forever.
    // Its control registers (0x80-0x8C) are routed in _mmioRead/_mmioWrite.
    scuDsp = new ScuDspEngine();   // the JS: new ScuDspEngine() when scu.js is loaded (always, here)
    if(this->scuDsp)
    {
        // The DSP does its DMA against the SCU bus: we give it memory access.
        this->scuDsp->connectBus(
            [this](uint32_t addr) -> uint32_t { return this->readLong(addr); },
            [this](uint32_t addr, uint32_t val) { this->writeLong(addr, val); },
            [this](uint32_t addr, uint16_t val) { this->writeWord(addr, val); });
        // ENDI: end of program with interrupt -> the SCU's "DSP End" (bit 5).
        this->scuDsp->onFinish = [this]() { this->_scuIrq(5, 0xA, 0x45); };
        // A DMA command asks the SCU's DMA engine whether it is free (#250, scu.cpp's step).
        this->scuDsp->dmaBusy = [this]() { return this->_scuDmaBusy(); };
    }

    // The controllers in the ports and in a 6P multitap's connectors are `ports` and `tapConnectors`
    // (system_bus.h, #18): port 1 starts with a SATURN pad and port 2 empty, as bus.js. Each kind's report
    // is in _reportController, the Stunner's lines in _readPdr and its shot in _gunLine.

    // State of the SMPC INTBACK handshake (status -> continue -> peripherals).
    intbackPeriphPending = false;
    // PENDING SMPC COMMAND. The SMPC does not answer on the spot: it sets SF=1 (busy)
    // on accepting the command and clears it to 0 when it finishes, and ONLY then fires the
    // System Manager interrupt. Games poll that SF to know whether their command
    // was executed. See smpcTick().
    smpcPending = std::nullopt;   //? PORT: JS uses object or null. C++ header declares pointer.
    // Last value of bit 7 of IREG0 within an INTBACK session. The protocol's CONTINUE
    // is a TOGGLE of that bit, not "any write": see the hook for
    // IREG0 (off 0x01) further down. -1 = not written yet in this session.
    intbackBit7 = -1;
    intbackAwaitVblankOut = false;
    intbackCollecting = false;
    intbackVblankOutLatency = 0;
    intbackTimeOver = false;
    // States the BIOS turns on/off by command and queries in the status.
    smpcSlaveOn = false;     // second SH-2
    smpcDotsel = 0;          // 0 = 320 pixels wide, 1 = 352 (CKCHG320/352)
    // The reset button's NMI is disabled at power on, which is the manual's default state (ST-169-R1
    // RESENAB p.33, RESDISA p.34), and the INTBACK status's RESD reads "1: Reset disable (default)" (p.39). It
    // started enabled (bus.js), so the status's OREG0 read 80H until a program sent RESDISA (#99).
    smpcResetHab = false;
    smpcSoundOn = false;     // sound CPU (68000)
    smpcCdOn = false;        // CD block
    // SMEM: the 4 bytes of battery-backed memory that the SMPC provides (ST-169-R1
    // p.44). They are written by the SETSMEM command (17H, Table 2.2) and read back in
    // the INTBACK status (OREG12-15, p.41). They start at 0: a cold reset zeroes them,
    // and a cold reset is what happens when the main power comes on with no battery or a
    // dead one (p.44, SETSMEM's remarks), which is the bus's own case: it has no battery.
    // The battery is the headless's: --smem gives the 4 bytes at power-on and --smem-file
    // keeps them between runs (emu/src/headless/smem_io.cpp, #33), both after this
    // constructor.
    //? Mednafen persists it together with the RTC (smpc.c:400, same file as the
    //? clock) and puts the language in the low nibble of SMEM4
    //? (SaveMem[3] = (SaveMem[3] & 0xF0) | lang, smpc.c:467). Where the BIOS keeps
    //? the language is not in ST-169-R1 (it only says SMEM is the user's 4 bytes):
    //? unmeasured here.
    smpcSmem.fill(0);
    // Console region (OREG9 of the INTBACK). It is overwritten by loadBios() according to the
    // ROM header; the default only applies if a BIOS was never loaded.
    areaCode = SMPC_AREA_NA;
    // RTC (SMPC clock): it is an EMULATED clock, the console's own, same as the
    // hardware's (which has its crystal and its battery). The host is NOT asked for the
    // time: `rtcMs` is the console's time and it advances with EMULATED TIME, with
    // each segment the loop runs (see rtcTick).
    //? This used to call new Date() on every INTBACK read. Two problems:
    //? (1) the boot was NOT DETERMINISTIC -> at the same cycles, two runs
    //? gave different states, and that made two agents measure opposite things
    //? and a bug get "closed" wrongly twice; (2) the clock ran in REAL time
    //? and not in emulated time, so in turbo (or when fps dropped) it came loose from
    //? the cycles: for the console, time jumped.
    //ok, 16-07-2026
    rtcMs = 820497600000; // JS value Date.UTC(1996, 0, 1, 12, 0, 0), 01/01/1996 12:00 UTC; was 0 (1970) (#13)
    rtcRemainderMs = 0.0;                            // ms not yet a whole one

    // --- SCSP (sound chip): registers + timers + interrupts ---
    scspRam.fill(0); // SCSP registers (0x000-0xFFF)
    // dmaRemaining: samples the internal DMA still needs to finish; dmaFrac: the share
    // of memory cycles it takes, i.e. the share the 68000 loses (see _scspDma).
    scsp.sample = 0;
    scsp.tCount = {0, 0, 0};
    scsp.tReload = {ScspState::NO_RELOAD, ScspState::NO_RELOAD, ScspState::NO_RELOAD};
    scsp.midiOutCount = 0;
    scsp.midiOutLeft = 0.0;
    scsp.dmaInProgress = false;
    scsp.dmaRemaining = 0;
    scsp.dmaFrac = 0.0;
    scsp.phase68k = 0;
    scsp.stealFrac = 0.0;
    scsp.caPrevSlot = 0;
    scsp.caChangeAt = -SCSP_MSLC_CYCLES;   // no change pending
    reset68k = false;      // the loop resets the 68k when the BIOS turns it on

    // SCSP audio engine: 32 PCM synthesis slots over scspRam + soundRam.
    // In the browser ScspEngine comes from scsp.js (via <script>); in Node it is required.
    scspEngine = new ScspEngine(this);   // the JS: new Engine(this) when scsp.js is loaded (always, here)

    // A-bus cartridge (cart.js): set by putCartridge() when a disc that asks for it
    // is mounted. null = no cartridge: the bus decodes as always and the
    // console behaves the same as before cart.js existed.
    // It has to stay BEFORE the _buildPages() below, which queries it.
    cart = nullptr;

    // Video state for the timing (handled by the emulation loop).
    // TVSTAT (VBLANK/HBLANK/ODD/PAL...). It starts with ODD=1: we run progressive and
    // on hardware that bit is fixed at 1 in that mode (see _applyRegionTvstat).
    tvstat = 0x0002;
    // HBLANK derivation: an NTSC field in 320 mode until latchFieldTiming sets the region's and HRESO's (#60).
    cyclesPerLine = CYCLES_PER_DOT * POINTS_PER_LINE;   // SH-2 cycles per line
    cyclesHblank = static_cast<uint32_t>(std::round(static_cast<double>(cyclesPerLine) * FRAC_ACTIVE_LINE));
    linesPerFrame = FIELD_LINES_NTSC;                   // video lines per field
    hblankLastLine = -1;                // last line that fired HBlank-IN
    // System master clock (scheduler.js). While it is not connected, the
    // beam position keeps being derived from cpuMaster.cycles as it was until 25-07-2026
    // — with the two problems that has: that counter goes to ZERO on cpu.reset()
    // (and the beam jumped with it) and it does not advance with the CPU halted (and the video
    // froze). See connectScheduler().
    plan = nullptr;
    // LATCHED H/V counters returned by HCNT (180008H) and VCNT (18000AH). They are
    // not live counters: _latchHv() refreshes them when someone asks for the latch.
    hcntLatch = 0;
    vcntLatch = 0;

    // Log of accesses to unmodeled MMIO (to know what the BIOS is missing). It is read
    // through the mmioUnknown getter, which flushes the accumulator below before handing
    // it over. See _registerUnknown.
    _mmioUnknown.clear();
    // Accumulator for the LAST unknown address, so its key is not rebuilt on every
    // access: a game that polls hardware we do not have ALWAYS hits the same one.
    _descAddr = 0; //? PORT: JS uses -1, but uint32_t cannot be -1. Using 0 as sentinel or checking valid flag? Header says uint32_t.
    _descType = "";
    _descN = 0;
    logging = false;

    // SMPC: SF flag (status). 0 = ready. The BIOS polls it after every command.
    smpc[0x63] = 0x00;

    _cdPresentSignature();
    _buildPages();
}
// ==== chunk system_bus_01 ====
// ==== chunk system_bus_02 ====
// SMPC_RE_BIOS_PAL is a regex in JS, handled in .cpp or via string matching.
//? PORT: JS uses a regex test; the exact pattern is not in the provided chunk.
static bool _smpcReBiosPal(const std::string& name) {
	// SMPC_RE_BIOS_PAL = /\b(eur|euro|europe|europa|pal)\b|\(e\)|\[e\]/i
	static const std::regex re(R"(\b(eur|euro|europe|europa|pal)\b|\(e\)|\[e\])", std::regex::ECMAScript | std::regex::icase);
	return std::regex_search(name, re);
}

void saturn::SystemBus::loadBios(const uint8_t* bytes, size_t size, const std::string& name)
{
	size_t copyLen = std::min(size, static_cast<size_t>(bootRom.size()));
	std::memcpy(bootRom.data(), bytes, copyLen);
	// chevoz's own boot ROM (firmware/bootrom, #335) signs itself after its reset vectors: a run on it must say so.
	static constexpr char OWN_ROM[] = "CHEVOZ BOOT ROM";
	static constexpr size_t OWN_ROM_AT = 0x10;
	if(size >= OWN_ROM_AT + sizeof OWN_ROM && std::memcmp(bytes + OWN_ROM_AT, OWN_ROM, sizeof OWN_ROM) == 0)
		std::clog << "BIOS: " << name << " is chevoz's own boot ROM for the checks, not the console's BIOS" << std::endl;
	this->_detectAreaBios(name);
}

// Deduces the SMPC area code from the loaded BIOS.
// On real hardware the area code is set by the BOARD (jumpers), not the ROM: that is why
// US and EU consoles share the same BIOS (mpr-17933) and only differ
// by the area code. But the Japanese BIOS IS a different ROM, so reporting
// "North America" with a Japanese BIOS is inconsistent (it was a hardcoded 0x04).
// ROM header at 0x800: "BTR" + variant + version(4) + mark + date(6).
//   0x809 == 'U'                     -> Sega US/EU BIOS  -> North America or Europe
//   0x809 == '1','2','H','J' or other -> Japanese BIOS (Sega/Hi-Saturn/V-Saturn)
// Verified against the 11 BIOSes in the repo (see 0x800 of each dump).
// Byte 0x809 is NOT enough to separate US (NTSC) from Europe (PAL): both use
// the same dump, so there the file name breaks the tie (SMPC_RE_BIOS_PAL).
// It is a heuristic, not data from the dump: it is the only thing there is.
//ok, 16-07-2026
void saturn::SystemBus::_detectAreaBios(const std::string& name)
{
	char magic[4] = {0};
	magic[0] = static_cast<char>(this->bootRom[0x800]);
	magic[1] = static_cast<char>(this->bootRom[0x801]);
	magic[2] = static_cast<char>(this->bootRom[0x802]);
	if (std::string(magic) != "BTR") return;   // odd dump: keep the area code that was already there
	char mark = static_cast<char>(this->bootRom[0x809]);
	if (mark != 'U')   // Japanese BIOS: it is a different ROM, no ambiguity
		this->areaCode = saturn::SystemBus::SMPC_AREA_JAPAN;
	else                // US/EU BIOS: the dump is the same, the name decides
		this->areaCode = _smpcReBiosPal(name) ? SMPC_AREA_EU_PAL : SMPC_AREA_NA;
	this->_applyRegionTvstat();
}

// The console is PAL (50 Hz) or NTSC (59.94 Hz) according to the area code: it is marked by
// bit 3, same as in Mednafen (ss.c: "PAL = smpc_area & SMPC_AREA__PAL_MASK").
// The emulation loop uses it to know what speed to limit the console to.
//ok, 16-07-2026
bool saturn::SystemBus::isPal() const
{
	return (this->areaCode & SMPC_AREA_MASK_PAL) != 0;
}

// ==== smpcTick: hand port (bus.js 605-640, its chunk was lost)
// Counts the pending SMPC command's time down on a bus without the system clock (a test's bus alone): the loop calls
// it with every segment, as it does rtcTick, and with the clock the command's end is EV_SMPC's, at its own cycle
// (#171), so it counts nothing then.
// The command's EFFECT (SNDON, CKCHG, INTBACK...) was already applied when it was written; the only thing
// that waits here is the SIGNALING, which is what the game looks at. It is the same split as
// the CD block: HLE with latency. That is why the descriptor only keeps `remaining`: it used to carry
// the command number too and nobody read it (flagged by orphans.mjs, 27-07-2026).
//ok, 26-07-2026
void saturn::SystemBus::smpcTick(int64_t cycles)
{
	if(!this->smpcPending || this->smpcPending->at >= 0) return;
	this->smpcPending->remaining -= (cycles > 0 ? cycles : 0);
	if(this->smpcPending->remaining > 0) return;
	this->_smpcEnd();
}

// EV_SMPC: the pending command's time ends at this cycle (#171). Until #171 the end was counted by smpcTick, once a
// CPU segment (up to a line, event to event), so it landed at the end of the segment its time ran out in: the
// INTBACK's answer up to a line after the console's (#155's intback_display, 53 FRT ticks at /32), and every other
// command up to a line early or late.
//ok, 21-12-2026
void saturn::SystemBus::smpcEvent()
{
	if(!this->smpcPending) return;
	this->_smpcEnd();
}

// The system clock's cycle of the access being made, as the CPU that makes it stands (#305): the slave SH-2 runs its
// share of a segment after the master's (stepsBlock), and cycleAlive follows the master, so what the slave started
// (an SMPC command, an SCU DMA, the VDP1's drawing) was timed from the master's position, up to a segment late.
// The slave's cycles + busClock is its place on that clock (#267); never before the segment's start, where the clock
// stands (a slave just powered on has no place of its own yet). Only while the plan is connected.
int64_t saturn::SystemBus::_writerCycle()
{
	if(this->initiator != Initiator::SLAVE || !this->cpuSlave) return this->plan->cycleAlive();
	return std::max(this->plan->cycle, this->cpuSlave->cycles + this->cpuSlave->busClock);
}

// A command's time from now: an event at its own cycle with the system clock, as the SCU DMA's end (#126) and timer
// 1's 0 (#110), so the master's segment is cut there (stepsBlock); without the clock smpcTick counts it down.
// The SMPC ends its command at the first whole SH-2 cycle its time has passed by, as smpcTick did.
//ok, 21-12-2026
void saturn::SystemBus::_smpcPend(double latency, bool irq, bool busyAfter)
{
	SmpcPending p{ latency, irq, busyAfter, -1 };
	if(this->plan)
	{
		p.at = this->_writerCycle() + std::max<int64_t>(1, static_cast<int64_t>(std::ceil(latency)));
		this->plan->scheduleIn(EV_SMPC, p.at);
		this->segmentCut = true;
	}
	this->smpcPending = p;
}

//ok, 21-12-2026
void saturn::SystemBus::_smpcCancel()
{
	this->smpcPending = std::nullopt;
	if(this->plan) this->plan->cancel(EV_SMPC);
}

// The pending command's time is up: SF ready, its interrupt, and its effect at the end (SYSRES, the clock change).
void saturn::SystemBus::_smpcEnd()
{
	const bool withIrq = this->smpcPending->irq;
	const bool busyAfter = this->smpcPending->busyAfter;
	this->smpcPending = std::nullopt;
	const uint8_t atEnd = this->smpcAtEnd;
	this->smpcAtEnd = SMPC_CMD_NONE;
	// SYSRES powers the whole console on again once its time has passed (#101): the machine does it, with every
	// chip, the SMPC's registers included, so nothing else of the command is left to do here.
	if(atEnd == SMPC_CMD_SYSRES)
	{
		this->smpcSystemResetDue = true;
		return;
	}
	// NMIREQ's NMI comes with SF still busy, which falls later (#169, SMPC_NMIREQ_NMI_US)
	if(atEnd == SMPC_CMD_NMIREQ)
	{
		if(this->cpuMaster) this->cpuMaster->requestNmi();
		this->_smpcPend(SMPC_NMIREQ_SF_AFTER_NMI_US * static_cast<double>(this->clockHz()) / 1e6, false, false);
		return;
	}
	// SF ready: this DOES apply to every command, but an INTBACK whose peripheral data goes on after this interrupt
	// keeps it busy: an SMPC interrupt request makes SF busy '1' (ST-169-R1 p.43), until
	// the INTBACK ends (_intbackEnd, #104)
	this->smpc[0x63] = busyAfter ? 0x01 : 0x00;
	// CKCHG352/320: the chips go to their power-on values and the master gets its NMI when the command ends, not at
	// the COMREG write (#102): it is a type A command, the master waiting in an endless loop (ST-169-R1 p.13, figure
	// 2.1) through the 100 ms or more of p.30-31.
	//? Where within those 100 ms the clock change routine resets the chips is not stated: here at the end, with
	//? the NMI, so nothing written in between survives it.
	// CKCHG352's time is the console's (SMPC_CKCHG352_CYCLES, #169).
	if(atEnd == SMPC_CMD_CKCHG352 || atEnd == SMPC_CMD_CKCHG320)
	{
		this->_clockChangeReset();
		this->smpcVdpResetDue = true;
		if(this->cpuMaster) this->cpuMaster->requestNmi();
	}
	// ★ BUT NOT EVERY COMMAND ASKS FOR THE INTERRUPT: ONLY INTBACK DOES.
	// The SMPC's 16 commands fall into issuance classes:
	//   class B — commands that take no command parameters and return no
	//             result parameters (except for OREG31): SSHON, SSHOFF, SNDON,
	//             SNDOFF, CDON, CDOFF, RESENAB, RESDISA
	//   class D — a command that takes command parameters, returns result
	//             parameters, and REQUESTS SMPC INTERRUPTS when the result parameters
	//             are complete: INTBACK, and it is the ONLY one in its class.
	// So the end of a class B command is detected by POLLING SF, and
	// Daytona USA itself does exactly that (disassembled at 0x0601e300: it writes COMREG=0x1A
	// and then spins reading SF until it sees it at 0).
	//
	// What sending it too often cost, measured with diag/intback-cadence.mjs: Daytona's healthy
	// cadence is 1 INTBACK and 2 IRQ 0x47 per frame; in the frames where the
	// game also sends RESENAB/RESDISA there were 3 and 4. Every extra IRQ enters the
	// INTBACK handler, which parses the OREGs —where the peripheral data of the
	// previous delivery remains— and queues a peripheral nobody asked for. The parser is left with
	// "1 peripheral pending" and none to process, spinning with IMASK=15, i.e. with
	// the VBlank-OUT that would unstick it blocked by its own mask.
	if(withIrq) this->_scuIrq(7, 8, 0x47);
}

// Milliseconds in a second.
static constexpr int64_t MS_PER_S = 1000;

// Advances the console's clock by `cycles` SH-2 cycles of EMULATED time, at the clock in force (clockHz()). The loop
// calls it with each segment it runs, before smpcTick: a SYSRES there powers the console on again and keeps rtcMs and
// rtcRemainderMs. A field so adds the cycles it takes, 263 lines of 1708 or 1820 on NTSC and 313 on PAL (#215; before,
// 1001/60 ms or 20 ms a field, 0.19 % slow against the 16.715 ms of NTSC's 449,204 cycles at 26.8741 MHz).
// The console's RTC is the SMPC's: it counts up a second at a time (ST-169-R1 p. 19) and keeps counting with the main
// power off, on its battery (p. 3, Table 1.2), so it runs on a time base of its own, not on the CPU's. The native has
// no other time than the cycles: it ties both to their nominal rates, so a program can time one by the other.
// The sum is taken in Hz-ths of a millisecond, which are whole numbers: a field that ends on a whole millisecond reads
// it (a sum of doubles read one less at PAL 320's field 125). rtcRemainderMs stays in ms and rounds back to them.
//ok, 09-12-2026
void saturn::SystemBus::rtcTick(int64_t cycles)
{
	const int64_t hz = this->clockHz();
	const int64_t units = std::llround(this->rtcRemainderMs * static_cast<double>(hz)) + cycles * MS_PER_S;
	this->rtcMs += units / hz;
	this->rtcRemainderMs = static_cast<double>(units % hz) / static_cast<double>(hz);
}

// The console's time, as a Date (in UTC: the Saturn's RTC has no time zone,
// it is whatever time the user set).
//ok, 16-07-2026
saturn::SystemBus::RtcDate saturn::SystemBus::rtcDate() const
{
	RtcDate d = {0, 0, 0, 0, 0, 0, 0};
	int64_t ms = this->rtcMs;
	if (ms < 0) ms = 0;
	// getUTCDay(): 1970-01-01 was a Thursday (4)
	d.weekday = static_cast<int>(((ms / 86400000) + 4) % 7);

	int64_t totalSeconds = ms / 1000;
	
	// Days since epoch
	int64_t days = totalSeconds / 86400;
	int64_t remSecs = totalSeconds % 86400;
	
	d.hour = static_cast<int>(remSecs / 3600);
	d.minute = static_cast<int>((remSecs % 3600) / 60);
	d.second = static_cast<int>(remSecs % 60);
	
	// Calculate year, month, day from days since 1970-01-01
	// Algorithm from C99 gmtime equivalent
	int64_t y = 1970;
	while (true) {
		int leap = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) ? 1 : 0;
		int daysInYear = 365 + leap;
		if (days < daysInYear) break;
		days -= daysInYear;
		y++;
	}
	d.year = static_cast<int>(y);
	
	int leap = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) ? 1 : 0;
	const int mdays[12] = {31, 28+leap, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	int m = 0;
	while (m < 12 && days >= mdays[m]) {
		days -= mdays[m];
		m++;
	}
	d.month = m + 1;
	d.day = static_cast<int>(days) + 1;
	
	return d;
}

// Name of the region's video standard, to show in the UI.
//ok, 16-07-2026
std::string saturn::SystemBus::regionName() const
{
	return this->isPal() ? "PAL" : "NTSC";
}

// Mirrors the region into the PAL bit of the VDP2's TVSTAT (bit 0). Games
// read it to adjust themselves (vertical resolution, speed), so it has to
// match the fps we actually run at: if we lie to them, they
// configure themselves for a video standard that is not the one we are emulating.
//ok, 16-07-2026
void saturn::SystemBus::_applyRegionTvstat()
{
	if (this->isPal()) this->tvstat |= 0x0001;
	else             this->tvstat &= ~0x0001;
	// ODD (bit 1): even/odd field of the interlace. We run 320x224 PROGRESSIVE and
	// for that case the hardware is unambiguous: the scan field flag,
	// ODD at bit 1, is always 1 in non-interlace mode.
	// Mednafen does the same (md_vdp2.c:448: in the non-interlaced branch, Odd = true).
	// Nobody ever asserted it: a game waiting for ODD==1 spun forever.
	this->tvstat |= 0x0002;
	// SH-2 cycles per video line, to derive the TVSTAT HBLANK (see _mmioRead), and lines per field: the
	// region's (#60).
	this->latchFieldTiming();
}

// Connects the master SH-2 so interrupts can be injected into it.
void saturn::SystemBus::connectCpu(saturn::Sh2* cpu)
{
	this->cpuMaster = cpu;
}

// Connects the slave SH-2 (the second CPU) so it can be turned on/off with
// SSHON/SSHOFF. SCU interrupts do NOT go to the slave: they only go to the master
// (Yabause does the same). The slave has its own INTC, its own VBR and its
// own on-chip peripherals (DIVU/DMAC/FRT), which it already gets by being another
// SH2 instance.
void saturn::SystemBus::connectCpuSlave(saturn::Sh2* cpu)
{
	this->cpuSlave = cpu;
}

// The SCU's registers and fields this part of the bus decodes (SCU User's Manual, third version, 1994; "the bulletin"
// is Sega's list of the latest SCU specifications, items 01-36, htmlsaturn's docs/Sattechs.md). Offsets from 25FE0000H.
namespace
{
	// The level's set registers, 20H apart (Table 3.1, p. 40)
	constexpr uint32_t SCU_DMA_LEVEL_STRIDE = 0x20;
	constexpr uint32_t SCU_DXR = 0x00;    // read address, bits 26-0 (Figure 3.1, p. 41)
	constexpr uint32_t SCU_DXW = 0x04;    // write address, bits 26-0 (Figure 3.2, p. 41)
	constexpr uint32_t SCU_DXC = 0x08;    // transfer byte number (Figures 3.3 and 3.4, p. 42)
	constexpr uint32_t SCU_DXAD = 0x0C;   // address add value (Figure 3.5, p. 42)
	constexpr uint32_t SCU_DXEN = 0x10;   // enable and start bits (Figure 3.9, p. 45)
	constexpr uint32_t SCU_DXMD = 0x14;   // mode, address update and start factor (Figure 3.10, p. 46)
	constexpr uint32_t SCU_ADDR_MASK = 0x07FFFFFF;   // DxR/DxW bits 26-0
	constexpr uint32_t SCU_D0C_MASK = 0xFFFFF;       // D0C bits 19-0, up to 1 Mbyte
	constexpr uint32_t SCU_D12C_MASK = 0xFFF;        // D1C/D2C bits 11-0, up to 4 Kbytes
	constexpr uint32_t SCU_D0C_MAX = 0x100000;
	constexpr uint32_t SCU_D12C_MAX = 0x1000;
	constexpr uint32_t SCU_DXRA = 0x100;         // DxRA, bit 8: 0 nothing added, 1 adds 4 bytes (Table 3.2, p. 43)
	constexpr uint32_t SCU_DXRA_BYTES = 4;
	constexpr uint32_t SCU_DXWA_MASK = 0x7;      // DxWA, bits 2-0 (Table 3.3, p. 43)
	constexpr uint32_t SCU_DXWA_NONE = 0x0;      // 000B nothing added
	constexpr uint32_t SCU_DXWA_4 = 0x2;         // 010B 4 bytes
	constexpr uint32_t SCU_DXEN_EN = 0x100;      // DxEN, bit 8 (p. 45)
	constexpr uint32_t SCU_DXEN_GO = 0x1;        // DxGO, bit 0 (p. 45)
	constexpr uint32_t SCU_DXMD_MOD = 0x01000000;   // DxMOD, bit 24: 0 direct, 1 indirect (p. 163)
	constexpr uint32_t SCU_DXMD_RUP = 0x00010000;   // DxRUP, bit 16: read address update (p. 163)
	constexpr uint32_t SCU_DXMD_WUP = 0x00000100;   // DxWUP, bit 8: write address update (p. 163)
	constexpr uint32_t SCU_DXMD_FT_MASK = 0x7;      // DxFT2-0, the start factor (p. 163)
	constexpr int SCU_FACTOR_GO = 7;                // 111B: the start bit (DxGO) and the enable bit
	constexpr int SCU_DMA_LEVELS = 3;
	// The DMA status register (25FE007CH, Figure 3.13, pp. 48-49), read only. A level's operation flag (D0MV bit 4,
	// D1MV bit 8, D2MV bit 12) and its standby flag (D0WT bit 5, D1WT bit 9, D2WT bit 13) are 4 bits apart from
	// one level to the next.
	constexpr uint32_t SCU_DSTA = 0x7C;
	constexpr uint32_t SCU_DSTA_BYTES = 4;
	constexpr uint32_t SCU_DSTA_D0MV = 1u << 4;
	constexpr uint32_t SCU_DSTA_D0WT = 1u << 5;
	constexpr int SCU_DSTA_LEVEL_SHIFT = 4;
	// The DSP's DMA standby flag, DDWT: item 12 of Figure 3.13, bit 1 (the levels' standby flags are the higher bit of
	// each pair, the operation flag DDMV bit 0)
	constexpr uint32_t SCU_DSTA_DDWT = 1u << 1;
	constexpr uint32_t SCU_DSTA_DDMV = 1u << 0;
	// The indirect table: three long words a transfer, the byte number, the write address and the read address,
	// with bit 31 of the last read address set (the bulletin, item 25; the manual's Figure 2.8, p. 23, is the
	// earlier four-word table "with the read and write addresses reversed", which item 25 replaces)
	constexpr uint32_t SCU_IND_ENTRY_BYTES = 12;
	constexpr uint32_t SCU_IND_COUNT = 0, SCU_IND_WRITE = 4, SCU_IND_READ = 8;
	constexpr uint32_t SCU_IND_END = 0x80000000;
	// The B-bus (Figure 1.3, p. 4): the sound region from 05A00000H, VDP1 from 05C00000H and VDP2 up to 05FC0000H.
	// Its transfer unit is 16 bits: the manual's own example (Figure 2.10, p. 26) writes 40H bytes with the add value
	// 105H to 32 command tables 20H apart, two bytes to each.
	constexpr uint32_t SCU_BBUS_FIRST = 0x05A00000;
	constexpr uint32_t SCU_BBUS_END = 0x05FC0000;
	constexpr uint32_t SCU_BBUS_UNIT = 2;
	// VDP1 VRAM, 80000H bytes of the B-bus (ST-013-R3 5.4; SCU manual, Figure 1.3, p. 4)
	constexpr uint32_t SCU_VDP1_VRAM_FIRST = 0x05C00000;
	constexpr uint32_t SCU_VDP1_VRAM_END = 0x05C80000;
	constexpr uint32_t SCU_VDP2_FIRST = 0x05E00000;   // the VDP2's VRAM and colour RAM
	constexpr uint32_t SCU_VDP2_END = 0x05F80000;
	// The A-bus's CS2 space (Figure 1.3, p. 4), where DxWA 000B or 010B is effective (p. 43)
	constexpr uint32_t SCU_CS2_FIRST = 0x05800000;
	constexpr uint32_t SCU_CS2_END = 0x05900000;
	// In it, the CD block's registers and its data port's other address (_mmioReadDevice).
	constexpr uint32_t CD_REGS_AT = 0x05890000, CD_REGS_END = 0x058A0000;
	constexpr uint32_t CD_DTR_AT = 0x05818000, CD_DTR_END = 0x05818004;
	// The C-bus's unit, a long word (Figure 2.1, p. 16)
	constexpr uint32_t SCU_LONG = 4;
	// DxWA 001B's 2 bytes (Table 3.3, p. 43): into work RAM-H the console writes each long word at its address rounded
	// down to a long word and moves the address 2 (#272), the first at the address asked (#281; _scuDmaStepWrites's head)
	constexpr uint32_t SCU_DXWA_2_BYTES = 2;
	// How a stretch's long word moves its write address off the B-bus (ScuDmaRun::step, set by _scuDmaStretch)
	constexpr uint8_t SCU_STEP_NONE = 0;        // CS2 with DxWA 000B: every long word to one address (p. 43)
	constexpr uint8_t SCU_STEP_WRITTEN = 1;     // by the bytes written: one long word after the other
	constexpr uint8_t SCU_STEP_WRAMH_ADD2 = 2;  // work RAM-H with DxWA 001B: at the address rounded down, 2 on (#272, #281)
	// Work RAM-H and its mirrors as the SCU's DMA addresses it, on the CPU's bus (Figure 1.3, p. 4)
	constexpr uint32_t SCU_WRAMH_FIRST = 0x06000000;
	constexpr uint32_t SCU_WRAMH_END = 0x08000000;
	// Work RAM-L as the SCU's DMA addresses it, on the CPU's bus (Figure 1.3, p. 4): the native maps its 1 MB there
	constexpr uint32_t SCU_WRAML_FIRST = 0x00200000;
	constexpr uint32_t SCU_WRAML_END = 0x00300000;
	// The DMA-illegal interrupt: IST bit 12, level 3, vector 4CH (Table 2.1, p. 27)
	constexpr int SCU_IST_DMA_ILLEGAL_BIT = 12;
	// The levels' end interrupts, level 0 first: IST bit, interrupt level and vector (Table 2.1, p. 27)
	struct ScuDmaEndSource { int bit; uint8_t level; uint8_t vector; };
	constexpr ScuDmaEndSource SCU_DMA_END[3] = { { 11, 0x5, 0x4B }, { 10, 0x6, 0x4A }, { 9, 0x6, 0x49 } };
	constexpr uint32_t SCU_IST_DMA_ENDS = 0xE00;   // the three of them, IST bits 11 to 9
	constexpr uint8_t SCU_DMA_ILLEGAL_LEVEL = 0x3;
	constexpr uint8_t SCU_DMA_ILLEGAL_VECTOR = 0x4C;
	// What a DMA write takes, in cycles (#126; see the DMA section's head)
	constexpr uint64_t SCU_DMA_WRITE_CYCLES = 1;
	// A level-2 direct transfer from work RAM-H into sound RAM, the one the console measured (#206; see the DMA
	// section's head): the cycles from the D2EN write to its first write, and each 16-bit write's, in hundredths.
	constexpr int SCU_DMA_SOUND_LEVEL = 2;
	constexpr int64_t SCU_DMA_SOUND_START_CYCLES = 34;
	constexpr uint64_t SCU_DMA_SOUND_WRITE_HUNDREDTHS = 1347;
	constexpr uint64_t SCU_HUNDREDTHS = 100;
	// Sound RAM: the SCSP's 4 Mbit from 05A00000H (the SCU's map, Figure 1.3, p. 4; ST-077-R2's sound memory map,
	// Figure 1.3, p. 3: 000000H-07FFFFH, and 080000H-0FFFFFH "not installed")
	constexpr uint32_t SCU_SOUND_RAM_FIRST = 0x05A00000;
	constexpr uint32_t SCU_SOUND_RAM_END = 0x05A80000;
	// Work RAM-H, 1 Mbyte from 06000000H and its images up to 07FFFFFFH (Figure 1.3, p. 4)
	constexpr uint32_t SCU_WRAM_H_FIRST = 0x06000000;
	constexpr uint32_t SCU_WRAM_H_END = 0x08000000;
	// How often a transfer in flight moves its data, at most, in system cycles (#145): a host grain, not the hardware's.
	constexpr int64_t SCU_DMA_SLICE_CYCLES = 256;

	constexpr uint32_t SCU_T0C = 0x90;          // timer 0 compare (Figure 3.18, p. 55)
	constexpr uint32_t SCU_T0C_MASK = 0x3FF;    // T0C9-0
	constexpr uint32_t SCU_T1S = 0x94;          // timer 1 set data (Figure 3.19, p. 55)
	constexpr uint32_t SCU_T1S_MASK = 0x1FF;    // T1S8-0
	constexpr uint32_t SCU_T1S_ZERO = 512;      // a count of 0 is treated as 512 (the bulletin, item 31)
	constexpr uint32_t SCU_T1MD = 0x98;         // timer 1 mode (Figure 1.16, p. 11)
	constexpr uint32_t SCU_T1MD_ENB = 0x1;      // bit 0, the timer operation enable bit
	constexpr uint32_t SCU_T1MD_MD = 0x100;     // bit 8, 1: only on the lines timer 0 designates
	constexpr uint32_t SCU_IMS = 0xA0;   // Interrupt Mask Register (Figure 3.21, p. 57)
	constexpr uint32_t SCU_IST = 0xA4;   // Interrupt Status Register (Figure 3.22, p. 58)
	constexpr uint32_t SCU_AIACK = 0xA8;         // A-Bus Interrupt Acknowledge (Figure 3.23, p. 61)
	constexpr uint32_t SCU_AIACK_BYTES = 4;      // a long word (Table 3.1, p. 40)
	constexpr uint32_t SCU_AIACK_BIT = 0x1;      // bit 0, the only one Figure 3.23 names
}

// THE SCU'S REQUEST TO THE CPU (#280). What the console does, from sdk/tests/scu_mask_chg 0.1.0 (cheviman/saturn-fullset#780, 15-12-2026)
// and 0.2.0 (16-12-2026) and sdk/tests/scu_ist (#107, 04-12-2026), timer 0 on the SH-2's own vector, 4 runs a case,
// and sdk/tests/smpc_intback_when (cheviman/saturn-fullset#744, 13-12-2026), the SMPC's request polled in IST:
// - the SCU passes a source's request to the master SH-2 when its IST bit is 1 and IMS lets it through: as it rises,
//   or at the IMS write that unmasks it. Passed at that write, the bit is 0 from that moment, before the CPU takes
//   it: unmasked with SR's mask at 15 it read 0 right after the IMS write ("dir"). Passed as it rises, the bit stays
//   1 until the CPU takes the request, and the taking clears it: smpc_intback_when (cheviman/saturn-fullset#744, 13-12-2026) polled the
//   SMPC's bit with SR's mask at 15 and IMS unmasked once, before its first shot, and got 90 statuses of 90, and
//   scu_ist's handler read timer 0's bit 0. A 0 written before the CPU takes it ends that: the bit that rises again
//   is left by the taking ("bkeep", whose first rise came with SR's mask at 15 before the case's 0 write);
// - while that request waits in the SH-2, a rise of the same source is not passed again: its bit stays 1, and the
//   handler that takes the first reads it 1 ("bkeep", "bkpnw");
// - a 0 written to IST resets the bit and leaves a request already passed: "bkeep" was taken after one, and "bios"
//   was taken although the BIOS's mask change resets the bit after it unmasks (the manual's reading, #98, had it
//   taken back; the console doesn't);
// - once the CPU has taken a source, the SCU doesn't pass it again until IMS is written: "ack", taken while it waited
//   for V-BLANK with IMS written before, then reset with a 0 and risen again, was not taken (no entry with SR's mask
//   at 0, the bit 1, 4 of 4), while scu_ist's "ack", the same rise right after an IMS write, was. The BIOS's own
//   dispatcher writes IMS as it enters and leaves (Janus's ic.h has its code), so a handler set through it is never
//   held; one on the SH-2's own vector writes IMS for the next.
// The 1s write to IST changes none of it: "dirnw" and "bkpnw", without it, read as "dir" and "bkeep".
// - a DMA level's end, passed as it rises, leaves its bit at once, as a source passed at the unmasking write does:
//   sdk/tests/dma_list's dma_stale 0.3.0 and 0.4.0 (cheviman/saturn-fullset#863, US Model 2, 21-12-2026) polled the
//   bit with SR's mask at 15 and IMS unmasked after a 16-byte copy had stopped: 0 of 200 on each level, and 0 of 20
//   with the end unmasked right before the copy (#314);
// - an end the CPU hasn't taken when its level starts again isn't taken while the level runs, with SR's mask down
//   too: it and the new transfer's end are both taken after the level stops (the same discs: 2 calls in 200 of 200 on
//   each level, never with the level busy; #314).
//? Where the SCU keeps that first end is not known. The least that gives those rows is here: the start takes the
//? request back from the SH-2 (_scuDmaEndKeep), and the level's stop raises it again just before the new end
//? (_scuDmaEnd), whose bit then stands behind it until the IMS write that passes it. One end is kept, however many
//? times the level starts; an end masked in IMS stays in its bit as any source's: neither was measured.
//? Of the other sources only timer 0 was measured, and the SMPC's rise with SR's mask at 15. They all go the same
//? way here: the request is the SCU's, not the source's.
//? Whether the hold is the taken source's alone or every source's, and whether an IMS write that leaves the source
//? as it was ends it (here any IMS write does), is not measured: a disc taking timer 0 on its own vector, then
//? writing IMS unchanged, or letting timer 1 rise unmasked, would tell.
//? Why the unmasking write clears the bit at once and the rise leaves it until the taking is not known. A rise that
//? comes while the bit still stands from the pass, with no 0 between, is cleared with it by the taking here: not
//? measured. Read 0 at once, the rule this replaces (#280's first, 16-12-2026), lost the first shot's status of
//? smpc_intback_when and smpc_intback_p2md on the native (29 of 30; no status).

// Whether the SCU passes source `bit`'s request now: IMS lets it through, it has not been taken since the last IMS
// write, and its request isn't waiting in the SH-2 already. With no master SH-2 (a test's bus alone) nothing is
// passed and the bit stays.
bool saturn::SystemBus::_scuPassable(int bit, uint8_t vector)
{
	const uint32_t ims = static_cast<uint32_t>(this->_readRegBE(this->scuRegs.data(), SCU_IMS, 4));
	if((ims & SystemBus::_scuMaskBit(bit)) != 0) return false;
	if((this->scuHeld & (static_cast<uint32_t>(1) << bit)) != 0) return false;
	return this->cpuMaster && !this->cpuMaster->interruptWaiting(vector);
}

// Passes source `bit`'s request to the master SH-2 (#280). At the IMS write that unmasks it (atRise false) its IST bit
// is 0 from here; at its rise the bit stands until the SH-2 takes the request (externalInterruptTaken) or a 0 written
// to IST resets it, but for a DMA level's end, 0 from here too (#314; "THE SCU'S REQUEST TO THE CPU" above).
void saturn::SystemBus::_scuPass(int bit, uint8_t level, uint8_t vector, bool atRise)
{
	const uint32_t b = static_cast<uint32_t>(1) << bit;
	if(atRise && (b & SCU_IST_DMA_ENDS) == 0) this->scuRisePassed |= b;
	else
	{
		const uint32_t ist = static_cast<uint32_t>(this->_readRegBE(this->scuRegs.data(), SCU_IST, 4));
		this->_writeRegBE(this->scuRegs.data(), SCU_IST, ist & ~b, 4);
	}
	this->cpuMaster->requestInterrupt(level, vector);
}

// Fires an SCU interrupt: marks the status and, if the SCU passes it (_scuPassable), requests it from the SH-2 with
// its fixed level and vector.
void saturn::SystemBus::_scuIrq(int bit, uint8_t level, uint8_t vector)
{
	// IST (0xA4): interrupt STATUS register. It ALWAYS latches, whether or not
	// the interrupt is masked: the IMR only decides whether it is delivered to the SH-2, not
	// whether the event is recorded. The BIOS polls it directly (clears the IST,
	// waits, and looks at the bit) to sync with the VBlank without using interrupts,
	// so without this it keeps spinning forever. A masked source's bit is its latch: the IMS write that unmasks it
	// passes it (#280).
	uint32_t ist = this->_readRegBE(this->scuRegs.data(), SCU_IST, 4);
	this->_writeRegBE(this->scuRegs.data(), SCU_IST, (ist | (static_cast<uint32_t>(1) << bit)), 4);
	// An A-bus request's arrival takes AIACK's bit 0 to 0, with IMS bit 15 masked too (#204: the console's own CD
	// block, scu_aiack 0.2.0 on 15-12-2026, the request coming with AIACK 1 read 0 and IST bit 16 set).
	if (bit >= SCU_IST_EXTERNAL_FIRST)
	{
		const uint32_t aiack = this->_readRegBE(this->scuRegs.data(), SCU_AIACK, SCU_AIACK_BYTES);
		this->_writeRegBE(this->scuRegs.data(), SCU_AIACK, aiack & ~SCU_AIACK_BIT, SCU_AIACK_BYTES);
	}

	// The MASK of an A-Bus interrupt (IST bits 16+; the CD block is
	// external 0) is BIT 15 of the IMS: the IMS ends there, it has no bits 16-31.
	// IMS bit 15 is the A-Bus interrupt mask bit, and
	// IST bit 16 = External 0. It used to test (1 << 16) against a
	// register that does not reach that bit: the CD IRQ was ALWAYS delivered, even when
	// the game had it masked (the typical IMS 0xBFFF blocks it precisely through
	// bit 15) — CD IRQs landing in the middle of critical sections of the streaming.
	// The rise's IST bit stands until the SH-2 takes the request (_scuPass, externalInterruptTaken, #280).
	//? The A-bus interrupt acknowledge's hold (AIACK, 25FE00A8H, p. 61) is not modelled: after an A-bus interrupt is
	//? accepted the manual has A-bus interrupts ineffective until the program writes 1 to AIACK. On the console's own CD
	//? block (#204, scu_aiack 0.2.0, 15-12-2026) the request that took AIACK to 0 was still taken once with AIACK 0; a
	//? second request before a write of 1 wasn't tried, since the handler takes the request away. Here every A-bus
	//? interrupt IMS bit 15 lets through is passed.
	if(this->_scuPassable(bit, vector)) this->_scuPass(bit, level, vector, true);
}

// The IMS bit that masks an IST bit: its own, and bit 15 for the sixteen A-bus ones (IMS15 "A-Bus Interrupt Mask
// Bit", Figure 3.21, p. 57; IST31-16 the external interrupts, p. 59).
uint32_t SystemBus::_scuMaskBit(int bit)
{
	return static_cast<uint32_t>(1) << ((bit >= SCU_IST_EXTERNAL_FIRST) ? SCU_IMS_ABUS_BIT : bit);
}

// What a read of AIACK (25FE00A8H) gives: bit 0 as the program last wrote it, taken to 0 when an A-bus request comes
// (_scuIrq). The console's own CD block (#204, scu_aiack 0.2.0 from a CD-R through SAROO's switch with SS_CTRL 3000,
// 15-12-2026, both repeats): a write of 1 read 1 and one of 0 read 0, with IMS bit 15 masked or open and the request
// down; the request's arrival read 0, with IMS bit 15 masked or open, and 1 again after a write of 1. So the manual's
// read and written bit 0 (Table 3.9, p. 61) holds. SAROO in the CD block's place had read 0 after every write and 1
// only while its request was up with IMS bit 15 open (#111, 06-12-2026): its FPGA drives the A-bus line its own way,
// and the native has the console's own CD block.
//? Bits 1-31 read 0 on the console (scu_aiack 0.1.0's full reads, with SAROO); a write's other bits are not kept.
//? AIACK at power on isn't known: the console's program read 1 at its start, after the BIOS.
uint32_t SystemBus::_scuAiack()
{
	return this->_readRegBE(this->scuRegs.data(), SCU_AIACK, SCU_AIACK_BYTES) & SCU_AIACK_BIT;
}

// Takes back the requests of `bits` (IST bits) the SH-2 has not served yet (#98): a source the program masks before
// the CPU takes it (IMS: "masks interrupt when it is 1", p. 57). Returns the bits whose request was still waiting in
// the SH-2. A 0 written to IST no longer takes one back: the console's CPU still takes it (#280).
//? Masking one is the manual's reading, not measured on the console.
//? The SH-2's queue is keyed by vector: an on-chip module given one of the SCU's vectors (40H-5FH) by its VCR would
//? be taken back with it. No program is known to do that.
uint32_t SystemBus::_scuWithdraw(uint32_t bits)
{
	uint32_t waiting = 0;
	if(!this->cpuMaster) return waiting;
	for(const auto& it : this->scuInts)
	{
		const uint32_t b = static_cast<uint32_t>(1) << it.bit;
		if((bits & b) && this->cpuMaster->withdrawInterrupt(it.vec)) waiting |= b;
	}
	return waiting;
}

// The SCU's interrupt acknowledge: the SH-2 fetches the vector from the SCU when it takes the interrupt. The source is
// held from then until IMS is written (#280, "THE SCU'S REQUEST TO THE CPU" above). Its IST bit is cleared here when
// it has stood since the rise that passed the request (scu_ist's handler read 0, #107); otherwise it is left as it
// is: the unmasking IMS write cleared it, or a 0 reset it, and a rise since is still 1 at the handler's first read
// (scu_mask_chg's "bkeep").
//? The A-bus ones (vector 50H-5FH) have AIACK besides (p. 61), not modelled (#111).
//? Whether an A-bus source's IST bit is cleared too is open (cheviman/saturn-fullset#462): scu_mac no longer reads it in its handler, so
//? nothing here tells; a console disc reading IST in external 00's handler (the CD block's Q subcode), with timer 0's
//? read beside it as the control scu_ist measured, would.
void SystemBus::externalInterruptTaken(const Sh2& cpu, int32_t vector)
{
	if(&cpu != this->cpuMaster) return;
	for(const auto& it : this->scuInts)
	{
		if(static_cast<int32_t>(it.vec) != vector) continue;
		const uint32_t b = static_cast<uint32_t>(1) << it.bit;
		if((this->scuRisePassed & b) != 0)
		{
			const uint32_t ist = static_cast<uint32_t>(this->_readRegBE(this->scuRegs.data(), SCU_IST, 4));
			this->_writeRegBE(this->scuRegs.data(), SCU_IST, ist & ~b, 4);
			this->scuRisePassed &= ~b;
		}
		this->scuHeld |= b;
		return;
	}
}

// "Sprite Draw End" (bit 13): the VDP1 finished processing its command list.
// Wired by vdp1.js (this.bus.vdp1EndDraw()) when it closes the list. Game
// engines raise a flag in WRAM, start the plot and wait for the handler
// of this interrupt to clear it, so without it they keep spinning forever
// after the license screen.
// Since #146 it comes when the VDP1 fetches the list's draw end command, at the cycle the list's cost gives from the
// drawing's start (the PTMR write, or the frame change with PTM 10B): Vdp1::_drawCommands and EV_VDP1_END. What
// follows is the attempt before it, kept for its measurement.
// ✖ DELAYING THIS NOTICE BY THE COST OF THE LIST WAS TRIED, AND IT BROKE THINGS (29-07-2026).
// Do not try again along this path; the measurement and the reason are below.
//
// The idea was right and still stands: the VDP1 LIES to the game, because however heavy
// the list is, the "I'm done" always lands at the same instant of the frame. The time
// even came straight from the hardware without inventing anything — the VDP1 draws parts into the
// frame buffer 1 PIXEL per step, and the measured cost goes from 20,000 to 180,000 pixels per
// frame, i.e. from 12 to 105 lines out of 262.
//
// WHY IT CANNOT BE DONE THIS WAY: plot() does not run when the plot is triggered, it runs WHEN
// THE FRAME IS CLOSED (which is what the decoupled render architecture requires). Adding the
// cost to THAT instant does not delay the notice within the frame: it pushes it to the
// NEXT frame. Measured with health.mjs: X-Men COTA 56% -> 16% picture and X-Men VS 64% -> 12%.
// The rest did not move, which confirms it is not the number but the starting
// point — at 1 px/cycle the maximum delay was 40% of a frame, plenty of room if it were counted
// from the trigger.
//
// → For this to mean anything, the spread-out drawing has to come FIRST: the VDP1
// consuming the list across the frame from the trigger, with COPR advancing. It is the
// same debt ENDR has (see the comment in vdp1.js) and the "pseudo draw
// continuation": the three get lifted together or none does.
void saturn::SystemBus::vdp1EndDraw()   //ok, 17-07-2026
{
	this->_scuDmaPerEvent(6);   // DMA channels armed on the VDP1 end of draw
	this->_scuIrq(13, 0x2, 0x4D);
}

// The CD block asserts its interrupt (SCU external 0) when HIRQ & HIRQ_Mask. On the board (#179) the flags are its
// interface chip's and the mask the host side's (CdBoard): the same test, raised at the same moments, a host write to
// HIRQ or its mask and each time the block sets a flag (for the board, a run in which the SH-1 wrote HIRQ).
void saturn::SystemBus::_cdUpdateIrq()
{
	const uint16_t asserted = this->cdBoard ? (this->cdBoard->hirq() & this->cdBoard->hirqMask()) : (this->cdHirq & this->cdHirqMask);
	if (asserted)
		this->_scuIrq(16, 0x7, 0x50);
}

NetLink* SystemBus::_netlink() const { return this->cart ? this->cart->netlink.get() : nullptr; }

// The NetLink modem's UART (#355): a byte at one of its eight addresses, while the slot holds it and it has power.
//? Only the byte accesses the sources make are taken; a word or longword there reads as an empty slot.
uint32_t SystemBus::_netlinkRead(uint32_t a, int size)
{
	NetLink* modem = this->_netlink();
	if(!modem || !modem->powered() || size != 1 || (a & ~NETLINK_UART_SPAN_MASK) != NETLINK_UART_AT) return 0;
	const int reg = static_cast<int>((a & NETLINK_UART_SPAN_MASK) >> NETLINK_UART_STRIDE_SHIFT);
	const uint8_t value = modem->read(reg, this->plan ? this->_writerCycle() : 0, this->clockHz());
	this->_netlinkSync();
	return value;
}

void SystemBus::_netlinkWrite(uint32_t a, uint32_t value, int size)
{
	NetLink* modem = this->_netlink();
	if(!modem || !modem->powered() || size != 1 || (a & ~NETLINK_UART_SPAN_MASK) != NETLINK_UART_AT) return;
	const int reg = static_cast<int>((a & NETLINK_UART_SPAN_MASK) >> NETLINK_UART_STRIDE_SHIFT);
	modem->write(reg, static_cast<uint8_t>(value), this->plan ? this->_writerCycle() : 0, this->clockHz());
	this->_netlinkSync();
}

void SystemBus::netlinkEvent()
{
	NetLink* modem = this->_netlink();
	this->netlinkDue = -1;
	if(!modem || !this->plan) return;
	modem->run(this->plan->cycle, this->clockHz());
	this->_netlinkSync();
}

void SystemBus::_netlinkSync()
{
	NetLink* modem = this->_netlink();
	if(modem->takeInterrupt()) this->_scuIrq(NETLINK_IST_BIT, NETLINK_LEVEL, NETLINK_VECTOR);
	if(!this->plan) return;
	int64_t due = modem->nextEvent();
	if(due >= 0) due = std::max(due, this->plan->cycle + 1);
	if(due == this->netlinkDue) return;
	this->netlinkDue = due;
	if(due < 0) { this->plan->cancel(EV_NETLINK); return; }
	this->plan->scheduleIn(EV_NETLINK, due);
	this->segmentCut = true;
}

// The board (#179), made from its firmware. CD-DA goes to the SCSP's external input as the high-level block's does.
bool saturn::SystemBus::useCdBoard(const std::vector<uint8_t>& firmware, std::string& error)
{
	this->cdBoard = CdBoard::create(firmware, error);
	if(!this->cdBoard) return false;
	this->cdBoard->driveOde = &this->cdDriveOde;
	this->_buildWaits();   // the block's pages are the board's to hold (slotWait)
	this->cdBoard->audioOut = [this](const uint8_t* sector) { if(this->scspEngine) this->scspEngine->receiveCdda(sector); };
	if(this->cdReader) this->cdBoard->mount(this->cdReader);
	return true;
}

// The board's time is the native's: each scheduler segment, as cdTick for the high-level block, gives it its share
// at the SH-1's clock (CD_BOARD_SH1_HZ). A board that fails stops there, and the log says why once.
void saturn::SystemBus::cdBoardRun(int64_t cycles)
{
	if(!this->cdBoard || cycles <= 0) return;
	// The SCU's DMA goes first through the segment the board is about to run (#313): its words at the data port run the
	// board to their own cycles, and what is left of the segment runs after them.
	if(this->plan && std::any_of(this->scuDmaRuns.begin(), this->scuDmaRuns.end(), [this](const ScuDmaRun& r) { return this->_scuDmaOnPort(r); }))
		this->scuDmaCatchUp(this->plan->cycle + cycles);
	if(!this->cdBoard->advance(static_cast<uint64_t>(cycles), this->clockHz()) && !this->cdBoardFailureShown)
	{
		this->cdBoardFailureShown = true;
		std::clog << "CD block board failed: " << this->cdBoard->failure() << std::endl;
	}
	if(this->cdBoard->takeFlagWrites()) this->_cdUpdateIrq();
}

// ---------------- SCU DMA (levels 0-2) ----------------
// Each level's set registers are SCU_DXR to SCU_DXMD, SCU_DMA_LEVEL_STRIDE apart (Table 3.1, p. 40).
//
// A TRANSFER TAKES TIME (#126). The SCU has one DMA engine: a level started while another runs waits on standby and
// runs after it (p. 47), and a start factor that comes while a transfer runs is held until it ends (the bulletin,
// item 22, whose example is an H-Blank DMA too big to finish in a single line). So a transfer ends, and
// raises its end interrupt, when it has made all its writes, one a cycle: a 16-bit word on the B-bus, a long word
// elsewhere (p. 43; Figure 2.1, p. 16), the most a bus of that width moves in a cycle.
// Without it the end interrupt came in the same instant as the start. X-Men vs. Street Fighter sends its 24 KB VDP1
// list at V-Blank-OUT and its timer 0 handler, a line later, waits for that end before it starts the VDP1 (PTMR):
// the end now comes inside that wait, about 12,300 cycles on, and not before the handler.
// That game also shows what the time of a frame decides there (#126, docs/decisions.md): its main loop decodes a
// sprite stream from V-Blank-OUT on, and the timer 0 interrupt a line later lands inside the decoder in most frames.
// Its interrupt dispatcher keeps neither MACH nor MACL, and the handler's code leaves MACL at 8: when it lands
// between the decoder's MULS.W and STS MACL (an interrupt is accepted there, SH7604 Table 4.10, p. 75) an object's
// index comes out wrong and the decoded table loses objects for good, the holes in its title. Where it lands is the
// cycle the frame's work reaches, so the native hits it or not by its timing, as the console would.
//? A write a cycle is the best case: the console's figure is not measured. Mednafen's scu.inc (mednafen-git master,
//? read 29-11-2026) charges a VDP1 or VDP2 write one cycle too, calling its A-/B-bus speed "best-case", and the
//? read of work RAM-H a few cycles every 31 reads as a guess. The CPU's own write to VDP1 VRAM keeps the bus 11.12
//? cycles (bus_timing): taken for the DMA, X-Men vs. Street Fighter's intro was cut short (its 24 KB list took 75
//? lines and the game skipped from the factory scene to its demo), so the DMA does not pay the CPU's way through
//? the SCU. The read of the source is taken as overlapped with the writes, and the SCU's clock as the SH-2's. To be
//? measured on the console.
// INTO SOUND RAM A WRITE WAITS FOR THE SCSP (#206). The console measured one kind of transfer: level 2, direct, from
// work RAM-H into sound RAM (spec/sgl/records/pcm_console.txt, Saturn with SAROO, 06-12-2026: D2AD 101H, D2MD 7, the
// master counting adds from its cache from the D2EN write to the end interrupt). It took 45-47 adds for 1 or 2 bytes,
// 53-62 for 4, 70-74 for 6, 77-85 for 8, 134-142 for 16, 455-471 for 64, and 512 adds and 711-720 rounds of a loop
// for 1,024: a start of some thirty cycles and some thirteen a 16-bit write, where the best case above gave 0, 1, 1,
// 2, 5, 29 and 509 adds. The SCSP's manual says why a write is that slow: the SCSP takes the address and data into its
// buffer and holds the ready signal until its internal processing has ended (ST-077-R2 3.1, caution (2), p. 18), and
// that processing is a sound memory access, one of 128 memory cycles a sample (22.68 us), which the sound generator,
// the DSP, the refresh and the SCSP's DMA come before (3.2, Figure 3.2, pp. 19-20). Neither manual gives the cycles,
// so the two figures are the console's: a start and a write a straight line through the counts, whole cycles on the
// native's clock, fitted on 1 to 64 bytes alone, with the console disc's own code where it had it (the add after the
// D2EN write, its loop 4 bytes into a cache line: emu/tests/scu/dma_sound_count.cpp). Every pair that puts each of
// those sizes in the console's range there has a start of 34 or 35 cycles and a write of 13.19 to 13.49 (the 4-byte
// case, 77-85, low against the others, holds every pair to its edge); 34 and 13.47 sit nearest the ranges' middles.
// Without them SGL's PCM stops a program when its sound ends with a piece of 1 to 6 bytes: the end interrupt was taken
// before SGL began to wait for it (cheviman/saturn-fullset#399).
//? 1,024 bytes do not fit at the manual's minimum. The pair puts them at 6,930 cycles from the D2EN write; the console
//? counted 512 adds and 711-720 rounds of a 6-instruction loop (MOV.L of the flag, TST, BF, ADD, CMP/HS, BF), 8
//? states a round at least (SH7604 tables 2.12-2.16, pp. 33-39: BF taken 3, the rest 1), so 6,200-6,272 cycles: the
//? model is 650-730 cycles (some 11%) long there. At 9 states a round the console's count is 6,911-6,992 and the
//? model is inside. Note 2 under the tables (p. 32) adds states when TST uses the register MOV.L just loaded and when
//? the flag's read contends with a fetch, without a number: that extra, not measured, is the difference, and the pair
//? is not moved for it. A console run that times the loop alone would settle it.
//? The count does not separate the start, the writes and the interrupt's way to the master: here it is all the
//? start's and the writes'. Not measured, so left at the best case: the other levels, an indirect transfer, another
//? source (the A-bus, the CD block), the other B-bus chips and work RAM-H as the destination (#109's level-2 64-byte
//? work RAM-H to VDP2 VRAM took 31 FRT ticks of 8 cycles on disc 0.2.0, handler dispatch included: not fitted). Not
//? modelled: the sound generator's, the DSP's and the 68000's memory cycles (the probe ran with none) and the phase
//? of the SCSP's memory cycles, which a run's few adds of spread on the console may be; the SH-2 clock the probe ran
//? at (320 or 352 mode: the figures are in SH-2 cycles and the SCSP's clock is its own).
// THE DATA MOVES AS THE TIME PASSES (#145). A transfer is kept with its cursor (ScuDmaRun) and makes its writes as the
// system clock reaches them: each long word is read from the source and written when the engine's time gets to it,
// and an indirect table's entry is read when the engine gets to it. Before, the whole transfer was copied in the
// instant it started and only its end was dated: an indirect table without its last entry was read up to a host limit
// of 65,536 entries of up to 1 Mbyte each, 17,179,869,184 long words in one cycle of the machine, and no frame ended
// for minutes (cheviman/saturn-fullset#377's control). The table now ends only at its last entry (the bulletin, item 25), and a table that
// never ends keeps the engine busy while the machine goes on. Each write takes #126's time, so a transfer ends, and
// raises its end interrupt, on the same cycle as before: an event is due at the end of every stretch (a direct
// transfer, an indirect entry), and the data moves in between at least every SCU_DMA_SLICE_CYCLES.
//? What a program reads in the middle: here the writes made up to the last event (the data moves at most
//? SCU_DMA_SLICE_CYCLES apart, a host grain: the console moves it a write at a time), and the address registers keep
//? what the program wrote until the end, when the update bits write theirs. The console's registers in the middle
//? are not measured.
// A LEVEL'S SET REGISTERS ARE TAKEN WHEN IT STARTS, and it waits on standby with them (p. 47; the bulletin, item 22).
// X-Men: Children of the Atom starts level 0 every ~25 cycles with new DxR and DxW, 0x80 bytes into VDP1 VRAM each
// (64 B-bus writes), so up to six transfers wait behind the one being made; read when the engine got to them they all
// took the last start's registers and the title screen lost its pictures (probe of 02-12-2026, the first version of
// #145). The console draws it, so each start keeps its own. An indirect table's entries are read when reached.
//? Whether the console holds the CPU's register write until the level is free instead (item 08 holds the CPU off the
//? buses a DMA uses) is not measured; the data comes out the same. With an update bit, a start made while the same
//? level is still on standby reads the address the program wrote, not the one the earlier transfer will end at.
//? A table entry's read takes no time here, as before: only the writes are counted.
//? Not modelled either: the priorities between levels (Figure 3.12, p. 48: a higher level stops a lower one, here
//? they run in the order they started), item 35's level 2 started during level 1, the CPU held off the A-bus and
//? the B-bus while a DMA uses them (item 08), the CPUs' own work RAM-H accesses against the DMA's, and the DMA status
//? register (p. 48; item 13 deletes it).

// The transfer byte number. 0 is not "transfer nothing": it is the maximum (Technical Bulletin cheviman/saturn-fullset#39, 06-05-1996):
// in direct mode 100000H bytes for level 0 and 1000H for levels 1 and 2, whose D1C/D2C have 12 bits (p. 42), and in
// an indirect table's entry 100000H for every level, whose byte number has 20 bits there (#98).
// The two rules are needed together, because masking turns a request for the exact maximum into 0: asking for 0x1000
// bytes through level 1 gives 0x1000 & 0xFFF = 0, and taking it literally leaves the transfer as nothing. That is how
// Sega Rally's GRAY SKY was taken down (24-07-2026): the game switches to CRMD=1 (2048 colors) and sends DMAs to Color
// RAM with cnt=0 (the whole CRAM, 4096 bytes = 2048 colors); they ran moving 0 bytes, the new palette never arrived
// and the old one from CRMD=0 stayed, with the upper half as a pure mirror of the lower one.
uint32_t SystemBus::_scuDmaCount(int channel, uint32_t raw, bool indirect)
{
	const bool wide = indirect || channel == 0;
	const uint32_t n = raw & (wide ? SCU_D0C_MASK : SCU_D12C_MASK);
	if(n != 0) return n;
	return wide ? SCU_D0C_MAX : SCU_D12C_MAX;
}

// The writes one step of a stretch makes: its long word (or the bytes left at the end) as the destination's bus takes
// them. The unit of the write is the bus's (#98):
//   - the B-bus (VDP1, VDP2, SCSP): 16 bits, and DxWA is added after each one, "always effective when writing data to
//     the B-Bus" (p. 43). It is how the manual's example rewrites one word of each of 32 VDP1 command tables 20H apart
//     with the add value 105H (Figure 2.10, p. 26), and why the bulletin asks 001B (2 bytes) of a B-bus transfer that
//     updates its write address (item 19).
//   - everywhere else a long word (Figure 2.1, p. 16), 4 bytes on: DxWA's value is 010B for writes to any target other
//     than the A-Bus or B-Bus, and the manual's own direct example writes work RAM-H with 101H (p. 21). In the A-bus's
//     CS2 space 000B, nothing added, is effective too (p. 43).
//? DxWA in CS2 other than 000B and 010B: "effective only for 000B or 010B" (p. 43) does not say what the rest do;
//? here they add 4.
//
// THE LAST STRETCH GOES BYTE BY BYTE when the count is not a multiple of 4: if the start and end addresses are
// not on long-word boundaries, the hardware falls back to byte-level access (Figure 2.1, p. 16).
// Before, the loop advanced 4 at a time until it PASSED cnt, so with a count of 6 it wrote 8 bytes: it clobbered up to
// 3 bytes beyond the requested block. Measured with diag/scu-dma-alignment.mjs over 2,000 frames: Virtua Fighter 2 sends
// 875 transfers with an unaligned count (34.11 % of its own), SF Alpha 74 unaligned destinations and Sonic 3D 5
// sources and 6 counts.
//? What is still not modeled is the STARTING edge: if `src` or `dst` are not aligned, the hardware would do the first
//? bytes loose and here an unaligned long is read/written. It is left like that because the result matches unless the
//? access crosses a region boundary of the memory map, and that cannot be resolved without modeling the DMA's buffer.
//? Where an update register is left after a count that is not a multiple of 4 is not stated: here the read address
//? moves by the count, and the write address by what was written (a lone last byte on the B-bus does not move it).
//
// WORK RAM-H WITH A WRITE ADD OF 2 (DxWA 001B) DOES NOT COPY WHOLE (#272). Table 3.3 asks 010B for any destination off
// the A-bus and the B-bus (p. 43), though the manual's own direct example writes work RAM-H with 101H (p. 21): the two
// disagree, and the console decides. On the console (spec/sgl/system.md, slTransferEntry, cheviman/saturn-fullset#772 and cheviman/saturn-fullset#773, 14-12-2026:
// level 2, indirect, D2AD 0101H, from VDP2 VRAM to a long-word boundary in work RAM-H, counts 1 to 8, each read as a
// CRC of the 32 bytes around its destination) 1 to 4 bytes arrived whole, and with 5 to 8 the bytes past the fourth
// landed over the destination's first four while the long word after it kept its guard (8 bytes left only the
// source's bytes 4 to 7 there). Of 256 ways of copying tried, one gives the four counts' CRCs: each long word written
// at its address rounded down to 4, the address moving 2 bytes a long word. Here so: the long word goes to the write
// address with its two low bits cleared, the bytes of a last part long word in their places in it (bytes 4 to 6 of a
// 7-byte copy over bytes 0 to 2), and the address moves 2. The writes, and so the time, are the same as before.
// Before, the native ignored the add there and copied exactly what was asked.
// A DESTINATION OFF A LONG WORD (#281): the source's bytes go out in order, each to its own place in the long word
// it falls in as if the copy were exact, and the long words are counted by the destination's places: each one the
// copy begins moves the address 2, and its bytes go to that address rounded down to 4. The bytes of a long word the
// copy doesn't reach are left. On a long-word boundary this is #272's rule above, untouched. The console's rows, the
// disc sdk/tests/scu_dma_off 0.1.0 (Sebas's photo, 16-12-2026; level 2, D2AD 0101H, from VDP2 VRAM, the 12 bytes from
// the destination's long word, A5H the guard, source byte i reading 10H + i; source off, destination off, count):
// 2 2 2 a5a51213 (cheviman/saturn-fullset#773's probe, VDP2's vertical counter, the same), 0 2 2 a5a51011, 2 0 2 1213a5a5, 0 1 1 a510a5a5,
// 0 3 1 a5a5a510, 2 2 4 a5a51213 1415a5a5, 0 2 4 a5a51011 1213a5a5, 2 2 6 a5a51213 14151617, and 0 2 8 a5a51011
// 16171415: there the second long word, 12131415 at the address moved 2, takes the third's 1617 over its first
// two bytes, that long word's address being the start moved 4 and rounded down. The direct mode gave the indirect's
// bytes (0 0 8, 2 2 2). The native before read the source in long words from the start and put them at the address
// moved 2 a long word (a5a51213 1617a5a5 and a5a51011 14151617 for the last two).
//? Not run on the console: a destination 1 or 3 past a long word with bytes past that long word (here the next one
//? goes to the start moved 2: for 1 past that is the first long word again); more than 8 bytes off a long word; the
//? other levels; a source off VDP2 VRAM (VDP1, sound RAM, the A-bus) the same. The write address an update bit
//? leaves is the start plus 2 a step of 4 bytes: not measured either.
//? The other adds into work RAM-H (000B, 011B to 111B) and add 2 into the A-bus are not measured: one long word after
//? the other, as before. The 2-byte rule reads as an address that moves by the add and drops its two low bits on a
//? long word's write, which would put 000B's long words on one address and leave gaps from 011B up; not run, so not
//? modelled.
uint64_t SystemBus::_scuDmaStepWrites(const ScuDmaRun& r)
{
	const uint32_t inLong = std::min(r.cnt - r.done, SCU_LONG);
	if(r.bBus) return inLong / SCU_BBUS_UNIT + inLong % SCU_BBUS_UNIT;
	return inLong == SCU_LONG ? 1 : inLong;
}

// The transfer the console measured (#206, the DMA section's head): level 2, direct, from work RAM-H into sound RAM.
// The destination is where the next write goes, so a transfer that runs out of sound RAM goes on at the best case.
bool SystemBus::_scuDmaToSound(const ScuDmaRun& r)
{
	return r.level == SCU_DMA_SOUND_LEVEL && !(r.mode & SCU_DXMD_MOD)
		&& r.srcStart >= SCU_WRAM_H_FIRST && r.srcStart < SCU_WRAM_H_END
		&& r.dst >= SCU_SOUND_RAM_FIRST && r.dst < SCU_SOUND_RAM_END;
}

// The cycles of a transfer into sound RAM's first `writes` writes, from the first one's start: a 16-bit write each
// SCU_DMA_SOUND_WRITE_HUNDREDTHS, the fraction carried from one write to the next.
static int64_t scuDmaSoundCycles(uint64_t writes)
{
	return static_cast<int64_t>(writes * SCU_DMA_SOUND_WRITE_HUNDREDTHS / SCU_HUNDREDTHS);
}

// The B-bus writes a transfer has made after `done` bytes: a word every 2 bytes, and a last lone byte one more.
static uint64_t scuDmaBusWrites(uint32_t done)
{
	return (static_cast<uint64_t>(done) + SCU_BBUS_UNIT - 1) / SCU_BBUS_UNIT;
}

// The cycles the stretch's next step takes: its writes, a write a cycle (#126), or into sound RAM at its own figure.
int64_t SystemBus::_scuDmaStepCycles(const ScuDmaRun& r)
{
	const uint64_t writes = _scuDmaStepWrites(r);
	if(!_scuDmaToSound(r)) return static_cast<int64_t>(writes * SCU_DMA_WRITE_CYCLES);
	const uint64_t made = scuDmaBusWrites(r.done);
	return scuDmaSoundCycles(made + writes) - scuDmaSoundCycles(made);
}

// The cycles the stretch still takes: its whole long words and the bytes at its end, a write a cycle (#126), or into
// sound RAM at its own figure (#206).
int64_t SystemBus::_scuDmaStretchLeft(const ScuDmaRun& r)
{
	if(_scuDmaToSound(r)) return scuDmaSoundCycles(scuDmaBusWrites(r.cnt)) - scuDmaSoundCycles(scuDmaBusWrites(r.done));
	const uint32_t left = r.cnt - r.done;
	const uint32_t tail = left % SCU_LONG;
	const uint64_t perLong = r.bBus ? SCU_LONG / SCU_BBUS_UNIT : 1;
	const uint64_t tailWrites = r.bBus ? tail / SCU_BBUS_UNIT + tail % SCU_BBUS_UNIT : tail;
	return static_cast<int64_t>(((left / SCU_LONG) * perLong + tailWrites) * SCU_DMA_WRITE_CYCLES);
}

// Makes one step of the stretch: reads its long word from the source and writes it.
void SystemBus::_scuDmaStep(ScuDmaRun& r)
{
	const uint32_t inLong = std::min(r.cnt - r.done, SCU_LONG);
	const uint32_t val = this->readLong(r.src);
	if(r.bBus)
	{
		uint32_t k = 0;
		// The long word goes out from its most significant byte (the bus is big-endian).
		for(; inLong - k >= SCU_BBUS_UNIT; k += SCU_BBUS_UNIT)
		{
			this->writeWord(r.dst, (val >> (16 - k * 8)) & 0xFFFF);
			r.dst += r.writeAdd;
		}
		if(inLong - k == 1) this->writeByte(r.dst, (val >> (24 - k * 8)) & 0xFF);
	}
	else if(r.step == SCU_STEP_WRAMH_ADD2)
	{
		// #272, #281: into work RAM-H with DxWA 001B each byte goes to its place in the destination's long word it
		// falls in, and that long word to the start moved 2 for each one begun before it, rounded down to 4 (the
		// rule's head, above _scuDmaStepWrites). The steps are 4 source bytes each, so the start is the write address
		// less 2 a step made.
		const uint32_t start = r.dst - r.writeAdd * (r.done / SCU_LONG);
		const uint32_t place = start & (SCU_LONG - 1);
		if(place == 0 && inLong == SCU_LONG) this->writeLong(r.dst & ~(SCU_LONG - 1), val);
		else for(uint32_t k = 0; k < inLong; k++)
		{
			const uint32_t i = r.done + k;
			const uint32_t begun = (place + i) / SCU_LONG;
			const uint32_t at = ((start + begun * r.writeAdd) & ~(SCU_LONG - 1)) + ((place + i) & (SCU_LONG - 1));
			this->writeByte(at, (val >> (24 - k * 8)) & 0xFF);
		}
		r.dst += r.writeAdd;
	}
	else
	{
		if(inLong == SCU_LONG) this->writeLong(r.dst, val);
		else for(uint32_t k = 0; k < inLong; k++) this->writeByte(r.dst + k, (val >> (24 - k * 8)) & 0xFF);
		r.dst += r.step == SCU_STEP_WRITTEN ? inLong : 0;
	}
	r.src += r.readAdd;
	r.done += inLong;
}

// Sets the stretch to come: the bus its writes go to and how a long word's write moves the write address, both from
// where the stretch starts.
void SystemBus::_scuDmaStretch(ScuDmaRun& r, uint32_t src, uint32_t dst, uint32_t cnt)
{
	if(alertHook && dst >= 0x05C00000 && dst < 0x05C80000) alertHook("dma-write", dst, cnt, "SCU DMA");
	r.src = src;
	r.dst = dst;
	r.cnt = cnt;
	r.done = 0;
	r.bBus = (dst >= SCU_BBUS_FIRST && dst < SCU_BBUS_END) ? 1 : 0;
	const bool cs2 = dst >= SCU_CS2_FIRST && dst < SCU_CS2_END;
	const bool wramH = dst >= SCU_WRAMH_FIRST && dst < SCU_WRAMH_END;
	if(cs2 && r.writeAdd == 0) r.step = SCU_STEP_NONE;
	else if(wramH && r.writeAdd == SCU_DXWA_2_BYTES) r.step = SCU_STEP_WRAMH_ADD2;
	else r.step = SCU_STEP_WRITTEN;
}

// Reads an indirect table's next entry, at the time the engine gets to it: DxW holds the table's address (p. 41), and
// its entries are read until the one whose read address has bit 31 set (the bulletin, item 25), with no other end.
//? Item 25 asks the table to start on a boundary of its size's power of two; what a table that does not does is not
//? stated: it is read where it is.
void SystemBus::_scuDmaEntry(ScuDmaRun& r)
{
	const uint32_t eCnt = this->readLong(r.table + SCU_IND_COUNT);
	const uint32_t eDst = this->readLong(r.table + SCU_IND_WRITE);
	const uint32_t eSrc = this->readLong(r.table + SCU_IND_READ);
	r.table += SCU_IND_ENTRY_BYTES;
	r.lastEntry = (eSrc & SCU_IND_END) ? 1 : 0;
	this->_scuDmaStretch(r, eSrc & SCU_ADDR_MASK, eDst & SCU_ADDR_MASK, this->_scuDmaCount(r.level, eCnt, true));
	if(this->_scuDmaPairRefused(r.src, r.dst)) this->_scuDmaHold(r);
}

// An indirect entry the engine can't make holds it, and the master CPU with it. Measured on the console with #109's
// disc sdk/tests/scu_dma_illegal 0.3.0 (06-12-2026): an indirect transfer of one entry from work RAM-L to VDP2 VRAM,
// which made direct raises the illegal interrupt (0.2.0's lwr-v2), raised no interrupt the disc saw and never let it
// out of its wait loop: the back colour the CPU writes stayed on the one it wrote before DxGO, though the same disc's
// time-out control (c-to) timed out and went on. The indirect work RAM-H to work RAM-H is the same hold (0.4.0's i-in,
// 08-12-2026: the colour before DxGO, not a handler's). The bulletin's item 24 says indirect mode raises no illegal
// interrupt.
// So here: nothing of the entry is written, no end and no illegal interrupt, the level stays in operation (DSTA), the
// transfers on standby behind it never begin, and the master stops for good (as a TAS.B the console hangs on, #46).
//? The pairs are the direct rule's (_scuDmaPairRefused): indirect work RAM-L read and work RAM-H to work RAM-H are
//? measured; VDP1 to VDP2 and work RAM-L written are not (disc 0.4.0's A and B, #216). Whether the slave SH-2 and the
//? master's cache hits go on (an SCU that keeps the CPU bus would stop the CPUs' external accesses, not their cache),
//? whether the hold ever ends, and whether the entries before a held one are made, are not measured either (#216):
//? only the master stops, at once.
void SystemBus::_scuDmaHold(ScuDmaRun& r)
{
	r.held = 1;
	if(alertHook) alertHook("dma-bad-transfer", r.dst, r.cnt, "an indirect SCU DMA entry between areas the engine refuses: the engine and the master are held");
	if(this->cpuMaster) this->cpuMaster->halted = true;
}

// A level starts: its set registers are taken now, whenever the engine gets to it (see the section's header). A direct
// transfer's stretch is set here; an indirect one keeps its table's address, whose entries are read when reached.
void SystemBus::_scuDmaLatch(ScuDmaRun& r)
{
	const uint32_t base = static_cast<uint32_t>(r.level) * SCU_DMA_LEVEL_STRIDE;
	const uint32_t dst  = this->_readRegBE(this->scuRegs.data(), base + SCU_DXW, 4);
	const uint32_t cnt  = this->_readRegBE(this->scuRegs.data(), base + SCU_DXC, 4);
	const uint32_t add  = this->_readRegBE(this->scuRegs.data(), base + SCU_DXAD, 4);
	const uint32_t src  = this->_readRegBE(this->scuRegs.data(), base + SCU_DXR, 4);
	r.mode = this->_readRegBE(this->scuRegs.data(), base + SCU_DXMD, 4);

	static constexpr uint32_t WRITE_ADD_BYTES[SCU_DXWA_MASK + 1] = {0, 2, 4, 8, 16, 32, 64, 128};   // Table 3.3, p. 43
	r.readAdd = (add & SCU_DXRA) ? SCU_DXRA_BYTES : 0;
	r.writeAdd = WRITE_ADD_BYTES[add & SCU_DXWA_MASK];
	// DxRA 0 reads the same address every time, from work RAM-H too: the bulletin's item 16 allows it only in the A-bus
	// I/O area, and the console (#109's disc 0.2.0, ra0-hv, 06-12-2026) ended it and wrote the first long word 16 times.
	// A VDP2 VRAM read (the bulletin's item 02) is made as asked: the console ended it and copied it (0.2.0's v2r-h).
	// What the engine refuses is _scuDmaIllegal's.
	// An A-bus write (the bulletin's item 01) is made as asked: the console ended it, direct and indirect, to the A-bus's
	// dummy region (#109's disc 0.3.0, abw-d and abw-in, 104 FRT ticks of 8 cycles against 30 to 34 to the B-bus).
	//? What it wrote there is not read back; the A-bus's write time is not taken: a write a cycle here.
	r.srcStart = src & SCU_ADDR_MASK;
	if(r.mode & SCU_DXMD_MOD) r.table = dst & SCU_ADDR_MASK;
	else
	{
		// Direct: one transfer of DxC bytes from DxR to DxW (p. 18).
		r.lastEntry = 1;
		this->_scuDmaStretch(r, src & SCU_ADDR_MASK, dst & SCU_ADDR_MASK, this->_scuDmaCount(r.level, cnt, false));
	}
}

// Whether the engine refuses a transfer it is handed with the DMA-illegal interrupt (IST bit 12, the interrupt for
// a DMA transfer the parameters do not allow, p. 33). Measured on the console with #109's disc
// sdk/tests/scu_dma_illegal, direct transfers of 64 bytes on level 2: each refused one raised the illegal interrupt
// and no end interrupt and wrote nothing (its destination kept all 16 long words); each other one ended and was copied.
//   - refused: work RAM-H to work RAM-H (0.1.0, 04-12-2026, and 0.2.0's i-hh, 06-12-2026); VDP1 VRAM to VDP2 VRAM
//     (i-v1v2); work RAM-L to VDP2 VRAM and VDP1 VRAM to work RAM-L (lwr-v2, lww-v1: the bulletin's item 04).
//   - made: work RAM-H to VDP2 VRAM, VDP1 VRAM to work RAM-H, VDP2 VRAM to work RAM-H, and DxRA 0 from work RAM-H.
// So the rule here: work RAM-L at either end, or both ends on one bus, work RAM-H's or the B-bus.
//? Both ends on the B-bus is one pair measured, VDP1 to VDP2, taken for the whole B-bus (VDP1 to VDP1, the sound
//? RAM) because the two pairs measured on one bus, one on each bus, were both refused. An A-bus to A-bus transfer,
//? and the CPU bus's other areas (the BIOS ROM, the backup RAM), are not measured: made as asked.
// An indirect transfer raises no illegal interrupt (the bulletin's item 24): an entry with a refused pair holds the
// engine and the master instead (_scuDmaHold, measured on 0.3.0).
//? When the illegal interrupt rises is not measured (24 to 26 FRT ticks of 8 cycles from DxGO to its handler on
//? 0.2.0, against 31 to 37 to a legal transfer's end): here when the engine gets to the transfer. Nor whether the
//? update bits write DxR and DxW then: here they don't (#216).
bool SystemBus::_scuDmaIllegal(const ScuDmaRun& r) const
{
	return !(r.mode & SCU_DXMD_MOD) && this->_scuDmaPairRefused(r.src, r.dst);
}

// The pairs the engine can't make: work RAM-L at either end, both ends in work RAM-H, both on the B-bus (the measure
// is _scuDmaIllegal's). Direct, the illegal interrupt; an indirect entry, the hold (_scuDmaHold).
bool SystemBus::_scuDmaPairRefused(uint32_t src, uint32_t dst) const
{
	const auto in = [](uint32_t a, uint32_t first, uint32_t end) { return a >= first && a < end; };
	const bool srcWramL = in(src, SCU_WRAML_FIRST, SCU_WRAML_END), dstWramL = in(dst, SCU_WRAML_FIRST, SCU_WRAML_END);
	const bool srcWramH = in(src, SCU_WRAMH_FIRST, SCU_WRAMH_END), dstWramH = in(dst, SCU_WRAMH_FIRST, SCU_WRAMH_END);
	const bool srcB = in(src, SCU_BBUS_FIRST, SCU_BBUS_END), dstB = in(dst, SCU_BBUS_FIRST, SCU_BBUS_END);
	return srcWramL || dstWramL || (srcWramH && dstWramH) || (srcB && dstB);
}

// The engine gets to a level's transfer: an indirect one reads its table's first entry.
// A transfer into sound RAM first waits its start (#206).
void SystemBus::_scuDmaBegin(ScuDmaRun& r)
{
	r.begun = 1;
	if(r.mode & SCU_DXMD_MOD) this->_scuDmaEntry(r);
	if(_scuDmaToSound(r)) r.at += SCU_DMA_SOUND_START_CYCLES;
}

// The transfer has made its last write: the update bits and the end interrupt.
// The update bits (p. 21, step 7; Figure 2.7): with the bit at 1 the register keeps the address the transfer ended at,
// so the next start goes on from there; at 0 it keeps the one the program wrote (#98). In indirect mode the write
// address update bit chooses where the next start reads its table: saved, the same table again; updated, the address
// after this one's last entry (p. 23, "updated at 6000024H" after three entries), and DxR "has no meaning" (p. 41):
// its update bit leaves it alone.
void SystemBus::_scuDmaFinish(const ScuDmaRun& r)
{
	const uint32_t base = static_cast<uint32_t>(r.level) * SCU_DMA_LEVEL_STRIDE;
	const bool indirect = (r.mode & SCU_DXMD_MOD) != 0;
	const uint32_t srcEnd = (!indirect && r.readAdd) ? r.srcStart + r.cnt : r.srcStart;
	const uint32_t dstEnd = indirect ? r.table : r.dst;
	if(r.mode & SCU_DXMD_RUP) this->_writeRegBE(this->scuRegs.data(), base + SCU_DXR, srcEnd & SCU_ADDR_MASK, 4);
	if(r.mode & SCU_DXMD_WUP) this->_writeRegBE(this->scuRegs.data(), base + SCU_DXW, dstEnd & SCU_ADDR_MASK, 4);
	this->_scuDmaEnd(r.level);
}

// The engine up to `now`: the front transfer makes the writes whose time has come, a stretch after another, and one
// that has made its last ends (its end interrupt now, on its cycle: an event is due there, see _scuDmaSchedule), and the
// next one on standby begins where it ended. With `now` at INT64_MAX (a bus without the system clock) every transfer
// is made whole: an indirect table without its last entry never returns there, and only a test's rig runs that way.
// A write of the transfer's may start a level (a DMA into the SCU's own registers, a VDP1 end of draw): _scuDma then
// only puts it behind, and this loop runs it. So the front transfer is worked on as a copy, put back where it waits.
void SystemBus::_scuDmaAdvance(int64_t now)
{
	if(this->scuDmaAdvancing) return;
	this->scuDmaAdvancing = true;
	const Initiator before = this->initiator;
	this->initiator = Initiator::SCU_DMA;
	while(!this->scuDmaRuns.empty())
	{
		ScuDmaRun r = this->scuDmaRuns.front();
		if(r.held) break;   // never moves again (_scuDmaHold)
		if(!r.begun)
		{
			if(r.at > now) break;
			this->_scuDmaBegin(r);
			if(r.held)
			{
				this->scuDmaRuns.front() = r;
				break;
			}
			if(this->_scuDmaIllegal(r))
			{
				if(alertHook) alertHook("dma-bad-transfer", r.dst, r.cnt, "an SCU DMA between areas the engine refuses (the DMA-illegal interrupt)");
				// Refused: nothing is written and no end interrupt; the next transfer on standby begins now.
				this->scuDmaRuns.erase(this->scuDmaRuns.begin());
				if(!this->scuDmaRuns.empty() && this->scuDmaRuns.front().at < r.at) this->scuDmaRuns.front().at = r.at;
				this->_scuDmaEndReturn(r.level);
				this->_scuIrq(SCU_IST_DMA_ILLEGAL_BIT, SCU_DMA_ILLEGAL_LEVEL, SCU_DMA_ILLEGAL_VECTOR);
				continue;
			}
		}
		bool waits = false;
		for(;;)
		{
			while(r.done < r.cnt)
			{
				const int64_t cost = this->_scuDmaStepCycles(r);
				if(now != INT64_MAX && r.at + cost > now) { waits = true; break; }
				if(this->cdBoard && now != INT64_MAX)
				{
					if(!this->_scuDmaBoardStep(r, now) || r.at + cost > now) { waits = true; break; }
				}
				this->_scuDmaStep(r);
				r.at += cost;
			}
			if(waits || r.lastEntry) break;
			this->_scuDmaEntry(r);
			if(r.held) { waits = true; break; }
		}
		if(waits)
		{
			this->scuDmaRuns.front() = r;
			break;
		}
		this->scuDmaRuns.erase(this->scuDmaRuns.begin());
		if(!this->scuDmaRuns.empty() && this->scuDmaRuns.front().at < r.at) this->scuDmaRuns.front().at = r.at;
		this->_scuDmaFinish(r);
	}
	this->scuDmaAdvancing = false;
	this->initiator = before;
	// A DSP DMA command waiting behind the engine's transfers (#250, scu.cpp's step) goes when the last has ended. The
	// DSP asking from inside its own run (_scuDmaBusy) goes on by itself.
	if(this->scuDmaRuns.empty() && this->scuDsp && this->scuDsp->dmaWaiting() && !this->scuDspAdvancing)
		this->_scuDspRun(this->plan ? std::min(now, this->plan->cycleAlive()) : 0);
}

// Whether the engine has a level's transfer in operation or on standby now (#250): a DSP DMA command waits behind it.
// The writes owed up to now land first (scuDmaCatchUp), so a transfer whose last write is due by now has ended. A held
// transfer (_scuDmaHold) never ends, and the DSP's DMA behind it waits for good, as the levels on standby behind it.
// A bus without the system clock makes every transfer whole at its start (_scuDma): it is never busy.
bool SystemBus::_scuDmaBusy()
{
	if(!this->plan) return false;
	this->scuDmaCatchUp(this->plan->cycleAlive());
	return !this->scuDmaRuns.empty();
}

// How far ahead the DSP's next effect is looked for, in commands: a host grain, not the hardware's. A program further
// from it than this has its event there, and looks again.
static constexpr int SCU_DSP_LOOK_AHEAD = 512;

// The SCU DSP's program up to `now`, a command every two SH-2 cycles (#224, scu.cpp's advance).
void SystemBus::_scuDspAdvance(int64_t now)
{
	if(this->scuDspAdvancing) return;
	this->scuDspAdvancing = true;
	const Initiator before = this->initiator;
	this->initiator = Initiator::SCU_DSP;
	this->scuDsp->advance(now);
	this->initiator = before;
	this->scuDspAdvancing = false;
}

void SystemBus::_scuDspCatchUp()
{
	if(this->plan && this->scuDsp) this->_scuDspAdvance(this->plan->cycleAlive());
}

// The DSP's event at its next effect: a DMA command or an END land on their cycle, and T0 falls on its own.
void SystemBus::_scuDspSchedule()
{
	if(!this->plan || this->scuDspAdvancing) return;
	const int64_t due = this->scuDsp->nextEffect(SCU_DSP_LOOK_AHEAD);
	if(due == INT64_MAX)
	{
		this->plan->cancel(EV_SCU_DSP);
		return;
	}
	this->plan->scheduleIn(EV_SCU_DSP, due);
	this->segmentCut = true;
}

// The program started by a PPAF write, or its DMA command set free by the SCU's DMA engine, at `now`.
void SystemBus::_scuDspRun(int64_t now)
{
	if(!this->plan)
	{
		// A test's rig with no system clock: whole, capped, so a program with no END returns.
		const Initiator before = this->initiator;
		this->initiator = Initiator::SCU_DSP;
		this->scuDsp->execute(0x10000);
		this->initiator = before;
		return;
	}
	// A command set free of its wait is no longer on standby: T0 reads 0 until it runs, at its own time (it finds the
	// engine busy again otherwise, and waits again).
	if(this->scuDsp->dmaWaiting()) this->scuDsp->_setBit(PCP_T0, false);
	this->scuDsp->at = std::max(this->scuDsp->at, now);
	this->_scuDspAdvance(now);
	this->_scuDspSchedule();
}

void SystemBus::scuDspEvent()
{
	if(!this->plan) return;
	this->_scuDspAdvance(this->plan->cycle);
	this->_scuDspSchedule();
}

// The next time the engine must move: the front stretch's end, or SCU_DMA_SLICE_CYCLES on, whichever comes first, so
// an end lands on its cycle and the data moves while a long stretch runs.
void SystemBus::_scuDmaSchedule(int64_t now)
{
	if(this->scuDmaRuns.empty() || this->scuDmaRuns.front().held) return;
	const ScuDmaRun& r = this->scuDmaRuns.front();
	const int64_t due = r.begun ? r.at + this->_scuDmaStretchLeft(r) : r.at;
	this->plan->scheduleIn(EV_SCU_DMA, std::min(due, now + SCU_DMA_SLICE_CYCLES));
	// The master is running a segment that may end past this: it is cut where the event is (stepsBlock).
	this->segmentCut = true;
}

// Starts a level's DMA (0, 1 or 2): clears its start bit and puts its transfer on the engine, behind the ones it is
// making (one engine, p. 47).
void SystemBus::_scuDma(int channel)
{
	const uint32_t base = static_cast<uint32_t>(channel) * SCU_DMA_LEVEL_STRIDE;
	// The go bit (DxGO) is cleared when the transfer starts.
	//? DxEN is write-only (p. 45): what a read of it gives is not stated.
	const uint32_t en = this->_readRegBE(this->scuRegs.data(), base + SCU_DXEN, 4);
	this->_writeRegBE(this->scuRegs.data(), base + SCU_DXEN, en & ~SCU_DXEN_GO, 4);

	ScuDmaRun run{};
	run.level = channel;
	const int64_t now = this->plan ? this->_writerCycle() : 0;
	run.at = now;
	this->_scuDmaLatch(run);
	// Started by a write of the engine's own: it goes behind, and the engine's loop gets to it (_scuDmaAdvance).
	if(this->scuDmaAdvancing)
	{
		this->_scuDmaEndKeep(channel);
		this->scuDmaRuns.push_back(run);
		return;
	}
	// A bus without the system clock (a test's rig) makes the transfer whole and ends it at once, as before.
	if(!this->plan)
	{
		this->_scuDmaEndKeep(channel);
		this->scuDmaRuns.push_back(run);
		this->_scuDmaAdvance(INT64_MAX);
		return;
	}
	this->_scuDmaAdvance(now);
	this->_scuDmaEndKeep(channel);   // after the writes owed: a transfer of this level's that ends by now has ended
	this->scuDmaRuns.push_back(run);
	this->_scuDmaAdvance(now);
	this->_scuDmaSchedule(now);
}

// DSTA (#134): the level whose transfer the engine is making is in operation, and each level started behind it is
// on standby (p. 47; pp. 48-49: D2WT and D2MV both reading 0 means the level 2 DMA has stopped). Since a
// transfer takes its time (#126) a program sees them: Janus asks DSTA whether a level is free before it sets the
// level up again (scu_dma_level_wait), and with DSTA at 0 it started a level's next transfer over the one still
// running, whose end was then taken for the new one's: libmic3d's mic3d_dual waited for its list's end for ever.
// A transfer whose last write is made by now has stopped, though its end interrupt is raised by this cycle's event.
// The read moves nothing: the engine is brought up to date at every stretch's end (_scuDmaSchedule), so only the
// front transfer's last stretch can have ended since.
// The DSP's DMA command waiting behind the engine's transfers (#250) is on standby: DDWT, bit 1. Its DMA in flight is
// in operation: DDMV, bit 0 (#224). //? Neither bit has been read on the console (#277).
//? Not modelled: D0BK and D1BK (bits 16, 17: a level interrupted by a higher one; the engine runs the levels in the
//? order they started, the priorities are #126's //?), DACSA, DACSB and DACSD (bits 20 to 22: the bus being
//? accessed).
uint32_t SystemBus::_scuDsta()
{
	// A bus without the system clock ends a transfer at once (_scuDma): nothing is ever in operation.
	if(!this->plan) return 0;
	this->_scuDspCatchUp();
	const int64_t now = this->_writerCycle();
	uint32_t dsta = 0;
	bool running = false;
	for(size_t i = 0; i < this->scuDmaRuns.size(); i++)
	{
		const ScuDmaRun& run = this->scuDmaRuns[i];
		// A held transfer (_scuDmaHold) stays in operation, its time spent or not.
		// Nor is one through the board's data port stopped before its end: the FIFO can hold it past its time (#313).
		if(i == 0 && run.begun && run.lastEntry && !run.held && !this->_scuDmaOnPort(run)
			&& run.at + this->_scuDmaStretchLeft(run) <= now) continue;
		dsta |= (running ? SCU_DSTA_D0WT : SCU_DSTA_D0MV) << (SCU_DSTA_LEVEL_SHIFT * run.level);
		running = true;
	}
	if(this->scuDsp && this->scuDsp->dmaWaiting()) dsta |= SCU_DSTA_DDWT;
	if(this->scuDsp && this->scuDsp->dmaEnd != 0) dsta |= SCU_DSTA_DDMV;
	// A transfer in operation ends with the time alone, so the slave's loop polling it is not idle, as one reading an
	// on-chip counter: its segment isn't cut at the end of what it started (#305), and jumped to the segment's end it
	// saw its own 1 KB transfer stop up to 90 cycles late. The master's segments are cut at the engine's events.
	if(running && this->initiator == Initiator::SLAVE && this->cpuSlave) this->cpuSlave->readInternalReg = true;
	return dsta;
}

// End of DMA: the interrupt of its level (level 0 = bit 11, etc.).
void SystemBus::_scuDmaEnd(int level)
{
	this->_scuDmaEndReturn(level);
	const ScuDmaEndSource& e = SCU_DMA_END[level];
	this->_scuIrq(e.bit, e.level, e.vector);
}

// A level starts with the end of its last transfer still waiting in the SH-2, behind SR's mask: the request is taken
// back and kept until the level stops (#314, "THE SCU'S REQUEST TO THE CPU" above).
void SystemBus::_scuDmaEndKeep(int level)
{
	this->scuDmaEndKept |= this->_scuWithdraw(static_cast<uint32_t>(1) << SCU_DMA_END[level].bit);
}

// The level has stopped: the end kept at its start rises again, before the new transfer's (#314).
void SystemBus::_scuDmaEndReturn(int level)
{
	const ScuDmaEndSource& e = SCU_DMA_END[level];
	const uint32_t b = static_cast<uint32_t>(1) << e.bit;
	if((this->scuDmaEndKept & b) == 0) return;
	this->scuDmaEndKept &= ~b;
	this->_scuIrq(e.bit, e.level, e.vector);
}

// The VDP1 reads its list from VRAM a table at a time on the clock (#146): the writes the engine owes up to `now` land
// first, and its next event is set again from where it stands (a transfer may have ended).
void SystemBus::scuDmaCatchUp(int64_t now)
{
	if(!this->plan || this->scuDmaAdvancing || this->scuDmaRuns.empty()) return;
	this->_scuDmaAdvance(now);
	this->_scuDmaSchedule(now);
}

bool SystemBus::scuDmaVdp1VramBurst(int64_t& from, int64_t& to) const
{
	if(this->scuDmaRuns.empty()) return false;
	const ScuDmaRun& r = this->scuDmaRuns.front();
	if(!r.begun || r.held || r.dst < SCU_VDP1_VRAM_FIRST || r.dst >= SCU_VDP1_VRAM_END) return false;
	ScuDmaRun whole = r;
	whole.done = 0;
	const int64_t left = this->_scuDmaStretchLeft(r);
	from = r.at - (this->_scuDmaStretchLeft(whole) - left);
	to = r.at + left;
	return true;
}

// EV_SCU_DMA (#126, #145): the engine moves to this cycle, every transfer that has made its last write raises its end
// in the order the engine ran them, and the event goes to the engine's next stretch end or slice.
void SystemBus::scuDmaEvent()
{
	if(!this->plan) return;
	const int64_t now = this->plan->cycle;
	this->_scuDmaAdvance(now);
	this->_scuDmaSchedule(now);
}

// Runs the levels whose start factor is this one.
//
// The start factors (DxFT, p. 163; the bulletin, item 21), each with the enable bit DxEN at 1:
//     000 VBlank-IN   001 VBlank-OUT   010 HBlank-IN   011 timer 0
//     100 timer 1     101 SCSP request                110 VDP1 end of draw
//     111 the start bit DxGO (immediate, resolved by the DxEN write)
// A level with factors 000-110 starts EVERY time its factor occurs while its enable bit is 1: once a DMA cycle
// finishes, the level re-triggers whenever the start factor chosen in step 5) recurs (p. 21, step 7). The start bit
// is significant only with 111B (p. 45). Before #98 a level was armed only by a DxEN write with the start bit as well,
// and ran once: a level set for H-Blank-IN gave one transfer, not one a line.
//
// MEASURED IMPACT (29-07-2026, htmlsaturn): NONE in the 10 games. diag/scu-dma-factors.mjs says that all ten use ONLY
// factor 7 (immediate) — rally 3,151, xmen 7,462, daytona 240... and zero of all the others.
void SystemBus::_scuDmaPerEvent(int factor)
{
	for(int c = 0; c < SCU_DMA_LEVELS; c++)
	{
		const uint32_t base = static_cast<uint32_t>(c) * SCU_DMA_LEVEL_STRIDE;
		if(!(this->_readRegBE(this->scuRegs.data(), base + SCU_DXEN, 4) & SCU_DXEN_EN)) continue;
		if(static_cast<int>(this->_readRegBE(this->scuRegs.data(), base + SCU_DXMD, 4) & SCU_DXMD_FT_MASK) != factor) continue;
		this->_scuDma(c);
	}
}

// The INTBACK status's system status bytes (ST-169-R1 p.40): the SMPC's control signals, 0 off and 1 on.
namespace
{
	constexpr uint8_t OREG10_FIXED = 0x34;    // b5, b4 and b2 are 1B; b7 is 0B
	constexpr uint8_t OREG10_DOTSEL = 0x40;   // b6: 0 = 320, 1 = 352
	constexpr uint8_t OREG10_MSHNMI = 0x08;   // b3: the master's NMI line, high while no NMI is asked
	constexpr uint8_t OREG10_SYSRES = 0x02;   // b1: the system reset line, high while running
	constexpr uint8_t OREG10_SNDRES = 0x01;   // b0: the 68000's reset line, high while it runs (SNDON)
	constexpr uint8_t OREG11_CDRES = 0x40;    // b6: the CD block's reset line (CDON)
	constexpr uint8_t OREG11_BIT1 = 0x02;     // b1: RESERVED, see _intbackStatus
}

// INTBACK: fills the SMPC's OREGs with the peripheral report.
// Port 1 = a standard digital pad; port 2 empty.
// INTBACK phase 1: SMPC status (RTC, area code, hardware flags).
void SystemBus::_intbackStatus()
{
	auto o = [this](int n, uint32_t v) { this->smpc[0x21 + n * 2] = v & 0xFF; };
	// Real browser RTC, in BCD, with the EXACT layout of Mednafen smpc.c:
	//   OREG1 = year[0] (century BCD, e.g. 0x20)   OREG2 = year[1] (year BCD, e.g. 0x26)
	//   OREG3 = (day-of-week<<4) | month        (day-of-week 0=Sunday..6=Saturday; month 1-0xC)
	//   OREG4 = day of the month (BCD)   OREG5 = hour   OREG6 = minute   OREG7 = second
	// It comes from the console's EMULATED RTC (rtcMs), which advances with emulated time
	// through rtcTick(). In UTC: the Saturn's RTC has no time zone, it keeps the time
	// the user set through SETTIME.
	const RtcDate f = this->rtcDate();
	auto bcd = [](int n) -> uint8_t { return static_cast<uint8_t>(((n / 10) << 4) | (n % 10)); };
	const int yearTm = f.year - 1900;   // years since 1900 (equivalent to tm_year in C)
	// OREG0: bit7 = STE (RTC valid), bit6 = RESD (in the INTBACK status:
	// "0: reset enabled / 1: reset disabled"). RESD was stuck at 0 and it was the
	// only reader smpcResetHab had: the RESENAB (19H) and RESDISA
	// (1AH) commands were implemented but their effect showed up nowhere.
	// Mednafen smpc.c:1333: OREG[0] = (RTC.Valid << 7) | (!ResetNMIEnable << 6).
	// The INITIAL VALUE is the manual's: RESD 1 (reset disabled) at power on (p.33, p.39), as Mednafen
	// (ResetNMIEnable = false, smpc.c:626); see the constructor. The physical reset button is not emulated,
	// so the flag does nothing beyond this.
	o(0x0, 0x80 | (this->smpcResetHab ? 0 : 0x40));
	o(0x1, bcd(19 + (yearTm / 100)));   // year high byte (century): 2026 -> 0x20
	o(0x2, bcd(yearTm % 100));                // year low byte: 2026 -> 0x26
	// The day of the week SETTIME sent, counted on with the date (#269): the date's own plus the days it stood from it
	const int dow = (f.weekday + this->rtcWeekdayOffset) % DAYS_PER_WEEK;
	o(0x3, (dow << 4) | (f.month));   // day-of-week | month (1-12 = 0x01-0x0C)
	o(0x4, bcd(f.day));         // day of the month (1-31)
	o(0x5, bcd(f.hour));        // hour (0-23)
	o(0x6, bcd(f.minute));      // minute (0-59)
	o(0x7, bcd(f.second));      // second (0-59)
	// OREG8: the cartridge code, CTG1 and CTG0 in bits 1-0 and bits 7-2 at 0 (ST-169-R1, OREG8 20100031H,
	// p. 39). bus.js put the cartridge's whole ID here (0x5C for the 4 MB RAM cart, 0x21 for a 4 Mbit backup
	// cart): that byte is the ID register's, which a program reads on the A-bus (CART_ADDR_ID), not the SMPC's
	// (#38). The code of each cartridge and of the empty slot is cart.h's ctg, //? there: no manual Sebas
	// allows gives it.
	o(0x8, (this->cart ? this->cart->ctg : CART_SPECS[Cartridge::NONE].ctg) & CART_CTG_MASK);
	o(0x9, this->areaCode);               // area code: comes from the BIOS (_detectAreaBios)
	// OREG10 = system status 1 (INTBACK status):
	//     bit7=0 | bit6=DOTSEL | bit5=1 | bit4=1 | bit3=MSHNMI | bit2=1 | bit1=SYSRES | bit0=SNDRES
	// THIS IS WHERE DOTSEL IS READ: DOTSEL reports which horizontal resolution is active
	// (0 selects 320, 1 selects 352). It was stuck at 1 -> the SMPC
	// ALWAYS reported 352 even though the console boots in 320 and even when the game
	// asked for CKCHG320. Now it comes from the real state (set by CKCHG320/352).
	// Mednafen smpc.c:1340-1345 does exactly this:
	//     OREG[0xA] = 0x24 | ((CurrentClockDivisor == CLOCK_DIVISOR_28M) << 6) |
	//                 (SlaveSH2On << 4) | (true << 3) | (true << 1) | (SoundCPUOn << 0);
	// and starts at CLOCK_DIVISOR_26M (smpc.c:662), i.e. DOTSEL=0 = 320, same as
	// our smpcDotsel = 0 in the constructor.
	// Bit 4 is a fixed 1 in the manual ("b4 1B", ST-169-R1 p.40), as bits 5 and 2. Mednafen reports the slave's
	// state there (SlaveSH2On << 4, above), and the native did until #99; Yabause keeps the manual's 1. The manual
	// is chosen: an emulator's reading is not the console's, and no SMPC signal of the slave is listed.
	//? A console reading of OREG10 with the slave off would settle it.
	o(0xA, OREG10_FIXED | (this->smpcDotsel ? OREG10_DOTSEL : 0) | OREG10_MSHNMI | OREG10_SYSRES |
	       (this->smpcSoundOn ? OREG10_SNDRES : 0));
	// OREG11's bit 1 is RESERVED (p.40) and reads 1 on the console; CDRES reads 0 at power on there, though Table 1.1
	// (p.2) gives the CD block as on: the console's first INTBACK after the boot ROM read 02H (sdk/tests/cdres,
	// 04-12-2026, #152). //? That run had SAROO in the slot, whose firmware runs before the disc and may itself send
	// CDOFF or CDON: a drive-booted disc would tell the boot ROM's state apart.
	o(0xB, (this->smpcCdOn ? OREG11_CDRES : 0) | OREG11_BIT1);
	// OREG12-15 = "SMEM1~4 retained data": the SMPC's 4 bytes of battery-backed
	// memory, written by SETSMEM (17H). THIS is the only reader of SMEM: the
	// game reads it back through here (SETSMEM sets all 4 bytes
	// at the same time; to update the contents, the INTBACK command is used to read the
	// currently held data, ST-169-R1 p.44). OREG12-15 are "SMEM 1-4 Saved Data" in
	// INTBACK's result (p.41). Mednafen smpc.c:1349-1350: OREG[0xC + i] = SaveMem[i].
	for(int i = 0; i < SMPC_SMEM_BYTES; i++) o(SMPC_OREG_SMEM1 + i, this->smpcSmem[i]);
}

// The peripheral data's layout (ST-169-R1 section 3.3) and the controllers' formats (#18).
namespace
{
	// A batch of peripheral data fills OREG0 to OREG31; the SMPC stops when they are full and goes on at the
	// next CONTINUE (p.49). OREG31 holds the command code only until data overwrites it (p.41).
	constexpr size_t OREG_COUNT = 32;
	constexpr uint32_t OREG0 = 0x21;   // OREG n is smpc[OREG0 + 2n] (2010_0021H, odd bytes)
	constexpr uint32_t SMPC_IREG1 = 0x03, SMPC_PDR1 = 0x75, SMPC_PDR2 = 0x77, SMPC_DDR1 = 0x79, SMPC_DDR2 = 0x7B;
	constexpr uint32_t SMPC_IOSEL = 0x7D, SMPC_EXLE = 0x7F;   // bit 0 port 1, bit 1 port 2 (p.8-9)

	// The port status: the multitap ID in the high nibble, the number of connectors in the low one (figure 3.14)
	constexpr uint8_t PORT_STATUS_NOTHING = 0xF0;   // ID F, 0 connectors: nothing connected (tables 3.5, 3.6)
	constexpr uint8_t PORT_STATUS_DIRECT = 0xF1;    // ID F, 1 connector: one peripheral, directly
	constexpr uint8_t PORT_STATUS_6P = 0x16;        // SATURN 6P multitap: ID 1, 6 connectors (table 3.21)
	// An SMPC UNKNOWN device shows its Mega Drive peripheral ID where the multitap ID goes, with no connectors
	// (p.68): the Stunner is ID A (Stunner bulletin, section on retrieving the Stunner ID via SMPC Control Mode).
	constexpr uint8_t PORT_STATUS_STUNNER = 0xA0;
	constexpr uint8_t ID_UNCONNECTED = 0xFF;   // a multitap connector with nothing on it (figure 3.19)

	// SATURN peripheral IDs: the type in the high nibble, the data size in the low one (figure 3.15)
	constexpr uint8_t ID_PAD = 0x02;        // table 3.10
	constexpr uint8_t ID_WHEEL = 0x13;      // Arcade Racer bulletin, table 1
	constexpr uint8_t ID_MISSION = 0x15;    // Mission Stick bulletin, table 1.1
	constexpr uint8_t ID_PAD3D = 0x16;      // libyaul's and bus.js's
	constexpr uint8_t ID_MISSION6 = 0x19;   // Mission Stick bulletin, table 2.1
	constexpr uint8_t ID_KEYBOARD = 0x34;   // table 3.20
	constexpr uint8_t ID_MD3 = 0xE1;        // table 3.14
	constexpr uint8_t ID_MD6 = 0xE2;        // table 3.15
	constexpr uint8_t ID_MOUSE = 0xE3;      // table 3.16

	// IREG1's port modes (figure 3.8): bits 5-4 port 1, bits 7-6 port 2; 11 is the 0-byte mode, in which the
	// port is not accessed and its data is left out of the result (figure 3.11)
	constexpr int IREG1_P1MD_SHIFT = 4;
	constexpr int IREG1_P2MD_SHIFT = 6;
	constexpr uint8_t PORT_MODE_MASK = 0x03;
	constexpr uint8_t PORT_MODE_0BYTE = 0x03;

	// The SR with peripheral data (figure 3.13): bit 7 always 1, PDL (bit 6) on the first batch, NPE (bit 5)
	// while data remains
	constexpr uint8_t SR_PERIPHERAL = 0x80;
	constexpr uint8_t SR_PDL = 0x40;
	constexpr uint8_t SR_NPE = 0x20;
	// Its bits 3-0 are P2MD and P1MD (figure 3.13): IREG1's bits 7-4, the port modes the INTBACK was issued with
	constexpr int SR_PORT_MODES_SHIFT = IREG1_P1MD_SHIFT;
	constexpr uint8_t SR_PORT_MODES = 0x0F;

	// The second data byte: which of its bits are buttons, and the fixed ones
	constexpr uint8_t PAD_B_BUTTONS = 0xF8, PAD_B_FIXED = 0x07;           // R X Y Z L 1 1 1 (table 3.10, bulletin table 1.1)
	constexpr uint8_t WHEEL_B_BUTTONS = 0x70, WHEEL_B_FIXED = 0x8F;       // 1 X Y Z 1 1 1 1 (Arcade Racer bulletin, table 1)
	constexpr uint8_t MD6_B_BUTTONS = 0xF0, MD6_B_FIXED = 0x0F;           // MODE X Y Z 1 1 1 1 (table 3.15)
	constexpr uint8_t KEYBOARD_B_BUTTONS = 0xF8, KBTYPE_SATURN = 0x00;    // R X Y Z L, KBTYPE 000: a SATURN keyboard (table 3.20)
	//? The six-axis Mission Stick's 2nd byte ends in "expansion data" and its 6th byte is four undefined bits and
	//? expansion data (bulletin table 2.1), neither described: they are reported as the three-axis mode's 1s.
	constexpr uint8_t MISSION6_EXPANSION = 0x07, MISSION6_6TH = 0xFF;
	// The keyboard's 3rd byte: 0 Caps Num Scroll Make 1 1 Break (table 3.20)
	constexpr uint8_t KEY_CAPS = 0x40, KEY_NUM = 0x20, KEY_SCROLL = 0x10, KEY_MAKE = 0x08, KEY_FIXED = 0x06, KEY_BREAK = 0x01;
	// The mouse's 1st byte: YOver XOver YSign XSign Start Middle Right Left (table 3.16)
	constexpr uint8_t MOUSE_Y_OVER = 0x80, MOUSE_X_OVER = 0x40, MOUSE_Y_SIGN = 0x20, MOUSE_X_SIGN = 0x10;
	constexpr uint8_t MOUSE_BUTTONS = 0x0F;
	constexpr int32_t MOUSE_MAGNITUDE_MAX = 255;

	// The port's lines in SH-2 direct mode: PDR and DDR bits 6-0 (p.7)
	constexpr uint8_t PORT_LINES = 0x7F;
	constexpr int LINE_TH = 6, LINE_TR = 5;          // the pad's direct-mode select lines (table 3.36)
	constexpr uint8_t PAD_DIRECT_HIGH = 0x70;        // what the pad drives on bits 6-4 while it gives a nibble
	// A 3-line handshake peripheral's lines (tables 3.22, 3.37): TL bit 4, R L D U bits 3-0; TH and TR are the
	// console's, read 1 when it doesn't drive them
	constexpr uint8_t HANDSHAKE_PULL_UPS = 0x60, HANDSHAKE_TL = 0x10, HANDSHAKE_IDLE_NIBBLE = 0x1;
	// The Stunner's lines (Stunner bulletin, "Reading Buttons"): bit 6 the external latch, bit 5 start, bit 4
	// trigger, bits 3-0 undefined.
	//? Neither button's level is stated: they are taken as 0 when pressed, as every pad's lines on this port
	//? (tables 3.25 and 3.36) and as Yabause's model. The bulletin's direct-mode ID check gives ID A when
	//? (bit 3 | bit 2) is 1 and (bit 1 | bit 0) is 0 with TH at either level; which of bits 3 and 2 is set is
	//? not stated, both are. Bit 6 reads 1: the photodiode's pulse is as short as the beam's pass (its length
	//? is not stated) and is modelled only as the latch it causes (_gunLine).
	constexpr uint8_t GUN_LATCH_LINE = 0x40, GUN_START = 0x20, GUN_TRIGGER = 0x10, GUN_ID_LINES = 0x0C;

	// VDP2 (ST-058-R2): EXTEN's EXLTEN (bit 9) latches the H/V counters on the external signal; TVSTAT's EXLTFG
	// (bit 9) says they were; HCNT carries the dot shifted one bit and both counters are 10 bits (_latchHv)
	constexpr uint32_t VDP2_EXTEN = 0x02;
	constexpr uint16_t EXTEN_EXLTEN = 0x0200;
	constexpr uint16_t TVSTAT_EXLTFG = 0x0200;
	constexpr uint16_t HV_COUNTER_MASK = 0x3FF;
	// The VDP2's read-only registers (ST-058-R2): TVSTAT p. 21, VRSIZE's version number VER (bits 3-0, read only,
	// p. 28 and the register list), HCNT p. 23 and VCNT p. 24. Their bytes in the register bank hold
	// VDP2_READ_ONLY_HELD, not what a program wrote (#141).
	constexpr uint32_t VDP2_TVSTAT = 0x04, VDP2_VRSIZE = 0x06, VDP2_HCNT = 0x08, VDP2_VCNT = 0x0A;
	constexpr uint16_t VRSIZE_VER = 0x000F;
	constexpr uint8_t VDP2_READ_ONLY_HELD = 0x00;

	// The SCU's PAD interrupt: bit 8 of IST, level 8, vector 48H (the source table above)
	constexpr int SCU_IRQ_PAD_BIT = 8;
	constexpr uint8_t SCU_IRQ_PAD_LEVEL = 0x8;
	constexpr uint8_t SCU_IRQ_PAD_VECTOR = 0x48;

	struct KindName { ControllerKind kind; const char* name; };
	constexpr KindName KIND_NAMES[] = {
		{ CONTROLLER_NONE, "none" }, { CONTROLLER_PAD, "pad" }, { CONTROLLER_PAD3D, "pad3d" },
		{ CONTROLLER_WHEEL, "wheel" }, { CONTROLLER_MOUSE, "mouse" }, { CONTROLLER_KEYBOARD, "keyboard" },
		{ CONTROLLER_MISSION, "mission" }, { CONTROLLER_MISSION6, "mission6" }, { CONTROLLER_MD3, "md3" },
		{ CONTROLLER_MD6, "md6" }, { CONTROLLER_GUN, "gun" }, { CONTROLLER_6P, "6p" }
	};
}

const char* controllerKindName(ControllerKind kind)
{
	for(const KindName& k : KIND_NAMES) if(k.kind == kind) return k.name;
	return "none";
}

bool controllerKindFromName(const std::string& name, ControllerKind& kind)
{
	for(const KindName& k : KIND_NAMES)
	{
		if(name == k.name) { kind = k.kind; return true; }
	}
	return false;
}

// INTBACK peripheral data (#18). The SMPC collects every port whose IREG1 mode is not the 0-byte one, port 1 first
// (figure 3.10), and gives the result in batches of OREG0-31, from OREG0 (it overwrites the status): when the
// OREGs are full it sets NPE and waits for a CONTINUE (p.49). `fresh` starts a collection; otherwise the next batch
// of the one in progress goes out. Returns the SR for the batch.
// It used to report port 1 and an empty port 2 in one batch, as bus.js still does; with what bus.js emulates
// (a pad, 3D pad, wheel or mouse on port 1, port 2 empty) the bytes are the same.
// The SR's bits 3-0 are the port modes of the INTBACK's IREG1 (#271): the console's SR after a batch reads C5H with
// both ports in 255-byte mode (IREG1 5AH) and C0H with both in 15-byte mode (IREG1 0AH) (sdk/tests/smpc_intback_raw,
// SAROO, photographed 13-12-2026, cheviman/saturn-fullset#752). They stayed 0 before, C0H for every IREG1.
//? Only the 15- and 255-byte modes were photographed: the 0-byte mode's 11B is taken the same way, as figure 3.13
//? gives the bits no other meaning. Which IREG1 they follow when it is written again between the INTBACK and a
//? continue is not measured: the INTBACK's.
uint8_t SystemBus::_intbackPeripheral(bool fresh)
{
	if(fresh)
	{
		this->intbackStream.clear();
		const uint8_t ireg1 = this->smpc[SMPC_IREG1];
		for(int port = 0; port < SMPC_PORTS; port++)
		{
			const int shift = port ? IREG1_P2MD_SHIFT : IREG1_P1MD_SHIFT;
			if(((ireg1 >> shift) & PORT_MODE_MASK) != PORT_MODE_0BYTE) this->_reportPort(port, this->intbackStream);
		}
		this->intbackStreamSent = 0;
	}
	const bool first = this->intbackStreamSent == 0;
	const size_t n = std::min(OREG_COUNT, this->intbackStream.size() - this->intbackStreamSent);
	for(size_t i = 0; i < n; i++) this->smpc[OREG0 + i * 2] = this->intbackStream[this->intbackStreamSent + i];
	this->intbackStreamSent += n;
	const bool more = this->intbackStreamSent < this->intbackStream.size();
	return SR_PERIPHERAL | (first ? SR_PDL : 0) | (more ? SR_NPE : 0)
		| ((this->intbackIreg1 >> SR_PORT_MODES_SHIFT) & SR_PORT_MODES);
}

// The next batch of the INTBACK's peripheral data, collected fresh when the phase starts (#18), with its SR and its
// interrupt after the batch time. Per ST-169-R1 p.53, the INTBACK command terminates once no peripheral data is left
// (SMPC): the batch with NPE 0 closes the phase, and its interrupt lowers SF; a batch with NPE 1 leaves SF busy for
// the CONTINUE or BREAK (p.43, p.50). The native used to keep the phase open after the last batch and collect again
// at every later toggle of IREG0 bit 7, so one INTBACK served a program for good (#104).
void SystemBus::_intbackBatch(double latency)
{
	const uint8_t sr = this->_intbackPeripheral(this->intbackStreamSent >= this->intbackStream.size());
	this->smpc[0x61] = sr;
	this->smpc[0x63] = 0x01;
	const bool more = (sr & SR_NPE) != 0;
	this->_smpcPend(latency, true, more);
	if(!more)
	{
		// the phase is over; SF waits for the interrupt above (smpcTick)
		this->intbackPeriphPending = false;
		this->intbackBit7 = -1;
		this->intbackAwaitVblankOut = false;
		this->intbackCollecting = false;
	}
}

// The peripheral phase ends before its data is all given, on a break or at V-BLANK-IN (time over, p.50): no batch
// still to give is given, and SF is ready.
//? Whether the SMPC requests an interrupt or changes the SR when time is over, the manual doesn't say: none, and the
//? SR as the last batch left it. Unmeasured on the console (cheviman/saturn-link#1-cheviman/saturn-link#3).
void SystemBus::_intbackEnd()
{
	this->intbackPeriphPending = false;
	this->intbackBit7 = -1;
	this->intbackAwaitVblankOut = false;
	this->intbackCollecting = false;
	this->intbackVblankOutLatency = 0;
	this->intbackStream.clear();
	this->intbackStreamSent = 0;
	this->_smpcCancel();
	this->smpc[0x63] = 0x00;
}

// The first batch of the INTBACK's peripheral data, with its SR and interrupt, when the console gives it (#155,
// measured with intback_display through SAROO; the figures at SMPC_PERIPH_COLLECT_US), for the INTBACK for the
// peripherals alone at its command and for the one with the status at its continue (#104, intback_session):
// - OPE 1, not optimized, in V-BLANK (TVSTAT VBLANK 1, ST-058-R2 p.22): the collection begins at V-BLANK-OUT
//   (ST-169-R1 p.56) and ends SMPC_PERIPH_COLLECT_US later;
// - OPE 1 with the display active: SMPC_PERIPH_AT_ONCE_US later, wherever in the display. The manual gives the
//   INTBACK only the window of p.17 and p.56; X-Men vs. Street Fighter issues it in its V-BLANK-OUT handler (#123);
// - OPE 0, optimized: SMPC_PERIPH_OPTIMIZED_MARGIN_US before the next V-BLANK-IN (p.55-56: the collection placed as
//   close to V-BLANK-IN as it can be, with a 1 ms margin), or SMPC_PERIPH_OPTIMIZED_AT_ONCE_US later if that point
//   is nearer than that. #104's console run gives a continue the same point: in V-BLANK 2 lines after the status
//   (the batch at VCNT 207 of the next field), at line ~109 of the display, and after an INTBACK issued at line 16
//   (both at VCNT 206); not V-BLANK-OUT, which the native gave it before.
// - OPE 0 sent from the collection's time down to SMPC_PERIPH_ANSWERED_WITHIN_US before V-BLANK-IN: no batch and no
//   interrupt, V-BLANK-IN ends it (time over, p.50); the next OPE 0 one is not optimized, and begins at V-BLANK-OUT
//   (p.55-56; #287).
//? The manual's optimization measures the first collection and places the next ones (p.56); the console gave every
//? INTBACK of intback_display the optimized point, the first of the disc's included, so the native has no first
//? unoptimized one. Only the time over above is taken as one that is followed by an unoptimized collection: one that
//? ends a collection with no continue is not measured. Nor is what an OPE 1 INTBACK in between does, or an
//? unoptimized collection asked for in the display: here each waits for the next OPE 0's V-BLANK-OUT.
//? Issued 16 lines into V-BLANK (the window), 7 of #155's 8 runs were not measured one by one: the latest answered
//? at the optimized point (VCNT 207) and the earliest about 90 lines before it. Not modelled.
//? Only a pad on port 1 and nothing on port 2 measured: a port's collection time by kind and count of peripherals
//? is not. A continue with OPE 1, and one later than the optimized point, are not measured: as the INTBACK for the
//? peripherals alone.
// The time is counted from this write, at its own cycle, and the batch's interrupt is an event at its own (#171): until
// then it was counted by segment from the segment's start, which #155 made up for by adding the part of the segment
// run before the write (it came that much early: 44 ticks of 32 cycles at line 16), and the interrupt came at the end
// of the segment it fell in, up to a line late.
void SystemBus::_intbackFirstBatch(double cyclesPerUs)
{
	this->intbackVblankOutLatency = 0;
	if(this->intbackIreg1 & SMPC_IREG1_OPE)
	{
		if(this->tvstat & BUS_TVSTAT_VBLANK)
		{
			this->intbackAwaitVblankOut = true;
			this->intbackVblankOutLatency = SMPC_PERIPH_COLLECT_US * cyclesPerUs;
		}
		else
		{
			this->intbackCollecting = true;
			this->_intbackBatch(SMPC_PERIPH_AT_ONCE_US * cyclesPerUs);
		}
		return;
	}
	const double atOnce = SMPC_PERIPH_OPTIMIZED_AT_ONCE_US * cyclesPerUs;
	double latency = atOnce;
	// The frame runs from V-BLANK-IN to the next (Machine::runFrame), so the next V-BLANK-IN is the frame's end, after
	// the V-BLANK-OUT of an INTBACK issued in V-BLANK.
	if(this->plan && this->plan->cyclesPerFrame > 0)
	{
		const double toVblankIn = static_cast<double>(this->plan->frameStart
			+ this->plan->cyclesPerFrame - this->plan->cycleAlive());
		latency = std::max(atOnce, toVblankIn - SMPC_PERIPH_OPTIMIZED_MARGIN_US * cyclesPerUs);
		// Too late for the collection to end by V-BLANK-IN, which ends it (#287)
		if(toVblankIn < atOnce && toVblankIn >= SMPC_PERIPH_ANSWERED_WITHIN_US * cyclesPerUs)
		{
			this->intbackCollecting = true;
			this->intbackTimeOver = true;
			return;
		}
	}
	if(this->intbackTimeOver)
	{
		this->intbackTimeOver = false;
		this->intbackVblankOutLatency = SMPC_PERIPH_AFTER_TIME_OVER_US * cyclesPerUs;
		this->intbackCollecting = false;
		this->intbackAwaitVblankOut = true;
		return;
	}
	this->intbackCollecting = true;
	this->_intbackBatch(latency);
}

// A port's part of the peripheral data: its status byte (figure 3.14), then its peripheral's ID and data, or a
// 6P multitap's six connectors, each its peripheral's ID and data or FFH when empty (figure 3.19).
void SystemBus::_reportPort(int port, std::vector<uint8_t>& out) const
{
	const Controller& c = this->ports[port];
	switch(c.kind)
	{
		case CONTROLLER_NONE:
			out.push_back(PORT_STATUS_NOTHING);
			break;
		case CONTROLLER_GUN:
			// SMPC control mode can't read the Stunner: it is an UNKNOWN device and nothing follows its status.
			//? What the SMPC reports for a port in SH-2 direct mode (IOSEL) whose IREG1 mode is not 0-byte is not
			//? stated (the manual asks for the 0-byte mode then, figure 3.8's note): the status is reported as in
			//? control mode, for every controller, as the emulator did before.
			out.push_back(PORT_STATUS_STUNNER);
			break;
		case CONTROLLER_6P:
			out.push_back(PORT_STATUS_6P);
			for(const Controller& tap : this->tapConnectors[port])
			{
				if(tap.kind == CONTROLLER_NONE) out.push_back(ID_UNCONNECTED);
				else _reportController(tap, out);
			}
			break;
		default:
			out.push_back(PORT_STATUS_DIRECT);
			_reportController(c, out);
			break;
	}
}

// One peripheral's SATURN ID and data bytes, as its format gives them. The low nibble of the ID is always the
// number of data bytes that follow (figure 3.15).
void SystemBus::_reportController(const Controller& c, std::vector<uint8_t>& out)
{
	switch(c.kind)
	{
		case CONTROLLER_PAD:
			out.insert(out.end(), { ID_PAD, c.a, static_cast<uint8_t>((c.b & PAD_B_BUTTONS) | PAD_B_FIXED) });
			break;
		case CONTROLLER_PAD3D:
			// Not in a manual read: the two button bytes as the harness gives them, then AX, AY, AR, AL (bus.js).
			// The console agrees (16-12-2026, sdk/samples/input with a 3D Control Pad, #260): ID 16H, the stick at
			// rest 80H 80H and up-left low, the triggers' whole throw 255 in R then L.
			out.insert(out.end(), { ID_PAD3D, c.a, c.b, c.ax, c.ay, c.ar, c.al });
			break;
		case CONTROLLER_WHEEL:
			out.insert(out.end(), { ID_WHEEL, c.a, static_cast<uint8_t>((c.b & WHEEL_B_BUTTONS) | WHEEL_B_FIXED), c.wheel });
			break;
		case CONTROLLER_MOUSE:
		{
			const std::array<uint8_t, 3> m = _reportMouse(c);
			out.insert(out.end(), { ID_MOUSE, m[0], m[1], m[2] });
			break;
		}
		case CONTROLLER_KEYBOARD:
		{
			const uint8_t flags = (c.capsLock ? KEY_CAPS : 0) | (c.numLock ? KEY_NUM : 0) | (c.scrollLock ? KEY_SCROLL : 0) |
				(c.keyMake ? KEY_MAKE : 0) | KEY_FIXED | (c.keyBreak ? KEY_BREAK : 0);
			out.insert(out.end(), { ID_KEYBOARD, c.a, static_cast<uint8_t>((c.b & KEYBOARD_B_BUTTONS) | KBTYPE_SATURN), flags, c.key });
			break;
		}
		case CONTROLLER_MISSION:
			// The direction bits come from the harness: the stick sets them from AX and AY with the bulletin's
			// thresholds, which it gives twice (147 in the text, 149 in the figure for Right and Down's OFF).
			out.insert(out.end(), { ID_MISSION, c.a, static_cast<uint8_t>((c.b & PAD_B_BUTTONS) | PAD_B_FIXED), c.ax, c.ay, c.az });
			break;
		case CONTROLLER_MISSION6:
			out.insert(out.end(), { ID_MISSION6, c.a, static_cast<uint8_t>((c.b & PAD_B_BUTTONS) | MISSION6_EXPANSION),
				c.ax, c.ay, c.az, MISSION6_6TH, c.bx, c.by, c.bz });
			break;
		case CONTROLLER_MD3:
			out.insert(out.end(), { ID_MD3, c.a });
			break;
		case CONTROLLER_MD6:
			out.insert(out.end(), { ID_MD6, c.a, static_cast<uint8_t>((c.b & MD6_B_BUTTONS) | MD6_B_FIXED) });
			break;
		default:
			// None, a gun or a multitap on a connector: frame_io refuses the last two there (the Stunner
			// bulletin says never plug it into a 6Player), so only an empty connector gets here.
			out.push_back(ID_UNCONNECTED);
			break;
	}
}

// Encodes the mouse's movement (table 3.16): [flags, XD, YD]. Sign and magnitude, the Over bit set when the
// magnitude went past 255 (and it saturates); the buttons are 1 when pressed. The movement is not cleared: each
// report carries it while the harness leaves it set, as bus.js (#18's comment on bus.js:438).
//? Which physical direction is "positive" is not specified: we take negative -> sign=1.
std::array<uint8_t, 3> SystemBus::_reportMouse(const Controller& c)
{
	const int32_t dx = c.mouseDx;
	const int32_t dy = c.mouseDy;
	int32_t xMag = std::abs(dx);
	int32_t yMag = std::abs(dy);
	uint8_t flags = c.mouseButtons & MOUSE_BUTTONS;
	if(xMag > MOUSE_MAGNITUDE_MAX) { flags |= MOUSE_X_OVER; xMag = MOUSE_MAGNITUDE_MAX; }
	if(yMag > MOUSE_MAGNITUDE_MAX) { flags |= MOUSE_Y_OVER; yMag = MOUSE_MAGNITUDE_MAX; }
	if(dx < 0) flags |= MOUSE_X_SIGN;
	if(dy < 0) flags |= MOUSE_Y_SIGN;
	return { flags, static_cast<uint8_t>(xMag), static_cast<uint8_t>(yMag) };
}

// The SATURN pad in SH-2 direct mode (table 3.36): TH and TR select which nibble of the buttons it drives.
uint8_t SystemBus::_nibblePadDirect(const Controller& c, bool th, bool tr)
{
    uint8_t key = (static_cast<uint8_t>(th) << 1) | static_cast<uint8_t>(tr);
    switch(key)
    {
        case 3: return (((c.b >> 3) & 1) << 3) | 0x4;   // 1st: L,1,0,0
        case 1: return (c.a >> 4) & 0xF;                // 2nd: Right,Left,Down,Up
        case 2: return c.a & 0xF;                       // 3rd: Start,A,C,B
        default: return (c.b >> 4) & 0xF;               // 4th: R,X,Y,Z
    }
}

// The peripherals the program reads with the 3-line handshake, their data framed as the SATURN analog joystick's
// (ST-169-R1 table 3.37, p.98) and keyboard's (table 3.38, p.100), both Mega Drive ID 5H (p.89).
//? The manual predates the Arcade Racer, the 3D Control Pad and the six-axis Mission Stick and names none: their
//? SATURN peripheral IDs (ID_WHEEL, ID_PAD3D, ID_MISSION6) are read in the analog joystick's frame.
static bool isHandshake(ControllerKind kind)
{
	return kind == CONTROLLER_WHEEL || kind == CONTROLLER_PAD3D || kind == CONTROLLER_MISSION
		|| kind == CONTROLLER_MISSION6 || kind == CONTROLLER_KEYBOARD;
}

// R L D U after `changes` changes of TR with TH low (tables 3.37 and 3.38): 0001 while TH has just fallen (the Mega
// Drive ID's TH=0 half), then the SATURN peripheral ID and the data the SMPC would give (_reportController), a
// nibble at each change, high first, then 0000 and 0001.
//? The tables end there, with TH going back up: what a further change of TR gets isn't said. 0000 and 0001 go on in
//? turn, so TL keeps answering.
//? The data is taken at each read, not once when TH falls: when a peripheral samples itself isn't in the manual.
uint8_t SystemBus::_handshakeNibble(const Controller& c, uint32_t changes)
{
	if(changes == 0) return HANDSHAKE_IDLE_NIBBLE;
	std::vector<uint8_t> report;
	_reportController(c, report);
	const size_t i = changes - 1;
	if(i < report.size() * 2) return (i & 1) ? report[i / 2] & 0x0F : report[i / 2] >> 4;
	return (i & 1) ? HANDSHAKE_IDLE_NIBBLE : 0x0;
}

uint8_t SystemBus::_portLevels(int port) const
{
	const uint8_t pdr = this->smpc[port ? SMPC_PDR2 : SMPC_PDR1];
	const uint8_t ddr = this->smpc[port ? SMPC_DDR2 : SMPC_DDR1];
	return (pdr | ~ddr) & PORT_LINES;
}

// TH low selects a 3-line handshake peripheral and each change of TR asks it for the next nibble (ST-169-R1 p.87);
// TH high ends the reading, wherever it was (table 3.37's "End").
//? A port in SMPC control mode (IOSEL 0) is the SMPC's, and what it leaves on TH between its own readings isn't
//? documented: the peripheral is taken as deselected there.
//? TH and TR changed by one write: a TH that falls starts the reading with TL at TR's level, no nibble skipped.
void SystemBus::_portWritten(int port)
{
	PortHandshake& h = this->portHandshakes[port];
	const uint8_t lines = this->_portLevels(port);
	const bool tr = (lines >> LINE_TR) & 1;
	if(!((this->smpc[SMPC_IOSEL] >> port) & 1) || ((lines >> LINE_TH) & 1)) { h = PortHandshake{}; return; }
	if(!h.selected) { h.selected = true; h.tr = tr; h.changes = 0; return; }
	if(tr != h.tr) { h.tr = tr; h.changes++; }
}

// PDR1/PDR2 (p.7): an output line reads what was written, an input line what the device drives. Only a port in
// SH-2 direct mode (IOSEL) has a device on its lines here: the SATURN pad, the 3-line handshake peripherals
// (isHandshake) and the Stunner.
//? The Mega Drive pads, the mouse and the 6P multitap (tables 3.25, 3.26, 3.29 and 3.39) are not modelled: their
//? lines read 1, as nothing.
uint8_t SystemBus::_readPdr(int port)
{
    const uint8_t pdrWritten = this->smpc[port ? SMPC_PDR2 : SMPC_PDR1] & PORT_LINES;
    const uint8_t ddr = this->smpc[port ? SMPC_DDR2 : SMPC_DDR1] & PORT_LINES;
    uint8_t device = PORT_LINES;
    if((this->smpc[SMPC_IOSEL] >> port) & 1)
    {
        const Controller& c = this->ports[port];
        if(c.kind == CONTROLLER_PAD)
        {
            // What the bus "shows": outputs = written value, inputs = pull-up. From
            // there come the TH/TR the pad sees to choose the phase.
            const uint8_t handled = this->_portLevels(port);
            device = PAD_DIRECT_HIGH | _nibblePadDirect(c, (handled >> LINE_TH) & 1, (handled >> LINE_TR) & 1);
        }
        else if(isHandshake(c.kind))
        {
            // TL answers TR once the nibble is on the lines (p.87); with TH high the lines are idle, TL 1 and 0001
            // (tables 3.37 and 3.38, "1st data"), and TH and TR are only pulled up.
            //? TR low with TH high is in neither table: still idle, as the peripheral isn't selected.
            //? How long the peripheral takes to answer isn't in the manual: at once.
            const PortHandshake& h = this->portHandshakes[port];
            device = static_cast<uint8_t>(HANDSHAKE_PULL_UPS
                | ((!h.selected || h.tr) ? HANDSHAKE_TL : 0)
                | (h.selected ? _handshakeNibble(c, h.changes) : HANDSHAKE_IDLE_NIBBLE));
        }
        else if(c.kind == CONTROLLER_GUN)
            device = GUN_LATCH_LINE | (c.gunStart ? 0 : GUN_START) | (c.gunTrigger ? 0 : GUN_TRIGGER) | GUN_ID_LINES;
    }
    return ((pdrWritten & ddr) | (device & ~ddr)) & PORT_LINES;
}

// The beam is on `line` (the V counter's line, the display's first being 0: _vCounterLine): a Stunner aimed at a bright spot on it
// pulls its port's bit 6 low as the beam passes. With EXLE set for the port that bit is the VDP2's external latch
// input and the SCU's PAD interrupt (ST-169-R1 p.8-9; SCU source "PAD"), and with EXLTEN set the VDP2 latches
// the H/V counters and raises EXLTFG (Stunner bulletin, "Initialization" and "Reading Coordinates").
//? The bulletin sets IOSEL as well, and with IOSEL 0 the SMPC drives the port's lines itself: the shot needs both.
//? The latch is taken at the line's HBlank-IN with the counters of the spot: when in the line it happens is not
//? what a program reads (it reads them in the V-blank, as the bulletin asks), and the active level of bit 6 is
//? Mednafen's (smpc.c UpdateIOBus, quoted above), the bulletin doesn't give it.
void SystemBus::_gunLine(uint32_t line)
{
	for(int port = 0; port < SMPC_PORTS; port++)
	{
		const Controller& c = this->ports[port];
		if(c.kind != CONTROLLER_GUN || !c.gunLight || c.gunY != line) continue;
		if(!((this->smpc[SMPC_IOSEL] >> port) & 1) || !((this->smpc[SMPC_EXLE] >> port) & 1)) continue;
		if(this->_readRegBE(this->vdp2Regs.data(), VDP2_EXTEN, 2) & EXTEN_EXLTEN)
		{
			this->hcntLatch = static_cast<uint16_t>((static_cast<uint32_t>(c.gunX) << 1) & HV_COUNTER_MASK);
			this->vcntLatch = this->_vcntOfLine(c.gunY);
			this->tvstat |= TVSTAT_EXLTFG;
		}
		this->_scuIrq(SCU_IRQ_PAD_BIT, SCU_IRQ_PAD_LEVEL, SCU_IRQ_PAD_VECTOR);
	}
}

void SystemBus::_cdCommand()
{
    // The host sent its first command: it already read the "CDBLOCK" signature, so the
    // block switches to normal operation (CR1-CR4 = responses and periodic report).
    this->cdSignaturePresent = false;

    // With no disc the commands are the same ones: the drive is in a state of its own (spec/cdblock/play.md).
    this->_cdEnsureDrive();
    if(!this->cd) return;
    // A SAROO carries these out and sets CMOK, and writes no answer (#333; tpunix/SAROO, saturn_cdc.c, 12-02-2026,
    // read in cheviman/saturn-fullset#991): CR1-CR4 hold what the command before left, a WAIT of its among them.
    const uint8_t code = (this->cdCmdCr[0] >> 8) & 0xFF;
    const bool unanswered = this->cdDriveSaroo && (code == 0x30 || code == 0x40 || code == 0x42 || code == 0x44 ||
        code == 0x46 || code == 0x48 || code == 0x52 || code == 0x60 || code == 0x75);
    if(!unanswered) { this->_cdExecute(); return; }
    uint8_t held[CD_REG_CR4 + 2 - CD_CR_FIRST];   // CR1 to CR4's 16 bits
    std::memcpy(held, this->cdRegs.data() + CD_CR_FIRST, sizeof held);
    const bool read = this->cd->resultsRead;
    this->_cdExecute();
    std::memcpy(this->cdRegs.data() + CD_CR_FIRST, held, sizeof held);
    this->cd->resultsRead = read;
}

bool SystemBus::_cdDecodes(uint32_t a)
{
    return (a & 0x7000) == 0;
}

// The block's register an access reaches: A5-A2 pick one of sixteen 16-bit registers and A1 is not looked at, so
// 0x2589001A is CR1 and 0x25890027 CR4 (SAROO's tech.txt; the console answered cr_latches 0.1.0 so, #82). A longword is
// two 16-bit cycles of the A-bus (CS2 with A19 = 1 is a 16-bit space) to the same register: at 0x25890018 the console
// read 07000700, CR1 twice.
//ok, 29-11-2026
uint32_t SystemBus::_cdRegister(uint32_t a)
{
	return ((a >> CD_REG_SELECT_SHIFT) & CD_REG_SELECT_MASK) << CD_REG_SELECT_SHIFT;
}

// One 16-bit read cycle of register `reg`. With a disc, the data register gives the transfer's next word and reading
// CR4 marks the response as read (it lets the periodic report in, #80).
uint16_t SystemBus::_cdReadReg(uint32_t reg)
{
	// The board's interface chip (#179). Held by CDOFF, it reads as the console's held block did.
	if(this->cdBoard) return this->smpcCdHeld ? CD_HELD_READ : this->cdBoard->readRegister(reg);
	// Held in reset, the console's block read FFFF (_cdHold); coming up after CDON, 0 (_cdRelease) (#103).
	//? Measured for CR1-CR4 and HIRQ; the data register and HIRQ's mask taken as the same.
	if(this->smpcCdHeld) return CD_HELD_READ;
	if(this->cdBootFields > 0) return 0;
	if(reg == CD_REG_HIRQ) return this->cdHirq;
	if(reg == CD_REG_HIRQ_MASK) return this->cdHirqMask;
	if(this->cd)
	{
		if(reg == CD_REG_DTR) return static_cast<uint16_t>(this->_cdReadDtr(2));
		if(reg == CD_REG_CR4) this->cd->resultsRead = true;
	}
	return static_cast<uint16_t>(this->_readRegBE(this->cdRegs.data(), reg, 2));
}

// One 16-bit write cycle to register `reg`. `strobe` false holds back the command a write to CR4 requests: see the
// longword in _mmioWrite.
void SystemBus::_cdWriteReg(uint32_t reg, uint16_t value, bool strobe)
{
	if(this->cdBoard)
	{
		if(this->smpcCdHeld) return;   // as the high-level block held: the write is lost (#103)
		this->cdBoard->writeRegister(reg, value, strobe);
		if(reg == CD_REG_HIRQ || reg == CD_REG_HIRQ_MASK) this->_cdUpdateIrq();
		return;
	}
	if(this->smpcCdHeld || this->cdBootFields > 0) return;   // held, or not up yet: the write is lost (#103)
	// HIRQ: the hardware clears with ZEROS (HIRQ &= val in Yabause cs2.c and in Mednafen cdb.cpp). The value written
	// is the mask of bits to KEEP, not the bits to clear: the BIOS writes 0xFFBE to lower CMOK (bit0) and ESEL (bit6)
	// before sending a command and leave the rest intact.
	if(reg == CD_REG_HIRQ) { this->cdHirq &= value; this->_cdUpdateIrq(); return; }
	if(reg == CD_REG_HIRQ_MASK) { this->cdHirqMask = value; this->_cdUpdateIrq(); return; }
	// With a Put Sector Data in progress the data register takes the words to the buffer, not to cdRegs. Mirror of
	// the read in _cdReadReg.
	if(reg == CD_REG_DTR && this->cd && this->cd->dt.active && this->cd->dt.writing)
	{
		this->_cdWriteDtr(value, 2);
		return;
	}
	// CR1-CR4: what the host writes goes to the command latches, not to the responses it reads at the same addresses
	// (#80; the console: a host write to CR1 is not read back, #82). With one set, a periodic report the block wrote
	// between the host's CR3 and its CR4 was taken as the command: Sonic 3D Blast's Get Status ran as 0x23 and was
	// rejected, and its next file never loaded (docs/decisions.md).
	if(reg >= CD_CR_FIRST && reg <= CD_REG_CR4) this->_writeRegBE(this->cdHostCr.data(), reg - CD_CR_FIRST, value, 2);
	else this->_writeRegBE(this->cdRegs.data(), reg, value, 2);
	// Writing CR4 REQUESTS the command; the response arrives when the CD block finishes processing it (see
	// _cdCommandRequest and the timing model above).
	if(reg == CD_REG_CR4 && strobe) this->_cdCommandRequest();
}

void SystemBus::formatBackup()
{
    const std::string SIGNATURE = "BackUpRam Format";   // 16 characters
    auto& b = this->backupRam;
    // The 64 logical bytes of block 0 = 4 repetitions of the signature, at the ODD addresses.
    for(int i = 0; i < 64; i++)
        b[i * 2 + 1] = static_cast<uint8_t>(SIGNATURE[i % SIGNATURE.length()]);
}

// Leaves the internal backup memory as nothing has formatted it yet (chevoz_headless --unformatted, #32):
// all zeros, as the constructor finds it before formatBackup(), so the BIOS finds no signature and
// formatting it is its own work. The memory is the 256 Kbit battery backup RAM that a SYSRES keeps (SMPC
// User's Manual ST-169-R1, p. 29), in the 64 Kbyte region at 0x00180000 (SCU User's Manual, third
// version, Figure 1.3, p. 4).
//? What it holds after its battery dies, and whether a console's memory comes up formatted then, is not
//? in the manuals: zeros here, until the console says.
//ok, 22-11-2026
void SystemBus::blankBackup()
{
    this->backupRam.fill(0x00);
    this->backupDirty = false;
}

bool SystemBus::mountDisc(CdReader* reader)
{
    if(!reader || reader->tracks.empty()) return false;
    this->cdReader = reader;
    // The board's drive reads the image itself (#179); held by CDOFF it has the disc when CDON releases it.
    if(this->cdBoard) { this->cdBoard->mount(reader); return true; }
    // A block CDOFF holds in reset sees the disc when CDON releases it (_cdRelease, #103).
    if(this->smpcCdHeld || this->cdBootFields > 0) return true;
    // A tray closed by hand keeps the block's buffers, filters and settings, and raises no DCHG (spec/cdblock/play.md
    // section 5, no DCHG and no EFLS at any step). What the opening still had to show is shown.
    const bool closed = this->cd && (this->cd->phase == "bandeja" || this->cd->phase == "nodisc");
    if(closed)
    {
        if(this->cd->trayReports >= 3) this->_cdIrq(CD_HIRQ_DCHG);
        if(this->cd->trayReports >= 2) this->_cdIrq(CD_HIRQ_EFLS);
        this->cd->trayReports = 0;
    }
    else
    {
        this->cd = std::make_unique<CdState>();
        this->_cdStateInitial();
    }
    this->_cdBuildToc();
    this->_cdTranslateToc();
    // DISC JUST INSERTED: THE DRIVE IS BUSY, NOT READY (27-07-2026).
    //
    // It used to be left in PAUSE instantly, i.e. "ready to work in the same
    // cycle the disc appeared". No drive can do that: the motor has to
    // spin up, lock and read the TOC.
    //
    // And it is not cosmetic. Measured with diag/dchg-sequence.mjs, comparing booting with
    // the disc inserted against a hot disc change over the SAME time
    // window: with the drive "ready" instantly, the BIOS sees it can work, launches
    // Auth Device (0xE0) BEFORE reading the TOC, it does not complete, and it RETRIES the whole
    // sequence from scratch — 33 + 44 polling GetStatus and a whole cycle lost. With
    // the disc inserted from boot that does not happen, because the BIOS arrives when the
    // drive has already settled on its own.
    // It is the pattern this project already knows by heart: THE HARDWARE TAKES TIME, and
    // games (and the BIOS) sync on transitions. A chip that answers "ready" right
    // away breaks the wait the software programmed.
    //
    // The time: ~1 second (150 data sectors, the unit in which cdTick receives the
    // time). It is the order of the motor spin-up of a real CD drive; the exact value
    // is not published, and what matters is that there IS a transition
    // BUSY -> ready for the software to see.
    this->cd->phase = "starting";
    this->cd->pos.status = CD_ST_BUSY;
    // The console's drive took 3.12 s from its block's signature after CDON to the pause (#235); the ODE's 1 s is the
    // transition above, no figure. //? The console's power on with a disc wasn't measured: it's taken as after CDON.
    this->cdBootRest = static_cast<int32_t>((this->cdDriveOde ? CD_SPINUP_ODE_MS : CD_SPINUP_CONSOLE_MS) *
        CD_SECTORS_PER_SEC / CD_MS_PER_S);
    // No position until the drive's first report (spec/cdblock/play.md section 5).
    this->cd->startReported = false;
    this->_cdNoPosition();
    this->cd->currentSector = 150;
    if(!closed) this->_cdIrq(CD_HIRQ_DCHG);
    return true;
}
// ==== chunk system_bus_05 ====
// The tray opened by hand. The block keeps its buffers, filters and settings; DCHG comes at the drive's next report
// and EFLS at the one after (spec/cdblock/play.md, native.md play#28).
void SystemBus::ejectDisc()
{
	cdReader = nullptr;
	if(cdBoard) { cd = nullptr; cdBoard->eject(); return; }   // the board's drive (#179)
	if(smpcCdHeld || cdBootFields > 0) return;   // held, or not up yet: nothing to report (#103)
	_cdEnsureDrive();
	if(cd->phase == "bandeja") return;
	_cdOpenTray();
	cd->trayReports = 3;
}

void SystemBus::_cdEnsureDrive()
{
	if(cd || cdBoard || cdReader || smpcCdHeld || cdBootFields > 0) return;
	_cdStateInitial();
	_cdBuildToc();
	_cdTranslateToc();
	cd->tocBuf.fill(0xFF);
	//? The drive's search for a disc, status 0 for 3.26 s in the bench (a model after a JVC drive), isn't modelled:
	//? no console figure.
	cd->phase = "nodisc";
	cd->pos.status = CD_ST_NODISC;
	_cdNoPosition();
}

// A drive request (10, 11, 12) the drive can't run now (spec/cdblock/play.md, sections 5 and 0x10). With no disc it
// is answered and the tray opens. Before the drive's first report it is dropped; with the tray open or the disc still
// being read it is kept, and runs after the pause at 150.
bool SystemBus::_cdKeepRequest(const uint16_t* cr)
{
	CdState& cd = *this->cd;
	if(cd.phase != "nodisc" && cd.phase != "bandeja" && cd.phase != "starting") return false;
	const uint8_t status = cd.pos.status;
	cd.pos.status = CD_ST_BUSY;
	this->_cdRespStatus(false, 0);
	cd.pos.status = status;
	if(cd.phase == "nodisc")
	{
		this->_cdOpenTray();
		cd.trayReports = 4;
	}
	else if(cd.phase == "bandeja" || cd.startReported)
	{
		std::copy(cr, cr + 4, cd.kept.begin());
		cd.hasKept = true;
	}
	return true;
}

// The kept request, run once the disc is read: the host has its answer already, so CR1-CR4, CMOK and whatever
// command is on its way stay as they are.
void SystemBus::_cdRunKept()
{
	CdState& cd = *this->cd;
	cd.hasKept = false;
	uint8_t regs[CD_REG_CR4 + 2 - CD_CR_FIRST];
	std::memcpy(regs, this->cdRegs.data() + CD_CR_FIRST, sizeof regs);
	const bool read = cd.resultsRead;
	const uint16_t cmok = this->cdHirq & 0x0001;
	const auto cr = this->cdCmdCr;
	for(size_t i = 0; i < 4; i++) this->cdCmdCr[i] = cd.kept[i];
	this->_cdExecute();
	this->cdCmdCr = cr;
	std::memcpy(this->cdRegs.data() + CD_CR_FIRST, regs, sizeof regs);
	cd.resultsRead = read;
	this->cdHirq = (this->cdHirq & ~0x0001) | cmok;
	this->_cdUpdateIrq();
}

// Internal state of the CD block with a disc mounted.
void SystemBus::_cdStateInitial()
{
	auto cd = std::make_unique<CdState>();

	// --- Sector buffers: 200 x 2352 raw bytes in a single block ---
	cd->data.resize(CD_BUFFERS * CD_SECTOR_SIZE);
	cd->free = {};                     // stack of free buffer indices
	cd->part.resize(CD_PARTITIONS);   // 24 partitions: list of buffer indices
	cd->filters.resize(CD_PARTITIONS); // 24 filters
	cd->driveConn = 0xFF;             // filter connected to the drive output
	cd->lastDest = 0xFF;              // last partition that received a sector

	// --- Current pickup position (what is reported in CR1-CR4) ---
	cd->pos.status = CD_ST_BUSY;
	cd->pos.fad = 0xFFFFFF;
	cd->pos.relFad = 0xFFFFFF;
	cd->pos.tno = 0xFF;
	cd->pos.idx = 0xFF;
	cd->pos.ctrlAdr = 0xFF;
	cd->pos.isCdrom = true;
	cd->pos.repcount = 0;

	// --- Drive ---
	cd->phase = "paused";              // "paused" | "seeking" | "playing" | "stopped" | "starting"
	cd->currentSector = 150;           // FAD the next step will read
	cd->accum = 0;                     // fractional accumulator of sectors per tick
	cd->playStart = 0x800000;          // CurPlayStart (encoded: bit23 = it is a FAD)
	cd->playEnd = 0x800000;            // CurPlayEnd
	cd->playRepeat = 0;                // how many times to repeat the range
	cd->repetitionsDone = 0;
	cd->playEndIrq = 0;                // HIRQ to fire on finishing (PEND / EFLS)
	cd->pendLateRest = 0;              // the late PEND's wait (#285)
	cd->seekRemaining = 0;             // drive steps the seek in progress still needs
	cd->seekReportRest = 0;            // the seek's own FAD not reported yet (#284)
	cd->seekBusyRest = 0;
	cd->seekFromFad = 0;
	cd->sectorsAfterSeek = 2;          // sectors read since the last seek (2 = already in steady state)
	cd->playLockPending = false;       // the console's drive's first Play after its spin-up still to come (#235)
	cd->playCmdStart = 0;              // last parameters of the Play command
	cd->playCmdEnd = 0;
	cd->playCmdRep = 0;

	// --- Scan: fast forward/rewind (command 0x12) ---
	// ScanMode/ScanCounter from Mednafen cdb.c. The scan is NOT a separate drive
	// phase: it rides on the "playing" one (over there DRIVEPHASE_SCAN exists
	// in the enum and nobody uses it, precisely because of this).
	cd->scanMode = -1;                 // -1 = no scan, 0 = forward, 1 = backward
	cd->scanCount = 0;                 // "cost" accumulated since the last jump
	// scanBuf is std::array<uint8_t, 2352> in header. JS uses Uint8Array(CD_SECTOR_SIZE).
	// CD_SECTOR_SIZE is 2352. So it matches.

	// --- Search by FAD (commands 0x55 / 0x56) ---
	// spos = index of the sector found inside the partition (0xFFFF = there was
	// none), fad = its FAD, pnum = which partition was searched.
	cd->fadSearch.fad = 0;
	cd->fadSearch.spos = 0;
	cd->fadSearch.pnum = 0;

	// --- Disc authentication (Get Auth Status) ---
	// 0 = not authenticated (the hardware does NOT deliver sectors), 1 = audio CD,
	// 2 = non-Saturn data, 4 = valid Saturn disc.
	cd->authType = 0x00;

	// --- Data transfer to the host (Get Sector Data / Get TOC...) ---
	// `writing` = Put Sector Data (the host writes and the CD block receives);
	// `fnum` is the filter those buffers go out through on closing (End Data
	// Transfer). It is not used in read transfers.
	cd->dt.active = false;
	cd->dt.writing = false;
	cd->dt.list = {};
	cd->dt.currentIdx = 0;
	cd->dt.offWord = 0;
	cd->dt.remaining = 0;
	cd->dt.total = 0;
	cd->dt.freeAtEnd = false;
	cd->dt.fnum = 0;
	cd->getSecLen = 0;                 // index: 0=2048 1=2336 2=2340 3=2352
	cd->putSecLen = 0;
	cd->computedSize = 0;              // result of Calc Actual Size, in 16-bit WORDS

	cd->resultsRead = !this->cdSignaturePresent;   // a report waits for the host's CR4 read, the signature too

	// --- TOC and subchannel ---
	cd->toc = CdToc();
	cd->tocBuf.fill(0); // JS: new Uint8Array(0xCC * 2) -> 408 bytes
	// The header defines tocBuf as std::array<uint8_t, 408>.
	
	cd->subQ.fill(0); // JS: new Uint8Array(5 * 2) -> 10 bytes. Header: std::array<uint8_t, 16>.
	
	cd->subRW.fill(0); // JS: new Uint8Array(12 * 2) -> 24 bytes. Header: std::array<uint8_t, 4>.

	// --- CD block filesystem (commands 0x70-0x75) ---
	// The real CD block parses the ISO9660 ON ITS OWN: the BIOS/the game do not read
	// directory sectors, they send Change Dir / Read Dir and then ask for the
	// already digested file info table. That table is 256 entries of 12 bytes
	// (FAD, size, interleave unit, gap size, file number,
	// attributes), and it is delivered through the DTR as "virtual buffer" 0xF0.
	// Entries 0 and 1 are always "." and ".." of the current directory; from 2
	// onwards goes the window the last Read Dir asked for.
	cd->fileInfo.fill(0); // JS: new Uint8Array(256 * CD_FI_SIZE). Header: std::array<uint8_t, 3072>.
	// 256 * 12 = 3072. Matches.
	cd->fileInfoValid = false; // a directory was already read (if not, 0x70-0x74 reject)
	cd->fileInfoCount = 0;     // how many valid entries there are from 2 onwards (0..254)
	cd->fileInfoOffs = 2;      // which file id corresponds to entry 2 of the table
	cd->fileInfoMore = false;  // the directory had more entries than fit
	cd->rootDir.fill(0); // JS: new Uint8Array(CD_FI_SIZE). Header: std::array<uint8_t, 32>.
	cd->rootDirValid = false;

	// Filesystem state machine. It is asynchronous: the commands only
	// start it and the real work (reading the PVD, walking the directory) is done
	// sector by sector from cdTick, same as on the hardware. When it finishes
	cd->fls.active = false;
	cd->fls.doAuth = false;
	cd->fls.abort = false;
	cd->fls.pnum = 0;
	cd->fls.fioffs = 2;
	cd->fls.fiaoffs = 0;
	cd->fls.gen = false;
	cd->fls.pbuf.fill(0); // JS: new Uint8Array(2048). Header: std::array<uint8_t, 2048>.
	cd->fls.pbufOffs = 0;
	cd->fls.totalCount = 0;
	cd->fls.totalMax = 0;
	cd->fls.record.fill(0); // JS: new Uint8Array(256). Header: std::array<uint8_t, 32>.
	cd->fls.recordCount = 0;

	// Free buffers: all of them, in order.
	for (int32_t i = CD_BUFFERS - 1; i >= 0; i--)
		cd->free.push_back(i);
	// Empty partitions.
	for (int32_t i = 0; i < CD_PARTITIONS; i++)
		cd->part[i] = {};
	// Filters in their default state: "true" output to their own partition,
	// "false" output disconnected, no conditions.
	for (int32_t i = 0; i < CD_PARTITIONS; i++)
	{
		cd->filters[i].mode = 0;
		cd->filters[i].fad = 0;
		cd->filters[i].range = 0;
		cd->filters[i].file = 0;
		cd->filters[i].channel = 0;
		cd->filters[i].submode = 0;
		cd->filters[i].submodeMask = 0;
		cd->filters[i].cinfo = 0;
		cd->filters[i].cinfoMask = 0;
		cd->filters[i].connTrue = i;
		cd->filters[i].connFalse = 0xFF;
	}
	this->cd = std::move(cd);
}

// CD block software reset (Initialize command with bit0). Leaves the filters,
// buffers and the transfer as freshly powered on, without unmounting the disc.
void SystemBus::_cdSoftReset()
{
	CdState* cd = this->cd.get();
	cd->getSecLen = 0;
	cd->putSecLen = 0;
	cd->computedSize = 0;
	// The result of the last search by FAD is lost too (Mednafen's SWReset
	// resets FADSearch next to CalcedActualSize). scanMode is NOT: over there
	// SWReset does not touch it, only the power-on reset does.
	cd->fadSearch.fad = 0;
	cd->fadSearch.spos = 0;
	cd->fadSearch.pnum = 0;
	cd->driveConn = 0xFF;
	cd->lastDest = 0xFF;
	// Nothing the commands before had left to happen.
	cd->late.clear();
	cd->settingRest = 0;
	cd->dataRest = 0;
	cd->requestFresh = false;
	cd->copy = CdCopy();
	cd->dt.active = false;
	cd->dt.writing = false;
	cd->dt.list = {};
	cd->dt.currentIdx = 0;
	cd->dt.offWord = 0;
	cd->dt.remaining = 0;
	cd->dt.total = 0;
	cd->dt.freeAtEnd = false;
	cd->dt.fnum = 0;
	for (int32_t i = 0; i < CD_PARTITIONS; i++)
	{
		cd->filters[i].connTrue = i;
		cd->filters[i].connFalse = 0xFF;
		this->_cdResetCondFilter(i);
		cd->part[i] = {};
	}
	cd->free = {};
	for (int32_t i = CD_BUFFERS - 1; i >= 0; i--)
		cd->free.push_back(i);
	cd->playEndIrq = 0;
	cd->pendLateRest = 0;
	cd->playEnd = 0x800000;
	cd->playRepeat = 0;
	// The reset throws away what the filesystem had cached (Mednafen's SWReset):
	// the PVD and the directory have to be read again.
	this->_cdFlsReset();
	cd->fileInfoValid = false;
	cd->rootDirValid = false;
}

// Leaves the filesystem machine idle (no operation in progress).
void SystemBus::_cdFlsReset()
{
	CdFls* f = &this->cd->fls;
	f->active = false;
	f->doAuth = false;
	f->authDelay = 0;
	f->abort = false;
	f->takeRest = 0;
	f->gen = false;
	// The JS drops its generator (gen = null) and the next operation starts from the top; the
	// C++ state machine has to be put back to its start by hand. Without it the Change Directory
	// that follows Auth Device resumed at step 1 (waiting for the auth sector) and never sought
	// the volume descriptors: measured with --events at frame 417 (#29). //ok, 21-11-2026
	f->genStep = 0;
	f->readI = 0;
	f->pbufOffs = 0;
	f->totalCount = 0;
	f->totalMax = 0;
	f->recordCount = 0;
}

// ------------------------------- TOC -------------------------------

// Builds the CD block's TOC from the reader's tracks. Index 100 is the
// lead-out (end of the disc), same as in Mednafen.
void SystemBus::_cdBuildToc()
{
	CdToc t;
	// t.tracks needs to hold 101 entries (0-100).
	// Header: std::vector<CdTrack> tracks;
	// JS: t.tracks = [] then t.tracks[i] = ... for i 0..100.
	t.tracks.resize(101);
	t.first = 99;
	t.last = 1;
	t.discType = 0x00;
	for (int32_t i = 0; i <= 100; i++)
	{
		t.tracks[i].valid = false;
		t.tracks[i].lba = 0;
		t.tracks[i].control = 0x4;
		t.tracks[i].adr = 1;
	}

	uint32_t lbaEnd = 0;
	if (this->cdReader)
	{
		// for(const p of this.cdReader.tracks)
		for (const CdReader::Track& p : this->cdReader->tracks)
		{
			int32_t n = static_cast<int32_t>(p.number);
			if (n < 1 || n > 99) continue;
			// control bit2 (0x4) = data track; audio ones go at 0.
			t.tracks[n].valid = true;
			t.tracks[n].lba = p.lbaStart;
			t.tracks[n].control = (p.type == "audio") ? 0x0 : 0x4;
			t.tracks[n].adr = 1;
			if (n < t.first) t.first = n;
			if (n > t.last)  t.last  = n;
			if (p.lbaEnd + 1 > lbaEnd) lbaEnd = p.lbaEnd + 1;
		}
	}
	if (t.first > t.last) t.first = t.last;
	// Lead-out: starts right after the last sector of the disc.
	t.tracks[100].valid = true;
	t.tracks[100].lba = lbaEnd;
	t.tracks[100].control = t.tracks[t.last].control;
	t.tracks[100].adr = 1;
	this->cd->toc = t;
}

// Translates the TOC into the 408-byte format Get TOC returns: 99 track
// entries + POINT A0 (first track) + POINT A1 (last) + lead-out.
void SystemBus::_cdTranslateToc()
{
	CdToc* t = &this->cd->toc;
	uint8_t* buf = this->cd->tocBuf.data();
	auto writeFad = [buf](uint32_t o, uint8_t ctrlAdr, uint32_t fad) {
		buf[o] = ctrlAdr;
		buf[o+1] = (static_cast<uint32_t>(fad) >> 16) & 0xFF;
		buf[o+2] = (static_cast<uint32_t>(fad) >> 8) & 0xFF;
		buf[o+3] = fad & 0xFF;
	};
	uint32_t o = 0;
	for (int32_t i = 1; i < 100; i++, o += 4)
	{
		const CdTrack& p = t->tracks[i];
		if (p.valid)
		{
			// p.lba + 150
			writeFad(o, (p.control << 4) | p.adr, p.lba + 150);
		}
		else
		{
			buf[o] = 0xFF;
			buf[o+1] = 0xFF;
			buf[o+2] = 0xFF;
			buf[o+3] = 0xFF;
		}
	}
	// POINT = A0: first track + disc type.
	const CdTrack& p0 = t->tracks[t->first];
	buf[o] = (p0.control << 4) | p0.adr;
	buf[o+1] = t->first;
	buf[o+2] = t->discType;
	buf[o+3] = 0;
	o += 4;
	// POINT = A1: last track.
	const CdTrack& p1 = t->tracks[t->last];
	buf[o] = (p1.control << 4) | p1.adr;
	buf[o+1] = t->last;
	buf[o+2] = 0;
	buf[o+3] = 0;
	o += 4;
	// Lead-out.
	const CdTrack& p100 = t->tracks[100];
	writeFad(o, (p100.control << 4) | p100.adr, p100.lba + 150);
}

// --------------------- responses and status -------------------------

// Sets HIRQ bits and re-evaluates the CD interrupt.
void SystemBus::_cdIrq(uint16_t bits)
{
	if(this->traceEvents) this->_traceMmio('i', 0x05890008, 2, bits);   // --events: HIRQ bits the CD block raises
	if(alertHook && (bits & CD_HIRQ_BFUL) && !(this->cdHirq & CD_HIRQ_BFUL)) alertHook("cd-buffer-full", 0x05890008, 2, "the CD block's buffer is full (BFUL)");
	this->cdHirq |= (bits & 0xFFFF);
	this->_cdUpdateIrq();
	// Wake the pollers RIGHT NOW: a CD event (sector delivered, transfer
	// ready, play finished) is exactly what the games' spin loops wait for
	// reading HIRQ or the sector count. With the idle skip, the sleeping CPU
	// only re-evaluated its loop at the edge of the next chunk (~1700 cycles late);
	// on real HW it leaves the loop in ~10 cycles. Arriving late at a stream
	// boundary made the sequencer see 2-3 accumulated sectors where it expected
	// 1 (Sonic's crashes at the video boundaries). Clearing idle here takes them
	// out of the skip on the next step, as it should.
	if (this->cpuMaster) this->cpuMaster->idle = false;
	if (this->cpuSlave) this->cpuSlave->idle = false;
}

// Flags the firmware raises after its answer (#180). A SAROO answers in the block's place, its times unmeasured: at
// once, as before.
void SystemBus::_cdIrqLate(uint16_t bits, double cycles)
{
	if(this->cdDriveSaroo || cycles <= 0) { this->_cdIrq(bits); return; }
	// The firmware only ever sets flags (spec/cdblock/interface.md 2): one asked for while the same one is pending
	// takes nothing from it, and each rises at its own time.
	std::vector<CdLate>& late = this->cd->late;
	if(late.size() < CD_LATE_MOST) late.push_back({ cycles / CD_CYCLES_PER_SECTOR, bits });
	else late.back().bits |= bits;
}

// The block's cycles from the CR4 write to CMOK for the command in `cr`, from an idle firmware
// (spec/cdblock/interface.md 2 and the Timing of each command in buffer.md, play.md and files.md; the middle of a
// range). //? 48, 52, 55, 65, 66 and E0, E1 have none: the middle of the whole span, 136..370.
double SystemBus::_cdCommandCycles(const std::array<uint32_t, 4>& cr) const
{
	const uint8_t cmd = (cr[0] >> 8) & 0xFF;
	const bool open = this->cd && this->cd->dt.active;
	if(this->cd && this->cd->fls.active && this->cd->fls.doAuth) return 155;   // refused while a disc check runs
	if(open && (cmd == 0x02 || cmd == 0x20 || cmd == 0x61 || cmd == 0x63 || cmd == 0x64 || cmd == 0x73)) return 240;   // WAIT
	switch(cmd)
	{
		case 0xFF: return 140;
		case 0x00: return 186;
		case 0x01: return 177;
		case 0x02: return 201;
		case 0x03: return 360;
		case 0x04: return 216;
		case 0x05: return 300;
		case 0x06: return open ? 238 : 207;
		case 0x10: return 330;
		case 0x11: case 0x12: return 315;
		case 0x20: return 323;
		case 0x30: return 375;
		case 0x31: return 248;
		case 0x32: return 262;
		case 0x40: case 0x42: case 0x44: return 245;
		case 0x41: return 280;
		case 0x43: return 292;
		case 0x45: return 335;
		case 0x46: return 325;
		case 0x47: return 302;
		case 0x50: return 305;
		case 0x51: return 265;
		case 0x53: return 242;
		case 0x54: return 525;
		case 0x56: return 255;
		case 0x60: return 315;
		case 0x61: return 368;
		case 0x62: return 355;
		case 0x63: return 495;
		case 0x64: return 331;
		case 0x67: return 245;
		case 0x70: return 405;
		case 0x71: return 360;
		case 0x72: return 325;
		case 0x73: return 395;
		case 0x74: return 450;
		case 0x75: return 280;
		case 0x07: case 0x80: case 0xE3: case 0x90: return 217;   // rejected codes
		default: return 253;
	}
}

// The late flags, the setting under way, the file system's take-up and the copy, by the time cdTick gives.
void SystemBus::_cdLateStep(double sectors)
{
	CdState& cd = *this->cd;
	uint16_t bits = 0;
	for(CdLate& flag : cd.late)
	{
		flag.rest -= sectors;
		if(flag.rest <= 0) bits |= flag.bits;
	}
	cd.late.erase(std::remove_if(cd.late.begin(), cd.late.end(), [](const CdLate& flag) { return flag.rest <= 0; }), cd.late.end());
	if(cd.settingRest > 0) cd.settingRest -= sectors;
	if(cd.dataRest > 0) cd.dataRest -= sectors;
	if(cd.fls.takeRest > 0) cd.fls.takeRest -= sectors;
	if(bits) this->_cdIrq(bits);
	if(!cd.copy.active) return;
	cd.copy.rest -= sectors;
	while(cd.copy.active && cd.copy.rest <= 0) this->_cdCopyFile();
}

// The next sector of a copy or move through the destination's filter; ECPY after the last. A copy takes ~11,000
// cycles a sector and a move ~450 (spec/cdblock/buffer.md 0x65, 0x66).
void SystemBus::_cdCopyFile()
{
	CdState& cd = *this->cd;
	CdCopy& job = cd.copy;
	const int32_t b = job.list[job.next];
	int32_t bd = b;
	if(!job.move)
	{
		if(cd.free.empty()) { this->_cdCopyCut(); return; }   //? a buffer filled meanwhile: not measured
		bd = this->_cdBufAlloc();
		std::copy(cd.data.begin() + b * CD_SECTOR_SIZE, cd.data.begin() + (b + 1) * CD_SECTOR_SIZE,
			cd.data.begin() + bd * CD_SECTOR_SIZE);
	}
	this->_cdFilterBuffer(job.dst, bd);
	job.next++;
	job.rest += (job.move ? 450.0 : 11000.0) / CD_CYCLES_PER_SECTOR;
	if(cd.free.empty()) this->_cdIrq(CD_HIRQ_BFUL);
	if(job.next >= job.list.size())
	{
		job.active = false;
		job.list.clear();
		this->_cdIrq(CD_HIRQ_ECPY);
	}
}

// The source's reader or the destination's input taken by something else: 67 answers 1, what was filed stays and a
// move's other sectors are freed (spec/cdblock/buffer.md 0x65, 0x66, native.md buffer#13 and #14).
void SystemBus::_cdCopyCut()
{
	CdCopy& job = this->cd->copy;
	if(!job.active) return;
	if(job.move)
		for(size_t i = job.next; i < job.list.size(); i++) this->_cdBufFree(job.list[i]);
	job.active = false;
	job.list.clear();
	job.error = 1;
	this->_cdIrq(CD_HIRQ_ECPY);
	this->_cdVerifyResume();
}

// The tray opened by 05: the drive stops, the position and the TOC are forgotten and the authentication dropped.
void SystemBus::_cdOpenTray()
{
	CdState& cd = *this->cd;
	cd.phase = "bandeja";
	cd.pos.status = CD_ST_BUSY;   // 0 until the report that says OPEN (spec/cdblock/play.md section 3)
	cd.hasKept = false;
	// The file system's state is reset: what EFLS tells the host (play.md section 4).
	this->_cdFlsReset();
	cd.fileInfoValid = false;
	cd.rootDirValid = false;
	// No position is known with the tray open: every byte of it reads FFH (native.md play#5, drive#7).
	this->_cdNoPosition();
	// Nor the TOC: 02 gives FFH in every byte and 03 FFFF FFFF until a disc is in again (native.md play#2).
	cd.tocBuf.fill(0xFF);
	cd.authType = 0x00;
	cd.playEndIrq = 0;
	cd.pendLateRest = 0;
	cd.playRepeat = 0;
	cd.scanMode = -1;
}

// Ends an open get from partition `pnum`, or from any with -1: 06 then answers FFFFFFH. What it was going to free
// is freed.
void SystemBus::_cdCutGet(int32_t pnum)
{
	CdState& cd = *this->cd;
	auto& dt = cd.dt;
	if(!dt.active || dt.writing || dt.list.empty() || dt.list[0] < 0 || dt.list[0] >= static_cast<int32_t>(CD_BUFFERS)) return;
	if(pnum >= 0 && std::find(cd.part[pnum].begin(), cd.part[pnum].end(), dt.list[0]) == cd.part[pnum].end()) return;
	dt.active = false;
	if(dt.freeAtEnd) for(const auto& b : dt.list) this->_cdBufFree(b);
}

// The position when none is known, as a report gives it: CR1's low byte and the rest FFH.
void SystemBus::_cdNoPosition()
{
	CdPos& p = this->cd->pos;
	p.isCdrom = true;
	p.fad = 0xFFFFFF; p.relFad = 0xFFFFFF;
	p.ctrlAdr = 0xFF; p.idx = 0xFF; p.tno = 0xFF;
}

// Base status that goes in the high byte of CR1 (Mednafen's MakeBaseStatus).
uint8_t SystemBus::_cdStatusBase(bool rejected, uint8_t mod)
{
	if (rejected) return CD_ST_REJECTED;
	return (this->cd->pos.status | mod) & 0xFF;
}

// Writes CR1-CR4 with the position report (MakeReport). It does not fire CMOK:
// it is used both by command responses and by the hardware's periodic report.
void SystemBus::_cdMakeReport(bool rejected, uint8_t mod)
{
	const CdPos& p = this->cd->pos;
	// Bit 7 is set while data sectors are read: a paused drive reads 0 there. With no position the byte is FFH
	// (spec/cdblock/interface.md 4.2 and play.md; native.md interface#8).
	const bool mark = p.isCdrom && (this->cd->phase == "playing" || p.fad == 0xFFFFFF);
	this->_cdWriteCr(
		(this->_cdStatusBase(rejected, mod) << 8) | (p.fad == 0xFFFFFF ? 0xFF : (mark ? 0x80 : 0x00) | (p.repcount & 0x7F)),
		(p.ctrlAdr << 8) | p.tno,
		(p.idx << 8) | ((static_cast<uint32_t>(p.fad) >> 16) & 0xFF),
		p.fad & 0xFFFF);
}
// ==== chunk system_bus_06 ====
void SystemBus::_cdWriteCr(uint16_t r0, uint16_t r1, uint16_t r2, uint16_t r3)
{
	this->_writeRegBE(this->cdRegs.data(), 0x18, r0 & 0xFFFF, 2);
	this->_writeRegBE(this->cdRegs.data(), 0x1C, r1 & 0xFFFF, 2);
	this->_writeRegBE(this->cdRegs.data(), 0x20, r2 & 0xFFFF, 2);
	this->_writeRegBE(this->cdRegs.data(), 0x24, r3 & 0xFFFF, 2);
}

// CD BLOCK SIGNATURE. The block has its own CPU (an SH-1) with firmware: on
// power-on it leaves in CR1-CR4 the ASCII string "CDBLOCK" to announce it finished
// booting. Values from Cs2Reset (Yabause cs2.c):
//   CR1 = ( 0 <<8)|'C'   CR2 = ('D'<<8)|'B'   CR3 = ('L'<<8)|'O'   CR4 = ('C'<<8)|'K'
// Read as 8 big-endian bytes they give "\0CDBLOCK", which is EXACTLY what the
// BIOS compares (8-byte memcmp against its literal at 0x4DB0, routine 0x4A9C).
// If it does not match, its "is there a CD block?" routine returns 0 and the BIOS never sends it a
// single command: without commands there is no authentication, no filesystem, no game.
// The signature stays until the host's FIRST command (see cdTick): the periodic
// report must not overwrite it before the BIOS gets to read it.
//ok, 16-07-2026
void SystemBus::_cdPresentSignature()
{
	this->_cdWriteCr(0x0043, 0x4442, 0x4C4F, 0x434B);   // "\0CDBLOCK"
	this->cdSignaturePresent = true;
	if(this->cd) this->cd->resultsRead = false;
}

// CD block reset through the console's Reset button: the block's firmware
// boots again and presents the signature anew. Without this, a second reset
// finds the signature already consumed and the disc does not boot. It does not unmount the disc (the
// reset does not open the tray).
//ok, 16-07-2026
void SystemBus::resetCdBlock()
{
	if(this->smpcCdHeld) { this->_cdRelease(); return; }
	// The board's SH-1 starts again from its reset vector (#179), where the high-level block presents its signature.
	if(this->cdBoard) { this->cdBoard->reset(); return; }
	if(this->cdBootFields > 0) return;   // coming up: _cdBootEnd presents it (#103)
	this->_cdPresentSignature();
}

// The VDP1 system registers a reset leaves undefined: apart from the plot trigger register (PTMR), every write-only
// register holds an undefined value after power-on and after a reset (ST-013-R3, section 4; TVMR 4.1, FBCR
// 4.2, EWDR, EWLR and EWRR 4.4). PTMR is cleared to 00B on power-on or reset (4.3).
static constexpr uint32_t VDP1_TVMR_AT = 0x00;
static constexpr uint32_t VDP1_FBCR_AT = 0x02;
static constexpr uint32_t VDP1_EWDR_AT = 0x06;
static constexpr uint32_t VDP1_EWLR_AT = 0x08;
static constexpr uint32_t VDP1_EWRR_AT = 0x0A;
static constexpr uint32_t VDP1_MODR_AT = 0x16;
static constexpr uint16_t VDP1_MODR_VERSION = 0x1000;   // VER, bits 15-12: "The value is 1" (4.9, p. 57)
static constexpr uint32_t VDP1_KEPT_AT_CLOCK_CHANGE[] = { VDP1_EWDR_AT, VDP1_EWLR_AT, VDP1_EWRR_AT };
static constexpr uint32_t VDP1_ZERO_AT_CLOCK_CHANGE[] = { VDP1_TVMR_AT, VDP1_FBCR_AT };

// The clock change's reset of the LSIs the bus holds: ST-169-R1 (p.30, p.31; #102) says VDP1, VDP2, SCU and SCSP
// get their power-on defaults, while the CD block and Work RAM keep their contents and VRAM does not. The power-on
// values are the constructor's, copied from a bus built now, so there is one description of them. The VDP1 and VDP2
// objects are the machine's (smpcVdpResetDue).
// What the memories and the VDP1's write-only registers hold after it was measured on the console with
// sdk/tests/clock_change (#153, 04-12-2026, CKCHG352 from the 320 mode, against its control without the command):
// VDP1 VRAM, both frame buffers, VDP2 VRAM and colour RAM keep every word, against p.30's "VRAM: Not retained";
// MODR goes from 10B0H to 1000H, so TVMR and FBCR are 0 (TVM, VBE, FCM, DIL, DIE and EOS; the 1-cycle mode); EWDR,
// EWLR and EWRR keep what they held (the 1-cycle mode's erase then writes the old EWDR in the old area at every
// field, PTMR at 00B). Street Fighter Alpha, which writes 01B to PTMR right after its CKCHG352 without writing a list,
// needs the kept VDP1 VRAM (#146).
//? FBCR's FCT and TVMR's bits MODR doesn't show are taken as 0 with the rest; the VDP2's registers are its power on's
//? (not read by the disc).
//? The sound RAM and the 68000 are in neither list: both are left as they are (Mednafen's smpc.c turns the 68000
//? off too). The SMPC keeps its own state.
void SystemBus::_clockChangeReset()
{
	const auto fresh = std::make_unique<SystemBus>();
	// SCU: what it had raised goes with it.
	this->_scuWithdraw(0xFFFFFFFFu);
	this->scuRegs = fresh->scuRegs;
	this->scuTimer0 = fresh->scuTimer0;
	this->scuTimer1Count = fresh->scuTimer1Count;
	this->scuTimer1Stopped = fresh->scuTimer1Stopped;
	this->scuTimer1MatchT0 = fresh->scuTimer1MatchT0;   // #110's line match, with the count it goes with
	this->scuHeld = fresh->scuHeld;
	this->scuRisePassed = fresh->scuRisePassed;
	this->scuDmaEndKept = fresh->scuDmaEndKept;
	this->scuDmaRuns.clear();   // the engine is free again: since #145 it is free when no run is left
	this->scuDsp->reset();
	if(this->plan) this->plan->cancel(EV_SCU_DSP);
	// VDP1: its VRAM and the frame buffer kept (above; the displayed bank is the Vdp1 object's, which the machine
	// carries over), the registers the power on's but for the erase's, which keep what they held. TVMR and FBCR at 0.
	// The status registers and PTMR are the power on's, and a bank change, erase or draw asked for before the reset is
	// dropped with it.
	const std::vector<uint8_t> held = this->vdp1Regs;
	this->vdp1Regs = fresh->vdp1Regs;
	for(const uint32_t at : VDP1_KEPT_AT_CLOCK_CHANGE)
	{
		this->vdp1Regs[at] = held[at];
		this->vdp1Regs[at + 1] = held[at + 1];
	}
	for(const uint32_t at : VDP1_ZERO_AT_CLOCK_CHANGE)
	{
		this->vdp1Regs[at] = 0;
		this->vdp1Regs[at + 1] = 0;
	}
	// MODR shows those settings and the VDP1's version, 1 (ST-013-R3, 4.9, p. 57): 1000H, as the console reads it
	// right after the command's NMI, before any frame change has refreshed it.
	this->vdp1Regs[VDP1_MODR_AT] = VDP1_MODR_VERSION >> 8;
	this->vdp1Regs[VDP1_MODR_AT + 1] = VDP1_MODR_VERSION & 0xFF;
	this->vdp1ChangeManual = fresh->vdp1ChangeManual;
	this->vdp1EraseManual = fresh->vdp1EraseManual;
	this->vdp1VbeTaken = fresh->vdp1VbeTaken;   // the level goes with TVMR, 0 now (#329)
	this->vdp1EraseDisplayManual = fresh->vdp1EraseDisplayManual;
	this->vdp1PlotRequest = fresh->vdp1PlotRequest;
	// VDP2: VRAM and colour RAM kept (above), the registers the power on's.
	this->vdp2Regs = fresh->vdp2Regs;
	this->vdp2SpriteWin = fresh->vdp2SpriteWin;
	this->vdp2WriteDone.clear();
	this->vdp2WriteLast = fresh->vdp2WriteLast;
	this->vdp2CpuTimings = fresh->vdp2CpuTimings;
	this->vdp2TimingsPerCycle = fresh->vdp2TimingsPerCycle;
	this->vdp2CpuGen++;
	this->tvstat = fresh->tvstat;
	this->_applyRegionTvstat();
	this->hcntLatch = fresh->hcntLatch;
	this->vcntLatch = fresh->vcntLatch;
	// SCSP: its registers and its engine; the harness's hooks go over to the new engine. They are given the engine
	// that calls them (#251): before, they kept the one they were attached to, and read it after it was deleted here.
	// The samples the old engine made since the frame's last drain go over to the new one with its count, --audio's
	// index of the next sample (#61), as over a SYSRES (machine.cpp, systemReset): before #256 they went with it and
	// the count went on from what was drained; before #251 it started again at 0.
	this->scspRam = fresh->scspRam;
	this->scsp = fresh->scsp;
	auto keyHook = this->scspEngine->keyHook;
	auto setHook = this->scspEngine->setHook;
	auto endHook = this->scspEngine->endHook;
	const ScspEngine::Output audioOut = this->scspEngine->takeOutput();
	delete this->scspEngine;
	this->scspEngine = new ScspEngine(this);
	this->scspEngine->keyHook = keyHook;
	this->scspEngine->setHook = setHook;
	this->scspEngine->endHook = endHook;
	this->scspEngine->putOutput(audioOut);
	if(this->ringWatch) this->ringWatch->restart();   // the DSP's program went with the registers (#328)
	this->_buildPages();
	// The CD block is retained, and its interrupt line with it: the SCU at power on sees it again.
	this->_cdUpdateIrq();
}

// The CD block's registers, its latches and its command in flight as the constructor leaves them.
void SystemBus::_cdRegistersPowerOn(const SystemBus& fresh)
{
	this->cdRegs = fresh.cdRegs;
	this->cdHostCr = fresh.cdHostCr;
	this->cdHirq = fresh.cdHirq;
	this->cdHirqMask = fresh.cdHirqMask;
	this->cdCmdPending = fresh.cdCmdPending;
	this->cdCmdCr = fresh.cdCmdCr;
	this->cdCmdWaited = fresh.cdCmdWaited;
	this->cdCmdAt = fresh.cdCmdAt;
	this->cdSignaturePresent = fresh.cdSignaturePresent;
	this->cdBootRest = fresh.cdBootRest;
}

// CDOFF: "Turns off CD"; issuing it makes the CD buffer (DRAM) contents get discarded
// (ST-169-R1 p.28, #103). The block's state goes, buffers, partitions and filters with it; the disc stays in the
// drive. Held, the console's block read FFFF in CR1-CR4 and HIRQ at once and a second later, a host write to CR1
// was not read back, and a command got no answer (cd_onoff 0.1.0, 04-12-2026): _cdReadReg gives FFFF, _cdWriteReg
// drops the write, and nothing runs.
void SystemBus::_cdHold()
{
	// The board's SH-1 held in reset (#179): it runs nothing, and the host reads the held block's FFFF (_cdReadReg).
	if(this->cdBoard)
	{
		this->smpcCdHeld = true;
		this->cdBoard->hold();
		this->_cdDriveSwap();
		return;
	}
	const auto fresh = std::make_unique<SystemBus>();
	this->_cdRegistersPowerOn(*fresh);
	this->cdRegs.fill(0);
	this->cdHirq = 0;
	this->cdSignaturePresent = false;
	this->cd.reset();
	this->cdBootFields = 0;
	this->smpcCdHeld = true;
	this->_cdDriveSwap();
}

// The drive's second disc (#299): the first CDOFF after it was given puts it in the drive, with the block held, so
// mountDisc only leaves it there: the high-level block finds it when CDON's _cdBootEnd mounts it, and the board's drive
// is given it while its SH-1 is in reset, as a disc in the drive at power on. Once: a later CDOFF keeps the disc.
//? No tray is modelled: on the console a disc is changed by opening the tray, whose times and the DCHG the block
//? reports weren't measured. A disc put in while the block is held needs none of them; one changed with the block on
//? is not asked here.
void SystemBus::_cdDriveSwap()
{
	if(!this->cdDriveNext) return;
	CdReader* const next = this->cdDriveNext;
	this->cdDriveNext = nullptr;
	this->mountDisc(next);
}

// The drive's wiring as a state loads it (#312): the disc it holds and the one waiting for CDOFF. No DCHG and no
// spin-up: what the block had seen of the disc is in the state, which the caller loads after.
void SystemBus::wireDrive(CdReader* inDrive, CdReader* next)
{
	this->cdReader = inDrive;
	this->cdDriveNext = next;
	// The board reads its sectors from the reader mount gave it; the state's board bytes come after.
	if(this->cdBoard && inDrive) this->cdBoard->mount(inDrive);
}

// CDON: "Turns on CD" (ST-169-R1 p.27, #103). A block held in reset comes up as at power on, after a while: on the
// console (cd_onoff 0.1.0, 04-12-2026, no disc) CR1-CR4 and HIRQ read 0 right after CDON, and CD_BOOT_FIELDS later
// the signature "CDBLOCK" with HIRQ 0BE1, the constructor's; filter 0's range read 0 and the sector the disc had put
// was gone (free blocks 200, partition 0 empty). A CDON with the block on changed nothing (the filter kept, no
// signature). _cdBootEnd ends the wait.
//? Writes during the wait are dropped, as held: the disc didn't write then.
void SystemBus::_cdRelease()
{
	// The board's SH-1 runs from its reset vector (#179): how long it takes to come up is its firmware's own, so no
	// CD_BOOT_FIELDS wait.
	if(this->cdBoard) { this->smpcCdHeld = false; this->cdBoard->release(); return; }
	this->smpcCdHeld = false;
	this->cdBootFields = CD_BOOT_FIELDS;
}

// The block a CDON released is up: the power on's registers, and the disc in the drive found as mountDisc finds it.
void SystemBus::_cdBootEnd()
{
	const auto fresh = std::make_unique<SystemBus>();
	this->_cdRegistersPowerOn(*fresh);
	this->cdBootFields = 0;
	if(this->cdReader) this->mountDisc(this->cdReader);
}

// "Status" response to a command (Mednafen's CDStatusResults).
void SystemBus::_cdRespStatus(bool rejected, uint8_t mod)
{
	this->_cdMakeReport(rejected, mod);
	this->cd->resultsRead = false;
	this->_cdIrq(CD_HIRQ_CMOK);
}

// Response with the command's own values (Mednafen's BasicResults).
void SystemBus::_cdResp(uint16_t r0, uint16_t r1, uint16_t r2, uint16_t r3)
{
	this->_cdWriteCr(r0, r1, r2, r3);
	this->cd->resultsRead = false;
	this->_cdIrq(CD_HIRQ_CMOK);
}

// ------------------------ buffers and filters ------------------------

// Takes a buffer from the free stack. Returns 0xFF if there is none.
int32_t SystemBus::_cdBufAlloc()
{
	auto& cd = *this->cd;
	// The JS's cd.free.pop() takes the buffer OUT of the free list. The port read back() and left it
	// there, so every sector went into the same buffer, the list never emptied and BFUL never rose:
	// the BIOS read IP.BIN back as zeros at frame 416, measured with --events (#29). //ok, 21-11-2026
	if(cd.free.empty()) return 0xFF;
	const int32_t b = cd.free.back();
	cd.free.pop_back();
	return b;
}

// Returns a buffer to the free stack (the special codes >= 0xF0 are
// virtual buffers -TOC, subchannel- and are not freed).
void SystemBus::_cdBufFree(int32_t b)
{
	if(b >= CD_BUFFERS) return;
	auto& cd = *this->cd;
	bool found = false;
	for(auto& v : cd.free) {
		if(v == b) {
			found = true;
			break;
		}
	}
	if(!found) cd.free.push_back(b);
}

// Empties a partition and returns its buffers.
void SystemBus::_cdClearPartition(int32_t pnum)
{
	auto& cd = *this->cd;
	for(auto b : cd.part[pnum]) this->_cdBufFree(b);
	cd.part[pnum].clear();
}

void SystemBus::_cdResetCondFilter(int32_t fnum)
{
	auto& f = this->cd->filters[fnum];
	f.mode = 0; f.fad = 0; f.range = 0; f.channel = 0; f.file = 0;
	f.submode = 0; f.submodeMask = 0; f.cinfo = 0; f.cinfoMask = 0;
}

// Connects the drive output to a filter. A filter with an occupied input cannot
// also be the "false" destination of another (Mednafen's SetCDDeviceConn).
void SystemBus::_cdSetConnectionDrive(int32_t fnum)
{
	auto& cd = *this->cd;
	for(int32_t i = 0; i < CD_PARTITIONS; i++)
		if(cd.filters[i].connFalse == fnum) cd.filters[i].connFalse = 0xFF;
	cd.driveConn = fnum;
}

// Disconnects everything that feeds into a filter (Filter_DisconnectInput).
void SystemBus::_cdDisconnectInput(int32_t fnum)
{
	if(fnum == 0xFF) return;
	auto& cd = *this->cd;
	if(cd.driveConn == fnum) cd.driveConn = 0xFF;
	for(int32_t i = 0; i < CD_PARTITIONS; i++)
		if(cd.filters[i].connFalse == fnum) cd.filters[i].connFalse = 0xFF;
}

// The FAD declared by the HEADER of a buffer's raw sector: bytes 12-14 = the absolute
// MSF in BCD. Note that it is NOT "where the pickup was": it is what the sector says,
// which is the only thing the CD block can look at in a buffer that is already stored.
// It is the AMSF_to_ABA(BCD_to_U8(data[12+0]), ...) that Mednafen uses the same way in the three
// places that need this: TestFilterCond, Get Sector Info and Exec FAD Search.
//ok, 17-07-2026
uint32_t SystemBus::_cdFadOfSector(int32_t b)
{
	auto& d = this->cd->data;
	uint32_t base = b * CD_SECTOR_SIZE;
	auto fromBcd = [](uint8_t x) -> int32_t { return (((x >> 4) & 0xF) * 10) + (x & 0xF); };
	return static_cast<uint32_t>(fromBcd(d[base+12]) * 4500 + fromBcd(d[base+13]) * 75 + fromBcd(d[base+14]));
}

// Evaluates a filter's condition against a buffer's raw sector.
bool SystemBus::_cdTestFilter(int32_t fnum, int32_t b)
{
	auto& cd = *this->cd;
	auto& f = cd.filters[fnum];
	auto& d = cd.data;
	uint32_t base = b * CD_SECTOR_SIZE;

	if(f.mode & 0x40)   // selection by FAD range
	{
		uint32_t fad = this->_cdFadOfSector(b);
		if(fad < f.fad || fad >= (f.fad + f.range)) return false;
	}

	// The subheader fields only exist in mode2 sectors.
	uint8_t file = 0, channel = 0, submode = 0, cinfo = 0;
	if(d[base+15] == 0x02)
	{
		file = d[base+16]; channel = d[base+17]; submode = d[base+18]; cinfo = d[base+19];
	}
	// Mode 0x10 inverts the result of the subheader conditions.
	bool inv = !!(f.mode & 0x10) && !!(f.mode & 0x0F);

	if((f.mode & 0x01) && file != f.file) return inv;                     // by file
	if((f.mode & 0x02) && channel != f.channel) return inv;                         // by channel
	if((f.mode & 0x04) && (submode & f.submodeMask) != f.submode) return inv;   // by submode
	if((f.mode & 0x08) && (cinfo & f.cinfoMask) != f.cinfo) return inv;         // by coding info
	return !inv;
}

// Passes a freshly read buffer through the filter chain: if it meets the condition
// it goes to the partition of its "true" output; if not, it continues through the "false" output.
// Returns the filter that accepted it, or 0xFF if nobody wanted it (discarded).
int32_t SystemBus::_cdFilterBuffer(int32_t fnum, int32_t b)
{
	auto& cd = *this->cd;
	int32_t cur = fnum;
	for(int32_t i = 0; i < CD_PARTITIONS && cur != 0xFF; i++)
	{
		if(this->_cdTestFilter(cur, b))
		{
			int32_t dest = cd.filters[cur].connTrue;
			// The partition, which 32 answers, and not the filter that took it (spec/cdblock/buffer.md 0x32, buffer#1).
			if(dest != 0xFF) { cd.part[dest].push_back(b); return dest; }
			cur = 0xFF;
		}
		else cur = cd.filters[cur].connFalse;
	}
	this->_cdBufFree(b);   // no filter accepted it
	return 0xFF;
}

// --------------------- pickup position -------------------------

// Decodes a Play/Seek position and leaves the pickup there (SeekStart1).
// bit23 = the position is a FAD; if not, it is (track << 8) | index.
void SystemBus::_cdPositionFrom(uint32_t playStart)
{
	auto& cd = *this->cd;
	auto& t = cd.toc;
	auto& p = cd.pos;
	if(playStart & 0x800000)
	{
		uint32_t fad = playStart & 0x7FFFFF;
		uint32_t fadEnd = 150 + t.tracks[100].lba;
		if(fad < 150) fad = 150;
		else if(fad >= fadEnd) fad = fadEnd;

		// Find which track the FAD falls in.
		int32_t tt = 1;
		for(int32_t track = 1; track <= 100; track++)
		{
			if(!t.tracks[track].valid) continue;
			if(fad < (150 + t.tracks[track].lba)) break;
			tt = track;
		}
		p.tno = (tt == 100) ? 0xAA : tt;   // 0xAA = lead-out
		p.idx = 1;
		p.fad = fad;
		p.relFad = fad - (150 + t.tracks[tt].lba);
		p.ctrlAdr = (t.tracks[tt].control << 4) | t.tracks[tt].adr;
		// A pregap's Q is the next track's, index 0, the relative time counting down to 0 at the last frame before its
		// start; so is what comes before the first track (spec/cdblock/play.md 0x20, native.md play#8, #29).
		if(this->cdReader)
		{
			for(const CdReader::Track& next : this->cdReader->tracks)
			{
				if(next.number < 1 || next.number > 99 || fad < 150 + next.lbaPregap || fad >= 150 + next.lbaStart) continue;
				p.tno = next.number;
				p.idx = 0;
				p.relFad = 150 + next.lbaStart - fad - 1;
				p.ctrlAdr = (t.tracks[next.number].control << 4) | t.tracks[next.number].adr;
			}
		}
	}
	else
	{
		uint32_t track  = (playStart >> 8) & 0xFF;
		uint32_t index = playStart & 0xFF;
		if(track > t.last) track = t.last;
		else if(track < t.first) track = t.first;
		if(index < 1) index = 1;
		else if(index > 99) index = 99;

		p.tno = track;
		p.idx = index;
		p.fad = 150 + t.tracks[track].lba;
		p.relFad = 0;
		p.ctrlAdr = (t.tracks[track].control << 4) | t.tracks[track].adr;
	}
}

// The console's drive's seek over `distance` sectors, in drive steps (#284): CD_SEEK_CONSOLE_US's figure at that
// distance, in a straight line between the two measured around it. A seek of N steps gives its first sector about N + 1
// steps after the Play.
int32_t SystemBus::_cdSeekConsoleSteps(uint32_t distance)
{
	const uint32_t us = cdSeekConsoleUs(distance);
	return static_cast<int32_t>(static_cast<uint64_t>(us) * CD_SECTORS_PER_SEC / CD_US_PER_S);
}

// The steps a seek from cd.seekFromFad to `dest` takes. The ODE (Sebas's decision of 25-07-2026): one, the phase alone.
// The console's own drive: its first Play after the spin-up, from the pause it came to, took 127-160 ms before its
// first sector (cd_auth, after CDON, #235), and any other seek takes what was measured at its distance (#284,
// system_bus.h), or, while it reads on (`readsOn`), the sectors up to a FAD ahead when that is sooner.
int32_t SystemBus::_cdSeekSteps(uint32_t dest, bool readsOn)
{
	auto& cd = *this->cd;
	if(this->cdDriveOde) return CD_SEEK_ODE_STEPS;
	const bool fromRest = cd.phase == "paused" || cd.phase == "stopped" || cd.phase == "standby";
	if(cd.playLockPending && fromRest) return CD_PLAY_LOCK_CONSOLE_MS * CD_SECTORS_PER_SEC / CD_MS_PER_S;
	// //? Stopped, starting or with the tray open the pickup has no FAD: a Play from there wasn't measured.
	if(cd.phase != "paused" && cd.phase != "playing" && cd.phase != "seeking") return CD_SEEK_ODE_STEPS;

	// The FAD the seek ends on, as _cdPositionFrom will put it when the seek completes.
	const CdPos held = cd.pos;
	this->_cdPositionFrom(dest);
	const uint32_t to = cd.pos.fad;
	cd.pos = held;

	const uint32_t from = cd.seekFromFad;
	const uint32_t distance = (to >= from) ? to - from : from - to;
	int32_t steps = _cdSeekConsoleSteps(distance);
	if(readsOn && to >= from && static_cast<int32_t>(distance) < steps)
		steps = static_cast<int32_t>(distance);
	return (steps < CD_SEEK_ODE_STEPS) ? CD_SEEK_ODE_STEPS : steps;
}

// Starts a seek towards `dest` playing until `end` (StartSeek).
void SystemBus::_cdInitSeek(uint32_t dest, uint32_t end, uint8_t repeat, uint16_t irqEnd, bool noMovePickup)
{
	auto& cd = *this->cd;
	// A play that has shown its end (the report of status 0, #208) reads no further, though the phase is still "playing"
	// until the pause: a Play sent then takes the seek's time as from the pause (#375). Taken as one that reads on, a
	// file read in 61 pieces paid one step a piece and not the console's 131 ms. Looked at before endShown is cleared.
	// In the step before, right behind the last sector, the drive is still in PLAY with the next sector coming, and a
	// Play from there reads on like any other. //? The console's time wasn't measured in either of the two (#377).
	const bool readsOn = cd.phase == "playing" && !cd.endShown;
	cd.repetitionsDone = 0;
	cd.playStart = dest;
	cd.playEnd = end;
	cd.playRepeat = repeat;
	cd.playEndIrq = irqEnd;
	cd.pendLateRest = 0;   // a new play or seek drops the late PEND of the one before (#285)
	cd.endShown = false;
	cd.audioPend = false;
	if(irqEnd != CD_HIRQ_EFLS) cd.readLeft = 0;
	// "Without moving the pickup" while already playing: only the
	// range changes, there is no new seek. Unless a SCAN is in progress: then the
	// pickup is jumping around, so there is no "do not move" that holds and it seeks
	// anyway. Mednafen StartSeek: if(no_pickup_change) { if(DrivePhase ==
	// DRIVEPHASE_PLAY && ScanMode < 0) return; }
	if(noMovePickup && cd.phase == "playing" && cd.scanMode < 0) return;
	cd.scanMode = -1;   // any Play/Seek cuts the scan
	// The seek TAKES TIME, but how long depends on HOW FAR the pickup moves:
	// - Near (less than 2 seconds of disc): re-lock almost free. It is the case
	//   of streaming with consecutive Plays — Virtua Cop BOOTS like that, and a fixed
	//   floor of 10 steps (~67ms) per Play was the regression of 18-07: the boot that
	//   re-seeks sector by sector became 10x slower and the screen never
	//   came on (bisect with diag/vc-boot.mjs, T1).
	// - Far: it grows with the distance up to ~200ms (whole disc), with the SEEK
	//   status visible, which is what the games poll. This is what cured Sonic's
	//   crash when leaving a video (3 Plays in 2 frames: instantaneous, its
	//   state machine walked a branch impossible on real hardware and clobbered R14).
	// The ODE's (--drive ode): MECHANICAL SEEK = 0 (Sebas's decision, 25-07-2026). With a
	// real CD block and a MODE-type ODE in place of the drive the pickup does not
	// exist: the data comes from flash. ONE step remains, which is not disc time but the
	// PHASE: the CD block still goes through "seeking" and reports BUSY/SEEK status for one tick,
	// which is what the games poll, and it is what cured Sonic's crash when leaving
	// a video (3 Plays in 2 frames; with the phase skipped its state machine
	// walked a branch impossible on real hardware and clobbered R14).
	// The console's drive: the seek's time by its distance (#235, #284; _cdSeekSteps).
	// //? A Play during a seek: where the pickup is by then wasn't measured, and is taken as where that seek began.
	if(cd.phase != "seeking") cd.seekFromFad = cd.pos.fad;
	cd.seekRemaining = this->_cdSeekSteps(dest, readsOn);
	cd.seekBusyRest = CD_SEEK_BUSY_STEPS;
	cd.seekReportRest = CD_SEEK_REPORT_MS * CD_SECTORS_PER_SEC / CD_MS_PER_S;
	if(this->traceEvents)   // --events (#29, #284): the seek, from the phase and the FAD it starts at, its steps
		std::printf("ev seek %s fad=%06x dest=%06x end=%06x steps=%d mc=%lld\n", cd.phase.c_str(), cd.seekFromFad, dest,
			end, cd.seekRemaining, this->cpuMaster ? static_cast<long long>(this->cpuMaster->cycles) : 0LL);
	cd.playLockPending = false;
	cd.pos.status = CD_ST_BUSY;
	cd.pos.repcount = 0;
	cd.phase = "seeking";
}

// Starts a scan: fast forward (mode 0) or rewind (mode 1). Ported from StartScan
// (Mednafen cdb.c). It does NOT touch the playback range in progress: the scan runs inside
// the range that was already there, and the end of range still cuts it the same way.
//ok, 17-07-2026
// ==== chunk system_bus_07 ====
void SystemBus::_cdInitScan(int8_t mode)
{
	CdState& cd = *this->cd;
	cd.scanMode = mode;
	cd.scanCount = 0;
	cd.pos.status = CD_ST_BUSY;
	// A scan ends at the last Play's range, with PEND (spec/cdblock/play.md 0x12, section 9).
	cd.playStart = cd.playCmdStart;
	cd.playEnd = cd.playCmdEnd;
	cd.playRepeat = 0;
	cd.repetitionsDone = 0;
	cd.playEndIrq = CD_HIRQ_PENDING;
	cd.pendLateRest = 0;
	cd.readLeft = 0;
	cd.endShown = false;
	cd.audioPend = false;
	// Not playing, it first seeks to where it is (from a stop, to 150): status 4, then 5 (native.md play#30).
	if(cd.phase != "playing")
	{
		cd.currentSector = cd.pos.fad == 0xFFFFFF ? 150 : cd.pos.fad;
		cd.seekRemaining = CD_SEEK_BUSY_STEPS + 2;
		cd.seekBusyRest = CD_SEEK_BUSY_STEPS;
		cd.seekReportRest = 0;
		cd.phase = "seeking";
	}
}

// Did the pickup reach the end of the requested range? (Mednafen's CheckEndMet).
// Whether the pickup is outside the range of the last Play, which a seek doesn't change: a pause there sets PEND
// (spec/cdblock/play.md section 9, native.md play#18, #21). With no range given, only the lead-out is outside.
bool SystemBus::_cdOutsidePlayRange() const
{
	const CdState& cd = *this->cd;
	const CdPos& p = cd.pos;
	if(p.tno == 0xAA) return true;
	const uint32_t start = cd.playCmdStart, end = cd.playCmdEnd;
	if(start & 0x800000) { if(p.fad < (start & 0x7FFFFF)) return true; }
	else if(start != 0 && p.tno < ((start >> 8) & 0xFF)) return true;
	if(end & 0x800000) return p.fad > (end & 0x7FFFFF);
	return end != 0 && p.tno > ((end >> 8) & 0xFF) && p.idx != 0;
}

bool SystemBus::_cdEndReached()
{
	const CdState& cd = *this->cd;
	const CdToc& t = cd.toc;
	const CdPos& p = cd.pos;
	bool end = (p.tno == 0xAA);   // the lead-out is always an end

	if(cd.playEnd != 0)
	{
		if(cd.playEnd & 0x800000) end = end || (p.fad >= (cd.playEnd & 0x7FFFFF));
		else
		{
			const uint8_t trackEnd  = std::min(static_cast<uint8_t>(t.last), std::max(static_cast<uint8_t>(t.first), static_cast<uint8_t>((cd.playEnd >> 8) & 0xFF)));
			const uint8_t endIndex = std::min(static_cast<uint8_t>(99), std::max(static_cast<uint8_t>(1), static_cast<uint8_t>(cd.playEnd & 0xFF)));
			// A track's range ends where the next one starts, at its index 1: its pregap is still inside (play.md 0x10).
			end = end || (p.tno > trackEnd && p.idx != 0) || (p.tno > trackEnd + 1) || (p.tno == trackEnd && p.idx > endIndex);
		}
	}
	// If the pickup went before the start of the range, that is an end too.
	if(cd.playStart & 0x800000) end = end || (p.fad < (cd.playStart & 0x7FFFFF));
	return end;
}

// The drive was paused for lack of buffers: if some were freed, it keeps reading
// (Mednafen's CheckBufPauseResume). Called by the commands that free buffers.
void SystemBus::_cdVerifyResume()
{
	CdState& cd = *this->cd;
	if(cd.phase != "paused") return;
	if(!this->_cdEndReached() && cd.free.size() > 0)
	{
		cd.pos.status = CD_ST_BUSY;
		cd.phase = "playing";
	}
}

// ------------------------- the drive -----------------------

// The reports a long tick (turbo, a test's second) can owe, as the drive steps' ceiling.
static constexpr double CD_REPORT_BACKLOG = 400;

// Advances the CD drive. The emulation loop calls it once per frame with
// the number of sectors that fit in that time (150 sectors/second).
//ok, 16-07-2026
// Sector delivery. It can be called MANY times per frame (once per interleave
// chunk, so the sectors land spread out as on real HW: one every
// ~6.67ms and not 2-3 together at the edge of the frame); the fractional accumulator absorbs
// any split. The drive's report goes on its own count (#331), after the steps, so it holds where they left it.
void SystemBus::cdTick(double sectors)
{
	// The pending command first, disc or none: the firmware answers every command without one (interface.md 4.3,
	// native.md interface#19). It waited behind the disc's test, and with the tray empty it was answered only when a
	// second command came.
	this->_cdEnsureDrive();
	if(!this->cd) return;
	CdState& cd = *this->cd;
	// What earlier commands left to happen, before this one's answer.
	this->_cdLateStep(sectors);
	// (The drive spin-up after inserting a disc is handled by _cdDriveStep, which is the
	// drive's state machine: see the "starting" phase.)
	// The pending command is resolved HERE, once its time has passed. It goes before moving the
	// drive: on real hardware the firmware answers the command and then keeps reading.
	if(this->cdCmdPending >= 0)
	{
		this->cdCmdPending -= sectors;
		this->cdCmdWaited += sectors;
		if(this->cdCmdPending < 0) this->_cdResolveCommand();
	}
	// The late PEND (CD_PEND_LATE_SECTORS, #285), counted in the same time as the drive.
	if(cd.pendLateRest > 0)
	{
		cd.pendLateRest -= sectors;
		if(cd.pendLateRest <= 0) { cd.pendLateRest = 0; this->_cdIrq(CD_HIRQ_PENDING); }
	}
	// A seek's own FAD in the reports (CD_SEEK_REPORT_MS, #284). The status is the drive steps' (_cdDriveStep).
	if(cd.seekReportRest > 0)
	{
		cd.seekReportRest -= sectors;
		if(cd.seekReportRest <= 0)
		{
			cd.seekReportRest = 0;
			if(cd.phase == "seeking") this->_cdPositionFrom(cd.playStart);
		}
	}
	cd.accum += static_cast<double>(sectors);
	if(cd.accum > 400) cd.accum = 400;   // ceiling in case the loop falls behind (turbo, tab in the background)
	// Each drive step "costs" its duration in DATA sectors, which is the
	// unit in which the emulation loop passes us the time (150 per second).
	double cost;
	while(cd.accum >= (cost = this->_cdStepCost()))
	{
		cd.accum -= cost;
		this->_cdDriveStep();
		// The filesystem machine consumes the sectors the drive leaves behind.
		// When it finishes it signals with EFLS, which is what the BIOS waits for to continue.
		if(this->_cdFlsStep()) this->_cdIrq(CD_HIRQ_EFLS);
	}
	// A pause that lasts the standby time stops the disc: status 2 with the position kept (spec/cdblock/play.md
	// section 10; 180 s unless 04 says other).
	if(cd.phase == "paused" && cd.pos.status == CD_ST_PAUSE && !cd.fls.active)
	{
		cd.pausedFor += sectors;
		if(cd.pausedFor >= static_cast<double>(cd.standbySeconds) * CD_SECTORS_PER_SEC)
		{
			cd.phase = "standby";
			cd.pos.status = CD_ST_STANDBY;
		}
	}
	else cd.pausedFor = 0;
	// The drive's reports (#331): one and one SCDQ a period, whatever the field does.
	cd.reportRest -= sectors;
	if(cd.reportRest < -CD_REPORT_BACKLOG) cd.reportRest = -CD_REPORT_BACKLOG;   // as the steps' ceiling above
	while(cd.reportRest <= 0)
	{
		this->_cdReport();
		cd.reportRest += this->_cdReportPeriod();
	}
}

// The drive's frame on its link: a sector's time with a disc in, playing, seeking, paused or spinning up (console,
// cd_seek 0.3.0, 22-12-2026: SCDQ about once a sector period, 30 in a 13 field pause; spec/cdblock/interface.md 4.3,
// 133,333 cycles of 20 MHz), 16.626 ms with the tray open. An audio sector's lasts two, 1/75 s.
//? Audio's (1x) isn't measured. Nor is a real drive's with a disc turning: the bench's figure is a model of it.
//? The console's reports came unevenly in a seek's first 50 to 120 ms (cd_seek): they are kept even here.
// With no disc, as with the tray open, 16.626 ms (spec/cdblock/interface.md 4.3).
double SystemBus::_cdReportPeriod()
{
	if(this->cd->phase == "bandeja" || this->cd->phase == "nodisc") return static_cast<double>(CD_REPORT_OPEN_US) * CD_SECTORS_PER_SEC / CD_US_PER_S;
	if(this->cd->phase == "playing") return static_cast<double>(this->_cdCostSector());
	return 1;
}

// Once a field: the wait of a block a CDON released, which comes up CD_BOOT_FIELDS fields later (#103).
void SystemBus::cdPeriodic()
{
	if(this->cdBootFields > 0 && --this->cdBootFields == 0) this->_cdBootEnd();
}

// What the block does with each report of the drive (#331): the Q subchannel refreshed, the periodic report into
// CR1-CR4 if the host has read the answer before (CR4), and SCDQ either way (spec/cdblock/interface.md 4.3; the
// console counts an SCDQ a sector period, cd_seek 0.3.0). Until then it was once a field, as Mednafen's flat 60 Hz.
void SystemBus::_cdReport()
{
	CdState& cd = *this->cd;
	cd.requestFresh = false;
	// The tray's opening, a step a report (spec/cdblock/play.md sections 3 and 4).
	switch(cd.trayReports)
	{
		case 4: this->_cdIrq(CD_HIRQ_DCHG | CD_HIRQ_EFLS); cd.trayReports = 1; break;
		case 3: this->_cdIrq(CD_HIRQ_DCHG); cd.trayReports = 2; break;
		case 2: this->_cdIrq(CD_HIRQ_EFLS); cd.trayReports = 1; break;
		case 1: cd.pos.status = CD_ST_OPEN; cd.trayReports = 0; break;
	}
	if(cd.phase == "starting" && !cd.startReported)
	{
		cd.startReported = true;
		this->_cdPositionFrom(0x800000 | 150);
		cd.currentSector = cd.pos.fad;
	}
	this->_cdUpdateSubQ();
	// Until the first command arrives, CR1-CR4 hold the "CDBLOCK" signature and the
	// report must NOT overwrite it: the BIOS polls it for hundreds of frames (its
	// intro) before looking at it, and if we overwrite it it never detects the CD block.
	// The first report after that read replaces it, command or not (spec/cdblock/interface.md 5, native.md
	// interface#2).
	if(this->cdSignaturePresent)
	{
		if(!cd.resultsRead) { this->_cdIrq(CD_HIRQ_SCDQ); return; }
		this->cdSignaturePresent = false;
	}
	if(cd.resultsRead)
	{
		// While authenticating there is no position to report: the block answers all 0xFF.
		if(cd.fls.active && cd.fls.doAuth)
			this->_cdWriteCr((CD_ST_PERIODIC << 8) | 0x00FF, 0xFFFF, 0xFFFF, 0xFFFF);
		else
			this->_cdMakeReport(false, CD_ST_PERIODIC);
	}
	if(cd.audioPend) { cd.audioPend = false; this->_cdIrq(CD_HIRQ_PENDING); }
	this->_cdIrq(CD_HIRQ_SCDQ);
}

// How much time the drive's next step consumes, measured in "data sectors"
// (the unit in which the loop passes us the time: 150 per second, the Saturn's
// drive is 2x). An AUDIO sector lasts TWICE as long: it is 2352 bytes = 588 stereo
// samples at 44100 Hz = 1/75 of a second, which is the rate of an audio CD and does not
// change with the drive speed. Mednafen cdb.c Drive_Run (DRIVEPHASE_PLAY):
//     DriveCounter += (44100 * 256) / ((SubQBuf_Safe[0] & 0x40) ? 150 : 75);
// (bit 6 of the Q subchannel's control/ADR = DATA track).
// Without this, CD music would play at TWICE the speed and overflow the SCSP's ring
// buffer. On a pure data disc the cost is always 1 and the drive
// behaves exactly as it did before this existed.
// A seek's steps are the drive's reports, one every sector at 2x whatever the track (spec/cdblock/interface.md 4.3),
// and since #284 the position is already the target's while they pass.
//ok, 16-07-2026
uint32_t SystemBus::_cdCostSector()
{
	// The startup's steps too: its time is the console's (#235), whatever track the disc starts with.
	if(this->cd->phase == "seeking" || this->cd->phase == "starting") return 1;
	return (this->cd->pos.ctrlAdr & 0x40) ? 1 : 2;
}

double SystemBus::_cdStepCost()
{
	const uint32_t cost = this->_cdCostSector();
	// Only the data sectors a play reads: the spin-up's and the seek's steps and audio keep their time.
	if(this->cdDriveSaroo && this->cd->phase == "playing" && cost == 1) return 1 / CD_SAROO_SPEED;
	return static_cast<double>(cost);
}

// One sector's worth of drive work. HLE version of Mednafen's Drive_Run: no
// real seek times (the seek is resolved in one step).
void SystemBus::_cdDriveStep()
{
	CdState& cd = *this->cd;

	if(cd.phase == "stopped" || cd.phase == "standby") { cd.pos.status = CD_ST_STANDBY; return; }
	// A request lost to a 02 or 20 behind it: status 0 until the next one (spec/cdblock/play.md 11).
	if(cd.phase == "lost") { cd.pos.status = CD_ST_BUSY; return; }

	// STARTING: disc just inserted. The motor has to reach speed, the PLL
	// lock and the TOC be read; until then the block answers BUSY. It is the
	// transition the BIOS waits for before authenticating: without it, it launches
	// Auth Device before reading the TOC, it does not complete, and it retries the whole sequence
	// (measured with diag/dchg-sequence.mjs: 33 + 44 polling GetStatus lost).
	// It goes HERE and not in cdTick because this is the drive's state machine, and having the
	// same transition in two places is how they get lost.
	if(cd.phase == "starting")
	{
		cd.pos.status = CD_ST_BUSY;
		if(--this->cdBootRest > 0) return;
		this->cdBootRest = 0;
		cd.phase = "paused";
		cd.pos.status = CD_ST_PAUSE;
		cd.playLockPending = true;
		cd.startReported = true;
		this->_cdPositionFrom(0x800000 | 150);
		cd.currentSector = cd.pos.fad;
		// No DCHG and no EFLS at any step of the startup (spec/cdblock/play.md section 5).
		if(cd.hasKept) this->_cdRunKept();
		return;
	}

	// Tray open (command 0x05): the drive neither spins nor reads. It leaves this state when
	// a disc is mounted again, which is "closing the tray".
	if(cd.phase == "bandeja") { cd.pos.status = cd.trayReports ? CD_ST_BUSY : CD_ST_OPEN; return; }
	if(cd.phase == "nodisc") { cd.pos.status = CD_ST_NODISC; return; }

	if(cd.phase == "seeking")
	{
		// The seek consumes its steps reporting BUSY and then SEEK before completing (see
		// _cdInitSeek). The last step positions and starts playing.
		if(cd.seekRemaining > 1)
		{
			cd.seekRemaining--;
			if(cd.seekBusyRest > 0) cd.seekBusyRest--;
			else cd.pos.status = CD_ST_SEEK;
			return;
		}
		cd.seekRemaining = 0;
		cd.seekBusyRest = 0;
		cd.seekReportRest = 0;
		this->_cdPositionFrom(cd.scanMode >= 0 ? 0x800000 | cd.currentSector : cd.playStart);
		cd.currentSector = cd.pos.fad;
		// THE PLAY STATUS DOES NOT COME OUT YET. Finishing moving the pickup is not
		// reading: the PLL still has to lock and the right sector has to pass
		// underneath. Mednafen says it explicitly in its ChangeLog: "prevent the CDB
		// emulation from reporting PLAY status until the SECOND sector is read after
		// a seek completes". Until then the drive keeps reporting SEEK, which is what
		// games poll to know whether they can already ask for data.
		cd.sectorsAfterSeek = 0;
		cd.pos.status = CD_ST_SEEK;
		cd.phase = "playing";
		return;
	}

	if(cd.phase == "paused") { cd.pos.status = CD_ST_PAUSE; return; }

	// --- playing ---
	// Was the end of the requested range reached?
	if(this->_cdEndReached())
	{
		// A Read File ends when its count of sectors has reached the partition. With fewer through the filter at the
		// range's end, the drive reads on and there is no EFLS (spec/cdblock/files.md 0x74, native.md files#10).
		if(cd.playEndIrq == CD_HIRQ_EFLS && cd.readLeft > 0)
		{
			if(cd.pos.tno != 0xAA) { cd.playEnd = 0; return; }
			cd.playEndIrq = 0;
		}
		if(cd.repetitionsDone >= cd.playRepeat)
		{
			// A play's end shows status 0 for a report before the pause (spec/cdblock/play.md 0x10, native.md play#17).
			// An audio play's PEND comes at that report; a data read's keeps the console's time (#285).
			if(cd.playEndIrq == CD_HIRQ_PENDING && !cd.endShown)
			{
				cd.endShown = true;
				cd.pos.status = CD_ST_BUSY;
				if(cd.pos.ctrlAdr & 0x40) cd.pendLateRest = CD_PEND_LATE_SECTORS;
				else cd.audioPend = true;
				return;
			}
			const bool play = cd.endShown;
			cd.endShown = false;
			cd.pos.status = CD_ST_PAUSE;
			cd.phase = "paused";
			// End-of-playback interrupt (PEND in Play Disc), PEND itself CD_PEND_LATE_SECTORS later (#285).
			if(!play)
			{
				if(cd.playEndIrq) this->_cdIrq(cd.playEndIrq);
				else if(this->_cdOutsidePlayRange()) this->_cdIrq(CD_HIRQ_PENDING);   // a seek's pause
			}
			cd.playEndIrq = 0;
		}
		else
		{
			// Each repeat is a new seek to the start: status 0, 4, 3 again (play.md 0x10, native.md play#11).
			const int32_t done = cd.repetitionsDone < 0xE ? cd.repetitionsDone + 1 : cd.repetitionsDone;
			this->_cdInitSeek(cd.playStart, cd.playEnd, cd.playRepeat, cd.playEndIrq, false);
			cd.repetitionsDone = done;
			cd.pos.repcount = done & 0xF;
		}
		return;
	}

	// The first two sectors after a seek are still "start-up": the status
	// switches to PLAY only on the second one (see the seek comment, above).
	if(cd.sectorsAfterSeek < 2)
	{
		cd.sectorsAfterSeek++;
		if(cd.sectorsAfterSeek >= 2) cd.pos.status = CD_ST_PLAY;
	}

	const bool isData = (cd.pos.ctrlAdr & 0x40) != 0;

	// With no free buffers the drive pauses until the game frees some. ONLY
	// on DATA tracks: audio does not go through the buffers (it goes straight to the SCSP, see
	// below), so the music has to keep playing even if the game has all
	// 200 buffers taken up with data. Mednafen cdb.c is explicit about the condition:
	//     else if((SubQBuf_Safe[0] & 0x40) && !FreeBufferCount)  -> pause
	// Before, this paused on both and left the music muted with the buffers full.
	// BFUL was raised by what filled the buffer, once a fill (spec/cdblock/buffer.md, native.md buffer#3).
	if(isData && cd.free.size() == 0)
	{
		cd.pos.status = CD_ST_PAUSE;
		cd.phase = "paused";
		return;
	}

	// --- SCAN: fast forward/rewind ---
	// It goes AFTER the end of range and BFUL on purpose: over there both conditions
	// live in the periodic block and do not look at ScanMode, so they cut the scan
	// just as they cut normal playback.
	// During a scan the sector does NOT enter the buffers nor go through the filters, whether it is data
	// or audio: the only thing that comes out is the ATTENUATED audio (the "cue/review" you
	// hear when fast-forwarding on a CD player). That is why there is no CSCT either.
	if(cd.scanMode >= 0)
	{
		if(!isData && this->scspEngine)
		{
			// Mednafen's BufferCDDA<2>: the samples go >> 2, i.e. at 1/4 (-12 dB).
			std::array<uint8_t, 2352> src = this->cdReader->readSectorRaw2352(cd.currentSector - 150);
			uint8_t* dst = cd.scanBuf.data();
			for(uint32_t i = 0; i < CD_SECTOR_SIZE; i += 2)
			{
				// The <<16>>16 is what does the work: the sample is SIGNED 16-bit LE
				// PCM and it has to be extended to 32 bits BEFORE dividing it, otherwise a
				// negative sample is divided as if it were a huge positive one (-256 would give
				// +16320 instead of -64) and the scan audio comes out as noise.
				int32_t m = (static_cast<int32_t>(static_cast<int16_t>(src[i] | (src[i+1] << 8))) >> 2);
				dst[i] = m & 0xFF; dst[i+1] = (m >> 8) & 0xFF;
			}
			this->scspEngine->receiveCdda(dst);
		}
		cd.pos.isCdrom = false;   // during a scan the block does not report "is CD-ROM"
		cd.pos.status = CD_ST_SCAN;
		cd.pos.repcount = cd.repetitionsDone & 0xF;

		// 6 sector "costs" are played (6 data or 3 audio) and only then
		// does the pickup jump. It is the same weight _cdCostSector() already uses -over there
		// too: ScanCounter += (SubQBuf_Safe[0] & 0x40) ? 1 : 2-, which is what
		// makes the scan advance at the same speed on data and on audio.
		cd.scanCount += this->_cdCostSector();
		if(cd.scanCount >= 6)
		{
			cd.scanCount = 0;
			// The jump GROWS with the radius: the CD is constant linear velocity, so
			// one turn of the disc is more sectors at the edge than at the center.
			// The constants are the ones Mednafen measured; the "+2^31 >>32" over there is a
			// rounding in 32.32 fixed point, here Math.floor over the same computation (the values
			// fit comfortably in a double's exact integer range).
			if(cd.scanMode == 0)
				cd.currentSector += 102 + static_cast<uint32_t>(std::floor((1773936.0 * cd.currentSector + 2147483648.0) / 4294967296.0));
			else
				cd.currentSector -= std::min(cd.currentSector,
					104 + static_cast<uint32_t>(std::floor((2180000.0 * cd.currentSector + 2147483648.0) / 4294967296.0)));
		}
		else cd.currentSector++;
		this->_cdPositionFrom(0x800000 | cd.currentSector);
		return;
	}

	// Read the raw sector and hand it to the filter chain. The hardware
	// only delivers data if the disc was authenticated (Auth Device).
	// Measured on a US Model 2's own CD block (sdk/tests/cd_auth 0.1.0, 10-12-2026, through SAROO's switch, an
	// original disc in its drive, #252): after CDOFF and CDON, the boot ROM 1.003's read of FAD 150 for 16 sectors
	// raised CSCT 16 times and PEND, and left partition 0 with 0 sectors and Get Auth Status with type 0; after
	// Auth Device (EFLS 283 fields later, type 4) the same read left 16. 0.1.1 the same day: a second read with no
	// Auth Device left 0 too, and the control's sector began "SEGA SEGASATURN". So CSCT comes for every sector
	// read, and a sector reaches the filters only once the disc is authenticated.
	//? Measured for type 0 and type 4 only: whether a disc of type 1-3 (an audio CD's data track, a data CD, a
	// copy) gets its sectors is not; the native gives them (authType != 0), as Mednafen's cdb.c does. Which CD
	// block the boot ROM 1.003, which never sends Auth Device, went with is not known: on this one its reads find
	// nothing, as on the native.
	cd.pos.isCdrom = isData;
	if(isData)
	{
		if(cd.authType)
		{
			int32_t b = this->_cdBufAlloc();
			std::array<uint8_t, 2352> sectorData = this->cdReader->readSectorRaw2352(cd.currentSector - 150);
			std::copy(sectorData.begin(), sectorData.end(), cd.data.begin() + b * CD_SECTOR_SIZE);
			cd.lastDest = this->_cdFilterBuffer(cd.driveConn, b);
			if(cd.readLeft > 0 && cd.lastDest == cd.readPart) cd.readLeft--;
		}
		else cd.driveConn = 0xFF;   // dropped, and the drive's output disconnected: 30 again (native.md buffer#2)
		this->_cdIrq(CD_HIRQ_CSCT);
		if(cd.free.size() == 0) this->_cdIrq(CD_HIRQ_BFUL);
	}
	else
	{
		// CDDA: the sector of an audio track is 2352 bytes of 16-bit stereo
		// little-endian PCM that go STRAIGHT to the SCSP through the external digital
		// input (EXTS0/EXTS1). It does not go through the CD block's buffers or filters:
		// it is a separate audio path, from CD playback into the SCSP. Mednafen does the same,
		// cdb.c DRIVEPHASE_PLAY:
		//     else if(!(SubQBuf_Safe[0] & 0x40)) { BufferCDDA(0, SecPreBuf); ... }
		// This was the LAST missing link: the whole rest of the path (the ring
		// buffer cddaBuf, _readCdda, dspExts and the EFSDL/EFPAN mix through slots
		// 16/17) was already written in scsp.js and NOBODY ran it, because nobody
		// ever called receiveCdda() -> cddaRemaining was always 0 and no game
		// had CD music.
		// The pace is set by _cdCostSector(): 75 sectors/s * 2352 B = 176400 B/s,
		// which is exactly what _readCdda() consumes at 44100 Hz stereo.
		if(this->scspEngine)
		{
			std::array<uint8_t, 2352> sectorData = this->cdReader->readSectorRaw2352(cd.currentSector - 150);
			this->scspEngine->receiveCdda(sectorData.data());
		}
	}

	cd.pos.status = CD_ST_PLAY;
	cd.pos.repcount = cd.repetitionsDone & 0xF;
	cd.currentSector++;
	this->_cdPositionFrom(0x800000 | cd.currentSector);
	// Into a pregap of the other kind of track, the play jumps to the track's index 1: its frames are never read
	// (play.md 0x10, "Past the lead-out" and the pregap, native.md play#15).
	if(cd.pos.idx == 0 && ((cd.pos.ctrlAdr & 0x40) != 0) != isData)
	{
		cd.currentSector = 150 + cd.toc.tracks[cd.pos.tno].lba;
		this->_cdPositionFrom(0x800000 | cd.currentSector);
	}
}
// ==== chunk system_bus_08 ====
void SystemBus::_cdUpdateSubQ()
{
    const auto& p = this->cd->pos;
    auto& q = this->cd->subQ;
    q[0] = p.ctrlAdr; q[1] = p.tno; q[2] = p.idx;
    q[3] = (static_cast<uint32_t>(p.relFad) >> 16) & 0xFF; q[4] = (static_cast<uint32_t>(p.relFad) >> 8) & 0xFF; q[5] = p.relFad & 0xFF;
    q[6] = (p.fad == 0xFFFFFF) ? 0xFF : 0;   // no position: all five words read FFFFH (native.md play#24)
    q[7] = (static_cast<uint32_t>(p.fad) >> 16) & 0xFF; q[8] = (static_cast<uint32_t>(p.fad) >> 8) & 0xFF; q[9] = p.fad & 0xFF;
}

// ----------------------- CD block filesystem -------------------
// Ported from Mednafen's FLS_Run (cdb.cpp). Over there it is a coroutine made with
// macros (__COUNTER__ + goto); here it is a JS generator, which does the same
// without tricks: each `yield` is an "I need one more sector, keep calling me".
// The real CD block parses the ISO9660 on its own, reading the disc with its
// own filters/partitions, and that is why all of this is asynchronous.

// --- helpers for the file info table (12 big-endian bytes per entry) ---

uint32_t SystemBus::_cdFiFad(const uint8_t* table, uint32_t off)
{
    return static_cast<uint32_t>(((static_cast<uint32_t>(table[off]) << 24) | (static_cast<uint32_t>(table[off+1]) << 16) | (static_cast<uint32_t>(table[off+2]) << 8) | static_cast<uint32_t>(table[off+3])));
}

uint32_t SystemBus::_cdFiSize(const uint8_t* table, uint32_t off)
{
    return static_cast<uint32_t>(((static_cast<uint32_t>(table[off+4]) << 24) | (static_cast<uint32_t>(table[off+5]) << 16) | (static_cast<uint32_t>(table[off+6]) << 8) | static_cast<uint32_t>(table[off+7])));
}

// Translates a raw ISO9660 "directory record" into a CD block file info
// entry (Mednafen's ReadRecord). The both-endian fields of ISO9660 are taken from
// the BIG-endian side (+6 and +14), which is the one the CD block uses. The FAD is stored already
// converted (LBA + 150). If the record carries an XA system area, the extra
// attributes and the file number are taken from there.
void SystemBus::_cdReadRecord(uint8_t* table, uint32_t off, const uint8_t* rec)
{
    auto be32 = [](const uint8_t* b, uint32_t o) -> uint32_t {
        return static_cast<uint32_t>(((static_cast<uint32_t>(b[o]) << 24) | (static_cast<uint32_t>(b[o+1]) << 16) | (static_cast<uint32_t>(b[o+2]) << 8) | static_cast<uint32_t>(b[o+3])));
    };
    const uint8_t recLen = rec[0], idLen = rec[32];

    const uint32_t fad = static_cast<uint32_t>(static_cast<uint32_t>(be32(rec, 6) + 150));   // extent LBA -> FAD
    const uint32_t size = be32(rec, 14);                // size in bytes

    table[off]   = (static_cast<uint32_t>(fad) >> 24) & 0xFF; table[off+1] = (static_cast<uint32_t>(fad) >> 16) & 0xFF;
    table[off+2] = (static_cast<uint32_t>(fad) >> 8) & 0xFF;  table[off+3] = fad & 0xFF;
    table[off+4] = (static_cast<uint32_t>(size) >> 24) & 0xFF; table[off+5] = (static_cast<uint32_t>(size) >> 16) & 0xFF;
    table[off+6] = (static_cast<uint32_t>(size) >> 8) & 0xFF;  table[off+7] = size & 0xFF;

    uint8_t attr = rec[25] & CD_FATTR_DIR;   // bit1 of the record's flags = directory
    uint8_t fnum = 0;
    table[off+8] = rec[26];              // interleave unit (file unit size)
    table[off+9] = rec[27];              // gap size

    // XA system area of the record: any bytes after the identifier and its pad. The "XA" signature is not looked at,
    // and a short area still gives its bytes, past the record's end (spec/cdblock/files.md, native.md files#4).
    const uint32_t suOff = 33 + (static_cast<uint32_t>(idLen) | 1);      // the identifier is padded to even
    const int32_t suLen = static_cast<int32_t>(recLen) - static_cast<int32_t>(suOff);
    if(suLen > 0 && suOff + 8 < 256)
    {
        attr |= rec[suOff+4] & 0xF8;
        fnum = rec[suOff+8];
    }
    table[off+10] = fnum;
    table[off+11] = attr;
}

// Leaves filter `fnum` as the drive's only output, with the requested condition.
void SystemBus::_cdFlsBuildFilter(int32_t fnum, uint32_t fad, uint32_t range, uint8_t mode, uint32_t file)
{
    auto& f = this->cd->filters[fnum];
    this->_cdSetConnectionDrive(fnum);
    f.connTrue = fnum;
    f.connFalse = 0xFF;
    f.fad = static_cast<uint32_t>(fad); f.range = static_cast<uint32_t>(range);
    f.mode = mode; f.file = file & 0xFF;
    f.channel = 0; f.submode = 0; f.submodeMask = 0; f.cinfo = 0; f.cinfoMask = 0;
}

// Waits for a sector to land in the filesystem partition and copies it to pbuf
// (FLS_WAIT_GRAB_BUF). Yields control while there is nothing.

// Reads `count` bytes of the current file/directory into `dest` (FLS_READ),
// asking for new sectors as the current sector runs out.

// The filesystem operation itself: disc authentication, or locating the PVD
// and walking a directory filling the file info table.

// One step of the filesystem machine. Returns true when the operation
// finished (or was aborted): the caller fires EFLS.

// ------------------ data transfer to the host -----------------

// Prepares the word counter for the buffer being transferred,
// according to the configured sector length (Mednafen's DT_SetIBOffsCount).
// The offsets/counters are in 16-bit WORDS.
// ==== chunk system_bus_09 ====
void SystemBus::_cdDtConfigureBuf(int32_t b)
{
	auto& cd = *this->cd; auto& dt = cd.dt; const auto& d = cd.data; const uint32_t base = b * CD_SECTOR_SIZE;
	if(cd.getSecLen == 1)      { dt.offWord = 8;  dt.remaining = 1168; }   // 2336
	else if(cd.getSecLen == 2) { dt.offWord = 6;  dt.remaining = 1170; }   // 2340
	else if(cd.getSecLen == 3) { dt.offWord = 0;  dt.remaining = 1176; }   // 2352
	else                                                                       // 2048
	{
		if(d[base + 15] == 0x01) { dt.offWord = 8; dt.remaining = 1024; }  // mode1
		// Form 2 only with mode byte 2: any other gives 2048 bytes from byte 24, as 52 counts them (buffer#5).
		else if(d[base + 15] == 0x02 && (d[base + 16 + 2] & 0x20)) { dt.offWord = 12; dt.remaining = 1162; }
		else { dt.offWord = 12; dt.remaining = 1024; }                      // mode2 form1
	}
}

// Reads the next 16-bit word of the transfer in progress. It is what
// the CD block's data register (DTR) returns.
uint16_t SystemBus::_cdDtReadWord()
{
	auto& cd = *this->cd; auto& dt = cd.dt;
	if(!dt.active || dt.writing || dt.remaining <= 0) return 0;

	const int32_t b = dt.list[dt.currentIdx];
	const uint8_t* source; uint32_t off;
	// Codes >= 0xF0 are "virtual buffers" of the CD block.
	if(b == 0xFF)               { source = cd.tocBuf.data();   off = dt.offWord * 2; }
	else if(b == 0xFE)          { source = cd.subQ.data();     off = dt.offWord * 2; }
	else if(b == 0xFD)          { source = cd.subRW.data();    off = dt.offWord * 2; }
	else if(b == CD_FI_BUFVIRT) { source = cd.fileInfo.data(); off = dt.offWord * 2; }
	else                         { source = cd.data.data();    off = b * CD_SECTOR_SIZE + dt.offWord * 2; }
	const uint16_t val = (static_cast<uint16_t>(source[off] << 8) | source[off + 1]) & 0xFFFF;

	dt.offWord++; dt.remaining--; dt.total++;
	// This buffer is done: move on to the next one in the list.
	if(dt.remaining == 0)
	{
		dt.currentIdx++;
		if(dt.cutAt >= 0 && dt.currentIdx > dt.cutAt) { dt.active = false; dt.cutAt = -1; }   // 62 cut the get
		else if(dt.currentIdx < static_cast<int32_t>(dt.list.size())) this->_cdDtConfigureBuf(dt.list[dt.currentIdx]);
	}
	return val;
}

// CD block data register (DTR): each read takes out the next word
// of the transfer in progress. In 32 bits two words come out, the high one first.
uint32_t SystemBus::_cdReadDtr(int size)
{
	const uint16_t high = this->_cdDtReadWord();
	if(size < 4) return high;
	const uint16_t low = this->_cdDtReadWord();
	return (static_cast<uint32_t>(high) << 16) | low;
}

// Write to the data register (Put Sector Data). Mirror of _cdReadDtr: a long
// is two words, the high one first (big-endian).
void SystemBus::_cdWriteDtr(uint32_t value, int size)
{
	if(size < 4) { this->_cdDtWriteWord(static_cast<uint16_t>(value & 0xFFFF)); return; }
	this->_cdDtWriteWord(static_cast<uint16_t>((value >> 16) & 0xFFFF));
	this->_cdDtWriteWord(static_cast<uint16_t>(value & 0xFFFF));
}

// Starts a transfer to the host from a list of buffers. `offWord` lets
// the read start in the middle of the buffer (used by Get File Info, which delivers a
// single entry of the table).
void SystemBus::_cdDtInit(const std::vector<int32_t>& list, int32_t words, bool freeAtEnd, uint32_t offWord)
{
	auto& dt = this->cd->dt;
	dt.active = true; dt.writing = false; dt.cutAt = -1;
	dt.list = list; dt.currentIdx = 0;
	dt.offWord = offWord; dt.total = 0;
	dt.freeAtEnd = freeAtEnd;
	// Virtual buffers carry the given length; sector ones compute it.
	if(words >= 0) dt.remaining = words;
	else this->_cdDtConfigureBuf(list[0]);
}

// Starts a transfer FROM THE HOST TO the CD block (Put Sector Data): the game
// keeps writing words through the DTR and we put them into `list`. The buffers
// are not filtered until End Data Transfer, which is when they go through `fnum`.
//ok, 16-07-2026
void SystemBus::_cdDtInitWrite(const std::vector<int32_t>& list, int32_t fnum)
{
	auto& dt = this->cd->dt;
	dt.active = true; dt.writing = true; dt.cutAt = -1;
	dt.list = list; dt.currentIdx = 0;
	dt.total = 0; dt.freeAtEnd = false;
	dt.fnum = fnum & 0xFF;
	this->_cdDtConfigureBufWrite();
}

// Offset and length of the buffer being WRITTEN. Unlike the read
// side (_cdDtConfigureBuf), it does not sniff the sector mode -there is no sector
// yet, the host is writing it-: it comes straight from putSecLen.
// Mednafen cdb.c DT_SetIBOffsCount, branch if(DT.Writing):
//     static const unsigned DTW_OffsTab[4]  = { 12, 8, 6, 0 };
//     static const unsigned DTW_CountTab[4] = { 1024, 1168, 1170, 1176 };
//ok, 16-07-2026
void SystemBus::_cdDtConfigureBufWrite()
{
	auto& dt = this->cd->dt; const int32_t n = this->cd->putSecLen & 3;
	static const uint32_t DTW_OffsTab[4]  = { 12, 8, 6, 0 };
	static const uint32_t DTW_CountTab[4] = { 1024, 1168, 1170, 1176 };
	dt.offWord = DTW_OffsTab[n];
	dt.remaining  = DTW_CountTab[n];
}

// Writes the next 16-bit word of a Put Sector Data in progress. It is the
// mirror of _cdDtReadWord: called by the write to the data register (DTR).
//ok, 16-07-2026
void SystemBus::_cdDtWriteWord(uint16_t val)
{
	auto& cd = *this->cd; auto& dt = cd.dt;
	if(!dt.active || !dt.writing || dt.remaining <= 0) return;

	const uint32_t off = dt.list[dt.currentIdx] * CD_SECTOR_SIZE + dt.offWord * 2;
	cd.data[off]     = (val >> 8) & 0xFF;
	cd.data[off + 1] = val & 0xFF;

	dt.offWord++; dt.remaining--; dt.total++;
	// This buffer is full: move on to the next one in the list.
	if(dt.remaining == 0 && ++dt.currentIdx < static_cast<int32_t>(dt.list.size()))
		this->_cdDtConfigureBufWrite();
}

// -------------------------- the commands ---------------------------

// Runs the command left in CR1-CR4 (with a disc mounted).
// Ported from the CDB_Update dispatch in Mednafen cdb.cpp.
// The ones that were missing -Scan (0x12), Get Sector Info (0x54) and the search by FAD
// (0x55/0x56)- were implemented on 17-07-2026. None of them is requested by any of the games
// tested (Sega Rally, X-Men CotA, Virtua Cop, Sonic 3D): they are there for completeness, and
// the mmioUnknown radar is still what warns if a new one shows up.
//? Of the CD block's set only 0x05 (Open Tray) is left out, and on purpose: there is
//? nowhere to learn what it does: Yabause does not even dispatch it and Mednafen has it with an
//? EMPTY body, commented out on top of that. It still falls into the default, which answers the status and does not
//? hang; inventing a behavior for the tray would be worse than not having it.
//ok, 17-07-2026
void SystemBus::_cdExecute()
{
	auto& cd = *this->cd;
	// CD[0]=CR1, CD[1]=CR2, CD[2]=CR3, CD[3]=CR4. _readRegBE returns uint32_t: narrowing it inside braces
	// is an error in clang (gcc only warns), and a 2-byte read fits in 16 bits, so each one is cast.
	// The request as the block took it when the host wrote CR4 (_cdCommandRequest, #80).
	const uint16_t cr[4] = { static_cast<uint16_t>(this->cdCmdCr[0]), static_cast<uint16_t>(this->cdCmdCr[1]),
		             static_cast<uint16_t>(this->cdCmdCr[2]), static_cast<uint16_t>(this->cdCmdCr[3]) };
	const uint8_t cmd = (cr[0] >> 8) & 0xFF;
	if(const auto heard = cdCommandHook.load(std::memory_order_relaxed)) heard(cr);
	// Many commands carry the filter/partition number in the high byte of CR3.
	const uint8_t pnum = (cr[2] >> 8) & 0xFF;
	auto& fls = cd.fls;
	if(this->traceEvents)   // --events (#29): the command the CD block runs, with what the host wrote in CR1-CR4
		std::printf("ev cmd cr=%04x %04x %04x %04x m=%08x mc=%lld\n", cr[0], cr[1], cr[2], cr[3],
			this->cpuMaster ? this->cpuMaster->pc : 0u, this->cpuMaster ? static_cast<long long>(this->cpuMaster->cycles) : 0LL);

	// While the CD block is authenticating the disc it does NOT serve anything: it answers
	// everything with 0xFFFF (and the usual CMOK). Faithful to Mednafen's cdb.cpp.
	if(fls.active && fls.doAuth)
	{
		// 05 alone is taken: it opens the tray and ends the check (spec/cdblock/auth.md, native.md auth#5).
		if(cmd == 0x05)
		{
			this->_cdOpenTray();
			cd.trayReports = 4;
			this->_cdResp(0x00FF, 0xFFFF, 0xFFFF, 0xFFFF);
			return;
		}
		this->_cdResp(0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF);
		return;
	}

	// What a later command of this one's finds: the figures of spec/cdblock count from the CR4 write or from CMOK.
	const double took = this->_cdCommandCycles(this->cdCmdCr);
	const auto fromCommand = [&](uint16_t bits, double cycles) { this->_cdIrqLate(bits, cycles - took); };
	// A setting or search, carried out after its answer: ESEL then, and one sent meanwhile takes its turn behind it.
	// The specification has 40 to 48, 52 and 55 answer WAIT there (spec/cdblock/buffer.md "The commands", native.md
	// buffer#15 and #16, on the board's model), and a console contradicts it: 48 with FCH, 60 and 48 with 0, sent with
	// no wait between them by a library that takes WAIT for an error, read their files on a US Model 2's own drive
	// (cheviman/saturn-fullset#821 and #997, CD-R, 15 to 23-12-2026). The console wins (#365).
	//? What it does with the second one isn't measured: its answer may come later, or its work may be shorter than
	//? the model's. That it queues is this block's choice, and nobody has seen its ESEL's time.
	const auto setting = [&](double cycles)
	{
		if(cd.settingRest > 0)
		{
			cd.settingRest += (cycles - took) / CD_CYCLES_PER_SECTOR;
			this->_cdIrqLate(CD_HIRQ_ESEL, cd.settingRest * CD_CYCLES_PER_SECTOR);
			return;
		}
		fromCommand(CD_HIRQ_ESEL, cycles);
		if(!this->cdDriveSaroo) cd.settingRest = (cycles - took) / CD_CYCLES_PER_SECTOR;
	};
	// 61 to 64 answer WAIT among themselves, 62 right after 62 as well (buffer.md "The commands"); 63's is the console's
	// too (cheviman/saturn-fullset#821).
	//? When the firmware takes one up isn't given: here it waits until its flag.
	if(cd.dataRest > 0 && cmd >= 0x61 && cmd <= 0x64)
	{
		this->_cdRespStatus(false, CD_ST_WAIT);
		return;
	}
	const auto data = [&](uint16_t bit, double cycles)
	{
		fromCommand(bit, cycles);
		if(!this->cdDriveSaroo) cd.dataRest = (cycles - took) / CD_CYCLES_PER_SECTOR;
	};
	// A 02 or 20 type 0 before the report that follows a 10 or 11 loses it: the drive gets no command and the status
	// stays 0 with the old position (spec/cdblock/play.md 11, native.md play#27; the firmware's own quirk).
	if(cd.requestFresh && !this->cdDriveSaroo && (cmd == 0x02 || (cmd == 0x20 && !(cr[0] & 0xFF))))
	{
		cd.requestFresh = false;
		if(cd.phase == "seeking")
		{
			this->_cdPositionFrom(0x800000 | cd.seekFromFad);
			cd.seekRemaining = 0;
			cd.seekBusyRest = 0;
			cd.seekReportRest = 0;
		}
		cd.playEndIrq = 0;
		cd.playEnd = 0x800000;
		cd.phase = "lost";
		cd.pos.status = CD_ST_BUSY;
	}
	// A Change or Read Directory not taken up yet: the state is still the one before, and a command that posts work of
	// its own takes its place (spec/cdblock/files.md, "The file system state", native.md files#13).
	const bool untaken = fls.active && !fls.doAuth && fls.genStep == 0 && fls.takeRest > 0;
	const bool fsBusy = fls.active && !untaken;
	const auto dropUntaken = [&] { if(untaken) this->_cdFlsReset(); };

	// File id / offset of the filesystem commands (0x70-0x74).
	const uint32_t fileId  = (((cr[2] & 0xFF) << 16) | cr[3]) & 0xFFFFFFFF;
	// Index inside the file info table: ids 0 and 1 are "." and ".."; from 2
	// onwards the base of the window reported by the last Read Dir has to be subtracted.
	const uint32_t fiaOffs = (fileId < 2) ? fileId : ((2 + fileId - cd.fileInfoOffs) & 0xFF);
	// Does the file id fall outside the table's window?
	const bool outsideOfWindow = (fileId >= 2 &&
		(fileId < cd.fileInfoOffs || fileId >= (cd.fileInfoOffs + cd.fileInfoCount)));

	switch(cmd)
	{
		case 0x00:   // Get CD Status
			this->_cdRespStatus(false, 0);
			break;

		case 0x01:   // Get Hardware Info: CD block version + MPEG card
		{
			// The console's own CD block (US Model 2, #173): CR2 0002H and CR3 0000H every time; CR4 0700H with a disc
			// in the drive (an original disc, cd_auth 0.1.0 on 10-12-2026, and a CD-R, 0.1.1 on 15-12-2026) and FF00H
			// with none (#82, #103). Yabause's 0201H/0400H, which the native gave until then, is no console's we have
			// read. srg320's capture (docs/srg320-captures.md) has CR2 0002H too, and 0000H in a read that may be CR4.
			// CR3 = 0: no authenticated MPEG card, as the 90H-AFH commands further down are rejected.
			//? What CR4's upper byte means (07H with either disc, FFH with none) isn't known, nor what an open tray
			//? gives: it's taken as no disc here. srg320's 0000H isn't explained.
			const bool disc = this->cdReader && this->cd->pos.status != CD_ST_OPEN;
			this->_cdResp((this->_cdStatusBase(false, 0) << 8), CD_HWINFO_CR2, CD_HWINFO_CR3,
				disc ? CD_HWINFO_CR4_DISC : CD_HWINFO_CR4_NO_DISC);
			break;
		}

		case 0x02:   // Get TOC: delivers the 408 bytes of the TOC through the DTR
			// WAIT while no TOC is held yet (spec/cdblock/play.md section 5).
			if(cd.dt.active || cd.phase == "starting") { this->_cdRespStatus(false, CD_ST_WAIT); break; }
			this->_cdResp((this->_cdStatusBase(false, CD_ST_DTREQ) << 8), 0xCC, 0, 0);
			this->_cdDtInit({0xFF}, 0xCC, false);
			this->_cdIrqLate(CD_HIRQ_DRDY, 590);   // 422..758 after CMOK (play.md 0x02)
			break;

		case 0x03:   // Get Session Info
		{
			if(cd.phase == "starting") { this->_cdRespStatus(false, CD_ST_WAIT); break; }
			const uint8_t session = cr[0] & 0xFF;
			uint32_t fad; uint8_t rsw;
			if(session == 0)      { fad = 150 + cd.toc.tracks[100].lba; rsw = 0x01; }  // whole disc
			// Session 1: the first track, and its start less the 150 frames before the program area (spec/cdblock/play.md
			// 0x03, native.md play#4: 0100 0096 for a track at 300).
			else if(session == 1) { rsw = static_cast<uint8_t>(cd.toc.first); fad = cd.toc.tracks[cd.toc.first].lba; }
			else                  { fad = 0xFFFFFF; rsw = 0xFF; }                      // does not exist
			if(cd.phase == "bandeja" || cd.phase == "nodisc") { fad = 0xFFFFFF; rsw = 0xFF; }   // no TOC
			this->_cdResp((this->_cdStatusBase(false, 0) << 8), 0,
				(rsw << 8) | ((fad >> 16) & 0xFF), fad & 0xFFFF);
			break;
		}

		case 0x04:   // Initialize CD System
			// CR2 is the standby time, taken with bit 7 too: 0 is 180 s, FFFFH keeps the one before
			// (spec/cdblock/interface.md 0x04, native.md interface#10).
			if(cr[1] != 0xFFFF) cd.standbySeconds = cr[1] ? cr[1] : 180;
			// With the tray open or the drive still coming up (status 6 or 0) it only answers, and the status stays
			// (spec/cdblock/interface.md 0x04, native.md interface#14).
			if(cd.phase == "bandeja" || cd.phase == "starting" || cd.phase == "nodisc") { this->_cdRespStatus(false, 0); break; }
			cd.playEndIrq = 0;
			cd.pendLateRest = 0;
			cd.playEnd = 0x800000;
			cd.playRepeat = 0;
			cd.pos.status = CD_ST_BUSY;
			cd.phase = "paused";
			this->_cdRespStatus(false, 0);
			if((cr[0] & 0x81) == 0x01)   // bit0 = CD block software reset; with bit 7 it never resets (interface#11)
			{
				this->_cdSoftReset();
				cd.standbySeconds = 180;   // the reset clears the settings, the one in this command too
				// The reset's flags come 15,527 cycles after the answer's CMOK (interface.md 0x04, native.md interface#12).
				this->_cdIrqLate(CD_HIRQ_MPED | CD_HIRQ_EFLS | CD_HIRQ_ECPY | CD_HIRQ_EHST | CD_HIRQ_ESEL, 15527);
			}
			break;

		case 0x05:   // Open Tray: opens the tray
			// It is a base CD block command (not an MPEG one) and until today it fell into the
			// default, which answers "ready" without opening anything. Opening the tray stops the
			// motor, invalidates the position and DROPS the disc's AUTHENTICATION: when it is
			// closed it has to authenticate again. The notice to the host is DCHG (disc
			// change), which is what multi-disc games poll to know that the
			// user opened the lid.
			//
			// The tray stays open until a disc is mounted: mountDisc() is
			// literally "closing the tray" and already signals DCHG on its own.
			// 05 on an open tray changes nothing and raises no second DCHG (spec/cdblock/play.md, native.md play#6).
		{
			// The answer is status 0 over the position before, open tray or not; DCHG and EFLS come with the next
			// report (spec/cdblock/play.md 0x05). Before the drive's first report it is dropped.
			const bool open = cd.phase == "bandeja";
			const uint8_t status = cd.pos.status;
			cd.pos.status = CD_ST_BUSY;
			this->_cdRespStatus(false, 0);
			cd.pos.status = status;
			if(open || (cd.phase == "starting" && !cd.startReported)) break;
			this->_cdOpenTray();
			cd.trayReports = 4;
			break;
		}

		case 0x06:   // End Data Transfer: closes the transfer in progress
		{
			auto& dt = cd.dt;
			if(!dt.active)
			{
				// With no active transfer the hardware returns -1.
				this->_cdResp(((this->_cdStatusBase(false, 0) << 8) | 0xFF), 0xFFFF, 0, 0);
				break;
			}
			dt.active = false;
			// Returns how many WORDS were transferred.
			this->_cdResp(((this->_cdStatusBase(false, 0) << 8) | ((dt.total >> 16) & 0xFF)),
				dt.total & 0xFFFF, 0, 0);
			if(dt.writing)
			{
				// Closing a Put Sector Data: ONLY NOW do the buffers the host filled
				// go through the filter and land in their partition.
				// Mednafen cdb.c COMMAND_END_DATAXFER, branch if(DT.Writing).
				this->_cdDisconnectInput(dt.fnum);
				for(const auto& b : dt.list) this->_cdFilterBuffer(dt.fnum, b);
				if(cd.free.size() == 0) this->_cdIrq(CD_HIRQ_BFUL);
				this->_cdIrqLate(CD_HIRQ_EHST, 745);   // after CMOK, one sector (interface.md 0x06)
				this->_cdVerifyResume();
				break;
			}
			if(dt.freeAtEnd) for(const auto& b : dt.list) this->_cdBufFree(b);
			// EHST only after moving data out of a partition (not from the TOC/subchannel).
			if(dt.list.size() > 0 && dt.list[0] < static_cast<int32_t>(CD_BUFFERS)) this->_cdIrqLate(CD_HIRQ_EHST, 341);
			this->_cdVerifyResume();
			break;
		}

		case 0x10:   // Play Disc
		{
			if(this->_cdKeepRequest(cr)) break;
			uint32_t start = ((cr[0] & 0xFF) << 16) | cr[1];
			uint32_t end    = ((cr[2] & 0xFF) << 16) | cr[3];
			const uint8_t mode = (cr[2] >> 8) & 0xFF;

			// The same start again while the drive still reads the play that started there seeks back to it like any
			// other Play: the console's own block (cd_replay 0.1.0 and 0.2.0, 16-12-2026, #253) answered BUSY with the
			// FAD the pickup had reached, kept the sectors already in the buffer and read the new count from the
			// start again. Daytona USA's loader sends such a Play when its poll sees a sector (Play FAD S count N, k
			// sectors seen, Play FAD S count N-k, then N sectors taken as one file): on the console its load follows
			// a seek of 12,766 sectors, over 250 ms, no poll sees one and that Play never goes out (0.2.0's FAR).
			// The ODE keeps the rule the native had for both drives (#142): the pickup stays where it is and the
			// count runs from the sector it reads next. //? It is no measured drive's: it makes up for the ODE's
			// one-step seek, with which that poll does see a sector, and seeking back then shifted the file by k
			// sectors (the cars' textures).
			// A play whose count has all been read no longer reads, even before the drive's next step turns it to
			// PAUSE: the same start then seeks back to it. libcodec's stream.c reads a broken frame again that way
			// (Reset Selector, then Play from the frame's sector), and with this rule's first form got the sectors
			// after the play's end instead (audio_stream's broken disc: read again 4 times, not 3; emu-r13's join).
			if(this->cdDriveOde && cd.phase == "playing" && cd.scanMode < 0 && !this->_cdEndReached() && start != CD_POS_NO_CHANGE
				&& end != CD_POS_NO_CHANGE && (start & CD_POS_FAD) && (end & CD_POS_FAD) && start == cd.playCmdStart)
			{
				cd.playCmdEnd = CD_POS_FAD | ((cd.currentSector + (end & CD_POS_FAD_MASK)) & CD_POS_FAD_MASK);
				if(!(mode & 0x70)) cd.playCmdRep = mode & 0x0F;   // number of repetitions, as below
				cd.repetitionsDone = 0;
				cd.playEnd = cd.playCmdEnd;
				cd.playRepeat = cd.playCmdRep;
				cd.playEndIrq = CD_HIRQ_PENDING;
				this->_cdRespStatus(false, 0);
				break;
			}

			if(start == 0xFFFFFF) start = cd.playCmdStart;   // "the one from last time"
			if(end == 0xFFFFFF) end = cd.playCmdEnd;
			// With start and end in FAD mode, the "end" is actually a NUMBER
			// of sectors to read from the start.
			else if((start & 0x800000) && (end & 0x800000))
				end = 0x800000 | ((start + end) & 0x7FFFFF);

			// Start and end have to be in the same mode (FAD or track/index).
			if(((start ^ end) & 0x800000) && end != 0) { this->_cdRespStatus(true, 0); break; }

			cd.playCmdStart = start;
			cd.playCmdEnd = end;
			if(!(mode & 0x70)) cd.playCmdRep = mode & 0x0F;   // number of repetitions
			cd.pos.status = CD_ST_BUSY;
			this->_cdRespStatus(false, 0);
			const auto done = cd.repetitionsDone;
			this->_cdInitSeek(start, end, cd.playCmdRep, CD_HIRQ_PENDING, (mode & 0x80) != 0);
			// Repeat 7FH keeps the count already made (spec/cdblock/play.md, native.md play#12).
			if((mode & 0x7F) == 0x7F) cd.repetitionsDone = done;
			cd.requestFresh = true;
			break;
		}

		case 0x11:   // Seek Disc
		{
			if(this->_cdKeepRequest(cr)) break;
			cd.pos.status = CD_ST_BUSY;
			this->_cdRespStatus(false, 0);
			const uint32_t dest = ((cr[0] & 0xFF) << 16) | cr[1];
			if(dest == 0)   // 0 = stop the motor
			{
				auto& p = cd.pos;
				p.status = CD_ST_BUSY;
				this->_cdNoPosition();
				cd.phase = "stopped";
			}
			else if(dest == 0xFFFFFF)   // pause on the current sector
			{
				// It cancels a late PEND still waiting (#285, cd_wait 0.1.0's EMPTY).
				cd.playEndIrq = 0; cd.pendLateRest = 0; cd.playEnd = 0x800000; cd.playRepeat = 0;
				// From a stop there is no current sector: it seeks to frame 150 and pauses there (spec/cdblock/play.md
				// 0x11, native.md play#19).
				if(cd.phase == "stopped") this->_cdInitSeek(0x800000 | 150, 0x800000, 0, 0, false);
				// From standby, a seek back to the position it kept (play.md section 10).
				else if(cd.phase == "standby") this->_cdInitSeek(0x800000 | cd.pos.fad, 0x800000, 0, 0, false);
				else cd.phase = "paused";
			}
			else this->_cdInitSeek(dest, 0x800000, 0, 0, false);
			cd.requestFresh = true;
			break;
		}
// ==== chunk system_bus_10 ====
case 0x12:   // Scan: fast forward (0) / rewind (1)
			{
				// It is the CD player's fast forward / rewind: the pickup plays a
				// little bit, jumps, plays another little bit... The real work is done by
				// _cdDriveStep(); here it is only started.
				// SECONDARY REFERENCE (the CD block has no public manual): ported from
				// Mednafen cdb.c COMMAND_SCAN + StartScan. Yabause is NO use as a source here:
				// its Cs2ScanDisc() sets the status to SCAN, says "// finish me" and does nothing
				// else, i.e. it leaves the drive playing normally but LYING that
				// it is scanning.
				const uint32_t addr = cr[0] & 0xFF;
				if(addr >= 0x02) { this->_cdRespStatus(true, 0); break; }
				if(this->_cdKeepRequest(cr)) break;
				cd.pos.status = CD_ST_BUSY;
				this->_cdRespStatus(false, 0);
				this->_cdInitScan(static_cast<int8_t>(addr));
				break;
			}

			case 0x20:   // Get Subcode: delivers the Q or R-W subchannel through the DTR
			{
				if(cd.dt.active) { this->_cdRespStatus(false, CD_ST_WAIT); break; }
				const uint32_t type = cr[0] & 0xFF;
				if(type >= 0x02) { this->_cdRespStatus(true, 0); break; }
				if(type == 0)   // Q subchannel: 5 words
				{
					this->_cdResp((this->_cdStatusBase(false, CD_ST_DTREQ) << 8), 0x05, 0, 0);
					this->_cdDtInit({0xFE}, 0x05, false);
				}
				else if(cd.phase != "playing")
				{
					// No pack is ready while the drive reads none: WAIT with zero words (spec/cdblock/play.md 0x20,
					// native.md play#23).
					this->_cdResp((this->_cdStatusBase(false, CD_ST_WAIT) << 8), 0, 0, 0);
					break;
				}
				else             // R-W subchannel: 12 words (not decoded yet)
				{
					this->_cdResp((this->_cdStatusBase(false, CD_ST_DTREQ) << 8), 0x0C, 0, 0);
					cd.subRW.fill(0xFF);
					this->_cdDtInit({0xFD}, 0x0C, false);
				}
				this->_cdIrqLate(CD_HIRQ_DRDY, 613);   // after CMOK (play.md 0x20)
				break;
			}

			case 0x30:   // Set CD Device Connection: which filter the drive feeds into
				if(pnum >= CD_PARTITIONS && pnum != 0xFF) { this->_cdRespStatus(true, 0); break; }
				if(pnum == cd.copy.dst) this->_cdCopyCut();
				this->_cdSetConnectionDrive(pnum);
				this->_cdRespStatus(false, 0);
				// ESEL 930..1240 (buffer.md 0x30). Behind a setting still under way it takes its turn, as they are
				// carried out one at a time, and its ESEL comes after that one's.
				//? That 30 queues, and doesn't run beside the other, isn't said.
				if(cd.settingRest > 0)
				{
					cd.settingRest += (1085 - took) / CD_CYCLES_PER_SECTOR;
					this->_cdIrqLate(CD_HIRQ_ESEL, cd.settingRest * CD_CYCLES_PER_SECTOR);
				}
				else fromCommand(CD_HIRQ_ESEL, 1085);
				break;

			case 0x31:   // Get CD Device Connection
				this->_cdResp(this->_cdStatusBase(false, 0) << 8, 0, static_cast<uint16_t>(cd.driveConn) << 8, 0);
				break;

			case 0x32:   // Get Last Buffer Destination
				this->_cdResp(this->_cdStatusBase(false, 0) << 8, 0, static_cast<uint16_t>(cd.lastDest) << 8, 0);
				break;

			case 0x40:   // Set Filter Range: FAD range the filter accepts
			{
				if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				CdFilter& f = cd.filters[pnum];
				f.fad   = static_cast<uint32_t>(((cr[0] & 0xFF) << 16) | cr[1]);
				f.range = static_cast<uint32_t>(((cr[2] & 0xFF) << 16) | cr[3]);
				this->_cdRespStatus(false, 0);
				setting(675);
				break;
			}

			case 0x41:   // Get Filter Range
			{
				if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				const CdFilter& f = cd.filters[pnum];
				this->_cdResp((this->_cdStatusBase(false, 0) << 8) | ((static_cast<uint32_t>(f.fad) >> 16) & 0xFF),
					f.fad & 0xFFFF, (pnum << 8) | ((static_cast<uint32_t>(f.range) >> 16) & 0xFF), f.range & 0xFFFF);
				break;
			}

			case 0x42:   // Set Filter Subheader Conditions (mode2 sectors)
			{
				// THE ORDER OF THE FIELDS IS YABAUSE'S, AND IT IS MEASURED AGAINST THE GAMES.
				//
				// The two sources contradict each other: Yabause (cs2.c) puts chan in CR1 bits 7-0
				// and fid in CR3 bits 7-0 —what is below—, while Mednafen (cdb.cpp) puts the
				// FILE IDENTIFIER in CR1 bits 7-0 and shifts everything else by one field. The battery
				// (cd.test.mjs, 179 checks) passes with BOTH, so it does not break the tie.
				//
				// TIE BROKEN BY MEASUREMENT (25-07-2026, diag/vc-cd-sequence.mjs and the
				// scratchpad harness), counting how many sectors the filter accepts in 1400 frames of
				// Virtua Cop boot:
				//     Yabause  -> 1460 accepted, reaches the title (BGON 0x17, 495 VDP1 cmds)
				//     Mednafen ->  273 accepted, does NOT reach the title, and the sound 68k
				//                  dies with "double address/bus-error" because its driver
				//                  arrives corrupted.
				// With Mednafen's order the filter discards FIVE TIMES more data and the
				// game cannot load. Do NOT propose it again without measuring like this again.
				//
				//? BUT CAREFUL, AN UNRESOLVED CONTRADICTION REMAINS, and it is noted in
				//? PENDING: with this order, Virtua Cop hangs AFTER the "PRESS
				//? START BUTTON" waiting for its partition to become empty, and with Mednafen's
				//? that wait would resolve (the sectors would not pass the filter). So
				//? each order fixes one half: there is a third wrong piece that makes one
				//? of the two look correct. See the Virtua Cop pending item.
				if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				CdFilter& f = cd.filters[pnum];
				f.channel       = cr[0] & 0xFF;
				f.submodeMask = (cr[1] >> 8) & 0xFF;
				f.cinfoMask   = cr[1] & 0xFF;
				f.file     = cr[2] & 0xFF;
				f.submode     = (cr[3] >> 8) & 0xFF;   // CR4 bits 15-8 = Submode Value
				f.cinfo       = cr[3] & 0xFF;          // CR4 bits 7-0  = Coding Info Value
				this->_cdRespStatus(false, 0);
				setting(730);
				break;
			}

			case 0x43:   // Get Filter Subheader Conditions
			{
				// The SAME order as the Set above: if the Get returned the fields in
				// a different order, a game that reads back what it wrote would see something else.
				if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				const CdFilter& f = cd.filters[pnum];
				this->_cdResp((this->_cdStatusBase(false, 0) << 8) | f.channel,
					(f.submodeMask << 8) | f.cinfoMask, (pnum << 8) | f.file,
					(f.submode << 8) | f.cinfo);
				break;
			}

			case 0x44:   // Set Filter Mode: which conditions the filter applies
				if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				cd.filters[pnum].mode = cr[0] & 0xFF;
				if(cr[0] & 0x80) this->_cdResetCondFilter(pnum);   // bit7 = clear conditions
				this->_cdRespStatus(false, 0);
				setting(785);
				break;

			case 0x45:   // Get Filter Mode
				if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				this->_cdResp((this->_cdStatusBase(false, 0) << 8) | cd.filters[pnum].mode,
					0, pnum << 8, 0);
				break;

			case 0x46:   // Set Filter Connection: true/false outputs of the filter
			{
				const uint32_t flags = cr[0] & 0xFF;
				const uint32_t connTrue  = (cr[1] >> 8) & 0xFF;
				const uint32_t connFalse = cr[1] & 0xFF;
				if(pnum >= CD_PARTITIONS ||
				   ((flags & 0x1) && connTrue  >= CD_PARTITIONS && connTrue  != 0xFF) ||
				   ((flags & 0x2) && connFalse >= CD_PARTITIONS && connFalse != 0xFF))
				{
					this->_cdRespStatus(true, 0);
					break;
				}
				if(flags & 0x1) cd.filters[pnum].connTrue = static_cast<int32_t>(connTrue);
				if((flags & 0x2) && static_cast<int32_t>(connFalse) == cd.copy.dst) this->_cdCopyCut();
				if(flags & 0x2)
				{
					this->_cdDisconnectInput(static_cast<int32_t>(connFalse));
					cd.filters[pnum].connFalse = static_cast<int32_t>(connFalse);
				}
				this->_cdRespStatus(false, 0);
				setting((flags & 0x3) ? 970 : 740);   // ~740 with flags 0 to ~1200
				break;
			}

			case 0x47:   // Get Filter Connection
			{
				if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				const CdFilter& f = cd.filters[pnum];
				this->_cdResp(this->_cdStatusBase(false, 0) << 8,
					(static_cast<uint32_t>(f.connTrue) << 8) | static_cast<uint32_t>(f.connFalse), pnum << 8, 0);
				break;
			}

			case 0x48:   // Reset Selector: clears partitions / filters
			{
				const uint32_t flags = cr[0] & 0xFF;
				if(flags == 0)   // no flags: clears ONLY the given partition
				{
					if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
					this->_cdClearPartition(pnum);
					this->_cdRespStatus(false, 0);
					setting(655);
					this->_cdVerifyResume();
					break;
				}
				this->_cdRespStatus(false, 0);
				if(flags & 0x08) this->_cdCutGet(-1);   // every partition's reader (spec/cdblock/buffer.md, buffer#7)
				if(flags & 0x28) this->_cdCopyCut();    // a copy's or move's reader, or its filter's input
				for(int32_t i = 0; i < CD_PARTITIONS; i++)
				{
					if(flags & 0x04) this->_cdClearPartition(i);            // partition data
					if(flags & 0x10) this->_cdResetCondFilter(i);             // filter conditions
					if(flags & 0x20)                                         // filter inputs
					{
						if(i == cd.driveConn) cd.driveConn = 0xFF;
						if(cd.filters[i].connFalse < CD_PARTITIONS) cd.filters[i].connFalse = 0xFF;
					}
					if(flags & 0x40) cd.filters[i].connTrue  = i;            // true outputs
					if(flags & 0x80) cd.filters[i].connFalse = 0xFF;         // false outputs
				}
				// ESEL by what there was to do (buffer.md 0x48, "Timing"): the slowest of the bits set.
				setting(flags == 0xFC ? 9750 : (flags & 0xA8) ? 3200 : (flags & 0x04) ? 1500 : (flags & 0x10) ? 950
					: (flags & 0x40) ? 860 : 655);
				this->_cdVerifyResume();
				break;
			}

			case 0x50:   // Get Buffer Size: how many free buffers are left
				this->_cdResp(this->_cdStatusBase(false, 0) << 8, static_cast<uint16_t>(cd.free.size()),
					CD_PARTITIONS << 8, CD_BUFFERS);
				break;

			case 0x51:   // Get Sector Number: how many sectors a partition has
				// CAREFUL: only CMOK, NO DRDY. Yabause sends both (Cs2GetSectorNumber:
				// HIRQ |= CDB_HIRQ_CMOK | CDB_HIRQ_DRDY) and it is a SPURIOUS DRDY: this
				// command does not transfer a single byte, it only returns a counter in CR4.
				// Mednafen routes it through BasicResults(), which fires CMOK alone -same as
				// our _cdResp-, and keeps DRDY for the commands that really
				// set up a transfer. Reviewed against both sources on 16-07-2026:
				// do NOT add DRDY to it. There is a test that catches it (cd.test.mjs, "GetSecNum").
				if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				this->_cdResp(this->_cdStatusBase(false, 0) << 8, 0, 0, static_cast<uint16_t>(cd.part[pnum].size()));
				break;

			case 0x52:   // Calc Actual Size: how many words reading N sectors would take
			{
				// The game asks "how big is what I am about to read?" BEFORE asking for
				// the data, to reserve the destination. The calculation does not transfer anything:
				// it leaves the total stored and signals with ESEL; the game reads it later with
				// Get Actual Size (0x53). Without ESEL the game keeps polling
				// forever (it never sends the Get Sector Data).
				if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				int64_t offs   = cr[1];   // a JS number: -1 when the partition is empty
				int64_t numsec = cr[3];
				const int64_t total = static_cast<int64_t>(cd.part[pnum].size());
				if(offs == 0xFFFF) offs = total - 1;         // 0xFFFF = the last sector
				if(numsec == 0xFFFF) numsec = total - offs;  // 0xFFFF = until the end

				// With parameters out of range it asks to retry.
				// Accepted while a transfer is open, a put's too (spec/cdblock/buffer.md 0x52, buffer#9).
				if(numsec <= 0 || offs < 0 ||
				   (offs + numsec) > total)
				{
					this->_cdRespStatus(false, CD_ST_WAIT);
					break;
				}
				this->_cdRespStatus(false, 0);
				// At get length 2048 it takes the partition's reader: an open get from it ends (buffer#8).
				if(cd.getSecLen == 0) this->_cdCutGet(pnum);
				if(cd.getSecLen == 0 && pnum == cd.copy.src) this->_cdCopyCut();

				uint32_t accum = 0;
				for(uint32_t i = 0; i < numsec; i++)
				{
					uint32_t base = cd.part[pnum][offs + i] * CD_SECTOR_SIZE;
					if(cd.getSecLen == 1)      accum += 1168;   // 2336
					else if(cd.getSecLen == 2) accum += 1170;   // 2340
					else if(cd.getSecLen == 3) accum += 1176;   // 2352
					else                                        // 2048
					{
						//? Mednafen warns that the hardware is inconsistent with itself
						//? here: Calc Actual Size measures mode2 form1 the same as mode1
						//? (1024), while Get Sector Data treats it differently. We
						//? honor the measurement of the real hardware, not the "logic".
						if(cd.data[base + 15] == 0x02 && (cd.data[base + 16 + 2] & 0x20))
							accum += 1162;   // mode2 form2
						else
							accum += 1024;   // mode1 and mode2 form1
					}
				}
				cd.computedSize = accum;
				setting(cd.getSecLen ? 800 : 1000 + 120.0 * static_cast<double>(numsec - 1));
				break;
			}

			case 0x53:   // Get Actual Size: returns what 0x52 computed
				this->_cdResp((this->_cdStatusBase(false, 0) << 8) | ((cd.computedSize >> 16) & 0xFF),
					cd.computedSize & 0xFFFF, 0, 0);
				break;

			case 0x54:   // Get Sector Info: the header of a sector that is already stored
			{
				// Returns what the sector's header DECLARES (its FAD) and, if it is mode2, its
				// subheader. The game uses it to know what landed in its partition without
				// having to transfer the whole sector to the host.
				// SECONDARY REFERENCE (the CD block has no public manual): ported from
				// Mednafen cdb.c COMMAND_GET_SECINFO.
				//? Yabause (Cs2GetSectorInfo) disagrees on three things and loses on all three:
				//?  1. it takes the offset as CR2 & 0xFF -> it does not even reach 256 sectors and it
				//?     loses the 0xFFFF = "the last one", which is the convention of ALL the
				//?     other partition commands (0x52, 0x61-0x63, 0x65/0x66).
				//?  2. it reads a block->FAD field it stores separately. The hardware has no such thing:
				//?     of a buffer it only has the 2352 raw bytes, which is where
				//?     Mednafen (and this port) get the FAD from.
				//?  3. it fires CMOK|ESEL. The ESEL is SPURIOUS, same as the DRDY it puts
				//?     on Get Sector Number (see 0x51) and the ESEL it puts on Get Actual
				//?     Size (0x53): this command does not touch the selector, it only reads a header.
				//?     Mednafen sends it through BasicResults() = CMOK alone, and the pattern holds
				//?     -the one that COMPUTES (0x52, 0x55) signals with ESEL; the one that only RETURNS what was
				//?     already computed (0x53, 0x54, 0x56) does not-.
				if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				const int64_t offs = cr[1];   // a JS number: -1 when the partition is empty
				const int64_t total = static_cast<int64_t>(cd.part[pnum].size());
				// An EMPTY partition answers WAIT even if the offset is 0xFFFF: with no sectors there is no
				// "last" to return (over there it is the standalone Partitions[pnum].Count == 0).
				if(total == 0 || (offs != 0xFFFF && offs >= total))
				{
					this->_cdRespStatus(false, CD_ST_WAIT);   // an empty partition, or past its end (buffer#10)
					break;
				}
				const int32_t b = cd.part[pnum][(offs == 0xFFFF) ? (total - 1) : offs];
				const uint32_t base = b * CD_SECTOR_SIZE;
				const uint32_t fad = this->_cdFadOfSector(b);
				// The subheader fields only exist in mode2 sectors.
				uint8_t file = 0, channel = 0, submode = 0, cinfo = 0;
				if(cd.data[base + 15] == 0x02)
				{
					file = cd.data[base + 16]; channel   = cd.data[base + 17];
					submode = cd.data[base + 18]; cinfo   = cd.data[base + 19];
				}
				this->_cdResp((this->_cdStatusBase(false, 0) << 8) | ((fad >> 16) & 0xFF),
					fad & 0xFFFF, (file << 8) | channel, (submode << 8) | cinfo);
				break;
			}
// ==== chunk system_bus_11 ====
case 0x55:   // Exec FAD Search: searches for a sector by FAD within a partition
			{
				// Searches, from `offs` onwards, for the sector whose FAD is the HIGHEST that does not
				// go past `sfad`. It is 0x52/0x53 again: this one COMPUTES and signals with ESEL,
				// and the game collects the result later with 0x56.
				// SECONDARY REFERENCE (the CD block has no public manual): ported from
				// Mednafen cdb.c COMMAND_EXEC_FADSRCH. Yabause is not a source here: its
				// Cs2ExecFadSearch() is "// finish me" and does not search anything.
				if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				const int64_t offs = cr[1];   // a JS number: -1 when the partition is empty
				const uint32_t sfad = (static_cast<uint32_t>(((cr[2] & 0xFF) << 16) | cr[3]) >> 0);
				const int32_t total = static_cast<int32_t>(this->cd->part[pnum].size());
				if(total == 0 || (offs != 0xFFFF && offs >= static_cast<uint32_t>(total)))
				{
					this->_cdRespStatus(false, CD_ST_WAIT);   // an empty partition, or past its end (buffer#10)
					break;
				}
				auto& fs = this->cd->fadSearch;
				fs.spos = 0xFFFF;   // 0xFFFF = nothing was found
				fs.pnum = pnum;
				fs.fad  = 0;
				int32_t had = 0;
				int32_t startIdx = (offs == 0xFFFF) ? (total - 1) : static_cast<int32_t>(offs);
				for(int32_t i = startIdx; i < total; i++)
				{
					const uint32_t fad = this->_cdFadOfSector(this->cd->part[pnum][i]);
					// The "+ had" is Mednafen's trick (fad >= FADSearch.fad + match_made):
					// with no match yet it asks for fad >= 0 -i.e., it accepts the first one-; once it has
					// one it asks for STRICTLY greater. Result: the highest FAD that does not go past
					// sfad wins, and on a tie the one with the lowest index stays.
					if(fad <= sfad && fad >= (fs.fad + had))
					{
						fs.spos = i; fs.fad = fad; had = 1;
					}
				}
				this->_cdRespStatus(false, 0);
				// ESEL ~1360..1590 cycles for five sectors (spec/cdblock/buffer.md 0x55).
				setting(1475);
				break;
			}

			case 0x56:   // Get FAD Search Results: collects what 0x55 found
				// It never rejects: it returns whatever was left from the last search
				// (spos = 0xFFFF if nothing was found). Mednafen cdb.c COMMAND_GET_FADSRCH, which
				// sends it through BasicResults() = CMOK alone, without ESEL (see 0x54).
				// Yabause is not a source here: its Cs2GetFadSearchResults() is "// finish me" and
				// fires CMOK without writing CR1-CR4, i.e. it hands the game the registers
				// of the PREVIOUS command.
				this->_cdResp((this->_cdStatusBase(false, 0) << 8), this->cd->fadSearch.spos,
					((this->cd->fadSearch.pnum << 8) | ((static_cast<uint32_t>(this->cd->fadSearch.fad) >> 16) & 0xFF)),
					this->cd->fadSearch.fad & 0xFFFF);
				break;

			case 0x60:   // Set Sector Length: sector length for Get/Put Sector Data
			{
				const uint32_t getLength = cr[0] & 0xFF;
				const uint32_t putLength = (cr[1] >> 8) & 0xFF;
				// 0xFF = "do not change"; the rest has to be a valid index (0-3).
				if((getLength != 0xFF && getLength > 3) || (putLength != 0xFF && putLength > 3))
				{
					this->_cdRespStatus(true, 0);
					break;
				}
				if(getLength != 0xFF) this->cd->getSecLen = static_cast<uint8_t>(getLength);
				if(putLength != 0xFF) this->cd->putSecLen = static_cast<uint8_t>(putLength);
				this->_cdRespStatus(false, 0);
				this->_cdIrq(CD_HIRQ_ESEL);
				break;
			}

			case 0x61:   // Get Sector Data      (read without deleting)
			case 0x62:   // Delete Sector Data   (delete without reading)
			case 0x63:   // Get Then Delete Sector Data (read and delete)
			{
				if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				int64_t offs   = cr[1];   // a JS number: -1 when the partition is empty
				int64_t numsec = cr[3];
				const int32_t total = static_cast<int32_t>(this->cd->part[pnum].size());
				if(offs == 0xFFFF) offs = total - 1;         // 0xFFFF = the last sector
				if(numsec == 0xFFFF) numsec = total - offs;  // 0xFFFF = until the end

				// With a transfer in progress (or parameters out of range) the
				// hardware asks to retry.
				if((this->cd->dt.active && cmd != 0x62) || numsec <= 0 || offs < 0 || (static_cast<int64_t>(offs) + static_cast<int64_t>(numsec)) > static_cast<int64_t>(total))
				{
					this->_cdRespStatus(false, CD_ST_WAIT);
					break;
				}

				if(pnum == this->cd->copy.src) this->_cdCopyCut();   // its partition's reader taken
				if(cmd == 0x62)   // delete only
				{
					// Deleting after the next sector an open get will send ends that get after that sector: 06 then
					// answers FFFFFFH (spec/cdblock/buffer.md 0x62, native.md buffer#18).
					auto& get = this->cd->dt;
					const auto& part = this->cd->part[pnum];
					if(get.active && !get.writing && get.currentIdx < static_cast<int32_t>(get.list.size()))
					{
						const auto next = std::find(part.begin(), part.end(), get.list[get.currentIdx]);
						if(next != part.end() && offs > next - part.begin()) get.cutAt = get.currentIdx;
					}
					std::vector<int32_t> list(this->cd->part[pnum].begin() + static_cast<int32_t>(offs), this->cd->part[pnum].begin() + static_cast<int32_t>(offs) + static_cast<int32_t>(numsec));
					this->cd->part[pnum].erase(this->cd->part[pnum].begin() + static_cast<int32_t>(offs), this->cd->part[pnum].begin() + static_cast<int32_t>(offs) + static_cast<int32_t>(numsec));
					for(int32_t b : list) this->_cdBufFree(b);
					this->_cdRespStatus(false, 0);
					data(CD_HIRQ_EHST, 1300);   // 1230..1370 (buffer.md 0x62)
					this->_cdVerifyResume();
					break;
				}

				// Read: 0x61 leaves the sectors in the partition; 0x63 takes them out (but
				// the buffers are only freed at End Data Transfer).
				std::vector<int32_t> list;
				if(cmd == 0x63)
				{
					list.assign(this->cd->part[pnum].begin() + static_cast<int32_t>(offs), this->cd->part[pnum].begin() + static_cast<int32_t>(offs) + static_cast<int32_t>(numsec));
					this->cd->part[pnum].erase(this->cd->part[pnum].begin() + static_cast<int32_t>(offs), this->cd->part[pnum].begin() + static_cast<int32_t>(offs) + static_cast<int32_t>(numsec));
				}
				else
				{
					list.assign(this->cd->part[pnum].begin() + static_cast<int32_t>(offs), this->cd->part[pnum].begin() + static_cast<int32_t>(offs) + static_cast<int32_t>(numsec));
				}
				this->_cdRespStatus(false, CD_ST_DTREQ);
				this->_cdDtInit(list, -1, cmd == 0x63);
				data(CD_HIRQ_DRDY, cmd == 0x63 ? 1775 : 1575);   // buffer.md 0x61, 0x63
				break;
			}

			case 0x64:   // Put Sector Data: the HOST writes sectors into a partition
			{
				// It is Get Sector Data in reverse: instead of reading from the DTR, the game
				// WRITES through the DTR and the CD block puts what is written into its own buffers,
				// which, when the transfer is closed (End Data Transfer), go through filter
				// `fnum` and land in its partition. It is used to build sectors by hand.
				// Ported from Mednafen cdb.c COMMAND_PUT_SECDATA.
				const uint32_t fnum   = (cr[2] >> 8) & 0xFF;
				const int64_t numsec = cr[3];
				if(fnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				if(numsec == 0 || numsec > this->cd->free.size() || this->cd->dt.active)
				{
					this->_cdRespStatus(false, CD_ST_WAIT);
					break;
				}
				if(fnum == this->cd->copy.dst) this->_cdCopyCut();
				this->_cdDisconnectInput(static_cast<int32_t>(fnum));
				this->_cdRespStatus(false, CD_ST_DTREQ);
				// The buffers are reserved RIGHT AWAY (the hardware has to have them before
				// the host starts writing), but they are NOT filtered until End Data
				// Transfer.
				std::vector<int32_t> list;
				for(uint32_t i = 0; i < numsec; i++) list.push_back(this->_cdBufAlloc());
				// Bytes 0 to 23, the header and subheader, are cleared before the host's words (spec/cdblock/buffer.md,
				// native.md buffer#6): a put shorter than 2352 leaves them zero, not the last sector's.
				for(const int32_t b : list) std::memset(this->cd->data.data() + b * CD_SECTOR_SIZE, 0, CD_HEADER_BYTES);
				this->_cdDtInitWrite(list, static_cast<int32_t>(fnum));
				data(CD_HIRQ_DRDY, 1620);   // 1510..1730 (buffer.md 0x64)
				break;
			}

			case 0x65:   // Copy Sector Data: copies sectors from a partition to a filter
			case 0x66:   // Move Sector Data: the same but TAKING THEM OUT of the source
			{
				// Copy duplicates the buffers (it needs as many free ones as sectors);
				// Move unhooks them from the source and rehooks them at the destination, so
				// it does NOT consume free buffers -that is why the space check does not
				// apply to it- and that is why the hardware does it much faster.
				// Ported from Mednafen cdb.c COMMAND_COPY_SECDATA / COMMAND_MOVE_SECDATA.
				const bool isMove   = (cmd == 0x66);
				const uint32_t dstFnum  = cr[0] & 0xFF;
				const uint32_t srcPnum  = (cr[2] >> 8) & 0xFF;
				if(srcPnum >= CD_PARTITIONS || dstFnum >= CD_PARTITIONS)
				{
					this->_cdRespStatus(true, 0);
					break;
				}
				const int32_t total = static_cast<int32_t>(this->cd->part[srcPnum].size());
				int64_t offs   = cr[1];   // a JS number: -1 when the partition is empty
				int64_t numsec = cr[3];
				if(offs == 0xFFFF) offs = total - 1;         // 0xFFFF = the last sector
				if(numsec == 0xFFFF) numsec = total - offs;  // 0xFFFF = until the end
				// Accepted while a transfer is open (spec/cdblock/buffer.md 0x65, native.md buffer#11).
				// One at a time: another one while it runs waits (buffer.md "The commands").
				if(this->cd->copy.active || numsec <= 0 || (numsec > this->cd->free.size() && !isMove) ||
				   offs < 0 || (static_cast<int64_t>(offs) + static_cast<int64_t>(numsec)) > static_cast<int64_t>(total))
				{
					this->_cdRespStatus(false, CD_ST_WAIT);
					break;
				}
				this->_cdDisconnectInput(static_cast<int32_t>(dstFnum));
				// The list is taken out BEFORE touching anything: in the Move, filtering a buffer
				// can push it into the source partition and shift the indices.
				CdCopy& job = this->cd->copy;
				const auto first = this->cd->part[srcPnum].begin() + static_cast<int32_t>(offs);
				job.list.assign(first, first + static_cast<int32_t>(numsec));
				if(isMove) this->cd->part[srcPnum].erase(first, first + static_cast<int32_t>(numsec));
				job.active = true;
				job.move = isMove;
				job.next = 0;
				job.src = static_cast<uint8_t>(srcPnum);
				job.dst = static_cast<uint8_t>(dstFnum);
				job.error = 0;
				// After the answer, sector by sector: ECPY ~12,300 cycles for a copy of one and ~2,300 for a move
				// (spec/cdblock/buffer.md 0x65, 0x66, native.md buffer#12).
				job.rest = ((isMove ? 2300.0 : 12300.0) - took) / CD_CYCLES_PER_SECTOR;
				this->_cdRespStatus(false, 0);
				if(this->cdDriveSaroo) while(job.active) this->_cdCopyFile();
				break;
			}

			case 0x67:   // Get Copy Error
				// FFH while a copy or move waits or runs, 1 after one was cut short, else 0, until the next one
				// (spec/cdblock/buffer.md 0x67, native.md buffer#13). CR2-CR4 are zero, not a position report.
				this->_cdResp((this->_cdStatusBase(false, 0) << 8) | (this->cd->copy.active ? 0xFF : this->cd->copy.error),
					0, 0, 0);
				break;

			case 0x70:   // Change Directory: the CD block steps into a subdirectory
			{
				// fileId 0xFFFFFF = back to the root. The rest has to be a table entry
				// that is ALSO a directory.
				bool reject = (pnum >= CD_PARTITIONS);
				if(fileId != 0xFFFFFF)
				{
					if(!this->cd->fileInfoValid) reject = true;
					else if(outsideOfWindow) reject = true;
					else
					{
						// A record with any of attribute bits 3..7 is a directory by bit 7 alone (XA), otherwise by the
						// ISO's bit 1 (spec/cdblock/files.md, native.md files#3).
						const uint8_t attr = this->cd->fileInfo[fiaOffs * CD_FI_SIZE + 11];
						if(!(attr & ((attr & CD_FATTR_XA) ? CD_FATTR_XA_DIR : CD_FATTR_DIR))) reject = true;
					}
				}

				// The root asked for again during a directory read is accepted and replaces it (spec/cdblock/files.md
				// 0x70, native.md files#5).
				if(fsBusy && fileId == 0xFFFFFF && !reject) this->_cdFlsReset();
				if(fsBusy && !(fileId == 0xFFFFFF && !reject)) { this->_cdRespStatus(false, CD_ST_WAIT); break; }
				if(reject)         { this->_cdRespStatus(true, 0); break; }
				dropUntaken();
				if(fileId == 0)     // "." = the current directory: nothing to do
				{
					this->_cdRespStatus(false, 0);
					this->_cdIrqLate(CD_HIRQ_EFLS, 1950);   // ~1,900..2,000 cycles (files.md 0x70)
					break;
				}
				this->_cdRespStatus(false, 0);
				this->cd->fls.fioffs  = 2;
				this->cd->fls.fiaoffs = (fileId == 0xFFFFFF) ? 0xFFFFFF : fiaOffs;
				this->cd->fls.pnum    = pnum;
				this->cd->fls.doAuth  = false;
				this->cd->fls.active  = true;
				this->cd->fls.takeRest = CD_FS_TAKE_CYCLES / CD_CYCLES_PER_SECTOR;
				break;
			}

			case 0x71:   // Read Directory: rereads the current directory from a file id
			{
				// The table window starts at the requested file id (minimum 2: the
				// entries 0 and 1 are always "." and "..").
				const uint32_t since = (fileId < 2) ? 2 : fileId;
				if(fsBusy)                                          { this->_cdRespStatus(false, CD_ST_WAIT); break; }
				if(pnum >= CD_PARTITIONS || !this->cd->fileInfoValid) { this->_cdRespStatus(true, 0); break; }
				dropUntaken();
				this->_cdRespStatus(false, 0);
				// ID 0, 1 or the window's first: nothing is read and the table stays, only EFLS (spec/cdblock/files.md
				// 0x71, native.md files#6).
				if(fileId < 2 || fileId == this->cd->fileInfoOffs) { this->_cdIrqLate(CD_HIRQ_EFLS, 1375); break; }   // 750..2,000
				this->cd->fls.fioffs  = since;
				this->cd->fls.fiaoffs = 0;        // 0 = the "." of the current directory (where we are)
				this->cd->fls.pnum    = pnum;
				this->cd->fls.doAuth  = false;
				this->cd->fls.active  = true;
				this->cd->fls.takeRest = CD_FS_TAKE_CYCLES / CD_CYCLES_PER_SECTOR;
				break;
			}

			case 0x72:   // Get File System Scope: which table window was left loaded
				// While the volume descriptor is read the state is still "no table": reject (files.md, native.md files#15).
				if(fsBusy && (cd.rootDirValid || cd.fileInfoValid)) { this->_cdRespStatus(false, CD_ST_WAIT); break; }
				if(!this->cd->fileInfoValid) { this->_cdRespStatus(true, 0); break; }
				// CR2 = how many files there are; CR3 high = 1 if NO more were left outside;
				// CR3 low + CR4 = the file id of the first entry of the window.
				this->_cdResp((this->_cdStatusBase(false, 0) << 8),
					this->cd->fileInfoCount,
					((this->cd->fileInfoMore ? 0 : 1) << 8) | ((static_cast<uint32_t>(this->cd->fileInfoOffs) >> 16) & 0xFF),
					this->cd->fileInfoOffs & 0xFFFF);
				break;

			case 0x73:   // Get File Info: delivers the file info table through the DTR
			{
				// 0xFFFFFF = the whole window; otherwise, a single entry.
				const bool reject = !this->cd->fileInfoValid ||
					(fileId != 0xFFFFFF && outsideOfWindow) ||
					(fileId == 0xFFFFFF && !this->cd->fileInfoCount);

				if(fsBusy || this->cd->dt.active) { this->_cdRespStatus(false, CD_ST_WAIT); break; }
				if(reject)                   { this->_cdRespStatus(true, 0); break; }
				dropUntaken();

				uint32_t offPal, words;
				if(fileId == 0xFFFFFF)
				{
					offPal   = CD_FI_WORDS * 2;                    // skip "." and ".."
					words = CD_FI_WORDS * this->cd->fileInfoCount;
				}
				else
				{
					offPal   = CD_FI_WORDS * fiaOffs;
					words = CD_FI_WORDS;
				}
				this->_cdResp((this->_cdStatusBase(false, CD_ST_DTREQ) << 8), words, 0, 0);
				std::vector<int32_t> fiBufVirtList = {CD_FI_BUFVIRT};
				this->_cdDtInit(fiBufVirtList, static_cast<int32_t>(words), false, offPal);
				this->_cdIrqLate(CD_HIRQ_DRDY, 1170);   // 640..1,700 after the answer (files.md 0x73)
				break;
			}

			case 0x74:   // Read File: the CD block reads a whole file into a partition
			{
				// The offset comes in SECTORS from the start of the file.
				const uint32_t offset = (static_cast<uint32_t>(((cr[0] & 0xFF) << 16) | cr[1]) >> 0);
				if(fsBusy) { this->_cdRespStatus(false, CD_ST_WAIT); break; }
				if(pnum >= CD_PARTITIONS || !this->cd->fileInfoValid || outsideOfWindow)
				{
					this->_cdRespStatus(true, 0);
					break;
				}
				const uint32_t tOff    = fiaOffs * CD_FI_SIZE;
				const uint32_t sectors = static_cast<uint32_t>((this->_cdFiSize(this->cd->fileInfo.data(), tOff) + 2047) >> 11);
				// An offset not below the file's sectors is rejected (spec/cdblock/files.md, native.md files#8).
				if(offset >= sectors) { this->_cdRespStatus(true, 0); break; }
				dropUntaken();
				this->_cdRespStatus(false, 0);
				this->_cdClearPartition(pnum);

				// An interleaved file's offset counts its own sectors: each unit is followed by a gap (files#9).
				const uint32_t unit = this->cd->fileInfo[tOff + 8], gap = this->cd->fileInfo[tOff + 9];
				const uint32_t ahead = unit ? (offset / unit) * (unit + gap) + offset % unit : offset;
				const uint32_t fadStart  = (this->_cdFiFad(this->cd->fileInfo.data(), tOff) + ahead) & 0xFFFFFF;
				const uint32_t secCount = sectors - offset;

				// The drive keeps dumping the file into partition `pnum`, filtering
				// by FAD range (and by file number if it is XA).
				this->_cdFlsBuildFilter(pnum, fadStart, secCount,
					CD_FMODE_FADR | CD_FMODE_FILE, this->cd->fileInfo[tOff + 10]);
				this->_cdInitSeek(0x800000 | fadStart,
					0x800000 | ((fadStart + secCount) & 0x7FFFFF), 0, CD_HIRQ_EFLS, false);
				this->cd->readLeft = static_cast<int32_t>(secCount);
				this->cd->readPart = pnum;
				break;
			}

			case 0x75:   // Abort File: cancels the filesystem operation in progress
				// EFLS is key: the BIOS sends Abort File inside its
				// "checking disc format" routine and waits for that flag. The filesystem machine
				// tears down whatever it was doing; we run it on the spot so as not to
				// delay the notice by a whole frame.
				this->_cdRespStatus(false, 0);   // reports the status and fires CMOK
				dropUntaken();
				{
					// EFLS ~1,900..2,450 cycles after an idle 75, ~960..1,400 during a read (files.md 0x75).
					const bool reading = fsBusy || (cd.playEndIrq == CD_HIRQ_EFLS && cd.phase != "paused");
					this->cd->fls.abort = true;
					if(this->_cdFlsStep()) this->_cdIrqLate(CD_HIRQ_EFLS, reading ? 1180 : 2175);
				}
				break;

			case 0xFF:   // Diagnostics: raw words, no status byte (interface.md 0xFF, measured; #208)
				// 0 echoes CR3 and CR4; 1 gives the startup check's words with no MPEG card and the program's sum, 0 on
				// the firmware followed there (//? another firmware's is its own); the others zeros.
				if((cr[0] & 0xFF) == 0) this->_cdResp(cr[2], cr[3], cr[2], cr[3]);
				else this->_cdResp(0, (cr[0] & 0xFF) == 1 ? CD_DIAG_NO_CARD : 0, 0, 0);
				break;

			case 0xE0:   // Auth Device: authenticates the disc (copy protection)
			{
				if(pnum >= CD_PARTITIONS) { this->_cdRespStatus(true, 0); break; }
				// CR2's low byte is the subcode: 1 asks for the MPEG card, which isn't there, and 2 and above are
				// rejected (spec/cdblock/auth.md, native.md auth#1).
				if(cr[1] & 0xFF) { this->_cdRespStatus(true, 0); break; }
				if(this->cd->fls.active)             { this->_cdRespStatus(false, CD_ST_WAIT); break; }
				// A drive that is not ready (before the TOC is read, tray open, no disc) ends the check at once with
				// result 0, EFLS and nothing sent to the drive (spec/cdblock/auth.md, "The disc check", step 1; EFLS 948
				// cycles after E0 with no disc). Until #208 it answered WAIT while the drive started.
				if(this->cd->phase == "starting" || this->cd->phase == "bandeja" || this->cd->phase == "nodisc")
				{
					this->_cdRespStatus(false, 0);
					this->cd->authType = 0x00;
					fromCommand(CD_HIRQ_EFLS, 948);
					break;
				}
				this->_cdRespStatus(false, 0);
				if(!(this->cd->toc.tracks[1].control & 0x4))
				{
					// Audio CD: there is nothing to authenticate.
					this->cd->authType = 0x01;
					fromCommand(CD_HIRQ_EFLS, 893);   // auth.md, "The disc check", step 2
					break;
				}
				// Data disc: the filesystem machine authenticates it by reading the
				// first sector for real through the drive (it fires EFLS when done).
				this->cd->fls.pnum   = pnum;
				this->cd->fls.authHeld = static_cast<uint32_t>(this->cd->part[pnum].size());
				this->cd->fls.doAuth = true;
				this->cd->fls.active = true;
				// On the console's drive EFLS came 268-283 fields after the command (#254): the auth's reads begin
				// after this wait. //? What the block does in it isn't known: no sector came in (CSCT 0 until then).
				this->cd->fls.authDelay = this->cdDriveOde ? 0 : CD_AUTH_WAIT_CONSOLE_MS * CD_SECTORS_PER_SEC / CD_MS_PER_S;
				break;
			}

			case 0xE1:   // Get Auth Status
				if(this->cd->fls.active && this->cd->fls.doAuth) { this->_cdRespStatus(true, 0); break; }
				// Subcode 0 the disc's result; 1 the MPEG card's status words, zeros with none; others rejected
				// (spec/cdblock/auth.md, native.md auth#7).
				if((cr[1] & 0xFF) > 1) { this->_cdRespStatus(true, 0); break; }
				this->_cdResp((this->_cdStatusBase(false, 0) << 8), (cr[1] & 0xFF) ? 0 : this->cd->authType, 0, 0);
				break;

			// --- MPEG card (Video CD Card): 0x90-0xAF and 0xE2 ---
			// This machine DOES NOT HAVE the card, and we already tell the game so in
			// Get Hardware Info (CR3 = 0, "MPEG not authenticated"). The CD block RECOGNIZES
			// these commands -they are its own, the card only decodes- but without it it cannot
			// run them, so the correct answer is REJECTED (0xFF).
			//
			// Before, they fell into the default and got a "status OK", i.e. "I already
			// did it". That is worse than not having them: a Video CD would see a successful MpegInit and
			// would carry on waiting for video that is never coming. With the rejection the
			// game finds out on the first command, which is what happens on real hardware without the
			// cartridge. (Reference for code 0xE2 = "Get MPEG Card Boot ROM": the Yabause
			// wiki, CDBlock, which also sets STATUS_REJECT = 0xFF.)
			//
			// Measured: NONE of the 9 games requests an MPEG command in 1800 frames
			// (diag/cd-commands.mjs). The only one seen in practice is 0xE2, which
			// the BIOS issues at boot — the same one MAME reports as "unknown
			// command e2" (mametesters #06843).
			case 0x90: case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96:
			case 0x9A: case 0x9B: case 0x9D: case 0x9E:
			case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4: case 0xAF:
			case 0xE2:
				this->_cdRespStatus(true, 0);   // CR1 = 0xFF00: rejected
				break;

			default:
				// Command that DOES NOT EXIST in the CD block. The hardware answers REJECTED
				// (0xFF), not "ready": that is the status with which the firmware signals that it
				// could not run what it was asked. It still fires CMOK — not answering it
				// would hang the game waiting for the end-of-command interrupt.
				// It also stays on the "what is missing" radar.
				if(alertHook) alertHook("unknown-command", 0x05890018, 2, "a CD block command there is none of");
				if(this->logging)
				{
					char buf[8];
					snprintf(buf, sizeof(buf), "%02x", cmd & 0xFF);
					std::string key = "CD cmd:0x" + std::string(buf);
					auto itMap = this->_mmioUnknown.find(key);
					if(itMap == this->_mmioUnknown.end())
					{
						this->_mmioUnknown[key] = 1;
					}
					else
					{
						itMap->second++;
					}
				}
				this->_cdRespStatus(true, 0);
				break;
		}
	}

	// ---------- SCSP: sound registers, accessible by the SH-2 and the 68k ----------
// The MIDI interface (ST-077-R2 p. 89-92, #100): 31.25 Kbps, a 4-byte FIFO each way, MOBUF in $407, the flags
// in $404's high byte (Figure 4.3).
//? Ten bits a byte (a start, eight data and a stop) is the MIDI standard's framing: the manual names only the rate.
static constexpr double BUS_MIDI_BAUD = 31250.0;
static constexpr double BUS_MIDI_BITS_PER_BYTE = 10.0;
static constexpr double BUS_SCSP_FS = 44100.0;
static constexpr double BUS_MIDI_BYTE_SAMPLES = BUS_MIDI_BITS_PER_BYTE / BUS_MIDI_BAUD * BUS_SCSP_FS;
static constexpr int32_t BUS_MIDI_FIFO_BYTES = 4;
static constexpr uint32_t BUS_MIDI_MOBUF = 0x407;
static constexpr uint8_t BUS_MIDI_MOFULL = 0x10;   // bit 12 of $404
static constexpr uint8_t BUS_MIDI_MOEMP = 0x08;    // bit 11
static constexpr uint8_t BUS_MIDI_MIEMP = 0x01;    // bit 8
static constexpr uint32_t BUS_SCI_MIDI_OUT = 0x200;   // SCIPD/MCIPD bit 9 (p. 97, Figure 4.63)

// The bits a read gives back, a word at a time (#114; _scspReadMask says where each comes from). Slots: 32 bytes each
// from $000 (Figure 4.2), KYONEX bit 12 of the first word. The common control registers: $400-$42F (Figure 4.3), as
// the console read them (scsp_readback 0.2.0, 06-12-2026): every bit not listed here read 0 from both CPUs.
static constexpr uint32_t SCSP_SLOT_BYTES = 0x20;
static constexpr uint32_t SCSP_KYONEX = 0x1000;
static constexpr uint32_t SCSP_COMMON_FIRST = 0x400;
static constexpr uint32_t SCSP_COMMON_END = 0x430;
static constexpr uint16_t SCSP_COMMON_READ_MASK[(SCSP_COMMON_END - SCSP_COMMON_FIRST) / 2] = {
	0x0000,   // $400: MEM4MB, DAC18B, VER and MVOL all read 0
	0x0000,   // $402: RBL and RBP
	0x1FFF,   // $404: the MIDI flags (12-8) and MIBUF (7-0), from the FIFOs
	0x0000,   // $406: MOBUF
	0x07FF,   // $408: CA (10-7) and the envelope (6-0); MSLC reads 0
	0x0000,   // $40A: no name in Figure 4.3
	0x0000,   // $40C
	0x0000,   // $40E
	0x0000,   // $410: the SH-2's read alone (see _scspReadMask)
	0x0000,   // $412: DMEA
	0x0000,   // $414: DMEA and DRGA
	0x7000,   // $416: DGATE (14), DDIR (13) and DEXE (12); DTLG reads 0
	0x0000,   // $418: TACTL and TIMA
	0x0000,   // $41A: TBCTL and TIMB
	0x0000,   // $41C: TCCTL and TIMC
	0x07FF,   // $41E: SCIEB
	0x07FF,   // $420: SCIPD
	0x0000,   // $422: SCIRE
	0x0000,   // $424: SCILV0
	0x0000,   // $426: SCILV1
	0x0000,   // $428: SCILV2
	0x0000,   // $42A: MCIEB
	0x07FF,   // $42C: MCIPD
	0x0000,   // $42E: MCIRE
};

// ==== chunk system_bus_12 ====
uint32_t SystemBus::scspRead(uint32_t off, int size)
{
	off &= 0xFFF;
	// CA ($408) is dynamic: it is computed from the monitored slot when read.
	if(off < 0x40A && off + size > 0x408) this->_scspRefreshCa();
	// State of the MIDI FIFOs ($404), also dynamic.
	if(off < 0x406 && off + size > 0x404) this->_scspRefreshMidi();
	// DSP internal buffers ($C00-$EBF): TEMP, MEMS and MIXS.
	// Every entry the read touches: a long at an entry's second word reaches the next one.
	for(uint32_t o = off & ~3u; o < off + size; o += 4)
		if(o >= 0xC00 && o < 0xEC0) this->_scspRefreshDsp(o);
	//? EXTS, 0EE0H and 0EE2H (the CD's left and right sample), reads 0: nothing brings the engine's dspExts here.
	//? ST-077-R2 5.2 (p. 107) says the CPUs can't access it, and Figure 4.7 (p. 33) has no bit there; yet Sega's sound
	//? driver reads both for the CD's total volume (cheviman/saturn-fullset#1004), and what a console gives it hasn't
	//? been measured (#340).
	// Write-only bits read 0 (#114): the register keeps what was written, for the chip's own use, and only the read
	// drops it (_scspReadMask).
	const uint32_t v = this->_readRegBE(this->scspRam.data(), off, size);
	uint32_t mask = 0;
	for(int i = 0; i < size; i++)
	{
		const uint32_t b = off + static_cast<uint32_t>(i);
		const uint32_t m16 = _scspReadMask(b & ~1u);
		mask = (mask << 8) | ((b & 1) ? (m16 & 0xFF) : (m16 >> 8));
	}
	return v & mask;
}

// THE BITS A READ GIVES (#114). Reading a write-only register (bit) returns 0B
// (ST-077-R2 p. 35). The common registers follow the console, which read fewer bits than the manual's marks give:
// sdk/tests/scsp_readback 0.2.0 (06-12-2026, a US console with a SAROO, folder 291b-scsprb 44f99b1) wrote each word of
// $400-$42E with FFFF and 0000 and read it back after each, from the master SH-2 with the 68000 stopped and from the
// 68000; both CPUs read every word alike. What it read:
//   - Only SCIEB and the pending bits of SCIPD and MCIPD (bits 10-0 of $41E, $420, $42C), CA and the envelope of $408
//     (10-0), DGATE and DDIR of $416 (14-13) and the MIDI word $404 give anything back. Every bit a figure leaves
//     blank reads 0 (bits 15-11 of $41E, bit 0 of $412), and so do the four words Figure 4.3 doesn't name.
//   - MEM4MB ($400 bit 9), which Table 4.4 (p. 29) leaves unmarked, reads 0, and VER (bits 7-4) read 0 on this
//     console: the version's value isn't kept here, a read gives 0.
//   - MCIEB ($42A) reads 0: the manual's text marks it (R) and Figure 4.63 W (p. 97); the figure is the console's.
//     MCIRE ($42E) reads 0 too, as both the figure and the twin SCIRE give.
//   - The slots aren't measured beyond SA[15:0] of slot 0 (R/W, read back): KYONEX reads 0 by p. 35, every other slot
//     bit reads what was written.
//? DEXE ($416 bit 12) was written 0 in both patterns (a 1 starts the DMA): it is kept readable, as the manual's
//? (R/W) and its use as the DMA's busy flag (p. 102) give. $410 from the 68000 isn't measured: writing FFFF there
//? from the 68000 stopped the console (#114's comment of 06-12-2026), the SH-2's write didn't, and its read gave 0.
//? A driver that reads one of these to change one bit and writes it back writes 0 to the others; the SCSP's DMA
//? from the registers (DDIR 1, _scspDma) reads through here too, and the console's DMA isn't measured.
uint32_t SystemBus::_scspReadMask(uint32_t word)
{
	if(word < SCSP_COMMON_FIRST) return ((word & (SCSP_SLOT_BYTES - 1)) == 0) ? (0xFFFFu & ~SCSP_KYONEX) : 0xFFFFu;
	if(word >= SCSP_COMMON_END) return 0xFFFFu;
	return SCSP_COMMON_READ_MASK[(word - SCSP_COMMON_FIRST) >> 1];
}

// TEMP ($C00), MEMS ($E00) and MIXS ($E80) are part of the map: the DSP internal
// buffer map puts them there, with TEMP and MEMS at 24 bits and MIXS at 20,
// each entry in TWO words (the high half first). Until now the raw bank was
// returned, i.e. zeros: the DSP's live state never came out.
//
// They are resolved ON READ, same as CA ($408) and the MIDI flags ($404), and not by mirroring
// per block like EFREG/SOUS. The reason is the cost: it is 128 + 32 + 16 = 176 entries, i.e.
// 352 words, and mirroring them once per block would be ~45,000 writes per frame
// -more than the whole rest of the chip put together- for something that none of the 10 games measured with
// diag/scsp-fidelity.mjs ever reads. Resolved on read it costs zero when nobody
// asks and it is exact when someone does.
// Each entry is two words, the LOW bits at the lower address and bits 23-8 (MIXS 19-4) at the higher (ST-077-R2
// p. 33, Figure 4.7). Before #337 the two were the other way round.
void SystemBus::_scspRefreshDsp(uint32_t off)   //ok, 28-07-2026
{
	auto* m = this->scspEngine;
	if(!m) return;
	auto w = [this](uint32_t o, uint32_t v) { this->scspRam[o] = (v >> 8) & 0xFF; this->scspRam[o + 1] = v & 0xFF; };
	if(off < 0xE00)
	{
		uint32_t i = (off - 0xC00) >> 2;                 // TEMP: 128 x 24 bits
		uint32_t v = m->dspTemp[i] & 0xFFFFFF;
		w(0xC00 + i * 4, v & 0xFF);                   // TEMP[7:0]
		w(0xC02 + i * 4, (v >> 8) & 0xFFFF);          // TEMP[23:8]
	}
	else if(off < 0xE80)
	{
		uint32_t i = (off - 0xE00) >> 2;                 // MEMS: 32 x 24 bits
		uint32_t v = m->dspMems[i] & 0xFFFFFF;
		w(0xE00 + i * 4, v & 0xFF);                   // MEMS[7:0]
		w(0xE02 + i * 4, (v >> 8) & 0xFFFF);          // MEMS[23:8]
	}
	else
	{
		uint32_t i = (off - 0xE80) >> 2;                 // MIXS: 16 x 20 bits
		uint32_t v = m->dspMixs[i] & 0xFFFFF;
		w(0xE80 + i * 4, v & 0xF);                    // MIXS[3:0]
		w(0xE82 + i * 4, (v >> 4) & 0xFFFF);          // MIXS[19:4]
	}
}

// TEMP's or MEMS's entry at `off` (longword aligned, C00H-E7FH), from the registers back into the DSP.
void SystemBus::_scspStoreDsp(uint32_t off)
{
	auto r = [this](uint32_t o) { return (static_cast<uint32_t>(this->scspRam[o]) << 8) | this->scspRam[o + 1]; };
	const uint32_t v = (r(off + 2) << 8) | (r(off) & 0xFF);
	if(off < 0xE00) this->scspEngine->dspTemp[(off - 0xC00) >> 2] = static_cast<int32_t>(v);
	else this->scspEngine->dspMems[(off - 0xE00) >> 2] = static_cast<int32_t>(v);
}

// $404: MOFULL(12) MOEMP(11) MIOVF(10) MIFULL(9) MIEMP(8) + MIBUF[7:0].
// The SCSP has the 31.25 Kbps serial interface, but the Saturn includes no MIDI peripheral circuit and no MIDI DIN
// connector (ST-077-R2 p. 89): not a single byte comes in through MIDI-IN, so its FIFO is always empty (MIEMP 1,
// MIBUF 0) and SCIPD bit 3, raised when it captures data from empty (p. 98, Table 4.38), never comes.
// MIDI-OUT needs no connector: a byte written to MOBUF goes out at 31.25 Kbps from a 4-byte FIFO (p. 90-92), so
// MOEMP is 0 until it is all out, MOFULL 1 while the four are in, and bit 9 is raised when the FIFO becomes empty
// and cancelled when MOBUF is written (p. 98, Table 4.38). (Before #100 a written byte was out at once: MOEMP never
// fell and bit 9 never came.)
// Why the flags matter: the bank started at ZEROS, i.e. MOEMP=0 and MIEMP=0 -both FIFOs "with data"-, the
// impossible state. A driver waiting for MOEMP to transmit spins forever. Daytona and Virtua Cop READ this register
// (measured with diag/scsp-fidelity.mjs).
void SystemBus::_scspRefreshMidi()
{
	const int32_t out = this->scsp.midiOutCount;
	this->scspRam[0x404] = static_cast<uint8_t>(BUS_MIDI_MIEMP | (out == 0 ? BUS_MIDI_MOEMP : 0) |
		(out >= BUS_MIDI_FIFO_BYTES ? BUS_MIDI_MOFULL : 0));
	this->scspRam[0x405] = 0x00;   // MIBUF: no data
}

// Returns the value of a write seen as the word of register `base`, or
// null if the write does not touch it. Covers byte access (which the 68k
// can do; the SH-2 is prohibited from it), word and long.
uint32_t SystemBus::_scspWordWritten(uint32_t base, uint32_t off, uint32_t val, int size)
{
	if(size == 1)
	{
		if(off == base)     return (val & 0xFF) << 8;
		if(off == base + 1) return val & 0xFF;
		return 0; //? PORT: JS returns null, C++ returns 0 as sentinel for "not touched" (caller must check)
	}
	if(size == 2) return (off == base) ? (val & 0xFFFF) : 0; //? PORT: JS returns null
	if(off == base)     return (static_cast<uint32_t>(val) >> 16) & 0xFFFF;   // high word of the long
	if(off == base - 2) return val & 0xFFFF;            // low word of the long
	return 0; //? PORT: JS returns null
}

// Returns the value of TIMx (the LOW byte of register `base`) that this write sets, or
// null if it does not touch it. It is separate from _scspWordWritten because there the HIGH byte also counts
// as "wrote the word", and the high byte of these registers is TxCTL (the prescaler): taking
// the counter as reloaded when only TACTL is written would set it to 0. X-Men does that at
// boot -it writes $41A (TBCTL) and $41B (TIMB) separately-, so it is not theoretical.
uint32_t SystemBus::_scspTimWritten(uint32_t base, uint32_t off, uint32_t val, int size)
{
	if(size == 1) return (off == base + 1) ? (val & 0xFF) : 0; //? PORT: JS returns null
	if(size == 2) return (off == base) ? (val & 0xFF) : 0; //? PORT: JS returns null
	if(off == base)     return (static_cast<uint32_t>(val) >> 16) & 0xFF;   // high word of the long
	if(off == base - 2) return val & 0xFF;            // low word of the long
	return 0; //? PORT: JS returns null
}

// MSLC/CA ($408): MSLC[4:0] sits in bits 15:11
// and CA[3:0] in bits 10:7.
// MSLC (W), MonitorSLot Call: the slot number to monitor in the
// 'CA' register; '0H' is SLOT0, '1FH' is SLOT31.
// CA (R), Call Address: for the slot set in MSLC it reads
// the address of the waveform data currently being read, as the relative number
// of samples from 'SA'; the LSB of the value read here stands for
// 4K (4096) samples.
// So CA = (current sample) >> 12, and the current sample is the slot's phase
// counter without its 10 fractional bits (SCSP_FREQ_LB in scsp.js).
// Why it matters: a driver that waits for a sample to end or loop
// polls CA. Always returning 0 spins forever.
// Called by scspRead when the read touches $408 (see further up in this file).
//
// Bits 6-0, under CA, are the monitored slot's envelope (cheviman/saturn-fullset#202): bits 6-5 its segment (0 attack, 1 decay 1,
// 2 decay 2, 3 release) and bits 4-0 the top 5 bits of its attenuation (0 the loudest, 1FH silence).
// The manual places nothing there; the console reads it (26-11-2026, US Model 2, sdk/tests/scsp_envelope
// 0.2.0: 7FH at rest, and in each of its 128 tests the bits moved as the segment and level do, e.g.
// release 10H: 40H at full level in decay 2, 60H at the key off, 61H 1005 samples later, 62H at 2030),
// the layout MAME reads. The native gives its own envelope's segment and level there, so the disc reads the
// native's tables as it reads the console's rates.
//
// A SLOT WHOSE RELEASE HAS ENDED READS CA 0 (#203). sdk/tests/sound_ca 0.1.0 on the console (08-12-2026, US Model 2,
// SAROO folder "E-403 soundca 904837a", built from 904837ad): slot 1 played until CA was 2, was keyed off with RR 1FH
// and read 8 ticks of timer A later (1,792 to 2,048 samples, the release long over), with MSLC on slot 1 since before
// the key off, so the read is slot 1's and no other slot's: CA 0, where a phase that ran on would give 2 and the
// native's, which stops where the release ended (the engine skips an off slot), gave 2. #114's disc agrees: slot 0,
// keyed off by the BIOS long before, reads 007F on the console. ST-077-R2 p. 20: at 3FFH in its release "the sound
// generator does not access memory"; p. 89 says nothing of an idle slot's CA. The rule is taken on the read, not by
// clearing the phase: a key on sets the phase to 0 anyway (_keyOn), so nothing else sees the difference.
//? CA while the release still sounds isn't measured: the native gives the phase that runs on. Nor is that of a slot
//? still keyed on whose one-pass sample (LPCTL 0) passed LEA: the native gives where it stopped.
static constexpr uint32_t SCSP_CA_SHIFT = 10 + 12;	// the phase's 10 fraction bits, then 4096 samples a unit (p. 89)
static constexpr uint32_t SCSP_CA_MASK = 0xF;		// CA[3:0], bits 10-7 of $408 (p. 28)

//
// A CHANGE OF MSLC TAKES A WHILE TO SHOW (#332). sdk/tests/sound_ca 0.2.0 on the console (23-12-2026, US Model 2,
// SAROO, cheviman/saturn-fullset#990) wrote MSLC with another playing slot just after a sample request and read $408
// at once and again: 48 of 48, the first read gave the old slot's CA and the second, 0.29 samples later, the new
// one's. So the 68000's reads give the slot before for SCSP_MSLC_CYCLES after its write, on its own clock.
//? The delay is bounded, not measured: more than the write to the first read, and at most that plus the 74 cycles
//? (0.29 samples) between the two reads. 74 itself is taken. Nor is it measured whether it goes by the place in the
//? sample, or what the SH-2 sees: its reads and its writes take effect at once here.
int64_t SystemBus::_scspSoundCycle() const
{
	return static_cast<int64_t>(this->scsp.sample) * SCSP_M68K_CYCLES_PER_SAMPLE + this->scsp.phase68k + this->scsp68kCycle;
}

// The slot whose CA and envelope $408 gives to whoever is reading now.
uint32_t SystemBus::_scspMonitoredSlot() const
{
	if(this->scsp68kCycle >= 0)
	{
		const int64_t since = this->_scspSoundCycle() - this->scsp.caChangeAt;
		if(since >= 0 && since < SCSP_MSLC_CYCLES) return this->scsp.caPrevSlot;
	}
	return (this->scspRam[0x408] >> 3) & 0x1F;
}

uint32_t SystemBus::scspRead68k(uint32_t off, int size, int64_t cycle)
{
	this->scsp68kCycle = cycle;
	const uint32_t v = this->scspRead(off, size);
	this->scsp68kCycle = -1;
	return v;
}

void SystemBus::scspWrite68k(uint32_t off, uint32_t val, int size, int64_t cycle)
{
	this->scsp68kCycle = cycle;
	this->scspWrite(off, val, size);
	this->scsp68kCycle = -1;
}

void SystemBus::_scspRefreshCa()   //ok, 08-12-2026
{
	if(!this->scspEngine) return;
	// The word keeps the MSLC written, which the slot shown may not be yet.
	const uint32_t mslc = (this->scspRam[0x408] >> 3) & 0x1F;
	const ScspSlot& slot = this->scspEngine->slots[this->_scspMonitoredSlot()];
	const bool released = slot.egOff && slot.ecurp == PHASE_RELEASE;
	uint32_t ca = released ? 0 : (static_cast<uint32_t>(slot.fcnt) >> SCSP_CA_SHIFT) & SCSP_CA_MASK;
	// The attenuation the engine plays with, 3FFH once the slot is off.
	uint32_t att = slot.egOff ? SCSP_ENV_MASK : static_cast<uint32_t>(slot.att);
	uint32_t w = (mslc << 11) | (ca << 7) | ((static_cast<uint32_t>(slot.ecurp) & 3) << 5) | ((att >> 5) & 0x1F);
	this->scspRam[0x408] = (w >> 8) & 0xFF;
	this->scspRam[0x409] = w & 0xFF;
}

// SCSP internal DMA ($412-$416). The SCSP's built-in DMA can only transfer
// between the SCSP's built-in control
// registers and sound memory; during the transfer, addresses always change in
// an increasing direction, and the transfer is word (16-bit) by word.
// The bit map:
//   $412: DMEA[15:1] (bits 15:1)
//   $414: DMEA[19:16] (bits 15:12), DRGA[11:1] (bits 11:1)
//   $416: DGATE(14), DDIR(13), DEXE(12), DTLG[11:1] (bits 11:1)
// The [n:1] notation means bit 0 cannot be set: they are addresses
// and a byte count, always even (hence "word units" and the cap of 0xEE4
// bytes of the register area).
// Why it matters: it is a HANG. The DMA transfer starts when DEXE is
// set to 1, and when the transfer completes the bit automatically goes back to 0,
// so a driver that starts a DMA and polls DEXE until it sees it at 0 spins
// forever if the bit never clears.
// Fired by scspWrite when it sees DEXE (bit 12 of $416) set. Complete: DGATE,
// both DDIR directions, the DEXE that clears itself and the end-of-DMA IRQ.
//
//? WHAT IS MISSING IS THE TIME, and it is the same pattern as the CD block (where giving ~333 us
//? to the command moved four games at once): this transfer runs ENTIRELY inside the
//? DEXE write and returns with DEXE already at 0, so a game that starts the DMA and
//? polls DEXE sees it finished in the same access. The hardware does two things we do not
//? model: it takes time -it is a word (16-bit) transfer, up to 3812 bytes-
//? and that time is CHARGED to the CPUs: both the main and
//? the sound CPU can run slower while the transfer lasts, the sound one
//? through the wait states it takes while the SCSP's built-in DMA
//? is in use.
//? It was not implemented for now on purpose: none of the games measured with
//? diag/scsp-fidelity.mjs (Rally, Daytona, Virtua Cop) writes $416, i.e. none of them
//? uses this DMA; and the lesson of the CD -"touching one piece of the timing model without redoing the
//? rest is patch on top of patch"- says this goes together with the rest of the
//? SCSP timings, with the ceiling measured first.
void SystemBus::_scspDma()   //ok, 17-07-2026
{
	// Accessing the DMA controller's control registers through a DMA
	// transfer is prohibited on hardware: if the DMA itself writes $416 with DEXE
	// set, it is not re-entered (nothing is guaranteed about such a transfer).
	if(this->scsp.dmaInProgress) return;
	this->scsp.dmaInProgress = true;

	uint32_t w414 = this->_readRegBE(this->scspRam.data(), 0x414, 2);
	uint32_t w416 = this->_readRegBE(this->scspRam.data(), 0x416, 2);
	// DMEA[19] would address the second 4Mbit bank; the Saturn
	// only has the first one (512 KB), so the sound RAM mirrors, same as in
	// the rest of the bus.
	uint32_t dmea  = (((w414 & 0xF000) << 4) |
	               (this->_readRegBE(this->scspRam.data(), 0x412, 2) & 0xFFFE)) & 0x7FFFF;
	uint32_t drga  = w414 & 0xFFE;
	uint32_t length = w416 & 0xFFE;          // DTLG, in bytes
	uint32_t gate  = (w416 >> 14) & 1;      // DGATE
	uint32_t addr   = (w416 >> 13) & 1;      // DDIR

	for(uint32_t i = 0; i < length; i += 2)
	{
		uint32_t a = (dmea + i) & 0x7FFFF;  // sound RAM
		uint32_t r = (drga + i) & 0xFFF;    // SCSP registers
		if(gate)
		{
			// DGATE: initializes the SCSP's built-in control registers or any area
			// of sound memory to 0; an erasing transfer (writing 0) with
			// DGATE does not affect the data at the transfer source.
			if(addr) { this->soundRam[a] = 0; this->soundRam[a + 1] = 0; if(this->ringWatch) this->ringWatch->forget(a, 2); }
			else this->scspWrite(r, 0, 2);
		}
		else if(addr)
		{
			// DDIR=1: transfer from the LSI's internal registers to sound memory.
			uint32_t v = this->scspRead(r, 2);
			this->soundRam[a] = (v >> 8) & 0xFF;
			this->soundRam[a + 1] = v & 0xFF;
			if(this->ringWatch) this->ringWatch->forget(a, 2);
		}
		else
		{
			// DDIR=0: transfer from sound memory to the LSI's internal registers.
			// It goes through scspWrite so that the slot region re-decodes and
			// handles KYONEX, same as if a CPU wrote it.
			this->scspWrite(r, (this->soundRam[a] << 8) | this->soundRam[a + 1], 2);
		}
	}

	this->scsp.dmaInProgress = false;

	// THE DMA TAKES TIME, and the game watches it through DEXE. The DMA transfer starts when the bit
	// is set to 1 and, when the transfer completes, it automatically goes back to 0:
	// a driver that starts the transfer and polls DEXE until it sees it at 0 has to go
	// around at least once. Clearing it in the same write turns the handshake into a
	// non-event, which is exactly what happened with the CD command before giving it its
	// ~333 us -and that change moved four games at once-.
	//
	// THE BOUND COMES FROM THE HARDWARE, not from a number picked at will. One sample
	// (1/44.1K = 22.68 us) holds 128 memory cycles, two of which are left empty for
	// the DRAM refresh; the sound generator burns two memory cycles rendering the audio of
	// one slot, which adds up to 64. The DMA is priority
	// 3, so at best it gets the 62 that are left over, and it transfers
	// one word at a time (it is a 16-bit transfer). So 62 words per sample
	// is the physical UPPER BOUND: the DMA cannot go faster than that. The bound is used and
	// not a slower value because the real split depends on how many slots are sounding and on what
	// the CPUs ask for, and nothing pins that down.
	// AND THE TIME IS CHARGED TO THE 68000, which is the other half of what the hardware does:
	// the sound CPU's operating speed decreases while the SCSP's built-in DMA is in use, because of
	// the wait states imposed on the sound CPU, and the speed of
	// the main CPU and the sound CPU may drop during the DMA transfer.
	// The factor is not picked at will: the 68000 EXECUTES FROM SOUND RAM, so every
	// memory cycle the DMA takes is a cycle in which the sound CPU cannot
	// even fetch the next instruction. `dmaFrac` is the share of the 62 free cycles
	// per sample that the DMA is using, and that same share is what the 68000 loses:
	// with a long transfer it gives 1 (the DMA takes everything and the 68000 stays halted
	// while it lasts), with a short one whatever part falls to it.
	//? The SH-2 is not charged. The main CPU "may drop" in speed too,
	//? but its traffic with the sound block is measured at 0.8 accesses per frame (see
	//? the note on the 0x05B00000 routing), so there is nothing to move.
	uint32_t words = length >> 1;
	this->scsp.dmaRemaining = std::max(1, (int32_t)std::ceil((double)words / 62));   // in samples
	this->scsp.dmaFrac = std::min(1.0, (double)words / ((double)this->scsp.dmaRemaining * 62));
}
// ==== chunk system_bus_13 ====
void SystemBus::scspWrite(uint32_t off, uint32_t val, int size)
{
	off &= 0xFFF;
	// SCIRE (0x422): writing clears the matching bits of SCIPD.
	if(off >= 0x422 && off < 0x424)
	{
		uint32_t scipd = ((static_cast<uint32_t>(scspRam[0x420]) << 8) | static_cast<uint32_t>(scspRam[0x421])) & ~(val & 0xFFFF);
		scspRam[0x420] = (scipd >> 8) & 0xFF; scspRam[0x421] = scipd & 0xFF;
		return;
	}
	// MCIRE (0x42E): the MAIN CPU's SCIRE. Writing a 1 to a bit clears that bit
	// of MCIPD. It is the ONLY way the Sound Request handler has to acknowledge
	// the interrupt: without it, the bit stays pending forever.
	// MCIRE[10:0], Main CPU Interrupt REset, is the interrupt request reset flag
	// for the main CPU: setting a 1 resets
	// the hardware interrupt request of the corresponding bit (it also goes from
	// 1 to 0). In the register map, MCIRE is at 10042Eh.
	// It does NOT call _scspEvalInt(): that function only REQUESTS interrupts (_scuIrq), it does not
	// cancel them, and clearing MCIPD bits can never make (mcipd & mcieb) go
	// from 0 to non-zero. So here it would have nothing to fire. Worse: with
	// MCIRE=0 -which on hardware clears no bit- re-evaluating would fire a
	// SPURIOUS Sound Request on every harmless write. Mutation testing
	// confirmed it: removing the call did not break any test (it was dead code) and the test
	// "MCIRE with 0 does not fire a spurious Sound Request" fails if it is put
	// back. Symmetric with SCIRE (0x422), which does not re-evaluate either.
	if(off >= 0x42E && off < 0x430)   //ok, 17-07-2026
	{
		uint32_t mcipd = ((static_cast<uint32_t>(scspRam[0x42C]) << 8) | static_cast<uint32_t>(scspRam[0x42D])) & ~(val & 0xFFFF);
		scspRam[0x42C] = (mcipd >> 8) & 0xFF; scspRam[0x42D] = mcipd & 0xFF;
		return;
	}
	// SCIPD (0x420) and MCIPD (0x42C) are READ-ONLY except for bit 5.
	// Only bit 5 can be read and written; all
	// the others are read-only. Writing 1 to bit 5 causes an interrupt to the
	// sound CPU [the main CPU in MCIPD]; writing 0 has no effect.
	// Bit 5 is the standard IPC doorbell between the SH-2 and the 68k (CPU manual
	// interrupts: either CPU, main or sound, can interrupt the other one
	// by writing this bit).
	// Why it matters: letting them go through _writeRegBE below made a
	// doorbell write (0x20) ERASE the pending bits of the timers and of the
	// sample, which are the ones the hardware sets and only SCIRE/MCIRE can clear.
	if(off >= 0x420 && off < 0x422)   //ok, 17-07-2026
	{
		uint32_t w = _scspWordWritten(0x420, off, val, size);
		//? PORT: unverified here, check against the JS
		if(w != 0 && (w & 0x20)) scspRam[0x421] |= 0x20;
		return;
	}
	if(off >= 0x42C && off < 0x42E)   //ok, 17-07-2026
	{
		uint32_t w = _scspWordWritten(0x42C, off, val, size);
		if(w != 0 && (w & 0x20))
		{
			scspRam[0x42D] |= 0x20;
			_scspEvalInt();
		}
		return;
	}
	// TEMP and MEMS are written by the CPUs too (ST-077-R2 p. 107, #337), and the DSP keeps its own: each entry the
	// write touches is brought from the DSP, written, and given back, so a byte or a word changes its own bits alone.
	//? A write while a program runs: here it lands between two samples' programs (the 128 steps run at once), and
	//? what the console does with one isn't measured.
	const bool dsp = this->scspEngine && off < 0xE80 && off + size > 0xC00;
	if(dsp)
		for(uint32_t o = off & ~3u; o < off + size; o += 4)
			if(o >= 0xC00 && o < 0xE80) this->_scspRefreshDsp(o);
	const uint32_t mslcBefore = (this->scspRam[0x408] >> 3) & 0x1F;
	const uint32_t monitored = this->_scspMonitoredSlot();
	_writeRegBE(scspRam.data(), off, val, size);
	// MSLC changed: the 68000's write starts the time the slot shown before is still read (#332, _scspMonitoredSlot).
	if(((this->scspRam[0x408] >> 3) & 0x1F) != mslcBefore)
	{
		this->scsp.caPrevSlot = monitored;
		this->scsp.caChangeAt = this->scsp68kCycle >= 0 ? this->_scspSoundCycle() : -SCSP_MSLC_CYCLES;
	}
	if(dsp)
		for(uint32_t o = off & ~3u; o < off + size; o += 4)
			if(o >= 0xC00 && o < 0xE80) this->_scspStoreDsp(o);
	// TIMA/TIMB/TIMC: THE TIMER'S NEXT COUNT TAKES THE WRITTEN VALUE, AS THE CONSOLE DOES (#112). The manual says
	// counting starts right after TIMA, TIMB and TIMC are written (ST-077-R2 p. 94), the request
	// coming when the count reaches FFH, (255 - TIMx) counts after it (pp. 93-94, Tables 4.33-4.37). The console
	// disagrees by one count, and it wins: sdk/tests/scsp_timers 0.1.0 (06-12-2026, US console, SAROO) timed the first
	// request after the write at 255.28-255.98 samples for TIMA 00H at TACTL 0, 127.25-128.05 for 80H, 15.37-16.06 for
	// F0H and 1.29-1.96 for FEH: (255 - TIMx) counts plus the part of a sample up to the first count, never under it.
	// So the write leaves a reload that the timer's next count loads (and requests on, if it is FFH), and the counts
	// after it go on to FFH. (A count set at the write that requests on passing FFH to 00H gives the same requests:
	// this one is chosen as the code htmlsaturn had; nothing a program reads tells them apart.) 0a389926 set the count
	// at the write, as p. 94 reads, and the disc read the native one count early (252.24-254.89 for 00H).
	// The write doesn't restart TxCTL's prescaler: at TACTL 3 the console's 16 writes, half a sample apart, put the
	// first request 120.47-127.44 samples after it for F0H and 8.32-15.87 for FEH, a whole 8-sample spread (a restart
	// would give one sample): the first count comes 1 to 2^t samples after the write, as the sample count puts it.
	// Only a write that reaches TIMx's byte sets the count: a byte written to TxCTL alone sets no TIMx (p. 94:
	// counting begins after TIMA, TIMB and TIMC are set). (Before #100 any write to the word reloaded it.)
	for(int i = 0; i < 3; i++)
	{
		const uint32_t tim = 0x419 + i * 2;
		if(off <= tim && off + size > tim) scsp.tReload[i] = scspRam[tim] & 0xFF;
	}
	// MOBUF ($407): a byte into the MIDI-OUT FIFO, which cancels the "became empty" interrupt (p. 98, Table 4.38).
	//? A byte written while the FIFO is full is dropped: the manual says nothing of it.
	if(off <= BUS_MIDI_MOBUF && off + size > BUS_MIDI_MOBUF)
	{
		if(scsp.midiOutCount < BUS_MIDI_FIFO_BYTES)
		{
			if(scsp.midiOutCount == 0) scsp.midiOutLeft = BUS_MIDI_BYTE_SAMPLES;
			scsp.midiOutCount++;
		}
		_scspClearPending(BUS_SCI_MIDI_OUT);
	}
	// DEXE ($416 bit 12): the DMA transfer starts when this bit is set to 1.
	// The range starts at 0x414 because a long there overwrites both registers.
	if(off >= 0x414 && off < 0x418)
	{
		uint32_t w = _scspWordWritten(0x416, off, val, size);
		if(w != 0 && (w & 0x1000)) _scspDma();
	}
	// MCIPD/MCIEB changed -> re-evaluate the Sound Request interrupt to the SH-2.
	if(off >= 0x42A && off < 0x42E) _scspEvalInt();
	// Tell the audio engine. Two regions matter to it and the filter is INSIDE
	// notifyWrite: the slots ($000-$3FF), to re-decode and handle KEY-ON/OFF,
	// and the DSP registers ($700-$BFF), which it used to discover by comparing 1,280 bytes per
	// block and now learns about through the edge.
	if(scspEngine) scspEngine->notifyWrite(off, size);
}

static constexpr uint32_t SCSP_EACH_SAMPLE = 0x400;   // SCIPD/MCIPD bit 10, one interrupt each sample (p. 98, Table 4.38)

// THE 68000 SEES THE CHIP AT SAMPLE GRAIN (#112). The scheduler's segment holds 2-3 samples and the headless used
// to run them all and then the sound CPU's cycles for the whole segment: a driver that polls SCIPD (Sega Rally reads
// it 129,872 times in 1,200 frames, with SCIEB 0) saw one bit 10 edge where the console gives two or three, and a
// timer's request up to a segment late. htmlsaturn measured the cost of grain 1 at +0.03 ms per frame
// (diag/bench-audio.mjs, 27-07-2026).
// The SH-2s see it at sample grain too since #201: runFrame ends their segments at every sample, so a segment here
// holds one sample at most while they run (the halted master's rest of the field holds more).
// AND ON THE 68000'S OWN CLOCK (#195). The sound CPU and the chip keep their own time: 256 of the 68000's cycles a
// sample (SCSP_M68K_CYCLES_PER_SAMPLE), so the chip's sample n falls on the 68000's cycle 256 n. Until #195 the chip
// stepped at the start of the caller's chunk, the SH-2's segment (all its samples before the 68000's cycles, and since
// #112 each sample before an even share of them), so the 68000's cycle at which a sample's edge or timer request
// reached it moved with every place the SH-2's side cut the segment. Some of those cuts are set by what the SH-2
// program does: an SCU DMA's end (#126, 4cd0c969) and the VDP1's list end (#146, 7cc3667f), bisected with two pairs of
// SDK discs that never touch the sound side; the BIOS's sound driver, running on in the 68000, took its interrupts at
// other instructions, and sound RAM differed in some frames (#195). Here the 68000 runs up to each sample's cycle and
// the chip steps there, so a cut changes nothing on the sound side: M68k::run carries an instruction's overshoot to
// its next call, and the core takes its interrupts between instructions, so the same cycles in two calls are the same
// instructions as in one (tests/scsp/sound_clock).
uint32_t SystemBus::scspRun(int32_t cycles68k, const std::function<void(int32_t)>& run68k)
{
	auto& s = this->scsp;
	uint32_t samples = 0;
	while(cycles68k > 0)
	{
		const int32_t step = std::min(cycles68k, SCSP_M68K_CYCLES_PER_SAMPLE - s.phase68k);
		const int32_t run = this->_scspCycles68kBy(s.phase68k + step) - this->_scspCycles68kBy(s.phase68k);
		if(run > 0) run68k(run);
		s.phase68k += step;
		cycles68k -= step;
		if(s.phase68k == SCSP_M68K_CYCLES_PER_SAMPLE)
		{
			s.phase68k = 0;
			this->scspTick(1);
			samples++;
			// The internal DMA's share is taken a whole sample at a time, the samples it is still running at their
			// start: a share read wherever the caller cut the time would move the 68000 with the SH-2 again.
			//? A transfer started inside a sample costs the 68000 nothing until the next one. Not measured on the
			//? console: neither the share (see _scspDma) nor when it starts.
			s.stealFrac = s.dmaRemaining > 0 ? s.dmaFrac : 0.0;
		}
	}
	return samples;
}

// The 68000's cycles in a sample's first `phase` cycles of the clock: all of them, less the internal DMA's share, the
// running count rounded down so that two calls give what one does (#195).
int32_t SystemBus::_scspCycles68kBy(int32_t phase) const
{
	if(this->scsp.stealFrac <= 0.0) return phase;
	return static_cast<int32_t>(std::floor(static_cast<double>(phase) * (1.0 - this->scsp.stealFrac)));
}

// Advances the SCSP timers by `samples` samples and fires the interrupts.
void SystemBus::scspTick(uint32_t samples)
{
	auto& s = scsp;

	// End of the internal DMA: DEXE clears itself and only then does the end IRQ come out
	// (bit 4). See the duration bound in _scspDma().
	if(s.dmaRemaining > 0)
	{
		s.dmaRemaining -= samples;
		if(s.dmaRemaining <= 0)
		{
			s.dmaRemaining = 0;
			s.dmaFrac = 0;
			scspRam[0x416] &= ~0x10;   // DEXE = bit 12 of the word = bit 4 of the high byte
			_scspSetPending(0x10);
		}
	}

	for(uint32_t n = 0; n < samples; n++)
	{
		s.sample = (s.sample + 1) & 0x7FFFFFFF;
		// MIDI-OUT: the FIFO sends a byte every BUS_MIDI_BYTE_SAMPLES; emptied, it raises bit 9 (p. 98).
		if(s.midiOutCount > 0)
		{
			s.midiOutLeft -= 1.0;
			if(s.midiOutLeft <= 0.0)
			{
				s.midiOutCount--;
				if(s.midiOutCount > 0) s.midiOutLeft += BUS_MIDI_BYTE_SAMPLES;
				else _scspSetPending(BUS_SCI_MIDI_OUT);
			}
		}
		for(int i = 0; i < 3; i++)
		{
			// TxCTL sets every how many samples it increments (0 = once
			// per sample ... 7 = once every 128). It fires on REACHING FFH, not on
			// overflowing: when all of the bits reach 1, an interrupt request
			// occurs, and that is where the formula {255 - TIMx} x count cycle comes from.
			uint32_t control = scspRam[0x418 + i * 2] & 0x7;
			if(!(s.sample & ((1 << control) - 1)))
			{
				// The count after a TIMx write loads it (scspWrite, the console's measurement, #112)
				if(s.tReload[i] >= 0) { s.tCount[i] = s.tReload[i]; s.tReload[i] = ScspState::NO_RELOAD; }
				else s.tCount[i] = (s.tCount[i] + 1) & 0xFF;
				if(s.tCount[i] == 0xFF) _scspSetPending(0x40 << i);   // Timer i
			}
		}
		// Bit 10: "one interrupt each sample" (p. 98, Table 4.38; 1 sample = 22.68 us). Every sample, not once per
		// call (#112): htmlsaturn raised it once per call on 28-07-2026, as Rally polls SCIPD and counts this bit's
		// edges and saw ~2.81 of them for each one the 68000 could tell apart when it ran a whole segment after the
		// chip. scspRun gives the 68000 the samples one at a time, so it sees one edge per sample, as the console's.
		_scspSetPending(SCSP_EACH_SAMPLE);
	}
	_scspEvalInt();
	// Generate the audio of the 32 slots for this block of samples.
	if(scspEngine) scspEngine->advance(samples);
}

// Cancels interrupt requests in SCIPD and MCIPD by themselves, as the MIDI-OUT one is when MOBUF is written.
void SystemBus::_scspClearPending(uint32_t bits)
{
	uint32_t scipd = ((static_cast<uint32_t>(scspRam[0x420]) << 8) | static_cast<uint32_t>(scspRam[0x421])) & ~bits;
	scspRam[0x420] = (scipd >> 8) & 0xFF; scspRam[0x421] = scipd & 0xFF;
	uint32_t mcipd = ((static_cast<uint32_t>(scspRam[0x42C]) << 8) | static_cast<uint32_t>(scspRam[0x42D])) & ~bits;
	scspRam[0x42C] = (mcipd >> 8) & 0xFF; scspRam[0x42D] = mcipd & 0xFF;
}

void SystemBus::_scspSetPending(uint32_t bits)
{
	uint32_t scipd = ((static_cast<uint32_t>(scspRam[0x420]) << 8) | static_cast<uint32_t>(scspRam[0x421])) | bits;
	scspRam[0x420] = (scipd >> 8) & 0xFF; scspRam[0x421] = scipd & 0xFF;
	uint32_t mcipd = ((static_cast<uint32_t>(scspRam[0x42C]) << 8) | static_cast<uint32_t>(scspRam[0x42D])) | bits;
	scspRam[0x42C] = (mcipd >> 8) & 0xFF; scspRam[0x42D] = mcipd & 0xFF;
}

// If (MCIPD & MCIEB), the SCSP interrupts the SH-2 through Sound Request (SCU bit 6).
void SystemBus::_scspEvalInt()
{
	uint32_t mcipd = (static_cast<uint32_t>(scspRam[0x42C]) << 8) | static_cast<uint32_t>(scspRam[0x42D]);
	uint32_t mcieb = (static_cast<uint32_t>(scspRam[0x42A]) << 8) | static_cast<uint32_t>(scspRam[0x42B]);
	if(mcipd & mcieb)
	{
		_scuDmaPerEvent(5);   // DMA channels armed on the SCSP request
		_scuIrq(6, 0x9, 0x46);
	}
}

// Interrupt level the SCSP requests from the sound 68k (IPL 0-7).
// From SCIPD & SCIEB, with the level encoded in SCILV0/1/2 (see Mednafen).
uint8_t SystemBus::scspLevel68k()
{
	uint32_t mask = ((static_cast<uint32_t>(scspRam[0x420]) << 8) | static_cast<uint32_t>(scspRam[0x421])) &
	               ((static_cast<uint32_t>(scspRam[0x41E]) << 8) | static_cast<uint32_t>(scspRam[0x41F]));   // SCIPD & SCIEB
	if(mask & ~0xFF) mask = (mask & 0xFF) | 0x80;
	uint32_t l0 = ((static_cast<uint32_t>(scspRam[0x424]) << 8) | static_cast<uint32_t>(scspRam[0x425])) & mask;
	uint32_t l1 = ((static_cast<uint32_t>(scspRam[0x426]) << 8) | static_cast<uint32_t>(scspRam[0x427])) & mask;
	uint32_t l2 = ((static_cast<uint32_t>(scspRam[0x428]) << 8) | static_cast<uint32_t>(scspRam[0x429])) & mask;
	uint32_t level = 0;
	if(l2) { level |= 4; l1 &= l2; l0 &= l2; }
	if(l1) { level |= 2; l0 &= l1; }
	level |= (l0 ? 1 : 0);
	return static_cast<uint8_t>(level);
}

// Video interrupts (called by the emulation loop every frame).
// VBlank-IN: level 0xF vector 0x40. VBlank-OUT: level 0xE vector 0x41.
void SystemBus::vblankIn()
{
	tvstat |= 0x0008;
	// The VDP1 looks at VBE in the line that starts here (#329). Before the DMA channels below, whose lists may write TVMR.
	this->vdp1VbeTaken = false;
	if(this->plan) this->vdp1VbeAt = this->plan->cycle + static_cast<int64_t>(VDP1_VBE_TAKEN_AT * this->cyclesPerLine);
	// An INTBACK's peripheral collection not completed by V-BLANK-IN is over (time over, ST-169-R1 p.50, #104); one
	// whose collection hasn't begun (issued after V-BLANK-OUT) still waits for the next V-BLANK-OUT.
	// An INTBACK's first batch has its time from the console (#155, #104: _intbackFirstBatch). One whose status came
	// in V-BLANK and got no continue ends at the V-BLANK-IN after V-BLANK-OUT (#104's "late" and "same": SF falls at
	// VCNT 224, no interrupt).
	//? One whose status came in the display, with no continue, at that display's V-BLANK-IN: not measured; here not.
	if(this->intbackPeriphPending && this->intbackCollecting) this->_intbackEnd();
	_scuDmaPerEvent(0);   // DMA channels armed on VBlank-IN
	_scuIrq(0, 0xF, 0x40);
	hblankTick();
}

void SystemBus::vblankOutInterrupt()
{
	this->vblankOutRaised = true;
	_scuDmaPerEvent(1);   // DMA channels armed on VBlank-OUT
	_scuIrq(1, 0xE, 0x41);
}

void SystemBus::vblankOut()
{
	tvstat &= ~0x0008;
	// A field starts: in interlace (TVMD LSMD 10B or 11B) ODD names it, the fields alternating; non-interlaced it is
	// always 1 (ST-058-R2 p. 22, "Scan Field Flag"; #70).
	//? Whether ODD changes at VBLANK-OUT or at VBLANK-IN, and which field comes first, is not measured: here at
	//? VBLANK-OUT, the field after an odd one even.
	if(this->_interlaced())
		tvstat ^= BUS_TVSTAT_ODD;
	else
		tvstat |= BUS_TVSTAT_ODD;
	if(!this->vblankOutRaised) this->vblankOutInterrupt();
	this->vblankOutRaised = false;
	// An INTBACK's peripheral collection begins at V-BLANK-OUT (ST-169-R1 p.17, p.56): the batch a continue (or the
	// INTBACK itself) asked for is given now, and the continues after it are answered at once (#104)
	if(this->intbackPeriphPending)
	{
		this->intbackCollecting = true;
		if(this->intbackAwaitVblankOut)
		{
			this->intbackAwaitVblankOut = false;
			const double latency = (this->intbackVblankOutLatency > 0) ? this->intbackVblankOutLatency
				: static_cast<double>(SMPC_LATENCY_CMD);
			this->intbackVblankOutLatency = 0;
			this->_intbackBatch(latency);
		}
	}
	// The Timer 0 line counter starts from zero every frame and is compared
	// right away, in case the game programmed T0C = 0 (Yabause's ScuSendVBlankOUT).
	scuTimer0 = 0;
	_scuTimer0Check();
	hblankTick();
}

// SCU Timer 0: level 0xC, vector 0x43. It fires when the line counter
// matches T0C (0x25FE0090) and the timer is enabled by bit 0 of T1MD
// (0x25FE0098). Ported from Yabause's ScuSendHBlankIN/ScuSendVBlankOUT/ScuSendTimer0
// (scu.c): the counter is reset at VBlank-OUT and incremented on every HBlank-IN.
//
// It was missing completely (there was neither T0C nor a counter), and it is the interrupt that
// hangs Street Fighter Alpha: the game programs T0C = 9, enables the timer
// (T1MD = 0x101), unmasks bit 3 of the IMR and registers through SYS_SETUINT the
// handler 0x60606a6, which does a single thing: set byte 0x6055e79 to 1. Its
// wait routine at 0x606062c sets that byte to 0 and spins reading it until it
// is != 0. Without Timer 0 nobody ever writes it and the game keeps spinning with the
// screen black; as a knock-on effect it does not drain the CD block and its 200 buffers fill up
// (BFUL), which is a CONSEQUENCE of the hang, not the cause.
// Returns whether timer 0 MATCHED on this line: timer 1 needs it for its
// "only on the timer 0 line" mode (see _scuTimer1Check).
//ok, 16-07-2026
bool SystemBus::_scuTimer0Check()
{
	// T1MD bit 0 (TENB): enables BOTH timers, not just 0 (this bit turns
	// the timer operation ON/OFF).
	if(!(_readRegBE(scuRegs.data(), SCU_T1MD, 4) & SCU_T1MD_ENB)) return false;
	// T0C is 10 BITS (T0C9-0: bits 31-10 do not exist in
	// the register). Without the mask, a game that
	// leaves garbage above bit 9 never matched. Yabause compares the raw u32.
	if(scuTimer0 != (_readRegBE(scuRegs.data(), SCU_T0C, 4) & SCU_T0C_MASK)) return false;
	_scuDmaPerEvent(3);   // DMA channels armed on timer 0
	_scuIrq(3, 0xC, 0x43);
	return true;
}

// SCU Timer 1: level 0xB, vector 0x44. It was declared in the scuInts table and
// NOBODY ever fired it: the same hole HBlank-IN and Timer 0 had.
//
// On receiving H-Blank-IN the
// SCU loads T1S (0x25FE0094, 9 bits) into timer 1, counts it down at ~7 MHz
// -1/4 of the system clock, i.e. ONE DOT per count- and fires the interrupt
// when the timer reaches 0. So: T1S is a DELAY IN DOTS within the line and
// timer 1 fires at most once per line. T1MD (0x25FE0098) bit 8 chooses
// on which ones:
//     0 = on ALL lines
//     1 = only on the line timer 0 matched
// Bit 0 (TENB) enables both timers.
//
// The scheduler places the dot (#110): the count reaches 0 CYCLES_PER_DOT cycles a dot after the H-Blank-IN that
// started it, an event of its own (EV_SCU_TIMER1), and the interrupt and the levels of start factor 100B come there.
// Without the system clock (a bus of a test's own) they come at that line's H-Blank-IN, as before.
//? Not measured on the console: the cycle of the SCU's own delay between the count's 0 and the interrupt reaching
//? the SH-2, taken as none.
//
// Yabause does NOT emulate it: ScuSendTimer1() exists but nobody calls it and in
// ScuSendHBlankIN there is a "FIX ME - Should handle timer 1 as well" (scu.c:3950).
//ok, 16-07-2026
// ==== chunk system_bus_14 ====
void SystemBus::_scuTimer1Check(bool matchT0)
{
	const uint32_t t1md = this->_readRegBE(this->scuRegs.data(), SCU_T1MD, 4);
	// TENB off: the timer does not run, and it stays STOPPED so that when it is turned back on it
	// loads T1S again on the next H-Blank-IN.
	if(!(t1md & SCU_T1MD_ENB)){ this->scuTimer1Stopped = true; return; }

	// TIMER 1 IS A COUNTDOWN IN DOTS, not a "fires on every line". This
	// came as a later change to the SCU's specified behavior,
	// and it is two facts:
	//   1. Timer 1 receives the contents of its set data register when both
	//      of these conditions hold: timer 1 is in the STOPPED state and HBLANK-IN
	//      occurs — i.e. the reload is NOT unconditional per line.
	//   2. When a value larger than the counts in one line is set in
	//      the set data register, timer 1 no longer fires on EACH
	//      line, with the range per resolution (320 dots: 1 to 1AAH · 352: 1 to 1C6H), and
	//      if 0 is given as the count, the value becomes
	//      512.
	// The two together give the model: if T1S fits in the line, the count reaches 0
	// within that same line and it fires on ALL lines (which is the common case and the
	// earlier behavior); if T1S is larger, the count survives the next H-Blank-IN
	// —and by (1) it is not reloaded, because the timer is not stopped—, so
	// it fires once every ceil(T1S / dots per line) lines.
	//
	// Before, we fired on ALL lines without looking at T1S. With the reset value
	// (T1S=0, which is worth 512 and does NOT fit in a 320 line) we gave the game a
	// level 0xB interrupt per line that the hardware sends at half that
	// rate: up to 131 extra IRQs per frame.
	uint32_t t1s = this->_readRegBE(this->scuRegs.data(), SCU_T1S, 4) & SCU_T1S_MASK;   // T1S is 9 bits
	if(t1s == 0) t1s = SCU_T1S_ZERO;
	if(this->scuTimer1Stopped){ this->scuTimer1Count = static_cast<int32_t>(t1s); this->scuTimer1Stopped = false; }

	// Dots of a COMPLETE line (with the retrace). HRESO (TVMD bits 2-0): the even ones
	// are the 320 family and the odd ones the 352 family; the 640/704 modes are the same
	// line time with the dot at half, so the count does not change.
	//? The EXCLUSIVE monitor modes are missing (424 dots: 1 to D3H · 426: 1 to D4H) because
	//? we do not model them: BUS_HRESO_WIDTH maps indices 6 and 7 to 640/704.
	// With the system clock the line is the one the frame latched (latchFieldTiming), so a TVMD written in the frame
	// can't put the count's 0 past the line the scheduler runs.
	const uint32_t dotsPerLine = this->plan ? this->cyclesPerLine / CYCLES_PER_DOT
		: (this->_readRegBE(this->vdp2Regs.data(), 0x00, 2) & 0x1) ? POINTS_PER_LINE_352 : POINTS_PER_LINE;
	const int32_t dotsLeft = this->scuTimer1Count;   // at this H-Blank-IN
	this->scuTimer1Count -= static_cast<int32_t>(dotsPerLine);
	// A count that reaches 0 exactly a line after its load does so AT the next H-Blank-IN, where the timer is not
	// stopped yet and is not loaded: so it fires every line only up to a line's dots less one, 1AAH in a 427-dot line
	// and 1C6H in a 455-dot one (the bulletin, item 31).
	// Before #98 the count was unsigned and wrapped below 0, so timer 1 fired only on an exact 0, never in the ten
	// test games.
	if(this->scuTimer1Count >= 0) return;   // does not reach 0 within this line

	// It reaches 0 in this line, `dotsLeft` dots after its H-Blank-IN: it stops until the next H-Blank-IN reloads
	// it. It stops ANYWAY even if the mode blocks the interrupt, because the one that counts is the timer and bit
	// 8 only decides whether that count becomes an IRQ.
	this->scuTimer1Stopped = true;
	this->scuTimer1MatchT0 = matchT0;   // the line the count ends in is this one
	if(!this->plan) { this->scuTimer1Zero(); return; }
	this->plan->scheduleIn(EV_SCU_TIMER1, this->plan->cycle + static_cast<int64_t>(dotsLeft) * CYCLES_PER_DOT);
}

// Timer 1's count reached 0 (EV_SCU_TIMER1, #110): its interrupt and the DMA levels armed on it.
//? TENB and bit 8 are read here, at the 0: what the SCU does with a count whose enable or mode a program changes
//? between the load and the 0 is not stated.
void SystemBus::scuTimer1Zero()
{
	const uint32_t t1md = this->_readRegBE(this->scuRegs.data(), SCU_T1MD, 4);
	if(!(t1md & SCU_T1MD_ENB)) return;
	if((t1md & SCU_T1MD_MD) && !this->scuTimer1MatchT0) return;   // bit8=1: only on the timer 0 line
	this->_scuDmaPerEvent(4);   // DMA channels armed on timer 1
	this->_scuIrq(4, 0xB, 0x44);
}

// HBlank-IN: level 0xD, vector 0x42. The SCU fires it at the end of EVERY video
// LINE (262 per frame on NTSC, 313 on PAL), not once per frame. It was in the
// scuInts table but NOBODY ever fired it: it was the only video interrupt
// that was missing (VBlank-IN/OUT and Sprite Draw End were already there).
//
// Games made with SGL hook it with SYS_SETUINT(0x42, handler) for
// raster effects (per-line scroll) and, along the way, their handler increments a
// counter; then the game SPINS waiting for that counter. Without the interrupt the
// counter never goes up and the game hangs with a black screen.
// Measured on Street Fighter Alpha (USA): it registers its handler 0x6010084 for
// vector 0x42 via SYS_SETUINT (the BIOS table at 0x6000300), that handler
// increments the word 0x60391ee, and its main loop at 0x6010270 spins until that
// word reaches 2. It also unmasks bit 2 of the SCU IMR on purpose
// (IMR = 0xFFFFF660), so it asks for it explicitly.
//
// There is no per-scanline scheduler: the line is DERIVED from the SH-2 cycles, same
// as the HBLANK bit of TVSTAT (see _mmioRead). It is called by scspTick -once per
// interleave chunk, which is ~1 video line- and by vblankIn/vblankOut.
// Since 27-07-2026 scspTick runs ALWAYS (the SMPC resets the 68000, not the SCSP;
// see advancePeripherals), so the HBlank no longer depends on the sound CPU
// being on.
//ok, 16-07-2026
// Connects the system master clock. With it connected, the beam position
// (line, HBLANK, HCNT/VCNT) comes from the SYSTEM clock and not from the cycle counter
// of the master CPU, which is the counter of ONE chip: it resets with it, freezes with it,
// and it dragged the video along in both situations.
void SystemBus::connectScheduler(Scheduler* plan)
{
	this->plan = plan ? plan : nullptr;
}

// SCREEN GEOMETRY, decoded from the VDP2 TVMD (180000H).
//
// It lives HERE, in the bus, and not in vdp2.js, because BOTH video chips need it and
// they have to match EXACTLY: the VDP2 rasterizes the background and the VDP1 lays its
// framebuffer on top, over the same image and pixel for pixel (drawTv in index.html).
// If the widths do not match, the sprites come out skewed diagonally.
//
// It was DUPLICATED -the same table and the same clamp, copied into vdp1.js and
// vdp2.js- and one copy does not find out when the other one changes: when paying off the
// hi-res debt on 25-07-2026, fixing only vdp2.js left the VDP1 rasterizing at half and
// the output ended up worse than before. A single source of truth.
//
// TVMD fields:
//   HRESO (bits 2-0): 320 · 352 · 640 · 704 · 320 · 352 · 640 · 704
//   VRESO (bits 5-4): 224 · 240 · 256 · "Not Allowed" (returns -1: do not touch)
//   LSMD  (bits 7-6): 11B = double-density interlace, the frame has TWICE the lines
SystemBus::TvGeometry SystemBus::tvGeometry()
{
	const auto& r = this->vdp2Regs;
	if(r.empty()) return {true, 0, 0};   // the JS returns null (falsy), C++ struct with ok=true but 0s
	uint32_t tvmd = ((static_cast<uint32_t>(r[0x00]) << 8) | r[0x01]) & 0xFFFF;
	uint32_t width = BUS_HRESO_WIDTH[tvmd & 0x7];
	int32_t height = BUS_VRESO_HEIGHT[(tvmd >> 4) & 0x3];
	// Double-density: 224 -> 448. It is the mode of Sega Touring Car and Daytona CCE
	// (704x448), which without this got half the height.
	if(((tvmd >> 6) & 0x3) == 3 && height > 0) height *= 2;
	// The exclusive monitor (HRESO 100B-111B) shows 480 lines and ignores VRESO (ST-058-R2 p. 17; #69).
	//? Its scan at 31 kHz (the lines a frame, where VBLANK falls) is not in our copy's text: the timing is left
	//? as VRESO's, only the picture's geometry is the manual's.
	if((tvmd & BUS_HRESO_MASK) >= BUS_HRESO_EXCLUSIVE) height = BUS_EXCLUSIVE_LINES;
	return { true, width, height };
}

// ★ VISIBLE LINES OF THE SCAN — what decides WHEN VBLANK-OUT FALLS.
//
// TVMD bits 5-4 (VRESO1/VRESO0): 00 = 224 lines (NTSC or PAL format TV) /
// 01 = 240 lines (NTSC or PAL format TV) / 10 = 256 lines (PAL format TV) / 11 = not
// allowed.
//
// WHY tvGeometry() CANNOT BE USED: it applies the x2 of double-density, and that x2 belongs
// to the resolution of the IMAGE (two woven fields), not to the SCAN. The scheduler
// counts FIELD lines (262 on NTSC, 313 on PAL), so the raw VRESO goes here.
//
// This used to be a CONSTANT 224 in `REGIONS` (headless.mjs / index.html) and the
// VBlank-OUT always came from `lines - 224`. With 240 visible lines the V blank lasts 22
// lines and not 38, so the VBlank-OUT would fall 16 lines LATE — and that is exactly the phase
// that decides the software's races against the retrace.
// ⚠ AND IT IS NOT JUST "fidelity for the other 490": TWO of the 10 games ask for 240 lines.
// Measured with diag/resolution.mjs: **Virtua Cop 2,160 frames at 352x240** and **SF Alpha
// 645**, both with VRESO=01. For them the VBlank-OUT moves from line 38 to 22, that is
// **16 lines earlier**. (What this comment used to say —"all 10 run at 224"— had
// been inherited from a document without measuring it, and it was false.)
// Observable impact: NONE anyway. A/B with a control run on the spot on those two
// games: `health.mjs` identical and `screen-activity.mjs` (20 samples over 4,000 frames)
// identical in image, color peak and variance. The VBlank-OUT still arrives, only now
// when it should.
//? 256 is defined only for PAL, and what the chip does with 256 on NTSC is unspecified (it would be 6
//? lines of V blank in a 262-line field). The value is passed as is: we do not invent a
//? clamp the hardware is not known to do.
//ok, 29-07-2026
uint32_t SystemBus::linesVisibleTv()
{
	const auto& r = this->vdp2Regs;
	if(r.empty()) return 224;
	uint32_t tvmd = ((static_cast<uint32_t>(r[0x00]) << 8) | r[0x01]) & 0xFFFF;
	int32_t height = BUS_VRESO_HEIGHT[(tvmd >> 4) & 0x3];
	return height > 0 ? static_cast<uint32_t>(height) : 224;   // 11B "Not Allowed": keep the default value
}

// The field and the line in SH-2 cycles (#60): the region's lines, and four cycles a dot of the line the TVMD's
// HRESO gives, 427 dots in the 320 family (HRESO even; 640 is the same line with the dot at half) and 455 in the
// 352 family (HRESO odd), as _scuTimer1Tick counts them. The line is the VDP2's, so HRESO decides it, not the
// clock CKCHG chose: the CPU and the VDP2 run on that clock alike.
//? A program with one family's HRESO and the other's clock is not measured: here the line follows HRESO.
// In NTSC interlace the fields alternate a line short (#334, FIELD_LINES_NTSC_SHORT), by TVSTAT's ODD as it stands
// when the field starts, at V-Blank-IN: the V blank after an odd field, and the display after it, are the short one.
//? Which of the two fields is the short one isn't measured. Nor is single-density interlace: taken as double
//? density's, the same TV sync. PAL interlace isn't either: 313 lines, as non-interlaced.
//? Not modelled: the exclusive monitor's lines (HRESO 1xx).
void SystemBus::latchFieldTiming()
{
	const bool family352 = !this->vdp2Regs.empty() && (this->_readRegBE(this->vdp2Regs.data(), 0x00, 2) & 0x1);
	this->cyclesPerLine = CYCLES_PER_DOT * (family352 ? POINTS_PER_LINE_352 : POINTS_PER_LINE);
	this->cyclesHblank = static_cast<uint32_t>(std::round(static_cast<double>(this->cyclesPerLine) * FRAC_ACTIVE_LINE));
	this->linesPerFrame = this->isPal() ? FIELD_LINES_PAL : FIELD_LINES_NTSC;
	if(!this->isPal() && this->_interlaced() && (this->tvstat & BUS_TVSTAT_ODD))
		this->linesPerFrame = FIELD_LINES_NTSC_SHORT;
}

bool SystemBus::_interlaced() const
{
	return !this->vdp2Regs.empty()
		&& ((this->vdp2Regs[BUS_TVMD_LOW] >> BUS_LSMD_SHIFT) & BUS_LSMD_MASK) >= BUS_LSMD_SINGLE;
}

// The system clock by region and by the last CKCHG320/CKCHG352 (smpcDotsel), ST-169-R1 p. 3, Table 1.1 (#60).
uint32_t SystemBus::clockHz() const
{
	if(this->isPal()) return this->smpcDotsel ? CLOCK_PAL_352_HZ : CLOCK_PAL_320_HZ;
	return this->smpcDotsel ? CLOCK_NTSC_352_HZ : CLOCK_NTSC_320_HZ;
}

// THE EMULATED CODE READ SOMETHING THAT CHANGES ONLY WITH TIME.
//
// A loop that polls one of those registers -the HBLANK or VBLANK bit of TVSTAT, the
// H/V counters- is NOT an idle loop, even if the CPU state stays identical
// between iterations: it will exit only when the hardware advances. The SH-2 idle
// detector looks at the CPU registers and whether it wrote memory, and by that measure a loop like this
// seems to "make no progress" -> it skips it -> the CPU stops looking exactly during the window
// in which the bit is asserted, and the loop NEVER exits.
//
// The SH-2 already had this mechanism for its internal counters (FRT/WDT/DIVU, see
// _isInternalCounter). This extends it to the bus ones, which are the ones that really get
// polled: it is how the Saturn BIOS syncs with HBLANK after CKCHG
// ("MOV.W @(0x4,R3),R0 / TST #0x4 / BT", with IMASK at 15).
//
// It is marked on BOTH CPUs because the bus does not know which one is executing. All that is
// lost is an idle-skip opportunity for the other one, which is recovered on the next
// iteration.
void SystemBus::_markReadTemp()
{
	if(this->cpuMaster) this->cpuMaster->readInternalReg = true;
	if(this->cpuSlave)  this->cpuSlave->readInternalReg = true;
}

// Starts a video line. With the scheduler it is called by the EV_HBLANK_IN event, which
// falls on the EXACT cycle of the line; without it, it is still called per chunk and we have to
// guess whether the line changed (the old path, below).
void SystemBus::hblankIn(int32_t line)
{
	// A Stunner's shot on this line (#18): gunY is the display's line, the V counter's (#139), not the scheduler's.
	if(line >= 0) this->_gunLine(this->_vCounterLine(line));
	this->_scuDmaPerEvent(2);   // DMA channels armed on HBlank-IN
	// A single IRQ even if several lines went by in one jump: the SCU does not
	// queue them (it only raises the IST bit), so N missed lines are worth to the
	// SH-2 the same as one. It is what happens on hardware if it does not get to service them.
	this->_scuIrq(2, 0xD, 0x42);
	// The Timer 0 counter advances one line per HBlank-IN (ScuSendHBlankIN), and
	// Timer 1 is loaded with T1S at that same H-Blank-IN and starts its
	// countdown. The order matters: on hardware timer 0 fires AT
	// H-Blank-IN and timer 1 T1S dots LATER, already inside the line.
	this->scuTimer0++;
	this->_scuTimer1Check(this->_scuTimer0Check());
}

void SystemBus::hblankTick()
{
	// With the master clock connected this is not used: the line is triggered by the event.
	if(this->plan) return;
	if(!this->cpuMaster) return;
	uint32_t line = static_cast<uint32_t>(std::floor(static_cast<double>(this->cpuMaster->cycles) / static_cast<double>(this->cyclesPerLine)));
	if(line == static_cast<uint32_t>(this->hblankLastLine)) return;
	this->hblankLastLine = static_cast<int32_t>(line);
	this->_gunLine(this->_vCounterLine(static_cast<int64_t>(line % this->linesPerFrame)));   // a Stunner's shot on this line (#18, #139)
	// A single IRQ even if several lines went by in one jump: the SCU does not
	// queue them (it only raises the IST bit), so N missed lines are worth to the
	// SH-2 the same as one. It is what happens on hardware if it does not get to service them.
	this->_scuIrq(2, 0xD, 0x42);
	// The Timer 0 counter advances one line per HBlank-IN (ScuSendHBlankIN), and
	// Timer 1 is loaded with T1S at that same H-Blank-IN and starts its
	// countdown. The order matters: on hardware timer 0 fires AT
	// H-Blank-IN and timer 1 T1S dots LATER, already inside the line.
	this->scuTimer0++;
	this->_scuTimer1Check(this->_scuTimer0Check());
}

// Latches the H/V counters into HCNT/VCNT. They are NOT
// live counters: on hardware they are a LATCH, and what triggers it is the
// EXLTEN bit of EXTEN -with EXLTEN=0, reading EXTEN itself; with
// EXLTEN=1, an external signal (light gun) we do not emulate-. Yabause (vdp2.c
// case 0x002) and Mednafen (md_vdp2.c:725-730 -> LatchHV) do exactly this: a
// game that reads VCNT without going through EXTEN sees a stale value, same as on the HW.
//
// As in hblankTick() and in the HBLANK bit of TVSTAT, the position is DERIVED from the
// SH-2 cycles: there is no per-scanline scheduler.
//   - VCNT: the line within the field, counted from the display's first (_vCounterLine, #139). Mednafen md_vdp2.c:362
//     (LatchHV -> GetNLVCounter(), which returns VCounter untouched outside
//     double-density interlace) and Yabause (VCNT = yabsys.LineCount).
//
//     ⚠ AN EARLY VERSION OF THIS BIT TABLE WAS WRONG, AND THIS CASE IS THE CORRECTED ONE.
//     The early version gave, for "Normal Hi-Res (Non-Interlace, Single-Density
//     Interlace)": VCT9=V8, VCT8=V7 ... VCT1=V0 and VCT0=Invalid, i.e. the line
//     SHIFTED ONE BIT like HCNT. A later correction (1996) to the V-counter
//     bit description replaces it with
//     VCT9=V9, VCT8=V8 ... VCT0=V0: the line STRAIGHT, unshifted.
//     Returning the raw line -which is what we do- is CORRECT according to the
//     correction. Written down so nobody "fixes" it against the old table:
//     the correction is later (1996) and explicitly replaces that row.
//
//     The DOUBLE-DENSITY row is NOT changed by the correction, and that one IS shifted:
//     VCT9~VCT1 = V8~V0 and VCT0 = field (0 odd, 1 even). See _vcntOfLine().
//   - HCNT: it IS SHIFTED ONE BIT. In normal resolution
//     HCT9~HCT1 carry H8~H0 and HCT0 is invalid data, i.e. register = dot << 1.
//     Mednafen copies the <<1 (md_vdp2.c:365-367). Yabause does not even implement it (it leaves a
//     commented-out "HCNT = ?" and the register always at 0). Which count the dot is: _hCounterOfDot (#273).
//ok, 16-07-2026
void SystemBus::_latchHv()
{
	// The line's dots by the TVMD's family (HRESO's bit 0), as latchFieldTiming sizes the line (#273: before, 427 in
	// both families)
	const bool family352 = !this->vdp2Regs.empty() && (this->_readRegBE(this->vdp2Regs.data(), 0x00, 2) & 0x1);
	const double dots = static_cast<double>(family352 ? POINTS_PER_LINE_352 : POINTS_PER_LINE);
	// With the master clock, the beam position comes from IT: it is the real position of the
	// system and not that of one chip. Without it, the old path (cpuMaster.cycles).
	if(this->plan)
	{
		this->vcntLatch = this->_vcntOfLine(this->_vCounterLine(this->plan->currentLine()));
		this->hcntLatch = this->_hCounterOfDot(static_cast<uint32_t>(std::floor(this->plan->fractionOfLine() * dots)));
		return;
	}
	if(!this->cpuMaster) return;
	uint32_t c = static_cast<uint32_t>(this->cpuMaster->cycles);
	uint32_t cyclesPerFrame = this->cyclesPerLine * this->linesPerFrame;
	this->vcntLatch = this->_vcntOfLine(this->_vCounterLine(static_cast<int64_t>(std::floor(static_cast<double>(c % cyclesPerFrame) / static_cast<double>(this->cyclesPerLine)))));
	double fracLine = static_cast<double>(c % this->cyclesPerLine) / static_cast<double>(this->cyclesPerLine);
	this->hcntLatch = this->_hCounterOfDot(static_cast<uint32_t>(std::floor(fracLine * dots)));
}

// WHAT THE H COUNTER HOLDS AT A DOT OF THE NATIVE'S LINE (#273). The native's line starts where the V counter steps
// (the scheduler's line event, V-Blank-IN's on the blank's first line), and `dot` counts from there.
// The console: cheviman/saturn-fullset#773's case c773 (14-12-2026) latched the counters from a level-2 DMA list in
// the V blank and read VCNT 226 with HCNT 870 on one disc and 872 on the other: counts 435 and 436, past the 427 dots a
// line has in 320 mode. So the counter is not the line's dots counted from the V counter's step, as the native had
// it (870 was out of its reach: it read at most 852).
// The layout is Mednafen's (src/ss/vdp2.cpp, HTimings and LatchHV; mednafen-git master, read 21-12-2026), which
// gives that reading a place: the counter is the screen's horizontal coordinate (a window's H coordinate is the H
// counter value on the screen, ST-058-R2 p. 369), 0 at the display's first dot; it counts on through the right
// border, and at the H-sync, where the V counter steps, it holds HCOUNT_SYNC_AT plus what its 9 bits lack of the
// line (HCOUNT_TOP less the line's dots), so it reads 0x1FF on the dot before the display's first, and 0 there. In
// 320 mode the H-sync's first dot reads 0x1B0 (HCNT 864): the console's 870 and 872 are its dots 3 and 4, the
// latch 12 to 19 cycles past the V counter's step. srg320's captures (docs/srg320-captures.md) put V-Blank-IN
// about 35 dots after the H-blank's start; this layout puts the step 27 dots after the right border's start (0x140).
//? Not measured on our console: the jump's place and size (the console gave one reading inside its range), the
//? 352 family's (Mednafen's 0x177 and 0x39 are taken), and the hi-res and exclusive modes' bits (ST-058-R2 Table
//? 2.3), which keep the family's dot shifted one bit, as before.
//? The console latched there 2 lines and 3 or 4 dots past V-Blank-IN, the native about 315 cycles past it: what
//? fills the console's 3,100 cycles more before SGL's list starts is #301.
//? The native's TVSTAT HBLANK bit (the line's last fifth) and H-Blank-IN's interrupt (the line's start) are not on
//? this layout, where the blank runs from the right border's start to the display's: #302.
uint16_t SystemBus::_hCounterOfDot(uint32_t dot)
{
	const bool family352 = !this->vdp2Regs.empty() && (this->_readRegBE(this->vdp2Regs.data(), 0x00, 2) & 0x1);
	const uint32_t dots = family352 ? POINTS_PER_LINE_352 : POINTS_PER_LINE;
	const uint32_t syncAt = family352 ? HCOUNT_SYNC_AT_352 : HCOUNT_SYNC_AT;
	dot %= dots;
	// From the step to the display's first dot, the top of the counter's range; from there on, the screen's dots from 0
	const uint32_t count = (dot < dots - syncAt) ? syncAt + dot + (HCOUNT_TOP - dots) : dot - (dots - syncAt);
	return static_cast<uint16_t>((count << 1) & 0x3FF);
}

// THE V COUNTER COUNTS FROM THE DISPLAY'S FIRST LINE (#139). VCNT is the line on the TV screen: a window's vertical
// coordinate is the V counter value seen on screen (ST-058-R2 p. 369), and windows count from the display's first
// line, so that line reads 0 and the V blank's first reads the display's line count (224, 240 or 256 by VRESO). The
// scheduler counts the field from VBlank-IN (bootFrame: the frame starts there, VBlank-OUT comes `linesVisible`
// lines before its end), so its line `line` is the counter's line + linesVisible, modulo the field.
// Before, VCNT was the scheduler's line as it is: the display's first line read 39 and the blank's first 0
// (measured with a disc on 30-11-2026, #139), and Janus's wait for line 0 at VBlank-OUT held the master for the whole
// display. The Stunner's latch (_gunLine) already put the display's own line in VCNT.
//? The blank's lines after its first read on from it (225 ... 262 on NTSC at 224 lines): what the console reads
//? there is not measured (a disc reading VCNT every line of a field would say), nor whether VBlank-OUT comes on
//? line 0 or on the line before it (libyaul's comments name #511). Here it comes with line 0.
uint32_t SystemBus::_vCounterLine(int64_t line)
{
	const int64_t lines = (this->plan && this->plan->lines > 0) ? this->plan->lines : static_cast<int64_t>(this->linesPerFrame);
	const int64_t visible = (this->plan && this->plan->linesVisible > 0) ? this->plan->linesVisible
		: static_cast<int64_t>(this->linesVisibleTv());
	if(lines <= 0) return 0;
	int64_t v = (line + visible) % lines;
	if(v < 0) v += lines;
	return static_cast<uint32_t>(v);
}

// Builds the VCNT value from the line number, following the VCNT bit layout
// with the 1996 correction (see above).
//
//   Normal / Hi-Res, non-interlaced or SINGLE-density interlaced (LSMD 0, 1 or 2):
//       VCT9~VCT0 = V9~V0        -> the line straight (this is what the correction FIXES)
//   Normal / Hi-Res, DOUBLE-density interlaced (LSMD=3):
//       VCT9~VCT1 = V8~V0, VCT0 = field (0 = odd fields, 1 = even fields)
//
// Without this, in double-density we returned the line unshifted: a game that syncs
// by raster there saw HALF the value the hardware gives it. It is used by the two
// 704x448 games we have (Sega Touring Car and Daytona CCE, which run with LSMD=3).
//ok, 28-07-2026
// ==== chunk system_bus_15 ====
uint16_t SystemBus::_vcntOfLine(uint32_t line)
{
	// LSMD = TVMD bits 7-6. It is read from the raw bank and not from vdp2.js
	// because the bus has to answer the register even if the rasterizer has not
	// run yet in this frame.
	uint32_t lsmd = (this->_readRegBE(this->vdp2Regs.data(), 0x00, 2) >> 6) & 0x3;
	if(lsmd != 3) return line & 0x3FF;
	//? THE FIELD BIT COMES FROM TVSTAT's ODD, which is the other face of the same datum:
	//? ODD is 0 while an even field is being scanned and 1 while an odd
	//? field is being scanned, and VCT0 is defined the other way around (0 = odd, 1 = even), so
	//? one is the negation of the other and the two registers cannot contradict each other.
	//? What is NOT modeled is that field ALTERNATING: the video timing always runs
	//? progressive (ODD fixed at 1) and what alternates the field is the RENDER
	//? (vdp2._field / vdp2Field in index.html), which is another clock. As long as the field
	//? lives in the painting path and not in the timing one, VCT0 stays fixed at 0.
	//? If it is ever needed, the piece goes in the timing —not here— and these two
	//? registers follow it on their own.
	return ((((line & 0x1FF) << 1) | ((this->tvstat & 0x0002) ? 0 : 1)) & 0x3FF);
}

// 64 KB page table (2048 pages cover the space up to 0x07FFFFFF).
// Each RAM entry: {buf, mask, ro} and byte(a) = buf[a & mask]. null = MMIO.
// Turns the chain of decoding ifs into a single array lookup.
void SystemBus::_buildPages()
{
	this->pages.clear();
	this->pages.resize(0x800);
	for (auto& p : this->pages) {
		p.buf = nullptr;
		p.mask = 0;
		p.ro = false;
		p.backup = false;
		p.cram = false;
	}
	auto set = [this](uint32_t since, uint32_t until, uint8_t* buf, uint32_t mask, bool ro) {
		for(uint32_t p = (static_cast<uint32_t>(since) >> 16); p <= ((until - 1) >> 16); p++)
			// All the fields in the literal -including backup/cram, which are turned on later
			// conditionally- so the entries have ONE stable hidden class. If they
			// were added later, the array would become polymorphic and the e.cram/e.backup reads of
			// EVERY CPU write would turn polymorphic (V8 does not monomorphize them).
			this->pages[p] = { buf, mask, ro, false, false };
	};
	set(0x00000000, 0x00080000, this->bootRom.data(),  0x7FFFF, true);   // Boot ROM (RO)
	set(0x00180000, 0x00200000, this->backupRam.data(), 0xFFFF, false);  // Backup RAM
	set(0x00200000, 0x00300000, this->wramLow.data(),  0xFFFFF, false);  // WRAM Low
	// Sound RAM. Read-only while it is watched (#328): the write goes past the fast path, to _watchedWrite.
	// Empty while its accesses are traced (#353): they go to _mmioRead and _mmioWrite.
	if(!this->soundTrace) set(0x05A00000, 0x05B00000, this->soundRam.data(), 0x7FFFF, this->ringWatch != nullptr || this->writeRecord != nullptr);
	const bool recorded = this->writeRecord != nullptr;   // #321: their writes go to _watchedWrite
	set(0x05C00000, 0x05C80000, this->vdp1Vram.data(), 0x7FFFF, recorded);  // VDP1 VRAM
	set(0x05C80000, 0x05D00000, this->vdp1Fb.data(),   0x3FFFF, false);  // VDP1 framebuffer
	set(0x05E00000, 0x05E80000, this->vdp2Vram.data(), 0x7FFFF, recorded || this->beamOn);  // VDP2 VRAM (#359)
	set(0x05F00000, 0x05F80000, this->cram.data(),     0xFFF,   recorded || this->beamOn);  // Color RAM (#359)
	set(0x06000000, 0x08000000, this->wramHigh.data(), 0xFFFFF, false);  // WRAM High (1MB mirror)

	// Mark the Backup RAM pages: their writes set backupDirty so
	// the orchestrator persists the backup memory in IndexedDB.
	for(uint32_t p = (0x00180000 >> 16); p < (0x00200000 >> 16); p++)
		if(this->pages[p].buf) this->pages[p].backup = true;

	// Mark the Color RAM pages: in CRMD=0 (RGB555 1024) the HW MIRRORS every
	// write to the upper 2KB (bank 0->4, 1->5, ...). Mednafen ss.c MEMW_BODY.
	for(uint32_t p = (0x05F00000 >> 16); p < (0x05F80000 >> 16); p++)
		if(this->pages[p].buf) this->pages[p].cram = true;

	// Cartridge: its ranges are installed over the A-bus (CS0 = 0x02000000, CS1 =
	// 0x04000000). Whatever is plain RAM goes in here (fast path); open bus,
	// the ID register and the tail of the backup cart are resolved by cart.readMmio() from
	// _mmioRead. The `backup` mark makes its writes set backupDirty, same
	// as the internal backup. See the "HOW TO HOOK IT UP" section at the bottom of cart.js.
	if(this->cart)
	{
		auto cartPages = this->cart->pages();
		for(const auto& r : cartPages)
		{
			set(r.start, r.end, r.buf, r.mask, r.ro);
			if(r.backup)
				for(uint32_t p = (r.start >> 16); p <= ((r.end - 1) >> 16); p++)
					if(this->pages[p].buf) this->pages[p].backup = true;
		}
	}

	// The base's pointer is the one the SH-2's fetch reads (Sh2::_fetchSlow): left null, every fetch that
	// reaches the bus went through readWord, and its page shortcut never engaged (#79). The vector was just
	// rebuilt, so its storage may have moved: the pointer is set again on every build.
	this->Bus::pages = this->pages.data();

	// The table was rebuilt: the SH-2s have cached the page they are fetching
	// instructions from (SH2._fetchSlow) and that buffer may have changed. Without this,
	// inserting or removing a cartridge would leave the CPU reading the old map.
	if(this->cpuMaster) this->cpuMaster->invalidateFetch();
	if(this->cpuSlave) this->cpuSlave->invalidateFetch();

	this->_buildWaits();
}

// ---------- What an SH-2 waits on each area (#23) ----------
// An access costs its instruction's state (SH2_CYCLES, the SH7604 tables) and the cycles the bus holds the CPU
// past it, which the manuals don't give whole: the console does (sdk/tests/bus_timing on a US Model 2 with SAROO
// 0.9, 27-11-2026; the figures and the model in docs/decisions.md). Each area's row, in hundredths of a cycle, by
// byte, word and longword:
//	read	the console's cycles a read, its state included, the master alone
//	write	what the CPU pays for a write with the bus free: the console's write followed by 15 NOPs, calibrated so
//		that the native, measuring as the console did, gives the console's figure (the kernel's N run pays its
//		first cache misses, which move a one-access kernel's figure by up to 0.13; docs/decisions.md). Low work
//		RAM's was the console's 1.93 until the data cache (#22) moved its kernel's first misses: the native
//		measured 1.81 with it, and with a cached access's contention (#75) 2.05 gives 1.91 and 2.06 or 2.07
//		1.97 (a tick is 0.03 here; 2.07 gave 1.94 before #75)
//	hold	how long the bus stays busy from a write's start, the SH-2's write buffer as Sh2::_busWaitAdd has it.
//		SDRAM: the console's figure of 8 writes in a row plus the loop frame's 4 states over them (0.50), the
//		refresh's share still in it (_buildWaits takes it out; #125). Elsewhere: fitted so that 8 writes in a
//		row cost the console's figure with the buffer held to the write's end, the refresh inside (the two
//		kernels simulated, docs/decisions.md)
//	fetch	an instruction fetch with the cache off, its state included: the NOPs kernel's 55.12 cycles an
//		iteration less its 12 states, over its 11 fetches
//	fill	a cache miss's line fill past its state, instruction or data: the sweep's 9.15 a load less its state
//		and the cycle its access costs the fetch three instructions on (#75): 7.13 measures 9.15. Low work RAM's
//		and the two VRAMs' are #189's, below
//? Byte and word writes take the longword's spaced figure: only the longword was spaced. Colour RAM's byte takes
//? the word's. A register's other sizes take the one measured, and its writes nothing. Not measured, so charged
//? nothing: backup RAM, the A-bus's CS0 and CS1 but for the 4 MB RAM cartridge (CART_RAM_4M_WAITS), the SCSP's
//? registers, fetches with the cache off outside high work RAM, the SCU's DMA.
// The line fills outside high work RAM (#189) are a measuring disc's memory page (US Model 2, a SAROO in the slot as the
// 4 MB RAM cartridge, 21-12-2026): loads one after another over lines the cache doesn't hold, 128 turns of 16, less the
// empty loop's cycles. Byte, word and longword loads meet a line every 16, 8 and 4, so each size gives the fill: the
// figure less a hit's 1.5 there (its state and #75's half cycle), by the loads a line:
//	low work RAM	5.1, 8.7, 15.7		57.6, 57.6, 56.8. A line on the bus takes 55.6 in srg320's capture of another
//						console (docs/srg320-captures.md), so the figure is the machine's
//	VDP1 VRAM	12.7, 23.9, 46.2	179.2, 179.2, 178.8
//	VDP2 VRAM	11.7, 21.7, 41.9	163.2, 161.6, 161.6, the display off
// The page's other rows, high work RAM's, the writes and the cache-through reads, are the ones the table already gave.
// tests/sh2/memory_costs.cpp runs the page's loops and holds the native to all of them.
//? The other areas' fills are not measured and charge nothing: the frame buffer, colour RAM, sound RAM, the BIOS ROM,
//? the CD block. Those measured outside high work RAM, the cartridge's too, are 2 to 6 cycles under four longword reads
//? of the area.
//? A fill from VDP2 VRAM with the display on waits for no timing of the bank's (slotWait): not measured.
// The A-bus's CS2 (SCU User's Manual Figure 1.3, p. 4: the CD block's registers and data port) is the drive disc's
// probe (saturn-fullset #715's cd_read 0.2.0, US Model 2 with the SAROO, 21-12-2026, #268): 4,096 word reads of HIRQ
// (0x25890008) with every interrupt masked took 11,600 FRT counts at phi/8 against the loop's 3,081 with a cached
// WRAM-H word, 16.64 cycles a read past the loop's. The row is the native's figure that gives the probe those 16.64:
// the cached read it replaces is the WRAM-H control's 8.33 less its 7.32 here, so 17.65, its state included.
//? The console's own control in that probe gave 7.09 cycles past the loop for the cache-through WRAM-H word against
//? bus_timing's 8.33 row (the native's 7.32): the cached read's share differs by 0.23 cycles between the two kernels.
//? CS2's long read is two of the A-bus's 16-bit cycles (_cdRegister's comment), and its byte one: not measured on the
//? console, so both take the word's, as a register's other sizes do. srg320's captures (#186, another console under
//? its program's A-bus settings) give a register word read 15.5 MCLK and a data port long 25.6-26.6. CS2's writes are
//? posted there (3.5 MCLK on the C-bus, the A-bus's writes 7.0-7.3 apart): not measured on ours, charged nothing.
//? The console ran with the SAROO, whose FPGA answers CS2 in the CD block's place: a real block's read is not measured
//? on ours (a CD-R run of the probe, #186).
//? The A-bus's wait settings are the program's (ASR0 and ASR1, #228): the figure is under those the BIOS leaves,
//? which the drive disc doesn't change.
// VDP2 VRAM's row is the display-off figure: with the display on, the VDP2 adds what it holds the access for (#76,
// SystemBus::slotWait).
struct WaitArea
{
	uint32_t since, until;
	uint16_t read[3], write[3], hold[3];
	uint16_t fetch, fill;
};

static const WaitArea WAIT_AREAS[] = {
	//	since		until		read b, w, l		write b, w, l		hold b, w, l		fetch	fill
	{ SDRAM_SINCE, SDRAM_UNTIL, { 829, 833, 830 },	{ 209, 209, 209 },	{ 410, 411, 410 },	492,	713 },	// high work RAM
	{ 0x00200000, 0x00300000, { 836, 838, 1550 },	{ 205, 205, 205 },	{ 730, 734, 1461 },	0,	5700 },	// low work RAM
	{ 0x05C00000, 0x05C80000, { 4621, 4627, 4621 },	{ 206, 206, 206 },	{ 1112, 1112, 1220 },	0,	17900 },	// VDP1 VRAM
	{ 0x05C80000, 0x05D00000, { 4622, 4619, 4619 },	{ 206, 206, 206 },	{ 1113, 1112, 1212 },	0,	0 },	// VDP1 frame buffer
	{ 0x05E00000, 0x05E80000, { 4093, 4090, 4097 },	{ 209, 209, 209 },	{ 537, 537, 607 },	0,	16200 },	// VDP2 VRAM, display off
	{ 0x05F00000, 0x05F80000, { 4064, 4064, 4069 },	{ 203, 203, 203 },	{ 531, 531, 800 },	0,	0 },	// colour RAM
	{ 0x05A00000, 0x05B00000, { 4948, 4936, 4943 },	{ 1524, 1524, 1524 },	{ 1901, 1902, 3430 },	0,	0 },	// sound RAM
	{ 0x00000000, 0x00080000, { 935, 932, 1750 },	{ 100, 100, 100 },	{ 0, 0, 0 },		0,	0 },	// BIOS ROM
	{ 0x00100000, 0x00110000, { 932, 932, 932 },	{ 100, 100, 100 },	{ 0, 0, 0 },		0,	0 },	// SMPC
	{ 0x05FE0000, 0x05FF0000, { 827, 827, 827 },	{ 100, 100, 100 },	{ 0, 0, 0 },		0,	0 },	// SCU registers
	{ 0x05D00000, 0x05D10000, { 2958, 2958, 2958 },	{ 100, 100, 100 },	{ 0, 0, 0 },		0,	0 },	// VDP1 registers
	{ 0x05F80000, 0x05F90000, { 4059, 4059, 4059 },	{ 100, 100, 100 },	{ 0, 0, 0 },		0,	0 },	// VDP2 registers
	{ 0x05800000, 0x05900000, { 1765, 1765, 1765 },	{ 100, 100, 100 },	{ 0, 0, 0 },		0,	0 },	// A-bus CS2, the CD block
};

// The 4 MB RAM cartridge in the slot (#189), the same disc's page. A read past the cache costs 27.5, 27.4 and 27.5; a
// write in a row 8.0, 8.0 and 16.2 through the cache and 16.1 past it, which are the holds less the four cycles of the
// loop's end the bus works through (a quarter of a cycle a write); a load through the cache 8.1, 14.7 and 27.9, a fill
// of 105.6 by each of the three.
// These are the SAROO's: its FPGA answers CS0 from its own SDRAM and holds the A-bus's WAIT until it has. It is what
// `--cart ram-4m`, and a disc whose serial asks for 4 MB, put in the slot, and not an option beside it: it is the one 4 MB
// cartridge measured, the accesses cost next to nothing before it, which no cartridge's do, and a run that left the
// option out would be wrong without saying so (a program with its data there drew its frame in 18 ms on the native and in
// 24 on the console). When Sega's is measured it gets a name of its own beside this one.
//? Sega's 4 MB cartridge may answer sooner: we have none. The 1 MB one (the SAROO serves that too) and the Action
//? Replay's 4 MB are not measured and charge nothing still.
//? Measured in address order. The SAROO keeps the 8-byte line it read last, so a read that jumps may cost more.
//? The write with the bus free was not measured: low work RAM's, as every buffered write here is within 0.04 of it.
//? The A-bus's wait settings are the program's (ASR0, #228): the figures are under Janus's, 33301FF0H.
static const WaitArea CART_RAM_4M_WAITS =
	{ 0x02400000, 0x02800000, { 2750, 2750, 2750 },	{ 205, 205, 205 },	{ 825, 825, 1640 },	0,	10560 };

// The figures include the access's own state, which SH2_CYCLES already charges: a row's table entry is past it.
#define STATE_HUNDREDTHS	100
// SDRAM's holds above are the console's back-to-back writes, so the refresh was running in them: six cycles (7.5.7,
// figure 7.25, p. 174, with the BIOS's MCR H'0078) of every 216 (its RTCSR H'0088, CLK/4, and RTCOR H'36). The bus
// takes the refresh by itself on an SDRAM write (Sh2::_refreshed, #125), so each of those holds keeps the rest: 3.99
// and 4.00, the SDRAM write's four cycles (figure 7.18: Tr, Tc, Trwl, Tap).
#define CONSOLE_REFRESH_EVERY_CYCLES	216
#define CONSOLE_REFRESH_TAKES_CYCLES	6

void SystemBus::_buildWaits()
{
	this->waitTable.assign(0x800, BusWaits{ { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, 0, 0 });
	const auto charge = [this](const WaitArea& a)
	{
		BusWaits w;
		w.sdram = a.since == SDRAM_SINCE;
		for(int i = 0; i < 3; i++)
		{
			w.read[i] = static_cast<uint16_t>(a.read[i] - STATE_HUNDREDTHS);
			w.write[i] = static_cast<uint16_t>(a.write[i] - STATE_HUNDREDTHS);
			w.hold[i] = w.sdram ? static_cast<uint16_t>((a.hold[i] * (CONSOLE_REFRESH_EVERY_CYCLES - CONSOLE_REFRESH_TAKES_CYCLES)
				+ CONSOLE_REFRESH_EVERY_CYCLES / 2) / CONSOLE_REFRESH_EVERY_CYCLES) : a.hold[i];
		}
		w.fetch = a.fetch ? static_cast<uint16_t>(a.fetch - STATE_HUNDREDTHS) : 0;
		w.fill = a.fill;
		for(uint32_t p = (a.since >> 16); p <= ((a.until - 1) >> 16); p++)
			this->waitTable[p] = w;
	};
	for(const WaitArea& a : WAIT_AREAS) charge(a);
	// The slot's: putCartridge builds the pages again, and this table with them.
	if(this->cart && (this->cart->type == Cartridge::RAM_4M || this->cart->type == Cartridge::RAM_4M_SAROO))
		charge(CART_RAM_4M_WAITS);
	for(uint32_t p = (VDP2_VRAM_SINCE >> 16); p <= ((VDP2_VRAM_UNTIL - 1) >> 16); p++)
		this->waitTable[p].slots = true;
	// The board's (#313): each access catches it up, and one the data port can't serve waits for it.
	if(this->cdBoard)
		for(uint32_t p = (SCU_CS2_FIRST >> 16); p <= ((SCU_CS2_END - 1) >> 16); p++)
			this->waitTable[p].slots = this->waitTable[p].board = true;
	this->Bus::waits = this->waitTable.data();
}

// ---------- The CPU's access to VDP2 VRAM with the display on (#76) ----------
// ST-058-R2 section 3.3 (p. 31): while the screen is displayed the VDP2 reads VRAM in a cycle of eight timings (four
// in hi-res and exclusive monitor), and the cycle pattern registers give each timing of each bank its access; "Read/
// Write Access by the CPU" (pp. 35-36): during the display interval the VDP2 only permits a CPU read/write access
// at the chosen timing, so the CPU stalls on a read; a write is not held while it fits in the VDP2's buffer. Outside
// the display interval (the blankings, the display off) the access goes at once. The timings the VDP2 obeys are
// Vdp2::_readPatternsCycle's (#25): a bank not split takes its first register, a bank a rotation screen takes gives
// the CPU nothing. The macros are at the top of this file.
//
// The console (sdk/tests/bus_timing, US Model 2, 27-11-2026): Janus's text screen leaves no bank a CPU timing (the
// disc's registers: CYCA0-CYCB0 all 0xF, CYCB1 0xFFF7 0xFFF3, NBG3's reads in T3 and T7), and a read with the display
// on costs 238.75 cycles in B0 and 105.87 in B1 against 40.97 off: the access waits for a blanking. The two figures
// differ by where the beam is as each of the kernel's N and 2N runs starts and ends (the figure is the difference of
// the two runs, each under two fields long), not by the bank: both have no CPU timing. The writes measured -8.07 and
// 5.62: the first a run whose N part waited for the V blank with the buffer full and whose 2N part ran inside it, the
// second both parts inside a V blank. This model, with its fitted window and write buffer (the macros at the top), gives
// the four (237.5, -8.3, 106.0, 5.61 on the native); the display-off figure charged before #76 gave 41.0 for both
// reads.

void SystemBus::connectVdp2(Vdp2* v)
{
	this->vdp2 = v;
	this->vdp2CpuSeen = UINT32_MAX;
}

// The CPU's timings of each bank, decoded again when a register write moved them.
void SystemBus::_vdp2CpuMasks()
{
	if(this->vdp2CpuSeen == this->vdp2CpuGen) return;
	const Vdp2::PatternsCycle pc = this->vdp2->_readPatternsCycle();
	for(int b = 0; b < VDP2_BANKS; b++)
	{
		uint8_t mask = 0;
		for(int k = 0; k < pc.timings; k++)
			if(pc.cmd[b][k] == VDP2_CPU_ACCESS_CMD) mask |= static_cast<uint8_t>(1u << k);
		this->vdp2CpuTimings[b] = mask;
	}
	this->vdp2TimingsPerCycle = static_cast<uint32_t>(pc.timings);
	this->vdp2CpuSeen = this->vdp2CpuGen;
}

// How long the bank keeps the CPU out from `when` (hundredths of a cycle, on the system clock): nothing in the V blank
// (the lines before VBlank-OUT) or with the display off; in a displayed line, until the next of its CPU timings, or
// until the CPU's window at the line's end (VDP2_CPU_HBLANK_WINDOW) when it has none.
uint32_t SystemBus::_vdp2VramOpen(uint32_t bank, int64_t when)
{
	if(!(this->_readRegBE(this->vdp2Regs.data(), VDP2_CPU_REG_TVMD, 2) & VDP2_CPU_TVMD_DISP)) return 0;
	const int64_t frame = this->plan->cyclesPerFrame * 100;
	const int64_t lines = this->plan->lines;
	if(frame <= 0 || lines <= 0) return 0;
	const int64_t perLine = frame / lines;
	int64_t pos = (when - this->plan->frameStart * 100) % frame;
	if(pos < 0) pos += frame;
	const int64_t line = pos / perLine;
	const int64_t within = pos - line * perLine;
	if(line < lines - static_cast<int64_t>(this->linesVisibleTv())) return 0;
	const int64_t activeEnd = perLine - VDP2_CPU_HBLANK_WINDOW * 100;
	if(within >= activeEnd) return 0;

	this->_vdp2CpuMasks();
	const uint8_t cpu = this->vdp2CpuTimings[bank];
	if(cpu && this->vdp2TimingsPerCycle)
	{
		const int64_t len = VDP2_TIMING_CYCLES * 100;
		// The timing the request arrives in, if it is the CPU's, takes it at once ("approves access only in that
		// timing", p. 35): a bank with every timing the CPU's adds nothing. Otherwise the next of its timings.
		//? Whether a request late in a CPU timing still gets it is not known.
		int64_t k = within / len;
		if(cpu & (1u << (k % this->vdp2TimingsPerCycle))) return 0;
		for(uint32_t n = 1; n < this->vdp2TimingsPerCycle; n++)
		{
			k++;
			if(cpu & (1u << (k % this->vdp2TimingsPerCycle)))
				return static_cast<uint32_t>(std::min(k * len, activeEnd) - within);
		}
	}
	return static_cast<uint32_t>(activeEnd - within);
}

// What a bank whose cycle pattern gives the CPU every timing costs past the display-off figures with the display on
// (#306): the console's 43.14 a longword read and 7.15 a longword write (US Model 2, SAROO, 21-12-2026,
// sdk/tests/bus_timing 0.2.1, VDP2_VRAM_CPU_RL and _WL) less its 40.97 and 5.57 with the display off, in hundredths.
// The manual has such a bank let the CPU in at once (ST-058-R2 pp. 35-36).
//? What the extra time is isn't known: the figures are the access's, averaged over the kernel's run across lines and
//? blanks, so they are charged wherever the beam is. Bytes and words aren't measured: a read takes the longword's,
//? as the display-off reads of the three sizes are alike, and a write half a longword's, one VRAM word of its two.
namespace
{
	constexpr uint32_t VDP2_ALL_CPU_READ_HUNDREDTHS = 4314 - 4097;
	constexpr uint32_t VDP2_ALL_CPU_WRITE_HUNDREDTHS = 715 - 557;
}

bool SystemBus::_vdp2BankAllCpu(uint32_t bank)
{
	if(!(this->_readRegBE(this->vdp2Regs.data(), VDP2_CPU_REG_TVMD, 2) & VDP2_CPU_TVMD_DISP)) return false;
	this->_vdp2CpuMasks();
	const uint32_t all = (1u << this->vdp2TimingsPerCycle) - 1;
	return this->vdp2TimingsPerCycle != 0 && (this->vdp2CpuTimings[bank] & all) == all;
}

// The data port: its A-bus address, and its register among the CD block's (CR's window).
bool SystemBus::_cdDataPort(uint32_t address)
{
	const uint32_t area = address & 0x07FFFFFF;
	if(area >= CD_DTR_AT && area < CD_DTR_END) return true;
	return area >= CD_REGS_AT && area < CD_REGS_END && SystemBus::_cdDecodes(area) && SystemBus::_cdRegister(area) == CD_REG_DTR;
}

// Whether a transfer's words may go through the board's data port. An indirect table's entries are read when reached,
// so any of them may.
bool SystemBus::_scuDmaOnPort(const ScuDmaRun& r) const
{
	return this->cdBoard && ((r.mode & SCU_DXMD_MOD) || SystemBus::_cdDataPort(r.srcStart) || SystemBus::_cdDataPort(r.dst));
}

// The transfer's next step against the board's data port (#313): the board runs to the step's own cycle, r.at, and a
// FIFO that can't serve it (empty for a read, full for a write) holds the transfer until DREQ1's unit that serves it,
// as AWAIT holds the A-bus cycle: r.at moves to that unit's cycle. `now` is how far the engine is being brought: a unit
// ending past it leaves the step waiting at `now`, and false. With nothing on its way the step goes at once, as a
// CPU's access does (CdBoard::awaitFifo).
//? Whether the SCU gives the A-bus or the engine up while AWAIT is low isn't known: read here as one A-bus cycle that
//? AWAIT lengthens, so the engine keeps both. The CPUs aren't held for it: item 08's hold of the CPUs off a DMA's buses
//? isn't modelled. With nothing on its way an empty FIFO gives 0 to the engine as to a CPU; not measured.
bool SystemBus::_scuDmaBoardStep(ScuDmaRun& r, int64_t now)
{
	const bool read = SystemBus::_cdDataPort(r.src), write = SystemBus::_cdDataPort(r.dst);
	if((!read && !write) || this->smpcCdHeld) return true;
	// The engine reads its source a long word whatever is left (_scuDmaStep); what it writes is what is left.
	const size_t written = (std::min(r.cnt - r.done, SCU_LONG) + 1) / 2;
	const int64_t start = this->plan->cycle;
	for(const bool writes : { false, true })
	{
		if(!(writes ? write : read)) continue;
		const int64_t served = this->cdBoard->access(static_cast<uint64_t>(std::max<int64_t>(0, r.at - start)),
			this->clockHz(), true, writes, writes ? written : SCU_LONG / 2, static_cast<uint64_t>(std::max<int64_t>(0, now - start)));
		if(this->cdBoard->takeFlagWrites()) this->_cdUpdateIrq();
		if(served == CdBoard::PENDING)
		{
			r.at = std::max(r.at, now);
			return false;
		}
		if(served >= 0) r.at = std::max(r.at, start + served);
	}
	return true;
}

// Bus::slotWait for the CD block's board (#313): the board runs to the access's own cycle, and a data port access the
// FIFO can't serve holds the SH-2 until DREQ1's unit brings the word, or makes room for it, as AWAIT holds the A-bus
// (#308). The board's HIRQ writes on the way raise the interrupt then.
// An SH-2's accesses come here, its own and its DMAC's (Sh2::_dmaTransfer); the SCU's DMA has its own way in
// (_scuDmaBoardStep).
//? The SCU DSP's DMA reads and writes the port with the board where the last segment or access left it, and waits no
//? time.
uint32_t SystemBus::_cdBoardWait(uint32_t area, uint32_t size, bool write, int64_t when)
{
	if(!this->cdBoard || this->smpcCdHeld) return 0;
	const bool registers = area >= CD_REGS_AT && area < CD_REGS_END && SystemBus::_cdDecodes(area);
	const bool dataPort = SystemBus::_cdDataPort(area);
	if(!dataPort && !registers) return 0;
	// The access's cycle into the segment running: the board stands at the segment's start, or past it.
	const int64_t start = (this->plan ? this->plan->cycle : 0) * 100;
	const uint64_t offset = static_cast<uint64_t>(std::max<int64_t>(0, when - start)) / 100;
	const int64_t served = this->cdBoard->access(offset, this->clockHz(), dataPort, write, size == 4 ? 2 : 1);
	if(this->cdBoard->takeFlagWrites()) this->_cdUpdateIrq();
	if(served < 0) return 0;
	return static_cast<uint32_t>(std::max<int64_t>(0, served * 100 - (when - start)));
}

// Bus::slotWait for VDP2 VRAM: what the VDP2 holds the access for past its display-off figure. A read comes after the
// writes still in the buffer and then waits for the bank (_vdp2VramOpen); a write goes into the buffer, holding the
// CPU only while the buffer is full, and each of its words reaches VRAM when the bank lets it, one hold after the
// word before (the row's hold, a word's share of a longword's).
//? Not modelled: the SCU's DMA and the VDP1 meeting these accesses; a byte write as a word's.
uint32_t SystemBus::slotWait(uint32_t addr, uint32_t size, bool write, int64_t when)
{
	const uint32_t area = addr & 0x07FFFFFF;
	if(area >= SCU_CS2_FIRST && area < SCU_CS2_END) return this->_cdBoardWait(area, size, write, when);
	if(!this->plan || !this->vdp2 || this->vdp2Regs.empty()) return 0;
	const uint32_t ramctl = this->_readRegBE(this->vdp2Regs.data(), VDP2_CPU_REG_RAMCTL, 2);
	uint32_t bank = (addr & VDP2_VRAM_OFFSET_MASK) >> VDP2_VRAM_BANK_SHIFT;
	if(bank == VDP2_BANK_A1 && !(ramctl & VDP2_CPU_RAMCTL_VRAMD)) bank = VDP2_BANK_A0;
	if(bank == VDP2_BANK_B1 && !(ramctl & VDP2_CPU_RAMCTL_VRBMD)) bank = VDP2_BANK_B0;

	// The words written to VRAM by now leave the buffer.
	auto& done = this->vdp2WriteDone;
	size_t gone = 0;
	while(gone < done.size() && done[gone] <= when) gone++;
	done.erase(done.begin(), done.begin() + static_cast<std::ptrdiff_t>(gone));

	if(!write)
	{
		const int64_t start = std::max(when, this->vdp2WriteLast);
		const uint32_t all = this->_vdp2BankAllCpu(bank) ? VDP2_ALL_CPU_READ_HUNDREDTHS : 0;
		return static_cast<uint32_t>(start - when) + this->_vdp2VramOpen(bank, start) + all;
	}
	const uint32_t words = (size == 4) ? VDP2_LONG_WORDS : 1;
	int64_t start = when;
	while(!done.empty() && done.size() + words > VDP2_WRITE_BUFFER_WORDS)
	{
		start = std::max(start, done.front());
		done.erase(done.begin());
	}
	const BusWaits& e = this->waitTable[(addr & 0x07FFFFFF) >> 16];
	const int64_t perWord = e.hold[size >> 1] / words
		+ (this->_vdp2BankAllCpu(bank) ? VDP2_ALL_CPU_WRITE_HUNDREDTHS / VDP2_LONG_WORDS : 0);
	int64_t t = std::max(start, this->vdp2WriteLast);
	for(uint32_t n = 0; n < words; n++)
	{
		t += this->_vdp2VramOpen(bank, t) + perWord;
		done.push_back(t);
	}
	this->vdp2WriteLast = t;
	return static_cast<uint32_t>(start - when);
}

// Puts a cartridge in the A-bus slot (a Cartridge instance, or null to
// remove it) and rebuilds the page table. index.html calls it when mounting the disc,
// based on the product number in the header (see Cartridge.typeForSerial).
//ok, 16-07-2026
void SystemBus::putCartridge(Cartridge* cart)
{
	this->cart = cart;
	this->netlinkDue = -1;
	// The Action Replay's flash times its program cycle (#295): the machine's cycle as the access sees it, and the
	// cycles of a second at the clock in force.
	if(cart) cart->clock = [this]() { return At29c010aTime{ this->plan ? this->plan->cycleAlive() : 0, this->clockHz() }; };
	this->_buildPages();
}

// --- Reads (big-endian) ---
uint8_t SystemBus::readByte(uint32_t addr)
{
	uint32_t a = addr & 0x07FFFFFF;
	auto& e = this->pages[a >> 16];
	if(e.buf) return e.buf[a & e.mask];
	return this->_mmioRead(a, 1) & 0xFF;
}

uint16_t SystemBus::readWord(uint32_t addr)
{
	uint32_t a = addr & 0x07FFFFFF;
	auto& e = this->pages[a >> 16];
	if(e.buf) { uint8_t* b = e.buf; uint32_t m = e.mask; return ((b[a & m] << 8) | b[(a + 1) & m]) & 0xFFFF; }
	return this->_mmioRead(a, 2) & 0xFFFF;
}

uint32_t SystemBus::readLong(uint32_t addr)
{
	uint32_t a = addr & 0x07FFFFFF;
	auto& e = this->pages[a >> 16];
	if(e.buf) { uint8_t* b = e.buf; uint32_t m = e.mask; return ((static_cast<uint32_t>(b[a & m]) << 24) | (static_cast<uint32_t>(b[(a + 1) & m]) << 16) | (static_cast<uint32_t>(b[(a + 2) & m]) << 8) | b[(a + 3) & m]); }
	return this->_mmioRead(a, 4);
}

// --- Writes (big-endian) ---
// The address libjanus's DBGIO_DEV_MEDNAFEN_DEBUG device (kernel/dbgio/devices/mednafen-debug.c, WRITE_ADDRESS)
// writes its text to, a byte at a time: CS0(0x00100001), 0x22100001 cache-through. The bus takes 27 bits, so the
// cached 0x02100001 is the same address; the SH-2's cache is write-through (Sh2::writeByte), so both reach here.
// Only the device's own access is taken, a byte at the odd address: a word or longword over it is not text.
//? Mednafen's side was not found: mednafen-git master (src/ss/scu.inc ABusRW_DB, cart.cpp, cart/*.cpp, read
//? 28-11-2026) sends every CS0 write to the cartridge's handlers, and 0x021xxxxx has none in any cart type: the
//? default DummyWrite drops it, with a dev-build SS_DBG warning at most. What prints the text is not known
//? (another build or a fork), so the file's format is ours: the bytes, raw (docs/decisions.md, #62).
static constexpr uint32_t MEDNAFEN_DEBUG_ADDR = 0x02100001;

void SystemBus::watchRing(RingWatch* watch)
{
	this->ringWatch = watch;
	if(watch) watch->restart();
	this->_buildPages();
}

void SystemBus::recordWrites(WriteRecord* record)
{
	this->writeRecord = record;
	if(record) record->restart();
	this->_buildPages();
}

// Who makes the bus's write now: the SCU DMA's level, or a CPU's instruction.
void SystemBus::_writerNow(uint8_t& level, uint32_t& pc, uint32_t& ret) const
{
	level = 0;
	pc = 0;
	ret = 0;
	if(this->initiator == Initiator::SCU_DMA)
	{
		level = static_cast<uint8_t>(this->scuDmaRuns.front().level);
		if(this->writeRecord)
		{
			pc = this->writeRecord->dmaStarter[level];
			ret = this->writeRecord->dmaStarterReturn[level];
		}
	}
	else if(this->initiator == Initiator::MASTER || this->initiator == Initiator::SLAVE)
	{
		const Sh2& cpu = this->initiator == Initiator::MASTER ? *this->cpuMaster : *this->cpuSlave;
		// Inside the instruction the PC is past it already: the last of the ring of PCs is its own (a delay slot's is
		// its branch's). The ring is kept with Sh2::tracing, which chevoz_headless and a debugging session set.
		pc = cpu.tracing ? static_cast<uint32_t>(cpu.histPc[(cpu.histIdx - 1) & 15]) : cpu.pc;
		ret = static_cast<uint32_t>(cpu.pr);
	}
}

// A write to a read-only page while sound RAM is watched (#328) or the memories' writes are recorded (#321): those
// memories' is made here, as the fast path makes it, and told. The ROMs' is dropped, as without either.
void SystemBus::_watchedWrite(uint32_t a, uint32_t value, int size)
{
	WriteRecord::Memory memory;
	if(a >= 0x05A00000 && a < 0x05B00000) memory = WriteRecord::SOUND_RAM;
	else if(!this->writeRecord) return;
	else if(a >= 0x05C00000 && a < 0x05C80000) memory = WriteRecord::VDP1_VRAM;
	else if(a >= 0x05E00000 && a < 0x05E80000) memory = WriteRecord::VDP2_VRAM;
	else if(a >= 0x05F00000 && a < 0x05F80000) memory = WriteRecord::CRAM;
	else return;
	// Sound RAM's by itself: its pages are empty while its accesses are traced (#353).
	const bool sound = memory == WriteRecord::SOUND_RAM;
	const Page& e = this->pages[a >> 16];
	uint8_t* const mem = sound ? this->soundRam.data() : e.buf;
	const uint32_t mask = sound ? 0x7FFFF : e.mask;
	RingWatch::Writer by;
	by.who = this->initiator;
	this->_writerNow(by.level, by.pc, by.ret);
	for(int i = 0; i < size; i++)
	{
		const uint32_t o = (a + i) & mask;
		const uint8_t byte = (value >> (8 * (size - 1 - i))) & 0xFF;
		mem[o] = byte;
		const bool mirrored = e.cram && this->cramMirror;
		if(mirrored) mem[o ^ 0x800] = byte;
		if(this->writeRecord)
		{
			this->writeRecord->wrote(memory, o, by);
			if(mirrored) this->writeRecord->wrote(memory, o ^ 0x800, by);
		}
	}
	if(memory != WriteRecord::SOUND_RAM || !this->ringWatch) return;
	if(by.who == Initiator::NONE) this->ringWatch->forget(a, size);
	else this->ringWatch->wrote(a, size, by);
}

void SystemBus::_beamPages()
{
	const bool ro = this->beamOn || this->writeRecord != nullptr;
	for(uint32_t p = 0x05E00000 >> 16; p < (0x05E80000 >> 16); p++) this->pages[p].ro = ro;
	for(uint32_t p = 0x05F00000 >> 16; p < (0x05F80000 >> 16); p++) this->pages[p].ro = ro;
}

void SystemBus::beamClear()
{
	this->beamLog.clear();
	this->beamStop();
}

void SystemBus::beamStop()
{
	if(!this->beamOn) return;
	this->beamOn = false;
	this->_beamPages();
}

// #359. Display line `line` is read with the memory as it is at its HBlank-IN, the point its registers are taken at
// (#339): what is written from then on is the next line's. The SCU DMA's writes are owed until something brings the
// DMA to the clock (#126), so it is brought there first, when a transfer queued can write the VDP2: one that can't
// stays where it was, so that keeping the log moves no other transfer's writes (Daytona's frames 2021 and 2027
// changed with the engine brought up on every line).
//? ST-058-R2 gives the VRAM cycles of a line's accesses (the cycle patterns), not which dot of the raster each column's
//? read falls on, nor that of the tables: the whole line takes the memory at one point. Not measured on a console.
void SystemBus::beamLineBegins(int32_t line, int64_t now)
{
	if(line < 0) return;
	for(const ScuDmaRun& r : this->scuDmaRuns)
		if((r.mode & SCU_DXMD_MOD) || (r.dst >= SCU_VDP2_FIRST && r.dst < SCU_VDP2_END))   // indirect: any entry may
		{
			this->scuDmaCatchUp(now);
			break;
		}
	if(line == 0)
	{
		this->beamLog.clear();
		this->beamOn = true;
		this->_beamPages();
	}
	this->beamLine = static_cast<uint16_t>(line + 1);
}

void SystemBus::beamSwap(BeamWrite& w)
{
	uint8_t* b = (w.at & BEAM_CRAM) ? this->cram.data() : this->vdp2Vram.data();
	const uint32_t o = w.at & ~BEAM_CRAM;
	const uint16_t now = static_cast<uint16_t>((b[o] << 8) | b[o + 1]);
	b[o] = static_cast<uint8_t>(w.value >> 8);
	b[o + 1] = static_cast<uint8_t>(w.value);
	w.value = now;
}

// The words of [addr, addr + size) take their present value on every line: what the debugger writes is seen in the
// whole frame, as before the log. The colour RAM's mirror goes with it.
void SystemBus::beamForget(uint32_t addr, uint32_t size)
{
	const uint32_t a = addr & 0x07FFFFFF;
	uint32_t space;
	const uint8_t* b;
	uint32_t mask;
	if(a >= 0x05E00000 && a < 0x05E80000) { space = 0; b = this->vdp2Vram.data(); mask = 0x7FFFF; }
	else if(a >= 0x05F00000 && a < 0x05F80000) { space = BEAM_CRAM; b = this->cram.data(); mask = 0xFFF; }
	else return;
	for(uint32_t i = 0; i < size; i++)
	{
		const uint32_t o = (a + i) & mask & ~1u;
		for(BeamWrite& w : this->beamLog)
		{
			const bool mirror = space == BEAM_CRAM && this->cramMirror && w.at == (space | (o ^ 0x800));
			if(w.at == (space | o) || mirror)
			{
				const uint32_t at = w.at & ~BEAM_CRAM;
				w.value = static_cast<uint16_t>((b[at] << 8) | b[at + 1]);
			}
		}
	}
}

// A write to VDP2 VRAM or colour RAM while the log is on: made as the fast path makes it, and each word it changes
// kept with what it held. false: not one of those memories.
bool SystemBus::_beamWrite(uint32_t a, uint32_t value, int size)
{
	const bool isVram = a >= 0x05E00000 && a < 0x05E80000;
	const bool isCram = a >= 0x05F00000 && a < 0x05F80000;
	if(!isVram && !isCram) return false;
	uint8_t* const b = isVram ? this->vdp2Vram.data() : this->cram.data();
	const uint32_t mask = isVram ? 0x7FFFF : 0xFFF;
	const uint32_t space = isVram ? 0 : BEAM_CRAM;
	const int copies = isCram && this->cramMirror ? 2 : 1;
	// The words touched, before the write: a byte or a word is in one, a longword in two.
	const int words = size == 4 ? 2 : 1;
	uint32_t at[4];
	uint16_t before[4];
	int n = 0;
	for(int c = 0; c < copies; c++)
		for(int i = 0; i < words; i++)
		{
			at[n] = (((a + 2 * i) & mask) ^ (c ? 0x800u : 0u)) & ~1u;
			before[n] = static_cast<uint16_t>((b[at[n]] << 8) | b[at[n] + 1]);
			n++;
		}
	for(int i = 0; i < size; i++)
	{
		const uint32_t o = (a + i) & mask;
		const uint8_t byte = static_cast<uint8_t>(value >> (8 * (size - 1 - i)));
		b[o] = byte;
		if(copies == 2) b[o ^ 0x800] = byte;
	}
	for(int k = 0; k < n; k++)
		if(before[k] != static_cast<uint16_t>((b[at[k]] << 8) | b[at[k] + 1]) && this->beamLog.size() < BEAM_MAX)
			this->beamLog.push_back({ space | at[k], before[k], this->beamLine });
	if(this->writeRecord) this->_watchedWrite(a, value, size);   // #321: it writes the same bytes and tells who
	return true;
}

void SystemBus::writeByte(uint32_t addr, uint8_t value)
{
	uint32_t a = addr & 0x07FFFFFF;
	auto& e = this->pages[a >> 16];
	// A read-only page (the ROM cart's, all of CS0) drops the write; the debug port still sees it (#62).
	if(e.buf) { if(!e.ro) { uint32_t o = a & e.mask; e.buf[o] = value & 0xFF; if(e.cram && this->cramMirror) e.buf[o ^ 0x800] = value & 0xFF; if(e.backup) this->backupDirty = true; } else if(a == MEDNAFEN_DEBUG_ADDR && this->mednafenDebugOut) this->mednafenDebugOut(value); else if(!this->beamOn || !this->_beamWrite(a, value, 1)) { if(alertHook) this->_romWrite(a, 1); if(this->ringWatch || this->writeRecord) this->_watchedWrite(a, value, 1); } return; }
	// The debug port (#62): seen, and the write goes on to the A-bus as it did without the option.
	if(a == MEDNAFEN_DEBUG_ADDR && this->mednafenDebugOut) this->mednafenDebugOut(value);
	this->_mmioWrite(a, value & 0xFF, 1);
}

void SystemBus::writeWord(uint32_t addr, uint16_t value)
{
	uint32_t a = addr & 0x07FFFFFF;
	auto& e = this->pages[a >> 16];
	if(e.buf) { if(!e.ro) { uint8_t* b = e.buf; uint32_t m = e.mask; uint32_t o = a & m; uint32_t o1 = (a + 1) & m; b[o] = (value >> 8) & 0xFF; b[o1] = value & 0xFF; if(e.cram && this->cramMirror) { b[o ^ 0x800] = (value >> 8) & 0xFF; b[o1 ^ 0x800] = value & 0xFF; } if(e.backup) this->backupDirty = true; } else if(!this->beamOn || !this->_beamWrite(a, value, 2)) { if(alertHook) this->_romWrite(a, 2); if(this->ringWatch || this->writeRecord) this->_watchedWrite(a, value, 2); } return; }
	this->_mmioWrite(a, value & 0xFFFF, 2);
}

void SystemBus::writeLong(uint32_t addr, uint32_t value)
{
	uint32_t a = addr & 0x07FFFFFF;
	auto& e = this->pages[a >> 16];
	if(e.buf) { if(!e.ro) { uint8_t* b = e.buf; uint32_t m = e.mask; uint32_t o = a & m; uint32_t o1 = (a + 1) & m; uint32_t o2 = (a + 2) & m; uint32_t o3 = (a + 3) & m; b[o] = (value >> 24) & 0xFF; b[o1] = (value >> 16) & 0xFF; b[o2] = (value >> 8) & 0xFF; b[o3] = value & 0xFF; if(e.cram && this->cramMirror) { b[o ^ 0x800] = (value >> 24) & 0xFF; b[o1 ^ 0x800] = (value >> 16) & 0xFF; b[o2 ^ 0x800] = (value >> 8) & 0xFF; b[o3 ^ 0x800] = value & 0xFF; } if(e.backup) this->backupDirty = true; } else if(!this->beamOn || !this->_beamWrite(a, value, 4)) { if(alertHook) this->_romWrite(a, 4); if(this->ringWatch || this->writeRecord) this->_watchedWrite(a, value, 4); } return; }
	this->_mmioWrite(a, value, 4);
}

// ---------- MMIO: chip registers (stubs with logging) ----------
// --events (#29): the access goes to the chip first, then the line is printed, so a read shows
// what the chip answered. The PC and cycles are the master's whoever made the access (the slave,
// the SCU DMA): the master is the one compared against htmlsaturn.
uint32_t SystemBus::_mmioRead(uint32_t a, int size)
{
	if(this->soundTrace && a >= 0x05A00000 && a < 0x05B00000)
	{
		uint32_t s = 0;
		for(int i = 0; i < size; i++) s = (s << 8) | this->soundRam[(a + i) & 0x7FFFF];
		this->_traceSoundAccess('r', a, size, s);
		return s;
	}
	const uint32_t v = this->_mmioReadDevice(a, size);
	if(this->traceEvents) this->_traceMmio('r', a, size, v);
	return v;
}

void SystemBus::_mmioWrite(uint32_t a, uint32_t value, int size)
{
	if(this->soundTrace && a >= 0x05A00000 && a < 0x05B00000)
	{
		this->_watchedWrite(a, value, size);   // the bytes, and who to the ring's watch and the write record
		this->_traceSoundAccess('w', a, size, value);
		return;
	}
	this->_mmioWriteDevice(a, value, size);
	if(alertHook) this->_alertRegisterWrite(a, size);
	if(this->traceEvents) this->_traceMmio('w', a, size, value);
}

void SystemBus::_traceMmio(char kind, uint32_t a, int size, uint32_t value)
{
	char line[96];
	std::snprintf(line, sizeof line, "ev %c%d a=%08x v=%08x m=%08x mc=%lld", kind, size, a, value,
		this->cpuMaster ? this->cpuMaster->pc : 0u, this->cpuMaster ? static_cast<long long>(this->cpuMaster->cycles) : 0LL);
	std::cout << line << '\n';
}

void SystemBus::traceSoundRam(bool on)
{
	if(on == this->soundTrace) return;
	this->soundTrace = on;
	this->_buildPages();
}

// A line of --events-sound (#353): mc is the master's cycles, as in the other lines, the clock the two sides are set
// side by side on; c the cycles of whoever made the access, each on its own counter (the SH-2's, the 68000's). The
// 68000 runs after the SH-2s' segment, so its lines carry the mc of the segment's end, a sample's length at most.
void SystemBus::_traceSound(char kind, const char* who, uint32_t a, int size, uint32_t value, uint32_t pc, int64_t cycle)
{
	if(!this->traceEvents) return;
	const uint32_t at = a & 0x7FFFF;
	if(at > this->traceSoundLast || at + size - 1 < this->traceSoundFirst) return;
	char line[128];
	std::snprintf(line, sizeof line, "ev s%c%d a=%08x v=%0*x by=%s pc=%08x c=%lld mc=%lld", kind, size, a, size * 2,
		size < 4 ? value & ((1u << (8 * size)) - 1) : value, who, pc, static_cast<long long>(cycle),
		this->cpuMaster ? static_cast<long long>(this->cpuMaster->cycles) : 0LL);
	std::cout << line << '\n';
}

void SystemBus::_traceSoundAccess(char kind, uint32_t a, int size, uint32_t value)
{
	const char* who = "none";   // nobody in the machine: the debugger
	const Sh2* cpu = nullptr;
	switch(this->initiator)
	{
		case Initiator::MASTER: who = "master"; cpu = this->cpuMaster; break;
		case Initiator::SLAVE: who = "slave"; cpu = this->cpuSlave; break;
		case Initiator::SCU_DMA: who = "scu-dma"; break;
		case Initiator::SCU_DSP: who = "scu-dsp"; break;
		default: break;
	}
	uint8_t level;
	uint32_t pc = 0, ret = 0;
	if(cpu) this->_writerNow(level, pc, ret);
	this->_traceSound(kind, who, a, size, value, pc, cpu ? cpu->cycles : 0);
}

void SystemBus::traceSound68k(uint32_t at, uint32_t value, int size, uint32_t pc, int64_t cycle)
{
	this->_traceSound('w', "68k", 0x05A00000 + at, size, value, pc, cycle);
}

// A read of the VDP2's registers, a word at a time (#141): a long word is the two words it covers and a byte is its
// word's half, so a read-only register answers with the bus's status whatever the access's size. Before, only a word
// read of TVSTAT, HCNT or VCNT did: a byte or a long word read the bank, where a program's write to them stayed.
//? The B-bus is 16 bits (SCU manual, Figure 1.3, p. 4) and the VDP2's registers are 16-bit registers, so the SCU is
//? taken to make a long word as two word reads and a byte as its word's read: a byte read of TVSTAT clears EXLTFG and
//? EXSYFG and a long word read of TVMD latches the counters as EXTEN's read does. Not measured on the console.
uint32_t SystemBus::_vdp2RegRead(uint32_t off, int size)
{
	if(size == 4) return (this->_vdp2RegWord(off) << 16) | this->_vdp2RegWord((off + 2) & 0x1FF);
	const uint32_t w = this->_vdp2RegWord(off & ~1u);
	if(size == 1) return (off & 1) ? (w & 0xFF) : (w >> 8);
	return w;
}

uint32_t SystemBus::_vdp2RegWord(uint32_t off)
{
	// EXTEN (180002H): with EXLTEN=0 the HV counter latch is triggered by
	// READING this same register. The EXLTEN bit:
	// 0 = latches when the external signal enable register is read / 1 =
	// latches through the external signal. We do not emulate the external signal
	// (light gun), so with EXLTEN=1 nothing is latched, which is correct.
	// Yabause vdp2.c case 0x002 and Mednafen md_vdp2.c:725-730 do the same.
	if(off == VDP2_EXTEN)
	{
		uint32_t exten = this->_readRegBE(this->vdp2Regs.data(), VDP2_EXTEN, 2);
		if(!(exten & 0x0200))
		{
			this->_latchHv();
			//? EXLTFG (TVSTAT bit 9) on this path: Yabause sets it (case
			//? 0x002: TVSTAT |= 0x200) and Mednafen does NOT (it only sets it on the latch
			//? by external signal, md_vdp2.c:617). On hardware the bit shows
			//? whether the HV counter value was latched through external signals,
			//? which proves Mednafen right, but since we do not
			//? emulate external signals that bit would NEVER be set and a game
			//? that waits for it would hang. We follow Yabause: setting it cannot
			//? hang anyone, not setting it can.
			this->tvstat |= 0x0200;
		}
		return exten;
	}
	// TVSTAT: bit0 = PAL, bit1 = ODD, bit3 = VBLANK (set by vblankIn/vblankOut),
	// bit2 = HBLANK. We do not emulate scanline by scanline, so HBLANK is
	// DERIVED from the position within the line, based on the SH-2 cycles.
	// It is really needed: after CKCHG320 the BIOS syncs with
	// HBLANK by polling this bit ("MOV.W @(0x4,R3),R0 / TST #0x4 / BT") and if it
	// is never asserted it stays spinning forever.
	if(off == VDP2_TVSTAT)
	{
		// TVSTAT changes ONLY with time (HBLANK/VBLANK/ODD): whoever polls it
		// is not in an idle loop even if it looks like it. See _markReadTemp.
		this->_markReadTemp();
		uint32_t v = this->tvstat & ~0x0004;
		// The fraction of the line comes from the SYSTEM clock if it is connected (see
		// connectScheduler); if not, from the CPU counter, as before.
		double fr = this->plan ? this->plan->fractionOfLine()
			: (this->cpuMaster ? (static_cast<double>(this->cpuMaster->cycles % this->cyclesPerLine)) / static_cast<double>(this->cyclesPerLine) : -1.0);
		if(fr >= 0.0 && fr >= (static_cast<double>(this->cyclesHblank) / static_cast<double>(this->cyclesPerLine)))
			v |= 0x0004;
		// VBLANK IS ONLY VALID WITH THE DISPLAY ON, and with DISP=0 it ALWAYS reads 1.
		// The VBLANK flag that the status register
		// for the screen, TVSTAT:180004H, reports counts
		// only while DISP in the TV mode register
		// for the screen, TVMD:180000H, is set to 1; with
		// DISP cleared to 0, VBLANK stays pinned at
		// 1.
		// It makes sense on the real hardware: with the display off there is no active scan,
		// so the chip is permanently in vertical retrace.
		// We derived VBLANK from the clock ALWAYS, meaning that with the
		// display off -which is what every game does while it
		// reconfigures the screen or loads- we made it blink when the
		// hardware holds it fixed at 1. A game that waits for "VBLANK==1" to touch
		// the VRAM with the screen off waited up to one extra frame per iteration.
		if(!(this->_readRegBE(this->vdp2Regs.data(), 0x00, 2) & 0x8000)) v |= 0x0008;
		// EXLTFG (bit 9) and EXSYFG (bit 8) are cleared ON READING the status
		// register: both clear to 0 when the screen status register
		// is read out. Yabause vdp2.c case 0x004 does
		// TVSTAT &= 0xFCFF; Mednafen md_vdp2.c:737 lowers HVIsExLatched on read.
		// The value returned is the one from BEFORE clearing.
		this->tvstat &= ~0x0300;
		return v;
	}
	// HCNT (180008H) and VCNT (18000AH): latched H/V counters, read-only
	// (16-bit read-exclusive registers). They are refreshed by
	// _latchHv() from the EXTEN read. They used to fall into the _readRegBE
	// below and ALWAYS returned 0: any "while(VCNT != N)" -raster
	// sync, per-scanline effects, RNG seed- hung forever.
	if(off == VDP2_HCNT) return this->hcntLatch;
	if(off == VDP2_VCNT) return this->vcntLatch;
	return this->_readRegBE(this->vdp2Regs.data(), off, 2);
}

// The read-only registers' bytes in the bank hold VDP2_READ_ONLY_HELD after any write (#141): TVSTAT is status, HCNT
// and VCNT the latched counters, VER the chip's version, all answered by _vdp2RegWord from the bus's own state, so what
// a program wrote there is lost, as on the chip, and the register dump (--dump, vdp2-regs.bin) never shows it. The
// bank holds a fixed value and not the status of the moment: status changes with time, so two equal discs that dump
// at different points of a frame would differ there (#141's //?), and a hash of the registers (#95) takes the same rule.
//? VER: the console's version number is not measured; a read gives 0 (it gave what a program wrote).
void SystemBus::_vdp2KeepReadOnly()
{
	auto& r = this->vdp2Regs;
	r[VDP2_TVSTAT] = r[VDP2_TVSTAT + 1] = VDP2_READ_ONLY_HELD;
	r[VDP2_HCNT] = r[VDP2_HCNT + 1] = VDP2_READ_ONLY_HELD;
	r[VDP2_VCNT] = r[VDP2_VCNT + 1] = VDP2_READ_ONLY_HELD;
	r[VDP2_VRSIZE + 1] = static_cast<uint8_t>((r[VDP2_VRSIZE + 1] & ~VRSIZE_VER) | (VDP2_READ_ONLY_HELD & VRSIZE_VER));
}

uint32_t SystemBus::_mmioReadDevice(uint32_t a, int size)
{
	// SMPC (0x00100000 - 0x0017FFFF): byte-wide registers at odd addresses.
	if(a >= 0x00100000 && a < 0x00180000)
	{
		uint32_t off = a & 0x7F;
		// PDR1/PDR2: the read re-evaluates the port bus (pad direct mode).
		if(off == 0x75 || off == 0x77) return this->_readPdr(off == 0x77 ? 1 : 0);
		// SF: only bit 0 is the flag (ST-169-R1, 2.2, p. 13); bits 7-1 read COMREG's last command's. Measured on the
		// console with sdk/tests/clock_change (#153, 04-12-2026): 0E right after CKCHG352's NMI (SF clear), 19 right
		// after NMIREQ's (18H, SF still set), 02 after Janus's SSHON at start-up, 00 after MSHON.
		//? Only even codes were read: the bit 0 of an odd one (SSHOFF 03H, CKCHG320 0FH...) is taken to be the flag's
		//? too, as Janus polls SF's bit 0 after SSHOFF and a console where it read COMREG's would never see it clear.
		if(off == SMPC_SF_AT) return (this->smpc[SMPC_SF_AT] & SMPC_SF_BUSY) | (this->smpc[SMPC_COMREG_AT] & ~SMPC_SF_BUSY);
		return this->smpc[off];
	}

	// VDP2 registers (0x05F80000 - 0x05FBFFFF): a word at a time (_vdp2RegRead).
	if(a >= 0x05F80000 && a < 0x05FC0000)
		return this->_vdp2RegRead(a & 0x1FF, size);

	// VDP1 registers (0x05D00000 - 0x05D7FFFF). COPR is where the drawing in progress stands at this cycle (#146).
	if(a >= 0x05D00000 && a < 0x05D80000)
	{
		if(this->vdp1 && this->plan && (a & 0x1F) < VDP1_COPR + 2 && (a & 0x1F) + size > VDP1_COPR) this->vdp1->walkTo(this->plan->cycleAlive());
		return this->_readRegBE(this->vdp1Regs.data(), a & 0x1F, size);
	}

	// SCU registers (0x05FE0000 - 0x05FEFFFF).
	if(a >= 0x05FE0000 && a < 0x05FF0000)
	{
		uint32_t offScu = a & 0xFF;
		// SCU DSP: the Program Control Port (0x80) and the Data RAM Data Port (0x8C)
		// are answered by the DSP, not by the register RAM. The BIOS reads 0x80 in a loop
		// waiting for the EX bit to go off when the microprogram ends.
		if(this->scuDsp && size == 4 && (offScu == 0x80 || offScu == 0x8C))
		{
			this->_scuDspCatchUp();
			return this->scuDsp->readRegister(offScu);
		}
		// DSTA is the DMA engine's state, not what was written there (#134): a read of any of its bytes takes it,
		// and changes nothing of the machine's state (scuDmaRuns is what a save state keeps, #91).
		if(offScu >= SCU_DSTA && offScu + size <= SCU_DSTA + SCU_DSTA_BYTES)
		{
			uint8_t dsta[SCU_DSTA_BYTES];
			this->_writeRegBE(dsta, 0, this->_scuDsta(), SCU_DSTA_BYTES);
			return this->_readRegBE(dsta, offScu - SCU_DSTA, size);
		}
		// AIACK reads its bit 0 as written, and 0 once an A-bus request came (#204).
		if(offScu >= SCU_AIACK && offScu + size <= SCU_AIACK + SCU_AIACK_BYTES)
		{
			uint8_t aiack[SCU_AIACK_BYTES];
			this->_writeRegBE(aiack, 0, this->_scuAiack(), SCU_AIACK_BYTES);
			return this->_readRegBE(aiack, offScu - SCU_AIACK, size);
		}
		return this->_readRegBE(this->scuRegs.data(), offScu, size);
	}

	// CD block (0x05890000 - 0x0589FFFF): HIRQ + command/response registers.
	if(a >= 0x05890000 && a < 0x058A0000)
	{
		// The block does NOT answer across the whole 64 KB: see _cdDecodes. What falls
		// outside is the A-Bus CARTRIDGE area, and without a cartridge nobody answers.
		if(!SystemBus::_cdDecodes(a)) return this->_netlinkRead(a, size);
		// The register A5-A2 pick, whatever A1-A0 hold, a misaligned access too (the SH-2's address error lets its
		// cycle go on: Sh2::_addressError): see _cdRegister.
		const uint32_t reg = SystemBus::_cdRegister(a);
		// A longword is two cycles to the same register, the upper half first: the data register gives two words.
		if(size == 4)
		{
			const uint32_t high = this->_cdReadReg(reg);
			const uint32_t low = this->_cdReadReg(reg);
			return (high << CD_REG_HALF_SHIFT) | low;
		}
		if(size == 2) return this->_cdReadReg(reg);
		//? A byte read: its lane of the register, by A0. Not measured on the console; the data register's byte gives
		//? the cdRegs byte and takes no word of the transfer, as before #82.
		const uint32_t word = reg == CD_REG_DTR ? this->_readRegBE(this->cdRegs.data(), reg, 2) : this->_cdReadReg(reg);
		return (a & CD_REG_BYTE_LANE) ? (word & CD_REG_BYTE_MASK) : (word >> CD_REG_BYTE_SHIFT);
	}

	// SCSP (0x05B00000 - 0x05BFFFFF): sound registers (shared with the 68k).
	//? THIS ACCESS IS FREE AND SHOULD NOT BE, but it is NOT GOING TO BE MODELED, and this time with
	//? the number. On hardware the SH-2 eats a wait on every access: the SCSP
	//? drives MCRDYN, the ready line to the main CPU, high as a '1', which stalls
	//? that CPU until the LSI's internal processing is finished. For this
	//? reason, continuous reads and writes that cause many waits should be
	//? avoided. The length comes from how the 128 memory cycles per sample are shared out,
	//? where the generator and the DSP have priority over the main CPU.
	//? MEASURED with diag/scsp-sh2-accesses.mjs over 1,200 frames: the SH-2 touches the
	//? SCSP registers **0.8 times per frame** (Rally, Daytona and Virtua Cop) and 1.2 times
	//? SF Alpha. Even charging a whole memory cycle per access (~4.8 SH-2 cycles)
	//? that is 4-6 cycles out of the 447,443 an NTSC frame lasts: **0.001 % of the frame**.
	//? The one that talks to the SCSP is the 68000, not the SH-2, and the 68000 has its own
	//? priority. That is: implementing it touches the SH-2 hot path and changes the timing
	//? of every game to move a thousandth of a percent. It is not done.
	if(a >= 0x05B00000 && a < 0x05C00000)
		return this->scspRead(a & 0xFFF, size);

	// CD block data register seen from the A-bus (0x05818000): it is the
	// same DTR as 0x05890000 and it is the one the SCU DMA uses to bring the
	// sectors down to RAM. Without a disc it falls to the unknown-MMIO log, as before.
	if(a >= 0x05818000 && a < 0x05818004 && this->cdBoard && size >= 2)
	{
		// The board's FIFO (#179), a long as two words, the upper first.
		// The SH-2's read already waited WAIT_AREAS' CS2 row (#268), the console's word read of the block.
		//? The board's own AWAIT (srg320's captures: a word read with AWAIT low inside the strobe, a word write held
		//? 1.16 us, #186) is not added on top: another console's under other A-bus settings.
		const uint32_t high = this->_cdReadReg(CD_REG_DTR);
		if(size < 4) return high;
		return (high << CD_REG_HALF_SHIFT) | this->_cdReadReg(CD_REG_DTR);
	}
	if(a >= 0x05818000 && a < 0x05818004 && this->cd && size >= 2)
		return this->_cdReadDtr(size);

	// Cartridge slot (A-bus CS0 + CS1): open bus, the ID register
	// (0x04FFFFFF) and the tail of the backup cart. Whatever is plain RAM was already resolved by the
	// page table and never gets here. See "HOW TO HOOK IT UP" in cart.js.
	if(this->cart && a >= 0x02000000 && a < 0x05000000)
	{
		// A cartridge that holds WAIT (#228): ASR0 says whether the SCU listens, CS0's bit or CS1's (scu/abus.h).
		if(this->cart->holdsWait)
		{
			const uint32_t asr0 = this->_readRegBE(this->scuRegs.data(), SCU_ASR0_AT, 4);
			return this->cart->readWait(a, size, scuAbusSpace(asr0, a >= CART_CS1_START).externalWait);
		}
		return this->cart->readMmio(a, size);
	}

	// A-Bus, MINIT/SINIT: not modeled yet -> they return 0.
	this->_registerUnknown("R", a, size);
	return 0;
}
// ==== chunk system_bus_16 ====
// SMPC command times in microseconds (ST-169-R1 p.12 and p.22-46, the macros' comments in system_bus.h); a command
// not in it takes SMPC_LATENCY_CMD cycles. It used to be bus.js's table in SH-2 cycles at 26.8741 MHz, the NTSC 320
// clock, so in the 352 modes and on PAL a command took a time the manual doesn't give (#99).
static const std::map<uint32_t, double> SMPC_TIME_US = {
	{SystemBus::SMPC_CMD_MSHON, SystemBus::SMPC_TIME_30_US}, {SystemBus::SMPC_CMD_SSHON, SystemBus::SMPC_TIME_30_US},
	{SystemBus::SMPC_CMD_SSHOFF, SystemBus::SMPC_TIME_30_US}, {SystemBus::SMPC_CMD_SNDON, SystemBus::SMPC_TIME_30_US},
	{SystemBus::SMPC_CMD_SNDOFF, SystemBus::SMPC_TIME_30_US},
	{SystemBus::SMPC_CMD_RESENAB, SystemBus::SMPC_TIME_30_US}, {SystemBus::SMPC_CMD_RESDISA, SystemBus::SMPC_TIME_30_US},
	{SystemBus::SMPC_CMD_CDON, SystemBus::SMPC_TIME_40_US}, {SystemBus::SMPC_CMD_CDOFF, SystemBus::SMPC_TIME_40_US},
	{SystemBus::SMPC_CMD_SETSMEM, SystemBus::SMPC_TIME_40_US}, {SystemBus::SMPC_CMD_SETTIME, SystemBus::SMPC_TIME_SETTIME_US},
	// "100 msec +": ~6 NTSC frames. SYSRES and CKCHG320; CKCHG352's and NMIREQ's are the console's (below, #169).
	{SystemBus::SMPC_CMD_SYSRES, SystemBus::SMPC_TIME_100MS_US},
	{SystemBus::SMPC_CMD_CKCHG320, SystemBus::SMPC_TIME_100MS_US}
};
static constexpr double US_PER_S = 1e6;

void SystemBus::_mmioWriteDevice(uint32_t a, uint32_t value, int size)
	{
		// Input capture of the SH-2s (0x21000000-0x21FFFFFF from the CPU, which the bus already
		// masked to 27 bits -> 0x01000000-0x01FFFFFF): the DOORBELL between the two CPUs.
		// A WORD write to the LOW half raises the FRT ICF on the SLAVE, and to the
		// HIGH half on the MASTER. Who it rings for is decided by the ADDRESS, not by who
		// writes: Yabause maps SSH2InputCaptureWriteWord/MSH2InputCaptureWriteWord into
		// the memory map of BOTH SH-2s (memory.c, pages 0x100-0x17F and
		// 0x180-0x1FF). Only the WORD write fires it; byte and long do nothing.
		// Without this the slave keeps POLLING ITS FTCSR FOREVER: it boots,
		// registers itself and never receives a single command.
		if(a >= 0x01000000 && a < 0x02000000)
		{
			if(size == 2)
			{
				Sh2* dest = (a < 0x01800000) ? this->cpuSlave : this->cpuMaster;
				if(dest == this->cpuSlave && this->slaveCatchUp) this->slaveCatchUp();
				if(dest) dest->inputCapture();
				// If the doorbell is for the SLAVE, run it RIGHT NOW until it goes back to
				// idle (or a cap). On the real HW both CPUs run IN PARALLEL and the
				// slave reacts to the ICF within microseconds; with the per-chunk interleave
				// the master ran its whole batch before yielding a single step, and the
				// DOUBLE doorbell protocol of the Cinepak player (doorbell 1 = "resync
				// with the ring reset", doorbell 2 = "take the command") merged the two
				// ICFs into a single wakeup: the slave looked at the already rewritten ring, its
				// old consumer could match the new producer and it went to sleep with
				// the command unread (deadlock of the Sonic 3D Blast video, f1525; the
				// Rally hang at 0x6070d42 is the same library). The burst ends
				// on its own: the FTCSR wait loop is a pure spin and the idle detector
				// flags it in ~3 iterations. The cap bounds a long task (Cinepak decoding):
				// whatever does not finish here continues in its normal chunk, as on the HW, where the
				// decode also takes longer than the doorbell. _doorbellInBurst avoids reentry if
				// a doorbell is issued FROM the burst.
				// SMALL cap on purpose: the burst exists so the slave OBSERVES the state
				// between the two doorbells (unblock the wakeup + resync the ring,
				// ~50-100 instructions), NOT so it runs the whole task. With a
				// big cap the slave sprints with the master FROZEN -on the real HW they advance
				// together- and it can consume beyond what the master produced (measured:
				// with cap 20000 the decoder read pointers not yet written and jumped to
				// empty memory). The long task continues in its normal chunk, interleaved.
				if(dest == this->cpuSlave && dest && this->smpcSlaveOn && !this->_doorbellInBurst
					&& this->doorbellBurstCycles < static_cast<int64_t>(this->linesPerFrame) * this->cyclesPerLine)
				{
					this->_doorbellInBurst = true;
					const Initiator ringer = this->initiator;
					this->initiator = Initiator::SLAVE;
					Sh2* s = this->cpuSlave;
					s->idle = false;
					const int64_t before = s->cycles;
					// Each step through the frame loop's (cheviman/saturn-fullset#688), so a debugger stops the slave here too: the frame
					// is then held inside the master's write, as the SCU DSP's steps are inside the PPAF write (#164).
					for(int i = 0; i < 400 && !s->halted && !s->idle; i++)
					{
						if(this->slaveBurstStep) this->slaveBurstStep(*s);
						else s->step();
					}
					this->doorbellBurstCycles += s->cycles - before;
					this->initiator = ringer;
					this->_doorbellInBurst = false;
				}
			}
			return;
		}

		if(a >= 0x00100000 && a < 0x00180000)
		{
			uint32_t off = a & 0x7F;
			this->smpc[off] = value & 0xFF;

			if(off == SMPC_PDR1 || off == SMPC_DDR1) this->_portWritten(0);
			else if(off == SMPC_PDR2 || off == SMPC_DDR2) this->_portWritten(1);
			else if(off == SMPC_IOSEL) { this->_portWritten(0); this->_portWritten(1); }

			// IREG0 (0x01): after an INTBACK that returned status with peripherals
			// pending, the BIOS writes "continue" here (or "break" with bit6). On
			// continue we deliver PHASE 2: the pad overwrites OREG0+, with the SR
			// sequenced (bit7 = data ready, PDL). With the faithful status this does not
			// divert the boot, and the BIOS also reads the pad -> it navigates.
			// The INTBACK that acquires peripheral data ends: 1) the data is all gathered;
			// 2) V-BLANK-IN arrives before the gathering finishes (time over); 3) the SH-2
			// requests a break (ST-169-R1 p.50): the batch with
			// NPE 0 (_intbackBatch), vblankIn and the break below. The first batch comes when _intbackFirstBatch says;
			// SF stays busy between the batches (p.43). (#104)
			// A continue is a reversal of IREG0's bit 7 against the INTBACK's own IREG0 or the last continue (p.50): on
			// the console, IREG0 written with 01H again after an INTBACK with 01H gave no batch, and the INTBACK ended
			// at V-BLANK-IN (#104, intback_session's "same"); the native took any first write as a continue.
			if(off == 0x01 && this->intbackPeriphPending)
			{
				// CONTINUE (a toggle of IREG0 bit 7) asks for the next batch; BREAK (bit 6) ends the phase. It used to
				// be one-shot: the first continue delivered and the following ones NEVER answered (no IRQ) — with the
				// faithful SR the game entered the protocol and hung there. Until #104 every continue after the last
				// batch collected afresh, which htmlsaturn kept for Virtua Cop's logo; with it ended, Virtua Cop's
				// frames 900-3600 are the same pixel for pixel (the games A/B in #104's commit).
				// BREAK: no interrupt, and SF falls SMPC_BREAK_SF_US later on the console (#104)
				if(value & 0x40)
				{
					this->_intbackEnd();
					this->smpc[0x63] = 0x01;
					this->_smpcPend(SMPC_BREAK_SF_US * static_cast<double>(this->clockHz()) / US_PER_S, false, false);
					return;
				}
				// CONTINUE IS A TOGGLE OF BIT 7, not just any write to IREG0.
				// Within a session, the host asks for the next peripheral
				// by INVERTING bit 7 of IREG0, and the SMPC answers when it sees the CHANGE.
				// There was an `if(true)` here: it delivered -and fired the System Manager-
				// on EVERY write. Measured on 26-07-2026 with X-Men COTA: 3,390 System
				// Manager IRQs in 2 s (28 per frame) against the 120 (1 per frame) of SF Alpha,
				// which works. The game retried its handshake forever and did not boot.
				int bit7 = (value >> 7) & 1;
				bool change = (this->intbackBit7 < 0) || (bit7 != this->intbackBit7);
				this->intbackBit7 = bit7;
				if(change)                           // continue -> deliver peripherals
				{
					// The next batch of the collection in progress, or the first once V-BLANK-OUT began the
					// collection (#104). The SR the batch gives (_intbackPeripheral):
					// SR FAITHFUL to the hardware: bit7 FIXED at 1, bit6 PDL (first batch of peripheral
					// data), bit5 NPE=0 (no more data left) (figure 3.13),
					// bits 3-0 port modes (00 = 15-byte mode). The previous heuristic
					// ("bit7 only if a button is pressed, otherwise SR=0") made a game
					// that parses the SR for real DISCARD the report: the
					// Virtua Cop logo polls via INTBACK and with SR=0 START never arrived.
					// Bit 4 (RESB/RESD) is NOT reported on purpose: the VC boot
					// polls the SR with TST #0x10 and expects to see it at ZERO (measured in
					// diag/vc-spin-boot.mjs, spin 0x60011f2); reporting it with RESENAB
					// disabled hung it.
					//
					// THE REST OF THE SR IS VERIFIED AGAINST THE GAME (25-07-2026). There used
					// to be a //? here saying a hardware reference was missing to model it
					// right; it was resolved the project's way, by measuring, because Virtua
					// Cop does not get past its "PRESS START BUTTON" and this was the obvious suspect.
					// The two tests, with diag/smpc-intback-protocol.mjs and diag/vc-start.mjs:
					//   - bit 6 at 0 (SR = 0x80 instead of 0xC0): changes NOTHING. It is not the one
					//     that makes the game discard the report.
					//   - bit 5 at 0 in the status phase (0x40 instead of 0x60): BREAKS, and then
					//     some: START stops registering ALSO on the previous screen,
					//     where it worked. So bit 5 is NPE ("peripherals left to
					//     deliver") and the game needs it at 1 to send the CONTINUE.
					// The model below is the one the game accepts. **The SR is not the cause of the
					// Virtua Cop bug**: see PENDING.md, the live lead is the condition at
					// 0x0600A530 that can skip the OREG copy.
					// Since #18 the SR is C0H only for a collection that fits one batch (all the games measured):
					// PDL goes with the first batch alone and NPE stays 1 while batches remain (figure 3.13).
					// SF=1 (busy): the IRQ is given by smpcTick(), irq because this IS the INTBACK (its
					// peripheral phase), the only class D command and the only one that asks for an interrupt.
					// The first batch when the console gives it (#104); the next ones, after a batch that left
					// data, at the native's latency //? (one pad: a single batch measured)
					if(this->intbackStream.empty())
						this->_intbackFirstBatch(static_cast<double>(this->clockHz()) / US_PER_S);
					else if(this->intbackCollecting) this->_intbackBatch();
					else this->intbackAwaitVblankOut = true;
				}
				return;
			}

			// COMREG (0x1F): execute the command and fire the System Manager IRQ.
			if(off == 0x1F)
			{
				uint8_t cmd = value & 0xFF;
				// OREG31 = COMMAND ECHO. It was NEVER written, and it is the only
				// result returned by the "category C" commands (the ones that have no
				// other output parameters): without this, for SETSMEM/SSHON/
				// NMIREQ/RESENAB/... the SMPC answered absolutely nothing.
				// On hardware, the result parameter OREG31 is set by the SMPC when
				// command processing BEGINS: the command code is output to OREG31, and
				// together with the status flag (SF) it tells which command is being
				// executed (SF=1) / which command finished (SF=0). That is
				// why it goes UP HERE and not at the end: the hardware sets it at the START.
				// It holds for ALL commands (every one of them outputs to
				// OREG31). Mednafen smpc.c:1258-1260 has the same condition:
				//     if(ExecutingCommand < 0x20) OREG[0x1F] = ExecutingCommand;
				// and Yabause closes every command with SmpcRegs->OREG[31] = <cmd>.
				// INTBACK is the partial exception: its peripheral data overwrites the
				// OREGs from top to bottom and can end up covering OREG31 (the command
				// code in OREG31 may be overwritten by peripheral
				// data); with a single pad we do not come anywhere close, so it stays.
				if(cmd < 0x20) this->smpc[SMPC_OREG31_AT] = cmd;
				// A new command takes the pending one's place, its effect at the end with it.
				this->smpcAtEnd = SMPC_CMD_NONE;
				// The clock the command's time is counted at: the one in force when it is issued, before a CKCHG
				// changes it.
				//? Whether the SMPC's own clock follows CKCHG is not stated: its times are given in microseconds.
				const double cyclesPerUs = static_cast<double>(this->clockHz()) / US_PER_S;
				const bool intbackStatus = cmd == SMPC_CMD_INTBACK && (this->smpc[0x01] & 0x0F);
				//? Which commands the slave SH-2 may issue is limited (SSHON, SSHOFF, CKCHG352, CKCHG320 and INTBACK
				//? only from the master, ST-169-R1 Table 2.5, p.20), but what the SMPC does when the slave issues one
				//? is not stated; the bus doesn't know which SH-2 wrote, and executes it.
				if(this->slaveCatchUp) this->slaveCatchUp();
				switch(cmd)
				{
					// MSHON (master SH-2 on): the master is always running here.
					//? It is a type A command: after it is issued the master SH-2 is reset, or goes to exception
					//? processing such as an NMI (ST-169-R1 p.13), the master
					//? then waits in an endless loop (figure 2.1); its own page (p.22) says only that it
					//? turns on master SH-2, so which of the two a master issuing it sees, and when, is unstated. Nothing
					//? is done: OREG31, SF for its 30 us, and a master waiting for an exception waits for good (#102).
					case SMPC_CMD_MSHON: break;
					// SSHON: the SMPC turns on the second SH-2. With a real BIOS, Yabause
					// (yabause.c: YabauseStartSlave) only does SH2PowerOn(SSH2): it loads PC and
					// SP from the VBR vector table, which the console reset left at 0.
					// That is, the slave starts at the SAME vector as the master
					// (0x20000200): it is the BIOS that branches off on its own when it sees the MASTER bit
					// of BCR1 (see the SH2 constructor) and starts polling the mailbox
					// 0x06000240 waiting for the master's magic "2RDY" to jump to the
					// slave code at 0x06000600.
					case SMPC_CMD_SSHON:
						this->smpcSlaveOn = true;
						if(this->cpuSlave) this->cpuSlave->turnOn();
						break;
					// SSHOFF: turns the slave off. Yabause (YabauseStopSlave) gives it a full
					// reset, so the next SSHON finds it with VBR at 0 and
					// it boots again from the reset vector.
					case SMPC_CMD_SSHOFF:
						this->smpcSlaveOn = false;
						if(this->cpuSlave) this->cpuSlave->reset();
						break;
					// CKCHG320 / CKCHG352: system clock change (320 or 352 pixels
					// wide). The SMPC changes the clock and then sends the MASTER SH-2 an NMI.
					// The BIOS counts on it: it asks for CKCHG and parks itself in
					// "SLEEP; BRA self" with IMASK at 15 waiting for the NMI. Without this the
					// CPU sleeps forever, cpu.cycles stays STUCK and the emulator
					// looks hung (it does not crash: it simply does not advance anymore).
					// WATCH THE ORDER: 0EH is the 352 one and 0FH the 320 one, not the other way around.
					// The command codes: clock change 352 mode = CKCHG352 =
					// 0EH and clock change 320 mode = CKCHG320 = 0FH. Confirmed by the
					// two implementations: Yabause smpc.c (case 0xE -> SmpcCKCHG352,
					// case 0xF -> SmpcCKCHG320) and Mednafen smpc.c:78-79 (CMD_CKCHG352 =
					// 0x0E, CMD_CKCHG320 = 0x0F). They were swapped.
					case SMPC_CMD_CKCHG352:                       // CKCHG352 -> dotsel 1
					case SMPC_CMD_CKCHG320:                       // CKCHG320 -> dotsel 0
						this->smpcDotsel = (cmd == SMPC_CMD_CKCHG352) ? 1 : 0;
						// The slave is OFF after the clock change: the manual's list of the state each LSI is
						// left in by the clock change routine has the slave SH-2 OFF (SMPC User's Manual
						// ST-169-R1, CKCHG352 p.30, CKCHG320 p.31). Turned off as SSHOFF does, so the next
						// SSHON boots it again from the reset vector; a program that doesn't start it
						// again after the clock change has no slave, here as on the console (#83).
						this->smpcSlaveOn = false;
						if(this->cpuSlave) this->cpuSlave->reset();
						// The other LSIs' power-on values and the master's NMI come when the command's time ends (smpcTick,
						// #102). Dotsel and the slave change at the write.
						//? Neither moment within the command is stated (p.30-31).
						this->smpcAtEnd = cmd;
						// An INTBACK's peripheral phase still open doesn't outlive the clock change's SCU reset.
						this->intbackPeriphPending = false;
						this->intbackBit7 = -1;
						break;
					// SYSRES: Issuing this command reinitializes every function, makes the SH-2 fetch its
					// power on vecter, and boots the ROM; all memory besides the 256 Kbit battery backup
					// RAM loses its contents (ST-169-R1 p.29), once its 100 ms or more have passed (smpcTick, then the
					// machine's systemReset, #101).
					case SMPC_CMD_SYSRES:
						this->smpcAtEnd = cmd;
						this->intbackPeriphPending = false;
						this->intbackBit7 = -1;
						break;
					case SMPC_CMD_SETSMEM:                        // SETSMEM: write the SMEM
						// The SMPC's 4 bytes of battery-backed memory come from IREG0-3.
						// SETSMEM = 17H, input IREG 0-3, output OREG 31 (ST-169-R1
						// Table 2.2, p.44): the SMPC provides 4 bytes of battery-backed
						// memory (SMEM), and this command sets data into SMEM.
						// It is "category C": its ONLY result is the echo in OREG31,
						// which we already wrote above. And no interrupt: its page says "SMPC Interrupt Generation:
						// Possible" (p.44), but Table 2.2 (p.12) gives it "Unused" and Table 2.4 (p.13) makes it type C,
						// whose flow (figure 2.3) has none; two places against one, and only INTBACK is type D (#99). The IREGs live at 0x01,0x03,0x05,0x07
						// (byte-wide at odd addresses).
						// Yabause smpc.c SmpcSETSMEM: for(i=0;i<4;i++) SMEM[i] = IREG[i];
						// Mednafen smpc.c:1641-1642: for(i<4) SaveMem[i] = IREG[i];
						// On hardware the 4 bytes are ALWAYS written together
						// (SETSMEM sets the 4 bytes at the same time, p.44).
						for(int i = 0; i < SMPC_SMEM_BYTES; i++)
							this->smpcSmem[i] = this->smpc[0x01 + i * 2];
						break;
					case SMPC_CMD_NMIREQ:                         // NMIREQ: NMI on request, even after RESDISA (p.32)
						// The NMI comes with the command's time (_smpcEnd), with SF still busy (#169).
						//? After CKCHG352 and CKCHG320 the console gave no NMI at all (sdk/tests/clock_change, #153):
						//? the native gives it. Why (the SMPC's NMI line left at its level, the command refused, or
						//? Janus's SSHOFF/SSHON between) is #169's measurement: a guess here could stop a second clock
						//? change's NMI, which the boot ROM's routine waits for.
						this->smpcAtEnd = cmd;
						break;
					case SMPC_CMD_RESENAB: this->smpcResetHab = true;  break;  // RESENAB: enables reset
					case SMPC_CMD_RESDISA: this->smpcResetHab = false; break;  // RESDISA: disables it
					case SMPC_CMD_SNDON: this->smpcSoundOn = true; this->reset68k = true; break;   // SNDON: starts the 68k
					case SMPC_CMD_SNDOFF: this->smpcSoundOn = false; break;   // SNDOFF: sound RAM kept (p.26)
					// CDON and CDOFF move CDRES (OREG11 bit 6) and reach the CD block (#103): CDOFF holds it in reset, its
					// buffer not retained (ST-169-R1 p.28); CDON releases it from its reset state (p.27). A CDON with the
					// block already on changes nothing.
					case SMPC_CMD_CDON:
						this->smpcCdOn = true;
						if(this->smpcCdHeld) this->_cdRelease();
						break;
					case SMPC_CMD_CDOFF:
						this->smpcCdOn = false;
						this->_cdHold();
						break;
					case SMPC_CMD_SETTIME:                        // SETTIME: set the RTC
					{
						// The BIOS writes the date/time in BCD into IREG0-6 (same layout
						// as the status: year[2], (weekday<<4)|month, day, hour, min, sec).
						// It writes DIRECTLY to the console's emulated clock (rtcMs), just like
						// the hardware: the SMPC keeps the time in its RTC and from there it ticks
						// on its own. Nothing to do with the host's time.
						auto fromBcd = [](uint8_t b) -> int { return (((b >> 4) & 0xF) * 10) + (b & 0xF); };
						auto ir = [&](int n) -> uint8_t { return this->smpc[0x01 + n * 2]; };
						int year = fromBcd(ir(0)) * 100 + fromBcd(ir(1));  // 0x20,0x26 -> 2026
						int month  = (ir(2) & 0x0F) - 1;                 // month 1-12 -> 0-11 (JS)
						int day  = fromBcd(ir(3));
						int hour = fromBcd(ir(4));
						int min  = fromBcd(ir(5));
						int sec  = fromBcd(ir(6));
						auto daysFromCivil = [](int y, int m, int d) -> int64_t {
							y -= m <= 2;
							int era = (y >= 0 ? y : y - 399) / 400;
							int yoe = y - era * 400;                    // [0, 399]
							int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1; // [0, 365]
							int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;          // [0, 146096]
							return era * 146097LL + doe - 719468LL;
						};
						int64_t days = daysFromCivil(year, month + 1, day); // month+1 because tm_mon is 0-11
						int64_t secs = days * 86400 + hour * 3600 + min * 60 + sec;
						this->rtcMs = secs * 1000;
						this->rtcRemainderMs = 0;
						// IREG2's day of the week (bits 7-4, p.46) is kept as it was sent, matching the date or not: the
						// console's SMPC gave back 5 for a Sunday set with day of the week 5 (sdk/tests/smpc_settime's
						// control, SAROO, 13-12-2026, cheviman/saturn-fullset#749). It is kept as the days it stands
						// from the date's, so the status counts it on from there (#269).
						//? That the console's day of the week goes on at midnight with the date, a day at a time, is
						//? not measured; neither is what a day of the week over 6 (not one of p.46's 0-6) reads back:
						//? here it is taken modulo 7.
						const int sentWeekday = (ir(2) >> 4) & 0x0F;
						this->rtcWeekdayOffset = static_cast<uint8_t>((sentWeekday - this->rtcDate().weekday + DAYS_PER_WEEK) % DAYS_PER_WEEK);
						break;
					}
					case SMPC_CMD_INTBACK:
					{
						uint8_t ireg1 = this->smpc[0x03];
						this->intbackIreg1 = ireg1;
						this->intbackStream.clear();   // a new INTBACK starts its own collection (#18)
						this->intbackStreamSent = 0;
						// The peripheral phase, when IREG1 asks for it, waits for V-BLANK-OUT (p.17, p.56) and ends
						// with its last batch, a break or V-BLANK-IN after it (p.50, #104)
						this->intbackAwaitVblankOut = false;
						this->intbackCollecting = false;
						if(this->smpc[0x01] & 0x0F)    // asks for the SMPC status (phase 1)
						{
							// Status faithful to Mednafen: real RTC + area code + hardware
							// flags in OREG0-0xF (see _intbackStatus). The RTC goes in the
							// STATUS PHASE. The peripherals (phase 2) overwrite OREG0+.
							this->_intbackStatus();
							if(ireg1 & 0x08)                      // also asks for peripherals
							{
								// NPE (peripherals left to deliver): the CONTINUE asks for them. The console's SR here
								// (#104), not p.39's 0 1 PDE alone.
								this->smpc[0x61] = SMPC_SR_STATUS_PERIPHERALS;
								this->intbackPeriphPending = true;
								// the continue reverses the bit 7 this INTBACK's IREG0 has (p.50)
								this->intbackBit7 = (this->smpc[0x01] >> 7) & 1;
							}
							else this->smpc[0x61] = 0x40;
						}
						else if(ireg1 & 0x08)         // peripherals only (single phase)
						{
							this->intbackPeriphPending = true;
							this->intbackBit7 = (this->smpc[0x01] >> 7) & 1;
							this->_intbackFirstBatch(cyclesPerUs);
						}
						break;
					}
					// A COMMAND WE DO NOT IMPLEMENT IS NOT SWALLOWED SILENTLY (29-07-2026).
					// The switch had no default, so any command outside the list
					// was accepted, answered SF=0 and did nothing — no error and no log, which
					// is the blind spot the MMIO radar exists to eliminate.
					// Checked against the complete SMPC command list (Tables 2.1-2.3, p.12): every one has its case.
					// NetLink on and off (#355): not among ST-169-R1's commands; netlink.h names the sources. Sega Rally
					// and Daytona CCE issue them at boot (diag/smpc-commands.mjs, 10 games). The modem in the slot gets
					// its power; with none, nothing happens.
					//? Their time is not known: the latency of a command not in SMPC_TIME_US.
					case NETLINK_SMPC_ON:
					case NETLINK_SMPC_OFF:
						if(NetLink* modem = this->_netlink())
						{
							modem->power(cmd == NETLINK_SMPC_ON, this->plan ? this->_writerCycle() : 0, this->clockHz());
							this->_netlinkSync();
						}
						break;
					default:
						if(alertHook) alertHook("unknown-command", 0x2010001F, 1, "an SMPC command outside the emulated table");
						if(this->logging) this->_registerUnknown("W", 0x2010001F, 1);
						break;
				}
				// THE SMPC COMMAND TAKES TIME. This used to lower SF to 0 and fire the
				// interrupt WITHIN the same COMREG write, that is with zero
				// latency: the game wrote the command and SF was already 0 when it went to
				// look. Whoever polls SF expecting to see the busy->ready cycle
				// NEVER saw it. Measured on 26-07-2026 with X-Men COTA: SF is the ONLY
				// SMPC register it reads (3,390 times in 2 s, no OREG), and that is why
				// it retried its INTBACK 28 times per frame against 0.5 for SF Alpha,
				// which works. Same problem the CD block had and same solution: the
				// command is accepted, marked busy, and answered once its time has passed.
				// And the INTERRUPT is only requested by INTBACK (0x10), which is the only
				// class D command. The rest signal by LOWERING SF and nothing else: see
				// the full explanation in smpcTick(), which is where it is decided.
				// The TIME is per command (SMPC_TIME_US). INTBACK's status takes the ~300 us of p.17: bus.js left it
				// at its default because it read the "320m" of p.12 as the status's time, which the games' ~0.8
				// INTBACK a frame rule out; p.17 and p.36 make 320 ms the maximum of the whole INTBACK (#99).
				this->smpc[0x63] = 0x01;              // SF = busy
				// An INTBACK for peripherals alone gives its first signal with its first batch, which the INTBACK case
				// timed (#104, #155); with the status first, the status's interrupt leaves SF busy for the
				// peripherals (p.43). Asked by IREG1's PEN, not by intbackPeriphPending: a batch with no data after
				// it has already closed the phase, and its time was overwritten here by SMPC_LATENCY_CMD.
				if(cmd == SMPC_CMD_INTBACK && !intbackStatus && (this->smpc[0x03] & 0x08)) return;
				const auto itTime = SMPC_TIME_US.find(cmd);
				double latency = SMPC_LATENCY_CMD;
				// counted from this write, at its own cycle (#171; #155 and #104 did it for the INTBACK's status alone)
				if(intbackStatus)
				{
					latency = SMPC_TIME_INTBACK_STATUS_US * cyclesPerUs;
					// Issued while the SMPC is busy from V-BLANK-IN (the frame's start), the status starts when that
					// ends (#270)
					if(this->plan && this->plan->cyclesPerFrame > 0)
					{
						const double sinceVblankIn = static_cast<double>(this->plan->cycleAlive() - this->plan->frameStart);
						const double busy = SMPC_VBLANK_IN_BUSY_US * cyclesPerUs;
						if(sinceVblankIn >= 0 && sinceVblankIn < busy) latency += busy - sinceVblankIn;
					}
				}
				else if(cmd == SMPC_CMD_NMIREQ) latency = SMPC_NMIREQ_NMI_US * cyclesPerUs;
				else if(cmd == SMPC_CMD_CKCHG352) latency = SMPC_CKCHG352_CYCLES;
				else if(itTime != SMPC_TIME_US.end()) latency = itTime->second * cyclesPerUs;
				this->_smpcPend(latency, cmd == SMPC_CMD_INTBACK, cmd == SMPC_CMD_INTBACK && this->intbackPeriphPending);
			}
			return;
		}
		if(a >= 0x05F80000 && a < 0x05FC0000)
		{
			this->_writeRegBE(this->vdp2Regs.data(), a & 0x1FF, value, size);
			this->_vdp2KeepReadOnly();   // #141
			// The CPU's VRAM timings are decoded again from these (#76).
			if((a & 0x1FF) < VDP2_CPU_REGS_END) this->vdp2CpuGen++;
			// CRMD (RAMCTL 0x0E, bits 13-12): mode 0 (RGB555 1024) mirrors the Color RAM.
			this->cramMirror = ((((static_cast<uint32_t>(this->vdp2Regs[0x0E]) << 8) | this->vdp2Regs[0x0F]) >> 12) & 0x3) == 0;
			return;
		}
		if(a >= 0x05D00000 && a < 0x05D80000)
		{
			uint32_t off = a & 0x1F;
			// TVMR (offset 0x00), for VBE, bit 3: "erase with V blank". The VDP1 looks at its level once a blank, at the
			// first H-Blank-IN after V-Blank-IN (#329, VDP1_VBE_TAKEN_AT), and the blank's erase goes by that. A write past
			// that place keeps here the level it finds, for Vdp1::_eraseVBlank to read at V-Blank-OUT, and its own counts
			// for the next blank.
			// The level can't be read at the change alone, as Yabause's Vdp2VBlankOUT does: Street Fighter Alpha writes,
			// every frame (measured 27-07-2026), TVMR 8 (VBE 1), reads EDSR 6 times (the wait), then TVMR 0, FBCR 3 and
			// PTMR 1, so VBE is 0 again by the change; read there, it never erased and each frame was drawn over the last
			// (20 plots, 20 swaps and 0 erases in 40 frames). From that day until #329 the write itself asked for the
			// erase, wherever it came: OutRunners Saturn wrote VBE too late for the console, which showed every sprite's
			// trail, and the native showed the same disc clean.
			if(off < 0x02 && off + size > 0x00 && this->plan && !this->vdp1VbeTaken && this->plan->cycleAlive() >= this->vdp1VbeAt)
			{
				this->vdp1VbeTaken = true;
				this->vdp1VbeKept = (this->vdp1Regs[0x01] & 0x8) != 0;
			}
			this->_writeRegBE(this->vdp1Regs.data(), off, value, size);
			// FBCR hook (offset 0x02): the bank change is a TRIGGER, not a
			// level. Replicates Vdp1WriteWord case 0x2 from vdp1.c:
			//    FBCR = val;
			//    if((FBCR & 3) == 3)      manualchange = 1;
			//    else if((FBCR & 3) == 2) manualerase  = 1;
			// Without this vdp1.js samples the level, and with FBCR=3 held (what
			// the BIOS leaves at boot) it swaps banks on EVERY frame instead of
			// just once: the wrong bank is shown and the animation ghosts.
			// It fires on any write that covers word 0x02 (the HW only
			// accepts words, but this way an aligned long at 0x00 is not lost either).
			if(off < 0x04 && off + size > 0x02)
			{
				uint32_t fbcr = (((static_cast<uint32_t>(this->vdp1Regs[0x02]) << 8) | this->vdp1Regs[0x03]) & 0x3);
				// FCM 1 and FCT 0 is the manual erase: "erase in next field", of the display frame buffer, not the one
				// drawn (ST-013-R3 4.2, pp. 38-39). Until #161 it armed vdp1EraseManual, which the next drawing's start
				// spent on the drawing bank: a list started before the change wiped what the CPU had written into it
				// (sdk/samples/blend's render callback). V-Blank-OUT takes it now (Vdp1::latchChange).
				if(fbcr == 3)      this->vdp1ChangeManual  = true;
				else if(fbcr == 2) this->vdp1EraseDisplayManual = true;
			}
			// VBE without the clock (a test's rig: the whole frame closes in one go, with no H-Blank-IN to look at it): the
			// write asks for the erase, with FCM set as _buildEraseVBlank has it.
			if(off < 0x02 && off + size > 0x00 && !this->plan)
			{
				if((this->vdp1Regs[0x01] & 0x8) &&
				   (((static_cast<uint32_t>(this->vdp1Regs[0x02]) << 8) | this->vdp1Regs[0x03]) & 0x2))
					this->vdp1EraseManual = true;
			}
			// PTMR hook (offset 0x04): starting the draw with PTM=01B is also a
			// TRIGGER, not a level. On hardware, when the plot trigger mode
			// bits are set to 01B, a write to the register starts the drawing, and
			// also a change of the plot trigger bits from 00B or 10B back to 01B
			// makes the drawing valid right there. Replicates Vdp1WriteWord case 0x4 from vdp1.c
			// (COPR = 0; PTMR = val; if(val == 1) Vdp1Draw()) and md_vdp1.c:1226.
			// BIT 0 is checked and not "== 1" (Yabause) to also cover the forbidden 11B,
			// like Mednafen does (if(value & 0x1) StartDrawing()).
			// Without this offset 0x04 was not hooked and writing PTMR only deposited the
			// bytes: vdp1.js sampled the LEVEL once per frame, so a game that
			// writes PTMR=1 and then PTMR=0 lost the draw forever (framebuffer
			// empty, no Draw End, and the game that waits for it spinning).
			if(off < 0x06 && off + size > 0x04)
			{
				if(((static_cast<uint32_t>(this->vdp1Regs[0x04]) << 8) | this->vdp1Regs[0x05]) & 0x1)
				{
					this->_writeRegBE(this->vdp1Regs.data(), 0x14, 0, 2);   // COPR <- 0
					// The drawing starts at the write (#146), and its end comes when its list's time is up.
					if(this->vdp1 && this->plan) this->vdp1->trigger(this->_writerCycle());
					else this->vdp1PlotRequest = true;
				}
			}
			// ENDR hook (offset 0x0C): a write ends the drawing in progress (ST-013-R3 4.5, p. 51; vdp1.cpp's forceEnd).
			// Without the clock a drawing is never in progress when the CPU writes: plot() draws the whole list at once.
			if(off < 0x0E && off + size > 0x0C && this->vdp1 && this->plan) this->vdp1->forceEnd(this->_writerCycle());
			return;
		}
		if(a >= 0x05FE0000 && a < 0x05FF0000)
		{
			uint32_t off = a & 0xFF;
			// IMR (0xA0): on writing it, pass the sources whose bit is 1 and that it leaves unmasked (#280: the bit goes
			// 0 as the request goes). Key: the BIOS masks, fires the command, and unmasks to receive the completion
			// interrupt (pad INTBACK). The write ends the hold of the sources taken since the last one (#280).
			// And a source the write masks while its request still waits in the SH-2 is taken back and its bit set
			// again (#98): the SCU asks the CPU for what IMS leaves unmasked ("masks interrupt when it is 1", p. 57).
			//? The bit set again is #98's latch kept: the console wasn't asked what a masked request does.
			//? A source unmasked before and after, its bit at 1 (risen while its request waited, then taken), is passed
			//? at any IMS write here, not only at the one that unmasks it: not measured. No SDK program reaches it: a
			//? build passing only the sources a write unmasks gave the same frames on the ten discs #280 moves.
			if(off >= SCU_IMS && off < SCU_IMS + 4 && size == 4)
			{
				const uint32_t oldImr = this->_readRegBE(this->scuRegs.data(), SCU_IMS, 4);
				this->_writeRegBE(this->scuRegs.data(), SCU_IMS, value, 4);
				const uint32_t newImr = static_cast<uint32_t>(value);
				this->scuHeld = 0;
				uint32_t masked = 0;
				for(const auto& it : this->scuInts)
				{
					const uint32_t bMask = SystemBus::_scuMaskBit(it.bit);
					if((newImr & bMask) && !(oldImr & bMask)) masked |= static_cast<uint32_t>(1) << it.bit;
				}
				const uint32_t back = this->_scuWithdraw(masked);
				this->scuRisePassed &= ~back;
				uint32_t ist = static_cast<uint32_t>(this->_readRegBE(this->scuRegs.data(), SCU_IST, 4)) | back;
				this->_writeRegBE(this->scuRegs.data(), SCU_IST, ist, 4);
				for(const auto& it : this->scuInts)
				{
					if((ist & (static_cast<uint32_t>(1) << it.bit)) == 0) continue;
					if(this->_scuPassable(it.bit, it.vec)) this->_scuPass(it.bit, it.level, it.vec, false);
				}
				return;
			}
			// IST (0xA4): interrupt status register. The hardware clears it
			// with ZEROS (IST &= value, same as the CD block HIRQ): the value written
			// is the mask of bits to KEEP. The BIOS writes 0 to clear it entirely
			// before waiting for the next VBlank.
			// A 0 "resets interrupt" (Table 3.8, p. 59): a masked source's latch is its bit, so it isn't delivered when
			// IMS unmasks it (#98). A request already passed to the SH-2 stays: the console's CPU takes it (#280).
			// The bulletin (item 07) forbids writing IST: written, a bit that should rise "is sometimes not raised". The
			// console loses them (sdk/tests/scu_ist, 04-12-2026): H-Blank-IN reset and polled with 1s written to IST
			// between the reads rose a line late in 87 of 1024 trials, against 0 of 1024 with reads only.
			//? Not modelled: the window around a write in which a rise is lost is not measured (#174). Here a rise
			//? always lands.
			if(off >= SCU_IST && off < SCU_IST + 4 && size == 4)
			{
				const uint32_t ist = static_cast<uint32_t>(this->_readRegBE(this->scuRegs.data(), SCU_IST, 4));
				this->_writeRegBE(this->scuRegs.data(), SCU_IST, ist & static_cast<uint32_t>(value), 4);
				this->scuRisePassed &= static_cast<uint32_t>(value);
				return;
			}
			// SCU DSP (0x80-0x8C): control, microprogram load and data RAM.
			// A Program Control Port write with EX starts the program, which runs on the system clock (#224,
			// _scuDspRun); the BIOS waits for EX to fall, at its END. The program is brought up to the write first, and
			// its event set again after it: the write may stop it, move its PC or end a DMA command's wait (#250).
			if(this->scuDsp && size == 4 && off >= 0x80 && off <= 0x8C)
			{
				this->_scuDspCatchUp();
				const bool ran = this->scuDsp->executing() && !this->scuDsp->dmaWaiting();
				this->scuDsp->writeRegister(off, value);
				// Started, or set free of a wait: its next command starts now. One already running keeps its pace.
				if(off == 0x80 && this->scuDsp->executing() && !ran)
					this->_scuDspRun(this->plan ? this->_writerCycle() : 0);
				else this->_scuDspSchedule();
				return;
			}
			this->_writeRegBE(this->scuRegs.data(), off, value, size);
			// DMA: a write to a level's DxEN with the enable bit and the start bit set starts it at once when its
			// start factor is 111B (p. 45: "DMA starts one time per set"). The other factors start the level from
			// their event while the enable bit is 1 (_scuDmaPerEvent).
			for(int c = 0; c < SCU_DMA_LEVELS; c++)
			{
				const uint32_t enOff = static_cast<uint32_t>(c) * SCU_DMA_LEVEL_STRIDE + SCU_DXEN;
				if(off < enOff || off >= enOff + 4) continue;
				// #321: whose enable a later transfer of this level is.
				if(this->writeRecord && (this->initiator == Initiator::MASTER || this->initiator == Initiator::SLAVE))
				{
					uint8_t level = 0;
					this->_writerNow(level, this->writeRecord->dmaStarter[c], this->writeRecord->dmaStarterReturn[c]);
				}
				const uint32_t en = static_cast<uint32_t>(this->_readRegBE(this->scuRegs.data(), enOff, 4));
				const uint32_t md = static_cast<uint32_t>(this->_readRegBE(this->scuRegs.data(), enOff - SCU_DXEN + SCU_DXMD, 4));
				if((en & SCU_DXEN_EN) && (en & SCU_DXEN_GO) && static_cast<int>(md & SCU_DXMD_FT_MASK) == SCU_FACTOR_GO)
					this->_scuDma(c);
			}
			return;
		}
		// CD block: writing HIRQ clears bits (1=clear); writing CR4 "sends" a command.
		if(a >= 0x05890000 && a < 0x058A0000)
		{
			// Outside the block's decode it is cartridge area: without a cartridge the write
			// is lost (see _cdDecodes). Without this guard the Netlink wrote inside
			// CR1-CR4 and, at reg 9 (0x25895025 -> off 0x24), would have fired a
			// CD block command nobody asked for.
			if(!SystemBus::_cdDecodes(a)) { this->_netlinkWrite(a, value, size); return; }
			// The register A5-A2 pick, a misaligned access too: the console's block took a command from a word write
			// at 0x25890025 and a longword at 0x25890027, each an SH-2 address error (cr_latches 0.1.0, #82).
			const uint32_t reg = SystemBus::_cdRegister(a);
			// A longword is two cycles to the same register, the upper half first: the data register takes two words.
			//? Which half CR1-CR4 keep and whether the block takes two commands from a longword at CR4 are not
			//? measured: the console's longword at 0x25890027 brought one answer back. The SH-1 can't have taken the
			//? first cycle's command before the second, so one command is requested, after the second.
			if(size == 4)
			{
				this->_cdWriteReg(reg, static_cast<uint16_t>(value >> CD_REG_HALF_SHIFT), false);
				this->_cdWriteReg(reg, static_cast<uint16_t>(value & CD_REG_WORD_MASK), true);
				return;
			}
			if(size == 2) { this->_cdWriteReg(reg, static_cast<uint16_t>(value & CD_REG_WORD_MASK), true); return; }
			//? A byte write: its lane of the register, by A0, the other lane kept (HIRQ: its bits kept, not cleared),
			//? and at CR4 a command, as a word write is. Not measured on the console. The data register's byte goes
			//? to cdRegs, as before #82.
			const bool low = (a & CD_REG_BYTE_LANE) != 0;
			const uint32_t byte = value & CD_REG_BYTE_MASK;
			if(reg == CD_REG_HIRQ)
			{
				const uint32_t keep = low ? ((CD_REG_BYTE_MASK << CD_REG_BYTE_SHIFT) | byte) : ((byte << CD_REG_BYTE_SHIFT) | CD_REG_BYTE_MASK);
				this->_cdWriteReg(reg, static_cast<uint16_t>(keep), true);
				return;
			}
			if(reg == CD_REG_DTR) { this->_writeRegBE(this->cdRegs.data(), reg + (low ? 1 : 0), byte, 1); return; }
			const uint32_t old = this->cdBoard ? this->cdBoard->heldRegister(reg)
				: reg == CD_REG_HIRQ_MASK ? this->cdHirqMask
				: (reg >= CD_CR_FIRST && reg <= CD_REG_CR4) ? this->_readRegBE(this->cdHostCr.data(), reg - CD_CR_FIRST, 2)
				: this->_readRegBE(this->cdRegs.data(), reg, 2);
			const uint32_t merged = low ? ((old & (CD_REG_BYTE_MASK << CD_REG_BYTE_SHIFT)) | byte) : ((byte << CD_REG_BYTE_SHIFT) | (old & CD_REG_BYTE_MASK));
			this->_cdWriteReg(reg, static_cast<uint16_t>(merged), true);
			return;
		}
		// SCSP (0x05B00000 - 0x05BFFFFF): sound registers.
		if(a >= 0x05B00000 && a < 0x05C00000)
		{
			this->scspWrite(a & 0xFFF, value, size);
			return;
		}
		// The CD block DTR seen from the A-bus (0x05818000), write side: it is the
		// same register as 0x05890000 and it is where the SCU DMA UPLOADS the sectors
		// of a Put Sector Data. Mirror of the read path in _mmioRead.
		if(a >= 0x05818000 && a < 0x05818004 && size >= 2 && this->cdBoard)
		{
			// The board's FIFO (#179), a long as two words, the upper first.
			if(size == 4) this->_cdWriteReg(CD_REG_DTR, static_cast<uint16_t>(value >> CD_REG_HALF_SHIFT), true);
			this->_cdWriteReg(CD_REG_DTR, static_cast<uint16_t>(value & CD_REG_WORD_MASK), true);
			return;
		}
		if(a >= 0x05818000 && a < 0x05818004 && size >= 2 &&
		   this->cd && this->cd->dt.active && this->cd->dt.writing)
		{
			this->_cdWriteDtr(value, size);
			return;
		}
		// Cartridge slot: mirror of the read path. `dirty` is set by the
		// cartridge when it writes its backup, and from it comes the backupDirty that makes the
		// orchestrator persist it.
		if(this->cart && a >= 0x02000000 && a < 0x05000000)
		{
			this->cart->writeMmio(a, value, size);
			if(this->cart->dirty) this->backupDirty = true;
			return;
		}
		// The NetLink's strobe after each access (#355): nothing is known to happen.
		if(a == NETLINK_ACCESS_STROBE_AT && this->_netlink()) return;
		this->_registerUnknown("W", a, size);
	}
// ==== chunk system_bus_17 ====
// Reads a big-endian register from a buffer according to the access size.
// ==== chunk system_bus_18 ====
uint32_t SystemBus::_readRegBE(const uint8_t* buf, uint32_t off, int size)
{
	if(size == 1) return buf[off];
	if(size == 2) return (static_cast<uint32_t>(buf[off]) << 8) | buf[off + 1];
	return (static_cast<uint32_t>(buf[off]) << 24) | (static_cast<uint32_t>(buf[off + 1]) << 16) | (static_cast<uint32_t>(buf[off + 2]) << 8) | buf[off + 3];
}

void SystemBus::_writeRegBE(uint8_t* buf, uint32_t off, uint32_t value, int size)
{
	if(size == 1) { buf[off] = value & 0xFF; return; }
	if(size == 2) { buf[off] = (value >> 8) & 0xFF; buf[off + 1] = value & 0xFF; return; }
	buf[off]     = (value >> 24) & 0xFF;
	buf[off + 1] = (value >> 16) & 0xFF;
	buf[off + 2] = (value >> 8) & 0xFF;
	buf[off + 3] = value & 0xFF;
}

// Command request: the host just wrote CR4. The CD block LOWERS CMOK -it is
// busy- and answers when it finishes (cdTick resolves it). See the timing model
// of the CD block at the beginning of the file.
//
// If there was already one pending it is resolved first: the firmware serves one at a time, and a
// game that steps on a command without waiting for CMOK is breaking the protocol — but the
// hardware still finishes what it was doing before accepting the new one.
void SystemBus::_cdCommandRequest()
{
	// One at a time: if another one was unanswered, the firmware finishes it before accepting
	// this one. It runs with ITS parameters, not with the ones just written.
	if(this->cdCmdPending >= 0)
	{
		if(alertHook) alertHook("cd-command-overlap", 0x05890024, 2, "a CD block command written before the one before it was answered");
		// Not read yet by the firmware: the new one takes its place and it never runs (interface.md 2).
		const double waited = this->plan
			? static_cast<double>(this->_writerCycle() - this->cdCmdAt) * CD_CLOCK_HZ / this->clockHz()
			: this->cdCmdWaited * CD_CYCLES_PER_SECTOR;
		if(this->cdDriveSaroo || waited >= CD_CMD_TAKEN_CYCLES) this->_cdResolveCommand();
	}
	// THE REQUEST IS CAPTURED HERE. The SH-1 reads CR1-CR4 at the moment it accepts the
	// command; after that the host can write whatever it wants, it no longer changes what was
	// requested. Without this capture, a command arriving while another one was pending
	// ran the old one READING THE NEW ONE'S REGISTERS.
	// From the host's latches (#80), which the block's responses and periodic reports never touch.
	for(uint32_t i = 0; i < 4; i++) this->cdCmdCr[i] = this->_readRegBE(this->cdHostCr.data(), i * 4, 2);
	this->cdHirq &= ~CD_HIRQ_CMOK;   // busy
	this->_cdUpdateIrq();
	// A SAROO's microcontroller answers in the block's place, sooner (CD_SAROO_SPEED): a read spends commands on every
	// sector, and with the block's wait a disc's 1 MB took 2.2 times the console's (#333).
	this->_cdEnsureDrive();
	this->cdCmdPending = this->cdDriveSaroo ? CD_SAROO_BASE_LATENCY / CD_SAROO_SPEED
		: this->_cdCommandCycles(this->cdCmdCr) / CD_CYCLES_PER_SECTOR;
	this->cdCmdWaited = 0;
	this->cdCmdAt = this->plan ? this->_writerCycle() : 0;
}

// Runs the pending command with the parameters captured when it was accepted.
void SystemBus::_cdResolveCommand()
{
	this->cdCmdPending = -1;
	// _cdCommand() reads the request from cdCmdCr. It used to be put back into the CRs first, where the host would
	// read its own request until the response came; the host reads only responses there (#80).
	this->_cdCommand();
}

// Records an access to unmodeled hardware (for the "what is missing" radar).
//
// The normal case is NOT a different address each time: it is the SAME one repeated thousands of
// times, because a game that polls hardware we do not have polls it in a loop. Measured
// on 25-07-2026 with diag/radar-cost.mjs: Sega Rally writes 3,943 times per frame
// to 0x0582503d — 2,760,003 accesses in 700 frames over 2 distinct addresses in
// total. Building the key ("W:0x0582503d": a toString(16) + a padStart + two
// concatenations, three new objects) and touching the Map on each one cost
// 0.58 ms/frame. And it was invisible: this lives behind this.logging, which in index.html
// is TRUE and in headless.mjs FALSE, so the browser paid for it in full and
// no headless probe measured it.
//
// Now the repetition only increments a counter; the key is built when the
// address CHANGES, or when someone reads the radar (the mmioUnknown getter flushes first).
// The radar loses nothing: the total per address is the same.
void (*SystemBus::unknownWriteHook)(uint32_t a, int size) = nullptr;

namespace
{
	// The boot ROM's area, and the registers a program can only read (ST-013-R3 4.6-4.9: EDSR, LOPR, COPR, MODR;
	// ST-058-R2 2: TVSTAT, HCNT, VCNT). No ROM cartridge is emulated.
	constexpr uint32_t BOOT_ROM_END = 0x00100000;
	struct BusRange { uint32_t at, end; };
	constexpr BusRange READ_ONLY[] = { { 0x05D00010, 0x05D00018 }, { 0x05F80004, 0x05F80006 }, { 0x05F80008, 0x05F8000C } };
}

void SystemBus::_romWrite(uint32_t a, int size)
{
	if(a < BOOT_ROM_END) alertHook("rom-write", a, size, "a write to the boot ROM");
}

void SystemBus::_alertRegisterWrite(uint32_t a, int size)
{
	for(const BusRange& r : READ_ONLY)
		if(a < r.end && a + size > r.at) alertHook("rom-write", a, size, "a write to a read-only register");
	if((a >= 0x05D00000 && a < 0x05D00018) || (a >= 0x05F80000 && a < 0x05F80120)) alertHook("register-write", a, size, "");
}
std::atomic<void (*)(const std::string&, uint32_t, int)> SystemBus::radarHook{ nullptr };
std::atomic<void (*)(const uint16_t[4])> SystemBus::cdCommandHook{ nullptr };

void SystemBus::_registerUnknown(const std::string& type, uint32_t a, int size)
{
	if(unknownWriteHook && type == "W") unknownWriteHook(a, size);
	if(const auto radar = radarHook.load(std::memory_order_relaxed)) radar(type, a, size);
	if(!this->logging) return;
	a = static_cast<uint32_t>(a);
	if(a == this->_descAddr && type == this->_descType){ this->_descN++; return; }
	this->_descDump();
	this->_descAddr = a; this->_descType = type; this->_descN = 1;
}

// Moves the accumulator into the Map. Called by the address change and by the getter below.
void SystemBus::_descDump()
{
	if(this->_descN == 0) return;
	char hex[16];
	snprintf(hex, sizeof(hex), "%08x", this->_descAddr);
	std::string key = this->_descType + ":0x" + std::string(hex);
	auto it = this->_mmioUnknown.find(key);
	if(it == this->_mmioUnknown.end()) {
		this->_mmioUnknown[key] = this->_descN;
	} else {
		it->second += this->_descN;
	}
	this->_descN = 0;
}

// The radar, up to date. It is a getter so whoever reads it (the index.html panel, the
// diag/ probes) does not have to know an accumulator exists: it is still a Map
// with .entries() / .size / .clear() as always.
std::map<std::string, int32_t>& SystemBus::mmioUnknown()
{
	this->_descDump();
	return this->_mmioUnknown;
}
// ==== chunk system_bus_fls (hand port) ====
// The CD block's filesystem machine. In the JS these are three generators (_cdFlsTakeBuf,
// _cdFlsRead, _cdFlsCoroutine) that _cdFlsStep resumes once per tick with fls.gen.next().
// C++17 has no generators, so it is a resumable state machine with the same behaviour, tick
// for tick: the only suspension point is _cdFlsTakeBuf waiting for a sector in the partition
// (`while(cd.part[fls.pnum].length === 0) yield;`). fls.genStep says where it stopped and
// fls.readI how far a suspended _cdFlsRead got; everything else the JS keeps in locals is
// recomputed from fls, as it does not change while suspended.
//   genStep 0: not started      1: auth, waiting for the first sector
//   2: looking for the PVD      3: directory, reading a record's length byte
//   4: directory, reading the rest of the record

// Takes the next sector of the partition into pbuf. False when there is none yet: the JS
// yields there, and the C++ caller returns false to come back to the same point.
bool SystemBus::_cdFlsTakeBuf()
{
	CdState& cd = *this->cd;
	CdFls& fls = cd.fls;
	// A disc check reads behind the sectors the partition held: they stay there (spec/cdblock/auth.md, native.md
	// auth#15).
	const size_t at = fls.doAuth ? fls.authHeld : 0;
	if(cd.part[fls.pnum].size() <= at) return false;
	const int32_t b = cd.part[fls.pnum][at];
	cd.part[fls.pnum].erase(cd.part[fls.pnum].begin() + static_cast<std::ptrdiff_t>(at));
	const uint32_t base = static_cast<uint32_t>(b) * CD_SECTOR_SIZE;
	// User data: +24 in mode2 sectors (they have a subheader), +16 in mode1 ones.
	const uint32_t start = base + ((cd.data[base + 15] == 0x02) ? 24 : 16);
	std::memcpy(fls.pbuf.data(), cd.data.data() + start, 2048);
	this->_cdBufFree(b);
	this->_cdVerifyResume();
	return true;
}

// Reads `count` bytes of the current file/directory into `dest` (FLS_READ),
// asking for new sectors as the current sector runs out. False when it stopped waiting for a
// sector: fls.readI keeps how many bytes it had read, to go on from there.
bool SystemBus::_cdFlsRead(uint8_t* dest, uint32_t off, uint32_t mask, uint32_t count)
{
	CdFls& fls = this->cd->fls;
	for(; fls.readI < count; fls.readI++)
	{
		if(fls.pbufOffs == 0 && !this->_cdFlsTakeBuf()) return false;
		if(dest) dest[(off + fls.readI) & mask] = fls.pbuf[fls.pbufOffs];
		fls.pbufOffs = (fls.pbufOffs + 1) % 2048;
		fls.totalCount++;
	}
	fls.readI = 0;
	return true;
}

// The filesystem operation itself: disc authentication, or locating the PVD
// and walking a directory filling the file info table.
// True when the JS generator would be done; false when it is waiting for a sector.
bool SystemBus::_cdFlsCoroutine()
{
	CdState& cd = *this->cd;
	CdFls& fls = cd.fls;

	switch(fls.genStep)
	{
	case 0:
		if(fls.doAuth)
		{
			// --- Auth Device: read the first sector and look for the Saturn magic ---
			this->_cdFlsBuildFilter(fls.pnum, 0, 0, 0, 0);
			// 0xFF marks "authenticating": the drive delivers sectors (the gate in
			// _cdDriveStep looks at authType) but no real value is ready yet.
			cd.authType = 0xFF;
			this->_cdInitSeek(0x800000 | 0x96, 0, 0, 0, false);   // FAD 0x96 = 150 = LBA 0
			fls.genStep = 1;
			goto authWait;
		}
		// --- Locate the root directory (only once per disc) ---
		this->_cdSetConnectionDrive(fls.pnum);
		cd.filters[fls.pnum].connTrue = fls.pnum;
		cd.filters[fls.pnum].connFalse = 0xFF;
		if(!cd.rootDirValid)
		{
			this->_cdFlsBuildFilter(fls.pnum, 0, 0, 0, 0);
			// FAD 0xA6 = 166 = LBA 16: start of the volume descriptors.
			this->_cdInitSeek(0x800000 | 0xA6, 0, 0, 0, false);
			fls.genStep = 2;
			goto pvdWait;
		}
		goto dirStart;

	case 1:
	authWait:
	{
		// The header is looked for in up to 15 sectors from frame 150, ending at the first that isn't mode 1
		// (spec/cdblock/auth.md, "The disc check", step 3, native.md auth#3).
		//? The ring check that follows it isn't made: an image carries no ring, and its disc is taken as pressed.
		const char* magic = "SEGA SEGASATURN ";
		bool ok = false;
		for(;;)
		{
			if(cd.part[fls.pnum].size() <= fls.authHeld) return false;
			const bool mode1 = cd.data[cd.part[fls.pnum][fls.authHeld] * CD_SECTOR_SIZE + 15] == 0x01;
			this->_cdFlsTakeBuf();
			fls.pbufOffs = 0;
			ok = std::memcmp(fls.pbuf.data(), magic, 16) == 0;
			if(ok || !mode1 || ++fls.totalCount >= 15) break;
		}
		cd.authType = ok ? 0x04 : 0x02;   // 4 = valid Saturn disc, 2 = non-Saturn data

		this->_cdSetConnectionDrive(0xFF);
		this->_cdInitSeek(0x800000 | 0x96, 0x800000, 0, 0, false);
		goto done;
	}

	case 2:
	pvdWait:
		for(;;)
		{
			if(!this->_cdFlsTakeBuf()) return false;
			// It stops on leaving the descriptors ("CD001") or at the terminator.
			const bool isCd001 = (fls.pbuf[1] == 0x43 && fls.pbuf[2] == 0x44 &&
			                      fls.pbuf[3] == 0x30 && fls.pbuf[4] == 0x30 && fls.pbuf[5] == 0x31);
			if(!isCd001 || fls.pbuf[0] == 0xFF) break;
			if(fls.pbuf[0] == 0x01)   // PVD: carries the root's record at +156
			{
				this->_cdReadRecord(cd.rootDir.data(), 0, fls.pbuf.data() + 156);
				cd.rootDirValid = true;
				break;
			}
		}
		if(!cd.rootDirValid) goto done;

	dirStart:
	{
		// --- Walk the requested directory and fill the file info table ---
		// fiaoffs >= 256 means "the root directory"; otherwise it is the table
		// entry left by the previous Read Dir.
		const bool fromRoot = (fls.fiaoffs >= 256);
		const uint8_t* table = fromRoot ? cd.rootDir.data() : cd.fileInfo.data();
		const uint32_t tOff = fromRoot ? 0 : (fls.fiaoffs * CD_FI_SIZE);
		const uint32_t fad = this->_cdFiFad(table, tOff);
		const uint32_t size = this->_cdFiSize(table, tOff);

		this->_cdClearPartition(fls.pnum);
		// A directory's sectors are its data length / 2048 rounded down (spec/cdblock/files.md, native.md files#2).
		this->_cdFlsBuildFilter(fls.pnum, fad, size >> 11,
			CD_FMODE_FADR, table[tOff + 10]);
		fls.totalMax = size & ~2047u;
		this->_cdInitSeek(0x800000 | fad, 0, 0, 0, false);

		fls.totalCount = 0;
		fls.pbufOffs = 0;
		fls.recordCount = 0;
		cd.fileInfoValid = false;
		fls.readI = 0;
	}

		while(fls.totalCount < fls.totalMax)
		{
			fls.record.fill(0);
			fls.genStep = 3;
	case 3:
			// First byte = record length. 0 = padding up to the next sector.
			if(!this->_cdFlsRead(fls.record.data(), 0, 0xFF, 1)) return false;
			if(!fls.record[0]) continue;
			fls.genStep = 4;
	case 4:
			if(!this->_cdFlsRead(fls.record.data(), 1, 0xFF, fls.record[0] - 1u)) return false;

			if(fls.recordCount < 2)
			{
				// The first two entries of every ISO9660 directory are "." and "..".
				this->_cdReadRecord(cd.fileInfo.data(), (fls.recordCount & 0xFF) * CD_FI_SIZE, fls.record.data());
			}
			else if(fls.recordCount >= fls.fioffs)
			{
				if(fls.recordCount == fls.fioffs)
				{
					cd.fileInfoOffs = fls.recordCount;
					cd.fileInfoCount = 0;
					cd.fileInfoMore = false;
				}
				else if(cd.fileInfoCount == 0xFE)
				{
					// The table is full: the game has to ask for the next batch.
					cd.fileInfoMore = true;
					break;
				}
				this->_cdReadRecord(cd.fileInfo.data(), ((2 + cd.fileInfoCount) & 0xFF) * CD_FI_SIZE, fls.record.data());
				cd.fileInfoCount++;
			}
			fls.recordCount++;
		}

		// A directory with only "." and ".." has no window to report.
		if(fls.recordCount <= 2)
		{
			cd.fileInfoOffs = 0;
			cd.fileInfoCount = 0;
			cd.fileInfoMore = false;
		}
		cd.fileInfoValid = true;
		goto done;
	}

done:
	if(!fls.doAuth) this->_cdClearPartition(fls.pnum);
	else cd.lastDest = 0xFF;   // no sector of the check's counts as one that reached a partition (buffer#19)
	// Every request ends with the drive paused (spec/cdblock/files.md). A disc check sends it back to frame 150 above.
	if(!fls.doAuth)
	{
		cd.playEndIrq = 0;
		cd.playEnd = 0x800000;
		cd.phase = "paused";
		cd.pos.status = CD_ST_PAUSE;
	}
	return true;
}

// One step of the filesystem machine. Returns true when the operation
// finished (or was aborted): the caller fires EFLS.
bool SystemBus::_cdFlsStep()
{
	CdState& cd = *this->cd;
	CdFls& fls = cd.fls;
	if(!fls.active && !fls.abort) return false;
	// Auth Device's wait on the console's drive (#254), a drive step at a time.
	if(!fls.abort && fls.authDelay > 0) { fls.authDelay--; return false; }

	if(!fls.abort)
	{
		fls.gen = true;
		if(!this->_cdFlsCoroutine()) return false;   // continues: waits for more sectors
	}
	// Finished or aborted: release the state and leave the drive still.
	this->_cdFlsReset();   // also puts genStep, readI and gen back to the start
	cd.playEndIrq = 0;
	cd.playEnd = 0x800000;
	cd.playRepeat = 0;
	return true;
}

// ==== chunk system_bus_hand (hand port) ====

// TVMD screen geometry (see tvGeometry): bus.js BUS_HRESO_WIDTH / BUS_VRESO_HEIGHT
const uint32_t SystemBus::BUS_HRESO_WIDTH[8] = { 320, 352, 640, 704, 320, 352, 640, 704 };
const int32_t SystemBus::BUS_VRESO_HEIGHT[4]  = { 224, 240, 256, -1 };   // -1 = "Not Allowed": do not touch the height
// TVMD's low byte in the register area, LSMD's bits there (7-6) and its single-density value, and TVSTAT's ODD
// (ST-058-R2 pp. 16-17, p. 22; #70)
const uint32_t SystemBus::BUS_TVMD_LOW = 0x01;
const int SystemBus::BUS_LSMD_SHIFT = 6;
const int SystemBus::BUS_LSMD_MASK = 0x3;
const int SystemBus::BUS_LSMD_SINGLE = 2;
const uint16_t SystemBus::BUS_TVSTAT_ODD = 0x0002;
// TVSTAT's VBLANK flag, bit 3: 1 during the vertical retrace, 0 during the vertical scan (ST-058-R2 p.22)
const uint16_t SystemBus::BUS_TVSTAT_VBLANK = 0x0008;
// TVMD HRESO's mask, the first exclusive monitor value and its lines (ST-058-R2 pp. 16-17; #69)
const uint32_t SystemBus::BUS_HRESO_MASK = 0x7;
const uint32_t SystemBus::BUS_HRESO_EXCLUSIVE = 4;
const int32_t SystemBus::BUS_EXCLUSIVE_LINES = 480;

// The JS comp(n): a SharedArrayBuffer where the browser can share it with the VDP1 worker, a plain
// buffer otherwise. The native core has no worker: always a plain zeroed buffer of n bytes.
std::vector<uint8_t> SystemBus::createCompBuffer(uint32_t size)
{
	return std::vector<uint8_t>(size, 0);
}

// The JS has no destructor. The bus creates the SCU DSP and the SCSP engine itself (its
// constructor), so it frees them; the CPUs, VDPs, reader and cartridge belong to whoever
// connected them; the CD state is a unique_ptr.
SystemBus::~SystemBus()
{
	delete this->scuDsp;
	delete this->scspEngine;
}


}
