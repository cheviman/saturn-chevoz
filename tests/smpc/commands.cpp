/**
 *    Name:         commands.cpp
 *    Description:  The SMPC's command set (ST-169-R1): each command's code in OREG31, its minimum time, its
 *                  state effects (slave, sound, CD, clock, NMI, reset), and the INTBACK status and peripheral
 *                  batches (#99), when the INTBACK's peripheral phase begins and ends (#104, #123) and when an
 *                  INTBACK for the peripherals alone answers on the console (#155), how the one with the status
 *                  goes on and ends on the console (#104: its status's time and SR, the continue, BREAK), and what SYSRES
 *                  (#101), the clock change (#102) and CDON/CDOFF (#103) do to the console, the harness's SCSP and
 *                  SCU DSP hooks included (#251), and --audio's samples across both (#256). The expected bytes
 *                  and times are written from ST-169-R1's tables and pages, not from what the emulator does. What the manual gives and the native doesn't do yet
 *                  is printed OPEN with its issue and is not a failure.
 *    Version:      0.2.10
 *    Created:      28-11-2026
 *    Modified:     21-12-2026 (#256: the WAV's samples across SYSRES and CKCHG352; 0.2.8: #269, SETTIME's day of the week; 0.2.9: #171, a command's end with the scheduler running; 0.2.10: #270, the INTBACK's status at smpc_intback_when's points), 10-12-2026 (#232: OREG31 after
 *                  SYSRES; #251: the hooks over SYSRES and the clock change)
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"
#include "system_bus/system_bus.h"
#include "sh2/sh2.h"
#include "cd/cd.h"
#include "scsp/scsp.h"
#include "scu/scu.h"
#include "scheduler/scheduler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{
	// SMPC register addresses (ST-169-R1 p.7)
	constexpr uint32_t IREG0 = 0x20100001;
	constexpr uint32_t IREG1 = 0x20100003;
	constexpr uint32_t IREG2 = 0x20100005;
	constexpr uint32_t COMREG = 0x2010001F;
	constexpr uint32_t OREG0 = 0x20100021;
	constexpr uint32_t OREG31 = 0x2010005F;
	constexpr uint32_t SR = 0x20100061;
	constexpr uint32_t SF = 0x20100063;

	// Command codes (ST-169-R1 Tables 2.1-2.3, p.12)
	constexpr uint8_t CMD_MSHON = 0x00;
	constexpr uint8_t CMD_SSHON = 0x02;
	constexpr uint8_t CMD_SSHOFF = 0x03;
	constexpr uint8_t CMD_SNDON = 0x06;
	constexpr uint8_t CMD_SNDOFF = 0x07;
	constexpr uint8_t CMD_CDON = 0x08;
	constexpr uint8_t CMD_CDOFF = 0x09;
	constexpr uint8_t CMD_SYSRES = 0x0D;
	constexpr uint8_t CMD_CKCHG352 = 0x0E;
	constexpr uint8_t CMD_CKCHG320 = 0x0F;
	constexpr uint8_t CMD_INTBACK = 0x10;
	constexpr uint8_t CMD_SETTIME = 0x16;
	constexpr uint8_t CMD_SETSMEM = 0x17;
	constexpr uint8_t CMD_NMIREQ = 0x18;
	constexpr uint8_t CMD_RESENAB = 0x19;
	constexpr uint8_t CMD_RESDISA = 0x1A;

	// Clock frequencies (ST-169-R1 p.3, Table 1.1)
	constexpr uint32_t CLOCK_NTSC_320_HZ = 26874100;
	constexpr uint32_t CLOCK_NTSC_352_HZ = 28636400;
	constexpr uint32_t CLOCK_PAL_320_HZ = 26687500;

	// Command minimum times in microseconds (ST-169-R1 command pages)
	constexpr int64_t TIME_30US = 30;
	constexpr int64_t TIME_40US = 40;
	constexpr int64_t TIME_70US = 70;
	constexpr int64_t TIME_100MS = 100000;
	constexpr int64_t TIMED_APART = 0;   // the table's time for a command timed on its own
	// INTBACK's status: p.17's "approximately 300 us"; on the console the request 875-877 ticks of 8 cycles after COMREG
	// away from V-BLANK-IN and 996-1012 when COMREG lands on it (#270: sdk/tests/smpc_intback_when through SAROO,
	// 13-12-2026, the FRT at /8), less the disc's own path from COMREG to its FRT read, 31 cycles on the native
	constexpr double CONSOLE_HZ = 26874100.0;      // the console's master in the 320 mode, NTSC (Table 1.1, p.3)
	constexpr double WHEN_TICK_CYCLES = 8.0;       // the disc's FRT at /8
	constexpr double WHEN_PATH_CYCLES = 31.0;
	constexpr double TIME_INTBACK_STATUS_LOW_US = (875 * WHEN_TICK_CYCLES - WHEN_PATH_CYCLES) * 1e6 / CONSOLE_HZ;
	constexpr double TIME_INTBACK_STATUS_HIGH_US = (877 * WHEN_TICK_CYCLES - WHEN_PATH_CYCLES) * 1e6 / CONSOLE_HZ;
	constexpr double TIME_INTBACK_AT_VBLANK_IN_LOW_US = (996 * WHEN_TICK_CYCLES - WHEN_PATH_CYCLES) * 1e6 / CONSOLE_HZ;
	constexpr double TIME_INTBACK_AT_VBLANK_IN_HIGH_US = (1012 * WHEN_TICK_CYCLES - WHEN_PATH_CYCLES) * 1e6 / CONSOLE_HZ;
	// Where the disc's COMREG lands after V-BLANK-IN, the least and the most on the native (#270)
	constexpr int64_t WHEN_AT_VBLANK_IN_CYCLES[] = { 139, 220 };
	// The disc's other two points: 300 us before V-BLANK-IN and 600 us after it
	constexpr double WHEN_BEFORE_US = 300.0, WHEN_AFTER_US = 600.0;
	// BREAK in the peripheral phase: SF falls 6 ticks of 128 cycles after it on the console, +-1 tick (#104)
	constexpr double TIME_BREAK_LOW_US = 23.8;
	constexpr double TIME_BREAK_HIGH_US = 33.3;
	// The INTBACK's first batch with OPE 0, before V-BLANK-IN (#155's range; #104's continues fall in it: VCNT 206-207)
	constexpr double OPTIMIZED_LOW_US = 931.0;
	constexpr double OPTIMIZED_HIGH_US = 1150.3;

	// SCU IST bit 7 (System Manager/SMPC interrupt), byte at 0xA7
	constexpr uint8_t SCU_IST_SMPC = 0x80;
	constexpr uint8_t SCU_IST_OFFSET = 0xA7;

	// IREG0 bits for INTBACK control (ST-169-R1 p.50)
	constexpr uint8_t IREG0_CONTINUE = 0x80;
	constexpr uint8_t IREG0_BREAK = 0x40;

	// INTBACK's command parameters (p.36-38, p.42-43): IREG0 01H asks for the status, IREG1's PEN (bit 3) for the
	// peripheral data with both ports in 15-byte mode, and IREG2 is always F0H
	constexpr uint8_t IREG0_STATUS = 0x01;
	constexpr uint8_t IREG1_NO_PERIPHERALS = 0x00;
	constexpr uint8_t IREG1_PEN = 0x08;
	// IREG1's OPE (bit 1, p.38): 1, the acquisition time not optimized; the collection begins at V-BLANK-OUT (p.56)
	constexpr uint8_t IREG1_OPE = 0x02;
	constexpr uint8_t IREG2_INTBACK = 0xF0;

	// The SR (p.39 for the status, figure 3.13 on p.66 for peripheral data): status 0 1 PDE RESB; peripheral data
	// 1 PDL NPE RESB P2MD P1MD. Nothing pressed on the reset button and both ports in 15-byte mode.
	constexpr uint8_t SR_STATUS = 0x40;            // the status, no peripheral data left
	// The status, peripheral data left: p.39 gives 0 1 PDE for bits 7-5; the console reads 6FH, the port modes at 11B
	// (#104, intback_session's "end")
	constexpr uint8_t SR_STATUS_PDE = 0x6F;
	constexpr uint8_t SR_PERIPHERAL_LAST = 0xC0;   // bit 7, PDL (first batch), NPE 0 (nothing left)

	// SETTIME's IREG0-6 in BCD (p.46), 28-11-2026 19:30:45, a Saturday: year 20 26, day of the week 6 (Saturday)
	// with month BH (November), day, hour, minute, second; the status gives them back in OREG1-7 (p.39)
	constexpr int SETTIME_BYTES = 7;
	constexpr uint8_t SETTIME_DATA[SETTIME_BYTES] = { 0x20, 0x26, 0x6B, 0x28, 0x19, 0x30, 0x45 };
	// sdk/tests/smpc_settime's control (cheviman/saturn-fullset#749): Sunday 06-12-2026 12:34:56 sent with day of the week 5
	// (IREG2 5CH). The console's SMPC gave the 5 back (SAROO, 13-12-2026), not the date's 0 (#269).
	constexpr uint8_t SETTIME_CONTROL_DATA[SETTIME_BYTES] = { 0x20, 0x26, 0x5C, 0x06, 0x12, 0x34, 0x56 };
	constexpr int SETTIME_WEEKDAY_OREG = 3;   // OREG3: day of the week in bits 7-4, month in bits 3-0 (p.39)
	// A second at the fastest clock (Table 1.1, p.3): the RTC ticks on, the day doesn't change
	constexpr int64_t SECOND_CYCLES = 28636400;
	// SETSMEM's IREG0-3 (p.44), any four bytes; the status gives them back in OREG12-15 (p.41)
	constexpr int SMEM_BYTES = 4;
	constexpr uint8_t SMEM_DATA[SMEM_BYTES] = { 0x12, 0x34, 0x56, 0x78 };
	constexpr int OREG_SMEM1 = 12;

	// Longer than the longest command, 100 ms at the fastest clock (p.29-31; Table 1.1, p.3): a command is over
	constexpr int64_t SETTLE_CYCLES = 3000000;
	// The console's NMIs after a command, in FRT ticks at phi/8 from the COMREG write (#169: sdk/tests/clock_change
	// through SAROO, 04-12-2026), less the disc's own path, the 5-7 ticks it read on the native when the NMI came at
	// the write: NMIREQ's 181 with no clock change before, SF still busy; CKCHG352's 362,140 and 362,162 in the two
	// runs, issued in the 320 mode.
	constexpr int64_t FRT_PHI8 = 8;
	constexpr int64_t DISC_PATH_LOW_TICKS = 5, DISC_PATH_HIGH_TICKS = 7;
	constexpr int64_t NMIREQ_NMI_LOW = (181 - DISC_PATH_HIGH_TICKS) * FRT_PHI8;
	constexpr int64_t NMIREQ_NMI_HIGH = (181 - DISC_PATH_LOW_TICKS) * FRT_PHI8;
	constexpr int64_t CKCHG352_NMI_LOW = (362140 - DISC_PATH_HIGH_TICKS) * FRT_PHI8;
	constexpr int64_t CKCHG352_NMI_HIGH = (362162 - DISC_PATH_LOW_TICKS) * FRT_PHI8;

	// OREG8: CTG1 and CTG0 in bits 1-0, bits 7-2 0 (p.39); OREG9: the area code, 4H North America (p.40)
	constexpr uint8_t OREG8_ZERO_BITS = 0xFC;
	constexpr uint8_t AREA_NORTH_AMERICA = 0x04;
	// OREG10 with nothing turned on (p.40): b7 0, DOTSEL 0, b5 1, b4 1, MSHNMI 1, b2 1, SYSRES 1, SNDRES 0
	constexpr uint8_t OREG10_POWER_ON = 0x3E;
	constexpr uint8_t OREG10_BIT4 = 0x10;   // "b4 1B": a fixed 1 (p.40)

	// A pad with nothing pressed on port 1 and port 2 empty: F1 02 FF FF, then F0 (p.66-68, table 3.10)
	constexpr uint8_t PAD_RELEASED = 0xFF;
	constexpr uint8_t PAD_PORT_DATA[] = { 0xF1, 0x02, 0xFF, 0xFF, 0xF0 };

	// OREG bits for status (ST-169-R1 p.39-41)
	constexpr uint8_t OREG0_RESD = 0x40;   // Bit 6: Reset disable
	constexpr uint8_t OREG0_STE = 0x80;    // Bit 7: SETTIME enable
	constexpr uint8_t OREG10_SNDRES = 0x01; // Bit 0
	constexpr uint8_t OREG10_DOTSEL = 0x40; // Bit 6
	constexpr uint8_t OREG11_CDRES = 0x40;  // Bit 6
	// OREG11 as the console's first INTBACK read it, after the boot ROM: 02H, CDRES 0 and the reserved bit 1 at 1
	// (sdk/tests/cdres, cold power-on with SAROO, photographed 04-12-2026, #152).
	constexpr uint8_t OREG11_POWER_ON_CONSOLE = 0x02;

	// Helper to format a byte in hex
	std::string hex(unsigned v)
	{
		char buf[4];
		snprintf(buf, sizeof(buf), "%02X", v);
		return std::string(buf);
	}

	// Issue a command: set SF, write code to COMREG (ST-169-R1 Figure 2.2, p.14)
	void issue(saturn::SystemBus& bus, uint8_t code)
	{
		bus.writeByte(SF, 1);
		bus.writeByte(COMREG, code);
	}

	// With the system clock a command's end is an event at its own cycle (#171): the events due by plan.cycle, the
	// SMPC's given to the bus as Machine::runFrame dispatches it. The others are the test's own to make.
	void smpcDue(saturn::Scheduler& plan, saturn::SystemBus& bus)
	{
		int ev;
		while((ev = plan.takeExpired()) != -1)
			if(ev == saturn::EV_SMPC) bus.smpcEvent();
	}

	// Check command timing: SF must be 1 for N-1 cycles, 0 at N (ST-169-R1 command pages)
	// SF busy until lowUs and ready by highUs, a range the console gives
	std::string timingRange(saturn::SystemBus& bus, double lowUs, double highUs, uint32_t hz)
	{
		const int64_t low = static_cast<int64_t>(std::floor(lowUs * hz / 1e6));
		const int64_t high = static_cast<int64_t>(std::ceil(highUs * hz / 1e6));
		if((bus.readByte(SF) & 1) != 1) return "SF not 1 at start";
		bus.smpcTick(low);
		if((bus.readByte(SF) & 1) != 1) return "SF 0 before " + std::to_string(lowUs) + " us";
		bus.smpcTick(high - low);
		if((bus.readByte(SF) & 1) != 0) return "SF 1 after " + std::to_string(highUs) + " us";
		return "";
	}

	std::string timing(saturn::SystemBus& bus, int64_t us, uint32_t hz)
	{
		int64_t n = (int64_t)std::ceil(us * hz / 1e6);
		
		// SF must be 1 now
		if((bus.readByte(SF) & 1) != 1)
		{
			return "SF not 1 at start";
		}

		// SF must be 1 after N-1 cycles
		bus.smpcTick(n - 1);
		if((bus.readByte(SF) & 1) != 1)
		{
			return "SF not 1 after " + std::to_string(n - 1) + " cycles";
		}

		// SF must be 0 after 1 more cycle
		bus.smpcTick(1);
		if((bus.readByte(SF) & 1) != 0)
		{
			return "SF not 0 after " + std::to_string(n) + " cycles";
		}

		return "";
	}

	// Get INTBACK status: IREG0=01, IREG1=00, IREG2=F0, read OREG0-15 (ST-169-R1 p.42)
	std::string status(saturn::SystemBus& bus, std::array<uint8_t, 16>& o)
	{
		bus.writeByte(IREG0, IREG0_STATUS);
		bus.writeByte(IREG1, IREG1_NO_PERIPHERALS);
		bus.writeByte(IREG2, IREG2_INTBACK);
		issue(bus, CMD_INTBACK);
		bus.smpcTick(SETTLE_CYCLES);

		for(int i = 0; i < 16; ++i)
		{
			o[i] = bus.readByte(OREG0 + 2 * i);
		}

		if((bus.readByte(SF) & 1) != 0)
		{
			return "SF not 0 after INTBACK";
		}

		return "";
	}

	int checks = 0, failed = 0, open = 0;

	void check(const char* name, const std::string& what)
	{
		checks++;
		if(what.empty()) { std::printf("PASS %s\n", name); return; }
		failed++;
		std::printf("FAIL %s: %s\n", name, what.c_str());
	}

	void openMsg(const char* name, const char* what)
	{
		open++;
		std::printf("OPEN %s: %s\n", name, what);
	}

	// --- The clock change's and SYSRES's marks (#101, #102) ---
	// Where a program writes each memory and register, cache-through (ST-169-R1 p.7 for the SMPC; ST-013-R3 and
	// ST-058-R2 for the VDP1's and VDP2's areas; SCU User's Manual p.3-4 for the map and p.55 for IMS).
	constexpr uint32_t BACKUP_AT = 0x20180001;       // the backup RAM's first byte (odd addresses)
	constexpr uint32_t WRAM_L_AT = 0x20200000;
	constexpr uint32_t WRAM_H_AT = 0x26000000;
	constexpr uint32_t SOUND_RAM_AT = 0x25A00000;
	constexpr uint32_t SCSP_MCIEB_AT = 0x25B0042A;   // SCSP common control, main CPU interrupt enable (ST-077-R2)
	constexpr uint32_t VDP1_VRAM_AT = 0x25C00000;
	constexpr uint32_t VDP2_VRAM_AT = 0x25E00000;
	constexpr uint32_t VDP2_CRAM_AT = 0x25F00000;
	constexpr uint32_t VDP2_TVMD_AT = 0x25F80000;
	constexpr uint32_t SCU_T0C_AT = 0x25FE0090;      // timer 0 compare
	constexpr uint32_t SCU_IMS_AT = 0x25FE00A0;
	constexpr uint32_t SCU_IMS_POWER_ON = 0x0000BFFF;   // IMS's initial value (SCU User's Manual p.55)
	constexpr uint32_t SCU_IMS_MARK = 0x00000000;
	constexpr uint16_t MARK = 0x5A5A;
	constexpr uint16_t TVMD_MARK = 0x8000;           // DISP (ST-058-R2 p.16)
	constexpr uint16_t SCSP_MARK = 0x0040;
	constexpr uint16_t T0C_MARK = 0x0123;
	constexpr uint32_t VDP1_PTMR_AT = 0x05D00004;    // ST-013-R3, 4.3
	constexpr uint16_t VDP1_PTMR_AUTO = 0x0002;      // PTM 10B: draws at every frame change (4.3)

	void leaveMarks(saturn::SystemBus& bus)
	{
		bus.writeByte(BACKUP_AT, static_cast<uint8_t>(MARK));
		bus.writeWord(WRAM_L_AT, MARK);
		bus.writeWord(WRAM_H_AT, MARK);
		bus.writeWord(SOUND_RAM_AT, MARK);
		bus.writeWord(SCSP_MCIEB_AT, SCSP_MARK);
		bus.writeWord(VDP1_VRAM_AT, MARK);
		bus.writeWord(VDP2_VRAM_AT, MARK);
		bus.writeWord(VDP2_CRAM_AT, MARK);
		bus.writeWord(VDP2_TVMD_AT, TVMD_MARK);
		bus.writeWord(SCU_T0C_AT, T0C_MARK);
		bus.writeLong(SCU_IMS_AT, SCU_IMS_MARK);
	}

	uint32_t scuReg(const saturn::SystemBus& bus, uint32_t at)
	{
		const uint32_t o = at & 0xFF;
		return (uint32_t(bus.scuRegs[o]) << 24) | (uint32_t(bus.scuRegs[o + 1]) << 16) | (uint32_t(bus.scuRegs[o + 2]) << 8) | bus.scuRegs[o + 3];
	}

	uint16_t word(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }

	// The LSIs the clock change puts at their power-on values (p.30-31), and the same after a SYSRES: "" when all of it
	// is as at power on. The clock change keeps the VRAMs (clockChange), against p.30's "VRAM: Not retained": the
	// console keeps every word of VDP1 VRAM, the frame buffers, VDP2 VRAM and colour RAM (sdk/tests/clock_change,
	// #153, 04-12-2026); a SYSRES retains no memory but the backup RAM (p.29).
	std::string lsiAtPowerOn(const saturn::SystemBus& bus, bool clockChange = false)
	{
		if(clockChange ? word(&bus.vdp1Vram[0]) != MARK : word(&bus.vdp1Vram[0]) != 0)
			return clockChange ? "VDP1 VRAM mark lost" : "VDP1 VRAM kept";
		if(clockChange ? word(&bus.vdp2Vram[0]) != MARK : word(&bus.vdp2Vram[0]) != 0)
			return clockChange ? "VDP2 VRAM mark lost" : "VDP2 VRAM kept";
		if(!clockChange && word(&bus.cram[0]) != 0) return "colour RAM kept";
		if(word(&bus.vdp2Regs[VDP2_TVMD_AT & 0x1FF]) != 0) return "TVMD kept";
		if(scuReg(bus, SCU_IMS_AT) != SCU_IMS_POWER_ON) return "SCU IMS not 0000BFFFH";
		if(scuReg(bus, SCU_T0C_AT) != 0) return "SCU T0C kept";
		if(word(&bus.scspRam[SCSP_MCIEB_AT & 0xFFF]) != 0) return "SCSP MCIEB kept";
		return "";
	}

	std::string lsiMarked(const saturn::SystemBus& bus)
	{
		if(word(&bus.vdp1Vram[0]) != MARK) return "VDP1 VRAM mark lost";
		if(word(&bus.vdp2Vram[0]) != MARK) return "VDP2 VRAM mark lost";
		if(scuReg(bus, SCU_IMS_AT) != SCU_IMS_MARK) return "SCU IMS mark lost";
		if(word(&bus.scspRam[SCSP_MCIEB_AT & 0xFFF]) != SCSP_MARK) return "SCSP MCIEB mark lost";
		return "";
	}

	int64_t cyclesOf(int64_t us, uint32_t hz) { return static_cast<int64_t>(std::ceil(us * hz / 1e6)); }

	// --- A boot ROM for the machine (#101): the power-on vectors (SH7604 manual, table 4.4) and "BRA self; NOP"
	// (tables 2.12-2.16), written here, no Sega code.
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t ROM_CODE_AT = 0x100;
	constexpr uint32_t ROM_SP = 0x06100000;
	constexpr int NMI_VECTOR = 11;                   // the NMI's (SH7604 manual, table 4.4)
	constexpr uint16_t BRA_SELF = 0xAFFE;
	constexpr uint16_t SH_NOP = 0x0009;
	// 100 ms are 6.0 NTSC fields (p.29): the command can't be over after 5 frames and is by the 8th.
	constexpr int FRAMES_BEFORE_SYSRES = 5;
	constexpr int FRAMES_AFTER_SYSRES = 3;
	constexpr int SETTIME_YEAR = 2026;
	constexpr int VDP1_LOCAL_MARK = 17;
	// The harness's hooks over a SYSRES (#251): slot 0 keyed on from the SH-2 and a one-command SCU DSP program.
	constexpr uint32_t SCSP_SLOT0_AT = 0x25B00000;    // slot 0's first word, the SCSP's 100000H (ST-077-R2 p.24) on the B-bus
	constexpr uint16_t SCSP_KEY_ON_EXECUTE = 0x1800;  // KYONEX (bit 12) and KYONB (bit 11): slot 0 keyed on (p.25, Figure 4.2; p.35, Table 4.10)
	constexpr uint32_t SCU_PPAF_AT = 0x25FE0080;      // the DSP's program control port (SCU User's Manual p.51, Figure 3.14)
	constexpr uint32_t SCU_PPD_AT = 0x25FE0084;       // its program RAM data port (p.53, Figure 3.15)
	constexpr uint32_t DSP_WORD_END = 0xF0000000;     // END (p.156, Figure 4.12)

	// What a hook was given: the engine that called it, and the slot and key on, or the address and the word.
	struct HookCall
	{
		const void* engine;
		uint32_t first;
		uint32_t second;
	};

	// Takes every sample the SCSP has made, as --audio's drain after a frame does, and gives how many.
	uint64_t drainSamples(saturn::ScspEngine& engine)
	{
		std::vector<float> left(saturn::ScspEngine::CAP), right(saturn::ScspEngine::CAP);
		return static_cast<uint64_t>(engine.readAudio(left.data(), right.data(), engine.samplesAvailable()));
	}

	// "" when the engine's sample count is the index of the next sample in what was drained (#61, #251).
	std::string countGoesOn(saturn::ScspEngine& engine, uint64_t drained)
	{
		const uint64_t next = drained + static_cast<uint64_t>(engine.samplesAvailable());
		if(engine.pushed == next) return "";
		return "sample count " + std::to_string(engine.pushed) + ", the next drained sample is " + std::to_string(next);
	}

	std::vector<uint8_t> idleRom()
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		const uint32_t vectors[] = { ROM_CODE_AT, ROM_SP };
		for(int v = 0; v < 2; v++)
			for(int b = 0; b < 4; b++) rom[v * 4 + b] = static_cast<uint8_t>(vectors[v] >> (24 - 8 * b));
		rom[ROM_CODE_AT] = BRA_SELF >> 8;
		rom[ROM_CODE_AT + 1] = BRA_SELF & 0xFF;
		rom[ROM_CODE_AT + 2] = SH_NOP >> 8;
		rom[ROM_CODE_AT + 3] = SH_NOP & 0xFF;
		// The clock change's NMI idles in the same loop.
		for(int b = 0; b < 4; b++) rom[NMI_VECTOR * 4 + b] = static_cast<uint8_t>(ROM_CODE_AT >> (24 - 8 * b));
		return rom;
	}

	// A boot ROM whose master never idles (#171): "ADD #1,R0; BRA back; NOP" (tables 2.12-2.16) counts in R0, so the
	// loop is never proven idle and the frame hooks see every instruction it runs.
	constexpr uint16_t ADD_1_R0 = 0x7001;
	constexpr uint16_t BRA_BACK_ONE = 0xAFFD;   // to the ADD: disp -3, from the BRA's address + 4
	std::vector<uint8_t> countingRom()
	{
		std::vector<uint8_t> rom = idleRom();
		const uint16_t code[] = { ADD_1_R0, BRA_BACK_ONE, SH_NOP };
		for(size_t i = 0; i < sizeof(code) / sizeof(code[0]); i++)
		{
			rom[ROM_CODE_AT + 2 * i] = static_cast<uint8_t>(code[i] >> 8);
			rom[ROM_CODE_AT + 2 * i + 1] = static_cast<uint8_t>(code[i] & 0xFF);
		}
		return rom;
	}

	// A command issued by the master at the first instruction it begins at or after `issueAfter`, and where the master
	// first sees SF ready after it, both on the system clock (#171). The issue is the master's own pair of writes, SF
	// then COMREG (figure 2.2, p.14), made from the hook as the instruction begins. `longestStep`: the most cycles one
	// of its steps took, the resolution the master sees SF with.
	struct EndProbe : saturn::machine::FrameHooks
	{
		uint8_t code = 0;
		bool status = false;   // an INTBACK for the status alone: IREG0 01H, IREG1 00H, IREG2 F0H (p.42)
		int64_t issueAfter = 0;
		int64_t issuedAt = -1, readyAt = -1, stepAt = 0, longestStep = 0;
		void sh2Before(saturn::Sh2& c) override
		{
			if(&c != saturn::machine::cpu.get()) return;
			stepAt = saturn::machine::plan.cycleAlive();
			if(issuedAt >= 0 || stepAt < issueAfter) return;
			saturn::SystemBus& bus = saturn::machine::bus;
			if(status)
			{
				bus.writeByte(IREG0, IREG0_STATUS);
				bus.writeByte(IREG1, IREG1_NO_PERIPHERALS);
				bus.writeByte(IREG2, IREG2_INTBACK);
			}
			issue(bus, code);
			issuedAt = stepAt;
		}
		void sh2After(saturn::Sh2& c, bool) override
		{
			if(&c != saturn::machine::cpu.get()) return;
			const int64_t now = saturn::machine::plan.cycleAlive();
			longestStep = std::max(longestStep, now - stepAt);
			if(issuedAt >= 0 && readyAt < 0 && (saturn::machine::bus.smpc[SF & 0x7F] & 1) == 0) readyAt = now;
		}
		void lineBegun(int32_t) override {}
	};

	// --- The CD block (#103) ---
	// Its registers on the A-bus: HIRQ and CR1-CR4, four bytes apart; at power on CR1-CR4 read "\0CDBLOCK".
	constexpr uint32_t CD_HIRQ_AT = 0x25890008;
	constexpr uint32_t CD_CR1_AT = 0x25890018;
	constexpr uint32_t CD_CR_STEP = 4;
	constexpr uint16_t CD_SIGNATURE[] = { 0x0043, 0x4442, 0x4C4F, 0x434B };
	constexpr uint16_t CD_GET_STATUS = 0x0000;
	constexpr size_t DISC_SECTORS = 64;
	constexpr size_t DISC_SECTOR_BYTES = 2048;
	constexpr uint8_t BUFFER_MARK = 0xA5;
	constexpr double SECOND_OF_SECTORS = 150;        // the drive's data sectors a second (2x)
	// What the console's own block answered to CDOFF and CDON (sdk/tests/cd_onoff 0.1.0, SAROO switched to the
	// console's block, no disc, photographed 04-12-2026): held, every register read FFFF; after CDON, 0 until the
	// signature, read 24 fields after the disc's first look, which follows CDON by one to three fields (its INTBACK
	// and a screen update); HIRQ with the signature 0BE1 (CMOK DCHG ESEL EHST ECPY EFLS MPED).
	constexpr uint16_t CD_HELD_READ = 0xFFFF;
	constexpr int CD_BOOT_FIELDS_MIN = 24;
	constexpr int CD_BOOT_FIELDS_MAX = 28;
	constexpr uint16_t CD_BOOT_HIRQ = 0x0BE1;

	std::string signature(saturn::SystemBus& bus)
	{
		for(int i = 0; i < 4; i++)
		{
			const uint16_t v = bus.readWord(CD_CR1_AT + CD_CR_STEP * i);
			if(v != CD_SIGNATURE[i]) return "CR" + std::to_string(i + 1) + " " + hex(v >> 8) + hex(v & 0xFF);
		}
		return "";
	}
}

int main()
{
	// 1. Command table: name, code, time (us), page
	struct Cmd
	{
		const char* name;
		uint8_t code;
		int64_t us;
		int page;
	};

	Cmd cmds[] = {
		{"MSHON", CMD_MSHON, TIME_30US, 22},
		{"SSHON", CMD_SSHON, TIME_30US, 23},
		{"SSHOFF", CMD_SSHOFF, TIME_30US, 24},
		{"SNDON", CMD_SNDON, TIME_30US, 25},
		{"SNDOFF", CMD_SNDOFF, TIME_30US, 26},
		{"CDON", CMD_CDON, TIME_40US, 27},
		{"CDOFF", CMD_CDOFF, TIME_40US, 28},
		{"NMIREQ", CMD_NMIREQ, TIMED_APART, 32},
		{"RESENAB", CMD_RESENAB, TIME_30US, 33},
		{"RESDISA", CMD_RESDISA, TIME_30US, 34},
		{"SETSMEM", CMD_SETSMEM, TIME_40US, 44},
		{"SETTIME", CMD_SETTIME, TIME_70US, 46},
		{"CKCHG352", CMD_CKCHG352, TIMED_APART, 30},
	};

	for(const auto& cmd : cmds)
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		// OREG31 equals command code (ST-169-R1 p.21)
		std::string what;
		bus->scuRegs[SCU_IST_OFFSET] = 0;
		if(cmd.code == CMD_SETTIME)
		{
			for(int i = 0; i < SETTIME_BYTES; ++i) bus->writeByte(IREG0 + 2 * i, SETTIME_DATA[i]);
		}
		issue(*bus, cmd.code);
		uint8_t oreg31 = bus->readByte(OREG31);
		if(oreg31 != cmd.code)
		{
			what = "OREG31 0x" + hex(oreg31) + ", expected 0x" + hex(cmd.code);
		}
		char name[64];
		snprintf(name, sizeof(name), "%s OREG31 (p.21)", cmd.name);
		check(name, what);

		// Timing (ST-169-R1 command page), but for the two the console timed
		if(cmd.us != TIMED_APART)
		{
			what = timing(*bus, cmd.us, CLOCK_NTSC_320_HZ);
			snprintf(name, sizeof(name), "%s time (p.%d)", cmd.name, cmd.page);
			check(name, what);
		}
		else bus->smpcTick(SETTLE_CYCLES);

		// No interrupt (ST-169-R1 Tables 2.1-2.3, p.12)
		what.clear();
		if((bus->scuRegs[SCU_IST_OFFSET] & SCU_IST_SMPC) != 0)
		{
			what = "IST bit 7 set";
		}
		snprintf(name, sizeof(name), "%s no interrupt (p.12)", cmd.name);
		check(name, what);
	}

	// 2. SSHON/SSHOFF slave state
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		saturn::Sh2 slave(*bus, "slave");
		bus->cpuMaster = &master;
		bus->cpuSlave = &slave;

		issue(*bus, CMD_SSHON);
		bus->smpcTick(SETTLE_CYCLES);
		std::string what;
		if(!bus->smpcSlaveOn) what = "smpcSlaveOn false";
		check("SSHON turns the slave on (p.23)", what);

		issue(*bus, CMD_SSHOFF);
		bus->smpcTick(SETTLE_CYCLES);
		what.clear();
		if(bus->smpcSlaveOn) what = "smpcSlaveOn true";
		check("SSHOFF turns the slave off (p.24)", what);
	}

	// 3. SNDON/SNDOFF sound state
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		issue(*bus, CMD_SNDON);
		bus->smpcTick(SETTLE_CYCLES);
		std::string what;
		if(!bus->smpcSoundOn) what = "smpcSoundOn false";
		else if(!bus->reset68k) what = "reset68k false";
		check("SNDON turns the sound CPU on (p.25)", what);

		std::array<uint8_t, 16> o;
		what = status(*bus, o);
		if(what.empty() && (o[10] & OREG10_SNDRES) == 0) what = "OREG10 SNDRES 0";
		check("SNDON status (p.40)", what);

		issue(*bus, CMD_SNDOFF);
		bus->smpcTick(SETTLE_CYCLES);
		what.clear();
		if(bus->smpcSoundOn) what = "smpcSoundOn true";
		check("SNDOFF turns it off (p.26)", what);

		what = status(*bus, o);
		if(what.empty() && (o[10] & OREG10_SNDRES) != 0) what = "OREG10 SNDRES 1";
		check("SNDOFF status (p.40)", what);
	}

	// 4. CDON/CDOFF CD state
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		issue(*bus, CMD_CDON);
		bus->smpcTick(SETTLE_CYCLES);
		std::array<uint8_t, 16> o;
		std::string what = status(*bus, o);
		if(what.empty() && (o[11] & OREG11_CDRES) == 0) what = "OREG11 CDRES 0";
		check("CDON (p.27)", what);

		issue(*bus, CMD_CDOFF);
		bus->smpcTick(SETTLE_CYCLES);
		what = status(*bus, o);
		if(what.empty() && (o[11] & OREG11_CDRES) != 0) what = "OREG11 CDRES 1";
		check("CDOFF (p.28)", what);
	}

	// 5. CKCHG352/CKCHG320 clock change
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		saturn::Sh2 slave(*bus, "slave");
		bus->cpuMaster = &master;
		bus->cpuSlave = &slave;

		// SSHON first
		issue(*bus, CMD_SSHON);
		bus->smpcTick(SETTLE_CYCLES);

		// CKCHG352
		issue(*bus, CMD_CKCHG352);
		std::string what;
		if(bus->smpcDotsel != 1) what = "smpcDotsel " + std::to_string(bus->smpcDotsel);
		else if(bus->clockHz() != CLOCK_NTSC_352_HZ) what = "clockHz " + std::to_string(bus->clockHz());
		else if(bus->smpcSlaveOn) what = "smpcSlaveOn true";
		else if(master.nmiPending) what = "NMI at the COMREG write";
		check("CKCHG352 (p.30)", what);

		bus->smpcTick(SETTLE_CYCLES);
		std::array<uint8_t, 16> o;
		what = status(*bus, o);
		if(what.empty() && (o[10] & OREG10_DOTSEL) == 0) what = "OREG10 DOTSEL 0";
		check("CKCHG352 status (p.40)", what);

		// CKCHG320
		issue(*bus, CMD_CKCHG320);
		bus->smpcTick(SETTLE_CYCLES);
		what.clear();
		if(bus->smpcDotsel != 0) what = "smpcDotsel " + std::to_string(bus->smpcDotsel);
		else if(bus->clockHz() != CLOCK_NTSC_320_HZ) what = "clockHz " + std::to_string(bus->clockHz());
		check("CKCHG320 (p.31)", what);

		what = status(*bus, o);
		if(what.empty() && (o[10] & OREG10_DOTSEL) != 0) what = "OREG10 DOTSEL 1";
		check("CKCHG320 status (p.40)", what);
	}

	// CKCHG352 time at 320
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		issue(*bus, CMD_CKCHG352);
		std::string what;
		bus->smpcTick(CKCHG352_NMI_LOW - 1);
		if(master.nmiPending || (bus->readByte(SF) & 1) != 1) what = "over before the console's NMI";
		bus->smpcTick(CKCHG352_NMI_HIGH - CKCHG352_NMI_LOW + 1);
		if(what.empty() && (!master.nmiPending || (bus->readByte(SF) & 1) != 0)) what = "no NMI at the console's time";
		check("CKCHG352 time at 320 (p.30)", what);
	}

	// SSHON time at 352
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		saturn::Sh2 slave(*bus, "slave");
		bus->cpuMaster = &master;
		bus->cpuSlave = &slave;

		issue(*bus, CMD_SSHON);
		bus->smpcTick(SETTLE_CYCLES);

		issue(*bus, CMD_CKCHG352);
		bus->smpcTick(SETTLE_CYCLES);

		issue(*bus, CMD_SSHON);
		std::string what = timing(*bus, TIME_30US, CLOCK_NTSC_352_HZ);
		check("SSHON time at 352 (p.23)", what);
	}

	// SSHON time on PAL
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		bus->areaCode = saturn::SystemBus::SMPC_AREA_EU_PAL;
		saturn::Sh2 master(*bus, "master");
		saturn::Sh2 slave(*bus, "slave");
		bus->cpuMaster = &master;
		bus->cpuSlave = &slave;

		issue(*bus, CMD_SSHON);
		std::string what = timing(*bus, TIME_30US, CLOCK_PAL_320_HZ);
		check("SSHON time on PAL (p.23)", what);
	}

	// NMIREQ's NMI comes with its time, SF still busy (#169): not at the write, and not at p.32's 30 us
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;
		saturn::Scheduler plan{};
		bus->connectScheduler(&plan);
		plan.cycle = 0;
		issue(*bus, CMD_NMIREQ);
		std::string what;
		if(master.nmiPending) what = "NMI at the COMREG write";
		int64_t nmiAt = -1, readyAt = -1;
		bool busyAtNmi = false;
		for(int64_t t = 1; t <= 4 * NMIREQ_NMI_HIGH && readyAt < 0; t++)
		{
			plan.cycle = t;
			smpcDue(plan, *bus);
			if(nmiAt < 0 && master.nmiPending)
			{
				nmiAt = t;
				busyAtNmi = (bus->readByte(SF) & 1) != 0;
			}
			if((bus->readByte(SF) & 1) == 0) readyAt = t;
		}
		if(what.empty() && (nmiAt < NMIREQ_NMI_LOW || nmiAt > NMIREQ_NMI_HIGH))
			what = "NMI at cycle " + std::to_string(nmiAt) + ", the console's " + std::to_string(NMIREQ_NMI_LOW) + "-"
				+ std::to_string(NMIREQ_NMI_HIGH);
		check("NMIREQ's NMI comes at the console's time (#169)", what);
		check("NMIREQ keeps SF busy at its NMI (#169)", busyAtNmi ? "" : "SF 0 at the NMI, or no NMI");
		check("NMIREQ's SF falls after its NMI", readyAt > nmiAt && nmiAt >= 0 ? "" : "SF ready at cycle " + std::to_string(readyAt));
	}

	// 6. NMIREQ after RESDISA
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		issue(*bus, CMD_RESDISA);
		bus->smpcTick(SETTLE_CYCLES);
		master.nmiPending = false;

		issue(*bus, CMD_NMIREQ);
		bus->smpcTick(SETTLE_CYCLES);
		std::string what;
		if(!master.nmiPending) what = "nmiPending false";
		check("NMIREQ after RESDISA (p.32)", what);
	}

	// 7. RESD state
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		std::array<uint8_t, 16> o;
		std::string what = status(*bus, o);
		if(what.empty() && (o[0] & OREG0_RESD) == 0) what = "OREG0 RESD 0";
		check("RESD at power on (p.39)", what);

		issue(*bus, CMD_RESENAB);
		bus->smpcTick(SETTLE_CYCLES);
		what = status(*bus, o);
		if(what.empty() && (o[0] & OREG0_RESD) != 0) what = "OREG0 RESD 1";
		check("RESENAB (p.33)", what);

		issue(*bus, CMD_RESDISA);
		bus->smpcTick(SETTLE_CYCLES);
		what = status(*bus, o);
		if(what.empty() && (o[0] & OREG0_RESD) == 0) what = "OREG0 RESD 0";
		check("RESDISA (p.34)", what);
	}

	// 8. SETTIME
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		for(int i = 0; i < SETTIME_BYTES; ++i) bus->writeByte(IREG0 + 2 * i, SETTIME_DATA[i]);

		issue(*bus, CMD_SETTIME);
		bus->smpcTick(SETTLE_CYCLES);

		std::array<uint8_t, 16> o;
		std::string what = status(*bus, o);
		for(int i = 0; i < SETTIME_BYTES && what.empty(); ++i)
		{
			if(o[1 + i] != SETTIME_DATA[i]) what = "OREG" + std::to_string(1 + i) + " 0x" + hex(o[1 + i]) + ", expected 0x" + hex(SETTIME_DATA[i]);
		}
		check("SETTIME (p.46)", what);

		what.clear();
		if((o[0] & OREG0_STE) == 0) what = "OREG0 STE 0";
		check("STE after SETTIME (p.39)", what);
	}

	// 8b. SETTIME keeps the day of the week it is sent, matching the date or not (#269)
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		for(int i = 0; i < SETTIME_BYTES; ++i) bus->writeByte(IREG0 + 2 * i, SETTIME_CONTROL_DATA[i]);
		issue(*bus, CMD_SETTIME);
		bus->smpcTick(SETTLE_CYCLES);

		std::array<uint8_t, 16> o;
		std::string what = status(*bus, o);
		const uint8_t sent = SETTIME_CONTROL_DATA[SETTIME_WEEKDAY_OREG - 1];
		if(what.empty() && o[SETTIME_WEEKDAY_OREG] != sent)
			what = "OREG3 0x" + hex(o[SETTIME_WEEKDAY_OREG]) + ", expected 0x" + hex(sent);
		check("SETTIME's day of the week as sent (p.46, console)", what);

		// The RTC goes on, within the same day: the day of the week stays as sent
		bus->rtcTick(SECOND_CYCLES);
		what = status(*bus, o);
		if(what.empty() && o[SETTIME_WEEKDAY_OREG] != sent)
			what = "OREG3 0x" + hex(o[SETTIME_WEEKDAY_OREG]) + " a second on, expected 0x" + hex(sent);
		check("SETTIME's day of the week a second on", what);
	}

	// 9. SETSMEM
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		for(int i = 0; i < SMEM_BYTES; ++i) bus->writeByte(IREG0 + 2 * i, SMEM_DATA[i]);

		issue(*bus, CMD_SETSMEM);
		bus->smpcTick(SETTLE_CYCLES);

		std::string what;
		for(int i = 0; i < SMEM_BYTES && what.empty(); ++i)
		{
			if(bus->smpcSmem[i] != SMEM_DATA[i]) what = "smpcSmem[" + std::to_string(i) + "] 0x" + hex(bus->smpcSmem[i]);
		}
		check("SETSMEM (p.44)", what);

		std::array<uint8_t, 16> o;
		what = status(*bus, o);
		for(int i = 0; i < SMEM_BYTES && what.empty(); ++i)
		{
			if(o[OREG_SMEM1 + i] != SMEM_DATA[i]) what = "OREG" + std::to_string(OREG_SMEM1 + i) + " 0x" + hex(o[OREG_SMEM1 + i]);
		}
		check("SETSMEM status (p.41)", what);
	}

	// 10. INTBACK status only
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		bus->writeByte(IREG0, IREG0_STATUS);
		bus->writeByte(IREG1, IREG1_NO_PERIPHERALS);
		bus->writeByte(IREG2, IREG2_INTBACK);
		issue(*bus, CMD_INTBACK);

		// OREG31 is 10H
		std::string what;
		uint8_t oreg31 = bus->readByte(OREG31);
		if(oreg31 != CMD_INTBACK) what = "OREG31 0x" + hex(oreg31) + ", expected 0x" + hex(CMD_INTBACK);
		check("INTBACK OREG31 (p.41)", what);

		// Timing
		//? the console's time was measured with IREG1 08H; the status alone is taken to take the same
		what = timingRange(*bus, TIME_INTBACK_STATUS_LOW_US, TIME_INTBACK_STATUS_HIGH_US, CLOCK_NTSC_320_HZ);
		check("INTBACK status time (p.17, the console's, #104)", what);
	}

	// INTBACK status interrupt
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		bus->writeByte(IREG0, IREG0_STATUS);
		bus->writeByte(IREG1, IREG1_NO_PERIPHERALS);
		bus->writeByte(IREG2, IREG2_INTBACK);
		bus->scuRegs[SCU_IST_OFFSET] = 0;
		issue(*bus, CMD_INTBACK);

		// the interrupt with SF's fall, in the console's range (#104)
		const int64_t low = (int64_t)std::floor(TIME_INTBACK_STATUS_LOW_US * CLOCK_NTSC_320_HZ / 1e6);
		const int64_t high = (int64_t)std::ceil(TIME_INTBACK_STATUS_HIGH_US * CLOCK_NTSC_320_HZ / 1e6);
		bus->smpcTick(low);
		std::string what;
		if((bus->scuRegs[SCU_IST_OFFSET] & SCU_IST_SMPC) != 0) what = "IST bit 7 set before the status's time";
		bus->smpcTick(high - low);
		if(what.empty() && (bus->scuRegs[SCU_IST_OFFSET] & SCU_IST_SMPC) == 0) what = "IST bit 7 clear after the status's time";
		else if(what.empty() && (bus->readByte(SF) & 1) != 0) what = "SF 1 with the interrupt";
		check("INTBACK status interrupt (p.12)", what);
	}

	// INTBACK status SR
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		bus->writeByte(IREG0, IREG0_STATUS);
		bus->writeByte(IREG1, IREG1_NO_PERIPHERALS);
		bus->writeByte(IREG2, IREG2_INTBACK);
		issue(*bus, CMD_INTBACK);
		bus->smpcTick(SETTLE_CYCLES);

		uint8_t sr = bus->readByte(SR);
		std::string what;
		if(sr != SR_STATUS) what = "SR 0x" + hex(sr) + ", expected 0x" + hex(SR_STATUS);
		check("INTBACK status SR (p.39)", what);
	}

	// INTBACK OREG8
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		std::array<uint8_t, 16> o;
		std::string what = status(*bus, o);
		if(what.empty() && (o[8] & OREG8_ZERO_BITS) != 0) what = "OREG8 bits 7-2 0x" + hex(o[8] & OREG8_ZERO_BITS);
		check("INTBACK OREG8 (p.39)", what);
	}

	// INTBACK OREG9 area
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		std::array<uint8_t, 16> o;
		std::string what = status(*bus, o);
		if(what.empty() && o[9] != AREA_NORTH_AMERICA) what = "OREG9 0x" + hex(o[9]) + ", expected 0x" + hex(AREA_NORTH_AMERICA);
		check("INTBACK OREG9 area (p.40)", what);
	}

	// INTBACK OREG10
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		std::array<uint8_t, 16> o;
		std::string what = status(*bus, o);
		if(what.empty() && o[10] != OREG10_POWER_ON) what = "OREG10 0x" + hex(o[10]) + ", expected 0x" + hex(OREG10_POWER_ON);
		check("INTBACK OREG10 (p.40)", what);
	}

	// INTBACK OREG10 bit 4 with slave on
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		saturn::Sh2 slave(*bus, "slave");
		bus->cpuMaster = &master;
		bus->cpuSlave = &slave;

		issue(*bus, CMD_SSHON);
		bus->smpcTick(SETTLE_CYCLES);

		std::array<uint8_t, 16> o;
		std::string what = status(*bus, o);
		if(what.empty() && (o[10] & OREG10_BIT4) == 0) what = "OREG10 bit 4 0";
		check("INTBACK OREG10 bit 4 with the slave on (p.40)", what);
	}

	// INTBACK OREG11
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		std::array<uint8_t, 16> o;
		std::string what = status(*bus, o);
		if(what.empty() && o[11] != OREG11_POWER_ON_CONSOLE) what = "OREG11 " + hex(o[11]);
		check("INTBACK OREG11 at power on, the console's 02H (p.40, #152)", what);
	}

	// 11. INTBACK status and peripherals
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;
		bus->ports[0].kind = saturn::CONTROLLER_PAD;
		bus->ports[0].a = PAD_RELEASED;
		bus->ports[0].b = PAD_RELEASED;

		bus->writeByte(IREG0, IREG0_STATUS);
		bus->writeByte(IREG1, IREG1_PEN);
		bus->writeByte(IREG2, IREG2_INTBACK);
		issue(*bus, CMD_INTBACK);
		bus->smpcTick(SETTLE_CYCLES);

		uint8_t sr = bus->readByte(SR);
		std::string what;
		if(sr != SR_STATUS_PDE) what = "SR 0x" + hex(sr) + ", expected 0x" + hex(SR_STATUS_PDE);
		check("INTBACK status with PEN SR (p.39, the console's, #104)", what);

		bus->scuRegs[SCU_IST_OFFSET] = 0;

		// CONTINUE: IREG0 bit 7 changed; the collection begins at V-BLANK-OUT (p.17, p.56, #104)
		bus->writeByte(IREG0, IREG0_STATUS ^ IREG0_CONTINUE);
		bus->vblankOut();
		bus->smpcTick(SETTLE_CYCLES);

		what.clear();
		if((bus->scuRegs[SCU_IST_OFFSET] & SCU_IST_SMPC) == 0) what = "IST bit 7 0";
		check("INTBACK continue interrupt (p.51)", what);

		sr = bus->readByte(SR);
		what.clear();
		if(sr != SR_PERIPHERAL_LAST) what = "SR 0x" + hex(sr) + ", expected 0x" + hex(SR_PERIPHERAL_LAST);
		check("INTBACK peripheral SR (p.66)", what);

		what.clear();
		for(size_t i = 0; i < sizeof(PAD_PORT_DATA) && what.empty(); ++i)
		{
			const uint8_t oreg = bus->readByte(OREG0 + 2 * static_cast<uint32_t>(i));
			if(oreg != PAD_PORT_DATA[i]) what = "OREG" + std::to_string(i) + " 0x" + hex(oreg) + ", expected 0x" + hex(PAD_PORT_DATA[i]);
		}
		check("INTBACK peripheral data (p.66)", what);
	}

	// 12. INTBACK break
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;
		bus->ports[0].kind = saturn::CONTROLLER_PAD;
		bus->ports[0].a = PAD_RELEASED;
		bus->ports[0].b = PAD_RELEASED;

		bus->writeByte(IREG0, IREG0_STATUS);
		bus->writeByte(IREG1, IREG1_PEN);
		bus->writeByte(IREG2, IREG2_INTBACK);
		issue(*bus, CMD_INTBACK);
		bus->smpcTick(SETTLE_CYCLES);
		bus->scuRegs[SCU_IST_OFFSET] = 0;

		// BREAK: IREG0 bit 6 = 1, bit 7 unchanged; SF falls in the console's time, with no interrupt (#104)
		bus->writeByte(IREG0, IREG0_STATUS | IREG0_BREAK);
		std::string what = timingRange(*bus, TIME_BREAK_LOW_US, TIME_BREAK_HIGH_US, CLOCK_NTSC_320_HZ);
		bus->smpcTick(SETTLE_CYCLES);
		if(what.empty() && (bus->scuRegs[SCU_IST_OFFSET] & SCU_IST_SMPC) != 0) what = "IST bit 7 set";
		else if(what.empty() && (bus->readByte(SF) & 1) != 0) what = "SF 1";
		check("INTBACK break (p.50, the console's time, #104)", what);
	}

	// 13. SYSRES
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;

		issue(*bus, CMD_SYSRES);
		uint8_t oreg31 = bus->readByte(OREG31);
		std::string what;
		if(oreg31 != CMD_SYSRES) what = "OREG31 0x" + hex(oreg31) + ", expected 0x" + hex(CMD_SYSRES);
		check("SYSRES OREG31 (p.21)", what);

		bus->smpcTick(cyclesOf(TIME_100MS, CLOCK_NTSC_320_HZ) - 1);
		what.clear();
		if(bus->smpcSystemResetDue || (bus->readByte(SF) & 1) != 1) what = "over before 100 ms";
		check("SYSRES takes its time (p.29)", what);
		bus->smpcTick(1);
		what.clear();
		if(!bus->smpcSystemResetDue) what = "no reset after 100 ms";
		check("SYSRES time (p.29)", what);

	}

	// 14. The INTBACK's peripheral phase (#104): it ends once (1) every peripheral read has been finished, (2)
	// V-BLANK-IN arrives while data is still outstanding (time over), or (3) the SH-2 asks for a break (p.50;
	// the break is case 12); it also stops when nothing is left to collect (p.53); the collection starts at
	// V-BLANK-OUT (p.17, p.56); and SF stays busy while the INTBACK goes on (p.43). The control: the native
	// before #104 fails the five.
	{
		// a pad on port 1, released, and an INTBACK with the status and the peripherals
		const auto padBus = [](std::unique_ptr<saturn::SystemBus>& bus)
		{
			bus->ports[0].kind = saturn::CONTROLLER_PAD;
			bus->ports[0].a = PAD_RELEASED;
			bus->ports[0].b = PAD_RELEASED;
		};
		const auto statusAndPeripherals = [](saturn::SystemBus& bus, uint8_t ireg1 = IREG1_PEN)
		{
			bus.writeByte(IREG0, IREG0_STATUS);
			bus.writeByte(IREG1, ireg1);
			bus.writeByte(IREG2, IREG2_INTBACK);
			issue(bus, CMD_INTBACK);
			bus.smpcTick(SETTLE_CYCLES);
		};
		const auto smpcIrq = [](saturn::SystemBus& bus) { return (bus.scuRegs[SCU_IST_OFFSET] & SCU_IST_SMPC) != 0; };

		// SF stays busy after the status when the peripherals follow
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			saturn::Sh2 master(*bus, "master");
			bus->cpuMaster = &master;
			padBus(bus);
			statusAndPeripherals(*bus);
			std::string what;
			if((bus->readByte(SF) & 1) == 0) what = "SF 0 after the status, with the peripherals to come";
			check("INTBACK SF busy after the status when PEN asks for peripherals (p.43)", what);
		}

		// the last batch ends the INTBACK: SF 0, and a later continue collects nothing
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			saturn::Sh2 master(*bus, "master");
			bus->cpuMaster = &master;
			padBus(bus);
			statusAndPeripherals(*bus);
			bus->writeByte(IREG0, IREG0_STATUS ^ IREG0_CONTINUE);
			bus->vblankOut();
			bus->smpcTick(SETTLE_CYCLES);
			std::string what;
			if(bus->readByte(SR) != SR_PERIPHERAL_LAST) what = "SR 0x" + hex(bus->readByte(SR)) + ", expected 0x" + hex(SR_PERIPHERAL_LAST);
			else if((bus->readByte(SF) & 1) != 0) what = "SF 1 after the last batch";
			if(what.empty())
			{
				bus->scuRegs[SCU_IST_OFFSET] = 0;
				bus->writeByte(IREG0, IREG0_STATUS);   // bit 7 toggled back: a continue, if the INTBACK were open
				bus->smpcTick(SETTLE_CYCLES);
				if(smpcIrq(*bus)) what = "a continue after the last batch gave an interrupt";
				else if((bus->readByte(SF) & 1) != 0) what = "SF 1 after a continue past the end";
			}
			check("INTBACK ends with its last peripheral batch (p.50, p.53)", what);
		}

		// not optimized (OPE 1), a continue before V-BLANK-OUT waits for it (p.56); OPE 0 is timed below (#104)
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			saturn::Sh2 master(*bus, "master");
			bus->cpuMaster = &master;
			padBus(bus);
			bus->vblankIn();
			statusAndPeripherals(*bus, IREG1_PEN | IREG1_OPE);
			bus->scuRegs[SCU_IST_OFFSET] = 0;
			bus->writeByte(IREG0, IREG0_STATUS ^ IREG0_CONTINUE);
			bus->smpcTick(SETTLE_CYCLES);
			std::string what;
			if(smpcIrq(*bus)) what = "the batch's interrupt before V-BLANK-OUT";
			else
			{
				bus->vblankOut();
				bus->smpcTick(SETTLE_CYCLES);
				if(!smpcIrq(*bus)) what = "no interrupt after V-BLANK-OUT";
			}
			check("INTBACK not optimized collects the peripherals from V-BLANK-OUT (p.17, p.56)", what);
		}

		// an INTBACK for the peripherals alone issued in V-BLANK, p.17's window, not optimized (p.56): no interrupt and SF busy until
		// V-BLANK-OUT, then the batch
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			saturn::Sh2 master(*bus, "master");
			bus->cpuMaster = &master;
			padBus(bus);
			bus->vblankIn();
			bus->scuRegs[SCU_IST_OFFSET] = 0;
			bus->writeByte(IREG0, 0x00);
			bus->writeByte(IREG1, IREG1_PEN | IREG1_OPE);
			bus->writeByte(IREG2, IREG2_INTBACK);
			issue(*bus, CMD_INTBACK);
			bus->smpcTick(SETTLE_CYCLES);
			std::string what;
			if(smpcIrq(*bus)) what = "an interrupt before V-BLANK-OUT";
			else if((bus->readByte(SF) & 1) == 0) what = "SF 0 before V-BLANK-OUT";
			else
			{
				bus->vblankOut();
				bus->smpcTick(SETTLE_CYCLES);
				if(!smpcIrq(*bus)) what = "no interrupt after V-BLANK-OUT";
				else if(bus->readByte(SR) != SR_PERIPHERAL_LAST) what = "SR 0x" + hex(bus->readByte(SR)) + ", expected 0x" + hex(SR_PERIPHERAL_LAST);
				else if((bus->readByte(SF) & 1) != 0) what = "SF 1 after the only batch";
			}
			check("INTBACK for peripherals alone waits for V-BLANK-OUT (p.17, p.56)", what);
		}

		// An INTBACK for the peripherals alone, timed as the console times it (#155: sdk/tests/intback_display 0.2.0
		// through SAROO, the figures and their ranges at the native's SMPC_PERIPH_* constants). The reference is the
		// console's: OPE 1 issued in the display answers 441-442 us after the command, wherever in it; issued in
		// V-BLANK, 298-307 us after V-BLANK-OUT; OPE 0 answers 931-1150 us before V-BLANK-IN, or 452-454 us after a
		// command issued later than that. A case passes if its interrupt comes within the console's range (the
		// native's line steps aside: here the bus is ticked a cycle at a time). The control: the native of #123,
		// which answered every one 2000 cycles after the command or V-BLANK-OUT, fails the five.
		// The disc read the FRT in its interrupt handler: the ranges counted from the command are the SMPC's less that
		// path, 162-164 cycles on the native (#171, system_bus.h's SMPC_PERIPH_*).
		constexpr double DISC_PATH_US = 163.0 / 26.8741;
		{
			struct Case
			{
				const char* name;
				uint8_t ireg1;
				bool inVblank;        // issued in V-BLANK (after VBLANK-IN), else in the display
				int32_t line;         // lines after the edge
				bool fromVblankOut;   // the range counts from V-BLANK-OUT, else from the command
				bool beforeVblankIn;  // the range counts back from the next V-BLANK-IN
				double lowUs, highUs;
			};
			const Case cases[] = {
				{ "OPE 1 issued at display line 16 answers 441-442 us after the command", IREG1_PEN | IREG1_OPE, false, 16, false, false, 440.6 - DISC_PATH_US, 441.8 - DISC_PATH_US },
				{ "OPE 1 issued at display line 112 answers 441-442 us after the command", IREG1_PEN | IREG1_OPE, false, 112, false, false, 440.6 - DISC_PATH_US, 441.8 - DISC_PATH_US },
				{ "OPE 1 issued in V-BLANK answers 298-307 us after V-BLANK-OUT", IREG1_PEN | IREG1_OPE, true, 16, true, false, 297.7, 307.2 },
				{ "OPE 0 issued at display line 16 answers 931-1150 us before V-BLANK-IN", IREG1_PEN, false, 16, false, true, 931.0, 1150.3 },
				{ "OPE 0 issued at display line 112 answers 931-1150 us before V-BLANK-IN", IREG1_PEN, false, 112, false, true, 931.0, 1150.3 },
				{ "OPE 0 issued 2 lines into V-BLANK answers 931-1150 us before the next V-BLANK-IN", IREG1_PEN, true, 2, false, true, 931.0, 1150.3 },
				{ "OPE 0 issued at display line 222 answers 452-454 us after the command", IREG1_PEN, false, 222, false, false, 452.5 - DISC_PATH_US, 453.7 - DISC_PATH_US },
			};
			for(const Case& c : cases)
			{
				auto bus = std::make_unique<saturn::SystemBus>();
				saturn::Sh2 master(*bus, "master");
				bus->cpuMaster = &master;
				saturn::Scheduler plan{};
				bus->connectScheduler(&plan);
				padBus(bus);
				const int64_t perLine = bus->cyclesPerLine;
				const int64_t lines = bus->linesPerFrame;
				const int64_t visible = bus->linesVisibleTv();
				const int64_t blank = lines - visible;
				const double hz = static_cast<double>(bus->clockHz());
				// The frame from V-BLANK-IN, as Machine::runFrame has it; plan.cycle is the clock
				plan.cycle = 0;
				plan.bootFrame(lines * perLine, static_cast<int32_t>(lines), static_cast<int32_t>(visible));
				bus->vblankIn();
				int64_t at = c.line * perLine;
				if(!c.inVblank)
				{
					bus->vblankOut();
					at += blank * perLine;
				}
				plan.cycle = at;
				bus->scuRegs[SCU_IST_OFFSET] = 0;
				bus->writeByte(IREG0, 0x00);
				bus->writeByte(IREG1, c.ireg1);
				bus->writeByte(IREG2, IREG2_INTBACK);
				issue(*bus, CMD_INTBACK);
				// The cycle the interrupt comes at, ticked a cycle at a time, with V-BLANK-OUT at its own
				const int64_t vblankOutAt = blank * perLine;
				const int64_t vblankInAt = lines * perLine;
				int64_t irqAt = -1;
				for(int64_t t = at; t < at + lines * perLine && irqAt < 0; t++)
				{
					if(c.inVblank && t == vblankOutAt) bus->vblankOut();
					plan.cycle = t + 1;
					smpcDue(plan, *bus);
					if(smpcIrq(*bus)) irqAt = t + 1;
				}
				std::string what;
				if(irqAt < 0) what = "no interrupt in a field";
				else
				{
					double us = 0;
					if(c.beforeVblankIn) us = static_cast<double>(vblankInAt - irqAt) * 1e6 / hz;
					else if(c.fromVblankOut) us = static_cast<double>(irqAt - vblankOutAt) * 1e6 / hz;
					else us = static_cast<double>(irqAt - at) * 1e6 / hz;
					if(us < c.lowUs || us > c.highUs)
						what = std::to_string(us) + " us, the console's " + std::to_string(c.lowUs) + "-" + std::to_string(c.highUs);
					else if(bus->readByte(SR) != SR_PERIPHERAL_LAST) what = "SR 0x" + hex(bus->readByte(SR)) + ", expected 0x" + hex(SR_PERIPHERAL_LAST);
					else if((bus->readByte(SF) & 1) != 0) what = "SF 1 after the only batch";
				}
				check((std::string("INTBACK for peripherals alone, ") + c.name + " (#155)").c_str(), what);
			}
		}

		// An optimized INTBACK around V-BLANK-IN, shot after shot on one console (#287: sdk/tests/smpc_intback_when,
		// smpc_intback_when_ope0 through SAROO, 16-12-2026, 30 shots a point): 300 us before V-BLANK-IN, no interrupt in
		// two fields, again and again; the shot after those, on V-BLANK-IN or 600 us after it, is collected without
		// optimization, answered 13701-13679 us before the next V-BLANK-IN; the one after that is optimized again (#155's
		// range). The control: the native before #287 answered the first and gave every other one the optimized point.
		{
			struct Shot
			{
				const char* name;
				double us;        // the point, from V-BLANK-IN: negative before the next one
				bool answered;
				double lowUs, highUs;   // the answer, us before the V-BLANK-IN that follows the command
			};
			constexpr double ON_VBLANK_IN_US = 139.0 / 26.8741;
			// intback_display's "line 222" goes out this far before V-BLANK-IN (its lines are cut to 53 ticks), and the
			// console answered it 452.5-453.7 us after the command with the disc's path (#155): past V-BLANK-IN.
			constexpr double LINE_222_US = -220.0;
			constexpr double LINE_222_US_TO_IRQ = -LINE_222_US - (453.1 - DISC_PATH_US);
			const Shot shots[] = {
				{ "300 us before V-BLANK-IN", -300.0, false, 0, 0 },
				{ "300 us before V-BLANK-IN, after a time over", -300.0, false, 0, 0 },
				{ "on V-BLANK-IN after a time over", ON_VBLANK_IN_US, true, 13679.0, 13701.5 },
				{ "on V-BLANK-IN after an answered one", ON_VBLANK_IN_US, true, 931.0, 1150.3 },
				{ "220 us before V-BLANK-IN, intback_display's line 222", LINE_222_US, true, LINE_222_US_TO_IRQ - 0.7, LINE_222_US_TO_IRQ + 0.7 },
				{ "300 us before V-BLANK-IN again", -300.0, false, 0, 0 },
				{ "600 us after V-BLANK-IN after a time over", 600.0, true, 13679.0, 13701.5 },
				{ "600 us after V-BLANK-IN after an answered one", 600.0, true, 931.0, 1150.3 },
			};
			auto bus = std::make_unique<saturn::SystemBus>();
			saturn::Sh2 master(*bus, "master");
			bus->cpuMaster = &master;
			saturn::Scheduler plan{};
			bus->connectScheduler(&plan);
			padBus(bus);
			const int64_t perLine = bus->cyclesPerLine;
			const int64_t lines = bus->linesPerFrame;
			const int64_t visible = bus->linesVisibleTv();
			const int64_t frame = lines * perLine;
			const int64_t vblankOutAt = (lines - visible) * perLine;
			const double hz = static_cast<double>(bus->clockHz());
			int64_t start = 0, t = 0;
			// The next field, from V-BLANK-IN, as Machine::runFrame has it
			auto field = [&](int64_t from)
			{
				start = t = from;
				plan.cycle = from;
				plan.bootFrame(frame, static_cast<int32_t>(lines), static_cast<int32_t>(visible));
				bus->vblankIn();
			};
			auto tick = [&]()
			{
				t++;
				if(t == start + frame) { field(t); return; }
				if(t == start + vblankOutAt) bus->vblankOut();
				plan.cycle = t;
				smpcDue(plan, *bus);
			};
			field(0);
			for(const Shot& s : shots)
			{
				const int64_t point = static_cast<int64_t>(std::llround(s.us * hz / 1e6));
				const int64_t at = start + (point < 0 ? frame + point : point);
				while(t < at) tick();
				const int64_t deadline = start + frame;
				bus->scuRegs[SCU_IST_OFFSET] = 0;
				bus->writeByte(IREG0, 0x00);
				bus->writeByte(IREG1, IREG1_PEN);
				bus->writeByte(IREG2, IREG2_INTBACK);
				issue(*bus, CMD_INTBACK);
				int64_t irqAt = -1;
				while(t < at + 2 * frame && irqAt < 0)
				{
					tick();
					if(smpcIrq(*bus)) irqAt = t;
				}
				std::string what;
				if(!s.answered)
				{
					if(irqAt >= 0) what = "an interrupt " + std::to_string(static_cast<double>(irqAt - at) * 1e6 / hz) + " us after the command";
					else if((bus->readByte(SF) & 1) != 0) what = "SF 1 two fields later";
				}
				else if(irqAt < 0) what = "no interrupt in two fields";
				else
				{
					const double us = static_cast<double>(deadline - irqAt) * 1e6 / hz;
					if(us < s.lowUs || us > s.highUs)
						what = std::to_string(us) + " us before V-BLANK-IN, the console's " + std::to_string(s.lowUs) + "-" + std::to_string(s.highUs);
					else if(bus->readByte(SR) != SR_PERIPHERAL_LAST) what = "SR 0x" + hex(bus->readByte(SR)) + ", expected 0x" + hex(SR_PERIPHERAL_LAST);
				}
				check((std::string("INTBACK for peripherals alone, OPE 0, ") + s.name + " (#287)").c_str(), what);
				const int64_t next = start + frame;   // each shot in a field of its own
				while(t < next) tick();
			}
		}

		// The INTBACK's status at the points sdk/tests/smpc_intback_when shot it on the console (#270): 300 us before
		// V-BLANK-IN and 600 us after it, and on V-BLANK-IN, where the disc's COMREG lands 139-220 cycles after it on the
		// native. Its interrupt within the console's figures, less the disc's own path, a cycle at a time with the
		// SMPC's end dispatched as the machine does (#171). The control: the native before #270, 270 us wherever the
		// command lands, fails all four.
		{
			constexpr uint8_t IREG1_WHEN = 0x5A;   // the disc's: both ports 255-byte, PEN, OPE (Janus's parameters)
			struct Point { const char* name; int64_t fromVblankIn; bool beforeNext; double lowUs, highUs; };
			const double hz = CONSOLE_HZ;
			const Point points[] = {
				{ "300 us before V-BLANK-IN", static_cast<int64_t>(std::ceil(WHEN_BEFORE_US * hz / 1e6)), true, TIME_INTBACK_STATUS_LOW_US, TIME_INTBACK_STATUS_HIGH_US },
				{ "600 us after V-BLANK-IN", static_cast<int64_t>(std::ceil(WHEN_AFTER_US * hz / 1e6)), false, TIME_INTBACK_STATUS_LOW_US, TIME_INTBACK_STATUS_HIGH_US },
				{ "on V-BLANK-IN, 139 cycles after it", WHEN_AT_VBLANK_IN_CYCLES[0], false, TIME_INTBACK_AT_VBLANK_IN_LOW_US, TIME_INTBACK_AT_VBLANK_IN_HIGH_US },
				{ "on V-BLANK-IN, 220 cycles after it", WHEN_AT_VBLANK_IN_CYCLES[1], false, TIME_INTBACK_AT_VBLANK_IN_LOW_US, TIME_INTBACK_AT_VBLANK_IN_HIGH_US },
			};
			for(const Point& p : points)
			{
				auto bus = std::make_unique<saturn::SystemBus>();
				saturn::Sh2 master(*bus, "master");
				bus->cpuMaster = &master;
				saturn::Scheduler plan{};
				bus->connectScheduler(&plan);
				padBus(bus);
				const int64_t lines = bus->linesPerFrame;
				const int64_t frame = lines * bus->cyclesPerLine;
				// The frame from V-BLANK-IN, as Machine::runFrame has it
				plan.cycle = 0;
				plan.bootFrame(frame, static_cast<int32_t>(lines), static_cast<int32_t>(bus->linesVisibleTv()));
				bus->vblankIn();
				const int64_t at = p.beforeNext ? frame - p.fromVblankIn : p.fromVblankIn;
				plan.cycle = at;
				bus->scuRegs[SCU_IST_OFFSET] = 0;
				bus->writeByte(IREG0, IREG0_STATUS);
				bus->writeByte(IREG1, IREG1_WHEN);
				bus->writeByte(IREG2, IREG2_INTBACK);
				issue(*bus, CMD_INTBACK);
				int64_t irqAt = -1;
				for(int64_t t = at; t < at + SETTLE_CYCLES && irqAt < 0; t++)
				{
					plan.cycle = t + 1;
					smpcDue(plan, *bus);
					if(smpcIrq(*bus)) irqAt = t + 1;
				}
				std::string what;
				if(irqAt < 0) what = "no status interrupt";
				else
				{
					const double us = static_cast<double>(irqAt - at) * 1e6 / static_cast<double>(bus->clockHz());
					if(us < p.lowUs || us > p.highUs)
						what = std::to_string(us) + " us, the console's " + std::to_string(p.lowUs) + "-" + std::to_string(p.highUs);
				}
				check((std::string("INTBACK's status issued ") + p.name + " (#270)").c_str(), what);
			}
		}

		// The INTBACK with the status, OPE 0, continued at the points the console ran it (#104: intback_session 0.1.0
		// through SAROO): the batch at the optimized point, 931-1150 us before the next V-BLANK-IN (#155's range; the
		// console's continues gave VCNT 207, 206 and 206), not at V-BLANK-OUT. The control: the native of #155's WIP,
		// which gave a continue its batch at V-BLANK-OUT or 2000 cycles after it, fails the three.
		{
			struct Case
			{
				const char* name;
				bool inVblank;          // the INTBACK issued in V-BLANK, else in the display
				int32_t line;           // lines after the edge
				int32_t continueLine;   // the continue at this display line, or -1: 2 lines after the status
			};
			const Case cases[] = {
				{ "continued in V-BLANK", true, 16, -1 },
				{ "continued at display line 109", true, 16, 109 },
				{ "issued at display line 16 and continued", false, 16, -1 },
			};
			for(const Case& c : cases)
			{
				auto bus = std::make_unique<saturn::SystemBus>();
				saturn::Sh2 master(*bus, "master");
				bus->cpuMaster = &master;
				saturn::Scheduler plan{};
				bus->connectScheduler(&plan);
				padBus(bus);
				const int64_t perLine = bus->cyclesPerLine;
				const int64_t lines = bus->linesPerFrame;
				const int64_t visible = bus->linesVisibleTv();
				const int64_t blank = lines - visible;
				const double hz = static_cast<double>(bus->clockHz());
				const int64_t vblankOutAt = blank * perLine;
				const int64_t vblankInAt = lines * perLine;
				plan.cycle = 0;
				plan.bootFrame(lines * perLine, static_cast<int32_t>(lines), static_cast<int32_t>(visible));
				bus->vblankIn();
				int64_t t = c.line * perLine;
				bool outDone = false;
				if(!c.inVblank)
				{
					bus->vblankOut();
					outDone = true;
					t += vblankOutAt;
				}
				plan.cycle = t;
				bus->scuRegs[SCU_IST_OFFSET] = 0;
				bus->writeByte(IREG0, IREG0_STATUS);
				bus->writeByte(IREG1, IREG1_PEN);
				bus->writeByte(IREG2, IREG2_INTBACK);
				issue(*bus, CMD_INTBACK);
				// a cycle at a time, V-BLANK-OUT at its own, until the cycle given or an interrupt
				const auto tickTo = [&](int64_t end, bool untilIrq)
				{
					for(; t < end; t++)
					{
						if(t == vblankOutAt && !outDone) { bus->vblankOut(); outDone = true; }
						plan.cycle = t + 1;
						smpcDue(plan, *bus);
						if(untilIrq && smpcIrq(*bus)) { t++; return true; }
					}
					return false;
				};
				std::string what;
				if(!tickTo(vblankInAt, true)) what = "no status interrupt";
				else
				{
					const int64_t continueAt = (c.continueLine < 0) ? t + 2 * perLine : vblankOutAt + c.continueLine * perLine;
					(void)tickTo(continueAt, false);
					bus->scuRegs[SCU_IST_OFFSET] = 0;
					bus->writeByte(IREG0, IREG0_STATUS ^ IREG0_CONTINUE);
					if(!tickTo(vblankInAt, true)) what = "no batch before V-BLANK-IN";
					else
					{
						const double us = static_cast<double>(vblankInAt - t) * 1e6 / hz;
						if(us < OPTIMIZED_LOW_US || us > OPTIMIZED_HIGH_US)
							what = std::to_string(us) + " us before V-BLANK-IN, the console's " + std::to_string(OPTIMIZED_LOW_US) + "-" + std::to_string(OPTIMIZED_HIGH_US);
						else if(bus->readByte(SR) != SR_PERIPHERAL_LAST) what = "SR 0x" + hex(bus->readByte(SR)) + ", expected 0x" + hex(SR_PERIPHERAL_LAST);
					}
				}
				check((std::string("INTBACK with the status, OPE 0, ") + c.name + ": the batch at the optimized point (p.55-56, #104)").c_str(), what);
			}
		}

		// IREG0 written again with the INTBACK's own 01H, bit 7 not reversed: not a continue (p.50); on the console no
		// batch came and the INTBACK ended at V-BLANK-IN (#104, intback_session's "same"). The control: the native of
		// #155's WIP took the first write of any value as a continue.
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			saturn::Sh2 master(*bus, "master");
			bus->cpuMaster = &master;
			padBus(bus);
			bus->vblankIn();
			statusAndPeripherals(*bus);
			bus->scuRegs[SCU_IST_OFFSET] = 0;
			bus->writeByte(IREG0, IREG0_STATUS);
			bus->smpcTick(SETTLE_CYCLES);
			bus->vblankOut();
			bus->smpcTick(SETTLE_CYCLES);
			std::string what;
			if(smpcIrq(*bus)) what = "a batch for an IREG0 write that doesn't reverse bit 7";
			else if((bus->readByte(SF) & 1) == 0) what = "SF 0 before V-BLANK-IN";
			else
			{
				bus->vblankIn();
				if((bus->readByte(SF) & 1) != 0) what = "SF 1 after V-BLANK-IN";
			}
			check("INTBACK continue is a reversal of IREG0 bit 7; without one, time over at V-BLANK-IN (p.50, #104)", what);
		}

		// time over: the collection began at V-BLANK-OUT and V-BLANK-IN came with no continue
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			saturn::Sh2 master(*bus, "master");
			bus->cpuMaster = &master;
			padBus(bus);
			statusAndPeripherals(*bus);
			bus->vblankOut();
			bus->smpcTick(SETTLE_CYCLES);
			bus->vblankIn();
			std::string what;
			if((bus->readByte(SF) & 1) != 0) what = "SF 1 after V-BLANK-IN";
			else
			{
				bus->scuRegs[SCU_IST_OFFSET] = 0;
				bus->writeByte(IREG0, IREG0_STATUS ^ IREG0_CONTINUE);
				bus->smpcTick(SETTLE_CYCLES);
				if(smpcIrq(*bus)) what = "a continue after the time over gave an interrupt";
			}
			check("INTBACK ends at V-BLANK-IN, time over (p.50)", what);
		}
	}

	// 15. SYSRES on the whole console (p.29, #101): the machine, on a boot ROM that only idles
	{
		using namespace saturn::machine;
		build();
		const std::vector<uint8_t> rom = idleRom();
		applyBios("smpc commands test", rom.data(), rom.size());
		// The harness's hooks, attached once after the boot ROM as chevoz_headless attaches --scsp-keys and
		// --scu-dsp-trace (#251).
		std::vector<HookCall> keys, steps;
		bus.scspEngine->keyHook = [&keys](const saturn::ScspEngine& from, int slot, bool on)
			{ keys.push_back({ &from, static_cast<uint32_t>(slot), on ? 1u : 0u }); };
		bus.scuDsp->stepHook = [&steps](const saturn::ScuDspEngine& from, uint32_t pc, uint32_t word)
			{ steps.push_back({ &from, pc, word }); };

		for(int i = 0; i < SETTIME_BYTES; ++i) bus.writeByte(IREG0 + 2 * i, SETTIME_DATA[i]);
		issue(bus, CMD_SETTIME);
		bus.smpcTick(SETTLE_CYCLES);
		for(int i = 0; i < SMEM_BYTES; ++i) bus.writeByte(IREG0 + 2 * i, SMEM_DATA[i]);
		issue(bus, CMD_SETSMEM);
		bus.smpcTick(SETTLE_CYCLES);
		for(uint8_t code : { CMD_SSHON, CMD_SNDON, CMD_RESENAB })
		{
			issue(bus, code);
			bus.smpcTick(SETTLE_CYCLES);
		}
		runFrame();
		leaveMarks(bus);
		bus.smpcDotsel = 1;   // as a CKCHG352 left it
		cpu->r[1] = MARK;
		uint64_t drained = drainSamples(*bus.scspEngine);   // what --audio has written by now (#251)

		issue(bus, CMD_SYSRES);
		for(int f = 0; f < FRAMES_BEFORE_SYSRES; f++) runFrame();
		std::string what;
		if(bus.wramHigh[0] != (MARK >> 8) || !bus.smpcSlaveOn) what = "the console was reset before 100 ms";
		check("SYSRES leaves the console running through its time (p.29)", what);

		int frames = 0;
		while(frames < FRAMES_AFTER_SYSRES && bus.wramHigh[0] != 0) { runFrame(); frames++; }
		what.clear();
		if(word(&bus.wramHigh[0]) != 0) what = "work RAM H kept";
		else if(word(&bus.wramLow[0]) != 0) what = "work RAM L kept";
		else if(word(&bus.soundRam[0]) != 0) what = "sound RAM kept";
		else what = lsiAtPowerOn(bus);
		check("SYSRES retains no memory and initializes the LSIs (p.29)", what);

		what.clear();
		if(bus.smpcSlaveOn) what = "slave on";
		else if(bus.smpcSoundOn) what = "sound CPU on";
		else if(bus.smpcDotsel != 0) what = "352 mode";
		else if(bus.smpcResetHab) what = "reset enabled";
		else if((bus.readByte(SF) & 1) != 0) what = "SF 1";
		else if(bus.smpcPending) what = "a command pending";
		check("SYSRES leaves the SMPC's signals as at power on (p.2, Table 1.1)", what);

		what.clear();
		if(cpu->pc != ROM_CODE_AT) what = "master PC " + std::to_string(cpu->pc);
		else if(static_cast<uint32_t>(cpu->r[15]) != ROM_SP) what = "master SP not the vector's";
		else if(cpu->r[1] != 0) what = "master R1 kept";
		else if(cpuSlave->pc != ROM_CODE_AT) what = "slave PC " + std::to_string(cpuSlave->pc);
		else if(bus.cpuMaster != cpu.get() || bus.cpuSlave != cpuSlave.get()) what = "the bus holds other CPUs";
		check("SYSRES runs the power-on vector (p.29)", what);

		what.clear();
		if(bus.backupRam[1] != static_cast<uint8_t>(MARK)) what = "backup RAM lost";
		else if(bus.bootRom[ROM_CODE_AT] != (BRA_SELF >> 8)) what = "boot ROM lost";
		check("SYSRES keeps the backup RAM (p.29)", what);

		what.clear();
		for(int i = 0; i < SMEM_BYTES && what.empty(); ++i)
			if(bus.smpcSmem[i] != SMEM_DATA[i]) what = "SMEM lost";
		if(what.empty() && bus.rtcDate().year != SETTIME_YEAR) what = "clock back at " + std::to_string(bus.rtcDate().year);
		check("SYSRES keeps SMEM and the clock: no cold reset (p.44)", what);

		// SYSRES's result parameter is OREG31 = 0DH (p.29), and a type A command's flow ends waiting for the exception
		// (Table 2.4, p.13; Figure 2.1, p.14): the boot ROM the reset starts is what reads it. The SMPC gives the reset
		// (Figure 1.1, p.2), so its OREG31 goes over. The control: the native before #232 read 0 here.
		what.clear();
		if(bus.readByte(OREG31) != CMD_SYSRES)
			what = "OREG31 0x" + hex(bus.readByte(OREG31)) + ", expected 0x" + hex(CMD_SYSRES);
		check("SYSRES leaves its code in OREG31 for the boot ROM it starts (p.29, #232)", what);

		runFrame();
		what.clear();
		if(cpu->halted || cpu->pc < ROM_CODE_AT || cpu->pc > ROM_CODE_AT + 4) what = "master not in the boot ROM";
		check("SYSRES: the console runs its boot ROM after it (p.29)", what);

		// The SYSRES built the bus anew, its SCSP and SCU DSP engines with it: the hooks went over to the new ones and
		// are given them (#251). The control: without the machine carrying them over, neither is called.
		keys.clear();
		steps.clear();
		bus.writeWord(SCSP_SLOT0_AT, SCSP_KEY_ON_EXECUTE);
		bus.writeLong(SCU_PPAF_AT, 1u << saturn::PCP_LE);   // the program counter loaded with P = 0
		bus.writeLong(SCU_PPD_AT, DSP_WORD_END);
		bus.writeLong(SCU_PPAF_AT, (1u << saturn::PCP_EX) | (1u << saturn::PCP_LE));   // run from 0
		runFrame();   // the DSP's command takes its two cycles (#224)
		what.clear();
		if(keys.size() != 1 || keys[0].first != 0 || keys[0].second != 1)
			what = std::to_string(keys.size()) + " key calls, expected slot 0's key on";
		else if(keys[0].engine != bus.scspEngine) what = "the key hook was given another SCSP engine";
		else if(steps.size() != 1 || steps[0].first != 0 || steps[0].second != DSP_WORD_END)
			what = std::to_string(steps.size()) + " DSP steps, expected END at 0";
		else if(steps[0].engine != bus.scuDsp) what = "the step hook was given another SCU DSP";
		check("SYSRES keeps the harness's SCSP and SCU DSP hooks, on the new engines (#251)", what);
		// The key lines' sample is --audio's index of the next sample (#61): the new engine counts on from what was
		// drained before the reset, not from 0 (#251). The control: from 0, it falls short by what was drained.
		check("SYSRES: the SCSP's sample count goes on from what --audio has (#251)", countGoesOn(*bus.scspEngine, drained));

		// The clock change on the machine: the VDP1's own state goes too (p.30, #102)
		vdp1->localX = VDP1_LOCAL_MARK;
		drained += drainSamples(*bus.scspEngine);
		issue(bus, CMD_CKCHG352);
		for(int f = 0; f < FRAMES_BEFORE_SYSRES + FRAMES_AFTER_SYSRES; f++) runFrame();
		what.clear();
		if(vdp1->localX != 0) what = "VDP1 local coordinate kept";
		else if(bus.vdp2 != vdp2) what = "the bus holds another VDP2";
		check("CKCHG352 puts the VDP1 and VDP2 at power on (p.30)", what);

		// The clock change replaces the SCSP's engine (SystemBus::_clockChangeReset) and carries its hooks over; they
		// are given the new engine, not the one they were attached to (#251).
		keys.clear();
		bus.writeWord(SCSP_SLOT0_AT, SCSP_KEY_ON_EXECUTE);
		what.clear();
		if(keys.size() != 1 || keys[0].first != 0 || keys[0].second != 1)
			what = std::to_string(keys.size()) + " key calls, expected slot 0's key on";
		else if(keys[0].engine != bus.scspEngine) what = "the key hook was given another SCSP engine";
		check("CKCHG352 keeps the SCSP's hooks, on its new engine (#251)", what);
		check("CKCHG352: the SCSP's sample count goes on from what --audio has (#251)", countGoesOn(*bus.scspEngine, drained));
		powerOff();
	}

	// 16. The clock change's reset (p.30-31, #102), 352 and 320
	for(uint8_t code : { CMD_CKCHG352, CMD_CKCHG320 })
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;
		bus->smpcDotsel = (code == CMD_CKCHG352) ? 0 : 1;
		const std::string name = (code == CMD_CKCHG352) ? "CKCHG352 (p.30): " : "CKCHG320 (p.31): ";

		leaveMarks(*bus);
		bus->writeWord(VDP1_PTMR_AT, VDP1_PTMR_AUTO);
		const uint32_t hz = bus->clockHz();
		issue(*bus, code);
		// CKCHG352's time is the console's (#169); CKCHG320's isn't measured: p.31's 100 ms
		const int64_t before = (code == CMD_CKCHG352) ? CKCHG352_NMI_LOW - 1 : cyclesOf(TIME_100MS, hz) - 1;
		bus->smpcTick(before);
		std::string what = lsiMarked(*bus);
		if(what.empty() && master.nmiPending) what = "NMI before the command's end";
		check((name + "nothing reset and no NMI before its time").c_str(), what);

		bus->smpcTick((code == CMD_CKCHG352) ? CKCHG352_NMI_HIGH - before : 1);
		what.clear();
		if(!master.nmiPending) what = "nmiPending false";
		else if((bus->readByte(SF) & 1) != 0) what = "SF 1";
		check((name + "the master's NMI when it ends").c_str(), what);
		check((name + "VDP1, VDP2, SCU and SCSP at power on, the VRAMs kept (#153)").c_str(), lsiAtPowerOn(*bus, true));
		// The one write-only register of the VDP1 with a value after a reset (ST-013-R3, 4.3); the others are
		// undefined (section 4), so nothing is asked of them.
		check((name + "VDP1 PTMR back to 00B").c_str(), word(&bus->vdp1Regs[VDP1_PTMR_AT & 0x1F]) == 0 ? "" : "PTMR kept");

		what.clear();
		if(word(&bus->wramHigh[0]) != MARK || word(&bus->wramLow[0]) != MARK) what = "work RAM lost";
		else if(bus->backupRam[1] != static_cast<uint8_t>(MARK)) what = "backup RAM lost";
		check((name + "work RAM retained").c_str(), what);
	}

	// 17. CDOFF holds the CD block and drops its buffer; CDON releases it from reset (p.27-28, #103)
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		saturn::Sh2 master(*bus, "master");
		bus->cpuMaster = &master;
		saturn::CdReader reader;
		const std::vector<uint8_t> image(DISC_SECTORS * DISC_SECTOR_BYTES, 0);
		std::string what;
		if(!reader.loadImage(image.data(), image.size(), "blank.iso") || !bus->mountDisc(&reader)) what = "no disc mounted";
		check("a blank disc for the CD block", what);

		if(what.empty())
		{
			bus->cd->data[0] = BUFFER_MARK;
			bus->cd->part[0].push_back(0);
			issue(*bus, CMD_CDOFF);
			bus->smpcTick(SETTLE_CYCLES);
			what.clear();
			if(bus->cd) what = "the block's buffer is still there";
			check("CDOFF doesn't retain the CD buffer (p.28)", what);

			// Held: a command written is lost and nothing runs; CR1-CR4 and HIRQ read FFFF (the console, cd_onoff 0.1.0)
			for(int i = 0; i < 4; i++) bus->writeWord(CD_CR1_AT + CD_CR_STEP * i, CD_GET_STATUS);
			bus->cdTick(SECOND_OF_SECTORS);
			bus->cdPeriodic();
			what.clear();
			if(bus->readWord(CD_HIRQ_AT) != CD_HELD_READ) what = "HIRQ " + hex(bus->readWord(CD_HIRQ_AT) >> 8) + hex(bus->readWord(CD_HIRQ_AT) & 0xFF);
			else if(bus->cdCmdPending >= 0) what = "a command pending";
			for(int i = 0; i < 4 && what.empty(); i++)
				if(bus->readWord(CD_CR1_AT + CD_CR_STEP * i) != CD_HELD_READ) what = "CR" + std::to_string(i + 1) + " not FFFF";
			check("CDOFF holds the CD block (p.28; the console: FFFF)", what);

			// CDON: CR1-CR4 and HIRQ read 0 until the block is up, then the signature with HIRQ 0BE1 (the console,
			// cd_onoff 0.1.0: 24 fields after its first look, which follows CDON by a field or two)
			issue(*bus, CMD_CDON);
			bus->smpcTick(SETTLE_CYCLES);
			what.clear();
			for(int f = 0; f < CD_BOOT_FIELDS_MIN && what.empty(); f++)
			{
				if(bus->readWord(CD_HIRQ_AT) != 0) what = "HIRQ at field " + std::to_string(f);
				for(int i = 0; i < 4 && what.empty(); i++)
					if(bus->readWord(CD_CR1_AT + CD_CR_STEP * i) != 0) what = "CR" + std::to_string(i + 1) + " at field " + std::to_string(f);
				bus->cdPeriodic();
			}
			check("CDON: the block reads 0 while it comes up (the console)", what);
			int up = CD_BOOT_FIELDS_MIN;
			while(!signature(*bus).empty() && up < CD_BOOT_FIELDS_MAX) { bus->cdPeriodic(); up++; }
			what = signature(*bus);
			if(what.empty() && bus->readWord(CD_HIRQ_AT) != CD_BOOT_HIRQ) what = "HIRQ " + hex(bus->readWord(CD_HIRQ_AT) >> 8) + hex(bus->readWord(CD_HIRQ_AT) & 0xFF);
			if(what.empty() && !bus->cd) what = "no block state";
			if(what.empty() && (bus->cd->data[0] != 0 || !bus->cd->part[0].empty())) what = "buffer kept";
			if(what.empty() && bus->cd->pos.status != saturn::SystemBus::CD_ST_BUSY) what = "drive ready at once";
			check("CDON releases the block from its reset state (p.27)", what);

			// A CDON with the block on changes nothing
			bus->cd->data[0] = BUFFER_MARK;
			issue(*bus, CMD_CDON);
			bus->smpcTick(SETTLE_CYCLES);
			what.clear();
			if(!bus->cd || bus->cd->data[0] != BUFFER_MARK) what = "the block was reset";
			check("CDON with the CD on (p.27)", what);
		}
	}

	// 18. --audio's WAV across a SYSRES and a CKCHG352 (#256): the SCSP samples at 44.1 kHz (ST-077-R2 p.9, section
	// 2.1) whatever the SH-2's clock, so the WAV holds 44.1 samples for every millisecond the console ran. The time is
	// the RTC's (SystemBus::rtcTick), which counts the same cycles at their nominal rate and goes over both resets
	// (p.29: SYSRES keeps the clock). Drained after every frame, as chevoz_headless's --audio does. The control:
	// before #256 the engine the reset deleted took the samples it had made since the last drain with it, up to a
	// frame's worth: SYSRES's 100 ms end ~0.99 of a field after the drain (p.29), ~730 samples short.
	{
		using namespace saturn::machine;
		build();
		const std::vector<uint8_t> rom = idleRom();
		applyBios("smpc commands test", rom.data(), rom.size());
		// Per reset: the 68000's clock count and the sample in progress start again with the new bus (machine.cpp,
		// systemReset; SystemBus::_clockChangeReset), and the segment the SYSRES ends in has its time but not its
		// samples, which stop at the next sample's end (cyclesToNextSample): at most a sample each.
		constexpr double SAMPLES_PER_MS = 44.1;
		constexpr double SAMPLE_SLACK = 2.0;
		constexpr int FRAMES_ACROSS = FRAMES_BEFORE_SYSRES + FRAMES_AFTER_SYSRES;
		for(uint8_t code : { CMD_SYSRES, CMD_CKCHG352 })
		{
			const char* name = (code == CMD_SYSRES) ? "SYSRES" : "CKCHG352";
			runFrame();
			drainSamples(*bus.scspEngine);
			const uint64_t before = bus.scspEngine->pushed;   // the WAV's length by now: nothing is left in the ring
			const int64_t ms0 = bus.rtcMs;
			const double rem0 = bus.rtcRemainderMs;
			uint64_t wav = 0;
			issue(bus, code);
			for(int f = 0; f < FRAMES_ACROSS; f++)
			{
				runFrame();
				wav += drainSamples(*bus.scspEngine);
			}
			const double ms = static_cast<double>(bus.rtcMs - ms0) + (bus.rtcRemainderMs - rem0);
			const double expected = ms * SAMPLES_PER_MS;
			std::string what;
			if(bus.smpcPending || (bus.readByte(SF) & 1) != 0) what = "the command not over";
			else if(std::fabs(static_cast<double>(wav) - expected) > SAMPLE_SLACK)
				what = std::to_string(wav) + " samples in the WAV over " + std::to_string(ms) + " ms, expected " + std::to_string(expected);
			check((std::string("--audio: the WAV holds every sample made across a ") + name + " (p.9, #256)").c_str(), what);
			// The key lines' sample is the WAV's index of the next sample (#61, #251)
			check((std::string("--audio: the SCSP's sample count is the WAV's after a ") + name + " (#256)").c_str(), countGoesOn(*bus.scspEngine, before + wav));
		}
		powerOff();
	}

	// 19. A command's end at its own cycle, with the scheduler running (#171): the machine on a boot ROM whose master
	// counts in a loop, each command issued by it at five points of a field, its end seen where the master first reads
	// SF ready. The time is the command's page's (p.23, p.44), or the console's for the INTBACK's status (#104); the
	// end is right if the master sees it no later than two of its steps after the time, the instruction that crosses
	// the end and the one that reads it. The control: the native before #171, which counted the time by CPU segment
	// from the segment's start and ended it at the end of the segment it ran out in, up to a line early or late.
	{
		using namespace saturn::machine;
		struct Cmd { const char* name; uint8_t code; bool status; double lowUs, highUs; };
		const Cmd ends[] = {
			{ "RESENAB", CMD_RESENAB, false, TIME_30US, TIME_30US },
			{ "SETSMEM", CMD_SETSMEM, false, TIME_40US, TIME_40US },
			{ "INTBACK's status", CMD_INTBACK, true, TIME_INTBACK_STATUS_LOW_US, TIME_INTBACK_STATUS_HIGH_US },
		};
		constexpr int POINTS = 5;
		constexpr int64_t POINT_STEP = 61001;   // cycles between the points, a prime: they fall at unlike places of a line
		constexpr int FRAMES_TO_SETTLE = 2;
		for(const Cmd& cmd : ends)
		{
			std::string what;
			for(int point = 0; point < POINTS && what.empty(); point++)
			{
				build();
				const std::vector<uint8_t> rom = countingRom();
				applyBios("smpc commands test", rom.data(), rom.size());
				for(int f = 0; f < FRAMES_TO_SETTLE; f++) runFrame();
				EndProbe probe;
				probe.code = cmd.code;
				probe.status = cmd.status;
				probe.issueAfter = plan.cycle + (point + 1) * POINT_STEP;
				frameHooks = &probe;
				for(int f = 0; f < FRAMES_TO_SETTLE && probe.readyAt < 0; f++) runFrame();
				frameHooks = nullptr;
				const double hz = static_cast<double>(bus.clockHz());
				const int64_t low = static_cast<int64_t>(std::ceil(cmd.lowUs * hz / 1e6));
				const int64_t high = static_cast<int64_t>(std::ceil(cmd.highUs * hz / 1e6));
				const int64_t took = probe.readyAt - probe.issuedAt;
				if(probe.issuedAt < 0) what = "not issued";
				else if(probe.readyAt < 0) what = "SF busy two fields after the command";
				else if(took < low || took > high + 2 * probe.longestStep)
					what = "issued at cycle " + std::to_string(probe.issuedAt - plan.frameStart) + " of its field: SF ready after " +
						std::to_string(took) + " cycles, the time " + std::to_string(low) + "-" + std::to_string(high) +
						" and the master's steps up to " + std::to_string(probe.longestStep);
			}
			check((std::string(cmd.name) + "'s end at its own cycle with the scheduler running (#171)").c_str(), what);
		}
	}

	std::printf("%d checks, %d failed, %d open\n", checks, failed, open);
	return failed ? 1 : 0;
}
