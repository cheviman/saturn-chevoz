/**
 *    Name:         dsp_ring_watch.cpp
 *    Description:  The notice of the SCSP's DSP writing its ring buffer over what the program put in sound RAM (#328),
 *                  through the whole machine: an SH-2 program, written here from the SH7604 manual's code tables, stands
 *                  for the BIOS and makes the writes of a table. The case the notice is for: a DSP program that writes
 *                  the ring the boot ROM leaves (0x30000 to 0x3FFFF), SNDOFF, sound RAM filled; one notice, with the
 *                  fill's PC, and the byte it names is lost. Its control: MPRO cleared before the fill, none, and the
 *                  ring keeps the fill. Then who else writes (the SCU's DMA and its DSP's, the 68000), the program or
 *                  its ring set again, and what is no notice: a byte written before the program was set, or by nobody
 *                  in the machine. Every case ends in the same state, byte for byte, with the watch and without it.
 *    Version:      0.1.0
 *    Created:      22-12-2026
 *    Modified:     22-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"
#include "scsp/ring_watch.h"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace
{
	using namespace saturn;
	using namespace saturn::machine;

	// The boot ROM's size (512 KB); the program, past the vectors, and its table.
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x100, TABLE_AT = 0x200;
	// Power-on reset: the SH-2 takes its PC from vector 0 and its SP from vector 1 (SH7604 manual, table 4.4).
	constexpr uint32_t RESET_SP = 0x06100000;

	// The program: the table's writes one after the other, then a loop (SH7604 manual, tables 2.12-2.16). An entry is an
	// address, a value and how many long words of it to write from there on; with 0, one byte, for the SMPC's registers.
	const uint16_t CODE[] = {
		0xD109,     // 100         MOV.L  @(9,PC),R1     ; the table: the long word at 128
		0x6216,     // 102  next:  MOV.L  @R1+,R2        ; the address, 0 at the table's end
		0x2228,     // 104         TST    R2,R2
		0x890C,     // 106         BT     end
		0x6316,     // 108         MOV.L  @R1+,R3        ; the value
		0x6416,     // 10A         MOV.L  @R1+,R4        ; how many long words
		0x2448,     // 10C         TST    R4,R4
		0x8905,     // 10E         BT     byte
		0x2232,     // 110  long:  MOV.L  R3,@R2
		0x4410,     // 112         DT     R4
		0x8FFC,     // 114         BF/S   long
		0x7204,     // 116         ADD    #4,R2
		0xAFF3,     // 118         BRA    next
		0x0009,     // 11A         NOP
		0x2230,     // 11C  byte:  MOV.B  R3,@R2
		0xAFF0,     // 11E         BRA    next
		0x0009,     // 120         NOP
		0xAFFE,     // 122  end:   BRA    end
		0x0009,     // 124         NOP
		0x0009,     // 126
		static_cast<uint16_t>(TABLE_AT >> 16), static_cast<uint16_t>(TABLE_AT),     // 128
	};
	constexpr uint32_t LONG_STORE_AT = 0x110;
	// A register the program leaves alone: a mark in it is gone once a SYSRES makes the SH-2 anew.
	constexpr int UNUSED_REG = 14;
	constexpr uint32_t MARK = 0x5AFE5AFE;

	struct Entry { uint32_t address, value, longs; };
	using Table = std::vector<Entry>;

	// Sound RAM and the SCSP's registers from the SH-2, cache-through (SCU User's Manual, Figure 1.3, p. 4).
	constexpr uint32_t SOUND_RAM = 0x25A00000, SCSP_REGS = 0x25B00000;
	constexpr uint32_t LONG = 4;
	// The DSP's program in MPRO, 128 steps of 64 bits (ST-077-R2, Figure 4.3). Step 0 has MWT (bit 30) and NOFL (bit 8):
	// each sample it writes the shifter's 0 at MADRS 0 plus the ring's counter, which goes down one word a sample.
	constexpr uint32_t MPRO = SCSP_REGS + 0x800, MPRO_LONGS = 0x400 / LONG;
	constexpr uint32_t STEP_WRITES = 0x40000100;
	// $400: MEM4MB (bit 9) and MVOL 0; $402: RBL (bits 8-7) 2, 32 K words, and RBP (bits 6-0) 0x18, the boot ROM's ring;
	// and with RBP 0x19, 4 K words further on.
	constexpr uint32_t RING_REG = SCSP_REGS + 0x400;
	constexpr uint32_t RING_BOOT = 0x02000118, RING_NEXT = 0x02000119;
	constexpr uint32_t RING_START = 0x30000, RING_END = 0x3FFFF, NEXT_START = 0x32000, NEXT_END = 0x41FFF;
	// The SMPC's SF and COMREG and its commands (ST-169-R1, Tables 2.1-2.3).
	constexpr uint32_t SMPC_SF = 0x20100063, SMPC_COMREG = 0x2010001F;
	constexpr uint32_t SNDON = 0x06, SNDOFF = 0x07, SYSRES = 0x0D;

	constexpr uint32_t FILL = 0xA5A5A5A5;
	constexpr uint8_t FILL_BYTE = 0xA5;
	const Entry DSP_PROGRAM = { MPRO + LONG, STEP_WRITES, 1 };
	const Entry DSP_RING = { RING_REG, RING_BOOT, 1 };
	const Entry FILL_ALL = { SOUND_RAM, FILL, 0x80000 / LONG };
	// Both rings, from the lower one's start to the higher one's end: the fill goes up and the DSP down, so they meet
	// before the fill ends.
	const Entry FILL_RINGS = { SOUND_RAM + RING_START, FILL, (NEXT_END + 1 - RING_START) / LONG };
	// Where the others write: the DSP starts at the ring's end and gets here in its first fields.
	constexpr uint32_t NEAR_END = 0x3F000, NEAR_END_BYTES = 0x200;

	// Level 1 of the SCU's DMA from work RAM-H, started by its enable (SCU User's Manual, Table 3.1, p. 40; Table 3.3,
	// p. 43: read add 4, write add 2; p. 163: start factor 111B).
	constexpr uint32_t SCU_REGS = 0x25FE0000, LEVEL_1 = SCU_REGS + 0x20;
	const Table DMA_LEVEL_1 = {
		{ LEVEL_1 + 0x00, 0x06001000, 1 }, { LEVEL_1 + 0x04, 0x05A00000 + NEAR_END, 1 }, { LEVEL_1 + 0x08, NEAR_END_BYTES, 1 },
		{ LEVEL_1 + 0x0C, 0x101, 1 }, { LEVEL_1 + 0x14, 0x7, 1 }, { LEVEL_1 + 0x10, 0x101, 1 },
	};
	// The SCU DSP (3.3, pp. 50-54; 4.5, pp. 92-157): its program from PC 0, then started. MVI #dest,WA0, in long words;
	// DMA MC0,D0,#64 with add 001B, 2 bytes, the B-bus's; END.
	constexpr uint32_t PPAF = SCU_REGS + 0x80, PPD = SCU_REGS + 0x84, PPAF_LE = 1u << 15, PPAF_EX = 1u << 16;
	const Table DMA_SCU_DSP = {
		{ PPAF, PPAF_LE, 1 },
		{ PPD, 0x9C000000 | ((0x05A00000 + NEAR_END) / LONG), 1 }, { PPD, 0xC0009000 | 64, 1 }, { PPD, 0xF0000000, 1 },
		{ PPAF, PPAF_LE | PPAF_EX, 1 },
	};
	// The 68000 (MC68000 manual): its vectors, SSP 0x7F000 and PC 0x400, and its program: LEA $3F000.L,A0;
	// MOVEQ #127,D0; loop: MOVE.L D0,(A0)+; DBRA D0,loop; BRA.S to itself. Then SNDON.
	constexpr uint32_t M68K_STORE_AT = 0x408;
	const Table M68K_RUNS = {
		{ SOUND_RAM, 0x0007F000, 1 }, { SOUND_RAM + 4, 0x400, 1 },
		{ SOUND_RAM + 0x400, 0x41F90003, 1 }, { SOUND_RAM + 0x404, 0xF000707F, 1 },
		{ SOUND_RAM + 0x408, 0x20C051C8, 1 }, { SOUND_RAM + 0x40C, 0xFFFC60FE, 1 },
		{ SMPC_SF, 1, 0 }, { SMPC_COMREG, SNDON, 0 },
	};

	// A second: the ring is 32,768 samples, three quarters of one, so the DSP goes over all of it.
	constexpr int FRAMES = 60;

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	void putLong(std::vector<uint8_t>& rom, size_t at, uint32_t v)
	{
		for(int i = 0; i < 4; i++) rom[at + i] = static_cast<uint8_t>(v >> (24 - 8 * i));
	}

	std::vector<uint8_t> rom(const Table& table)
	{
		std::vector<uint8_t> image(ROM_BYTES, 0);   // so the entry past the table's last has address 0
		putLong(image, 0, CODE_AT);
		putLong(image, 4, RESET_SP);
		size_t at = CODE_AT;
		for(const uint16_t op : CODE) { image[at++] = static_cast<uint8_t>(op >> 8); image[at++] = static_cast<uint8_t>(op); }
		at = TABLE_AT;
		for(const Entry& e : table)
			for(const uint32_t v : { e.address, e.value, e.longs }) { putLong(image, at, v); at += LONG; }
		return image;
	}

	Table joined(std::initializer_list<Table> parts)
	{
		Table out;
		for(const Table& p : parts) out.insert(out.end(), p.begin(), p.end());
		return out;
	}

	struct Result
	{
		std::vector<RingWatch::Notice> notices;
		bool framesRight = true;            // each notice came in the frame it names
		bool kept = true;                   // the bus still had the watch at the end
		std::vector<uint8_t> state, sound;
	};

	// FRAMES fields of the table's program from the power-on; `afterFirst` is called between the first and the second.
	Result run(const Table& table, bool watched, const std::function<void()>& afterFirst)
	{
		Result out;
		build();
		const std::vector<uint8_t> image = rom(table);
		applyBios("dsp_ring_watch.bin", image.data(), image.size());
		cpu->tracing = true;        // as chevoz_headless and a debugging session have it: the notice's PC
		RingWatch watch;
		if(watched)
		{
			watch.onNotice = [&](const RingWatch::Notice& n) { if(n.frame != framesEmulated) out.framesRight = false; };
			bus.watchRing(&watch);
		}
		for(int f = 0; f < FRAMES; f++)
		{
			runFrame();
			if(f == 0 && afterFirst) afterFirst();
		}
		out.state = saveState();
		out.sound.assign(bus.soundRam.begin(), bus.soundRam.end());
		out.notices = watch.notices();
		if(watched) out.kept = bus.ringWatch == &watch;
		bus.watchRing(nullptr);
		return out;
	}

	// The case run with the watch and without it: `expected` notices, the same state. Prints them.
	Result runCase(const std::string& name, const Table& table, size_t expected, const std::function<void()>& afterFirst = nullptr)
	{
		const Result with = run(table, true, afterFirst);
		for(const RingWatch::Notice& n : with.notices) std::printf("     %s\n", n.text().c_str());
		check(with.notices.size() == expected, name + ": " + std::to_string(with.notices.size()) + " notices, " + std::to_string(expected) + " expected");
		check(with.framesRight && with.kept, name + ": each in the frame it names, and the watch still the bus's");
		const Result without = run(table, false, afterFirst);
		check(!with.state.empty() && with.state == without.state && with.sound == without.sound, name + ": the state without the watch is the same");
		return with;
	}

	bool ringIs(const RingWatch::Notice& n, uint32_t start, uint32_t end)
	{
		return n.ringStart == start && n.ringEnd == end && n.address >= start && n.address <= end;
	}
}

int main()
{
	const Entry sf = { SMPC_SF, 1, 0 };
	const Table set = { DSP_PROGRAM, DSP_RING };
	const Table soundOff = { sf, { SMPC_COMREG, SNDOFF, 0 } };

	{
		const Result r = runCase("SNDOFF and a fill", joined({ set, soundOff, { FILL_ALL } }), 1);
		const bool one = r.notices.size() == 1;
		check(one && ringIs(r.notices[0], RING_START, RING_END), "SNDOFF and a fill: a byte of the ring 0x30000-0x3FFFF");
		check(one && r.notices[0].writer.who == Initiator::MASTER && r.notices[0].writer.pc == LONG_STORE_AT, "SNDOFF and a fill: written by the master, at the fill's PC");
		check(one && r.sound[r.notices[0].address] != FILL_BYTE, "SNDOFF and a fill: the byte is lost");
	}
	{
		const Result r = runCase("MPRO cleared before the fill", joined({ set, soundOff, { { MPRO, 0, MPRO_LONGS }, FILL_ALL } }), 0);
		bool whole = true;
		for(const uint8_t b : r.sound) if(b != FILL_BYTE) whole = false;
		check(whole, "MPRO cleared before the fill: sound RAM keeps it");
	}
	{
		const Result r = runCase("level 1 of the SCU's DMA", joined({ set, DMA_LEVEL_1 }), 1);
		check(r.notices.size() == 1 && ringIs(r.notices[0], RING_START, RING_END) && r.notices[0].writer.who == Initiator::SCU_DMA &&
			r.notices[0].writer.level == 1, "level 1 of the SCU's DMA: named, with its level");
	}
	{
		const Result r = runCase("the SCU DSP's DMA", joined({ set, DMA_SCU_DSP }), 1);
		check(r.notices.size() == 1 && ringIs(r.notices[0], RING_START, RING_END) && r.notices[0].writer.who == Initiator::SCU_DSP,
			"the SCU DSP's DMA: named");
	}
	{
		const Result r = runCase("the 68000", joined({ set, M68K_RUNS }), 1);
		check(r.notices.size() == 1 && ringIs(r.notices[0], RING_START, RING_END) && r.notices[0].writer.who == Initiator::M68K &&
			r.notices[0].writer.pc == M68K_STORE_AT, "the 68000: named, at its store's PC");
	}
	runCase("the same program and ring set again", joined({ set, { FILL_RINGS }, set, { FILL_RINGS } }), 1);
	{
		const Result r = runCase("another ring", joined({ set, { FILL_RINGS, { RING_REG, RING_NEXT, 1 }, FILL_RINGS } }), 2);
		check(r.notices.size() == 2 && ringIs(r.notices[0], RING_START, RING_END) && ringIs(r.notices[1], NEXT_START, NEXT_END),
			"another ring: each notice with its own");
	}
	{
		const Result r = runCase("a fill before the program", joined({ { FILL_RINGS }, set }), 0);
		check(r.sound[NEAR_END] != FILL_BYTE, "a fill before the program: the DSP did write over it");
	}
	{
		// Between two frames nothing of the machine runs: the write is the debugger's.
		const Result r = runCase("a debugger's write", set, 0, [] { for(uint32_t i = 0; i < NEAR_END_BYTES; i += LONG) bus.writeLong(SOUND_RAM + NEAR_END + i, FILL); });
		check(r.sound[NEAR_END] != FILL_BYTE, "a debugger's write: the DSP did write over it");
	}
	{
		// The reset starts the ROM's program again, up to the next SYSRES: the bus is another one and keeps the watch.
		bool marked = false;
		runCase("a SYSRES", joined({ set, { FILL_RINGS, sf, { SMPC_COMREG, SYSRES, 0 } } }), 1, [&] { cpu->r[UNUSED_REG] = MARK; marked = true; });
		check(marked && static_cast<uint32_t>(cpu->r[UNUSED_REG]) != MARK, "a SYSRES: the machine was reset");
	}
	powerOff();
	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
