/**
 *    Name:         system_bus.h
 *    Description:  Sega Saturn System Bus (memory map, MMIO, SCU, SMPC, CD Block, SCSP, VDP); a line-for-line port of htmlsaturn's bus.js.
 *    Version:      0.1.45
 *    Created:      16-11-2026
 *    Modified:     28-12-2026 (0.1.45: #375, _cdSeekSteps' readsOn), 27-12-2026 (0.1.44: #359, the VDP2 memory writes made under the display, by line), 27-12-2026 (0.1.43: #354, the seek table and the auth's wait in cd/cd_drive_times.h), 27-12-2026 (0.1.42: #351, PortHandshake), 26-12-2026 (0.1.41: #333, CD_SAROO_SPEED), 26-12-2026 (0.1.40: #313, the SCU's DMA and the DMAC at the CD block board), 22-12-2026 (0.1.39: #329, vdp1EraseManual is a rig's; 0.1.38: #329, VDP1_VBE_TAKEN_AT and VBE's level kept; 0.1.37: #284, CD_SEEK_CONSOLE_US and the seek's report; 0.1.36: #328, ringWatch and initiator), 21-12-2026 (0.1.35: #314, scuDmaEndKept; 0.1.34: #299, cdDriveNext and _cdDriveSwap; 0.1.28: #273, HCOUNT_SYNC_AT and _hCounterOfDot; 0.1.29: #161, vdp1EraseDisplayManual; 0.1.30: #267, doorbellBurstCycles' comment: the burst's cycles are the slave's time; 0.1.31: #269, rtcWeekdayOffset; 0.1.32: #171, smpcEvent and SmpcPending's at; the INTBACK's times less intback_display's own path; 0.1.33: #270, SMPC_TIME_INTBACK_STATUS_US and SMPC_VBLANK_IN_BUSY_US), 18-12-2026 (0.1.27: #297, vblankOutInterrupt), 17-12-2026 (0.1.25: #280, scuRisePassed; 0.1.26: main's 0.1.24 merged, #285, CD_PEND_LATE_SECTORS and
 *                  pendLateRest), 16-12-2026 (#232: OREG31 by its name; #250: the DSP's DMA waits for the SCU DMA engine; 0.1.20: #142,
 *                  a Play or Seek position's codes by name; 0.1.21: cheviman/saturn-fullset#688, slaveBurstStep; 0.1.22: #272, a DMA run's step
 *                  takes three values; 0.1.23: #204, AIACK as written; #173, Get Hardware Info's answer by name;
 *                  0.1.24: #280, scuHeld in scuPending's place)
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>
#include <optional>
#include <array>
#include <vector>
#include <string>
#include <functional>
#include <memory>
#include <atomic>
#include <map>

#include "bus.h"
#include "cd/cd_board.h"
#include "cd/cd_drive_times.h"

// The write buffer, 16-bit words (the VDP2's bus to a bank), a longword two. ST-058-R2 p. 36: no write access wait
// cycle is entered when the two word write access happens at least twice, read as: some writes don't wait; the
// manual gives no depth. Fitted (#76) to the console's writes with the display on and no CPU timing (sdk/tests/compress
// 0.2.0's trace disc, US Model 2, 29-11-2026), cycles a byte into VDP2 VRAM, console against the native at depth 2 to 6
// (window 265):
//   Huffman's lone byte writes, MTEX 217.7: 282.5, 248.2, 221.4, 198.1, 181.8; PCM8 328.5: 479.6, 388.1, 329.2, 304.4,
//   304.4. RLE, MTEX 53.4: 55.1, 54.7, 54.2, 53.8, 53.3; PCM8 50.3: 55.7, 53.5, 51.2, 50.6, 50.3.
// Only 4 puts Huffman's two within 2% (3 is 14% and 18% over, 5 is 9% and 7% under). bus_timing's four display-on
// figures pass at every depth from 2 to 16: their runs are long enough that the blankings alone set them.
#define VDP2_WRITE_BUFFER_WORDS	4

namespace saturn {

class StateIo;   // machine/state_io.h: the save state's walk (#91)

// Forward declarations
class Sh2;
class Scheduler;
class ScuDspEngine;
class Vdp1;
class Vdp2;
class ScspEngine;
class RingWatch;   // scsp/ring_watch.h (#328)
class WriteRecord; // system_bus/write_record.h (#321)
class CdReader;
class Cartridge;
class NetLink;
class M68k;
class M68kCore;

// The SMPC's two peripheral ports, and the connectors of a SATURN 6P multitap (ST-169-R1 table 3.7).
constexpr int SMPC_PORTS = 2;
constexpr int SMPC_6P_CONNECTORS = 6;

// What the harness plugs into a port or a 6P connector (#18), by the names --input gives them (frame_io.cpp).
enum ControllerKind : uint8_t
{
	CONTROLLER_NONE,
	CONTROLLER_PAD,        // SATURN pad, ID 02H (ST-169-R1 table 3.10)
	CONTROLLER_PAD3D,      // 3D Control Pad, ID 16H (libyaul's and bus.js's format, in no manual read)
	CONTROLLER_WHEEL,      // Arcade Racer, ID 13H (Arcade Racer bulletin, table 1)
	CONTROLLER_MOUSE,      // SATURN mouse, ID E3H (ST-169-R1 table 3.16)
	CONTROLLER_KEYBOARD,   // SATURN keyboard, ID 34H (ST-169-R1 table 3.20)
	CONTROLLER_MISSION,    // Mission Stick in three-axis mode, ID 15H (Mission Stick bulletin, table 1.1)
	CONTROLLER_MISSION6,   // Mission Stick in six-axis mode, ID 19H (Mission Stick bulletin, table 2.1)
	CONTROLLER_MD3,        // Mega Drive 3-button pad, ID E1H (ST-169-R1 table 3.14)
	CONTROLLER_MD6,        // Mega Drive 6-button pad, ID E2H (ST-169-R1 table 3.15)
	CONTROLLER_GUN,        // Stunner / Virtua Gun: no INTBACK format, read in SH-2 direct mode (Stunner bulletin)
	CONTROLLER_6P          // SATURN 6P multitap, ports only (ST-169-R1 table 3.21)
};

// The kind's --input name ("none", "pad", "pad3d", "wheel", "mouse", "keyboard", "mission", "mission6", "md3",
// "md6", "gun", "6p"), and back; false for a name that is none of them.
const char* controllerKindName(ControllerKind kind);
bool controllerKindFromName(const std::string& name, ControllerKind& kind);

// One controller's state, as the harness sets it. Each kind's report takes the fields its format has: the
// buttons are bits as the cable sends them (0 = pressed, except the mouse's), the axes unsigned bytes.
struct Controller
{
	ControllerKind kind = CONTROLLER_NONE;
	uint8_t a = 0xFF;   // 1st data byte: Right Left Down Up Start A C B (MD 3B and 6B, keyboard, wheel, Mission Stick alike)
	uint8_t b = 0xFF;   // 2nd data byte's buttons: R X Y Z L (MD 6B: MODE X Y Z; wheel: X Y Z)
	uint8_t ax = 0x80, ay = 0x80, az = 0x80;   // stick axes (3D pad, Mission Stick); AZ is the Mission Stick's throttle
	uint8_t ar = 0x00, al = 0x00;              // the 3D pad's triggers
	uint8_t bx = 0x80, by = 0x80, bz = 0x80;   // the Mission Stick's second stick, six-axis mode
	uint8_t wheel = 127;   // the Arcade Racer's AX: left 0, right 255, centre 127 (Arcade Racer bulletin, table 1)
	uint8_t mouseButtons = 0x00;   // [3]Start [2]Middle [1]Right [0]Left, 1 = pressed (ST-169-R1 table 3.16)
	int32_t mouseDx = 0, mouseDy = 0;   // the movement each report carries, signed
	uint8_t key = 0;   // the keyboard's key number, D7-D0 (table 3.20)
	bool keyMake = false, keyBreak = false, capsLock = false, numLock = false, scrollLock = false;
	uint16_t gunX = 0, gunY = 0;   // the Stunner: the dot and line where its photodiode sees the beam
	bool gunTrigger = false, gunStart = false;
	bool gunLight = false;   // the spot at (gunX, gunY) is bright enough to be seen, every frame while it is set
};

// A 3-line handshake peripheral while the program reads its port itself (SH-2 direct mode, ST-169-R1 p.87): what
// it keeps between the program's edges.
struct PortHandshake
{
	bool selected = false;    // TH is low: a reading is in progress
	bool tr = true;           // TR as the peripheral last saw it, which TL answers with
	uint32_t changes = 0;     // TR's changes since TH fell: which nibble is on the lines
};

class SystemBus : public Bus {
public:
	// The save state's walk (#91): every member that changes while the machine runs, saved and loaded in one order.
	void serialize(StateIo& s);
    // --- Constants ---
    static constexpr uint8_t SMPC_AREA_JAPAN     = 0x01;   // Japan                    -> NTSC
    static constexpr uint8_t SMPC_AREA_ASIA_NTSC = 0x02;   // Asia NTSC                -> NTSC
    static constexpr uint8_t SMPC_AREA_NA        = 0x04;   // North America            -> NTSC
    static constexpr uint8_t SMPC_AREA_CSA_NTSC  = 0x05;   // Central/S. America NTSC  -> NTSC
    static constexpr uint8_t SMPC_AREA_KOREA     = 0x06;   // Korea                    -> NTSC
    static constexpr uint8_t SMPC_AREA_ASIA_PAL  = 0x0A;   // Asia PAL                 -> PAL
    static constexpr uint8_t SMPC_AREA_EU_PAL    = 0x0C;   // Europe                   -> PAL
    static constexpr uint8_t SMPC_AREA_CSA_PAL   = 0x0D;   // Central/S. America PAL   -> PAL
    static constexpr uint8_t SMPC_AREA_MASK_PAL  = 0x08;   // bit 3 set = PAL region
    // SMEM: the SMPC's battery-backed memory is 4 bytes (ST-169-R1 p.44, SETSMEM: "a 4-byte battery backupable
    // memory"; Table 2.2: SETSMEM takes IREG0-3), and the INTBACK status returns it in OREG12-15 (p.41).
    static constexpr int SMPC_SMEM_BYTES = 4;
    static constexpr int SMPC_OREG_SMEM1 = 0xC;   // OREG12 = SMEM1, up to OREG15 = SMEM4 (ST-169-R1 p.41)
    // SMPC_RE_BIOS_PAL is a regex in JS, handled in .cpp or via string matching.
    // The SMPC's command codes (ST-169-R1 Tables 2.1-2.3, p.12).
    // COMREG and SF, by their offset in the SMPC's register file (ST-169-R1, Table 2.1: 2001FH and 20063H).
    static constexpr uint32_t SMPC_COMREG_AT = 0x1F;
    static constexpr uint32_t SMPC_SF_AT = 0x63;
    // OREG31, where the SMPC puts the code of the command it begins (ST-169-R1 Figure 1.3, p.5: 2010005FH; p.21) (#232).
    static constexpr uint32_t SMPC_OREG31_AT = 0x5F;
    static constexpr uint8_t SMPC_SF_BUSY = 0x01;
    static constexpr uint8_t SMPC_CMD_MSHON = 0x00;
    static constexpr uint8_t SMPC_CMD_SSHON = 0x02;
    static constexpr uint8_t SMPC_CMD_SSHOFF = 0x03;
    static constexpr uint8_t SMPC_CMD_SNDON = 0x06;
    static constexpr uint8_t SMPC_CMD_SNDOFF = 0x07;
    static constexpr uint8_t SMPC_CMD_CDON = 0x08;
    static constexpr uint8_t SMPC_CMD_CDOFF = 0x09;
    static constexpr uint8_t SMPC_CMD_SYSRES = 0x0D;
    static constexpr uint8_t SMPC_CMD_CKCHG352 = 0x0E;
    static constexpr uint8_t SMPC_CMD_CKCHG320 = 0x0F;
    static constexpr uint8_t SMPC_CMD_INTBACK = 0x10;
    static constexpr uint8_t SMPC_CMD_SETTIME = 0x16;
    static constexpr uint8_t SMPC_CMD_SETSMEM = 0x17;
    static constexpr uint8_t SMPC_CMD_NMIREQ = 0x18;
    static constexpr uint8_t SMPC_CMD_RESENAB = 0x19;
    static constexpr uint8_t SMPC_CMD_RESDISA = 0x1A;
    // The commands' execution times in microseconds: the minimum each command's page gives, its maximum being XXX
    // (ST-169-R1 p.22-46; Tables 2.1-2.3, p.12). They are the SMPC's firmware steps, so they are kept in time and
    // turned into SH-2 cycles at the clock in force when the command is issued (clockHz()).
    static constexpr double SMPC_TIME_30_US = 30.0;     // MSHON SSHON SSHOFF SNDON SNDOFF RESENAB RESDISA (p.22-26, 33-34)
    static constexpr double SMPC_TIME_40_US = 40.0;     // CDON CDOFF (p.27-28), SETSMEM (p.44)
    static constexpr double SMPC_TIME_SETTIME_US = 70.0;   // p.46
    static constexpr double SMPC_TIME_100MS_US = 100000.0;   // SYSRES CKCHG352 CKCHG320: "100 msec +" (p.29-31)
    // Two times the console gave past the pages' minimums (#169: sdk/tests/clock_change through SAROO, 04-12-2026,
    // the SH-2's FRT at phi/8 from the COMREG write to the NMI's handler), less the disc's own path, the 6 ticks
    // (5-7) it read on the native with the NMI at the write.
    // NMIREQ, in the 320 mode with no clock change before: 181 ticks, 52.1 us at 26.8741 MHz. SF still read busy.
    static constexpr double SMPC_NMIREQ_NMI_US = 52.1;
    //? How long after its NMI NMIREQ's SF falls isn't measured: it read busy right after the handler. 10 us here.
    static constexpr double SMPC_NMIREQ_SF_AFTER_NMI_US = 10.0;
    // CKCHG352 from the 320 mode: 362,140 and 362,162 ticks. Kept in the SH-2's cycles, what the FRT counted: the
    // clock changes somewhere within the command (about 101 ms if at its start).
    //? Where it changes isn't measured, nor CKCHG352 issued in the 352 mode or on PAL (the same cycles here), nor
    //? CKCHG320's time (p.31's 100 ms at the clock in force at the write).
    static constexpr double SMPC_CKCHG352_CYCLES = (362151 - 6) * 8;
    // INTBACK's status: the SMPC finishes reading the status some 300 us after the INTBACK command is issued, and an
    // SMPC interrupt request follows (p.17). The 320 ms of p.12 and p.36 is the INTBACK's maximum, with its peripheral
    // data (which ends by V-BLANK-IN at the latest, p.50). The console's (#104: sdk/tests/intback_session 0.1.0
    // through SAROO, 04-12-2026, IREG0 01H and IREG1 08H, the master at 26.87 MHz on its FRT at /128): the status's
    // interrupt 56-57 ticks after the COMREG write in all six cases, 267-272 us with the handler's entry in it.
    // Measured finer since (#270: sdk/tests/smpc_intback_when through SAROO, 13-12-2026, cheviman/saturn-fullset#744,
    // the FRT at /8, IREG1 5AH, 30 shots a point): the request seen in IST 875-877 ticks after COMREG, 300 us before
    // V-BLANK-IN and 600 us after it. The disc polls IST and reads the FRT, a path of 31 cycles on the native, the
    // middle of what it read with the status's end at its own cycle (#171): 910-914 ticks against 7,257 cycles here,
    // then 873-877 and 872-874 against 6,969. The middle of the console's range, 7,008 cycles, less it is 6,977
    // cycles, 259.6 us. #104's figure holds it too, the handler's entry taken off (56 ticks of 128 cycles less ~160).
    //? The native's pass of that poll is about 4 ticks, where the console's spread of 2 says 2 at most: the native
    //? reads within 2 ticks of the console's figures, not inside them.
    //? The status alone (IREG1 PEN 0) is not measured: it is taken to take the same.
    static constexpr double SMPC_TIME_INTBACK_STATUS_US = 259.6;
    // The SMPC starts an INTBACK's status later when its command lands on V-BLANK-IN: smpc_intback_when's request came
    // 996-1012 ticks after a COMREG written as the disc saw V-BLANK-IN, 119-137 ticks (35-41 us) more than elsewhere
    // in the field (#270), and spread over 16 ticks where the other points spread over 2. The SMPC is taken as busy
    // from V-BLANK-IN for this long, an INTBACK issued in it starting its status when it ends: the native's disc
    // writes COMREG 139-220 cycles after V-BLANK-IN, so the wait (960-1088 cycles) and that point give 1,204 cycles,
    // 44.8 us, and the spread follows where the write lands, as on the console.
    //? Only the three points were measured: how long the SMPC is busy, whether a command issued before V-BLANK-IN
    //? and still running then waits too, and whether the other commands wait, are not; here the INTBACK's status
    //? alone, issued in the span.
    static constexpr double SMPC_VBLANK_IN_BUSY_US = 44.8;
    //? A batch of peripheral data is given 2000 SH-2 cycles (~75 us, htmlsaturn's figure for the whole INTBACK) from
    //? V-BLANK-OUT, where the collection begins (p.17, p.56, #104), or from the continue that asks for it after
    //? that; how long the console's SMPC takes to read a port isn't given. Also the time of a command that isn't in
    //? Tables 2.1-2.3.
    static constexpr int SMPC_LATENCY_CMD = 2000;
    // An INTBACK for the peripherals alone, on the console (#155: sdk/tests/intback_display 0.2.0 through SAROO,
    // 04-12-2026; a standard pad on port 1, port 2 empty, the master at 26.87 MHz timing on its FRT at /32, 8 runs a
    // case). IREG1's OPE (bit 1, ST-169-R1 p.38): 0 the acquisition time optimized, 1 not.
    // The disc reads the FRT in its interrupt handler, so its figures hold its own path from the COMREG write to that
    // read too (the interrupt's acceptance and the trampoline): 162-164 cycles (about 5 ticks, 6.1 us) on the native,
    // where the SMPC's time is known to the cycle since its end is an event at its own (#171). The SMPC's times below
    // are the console's figures, the middle of each range, less that path; until #171 they were the figures as read,
    // and the native's answer came 5 ticks late at best, up to a line late at worst.
    //? The path is the native's SH-2 and bus: on the console it is not measured apart.
    // Not optimized and issued in V-BLANK: its interrupt 1484-1491 ticks after the COMREG write 16 lines into V-BLANK,
    // 250-258 ticks (298-307 us) after V-BLANK-OUT as the disc places it, where the collection begins (p.56). Taken
    // from the COMREG write, which the disc times: the native's V-BLANK-OUT stood 3.5 ticks (4.2 us) off the middle of
    // the console's range with 300 us here.
    //? The console spreads over 7 ticks where the native's polling gives 2: why is not known.
    static constexpr double SMPC_PERIPH_COLLECT_US = 304.2;
    // Not optimized and issued with the display active: 370-371 ticks (441-442 us) after the COMREG write, wherever
    // in the display (lines 16 and 112), less the disc's path: 435.1 us.
    static constexpr double SMPC_PERIPH_AT_ONCE_US = 435.1;
    // Optimized: peripheral data gathering starts as near to V-BLANK-IN as feasible, the measured
    // collection time plus "a 1 msec margin" (p.55-56). Measured: the interrupt 782-966 ticks (931-1150 us) before
    // V-BLANK-IN, issued at line 16, 112 or 200 of the display or 2 lines into V-BLANK (then in the next field).
    static constexpr double SMPC_PERIPH_OPTIMIZED_MARGIN_US = 1000.0;
    // Optimized and issued later than that point (line 222): 380-381 ticks (452-454 us) after the COMREG write, less
    // the disc's path: 447.0 us.
    static constexpr double SMPC_PERIPH_OPTIMIZED_AT_ONCE_US = 447.0;
    // An optimized INTBACK sent 300 us before V-BLANK-IN gets no interrupt (#287: sdk/tests/smpc_intback_when,
    // smpc_intback_when_ope0 through SAROO, 16-12-2026, 30 of 30 in two runs): its collection, SMPC_PERIPH_OPTIMIZED_
    // AT_ONCE_US long, can't end by V-BLANK-IN and is a time over (ST-169-R1 p.50). intback_display's line 222
    // was answered 453 us after the command (#155), so nearer than this to V-BLANK-IN it is answered. That shot goes
    // out 218-220 us before V-BLANK-IN, not the 127 us of a line 222: the disc counts lines of 53 ticks (a field's
    // over 263, cut to a whole tick) and a line is 53.4, on the console too.
    //? Where between 220 and 300 us the console stops answering, and why one sent at 220 is answered, is not
    //? measured: the middle of the two is taken.
    static constexpr double SMPC_PERIPH_ANSWERED_WITHIN_US = 260.0;
    // The first collection after that time over isn't optimized: it begins at V-BLANK-OUT (p.55-56) and, on the same
    // run, its answer came 13701-13679 us before the next V-BLANK-IN, this long after V-BLANK-OUT.
    //? 0.23 ms more than #155's not optimized collection (SMPC_PERIPH_COLLECT_US): why is not known.
    static constexpr double SMPC_PERIPH_AFTER_TIME_OVER_US = 535.6;
    static constexpr uint8_t SMPC_IREG1_OPE = 0x02;
    // The SR after the status of an INTBACK that asks for the peripherals too: 6FH on the console (#104,
    // intback_session's "end"), bit 7 at 0, NPE (bit 5) at 1 and the port modes (bits 3-0) at 11B; p.39 gives only
    // bits 7-5 for the status. With the status alone (IREG1 PEN 0) the native gives 40H, //? not measured.
    static constexpr uint8_t SMPC_SR_STATUS_PERIPHERALS = 0x6F;
    // A BREAK during the peripheral phase: SF falls 6 ticks of 128 cycles (~29 us at 26.87 MHz, +-1 tick) after the
    // IREG0 write, and no interrupt comes (#104, intback_session's "brk", one run shown).
    static constexpr double SMPC_BREAK_SF_US = 28.6;

    static constexpr uint8_t CD_ST_BUSY = 0x00; // busy (seeking, spinning up the motor...)
    static constexpr uint8_t CD_ST_PAUSE = 0x01; // paused on a sector
    static constexpr uint8_t CD_ST_STANDBY = 0x02; // motor stopped
    static constexpr uint8_t CD_ST_PLAY = 0x03; // playing/reading
    static constexpr uint8_t CD_ST_SEEK = 0x04; // seeking
    static constexpr uint8_t CD_ST_SCAN = 0x05; // scan (fast forward/rewind)
    static constexpr uint8_t CD_ST_OPEN = 0x06; // tray open
    static constexpr uint8_t CD_ST_NODISC = 0x07; // no disc
    // Get Hardware Info's answer on the console's own CD block (#173): CR2, CR3, and CR4 with a disc in and with none.
    static constexpr uint16_t CD_HWINFO_CR2 = 0x0002;
    static constexpr uint16_t CD_HWINFO_CR3 = 0x0000;
    static constexpr uint16_t CD_HWINFO_CR4_DISC = 0x0700;
    static constexpr uint16_t CD_HWINFO_CR4_NO_DISC = 0xFF00;
    // The drive's times (#235, #254), in ms and turned into drive sectors at CD_SECTORS_PER_SEC. The console's own drive,
    // measured by sdk/tests/cd_auth on a US Model 2 with an original disc (0.1.0 and 0.1.1, 10-12-2026), field counts
    // at 59.94 Hz: from the block's signature after CDON to Get Status's pause at FAD 96, 190 and 184 fields (3.12 s,
    // their middle; a CD-R took 154 on 15-12-2026); a Play of 16 sectors from that pause to PEND, 16 and 14 fields,
    // that is 16 sectors at 2x (107 ms) and 127-160 ms before the first one (143, their middle; the first Play after
    // the spin-up only, the one measured: given to every Play from a pause it hung Virtua Cop and VF2, which run on
    // the console, #235); Auth Device to EFLS,
    // the wait CD_AUTH_WAIT_CONSOLE_MS (cd_drive_times.h). The Play after Auth Device took 66 and 65 fields for 16
    // sectors (0.1.0, 0.1.1; cd_play 0.1.2: 942 ms to its first sector), against 14-16 before it: //? where the
    // console's auth leaves the pickup wasn't measured, so that seek back isn't modelled.
    // The ODE (the drive the native had until 15-12-2026, Sebas's decision of 25-07-2026: the CD block with an
    // optical drive emulator in the drive's place, no pickup): about 1 s to come up, one step of seek, no wait.
    static constexpr uint32_t CD_MS_PER_S = 1000;
    static constexpr uint32_t CD_SPINUP_CONSOLE_MS = 3120;
    static constexpr uint32_t CD_SPINUP_ODE_MS = 1000;
    static constexpr uint32_t CD_PLAY_LOCK_CONSOLE_MS = 143;
    static constexpr uint32_t CD_SEEK_ODE_STEPS = 1;
    // PEND comes late (#285): the console's own CD block raised it 12,457 and 12,465 FRT ticks (phi/32) after a play's
    // last CSCT (sdk/tests/cd_wait 0.2.0, END and PEND, 16-12-2026, SAROO 5253 CTRL 3000), its sector period 5,595
    // ticks (cd_wait 0.1.0 and 0.2.0); the native's drive finds the range's end one period after that CSCT, so the
    // rest, 1.23 periods, is a wait before PEND. A pause in that wait cancels it: cd_wait 0.1.0's EMPTY, the drive
    // paused 0.3 ms after the step that ends its play, read HIRQ 0DC5 on the console, no PEND (the native gave 0DD5).
    // The 143 ms of CD_PLAY_LOCK_CONSOLE_MS were fitted to whole fields, so these 8 ms fall in its spread.
    //? The status in that wait: the native reports PAUSE from the end step, the console's is not measured. Measured
    //? on Play's PEND only; EFLS at a file read's end stays where it was.
    static constexpr double CD_PEND_AFTER_LAST_CSCT_TICKS = 12461.0;   // the middle of 12,457 and 12,465
    static constexpr double CD_SECTOR_PERIOD_TICKS = 5595.0;
    static constexpr double CD_PEND_LATE_SECTORS = CD_PEND_AFTER_LAST_CSCT_TICKS / CD_SECTOR_PERIOD_TICKS - 1.0;
    // Every other seek of the console's own drive takes its time by distance (#284): CD_SEEK_CONSOLE_US, in
    // cd_drive_times.h, with the board's (#354).
    // While the drive plays, a Play a few sectors ahead is reached by reading on to it: 16 sectors ahead, cd_play's
    // three times were 114.1 ms (113.3 on the CD-R), 17 sectors at 2x. The drive reads on while that is sooner than a
    // seek of that distance. //? Where the console stops reading on and seeks wasn't measured: 16 ahead read on, 14992
    // ahead (322 ms) did not.
    static constexpr uint32_t CD_US_PER_S = 1000000;
    // What the block reports during a seek (#284). The Play's own answer and a Get CD Status right behind it still
    // held the FAD the pickup left; the next one, within the same ms of the Play, had the seek's own FAD, and so had
    // every one after it (cd_seek 0.3.0 on the console, both its cases; spec/cdblock/interface.md 4.2 gives the same:
    // while the drive seeks, the position is the target's). Virtua Cop's and Virtua Fighter 2's loaders never took
    // their sectors while the native reported the FAD left behind. //? When in that ms it changes: its middle here.
    static constexpr double CD_SEEK_REPORT_MS = 0.5;
    // The status stays BUSY for the drive reports the firmware doesn't take as an answer: the one of the frame that
    // carries the command, after the frame under way (spec/cdblock/drive.md, section 2). SEEK comes with the next. The
    // console: BUSY for 11 and 15 ms (cd_seek 0.3.0), more than one field in cd_replay 0.2.0's FAR, 10-32 ms in
    // cd_play 0.1.2; here 13-20 ms, by where in the frame the Play falls.
    static constexpr int32_t CD_SEEK_BUSY_STEPS = 2;
    static constexpr uint8_t CD_ST_RETRY = 0x08; // retrying a read
    static constexpr uint8_t CD_ST_ERROR = 0x09; // read error
    static constexpr uint8_t CD_ST_FATAL = 0x0A; // fatal error
    static constexpr uint8_t CD_ST_PERIODIC = 0x20; // periodic report (not a response to a command)
    static constexpr uint8_t CD_ST_DTREQ = 0x40; // there is a data transfer pending
    static constexpr uint8_t CD_ST_WAIT = 0x80; // the block is busy, retry the command
    static constexpr uint8_t CD_ST_REJECTED = 0xFF; // command rejected (invalid parameters)
    
    static constexpr uint16_t CD_HIRQ_CMOK = 0x0001;
    static constexpr uint16_t CD_HIRQ_DCHG = 0x0020; // disc change
    static constexpr uint16_t CD_HIRQ_ESEL = 0x0040; // a selector (filters) operation finished
    static constexpr uint16_t CD_HIRQ_EHST = 0x0080; // a transfer to the host finished
    static constexpr uint16_t CD_HIRQ_MPED = 0x0800; // an MPEG operation finished
    static constexpr uint16_t CD_HIRQ_ECPY = 0x0100; // a sector copy/move finished
    static constexpr uint16_t CD_HIRQ_EFLS = 0x0200; // a filesystem operation finished
    static constexpr uint16_t CD_HIRQ_DRDY = 0x0002; // data ready to transfer
    
    static constexpr uint32_t CD_BUFFERS = 0xC8;
    static constexpr uint32_t CD_PARTITIONS = 0x18;
    static constexpr uint32_t CD_SECTOR_SIZE = 2352;
    static constexpr uint32_t CD_SECTORS_PER_SEC = 150;
    // The drive's report period with its tray open, in us (#331, spec/cdblock/interface.md 4.3: 332,520 cycles of the
    // bench's 20 MHz). With a disc in, the period is a sector's.
    // FF 01's CR2 with no MPEG card: bits 7..4, the card's test, read FH (spec/cdblock/interface.md 0xFF).
    static constexpr uint16_t CD_DIAG_NO_CARD = 0x00F0;
    static constexpr uint32_t CD_HEADER_BYTES = 24;   // a mode 2 sector's sync, header and subheader
    static constexpr uint32_t CD_REPORT_OPEN_US = 16626;
    
    static constexpr double FRAC_ACTIVE_LINE = 0.80;
    static constexpr uint32_t POINTS_PER_LINE = 0x1AB;
    // The dots of a whole line in the 352 family (HRESO odd), as _scuTimer1Tick counts them.
    static constexpr uint32_t POINTS_PER_LINE_352 = 0x1C7;
    // The H counter's layout in a line (#273, _hCounterOfDot): the count it holds at the H-sync, where the V counter
    // steps, in the 320 and 352 families, and where its 9 bits run out (0x1FF on the dot before the display's first).
    static constexpr uint32_t HCOUNT_SYNC_AT = 0x15B;
    static constexpr uint32_t HCOUNT_SYNC_AT_352 = 0x177;
    static constexpr uint32_t HCOUNT_TOP = 0x200;

    // The field and the line in master SH-2 cycles (#60), measured on the console: US Model 2, 26-11-2026,
    // sdk/tests/field_length's two discs, the FRT at phi/32 over 600 fields: 449,204.00 cycles a field in 320
    // mode and 478,659.95 in 352. Both are 263 lines, of 1708 and of 1820 cycles: four cycles a dot of the
    // line's 427 and 455 (POINTS_PER_LINE, POINTS_PER_LINE_352), the CPU and the VDP2 on the same clock.
    static constexpr uint32_t CYCLES_PER_DOT = 4;
    static constexpr uint32_t FIELD_LINES_NTSC = 263;
    // In interlace NTSC's fields are 262.5 lines on average (#334): 477,750 cycles a field at 704x480, 262.5 of 1820,
    // and 220,715 SCSP samples in 300 fields, on the console (US Model 2, 23-12-2026, sdk/tests/sgl_field, 600 fields
    // with every interrupt masked). The native's fields are whole lines: FIELD_LINES_NTSC and this one in turn.
    //? Whether the console's are 262 and 263 or both end in a half line isn't measured (the figure is a sum).
    static constexpr uint32_t FIELD_LINES_NTSC_SHORT = FIELD_LINES_NTSC - 1;
    //? PAL is not measured (no PAL console at hand): 313 lines a field is htmlsaturn's. Four cycles a dot
    //? agrees with ST-169-R1's PAL clocks: 26.6875 MHz / 1708 and 28.4375 MHz / 1820 are PAL's 15,625 Hz line.
    static constexpr uint32_t FIELD_LINES_PAL = 313;
    // The system clock (ST-169-R1 p. 3, Table 1.1), 320 mode at power on and 352 after CKCHG352, in Hz: what
    // turns the SH-2's cycles into the time the SCSP, the sound CPU and the CD run on their own clocks.
    static constexpr uint32_t CLOCK_NTSC_320_HZ = 26874100;
    static constexpr uint32_t CLOCK_NTSC_352_HZ = 28636400;
    static constexpr uint32_t CLOCK_PAL_320_HZ = 26687500;
    static constexpr uint32_t CLOCK_PAL_352_HZ = 28437500;
    
    // The CD block's firmware takes each command and answers in some hundred cycles of its 20 MHz clock
    // (spec/cdblock/interface.md 2 and each command's Timing, measured on the board's model, which runs 2 to 4% fast
    // of a console): _cdCommandCycles has them. Until #180 the block took 0.05 of a sector, 333 us, for every one.
    //? No console has timed a command's answer.
    static constexpr double CD_CLOCK_HZ = 20000000;
    static constexpr double CD_CYCLES_PER_SECTOR = CD_CLOCK_HZ / 150;   // cdTick's unit in the block's cycles
    // A command written before the firmware has read the one before replaces it (interface.md 2, "up to ~52 cycles").
    //? Between 52 and 77 cycles the firmware ran the second twice; here both run once, as from 77 on.
    static constexpr double CD_CMD_TAKEN_CYCLES = 52;
    // A file system command is taken up after its answer and before ~1,000 cycles; a second one sent before that
    // replaces it (spec/cdblock/files.md, "The file system state"). //? Where in that: a few hundred, 500 here.
    static constexpr double CD_FS_TAKE_CYCLES = 500;
    // The answer's wait as it was, which a SAROO's is a seventh of (CD_SAROO_SPEED).
    static constexpr double CD_SAROO_BASE_LATENCY = 0.05;
    // CR1's offset in the CD block's registers (0x25890018): CR1-CR4 are 16-bit, 4 bytes apart, to 0x27 (#80).
    static constexpr uint32_t CD_CR_FIRST = 0x18;
    // The block picks its 16-bit register by A5-A2 and ignores A1 (SAROO's tech.txt; the console, #82: a word read at
    // 0x2589001A gives CR1, at 0x25890026 CR4, a word write at 0x25890025 sends a command): register n sits at n * 4.
    static constexpr uint32_t CD_REG_SELECT_SHIFT = 2;
    static constexpr uint32_t CD_REG_SELECT_MASK = 0xF;
    // A0 picks a byte access's lane: 0 the register's upper byte, as the bus is big-endian.
    static constexpr uint32_t CD_REG_BYTE_LANE = 1;
    static constexpr uint32_t CD_REG_DTR = 0x00;
    static constexpr uint32_t CD_REG_HIRQ = 0x08;
    static constexpr uint32_t CD_REG_HIRQ_MASK = 0x0C;
    static constexpr uint32_t CD_REG_CR4 = 0x24;
    static constexpr uint32_t CD_REG_WORD_MASK = 0xFFFF;
    static constexpr uint32_t CD_REG_BYTE_MASK = 0xFF;
    static constexpr int CD_REG_HALF_SHIFT = 16;
    static constexpr int CD_REG_BYTE_SHIFT = 8;

    static constexpr uint32_t CD_FI_SIZE = 12;
    // From bus.js, missing until now:
    static constexpr uint32_t CD_HIRQ_CSCT = 0x0004; // a complete sector was read
    static constexpr uint32_t CD_HIRQ_BFUL = 0x0008; // buffers full
    static constexpr uint32_t CD_HIRQ_PENDING = 0x0010; // playback finished
    // A Play/Seek position (CR1 low byte and CR2, or CR3 low byte and CR4): bit 23 set = a FAD in bits 22-0 (at
    // the end, a count of sectors), clear = (track << 8) | index; all ones = no change. As case 0x10 reads them,
    // ported from Mednafen (the CD block has no public manual, see Scan in _cdExecute).
    static constexpr uint32_t CD_POS_FAD = 0x800000;
    static constexpr uint32_t CD_POS_FAD_MASK = 0x7FFFFF;
    static constexpr uint32_t CD_POS_NO_CHANGE = 0xFFFFFF;
    static constexpr uint32_t CD_HIRQ_SCDQ = 0x0400; // the Q subchannel was updated
    static constexpr uint32_t CD_FI_WORDS = 6;
    static constexpr uint32_t CD_FI_BUFVIRT = 0xF0; // "virtual buffer" code of the table in the DTR
    static constexpr uint8_t CD_FATTR_DIR = 0x02;
    // The XA attributes' high byte as the table keeps it (bits 3..7), and its directory bit.
    static constexpr uint8_t CD_FATTR_XA = 0xF8;
    static constexpr uint8_t CD_FATTR_XA_DIR = 0x80;
    static constexpr uint8_t CD_FMODE_FILE = 0x01;
    static constexpr uint8_t CD_FMODE_FADR = 0x40; // filter by FAD range
    
    // Tables (defined in .cpp)
    static const uint32_t BUS_HRESO_WIDTH[8];
    static const int32_t BUS_VRESO_HEIGHT[4]; // -1 for Not Allowed
    static const uint32_t BUS_HRESO_MASK;
    static const uint32_t BUS_HRESO_EXCLUSIVE;
    static const int32_t BUS_EXCLUSIVE_LINES;
    static const uint32_t BUS_TVMD_LOW;
    static const int BUS_LSMD_SHIFT;
    static const int BUS_LSMD_MASK;
    static const int BUS_LSMD_SINGLE;
    bool _interlaced() const;   // TVMD's LSMD 10B or 11B
    static const uint16_t BUS_TVSTAT_ODD;
    static const uint16_t BUS_TVSTAT_VBLANK;
    
    // --- Nested Structs for CD State ---
    struct CdPos {
        uint8_t status;
        uint32_t fad;
        uint32_t relFad;
        uint8_t tno;
        uint8_t idx;
        uint8_t ctrlAdr;
        bool isCdrom;
        uint8_t repcount;
    };

    struct CdFilter {
        uint8_t mode;
        uint32_t fad;
        uint32_t range;
        uint32_t file;
        uint8_t channel;
        uint8_t submode;
        uint8_t submodeMask;
        uint8_t cinfo;
        uint8_t cinfoMask;
        int32_t connTrue;
        int32_t connFalse;
    };

    struct CdTrack {
        bool valid;
        uint32_t lba;
        uint8_t control;
        uint8_t adr;
    };

    struct CdToc {
        std::vector<CdTrack> tracks;
        uint8_t last;
        uint8_t first;
        uint8_t discType;
    };

    struct CdDt {
        bool active;
        bool writing;
        std::vector<int32_t> list;
        int32_t currentIdx;
        uint32_t total;
        bool freeAtEnd;
        int32_t fnum;
        uint32_t offWord;
        uint32_t remaining;
        int32_t cutAt = -1;   // the list's entry a 62 ahead of it left as the last one; -1 none (#208)
    };

    struct CdFls {
        bool active;
        bool doAuth;
        // Drive sectors Auth Device still waits before its reads, on the console's drive (#254); 0 on the ODE.
        uint32_t authDelay = 0;
        // Sectors the check's partition held before it, which the check leaves there (#208).
        uint32_t authHeld = 0;
        bool abort;
        int32_t pnum;
        std::array<uint8_t, 2048> pbuf;
        uint32_t pbufOffs;
        uint32_t totalCount;
        uint32_t totalMax;
        std::array<uint8_t, 256> record;
        uint32_t recordCount;
        uint32_t fioffs;
        uint32_t fiaoffs;
        // The JS keeps a generator here (gen = this._cdFlsCoroutine()) and resumes it once per
        // tick; the C++ resumes _cdFlsCoroutine from genStep. 0 = not started (the JS gen: null).
        int32_t genStep = 0;
        uint32_t readI = 0; // bytes a suspended _cdFlsRead had read
        bool gen = false;
        double takeRest = 0;   // sectors left in which a Change or Read Directory can still be replaced (#180)
    };

    // HIRQ bits the firmware raises some time after the command's answer (#180), and the sectors left before it does.
    struct CdLate {
        double rest = 0;
        uint16_t bits = 0;
    };
    // The most kept: far above what a host's commands leave pending, a bound for a loaded state.
    static constexpr size_t CD_LATE_MOST = 128;

    // A copy or move under way, a sector at a time after its command's answer (spec/cdblock/buffer.md 0x65, #180).
    struct CdCopy {
        bool active = false;
        bool move = false;
        std::vector<int32_t> list;   // the source's buffers; a move's are in no partition until filed
        uint32_t next = 0;
        uint8_t src = 0, dst = 0;    // the source partition and the destination filter
        uint8_t error = 0;           // what 67 answers when none runs: 1 after one cut short
        double rest = 0;             // sectors left before the next one is filed
    };

    struct CdState {
        int32_t repetitionsDone = 0; // CD-DA repeats played (cd.repetitionsDone)
        std::vector<uint8_t> data; // CD_BUFFERS * CD_SECTOR_SIZE
        std::vector<int32_t> free;
        std::vector<std::vector<int32_t>> part; // CD_PARTITIONS
        std::vector<CdFilter> filters; // CD_PARTITIONS
        int32_t driveConn;
        int32_t lastDest;
        CdPos pos;
        std::string phase;
        uint32_t currentSector;
        double accum;
        uint32_t playStart;
        uint32_t playEnd;
        uint8_t playRepeat;
        uint16_t playEndIrq;
        double pendLateRest;   // sectors left before the late PEND, 0 when none waits (#285)
        int32_t seekRemaining;
        double seekReportRest;   // sectors left before a seek's own FAD is the one reported, 0 when it is (#284)
        int32_t seekBusyRest;    // drive steps the seek in progress still reports BUSY (#284)
        double reportRest = 1;   // cdTick's sectors left before the drive's next report (#331)
        uint32_t seekFromFad;    // where the pickup was when the seek in progress began (#284)
        uint32_t sectorsAfterSeek;
        // The console's drive's first Play after its spin-up (#235): the one cd_auth measured, set when the drive
        // first comes to its pause and spent by the next seek.
        bool playLockPending;
        // The tray's opening still to show, a drive report at a time (#208): 4 by 05 (DCHG and EFLS at the next
        // report), 3 by hand (DCHG), 2 by hand (EFLS), 1 the report that turns the status to OPEN.
        uint8_t trayReports = 0;
        bool startReported = false;   // the drive's first report since it started has come (#208)
        bool hasKept = false;         // a drive request taken before the disc was read, kept for after (#208)
        std::array<uint16_t, 4> kept = {};
        // The pause's standby (#208): 04's CR2 in seconds, and the sectors (cdTick's unit) the pause has lasted.
        bool endShown = false;    // the report of status 0 at a play's end has had its drive step (#208)
        bool audioPend = false;   // an audio play's PEND, at the first report after its end (#208)
        int32_t readLeft = 0;     // the sectors a Read File still waits for in its partition (#208)
        uint8_t readPart = 0xFF;
        uint16_t standbySeconds = 180;
        double pausedFor = 0;
        uint32_t playCmdStart;
        uint32_t playCmdEnd;
        uint8_t playCmdRep;
        int8_t scanMode;
        int32_t scanCount;
        std::array<uint8_t, 2352> scanBuf;
        struct {
            uint32_t fad;
            int32_t pnum;
            uint32_t spos;
        } fadSearch;
        uint8_t authType;
        CdDt dt;
        // The flags still to come, in the order they were asked for (#180): two of one bit can be pending, and each rises.
        std::vector<CdLate> late;
        double settingRest = 0;   // sectors left before the settings and searches taken are carried out: one more queues (#365)
        double dataRest = 0;      // the same for the last 61 to 64
        bool requestFresh = false;   // a 10 or 11 since the drive's last report: 02 or 20 now loses it
        CdCopy copy;
        uint8_t getSecLen;
        uint8_t putSecLen;
        uint32_t computedSize;
        bool resultsRead;
        CdToc toc;
        std::array<uint8_t, 408> tocBuf;
        std::array<uint8_t, 5 * 2> subQ;      // Q subchannel (5 words)
        std::array<uint8_t, 12 * 2> subRW;    // R-W subchannel (12 words)
        std::array<uint8_t, 256 * CD_FI_SIZE> fileInfo;
        bool fileInfoValid;
        uint32_t fileInfoCount;
        uint32_t fileInfoOffs;
        bool fileInfoMore;
        std::array<uint8_t, CD_FI_SIZE> rootDir;   // file info of the root directory
        bool rootDirValid;
        CdFls fls;
    };

    struct ScspState {
        uint32_t sample;
        std::array<int32_t, 3> tCount;   // TIMA-TIMC's counts
        // A TIMx write, which the timer's next count loads (the console's measurement, #112); NO_RELOAD when none
        std::array<int32_t, 3> tReload;
        static constexpr int32_t NO_RELOAD = -1;
        int32_t midiOutCount;   // bytes in the MIDI-OUT FIFO, the one being sent included (#100)
        double midiOutLeft;     // samples until the byte being sent is out
        bool dmaInProgress;
        int64_t dmaRemaining;   // samples left; -= samples can pass 0 (a JS number)
        double dmaFrac;
        // The sound side's own clock (#195): the 68000's cycles since the chip's last sample, 0 to
        // SCSP_M68K_CYCLES_PER_SAMPLE - 1, so sample n falls on the 68000's cycle 256 n whatever the SH-2 does.
        int32_t phase68k;
        // The share of this sample's 68000 cycles the internal DMA takes: dmaFrac as the sample started (scspRun).
        double stealFrac;
        // $408 after a 68000's write that changed MSLC (#332): the slot still shown, and the sound clock's cycle of
        // the write (samples x SCSP_M68K_CYCLES_PER_SAMPLE plus the 68000's cycles into the sample).
        uint32_t caPrevSlot;
        int64_t caChangeAt;
    };
    // The 68000's cycles a change of MSLC takes to show: bounded by the console, not measured (#332).
    static constexpr int64_t SCSP_MSLC_CYCLES = 74;

    // The 68000's cycles in one of the chip's samples: the sound CPU runs at 11.2896 MHz (ST-077-R2 p. 10, Table 2.1)
    // and the chip samples at 44.1 kHz (p. 9, section 2.1), 11,289,600 / 44,100 = 256.
    static constexpr int32_t SCSP_M68K_CYCLES_PER_SAMPLE = 256;

    struct ScuDmaState {
        bool built;
    };

    // --- Memory Regions ---
    std::array<uint8_t, 0x80000> bootRom;   // 512 KB - BIOS
    std::array<uint8_t, 0x100000> wramLow;  // 1 MB - Work RAM Low
    std::array<uint8_t, 0x100000> wramHigh; // 1 MB - Work RAM High
    std::array<uint8_t, 0x10000> backupRam; // 64 KB - Backup RAM
    bool backupDirty = false;
    int32_t cdBootRest = 0;
    std::array<uint8_t, 0x80000> soundRam;  // 512 KB - Sound RAM
    
    // VDP1/VDP2 buffers (SharedArrayBuffer logic handled in .cpp, type is uint8_t)
    std::vector<uint8_t> vdp1Vram;
    std::vector<uint8_t> vdp1Fb;
    std::vector<uint8_t> vdp2Vram;
    std::vector<uint8_t> cram;

    // THE VDP2'S MEMORY AS EACH DISPLAY LINE HAD IT (#359). The frame is composed at its end, and the VDP2 reads VRAM
    // and colour RAM as the beam goes: what a program writes below the lines already shown doesn't change them. Each
    // word a write changes while the display is under way is kept, with the first line that sees it, and composeOn()
    // takes the writes back to draw the lines above. A frame with none costs nothing: the VDP2's pages are read-only
    // for the write path's fast case only while the log is on, so the other writes don't ask.
    struct BeamWrite {
        uint32_t at{};      // the word's byte offset in VRAM, or BEAM_CRAM plus it in colour RAM
        uint16_t value{};   // what it held before the write (composeOn() swaps it with the memory's and back)
        uint16_t line{};    // the first display line that reads the write
    };
    static constexpr uint32_t BEAM_CRAM = 0x80000000u;
    // The log's bound. A field is under 2^20 cycles (ST-058-R2's largest line totals at 28.6364 MHz), and a write that
    // changes a word takes at least one: the log can't reach it. 8 MB at the most.
    static constexpr uint32_t BEAM_MAX = 1u << 20;
    std::vector<BeamWrite> beamLog;
    bool beamOn = false;        // the display is under way: VDP2 memory writes are kept
    uint16_t beamLine = 0;      // the first line that will see a write made now
    void beamClear();           // the frame starts: nothing kept, the log off
    void beamStop();            // the frame ends: the log off, what it holds stays for composing it
    void beamLineBegins(int32_t line, int64_t now);   // display line `line` takes what the memory holds (its HBlank-IN)
    void beamForget(uint32_t addr, uint32_t size);    // a debugger's write: it shows on every line, as before
    void beamSwap(BeamWrite& w);                      // the word's value in memory and the one kept, exchanged
    
    // MMIO Registers
    std::vector<uint8_t> vdp2Regs;
    std::vector<uint8_t> vdp2SpriteWin;   // per screen pixel, the MSB of the VDP1 display bank's word: Vdp1::publishSpriteWindow fills it before the VDP2 renders (#27; htmlsaturn never does, empty = absent)
    bool cramMirror = true;
    std::vector<uint8_t> vdp1Regs;
    
    bool vdp1ChangeManual = false;
    // VBE's erase asked for in a rig with no clock (the TVMR hook, _buildEraseVBlank) or for the VDP1 worker: the
    // drawing's start erases the drawing bank. On the system clock the V blank makes its own (Vdp1::_eraseVBlank, #329)
    // and nothing sets it. A save state from before that may bring it set: its next drawing erases, as it was to.
    bool vdp1EraseManual = false;
    // WHERE IN THE V BLANK THE VDP1 LOOKS AT VBE (#329): once, at the first H-Blank-IN after V-Blank-IN. ST-013-R3 gives
    // VBE that place, a displayed line's end past V-Blank-IN's interrupt (System Register Settings Switch Timing, p. 35),
    // and the console agrees (OutRunners Saturn, US Model 2, 22-12-2026; the places are the native's, with the console's
    // memory costs): the build that wrote VBE at 0.67 of the line in the median, 13 % of its frames past 0.75, showed no
    // trail, and the one that wrote it at 0.81, 94 % of them past 0.75, erased nothing. FBCR was taken in both, as
    // anywhere in the blank (#212).
    // As a part of the line from V-Blank-IN: 320 of its 427 dots. cyclesHblank (TVSTAT's HBLANK, 0.80) isn't it: the
    // second build's writes fall on both sides of that place, and none erased.
    //? The exact place waits for the console's sweep (cheviman/saturn-fullset#977): the two builds only put it between
    //? their writes. In the 352 family the display's dots end at 0.77 of the line; no build of that width was run.
    static constexpr double VDP1_VBE_TAKEN_AT = 0.75;
    // The cycle of this blank's look, and the level VBE had at it once a TVMR write past it changes the register
    // (vdp1VbeTaken); until one does, the register still holds it. Not in the save state: V-Blank-IN, where a frame
    // starts, sets the cycle and drops the level.
    int64_t vdp1VbeAt = 0;
    bool vdp1VbeTaken = false;
    bool vdp1VbeKept = false;
    // FBCR written with FCM 1 and FCT 0, the manual erase (#161): V-Blank-OUT takes it (Vdp1::latchChange).
    bool vdp1EraseDisplayManual = false;
    bool vdp1PlotRequest = false;
    // The VDP1 draws its list over the system clock (#146): the PTMR write starts it at the write's cycle, and a read
    // of COPR gives where it stands. Without the VDP1 or the system clock (a test's rig) the request waits for plot().
    Vdp1* vdp1 = nullptr;
    void connectVdp1(Vdp1* v) { this->vdp1 = v; }
    bool _doorbellInBurst = false;
    // The SH-2 cycles the doorbell's bursts have run the slave for since the frame began (#122). The burst
    // runs it ahead of the master, inside the master's write (its cycles come off its own part of the segments
    // after: stepsBlock, #267), so a program that rings without end (a crashed CPU whose stack walks the
    // doorbell's addresses: 16 million instructions of the slave a frame, 3.4 s a frame) got a slave with no
    // clock: past a frame's worth of cycles the doorbell only raises the capture. A frame's own, so no state.
    int64_t doorbellBurstCycles = 0;
    // How the burst steps the slave (cheviman/saturn-fullset#688): the frame loop's step, with the debugging hooks around it as stepsBlock
    // calls them (machine.cpp sets it when it wires the chips). Without it the burst's steps were the only SH-2 steps
    // a debugger never saw: a breakpoint in a slave job started by the doorbell never stopped. Null (a test's rig
    // with no frame loop) steps the slave bare.
    void (*slaveBurstStep)(Sh2& slave) = nullptr;
    // The frame loop's: a slave that only waits is left behind the master (#372), and what the master's write does to it
    // has to find it where it stands. Called before a doorbell and before the SMPC turns it on or off.
    void (*slaveCatchUp)() = nullptr;
    
    // Zero at power-on, as bus.js's new Uint8Array leaves them; the port left them uninitialized, so a register nothing
    // had written (the CD block's holes between CR1-CR4, 0x1A or 0x26) read whatever the heap held: on Linux the core
    // before 13d6765 read something other than 0 at 0x26 (#82's control). What the console's block reads there is
    // #82's question; 0 is the port's value, not an answer. The SMPC's registers too: a bus built on the heap (the
    // tests) left them undefined, the headless's static one at 0 (#99).
    std::array<uint8_t, 0x100> scuRegs = {};
    std::array<uint8_t, 0x80> smpc = {};
    std::array<uint8_t, 0x40> cdRegs = {};
    // What the host writes at CR1-CR4 (0x18-0x27), kept apart from the responses it reads there, which stay in
    // cdRegs (#80): the two directions are two sets of latches (Mednafen's cdb.c CData[] and Results[]; SAROO's
    // FPGA, which takes the CD block's place on the console, a CRn and a RESPn register at each address).
    std::array<uint8_t, 0x10> cdHostCr = {};

    uint16_t cdHirq = 0;
    bool cdSignaturePresent = false;
    
    CdReader* cdReader = nullptr;
    // The disc the console's own drive holds from the program's first CDOFF on (#299, the headless's --drive-disc): that
    // CDOFF puts it in the drive (_cdDriveSwap), and the block CDON releases finds it as it finds the disc at power on.
    // Null: the drive keeps its disc. Wiring, as cdReader: the machine owns the disc.
    CdReader* cdDriveNext = nullptr;
    // Both, as a save state says they were (#312): the machine calls it before the bus's part of the state.
    void wireDrive(CdReader* inDrive, CdReader* next);
    std::unique_ptr<CdState> cd;
    // The CD block run low level on its SH-1 board (#179), when a firmware file was given (useCdBoard): the
    // registers, the data port, the interrupt, the disc and the SMPC's CDOFF/CDON go to it, and the high-level CD
    // block above (cd, cdRegs, cdHirq) stays still. Null for the high-level one, the default.
    std::unique_ptr<CdBoard> cdBoard;
    // The CD drive the high-level block has (#235, #254): the console's own, with its measured times, the default
    // since 15-12-2026; or, when true, an ODE in its place, the native's drive until then (--drive ode).
    bool cdDriveOde = false;
    // --drive saroo (#333): a SAROO in the block's place. Set with cdDriveOde: the seeks and the authentication are the
    // ODE's, and on top of them nine commands leave CR1-CR4 as they were (_cdCommand), and data sectors (_cdStepCost)
    // and command answers (_cdCommandRequest) come 7 times as fast.
    bool cdDriveSaroo = false;
    // 7 times a 2x drive, 1050 sectors a second: cheviman/saturn-fullset's runs (#34; 1 MB in 867 ms, #995).
    //? How it varies with the file or the card isn't measured, nor audio's: CD-DA keeps its own 75 a second.
    //? A command's answer time on a SAROO isn't measured: it is taken as CD_SAROO_BASE_LATENCY over the same 7, the one reading
    //? under which saturn-fullset's audio_stream disc two does what the console did (#995: its 1 MB read 867 ms with one
    //? underrun before the fix, 1,371 ms with none after; here 914 and 1,552). At the block's own firmware's 13 us it
    //? read 811 and 1,335 ms and lost the underrun; at CD_SAROO_BASE_LATENCY, 1,500 and 2,968. A disc that times a command to
    //? its CMOK with the FRT on a console with a SAROO would settle it.
    static constexpr double CD_SAROO_SPEED = 7;
    
    Sh2* cpuMaster = nullptr;
    Sh2* cpuSlave = nullptr;
    
    ScuDspEngine* scuDsp = nullptr;
    
    // SCU Interrupts
    struct ScuDspInt {
        int bit;
        uint8_t level;
        uint8_t vec;
    };
    std::vector<ScuDspInt> scuInts;
    
    uint32_t scuTimer0 = 0;
    // Signed: the count goes below 0 in the line it ends (#98). It was uint32_t, the port of a JS number, and wrapped
    // instead, so timer 1 never fired.
    int32_t scuTimer1Count = 0;
    bool scuTimer1Stopped = true;
    // Whether timer 0 matched on the line timer 1's count ends in, for T1MD bit 8, read at the 0 (#110).
    bool scuTimer1MatchT0 = false;
    // The SCU's sources (IST bits) the master SH-2 has taken since the last IMS write: the SCU doesn't pass them again
    // until the next one (#280). A masked source's latch is its IST bit.
    uint32_t scuHeld = 0;
    // The sources whose request the SCU passed at their rise and the master SH-2 hasn't taken, with their IST bit at
    // 1 since: the taking clears it (#280).
    uint32_t scuRisePassed = 0;
    // The DMA levels (their end's IST bit) that started again with their last end not taken yet: it waits for the
    // level to stop (#314).
    uint32_t scuDmaEndKept = 0;
    // The SCU DMA's engine (#126, #145): one transfer at a time (SCU User's Manual p. 47; the bulletin, item 22), its
    // data moved as the system clock reaches each write (_scuDmaAdvance). scuDmaRuns: the transfers started and not
    // ended, the front one being made and the rest on standby, in the order they started. A run's `at` is the system
    // cycle its next write starts (on standby: the cycle it may begin from); the stretch is a direct transfer or an
    // indirect table's entry (src, dst, cnt, done). The set registers are taken when the level starts (_scuDmaLatch).
    struct ScuDmaRun
    {
        int64_t at;
        int32_t level;
        uint8_t begun, lastEntry, bBus;
        uint8_t step;   // how a long word moves the write address off the B-bus: SCU_STEP_* in system_bus.cpp (#272)
        uint8_t held;   // an indirect entry the engine can't make: it and the master stay there (#109, _scuDmaHold)
        uint32_t mode, readAdd, writeAdd;
        uint32_t srcStart, table;
        uint32_t src, dst, cnt, done;
    };
    std::vector<ScuDmaRun> scuDmaRuns;
    // Set while _scuDmaAdvance makes writes: a level one of them starts goes behind and the loop runs it.
    bool scuDmaAdvancing = false;
    // Set when an event lands inside the segment the master is running (an SCU DMA's end): the frame runner cuts
    // the segment there (headless.cpp's stepsBlock) and clears it.
    bool segmentCut = false;
    uint16_t cdHirqMask = 0x0000;
    double cdCmdPending = -1;   // sectors still to wait; _cdCommandCycles has how many
    double cdCmdWaited = 0;     // sectors cdTick has given it
    int64_t cdCmdAt = 0;        // the SH-2 cycle it was written at, with the system clock
    std::array<uint32_t, 4> cdCmdCr = {0, 0, 0, 0};
    
    // Input State (#18): what is plugged into each port, and into each connector of a port's 6P multitap
    // (Controller, above). Port 1 starts with a SATURN pad and port 2 empty, as htmlsaturn's bus.js.
    std::array<Controller, SMPC_PORTS> ports = {Controller{CONTROLLER_PAD}, Controller{}};
    std::array<std::array<Controller, SMPC_6P_CONNECTORS>, SMPC_PORTS> tapConnectors = {};
    std::array<PortHandshake, SMPC_PORTS> portHandshakes = {};   // SH-2 direct mode (#351)

    // SMPC State
    bool intbackPeriphPending = false;
    // The INTBACK's peripheral data (ST-169-R1 figure 3.10) as one stream of bytes, and how much of it the
    // OREGs already gave: the SMPC stops when the OREGs are full and goes on at the next CONTINUE (p.49).
    std::vector<uint8_t> intbackStream;
    size_t intbackStreamSent = 0;
    struct SmpcPending {
        double remaining;   // SH-2 cycles; the table has fractions (30 * 26.8741). Counted by smpcTick on a bus alone
        bool irq;
        // The INTBACK goes on after this interrupt (its peripheral data still to give), so SF stays busy: the manual
        // says a requested SMPC interrupt sets SF to busy '1' (ST-169-R1 p.43, #104)
        bool busyAfter;
        // With the system clock, the cycle its time ends at, EV_SMPC's (#171); -1 on a bus alone, where smpcTick counts
        // `remaining` down
        int64_t at = -1;
    };
    // The INTBACK's peripheral phase (#104): a batch waits for V-BLANK-OUT, where the collection begins (ST-169-R1
    // p.17, p.56), and whether V-BLANK-OUT came since the INTBACK was issued, so the V-BLANK-IN after it ends a
    // collection not completed by then ("time over", p.50).
    bool intbackAwaitVblankOut = false;
    bool intbackCollecting = false;
    // The SH-2 cycles from V-BLANK-OUT to the batch intbackAwaitVblankOut waits for; 0, SMPC_LATENCY_CMD (#155)
    double intbackVblankOutLatency = 0;
    // An optimized collection was sent too late for V-BLANK-IN: the next optimized one isn't optimized (#287)
    bool intbackTimeOver = false;
    std::optional<SmpcPending> smpcPending;   // the JS {remaining, irq} or null
    // IREG0's bit 7 the last continue left, or the INTBACK's own: to signal a continue from the SH-2 to the SMPC, flip
    // IREG bit 7 (ST-169-R1 p.50); -1 with no INTBACK open (#104)
    int32_t intbackBit7 = -1;
    // The INTBACK's IREG1, read at the command: its OPE says when a batch comes (#155, #104)
    uint8_t intbackIreg1 = 0;
    bool smpcSlaveOn = false;
    uint8_t smpcDotsel = 0;
    bool smpcResetHab = false;   // RESD 1 at power on (ST-169-R1 p.33, p.39)
    bool smpcSoundOn = false;
    bool smpcCdOn = false;
    // CDOFF holds the CD block in reset until CDON (#103). Not !smpcCdOn: the block is on at power on (ST-169-R1
    // p.2, Table 1.1, "CD Block ON Status") while CDRES reads 0 there, as the console's first INTBACK read it (#152).
    bool smpcCdHeld = false;
    // Fields left until the block a CDON released has come up (#103): until then CR1-CR4 and HIRQ read 0, and then
    // they hold the power on's "CDBLOCK" and HIRQ. 0 when the block is up or held. Counted by cdPeriodic, once a field.
    int32_t cdBootFields = 0;
    // How long the console's block took from CDON to its signature: cd_onoff 0.1.0 (#103, photographed 04-12-2026, a
    // console with SAROO switched to its own block, no disc) read the signature 24 fields after its first look, which
    // comes a few fields after CDON (its INTBACK and a screen update). 27 makes the native read the same 24 on the same
    // disc (26 read 23).
    //? The time from CDON to the signature is the console's within a field or two (the disc counts from its first
    //? look, not from CDON), with an empty drive; with a disc it was not measured.
    static constexpr int32_t CD_BOOT_FIELDS = 27;
    // What every register of a block CDOFF holds reads (cd_onoff 0.1.0, 04-12-2026): FFFF.
    static constexpr uint16_t CD_HELD_READ = 0xFFFF;
    // The command whose effect is applied when its time ends and not at the COMREG write: SYSRES, CKCHG352 or
    // CKCHG320 (#101, #102). SMPC_CMD_NONE for every other.
    static constexpr uint8_t SMPC_CMD_NONE = 0xFF;
    uint8_t smpcAtEnd = SMPC_CMD_NONE;
    // What smpcTick leaves for the machine, which holds the chips the bus doesn't: a SYSRES whose time ended (the
    // whole console is to be powered on again, #101) and a clock change's (the VDP1 and the VDP2, #102). Taken by
    // the machine as soon as smpcTick returns, so never set between two frames.
    bool smpcSystemResetDue = false;
    bool smpcVdpResetDue = false;
    std::array<uint8_t, SMPC_SMEM_BYTES> smpcSmem = {0, 0, 0, 0};   // the headless seeds it (--smem, --smem-file, #33)
    uint8_t areaCode = SMPC_AREA_NA;   // the constructor sets it; _detectAreaBios replaces it
    int64_t rtcMs = 0;
    double rtcRemainderMs = 0.0;
    // The days SETTIME's day of the week stands from the date's, 0-6 (#269): the status gives the date's plus these.
    static constexpr int DAYS_PER_WEEK = 7;
    uint8_t rtcWeekdayOffset = 0;
    
    // SCSP State
    std::array<uint8_t, 0x1000> scspRam;
    ScspState scsp;
    bool reset68k = false;
    ScspEngine* scspEngine = nullptr;
    // The watch on the DSP's ring over what the program put in sound RAM (#328, scsp/ring_watch.h): the caller's, null
    // when nobody asked. watchRing sets it, between the power-on and the first frame: a 68000 takes its writes' path
    // as it is made, at the first SNDON (m68k.cpp). It isn't machine state; a SYSRES hands it to the new bus.
    RingWatch* ringWatch = nullptr;
    void watchRing(RingWatch* watch);
    // #321: who wrote each byte of the video and sound memories; nullptr when nobody asked. As ringWatch: it isn't
    // machine state, and a SYSRES hands it to the new bus.
    WriteRecord* writeRecord = nullptr;
    void recordWrites(WriteRecord* record);
    // The writer the bus sees now.
    void _writerNow(uint8_t& level, uint32_t& pc, uint32_t& ret) const;
    void _watchedWrite(uint32_t a, uint32_t value, int size);
	bool _beamWrite(uint32_t a, uint32_t value, int size);   // #359: a VDP2 memory write while the log is on
	void _beamPages();                                        // the VDP2's pages off the fast path for the log, or back
    // Who makes the accesses that reach the bus now, for ringWatch: the frame loop says which SH-2 it steps, and the
    // SCU's DMA and its DSP say it's them for as long as they run, then put back who it was. NONE between two frames.
    Initiator initiator = Initiator::NONE;
    
    // Cartridge
    Cartridge* cart = nullptr;

    // --mednafen-debug (#62): called with each byte an SH-2 (or its DMAC) writes to CS0's 0x02100001, the address
    // libjanus's DBGIO_DEV_MEDNAFEN_DEBUG device writes its text to (MEDNAFEN_DEBUG_ADDR in system_bus.cpp). Empty
    // when the option is off. It is an output of the harness only: the write goes on to the A-bus as before, so
    // the program sees what a Saturn with nothing answering there gives it (docs/decisions.md).
    std::function<void(uint8_t)> mednafenDebugOut;
    
    // Video State
    uint16_t tvstat = 0x0002;
    uint32_t cyclesPerLine = CYCLES_PER_DOT * POINTS_PER_LINE;
    uint32_t cyclesHblank = 0;
    uint32_t linesPerFrame = FIELD_LINES_NTSC;
    int32_t hblankLastLine = -1;
    Scheduler* plan = nullptr;
    uint16_t hcntLatch = 0;
    uint16_t vcntLatch = 0;
    
    // MMIO Unknown Tracking
    std::map<std::string, int32_t> _mmioUnknown; // "type:0xADDRESS" -> accesses, as the JS Map
    uint32_t _descAddr = 0;
    std::string _descType;
    int32_t _descN = 0;
    bool logging = false;
    
    // Page Table: the table Bus::pages points at, set by _buildPages each time it builds it (#79).
    std::vector<Page> pages;
    // What an SH-2 waits on each page (#23), the table Bus::waits points at: built with the pages (_buildWaits).
    std::vector<BusWaits> waitTable;

    // The CPU's access to VDP2 VRAM by the cycle patterns and the beam (#76, system_bus.cpp's block).
    Vdp2* vdp2 = nullptr;
    // Bumped by every write to the VDP2 registers the timings depend on (TVMD to BGON); the CPU's timings by bank
    // are decoded again when it moved (vdp2CpuSeen).
    uint32_t vdp2CpuGen = 0;
    uint32_t vdp2CpuSeen = UINT32_MAX;
    std::array<uint8_t, 4> vdp2CpuTimings{};   // by bank A0, A1, B0, B1: bit k set where timing Tk is the CPU's
    uint32_t vdp2TimingsPerCycle = 8;
    // The VDP2's write buffer: when each word in it is written to VRAM, on the system clock in hundredths, oldest
    // first (#76).
    std::vector<int64_t> vdp2WriteDone;
    int64_t vdp2WriteLast = 0;
    void connectVdp2(Vdp2* v);
    uint32_t slotWait(uint32_t addr, uint32_t size, bool write, int64_t when) override;
    // The SCU's interrupt acknowledge: the master SH-2 took the vector of one of its sources, whose IST bit goes (#107)
    void externalInterruptTaken(const Sh2& cpu, int32_t vector) override;
    uint32_t _vdp2VramOpen(uint32_t bank, int64_t when);
    void _vdp2CpuMasks();
    bool _vdp2BankAllCpu(uint32_t bank);

    // --- Methods ---
    SystemBus();
    ~SystemBus();
    
    void loadBios(const uint8_t* bytes, size_t size, const std::string& name);
    void _detectAreaBios(const std::string& name);
    bool isPal() const;
    void smpcTick(int64_t cycles);
    // EV_SMPC (#171): the pending command's time ends at this cycle
    void smpcEvent();
    void rtcTick(int64_t cycles);
    // rtcDate returns a Date object in JS. In C++ we might return a struct or time_t
    struct RtcDate {
        int year, month, day, hour, minute, second;
        int weekday;   // getUTCDay(): 0 = Sunday
    };
    RtcDate rtcDate() const;
    std::string regionName() const;
    void _applyRegionTvstat();
    void connectCpu(Sh2* cpu);
    void connectCpuSlave(Sh2* cpu);
    void _scuIrq(int bit, uint8_t level, uint8_t vector);
    // IST's first A-bus (external) bit, and the IMS bit that masks all sixteen (SCU User's Manual p. 57-59).
    static constexpr int SCU_IST_EXTERNAL_FIRST = 16;
    static constexpr int SCU_IMS_ABUS_BIT = 15;
    static uint32_t _scuMaskBit(int bit);
    bool _scuPassable(int bit, uint8_t vector);
    void _scuPass(int bit, uint8_t level, uint8_t vector, bool atRise);
    uint32_t _scuWithdraw(uint32_t bits);
    void vdp1EndDraw();
    void _cdUpdateIrq();
    // The NetLink modem in the slot (#355), or null.
    NetLink* _netlink() const;
    // An access outside the CD block's decode: the modem's registers (0 for any other, as an empty slot).
    uint32_t _netlinkRead(uint32_t a, int size);
    void _netlinkWrite(uint32_t a, uint32_t value, int size);
    // Its interrupt, if its line rose, and EV_NETLINK at its next step.
    void _netlinkSync();
    int64_t netlinkDue = -1;   // EV_NETLINK's cycle as scheduled; -1: none
    // The board (#179): made from a firmware image before the disc is mounted; false with the library's reason.
    bool useCdBoard(const std::vector<uint8_t>& firmware, std::string& error);
    // Its share of `cycles` SH-2 cycles at clockHz(), run now; then the SCU interrupt if the SH-1 wrote HIRQ.
    void cdBoardRun(int64_t cycles);
    // The board's failure is shown once (cdBoardRun): a failed board runs no more.
    bool cdBoardFailureShown = false;
    uint32_t _scuDmaCount(int channel, uint32_t raw, bool indirect);
    // #145: the engine's steps (system_bus.cpp's SCU DMA section)
    static uint64_t _scuDmaStepWrites(const ScuDmaRun& r);
    static int64_t _scuDmaStretchLeft(const ScuDmaRun& r);
    static bool _scuDmaToSound(const ScuDmaRun& r);
    static int64_t _scuDmaStepCycles(const ScuDmaRun& r);
    void _scuDmaStep(ScuDmaRun& r);
    static void _scuDmaStretch(ScuDmaRun& r, uint32_t src, uint32_t dst, uint32_t cnt);
    void _scuDmaEntry(ScuDmaRun& r);
    void _scuDmaLatch(ScuDmaRun& r);
    bool _scuDmaIllegal(const ScuDmaRun& r) const;
    bool _scuDmaPairRefused(uint32_t src, uint32_t dst) const;
    void _scuDmaHold(ScuDmaRun& r);
    void _scuDmaBegin(ScuDmaRun& r);
    void _scuDmaFinish(const ScuDmaRun& r);
    void _scuDmaAdvance(int64_t now);
    // The engine's writes up to `now` made, for a chip that reads what it writes (the VDP1's walk, #146).
    void scuDmaCatchUp(int64_t now);
    // Whether the engine, brought up to now (scuDmaCatchUp), is in a burst of writes into VDP1 VRAM: its cycles, from
    // the stretch's first write to the end of its last. The VDP1 reads no table in it.
    bool scuDmaVdp1VramBurst(int64_t& from, int64_t& to) const;
    void _scuDmaSchedule(int64_t now);
    void _scuDma(int channel);
    void _scuDmaEnd(int level);
    void _scuDmaEndKeep(int level);
    void _scuDmaEndReturn(int level);
    // DSTA as a read gives it (#134): the levels in operation and on standby, from scuDmaRuns, and the DSP's DMA on
    // standby (#250).
    uint32_t _scuDsta();
    int64_t _writerCycle();
    // Whether the engine has a level's transfer in operation or on standby now: a DSP DMA command waits behind it (#250).
    bool _scuDmaBusy();
    // The SCU DSP's program started or set free at `now` (#224): it runs on the system clock from there, its event at
    // the next command seen outside it. With no system clock it runs whole, to its end or to a DMA command that waits.
    void _scuDspRun(int64_t now);
    void _scuDspAdvance(int64_t now);
    void _scuDspSchedule();
    // The program brought up to where the master stands, before a port or DSTA is read or written.
    void _scuDspCatchUp();
    bool scuDspAdvancing = false;
    // AIACK as a read gives it (#204): bit 0 as written, 0 once an A-bus request came, as the console reads it.
    uint32_t _scuAiack();
    // EV_SCU_DMA: the transfers whose time is up raise their end interrupt (#126).
    void scuDmaEvent();
    // EV_NETLINK: the modem's next step is due (#355).
    void netlinkEvent();
    // EV_SCU_DSP: the DSP's program is due at its next effect (#224).
    void scuDspEvent();
    void _scuDmaPerEvent(int factor);
    void _intbackStatus();
    // Builds the peripheral data of the INTBACK in progress (fresh) or goes on with it, puts the next batch in
    // the OREGs and returns the SR that goes with it.
    uint8_t _intbackPeripheral(bool fresh);
    // Gives the next batch of the INTBACK's peripheral data and its interrupt; the INTBACK ends with the batch that
    // leaves none (#104)
    void _intbackBatch(double latency = SMPC_LATENCY_CMD);
    // Ends the INTBACK's peripheral phase: the last batch, a break or time over (ST-169-R1 p.50, #104)
    void _intbackEnd();
    // The first batch of an INTBACK's peripheral data, when the console gives it: the INTBACK for the peripherals
    // alone at its command, the one with the status at its continue (#155, #104)
    void _intbackFirstBatch(double cyclesPerUs);
    // A command's time (`latency` SH-2 cycles from now), its interrupt and whether SF stays busy after it: an EV_SMPC at
    // its own cycle with the system clock (#171), else counted down by smpcTick. Replaces the one pending.
    void _smpcPend(double latency, bool irq, bool busyAfter);
    // Nothing of the SMPC is pending any more: its event is taken off the clock too (#171)
    void _smpcCancel();
    // What happens when the pending command's time is up: SF, the interrupt, the effect at the end
    void _smpcEnd();
    void _reportPort(int port, std::vector<uint8_t>& out) const;
    static void _reportController(const Controller& c, std::vector<uint8_t>& out);
    static std::array<uint8_t, 3> _reportMouse(const Controller& c);
    static uint8_t _nibblePadDirect(const Controller& c, bool th, bool tr);
    uint8_t _readPdr(int port);
    // The port's lines as the peripheral sees them: what the outputs drive, the inputs pulled up
    uint8_t _portLevels(int port) const;
    // After a write of PDR, DDR or IOSEL: a 3-line handshake peripheral takes the edges of TH and TR
    void _portWritten(int port);
    static uint8_t _handshakeNibble(const Controller& c, uint32_t changes);
    // The beam is on `line`: a Stunner that sees it there pulses its port's bit 6 (#18).
    void _gunLine(uint32_t line);
    void _cdCommand();
    static bool _cdDecodes(uint32_t a);
    // The CD block's register an access at `a` reaches, by A5-A2 (#82), and one 16-bit bus cycle to it.
    static uint32_t _cdRegister(uint32_t a);
    uint16_t _cdReadReg(uint32_t reg);
    uint32_t _cdBoardWait(uint32_t area, uint32_t size, bool write, int64_t when);
    // The board's data port, and the SCU's DMA against it (#313).
    static bool _cdDataPort(uint32_t address);
    bool _scuDmaOnPort(const ScuDmaRun& r) const;
    bool _scuDmaBoardStep(ScuDmaRun& r, int64_t now);
    void _cdWriteReg(uint32_t reg, uint16_t value, bool strobe);
    void formatBackup();
    // Leaves the internal backup memory as nothing has formatted it yet (chevoz_headless --unformatted, #32).
    void blankBackup();
    bool mountDisc(CdReader* reader);
    void ejectDisc();
    void _cdStateInitial();
    void _cdSoftReset();
    void _cdFlsReset();
    void _cdBuildToc();
    void _cdTranslateToc();
    void _cdIrq(uint16_t bits);
    // The bits, that many of the block's cycles from now.
    void _cdIrqLate(uint16_t bits, double cycles);
    double _cdCommandCycles(const std::array<uint32_t, 4>& cr) const;
    void _cdLateStep(double sectors);
    void _cdCopyFile();
    void _cdCopyCut();
    uint8_t _cdStatusBase(bool rejected, uint8_t mod);
    void _cdMakeReport(bool rejected, uint8_t mod);
    void _cdWriteCr(uint16_t r0, uint16_t r1, uint16_t r2, uint16_t r3);
    void _cdPresentSignature();
    void resetCdBlock();
    // The clock change's power-on values (ST-169-R1 p.30-31): the bus's share of VDP1, VDP2, SCU and SCSP (#102).
    void _clockChangeReset();
    // The CD block's registers and latches as at power on; CDOFF holds it in reset, CDON releases it (#103).
    void _cdRegistersPowerOn(const SystemBus& fresh);
    void _cdHold();
    void _cdDriveSwap();
    void _cdRelease();
    void _cdBootEnd();
    void _cdRespStatus(bool rejected, uint8_t mod);
    void _cdResp(uint16_t r0, uint16_t r1, uint16_t r2, uint16_t r3);
    int32_t _cdBufAlloc();
    void _cdBufFree(int32_t b);
    void _cdClearPartition(int32_t pnum);
    void _cdResetCondFilter(int32_t fnum);
    void _cdSetConnectionDrive(int32_t fnum);
    void _cdDisconnectInput(int32_t fnum);
    uint32_t _cdFadOfSector(int32_t b);
    bool _cdTestFilter(int32_t fnum, int32_t b);
    int32_t _cdFilterBuffer(int32_t fnum, int32_t b);   // the partition that took the sector, 0xFF if none
    void _cdPositionFrom(uint32_t playStart);
    void _cdInitSeek(uint32_t dest, uint32_t end, uint8_t repeat, uint16_t irqEnd, bool noMovePickup);
    int32_t _cdSeekSteps(uint32_t dest, bool readsOn);
    static int32_t _cdSeekConsoleSteps(uint32_t distance);
    void _cdInitScan(int8_t mode);
    bool _cdEndReached();
    void _cdVerifyResume();
    void cdTick(double sectors);   // a fraction of a sector per segment (the JS number)
    // Whether a command taken still has something to come: a late flag, a setting under way or a copy (#180).
    bool cdPending() const
    {
        return !cd->late.empty() || cd->settingRest > 0 || cd->dataRest > 0 || cd->copy.active;
    }
    void cdPeriodic();     // once a field: a block CDON released coming up (#103)
    void _cdOpenTray();    // the tray opened by 05
    void _cdCutGet(int32_t pnum);   // an open get loses its reader (48 bit 3, 52)
    void _cdNoPosition();  // FFH in every byte of the position: stopped, or the tray open
    void _cdEnsureDrive();   // a block that is up with no disc has its drive all the same (#208)
    bool _cdKeepRequest(const uint16_t* cr);   // a drive request with no disc read: dropped, kept or opening the tray
    void _cdRunKept();
    bool _cdOutsidePlayRange() const;
    void _cdReport();      // one report of the drive: Q subchannel, the periodic report and SCDQ (#331)
    double _cdReportPeriod();   // the time to the next one, in cdTick's sectors
    uint32_t _cdCostSector();
    double _cdStepCost();   // the next step's time in cdTick's sectors, the SAROO's data sectors faster (#333)
    void _cdDriveStep();
    void _cdUpdateSubQ();
    uint32_t _cdFiFad(const uint8_t* table, uint32_t off);
    uint32_t _cdFiSize(const uint8_t* table, uint32_t off);
    void _cdReadRecord(uint8_t* table, uint32_t off, const uint8_t* rec);
    void _cdFlsBuildFilter(int32_t fnum, uint32_t fad, uint32_t range, uint8_t mode, uint32_t file);
    bool _cdFlsStep();
    bool _cdFlsTakeBuf();
    bool _cdFlsRead(uint8_t* dest, uint32_t off, uint32_t mask, uint32_t count);
    bool _cdFlsCoroutine();
    void _cdDtConfigureBuf(int32_t b);
    uint16_t _cdDtReadWord();
    uint32_t _cdReadDtr(int size);
    void _cdWriteDtr(uint32_t value, int size);
    void _cdDtInit(const std::vector<int32_t>& list, int32_t words, bool freeAtEnd, uint32_t offWord = 0);
    void _cdDtInitWrite(const std::vector<int32_t>& list, int32_t fnum);
    void _cdDtConfigureBufWrite();
    void _cdDtWriteWord(uint16_t val);
    void _cdExecute();
    
    uint32_t scspRead(uint32_t off, int size);
    // The sound CPU's accesses, `cycle` being its cycles past the sound clock's place (M68kCore::tot_cycles).
    uint32_t scspRead68k(uint32_t off, int size, int64_t cycle);
    void scspWrite68k(uint32_t off, uint32_t val, int size, int64_t cycle);
    int64_t scsp68kCycle = -1;   // set during one of those; -1 for anyone else's access
    int64_t _scspSoundCycle() const;
    uint32_t _scspMonitoredSlot() const;
    // The debugging core's read of a register area (#166, system_bus_peek.cpp): the byte a program's read of bus
    // address `a` would give now, with what the read changes put back. False, with the reason, when there is no such
    // read.
    bool peekByte(uint32_t a, uint8_t& out, const char*& why);
    void _scspRefreshDsp(uint32_t off);
    void _scspStoreDsp(uint32_t off);
    void _scspRefreshMidi();
    uint32_t _scspWordWritten(uint32_t base, uint32_t off, uint32_t val, int size);
    uint32_t _scspTimWritten(uint32_t base, uint32_t off, uint32_t val, int size);
    void _scspRefreshCa();
    // #114: the bits of the SCSP register word at `word` (even) that a read gives back; write-only ones read 0.
    static uint32_t _scspReadMask(uint32_t word);
    void _scspDma();
    void scspWrite(uint32_t off, uint32_t val, int size);
    void scspTick(uint32_t samples);
    // #112, #195: the sound side's `cycles68k` cycles of the 68000's clock, the chip stepping a sample each time that
    // clock reaches a multiple of SCSP_M68K_CYCLES_PER_SAMPLE, so the 68000 sees the timers and SCIPD bit 10 at its own
    // cycle, however the caller cuts the time; run68k(c) runs it for c cycles. Returns the samples stepped.
    uint32_t scspRun(int32_t cycles68k, const std::function<void(int32_t)>& run68k);
    // The 68000's cycles of a sample's first `phase` cycles of the clock, less the internal DMA's share (#195).
    int32_t _scspCycles68kBy(int32_t phase) const;
    void _scspSetPending(uint32_t bits);
    void _scspClearPending(uint32_t bits);
    void _scspEvalInt();
    uint8_t scspLevel68k();
    void vblankIn();
    void vblankOut();
    // V-Blank-OUT's interrupt, which the console raises in the blank's last line (#297). vblankOut raises it itself when
    // nothing has (a test's rig, which has no scheduler). Not in the save state: a frame ends with it false.
    void vblankOutInterrupt();
    bool vblankOutRaised = false;
    bool _scuTimer0Check();
    void _scuTimer1Check(bool matchT0);
    // EV_SCU_TIMER1: timer 1's count reached 0, T1S dots after the H-Blank-IN that loaded it (#110).
    void scuTimer1Zero();
    
    void connectScheduler(Scheduler* plan);
    struct TvGeometry {
        bool ok;           // false where the JS returns null (no VDP2 registers yet)
        uint32_t width;
        int32_t height;    // -1: VRESO "Not Allowed", do not touch
        explicit operator bool() const { return ok; }
    };
    TvGeometry tvGeometry();
    uint32_t linesVisibleTv();
    // #60: the field's lines and the line's cycles for the region and the TVMD's HRESO, into linesPerFrame,
    // cyclesPerLine and cyclesHblank; the frame calls it as it starts.
    void latchFieldTiming();
    // #60: the system clock in Hz, by region and CKCHG320/CKCHG352 (smpcDotsel).
    uint32_t clockHz() const;
    void _markReadTemp();
    // `line`: the line that starts, counted from VBlank-IN as the scheduler counts it (-1: unknown).
    void hblankIn(int32_t line = -1);
    void hblankTick();
    void _latchHv();
    uint16_t _hCounterOfDot(uint32_t dot);
    // #139: the V counter's line (the display's first is 0) of the scheduler's line `line` (VBlank-IN's is 0).
    uint32_t _vCounterLine(int64_t line);
    uint16_t _vcntOfLine(uint32_t line);
    void _buildPages();
    void _buildWaits();
    // #141: VDP2 register reads a word at a time, the read-only registers from the bus's status, and the bank's
    // read-only bytes held fixed after a write.
    uint32_t _vdp2RegRead(uint32_t off, int size);
    uint32_t _vdp2RegWord(uint32_t off);
    void _vdp2KeepReadOnly();
    void putCartridge(Cartridge* cart);
    
    // Bus Interface Overrides
    uint8_t readByte(uint32_t addr) override;
    uint16_t readWord(uint32_t addr) override;
    uint32_t readLong(uint32_t addr) override;
    void writeByte(uint32_t addr, uint8_t value) override;
    void writeWord(uint32_t addr, uint16_t value) override;
    void writeLong(uint32_t addr, uint32_t value) override;
    
    uint32_t _mmioRead(uint32_t a, int size);
    void _mmioWrite(uint32_t a, uint32_t value, int size);
    uint32_t _mmioReadDevice(uint32_t a, int size);
    void _mmioWriteDevice(uint32_t a, uint32_t value, int size);
    // --events (#29): one line per chip register access, with the master SH-2's PC and cycles,
    // the same format as htmlsaturn's bus.js, so the two can be diffed inside a frame.
    bool traceEvents = false;
    void _traceMmio(char kind, uint32_t a, int size, uint32_t value);
    // --events-sound (#353): with traceEvents, one line too for each access to sound RAM that says something about the
    // two sides: the SH-2s' and the SCU's reads and writes, and the 68000's writes (its reads are its program's
    // fetches too). Only offsets traceSoundFirst to traceSoundLast. While on, sound RAM's pages are off the fast path;
    // off, nothing is asked but one flag at the 68000's writes. It only reads: no state, not saved. A CPU in a proven
    // idle loop makes no access in the passes it skips, so a poll shows the passes that ran.
    uint32_t traceSoundFirst = 0, traceSoundLast = 0x7FFFF;
    void traceSoundRam(bool on);
    bool tracingSoundRam() const { return this->soundTrace; }
    // The 68000's write at offset `at` of sound RAM, its instruction's address and its own cycles.
    void traceSound68k(uint32_t at, uint32_t value, int size, uint32_t pc, int64_t cycle);
private:
    bool soundTrace = false;
    void _traceSound(char kind, const char* who, uint32_t a, int size, uint32_t value, uint32_t pc, int64_t cycle);
    void _traceSoundAccess(char kind, uint32_t a, int size, uint32_t value);
public:
    
    uint32_t _readRegBE(const uint8_t* buf, uint32_t off, int size);
    void _writeRegBE(uint8_t* buf, uint32_t off, uint32_t value, int size);
    
    void _cdCommandRequest();
    void _cdResolveCommand();
    void _registerUnknown(const std::string& type, uint32_t a, int size);
    // The debugging core's write nobody takes (#8, debug/event_watch.h), whether `logging` is on or not: the map above
    // is in the save state, so turning it on isn't observing. Null when nobody looks.
    static void (*unknownWriteHook)(uint32_t a, int size);
    void _romWrite(uint32_t a, int size);
    void _alertRegisterWrite(uint32_t a, int size);
    // The log's sources (#92, debug/log_taps.h), null while off: the radar's accesses, reads and writes, and each
    // command the CD block runs with what the host wrote in CR1-CR4. They only read.
    static std::atomic<void (*)(const std::string& type, uint32_t a, int size)> radarHook;
    static std::atomic<void (*)(const uint16_t cr[4])> cdCommandHook;
    void _descDump();
    std::map<std::string, int32_t>& mmioUnknown(); // the JS getter: flushes the accumulator first
    
private:
    // Helper for SharedArrayBuffer logic
    std::vector<uint8_t> createCompBuffer(uint32_t size);
};

} // namespace saturn
