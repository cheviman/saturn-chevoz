/**
 *    Name:         commands.cpp
 *    Description:  The SMPC's command set (ST-169-R1): each command's code in OREG31, its minimum time, its
 *                  state effects (slave, sound, CD, clock, NMI, reset), and the INTBACK status and peripheral
 *                  batches (#276), and when the INTBACK's peripheral phase begins and ends (#281). The expected bytes and times are written from ST-169-R1's tables and pages,
 *                  not from what the emulator does. What the manual gives and the native doesn't do yet is
 *                  printed OPEN with its issue (#278-#280) and is not a failure.
 *    Version:      0.1.1
 *    Created:      28-11-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "sh2/sh2.h"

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
	constexpr int64_t TIME_INTBACK_STATUS = 300;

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
	constexpr uint8_t IREG2_INTBACK = 0xF0;

	// The SR (p.39 for the status, figure 3.13 on p.66 for peripheral data): status 0 1 PDE RESB; peripheral data
	// 1 PDL NPE RESB P2MD P1MD. Nothing pressed on the reset button and both ports in 15-byte mode.
	constexpr uint8_t SR_STATUS = 0x40;            // the status, no peripheral data left
	constexpr uint8_t SR_STATUS_PDE = 0x60;        // the status, peripheral data left (PDE, bit 5)
	constexpr uint8_t SR_PERIPHERAL_LAST = 0xC0;   // bit 7, PDL (first batch), NPE 0 (nothing left)

	// SETTIME's IREG0-6 in BCD (p.46), 28-11-2026 19:30:45, a Saturday: year 20 26, day of the week 6 (Saturday)
	// with month BH (November), day, hour, minute, second; the status gives them back in OREG1-7 (p.39)
	constexpr int SETTIME_BYTES = 7;
	constexpr uint8_t SETTIME_DATA[SETTIME_BYTES] = { 0x20, 0x26, 0x6B, 0x28, 0x19, 0x30, 0x45 };
	// SETSMEM's IREG0-3 (p.44), any four bytes; the status gives them back in OREG12-15 (p.41)
	constexpr int SMEM_BYTES = 4;
	constexpr uint8_t SMEM_DATA[SMEM_BYTES] = { 0x12, 0x34, 0x56, 0x78 };
	constexpr int OREG_SMEM1 = 12;

	// Longer than the longest command, 100 ms at the fastest clock (p.29-31; Table 1.1, p.3): a command is over
	constexpr int64_t SETTLE_CYCLES = 3000000;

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

	// Check command timing: SF must be 1 for N-1 cycles, 0 at N (ST-169-R1 command pages)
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
		{"NMIREQ", CMD_NMIREQ, TIME_30US, 32},
		{"RESENAB", CMD_RESENAB, TIME_30US, 33},
		{"RESDISA", CMD_RESDISA, TIME_30US, 34},
		{"SETSMEM", CMD_SETSMEM, TIME_40US, 44},
		{"SETTIME", CMD_SETTIME, TIME_70US, 46},
		{"CKCHG352", CMD_CKCHG352, TIME_100MS, 30},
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

		// Timing (ST-169-R1 command page)
		what = timing(*bus, cmd.us, CLOCK_NTSC_320_HZ);
		snprintf(name, sizeof(name), "%s time (p.%d)", cmd.name, cmd.page);
		check(name, what);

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
		else if(!master.nmiPending) what = "nmiPending false";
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
		std::string what = timing(*bus, TIME_100MS, CLOCK_NTSC_320_HZ);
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
		what = timing(*bus, TIME_INTBACK_STATUS, CLOCK_NTSC_320_HZ);
		check("INTBACK status time (p.17)", what);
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

		int64_t n = (int64_t)std::ceil(TIME_INTBACK_STATUS * CLOCK_NTSC_320_HZ / 1e6);
		bus->smpcTick(n - 1);
		std::string what;
		if((bus->scuRegs[SCU_IST_OFFSET] & SCU_IST_SMPC) != 0) what = "IST bit 7 set before SF=0";
		bus->smpcTick(1);
		if(what.empty() && (bus->scuRegs[SCU_IST_OFFSET] & SCU_IST_SMPC) == 0) what = "IST bit 7 clear after SF=0";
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
		if(what.empty() && (o[11] & OREG11_CDRES) != 0) what = "OREG11 CDRES 1";
		check("INTBACK OREG11 (p.40)", what);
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
		check("INTBACK status with PEN SR (p.39)", what);

		bus->scuRegs[SCU_IST_OFFSET] = 0;

		// CONTINUE: IREG0 bit 7 changed; the collection begins at V-BLANK-OUT (p.17, p.56, #281)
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

		// BREAK: IREG0 bit 6 = 1, bit 7 unchanged
		bus->writeByte(IREG0, IREG0_STATUS | IREG0_BREAK);
		bus->smpcTick(SETTLE_CYCLES);

		std::string what;
		if((bus->scuRegs[SCU_IST_OFFSET] & SCU_IST_SMPC) != 0) what = "IST bit 7 set";
		else if((bus->readByte(SF) & 1) != 0) what = "SF 1";
		check("INTBACK break (p.50)", what);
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

		what = timing(*bus, TIME_100MS, CLOCK_NTSC_320_HZ);
		check("SYSRES time (p.29)", what);

		openMsg("SYSRES resets the system (p.29, #278)", "all functions initialized, the SH-2 at the power-on vector, the boot ROM started, only the backup RAM kept");
		openMsg("CKCHG puts VDP1, VDP2, SCU and SCSP at power-on values (p.30, #279)", "and VRAM not retained; the NMI when the command ends");
		openMsg("CDOFF holds the CD block and drops its buffer (p.28, #280)", "the CD buffer (DRAM) value not retained");
	}

	// 14. The INTBACK's peripheral phase (#281): it ends once (1) every peripheral read has been finished, (2)
	// V-BLANK-IN arrives while data is still outstanding (time over), or (3) the SH-2 asks for a break (p.50;
	// the break is case 12); it also stops when nothing is left to collect (p.53); the collection starts at
	// V-BLANK-OUT (p.17, p.56); and SF stays busy while the INTBACK goes on (p.43). The control: the native
	// before #281 fails the five.
	{
		// a pad on port 1, released, and an INTBACK with the status and the peripherals
		const auto padBus = [](std::unique_ptr<saturn::SystemBus>& bus)
		{
			bus->ports[0].kind = saturn::CONTROLLER_PAD;
			bus->ports[0].a = PAD_RELEASED;
			bus->ports[0].b = PAD_RELEASED;
		};
		const auto statusAndPeripherals = [](saturn::SystemBus& bus)
		{
			bus.writeByte(IREG0, IREG0_STATUS);
			bus.writeByte(IREG1, IREG1_PEN);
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

		// a continue before V-BLANK-OUT waits for it
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			saturn::Sh2 master(*bus, "master");
			bus->cpuMaster = &master;
			padBus(bus);
			statusAndPeripherals(*bus);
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
			check("INTBACK collects the peripherals from V-BLANK-OUT (p.17, p.56)", what);
		}

		// an INTBACK for the peripherals alone: no interrupt and SF busy until V-BLANK-OUT, then the batch
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			saturn::Sh2 master(*bus, "master");
			bus->cpuMaster = &master;
			padBus(bus);
			bus->writeByte(IREG0, 0x00);
			bus->writeByte(IREG1, IREG1_PEN);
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

	std::printf("%d checks, %d failed, %d open\n", checks, failed, open);
	return failed ? 1 : 0;
}
