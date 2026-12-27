/**
 *    Name:         peripherals.cpp
 *    Description:  The SMPC's peripheral ports (#18): each controller's INTBACK bytes on port 1, on port 2 and
 *                  through a SATURN 6P multitap, the batches of OREG0-31 with PDL, NPE and the port modes, the 0-byte port mode,
 *                  the Stunner's lines in SH-2 direct mode and its H/V latch, and the 3-line handshake peripherals
 *                  and the pad read in that mode. The expected bytes are written
 *                  from ST-169-R1's tables and Sega's peripheral bulletins, not from what the emulator does.
 *    Version:      0.1.3
 *    Created:      25-11-2026
 *    Modified:     27-12-2026 (0.1.3: #351, the handshake in direct mode), 21-12-2026 (0.1.2: #271, the SR's port modes), 02-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/state_io.h"
#include "system_bus/system_bus.h"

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
	constexpr uint32_t SR = 0x20100061;
	constexpr uint32_t OREG_BASE = 0x20100021;   // OREG n at OREG_BASE + 2n
	constexpr uint32_t PDR1 = 0x20100075;
	constexpr uint32_t PDR2 = 0x20100077;
	constexpr uint32_t DDR1 = 0x20100079;
	constexpr uint32_t DDR2 = 0x2010007B;
	constexpr uint32_t IOSEL = 0x2010007D;
	constexpr uint32_t EXLE = 0x2010007F;

	// IREG1 bits (ST-169-R1 figure 3.8)
	constexpr uint8_t IREG1_PEN = 0x08;
	constexpr uint8_t IREG1_P1_0BYTE = 0x30;   // Port 1 mode 11 (0-byte), bits 5-4
	constexpr uint8_t IREG1_P2_0BYTE = 0xC0;   // Port 2 mode 11 (0-byte), bits 7-6
	// The console's SR after a batch of peripheral data, its bits 3-0 the port modes (figure 3.13, #271): C5H with both
	// ports in 255-byte mode (IREG1 5AH: P2MD 01, P1MD 01, PEN, OPE) and C0H with both in 15-byte mode (IREG1 0AH)
	// (sdk/tests/smpc_intback_raw, SAROO, photographed 13-12-2026, cheviman/saturn-fullset#752)
	constexpr uint8_t IREG1_255BYTE_OPE = 0x5A, SR_255BYTE = 0xC5;
	constexpr uint8_t IREG1_15BYTE_OPE = 0x0A, SR_15BYTE = 0xC0;

	// SR bits (ST-169-R1 figure 3.13)
	constexpr uint8_t SR_PDL = 0x40;
	constexpr uint8_t SR_NPE = 0x20;

	// TVSTAT and SCU addresses
	constexpr uint32_t TVSTAT_ADDR = 0x25F80004;
	constexpr uint32_t HCNT_ADDR = 0x25F80008;
	constexpr uint32_t VCNT_ADDR = 0x25F8000A;
	constexpr uint8_t SCU_IST_OFFSET = 0xA6;   // IST is big-endian at 0xA4, low byte at 0xA6

	// VDP2 EXTEN register offset
	constexpr uint32_t VDP2_EXTEN_OFFSET = 0x02;

	// hblankIn takes the scheduler's line, counted from VBlank-IN; a Stunner's gunY is the display's line, the V
	// counter's (#139). On NTSC at 224 lines the display starts 263 - 224 = 39 lines after VBlank-IN.
	constexpr int32_t DISPLAY_LINES = 224;
	constexpr int32_t BLANK_LINES = static_cast<int32_t>(saturn::SystemBus::FIELD_LINES_NTSC) - DISPLAY_LINES;
	constexpr int32_t fieldLineOf(int32_t displayLine) { return displayLine + BLANK_LINES; }

	// Port status bytes (ST-169-R1)
	constexpr uint8_t STATUS_NONE = 0xF0;
	constexpr uint8_t STATUS_DIRECT = 0xF1;
	constexpr uint8_t STATUS_6P = 0x16;
	constexpr uint8_t STATUS_STUNNER = 0xA0;

	// TVSTAT bit 9 (EXLTFG), ST-058-R2
	constexpr uint16_t TVSTAT_EXLTFG = 0x0200;

	// VDP2 EXTEN EXLTEN bits (bit 9 of EXTEN, high byte at offset 0x02, low byte at 0x03)
	constexpr uint8_t EXTEN_EXLTEN_HIGH = 0x02;
	constexpr uint8_t EXTEN_EXLTEN_LOW = 0x00;

	// PDR/DDR port lines mask (bits 6-0), ST-169-R1 p.7
	constexpr uint8_t PORT_LINES = 0x7F;

	// DDR/PDR values for ID check (Sega Stunner bulletin)
	constexpr uint8_t DDR_ALL_INPUT = 0x00;
	constexpr uint8_t DDR_TH_OUTPUT = 0x40;
	constexpr uint8_t PDR_TH_HIGH = 0x40;
	constexpr uint8_t PDR_TH_LOW = 0x00;

	// IOSEL/EXLE bits (bit 0 is port 1), ST-169-R1 p.8-9
	constexpr uint8_t IOSEL_PORT1 = 0x01;
	constexpr uint8_t EXLE_PORT1 = 0x01;
	constexpr uint8_t EXLE_OFF = 0x00;
	constexpr uint8_t IOSEL_OFF = 0x00;

	// IREG0 bit 7 (CONTINUE), IREG2 INTBACK value, COMREG INTBACK value
	constexpr uint8_t IREG0_CONTINUE = 0x80;
	constexpr uint8_t IREG2_INTBACK = 0xF0;
	constexpr uint8_t COMREG_INTBACK = 0x10;

	// Number of OREGs in a batch
	constexpr int OREG_COUNT = 32;

	// SCU IST bit 8 (PAD), in the byte at 0xA6
	constexpr uint8_t SCU_IST_PAD = 0x01;

	std::string hex(unsigned v)
	{
		char buf[4];
		snprintf(buf, sizeof(buf), "%02X", v);
		return std::string(buf);
	}

	// Helper to compare byte streams
	std::string compareStreams(const std::vector<uint8_t>& actual, const std::vector<uint8_t>& expected)
	{
		if(actual.size() < expected.size())
		{
			return "length mismatch: got " + std::to_string(actual.size()) + ", expected " + std::to_string(expected.size());
		}
		for(size_t i = 0; i < expected.size(); ++i)
		{
			if(actual[i] != expected[i])
			{
				return "byte " + std::to_string(i) + ": got 0x" + hex(actual[i]) + ", expected 0x" + hex(expected[i]);
			}
		}
		return "";
	}

	// Collects all OREG batches, returning the concatenated bytes and the SRs of each batch
	std::vector<uint8_t> collect(saturn::SystemBus& bus, uint8_t ireg1, std::vector<uint8_t>* srs)
	{
		std::vector<uint8_t> data;
		uint8_t ireg0 = 0x00;

		// Initial INTBACK
		bus.writeByte(IREG0, ireg0);
		bus.writeByte(IREG1, ireg1);
		bus.writeByte(IREG2, IREG2_INTBACK);
		bus.writeByte(COMREG, COMREG_INTBACK);
		// the collection begins at V-BLANK-OUT (ST-169-R1 p.17, p.56), and the continues after it are answered at
		// once (#104)
		bus.vblankOut();

		while(true)
		{
			uint8_t sr = bus.readByte(SR);
			if(srs) srs->push_back(sr);

			for(int n = 0; n < OREG_COUNT; ++n)
			{
				data.push_back(bus.readByte(OREG_BASE + 2 * n));
			}

			// Check NPE (bit 5) to see if more data remains
			if(!(sr & SR_NPE)) break;

			// CONTINUE: invert bit 7 of IREG0
			ireg0 ^= IREG0_CONTINUE;
			bus.writeByte(IREG0, ireg0);
		}

		return data;
	}

	int checks = 0, failed = 0;

	// SH-2 direct mode, as a program takes a port (ST-169-R1 figure 3.22, p.75): PDR with TH and TR at 1, DDR with
	// those two as outputs, IOSEL. Bit 6 is TH, bit 5 TR, bit 4 TL, bits 3-0 R L D U (table 3.22, p.86).
	constexpr uint8_t TH = 0x40, TR = 0x20, TL_AND_NIBBLE = 0x1F;

	void directOpen(saturn::SystemBus& bus, int port)
	{
		bus.writeByte(port ? PDR2 : PDR1, TH | TR);
		bus.writeByte(port ? DDR2 : DDR1, TH | TR);
		bus.writeByte(IOSEL, static_cast<uint8_t>(1 << port));
	}

	// Writes TH and TR and reads TL and R L D U; the two driven lines have to read as written (p.7)
	uint8_t directStep(saturn::SystemBus& bus, int port, uint8_t lines)
	{
		bus.writeByte(port ? PDR2 : PDR1, lines);
		const uint8_t pins = bus.readByte(port ? PDR2 : PDR1);
		return (pins & (TH | TR)) == lines ? static_cast<uint8_t>(pins & TL_AND_NIBBLE) : 0xFF;
	}

	// A whole reading (tables 3.37 and 3.38): the idle lines, TH low, a change of TR for each nibble after that, and TH
	// back up. Each value is TL in bit 4 and R L D U. `expected` has one value more than it has nibbles at each end:
	// the idle lines first and last.
	std::vector<uint8_t> directRead(saturn::SystemBus& bus, int port, size_t values)
	{
		std::vector<uint8_t> got;
		directOpen(bus, port);
		got.push_back(directStep(bus, port, TH | TR));   // idle
		got.push_back(directStep(bus, port, TR));        // TH low: the Mega Drive ID's second half
		uint8_t tr = TR;
		while(got.size() + 1 < values)
		{
			tr ^= TR;
			got.push_back(directStep(bus, port, tr));
		}
		got.push_back(directStep(bus, port, TH | TR));   // the end
		return got;
	}

	// The reading the tables give for a peripheral whose SATURN ID and data are `report` (the ID's nibbles, type then
	// size, then each byte's high and low), ending in 0000 and 0001; TL follows TR, down on the first change
	std::vector<uint8_t> directExpected(const std::vector<uint8_t>& report)
	{
		std::vector<uint8_t> nibbles;
		for(uint8_t b : report) { nibbles.push_back(b >> 4); nibbles.push_back(b & 0x0F); }
		nibbles.push_back(0x0);
		nibbles.push_back(0x1);
		std::vector<uint8_t> expected = { 0x11, 0x11 };
		for(size_t i = 0; i < nibbles.size(); i++) expected.push_back(static_cast<uint8_t>(((i & 1) ? 0x10 : 0x00) | nibbles[i]));
		expected.push_back(0x11);
		return expected;
	}


	void check(const char* name, const std::string& what)
	{
		checks++;
		if(what.empty()) { std::printf("PASS %s\n", name); return; }
		failed++;
		std::printf("FAIL %s: %s\n", name, what.c_str());
	}
}

int main()
{
	// 1. Fresh bus, IREG1 = PEN
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		std::vector<uint8_t> srs;
		std::vector<uint8_t> expected = { 0xF1, 0x02, 0xFF, 0xFF, 0xF0 };
		std::vector<uint8_t> data = collect(*bus, IREG1_PEN, &srs);
		std::string what = compareStreams(data, expected);
		if(what.empty() && srs.size() == 1 && srs[0] != 0xC0) what = "SR mismatch: got 0x" + hex(srs[0]) + ", expected 0xC0";
		check("Fresh bus, IREG1 = PEN", what);
	}

	// 1b. The SR's bits 3-0 follow IREG1's port modes, as the console's (#271)
	{
		const struct { const char* name; uint8_t ireg1; uint8_t sr; } cases[] = {
			{ "SR C5H after a batch with both ports in 255-byte mode (console, #271)", IREG1_255BYTE_OPE, SR_255BYTE },
			{ "SR C0H after a batch with both ports in 15-byte mode (console, #271)", IREG1_15BYTE_OPE, SR_15BYTE },
		};
		for(const auto& c : cases)
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			std::vector<uint8_t> srs;
			collect(*bus, c.ireg1, &srs);
			std::string what;
			if(srs.size() != 1) what = std::to_string(srs.size()) + " batches, expected 1";
			else if(srs[0] != c.sr) what = "SR 0x" + hex(srs[0]) + ", expected 0x" + hex(c.sr);
			check(c.name, what);
		}
	}

	// 2. Controllers on port 1 and port 2
	{
		// Pad
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			bus->ports[0].kind = saturn::CONTROLLER_PAD;
			bus->ports[0].a = 0xFB;
			bus->ports[0].b = 0x7F;
			std::vector<uint8_t> expected = { 0xF1, 0x02, 0xFB, 0x7F, 0xF0 };
			std::vector<uint8_t> data = collect(*bus, IREG1_PEN, nullptr);
			check("Pad on port 1", compareStreams(data, expected));

			auto bus2 = std::make_unique<saturn::SystemBus>();
			bus2->ports[0].kind = saturn::CONTROLLER_NONE;
			bus2->ports[1].kind = saturn::CONTROLLER_PAD;
			bus2->ports[1].a = 0xFB;
			bus2->ports[1].b = 0x7F;
			std::vector<uint8_t> expected2 = { 0xF0, 0xF1, 0x02, 0xFB, 0x7F };
			std::vector<uint8_t> data2 = collect(*bus2, IREG1_PEN, nullptr);
			check("Pad on port 2", compareStreams(data2, expected2));
		}

		// Pad3D
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			bus->ports[0].kind = saturn::CONTROLLER_PAD3D;
			bus->ports[0].a = 0xFF;
			bus->ports[0].b = 0xF7;
			bus->ports[0].ax = 0x20;
			bus->ports[0].ay = 0xC0;
			bus->ports[0].ar = 0xFF;
			bus->ports[0].al = 0x10;
			std::vector<uint8_t> expected = { 0xF1, 0x16, 0xFF, 0xF7, 0x20, 0xC0, 0xFF, 0x10, 0xF0 };
			std::vector<uint8_t> data = collect(*bus, IREG1_PEN, nullptr);
			check("Pad3D on port 1", compareStreams(data, expected));

			auto bus2 = std::make_unique<saturn::SystemBus>();
			bus2->ports[0].kind = saturn::CONTROLLER_NONE;
			bus2->ports[1].kind = saturn::CONTROLLER_PAD3D;
			bus2->ports[1].a = 0xFF;
			bus2->ports[1].b = 0xF7;
			bus2->ports[1].ax = 0x20;
			bus2->ports[1].ay = 0xC0;
			bus2->ports[1].ar = 0xFF;
			bus2->ports[1].al = 0x10;
			std::vector<uint8_t> expected2 = { 0xF0, 0xF1, 0x16, 0xFF, 0xF7, 0x20, 0xC0, 0xFF, 0x10 };
			std::vector<uint8_t> data2 = collect(*bus2, IREG1_PEN, nullptr);
			check("Pad3D on port 2", compareStreams(data2, expected2));
		}

		// Wheel
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			bus->ports[0].kind = saturn::CONTROLLER_WHEEL;
			bus->ports[0].a = 0xEF;
			bus->ports[0].b = 0x00;
			bus->ports[0].wheel = 48;
			std::vector<uint8_t> expected = { 0xF1, 0x13, 0xEF, 0x8F, 0x30, 0xF0 };
			std::vector<uint8_t> data = collect(*bus, IREG1_PEN, nullptr);
			check("Wheel on port 1", compareStreams(data, expected));

			auto bus2 = std::make_unique<saturn::SystemBus>();
			bus2->ports[0].kind = saturn::CONTROLLER_NONE;
			bus2->ports[1].kind = saturn::CONTROLLER_WHEEL;
			bus2->ports[1].a = 0xEF;
			bus2->ports[1].b = 0x00;
			bus2->ports[1].wheel = 48;
			std::vector<uint8_t> expected2 = { 0xF0, 0xF1, 0x13, 0xEF, 0x8F, 0x30 };
			std::vector<uint8_t> data2 = collect(*bus2, IREG1_PEN, nullptr);
			check("Wheel on port 2", compareStreams(data2, expected2));
		}

		// Mouse
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			bus->ports[0].kind = saturn::CONTROLLER_MOUSE;
			bus->ports[0].mouseButtons = 5;
			bus->ports[0].mouseDx = -20;
			bus->ports[0].mouseDy = 7;
			std::vector<uint8_t> expected = { 0xF1, 0xE3, 0x15, 0x14, 0x07, 0xF0 };
			std::vector<uint8_t> data = collect(*bus, IREG1_PEN, nullptr);
			check("Mouse on port 1", compareStreams(data, expected));

			auto bus2 = std::make_unique<saturn::SystemBus>();
			bus2->ports[0].kind = saturn::CONTROLLER_NONE;
			bus2->ports[1].kind = saturn::CONTROLLER_MOUSE;
			bus2->ports[1].mouseButtons = 5;
			bus2->ports[1].mouseDx = -20;
			bus2->ports[1].mouseDy = 7;
			std::vector<uint8_t> expected2 = { 0xF0, 0xF1, 0xE3, 0x15, 0x14, 0x07 };
			std::vector<uint8_t> data2 = collect(*bus2, IREG1_PEN, nullptr);
			check("Mouse on port 2", compareStreams(data2, expected2));

			auto bus3 = std::make_unique<saturn::SystemBus>();
			bus3->ports[0].kind = saturn::CONTROLLER_MOUSE;
			bus3->ports[0].mouseButtons = 0;
			bus3->ports[0].mouseDx = 300;
			bus3->ports[0].mouseDy = -300;
			std::vector<uint8_t> expected3 = { 0xF1, 0xE3, 0xE0, 0xFF, 0xFF, 0xF0 };
			std::vector<uint8_t> data3 = collect(*bus3, IREG1_PEN, nullptr);
			check("Mouse over on port 1", compareStreams(data3, expected3));
		}

		// Keyboard
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			bus->ports[0].kind = saturn::CONTROLLER_KEYBOARD;
			bus->ports[0].a = 0xFF;
			bus->ports[0].b = 0xFF;
			bus->ports[0].capsLock = true;
			bus->ports[0].keyMake = true;
			bus->ports[0].key = 0x5A;
			std::vector<uint8_t> expected = { 0xF1, 0x34, 0xFF, 0xF8, 0x4E, 0x5A, 0xF0 };
			std::vector<uint8_t> data = collect(*bus, IREG1_PEN, nullptr);
			check("Keyboard on port 1", compareStreams(data, expected));

			auto bus2 = std::make_unique<saturn::SystemBus>();
			bus2->ports[0].kind = saturn::CONTROLLER_NONE;
			bus2->ports[1].kind = saturn::CONTROLLER_KEYBOARD;
			bus2->ports[1].a = 0xFF;
			bus2->ports[1].b = 0xFF;
			bus2->ports[1].capsLock = true;
			bus2->ports[1].keyMake = true;
			bus2->ports[1].key = 0x5A;
			std::vector<uint8_t> expected2 = { 0xF0, 0xF1, 0x34, 0xFF, 0xF8, 0x4E, 0x5A };
			std::vector<uint8_t> data2 = collect(*bus2, IREG1_PEN, nullptr);
			check("Keyboard on port 2", compareStreams(data2, expected2));
		}

		// Mission
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			bus->ports[0].kind = saturn::CONTROLLER_MISSION;
			bus->ports[0].a = 0xF7;
			bus->ports[0].b = 0xFF;
			bus->ports[0].ax = 10;
			bus->ports[0].ay = 200;
			bus->ports[0].az = 0;
			std::vector<uint8_t> expected = { 0xF1, 0x15, 0xF7, 0xFF, 0x0A, 0xC8, 0x00, 0xF0 };
			std::vector<uint8_t> data = collect(*bus, IREG1_PEN, nullptr);
			check("Mission on port 1", compareStreams(data, expected));

			auto bus2 = std::make_unique<saturn::SystemBus>();
			bus2->ports[0].kind = saturn::CONTROLLER_NONE;
			bus2->ports[1].kind = saturn::CONTROLLER_MISSION;
			bus2->ports[1].a = 0xF7;
			bus2->ports[1].b = 0xFF;
			bus2->ports[1].ax = 10;
			bus2->ports[1].ay = 200;
			bus2->ports[1].az = 0;
			std::vector<uint8_t> expected2 = { 0xF0, 0xF1, 0x15, 0xF7, 0xFF, 0x0A, 0xC8, 0x00 };
			std::vector<uint8_t> data2 = collect(*bus2, IREG1_PEN, nullptr);
			check("Mission on port 2", compareStreams(data2, expected2));
		}

		// Mission6
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			bus->ports[0].kind = saturn::CONTROLLER_MISSION6;
			bus->ports[0].a = 0xFF;
			bus->ports[0].b = 0xBF;
			bus->ports[0].ax = 1;
			bus->ports[0].ay = 2;
			bus->ports[0].az = 3;
			bus->ports[0].bx = 4;
			bus->ports[0].by = 5;
			bus->ports[0].bz = 6;
			std::vector<uint8_t> expected = { 0xF1, 0x19, 0xFF, 0xBF, 0x01, 0x02, 0x03, 0xFF, 0x04, 0x05, 0x06, 0xF0 };
			std::vector<uint8_t> data = collect(*bus, IREG1_PEN, nullptr);
			check("Mission6 on port 1", compareStreams(data, expected));

			auto bus2 = std::make_unique<saturn::SystemBus>();
			bus2->ports[0].kind = saturn::CONTROLLER_NONE;
			bus2->ports[1].kind = saturn::CONTROLLER_MISSION6;
			bus2->ports[1].a = 0xFF;
			bus2->ports[1].b = 0xBF;
			bus2->ports[1].ax = 1;
			bus2->ports[1].ay = 2;
			bus2->ports[1].az = 3;
			bus2->ports[1].bx = 4;
			bus2->ports[1].by = 5;
			bus2->ports[1].bz = 6;
			std::vector<uint8_t> expected2 = { 0xF0, 0xF1, 0x19, 0xFF, 0xBF, 0x01, 0x02, 0x03, 0xFF, 0x04, 0x05, 0x06 };
			std::vector<uint8_t> data2 = collect(*bus2, IREG1_PEN, nullptr);
			check("Mission6 on port 2", compareStreams(data2, expected2));
		}

		// MD3
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			bus->ports[0].kind = saturn::CONTROLLER_MD3;
			bus->ports[0].a = 0xFE;
			std::vector<uint8_t> expected = { 0xF1, 0xE1, 0xFE, 0xF0 };
			std::vector<uint8_t> data = collect(*bus, IREG1_PEN, nullptr);
			check("MD3 on port 1", compareStreams(data, expected));

			auto bus2 = std::make_unique<saturn::SystemBus>();
			bus2->ports[0].kind = saturn::CONTROLLER_NONE;
			bus2->ports[1].kind = saturn::CONTROLLER_MD3;
			bus2->ports[1].a = 0xFE;
			std::vector<uint8_t> expected2 = { 0xF0, 0xF1, 0xE1, 0xFE };
			std::vector<uint8_t> data2 = collect(*bus2, IREG1_PEN, nullptr);
			check("MD3 on port 2", compareStreams(data2, expected2));
		}

		// MD6
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			bus->ports[0].kind = saturn::CONTROLLER_MD6;
			bus->ports[0].a = 0xFF;
			bus->ports[0].b = 0x7F;
			std::vector<uint8_t> expected = { 0xF1, 0xE2, 0xFF, 0x7F, 0xF0 };
			std::vector<uint8_t> data = collect(*bus, IREG1_PEN, nullptr);
			check("MD6 on port 1", compareStreams(data, expected));

			auto bus2 = std::make_unique<saturn::SystemBus>();
			bus2->ports[0].kind = saturn::CONTROLLER_NONE;
			bus2->ports[1].kind = saturn::CONTROLLER_MD6;
			bus2->ports[1].a = 0xFF;
			bus2->ports[1].b = 0x7F;
			std::vector<uint8_t> expected2 = { 0xF0, 0xF1, 0xE2, 0xFF, 0x7F };
			std::vector<uint8_t> data2 = collect(*bus2, IREG1_PEN, nullptr);
			check("MD6 on port 2", compareStreams(data2, expected2));
		}

		// Gun
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			bus->ports[0].kind = saturn::CONTROLLER_GUN;
			std::vector<uint8_t> expected = { 0xA0, 0xF0 };
			std::vector<uint8_t> data = collect(*bus, IREG1_PEN, nullptr);
			check("Gun on port 1", compareStreams(data, expected));

			auto bus2 = std::make_unique<saturn::SystemBus>();
			bus2->ports[0].kind = saturn::CONTROLLER_NONE;
			bus2->ports[1].kind = saturn::CONTROLLER_GUN;
			std::vector<uint8_t> expected2 = { 0xF0, 0xA0 };
			std::vector<uint8_t> data2 = collect(*bus2, IREG1_PEN, nullptr);
			check("Gun on port 2", compareStreams(data2, expected2));
		}
	}

	// 3. 6P multitap
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		bus->ports[0].kind = saturn::CONTROLLER_6P;
		
		// Connector 0: Pad
		bus->tapConnectors[0][0].kind = saturn::CONTROLLER_PAD;
		bus->tapConnectors[0][0].a = 0xFB;
		bus->tapConnectors[0][0].b = 0x7F;
		
		// Connector 1: None
		bus->tapConnectors[0][1].kind = saturn::CONTROLLER_NONE;
		
		// Connector 2: Mouse
		bus->tapConnectors[0][2].kind = saturn::CONTROLLER_MOUSE;
		bus->tapConnectors[0][2].mouseButtons = 5;
		bus->tapConnectors[0][2].mouseDx = -20;
		bus->tapConnectors[0][2].mouseDy = 7;
		
		// Connector 3: Keyboard
		bus->tapConnectors[0][3].kind = saturn::CONTROLLER_KEYBOARD;
		bus->tapConnectors[0][3].a = 0xFF;
		bus->tapConnectors[0][3].b = 0xFF;
		bus->tapConnectors[0][3].capsLock = true;
		bus->tapConnectors[0][3].keyMake = true;
		bus->tapConnectors[0][3].key = 0x5A;
		
		// Connector 4: MD3
		bus->tapConnectors[0][4].kind = saturn::CONTROLLER_MD3;
		bus->tapConnectors[0][4].a = 0xFE;
		
		// Connector 5: Mission6
		bus->tapConnectors[0][5].kind = saturn::CONTROLLER_MISSION6;
		bus->tapConnectors[0][5].a = 0xFF;
		bus->tapConnectors[0][5].b = 0xBF;
		bus->tapConnectors[0][5].ax = 1;
		bus->tapConnectors[0][5].ay = 2;
		bus->tapConnectors[0][5].az = 3;
		bus->tapConnectors[0][5].bx = 4;
		bus->tapConnectors[0][5].by = 5;
		bus->tapConnectors[0][5].bz = 6;

		std::vector<uint8_t> expected = {
			0x16,
			0x02, 0xFB, 0x7F,
			0xFF,
			0xE3, 0x15, 0x14, 0x07,
			0x34, 0xFF, 0xF8, 0x4E, 0x5A,
			0xE1, 0xFE,
			0x19, 0xFF, 0xBF, 0x01, 0x02, 0x03, 0xFF, 0x04, 0x05, 0x06,
			0xF0
		};
		std::vector<uint8_t> srs;
		std::vector<uint8_t> data = collect(*bus, IREG1_PEN, &srs);
		std::string what = compareStreams(data, expected);
		if(what.empty() && srs.size() == 1 && srs[0] != 0xC0) what = "SR mismatch: got 0x" + hex(srs[0]) + ", expected 0xC0";
		check("6P multitap on port 1", what);
	}

	// 4. Batches
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		
		// Port 1: 6P with six Mission6
		bus->ports[0].kind = saturn::CONTROLLER_6P;
		for(int c = 0; c < 6; ++c)
		{
			bus->tapConnectors[0][c].kind = saturn::CONTROLLER_MISSION6;
			bus->tapConnectors[0][c].a = 0xFF;
			bus->tapConnectors[0][c].b = 0xBF;
			bus->tapConnectors[0][c].ax = 1;
			bus->tapConnectors[0][c].ay = 2;
			bus->tapConnectors[0][c].az = 3;
			bus->tapConnectors[0][c].bx = 4;
			bus->tapConnectors[0][c].by = 5;
			bus->tapConnectors[0][c].bz = 6;
		}

		// Port 2: 6P with six Pads
		bus->ports[1].kind = saturn::CONTROLLER_6P;
		for(int c = 0; c < 6; ++c)
		{
			bus->tapConnectors[1][c].kind = saturn::CONTROLLER_PAD;
			bus->tapConnectors[1][c].a = 0xFF;
			bus->tapConnectors[1][c].b = 0xFF;
		}

		// Expected stream construction
		std::vector<uint8_t> expected;
		// Port 1: 16 + 6 * 10 = 76 bytes? No, 6P status is 16H.
		// 6P data: 6 connectors.
		// Mission6: 19 + 10 bytes = 11 bytes per connector? 
		// ID (1) + Data (10) = 11 bytes.
		// Wait, Mission6 data: a, b, ax, ay, az, bx, by, bz. That's 8 bytes.
		// Let's re-verify Mission6 size.
		// From check 2: 19 FF BF 01 02 03 FF 04 05 06. That is 10 bytes total (ID + 9 data bytes).
		// So 6 * 10 = 60 bytes. Plus status 16H = 61 bytes.
		
		// Port 2: Pad data: 02 FF FF. 3 bytes per connector.
		// 6 * 3 = 18 bytes. Plus status 16H = 19 bytes.
		
		// Total: 61 + 19 = 80 bytes.
		
		expected.push_back(0x16);
		for(int i = 0; i < 6; ++i)
		{
			expected.push_back(0x19);
			expected.push_back(0xFF);
			expected.push_back(0xBF);
			expected.push_back(0x01);
			expected.push_back(0x02);
			expected.push_back(0x03);
			expected.push_back(0xFF);
			expected.push_back(0x04);
			expected.push_back(0x05);
			expected.push_back(0x06);
		}
		
		expected.push_back(0x16);
		for(int i = 0; i < 6; ++i)
		{
			expected.push_back(0x02);
			expected.push_back(0xFF);
			expected.push_back(0xFF);
		}

		std::vector<uint8_t> srs;
		std::vector<uint8_t> data = collect(*bus, IREG1_PEN, &srs);
		
		std::string what = compareStreams(data, expected);
		if(what.empty())
		{
			if(srs.size() != 3) what = "SR count mismatch: got " + std::to_string(srs.size()) + ", expected 3";
			else if(srs[0] != 0xE0 || srs[1] != 0xA0 || srs[2] != 0x80)
			{
				what = "SR values mismatch: got 0x" + hex(srs[0]) + ", 0x" + hex(srs[1]) + ", 0x" + hex(srs[2]) + ", expected 0xE0, 0xA0, 0x80";
			}
		}
		check("Batches: 6P Mission6 and 6P Pad", what);
	}

	// 5. 0-byte mode
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		bus->ports[0].kind = saturn::CONTROLLER_GUN;
		bus->ports[1].kind = saturn::CONTROLLER_PAD;
		bus->ports[1].a = 0xFB;
		bus->ports[1].b = 0x7F;

		std::vector<uint8_t> expected1 = { 0xF1, 0x02, 0xFB, 0x7F };
		std::vector<uint8_t> data1 = collect(*bus, IREG1_PEN | IREG1_P1_0BYTE, nullptr);
		check("0-byte mode: Port 1 0-byte", compareStreams(data1, expected1));

		auto bus2 = std::make_unique<saturn::SystemBus>();
		bus2->ports[0].kind = saturn::CONTROLLER_GUN;
		bus2->ports[1].kind = saturn::CONTROLLER_PAD;
		bus2->ports[1].a = 0xFB;
		bus2->ports[1].b = 0x7F;

		std::vector<uint8_t> expected2 = { 0xA0 };
		std::vector<uint8_t> data2 = collect(*bus2, IREG1_PEN | IREG1_P2_0BYTE, nullptr);
		check("0-byte mode: Port 2 0-byte", compareStreams(data2, expected2));
	}

	// 6. Stunner SH-2 direct mode
	{
		constexpr uint8_t ID_MASK_HI = 0x0C;   // bits 3-2
		constexpr uint8_t ID_MASK_LO = 0x03;   // bits 1-0

		auto bus = std::make_unique<saturn::SystemBus>();
		bus->ports[0].kind = saturn::CONTROLLER_GUN;
		bus->writeByte(IOSEL, IOSEL_PORT1);
		bus->writeByte(DDR1, DDR_ALL_INPUT);
		bus->writeByte(PDR1, PORT_LINES);

		uint8_t r1 = bus->readByte(PDR1) & PORT_LINES;
		// 0x7C: bit 6 (latch) 1, bit 5 (start) 1, bit 4 (trigger) 1, bits 3-0 0
		if(r1 != 0x7C)
		{
			check("Stunner direct: released", "PDR1 mismatch: got 0x" + hex(r1) + ", expected 0x7C");
		}
		else
		{
			check("Stunner direct: released", "");
		}

		bus->ports[0].gunTrigger = true;
		r1 = bus->readByte(PDR1) & PORT_LINES;
		// 0x6C: bit 6 (latch) 1, bit 5 (start) 1, bit 4 (trigger) 0, bits 3-0 0
		if(r1 != 0x6C)
		{
			check("Stunner direct: trigger", "PDR1 mismatch: got 0x" + hex(r1) + ", expected 0x6C");
		}
		else
		{
			check("Stunner direct: trigger", "");
		}

		bus->ports[0].gunStart = true;
		r1 = bus->readByte(PDR1) & PORT_LINES;
		// 0x4C: bit 6 (latch) 1, bit 5 (start) 0, bit 4 (trigger) 1, bits 3-0 0
		if(r1 != 0x4C)
		{
			check("Stunner direct: trigger+start", "PDR1 mismatch: got 0x" + hex(r1) + ", expected 0x4C");
		}
		else
		{
			check("Stunner direct: trigger+start", "");
		}

		// ID Check
		bus->writeByte(DDR1, DDR_TH_OUTPUT);
		bus->writeByte(PDR1, PDR_TH_HIGH);
		uint8_t id_r1 = bus->readByte(PDR1);
		bus->writeByte(PDR1, PDR_TH_LOW);
		uint8_t id_r0 = bus->readByte(PDR1);
		
		int id3 = (id_r1 & ID_MASK_HI) ? 1 : 0;
		int id2 = (id_r1 & ID_MASK_LO) ? 1 : 0;
		int id1 = (id_r0 & ID_MASK_HI) ? 1 : 0;
		int id0 = (id_r0 & ID_MASK_LO) ? 1 : 0;
		int id = (id3 << 3) | (id2 << 2) | (id1 << 1) | id0;
		
		if(id != 0xA)
		{
			check("Stunner ID check", "ID mismatch: got 0x" + hex(id) + ", expected 0xA");
		}
		else
		{
			check("Stunner ID check", "");
		}

		// Control: No gun
		auto bus_ctrl = std::make_unique<saturn::SystemBus>();
		bus_ctrl->ports[0].kind = saturn::CONTROLLER_NONE;
		bus_ctrl->writeByte(IOSEL, IOSEL_PORT1);
		bus_ctrl->writeByte(DDR1, DDR_TH_OUTPUT);
		bus_ctrl->writeByte(PDR1, PDR_TH_HIGH);
		uint8_t ctrl_r1 = bus_ctrl->readByte(PDR1);
		bus_ctrl->writeByte(PDR1, PDR_TH_LOW);
		uint8_t ctrl_r0 = bus_ctrl->readByte(PDR1);
		
		int c_id3 = (ctrl_r1 & ID_MASK_HI) ? 1 : 0;
		int c_id2 = (ctrl_r1 & ID_MASK_LO) ? 1 : 0;
		int c_id1 = (ctrl_r0 & ID_MASK_HI) ? 1 : 0;
		int c_id0 = (ctrl_r0 & ID_MASK_LO) ? 1 : 0;
		int c_id = (c_id3 << 3) | (c_id2 << 2) | (c_id1 << 1) | c_id0;
		
		if(c_id == 0xA)
		{
			check("Stunner ID control", "ID should not be 0xA for no gun, got 0xA");
		}
		else
		{
			check("Stunner ID control", "");
		}

		// Control mode
		auto bus_ctrl2 = std::make_unique<saturn::SystemBus>();
		bus_ctrl2->ports[0].kind = saturn::CONTROLLER_GUN;
		bus_ctrl2->writeByte(IOSEL, IOSEL_OFF);
		bus_ctrl2->writeByte(DDR1, DDR_ALL_INPUT);
		uint8_t ctrl_mode = bus_ctrl2->readByte(PDR1) & PORT_LINES;
		if(ctrl_mode != 0x7F)
		{
			check("Stunner control mode", "PDR1 mismatch: got 0x" + hex(ctrl_mode) + ", expected 0x7F");
		}
		else
		{
			check("Stunner control mode", "");
		}
	}

	// 7. Stunner latch
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		bus->ports[0].kind = saturn::CONTROLLER_GUN;
		bus->ports[0].gunX = 100;
		bus->ports[0].gunY = 50;
		bus->ports[0].gunLight = true;
		bus->writeByte(IOSEL, IOSEL_PORT1);
		bus->writeByte(EXLE, EXLE_PORT1);
		bus->vdp2Regs[VDP2_EXTEN_OFFSET] = EXTEN_EXLTEN_HIGH;
		bus->vdp2Regs[VDP2_EXTEN_OFFSET + 1] = EXTEN_EXLTEN_LOW;

		bus->hblankIn(fieldLineOf(49));
		uint16_t tvstat = bus->readWord(TVSTAT_ADDR);
		if(tvstat & TVSTAT_EXLTFG)
		{
			check("Stunner latch: before", "TVSTAT bit 9 should be 0, got 1");
		}
		else
		{
			check("Stunner latch: before", "");
		}

		bus->hblankIn(fieldLineOf(50));
		tvstat = bus->readWord(TVSTAT_ADDR);
		if(!(tvstat & TVSTAT_EXLTFG))
		{
			check("Stunner latch: after", "TVSTAT bit 9 should be 1, got 0");
		}
		else
		{
			tvstat = bus->readWord(TVSTAT_ADDR);
			if(tvstat & TVSTAT_EXLTFG)
			{
				check("Stunner latch: cleared on read", "TVSTAT bit 9 should be 0 after read, got 1");
			}
			else
			{
				uint16_t hcnt = bus->readWord(HCNT_ADDR);
				uint16_t vcnt = bus->readWord(VCNT_ADDR);
				if(hcnt != 200 || vcnt != 50)
				{
					check("Stunner latch: HCNT/VCNT", "HCNT/VCNT mismatch: got " + std::to_string(hcnt) + "/" + std::to_string(vcnt) + ", expected 200/50");
				}
				else
				{
					if((bus->scuRegs[SCU_IST_OFFSET] & SCU_IST_PAD) == 0)
					{
						check("Stunner latch: IST bit 8", "IST bit 8 (PAD) should be set");
					}
					else
					{
						check("Stunner latch: after", "");
					}
				}
			}
		}

		// Controls
		{
			auto bus_ctrl = std::make_unique<saturn::SystemBus>();
			bus_ctrl->ports[0].kind = saturn::CONTROLLER_GUN;
			bus_ctrl->ports[0].gunX = 100;
			bus_ctrl->ports[0].gunY = 50;
			bus_ctrl->ports[0].gunLight = true;
			bus_ctrl->writeByte(IOSEL, IOSEL_PORT1);
			bus_ctrl->writeByte(EXLE, EXLE_OFF);   // EXLE clear
			bus_ctrl->vdp2Regs[VDP2_EXTEN_OFFSET] = EXTEN_EXLTEN_HIGH;
			bus_ctrl->vdp2Regs[VDP2_EXTEN_OFFSET + 1] = EXTEN_EXLTEN_LOW;
			bus_ctrl->hblankIn(fieldLineOf(50));
			uint16_t ctrl_tvstat = bus_ctrl->readWord(TVSTAT_ADDR);
			if(ctrl_tvstat & TVSTAT_EXLTFG)
			{
				check("Stunner latch control: EXLE clear", "TVSTAT bit 9 should be 0");
			}
			else
			{
				if((bus_ctrl->scuRegs[SCU_IST_OFFSET] & SCU_IST_PAD) != 0)
				{
					check("Stunner latch control: EXLE clear", "IST bit 8 should be clear");
				}
				else
				{
					check("Stunner latch control: EXLE clear", "");
				}
			}
		}

		{
			auto bus_ctrl = std::make_unique<saturn::SystemBus>();
			bus_ctrl->ports[0].kind = saturn::CONTROLLER_GUN;
			bus_ctrl->ports[0].gunX = 100;
			bus_ctrl->ports[0].gunY = 50;
			bus_ctrl->ports[0].gunLight = false;   // Light off
			bus_ctrl->writeByte(IOSEL, IOSEL_PORT1);
			bus_ctrl->writeByte(EXLE, EXLE_PORT1);
			bus_ctrl->vdp2Regs[VDP2_EXTEN_OFFSET] = EXTEN_EXLTEN_HIGH;
			bus_ctrl->vdp2Regs[VDP2_EXTEN_OFFSET + 1] = EXTEN_EXLTEN_LOW;
			bus_ctrl->hblankIn(fieldLineOf(50));
			uint16_t ctrl_tvstat = bus_ctrl->readWord(TVSTAT_ADDR);
			if(ctrl_tvstat & TVSTAT_EXLTFG)
			{
				check("Stunner latch control: Light off", "TVSTAT bit 9 should be 0");
			}
			else
			{
				check("Stunner latch control: Light off", "");
			}
		}

		{
			auto bus_ctrl = std::make_unique<saturn::SystemBus>();
			bus_ctrl->ports[0].kind = saturn::CONTROLLER_GUN;
			bus_ctrl->ports[0].gunX = 100;
			bus_ctrl->ports[0].gunY = 50;
			bus_ctrl->ports[0].gunLight = true;
			bus_ctrl->writeByte(IOSEL, IOSEL_PORT1);
			bus_ctrl->writeByte(EXLE, EXLE_PORT1);
			bus_ctrl->vdp2Regs[VDP2_EXTEN_OFFSET] = EXTEN_EXLTEN_LOW;   // EXLTEN clear
			bus_ctrl->vdp2Regs[VDP2_EXTEN_OFFSET + 1] = EXTEN_EXLTEN_LOW;
			bus_ctrl->hblankIn(fieldLineOf(50));
			uint16_t ctrl_tvstat = bus_ctrl->readWord(TVSTAT_ADDR);
			if(ctrl_tvstat & TVSTAT_EXLTFG)
			{
				check("Stunner latch control: EXLTEN clear", "TVSTAT bit 9 should be 0");
			}
			else
			{
				if((bus_ctrl->scuRegs[SCU_IST_OFFSET] & SCU_IST_PAD) == 0)
				{
					check("Stunner latch control: EXLTEN clear", "IST bit 8 should be set");
				}
				else
				{
					check("Stunner latch control: EXLTEN clear", "");
				}
			}
		}
	}

	// 8. A 3-line handshake peripheral in SH-2 direct mode (#351): the idle lines, TL's answer to TR, the SATURN ID and
	// the data (ST-169-R1 tables 3.37 and 3.38, pp.98-101). The bytes are written here from each format's table, and
	// the SMPC's own reading of the same peripheral has to give the same ones.
	{
		struct Case { const char* name; saturn::Controller c; std::vector<uint8_t> report; };
		std::vector<Case> cases;
		auto add = [&](const char* name, saturn::ControllerKind kind, std::vector<uint8_t> report) -> saturn::Controller&
		{
			cases.push_back({ name, saturn::Controller{kind}, report });
			return cases.back().c;
		};
		{
			// Arcade Racer bulletin, table 1: ID 13H, the buttons, 1 X Y Z 1111, the wheel
			saturn::Controller& c = add("wheel", saturn::CONTROLLER_WHEEL, { 0x13, 0xEF, 0xDF, 0x30 });
			c.a = 0xEF; c.b = 0xDF; c.wheel = 0x30;
		}
		{
			// ID 16H, the two button bytes, AX AY AR AL (the console's SMPC reading, #260)
			saturn::Controller& c = add("3D pad", saturn::CONTROLLER_PAD3D, { 0x16, 0x7F, 0x8F, 0x12, 0x34, 0x56, 0x78 });
			c.a = 0x7F; c.b = 0x8F; c.ax = 0x12; c.ay = 0x34; c.ar = 0x56; c.al = 0x78;
		}
		{
			// Mission Stick bulletin, table 1.1: ID 15H, the buttons, R X Y Z L 111, AX AY AZ
			saturn::Controller& c = add("mission stick", saturn::CONTROLLER_MISSION, { 0x15, 0xFB, 0x7F, 0x9A, 0xBC, 0xDE });
			c.a = 0xFB; c.b = 0x7F; c.ax = 0x9A; c.ay = 0xBC; c.az = 0xDE;
		}
		{
			// Mission Stick bulletin, table 2.1: ID 19H, both sticks
			saturn::Controller& c = add("mission stick, six axes", saturn::CONTROLLER_MISSION6,
				{ 0x19, 0xFD, 0xBF, 0x11, 0x22, 0x33, 0xFF, 0x44, 0x55, 0x66 });
			c.a = 0xFD; c.b = 0xBF; c.ax = 0x11; c.ay = 0x22; c.az = 0x33; c.bx = 0x44; c.by = 0x55; c.bz = 0x66;
		}
		{
			// ST-169-R1 table 3.20: ID 34H, the buttons, R X Y Z L 000, the locks and Make, the key number
			saturn::Controller& c = add("keyboard", saturn::CONTROLLER_KEYBOARD, { 0x34, 0xF7, 0xF8, 0x4E, 0x5A });
			c.a = 0xF7; c.b = 0xFF; c.capsLock = true; c.keyMake = true; c.key = 0x5A;
		}

		for(const Case& k : cases)
		{
			const std::vector<uint8_t> expected = directExpected(k.report);
			for(int port = 0; port < 2; port++)
			{
				auto bus = std::make_unique<saturn::SystemBus>();
				bus->ports[0].kind = saturn::CONTROLLER_NONE;
				bus->ports[port] = k.c;
				// Twice: TH going up ends a reading, and the next one starts over
				for(int round = 0; round < 2; round++)
				{
					const std::string name = std::string("direct: ") + k.name + ", port " + std::to_string(port + 1) + (round ? ", again" : "");
					check(name.c_str(), compareStreams(directRead(*bus, port, expected.size()), expected));
				}
				// The SMPC's own reading after it, its bytes the same ones (IREG1: the other port in 0-byte mode)
				bus->writeByte(IOSEL, IOSEL_OFF);
				std::vector<uint8_t> smpc = { STATUS_DIRECT };
				smpc.insert(smpc.end(), k.report.begin(), k.report.end());
				const uint8_t ireg1 = IREG1_PEN | (port ? IREG1_P1_0BYTE : IREG1_P2_0BYTE);
				check((std::string("direct: ") + k.name + ", the SMPC's bytes").c_str(), compareStreams(collect(*bus, ireg1, nullptr), smpc));
			}

			// The control: nothing on the port answers, and reads 1 on every line
			auto none = std::make_unique<saturn::SystemBus>();
			none->ports[0].kind = saturn::CONTROLLER_NONE;
			const std::vector<uint8_t> got = directRead(*none, 0, expected.size());
			check((std::string("direct: ") + k.name + ", control, nothing answers").c_str(),
				compareStreams(got, expected).empty() ? "an empty port passed the reading" : "");
			check((std::string("direct: ") + k.name + ", control, lines at 1").c_str(),
				got[0] == 0x1F && got[2] == 0x1F ? "" : "got 0x" + hex(got[0]) + " and 0x" + hex(got[2]) + ", expected 0x1F");
		}

		// A reading in progress: TH up ends it anywhere, the port given to the SMPC ends it, and a save state keeps it
		{
			const saturn::Controller wheel = cases[0].c;
			auto bus = std::make_unique<saturn::SystemBus>();
			bus->ports[0] = wheel;
			directOpen(*bus, 0);
			directStep(*bus, 0, TR);
			directStep(*bus, 0, 0);
			check("direct: a second write with no change of TR asks for nothing",
				compareStreams({ directStep(*bus, 0, 0), directStep(*bus, 0, TR), directStep(*bus, 0, 0) }, { 0x01, 0x13, 0x0E }));

			saturn::StateIo saved;
			bus->serialize(saved);
			auto loaded = std::make_unique<saturn::SystemBus>();
			saturn::StateIo in(saved.data);
			loaded->serialize(in);
			check("direct: a loaded state goes on with the reading", compareStreams({ directStep(*loaded, 0, TR), directStep(*loaded, 0, 0) }, { 0x1F, 0x0D }));

			check("direct: TH up in the middle gives the idle lines", compareStreams({ directStep(*bus, 0, TH), directStep(*bus, 0, TH | TR) }, { 0x11, 0x11 }));
			check("direct: and the next reading starts over", compareStreams({ directStep(*bus, 0, TR), directStep(*bus, 0, 0) }, { 0x11, 0x01 }));
			bus->writeByte(IOSEL, IOSEL_OFF);
			check("direct: lines at 1 in SMPC control mode", compareStreams({ static_cast<uint8_t>(bus->readByte(PDR1) & TL_AND_NIBBLE) }, { 0x1F }));
			bus->writeByte(IOSEL, IOSEL_PORT1);
			check("direct: the port taken back starts over", compareStreams({ directStep(*bus, 0, 0), directStep(*bus, 0, TR) }, { 0x01, 0x11 }));
		}

		// The SATURN pad by TH and TR (table 3.36, p.97): TL 1; (1,1) L 1 0 0; (0,1) Right Left Down Up; (1,0) Start A C B;
		// (0,0) R X Y Z
		{
			auto bus = std::make_unique<saturn::SystemBus>();
			bus->ports[0].kind = saturn::CONTROLLER_PAD;
			bus->ports[0].a = 0xB5;
			bus->ports[0].b = 0x37;
			directOpen(*bus, 0);
			check("direct: pad by TH and TR", compareStreams(
				{ directStep(*bus, 0, TH | TR), directStep(*bus, 0, TR), directStep(*bus, 0, TH), directStep(*bus, 0, 0) },
				{ 0x14, 0x1B, 0x15, 0x13 }));
		}
	}

	std::printf("checks: %d of %d pass\n", checks - failed, checks);
	return failed ? 1 : 0;
}
