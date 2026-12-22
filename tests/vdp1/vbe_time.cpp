/**
 *    Name:         vbe_time.cpp
 *    Description:  Where in the V blank the VDP1 looks at TVMR's VBE (#329), through the whole machine. The erase and
 *                  change of FBCR 11B with VBE ("Erase by V-blank and change in next field", ST-013-R3 4.2, p. 39) goes
 *                  by the level VBE has at the first H-Blank-IN after V-Blank-IN, 0.75 of a line in: the manual's place
 *                  for it (p. 35) and the console's (OutRunners Saturn, 22-12-2026: written past it nothing was erased,
 *                  every frame drawn over the last). An SH-2 program, written here from the SH7604 manual's code tables,
 *                  stands for the BIOS: from V-Blank-IN it reads EDSR so many times, latches the H and V counters,
 *                  writes a register and reads a word, for each write of a list the host leaves it. With the frame
 *                  buffers filled by hand and a drawing of nothing started by the change (PTM 10B), it checks the bank
 *                  handed to drawing:
 *                  - VBE set at each place of a sweep over the blank's first line and a half: erased when the write is
 *                    before 0.75 of the first line, as it was when it is past it, and the change made in both;
 *                  - VBE set past it and left set: that blank erases nothing, the next one does;
 *                  - VBE set before V-Blank-IN and cleared: before the place nothing is erased, past it the blank erases
 *                    and the next one doesn't;
 *                  - FBCR written some twenty lines later, VBE set in time: changed and erased in that blank (#212);
 *                  - Street Fighter Alpha's sequence (VBE set, the wait on EDSR, VBE cleared, FBCR 3, PTMR 1), the wait
 *                    going past the place: each drawing starts on an erased bank.
 *                  And when the erase is in the bank: from the change on, with no drawing to bring it (PTM 00B):
 *                  - VBE and FBCR set in the display: in the field after the change the CPU reads EWDR in the area and
 *                    what was there outside it, before any write to PTMR. EWDR written then, a word painted in the area
 *                    and a drawing started (PTM 01B) leave the bank as it is, but for the word: one erase a blank,
 *                    with the blank's EWDR;
 *                  - the same with no VBE: the CPU reads what was there;
 *                  - VBE set at a blank with no change: the bank on the screen is the one erased, as the console did
 *                    (saturn-fullset's docs/decisions.md, #46 and #593, 08-12-2026), and the drawn one is left.
 *                  The controls: the native before #329 (c7227b02) asked for the erase at the write, so the sweep's places
 *                  past 0.75, the late set and the early clear fail; VBE read only at the change, as before 27-07-2026,
 *                  fails the places past 0.75 and the late set too, and the late clear and Street Fighter Alpha's sequence.
 *                  The native with the first part of #329 only (37ef1373) made the erase at the next drawing's start: with
 *                  VBE, the CPU's first read, the painted word and the rest of the bank fail, and so does the blank with no
 *                  change. All three are worked out from the code, not run.
 *                  //? The place is 0.75 until the console's sweep (cheviman/saturn-fullset#977) gives the exact one.
 *    Version:      0.2.0
 *    Created:      22-12-2026
 *    Modified:     22-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using namespace saturn::machine;
	using saturn::SystemBus;

	// The boot ROM's size (512 KB) and where the program starts, past the vectors.
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x200;
	// Power-on reset: the SH-2 takes its PC from vector 0 and its SP from vector 1 (SH7604 manual, table 4.4).
	constexpr uint32_t RESET_SP = 0x06100000;

	// The VDP1's registers through the cache-through area (ST-013-R3 Table 4.1, p. 34).
	constexpr uint32_t VDP1_REGS = 0x25D00000;
	constexpr uint32_t TVMR = VDP1_REGS + 0x0, FBCR = VDP1_REGS + 0x2, PTMR = VDP1_REGS + 0x4;
	constexpr uint32_t EWDR = VDP1_REGS + 0x6, EWLR = VDP1_REGS + 0x8, EWRR = VDP1_REGS + 0xA, EDSR = VDP1_REGS + 0x10;
	// TVM 000: 16 bits a dot, 512 x 256 (4.1, p. 36); VBE, bit 3: erase in the V blank, with FCM 1 and FCT 1 (p. 36).
	constexpr uint16_t TVMR_16 = 0x0, TVMR_VBE = 0x8;
	constexpr uint16_t FBCR_CHANGE = 0x3;                          // FCM 1 with FCT 1 (4.2, p. 38)
	constexpr uint16_t PTM_IDLE = 0x0, PTM_ON_WRITE = 0x1, PTM_ON_CHANGE = 0x2;   // 4.3, p. 45
	constexpr uint16_t CMD_END = 0x8000;                           // CMDCTRL's END bit (7.1, p. 110)
	// The erase area (4.4, pp. 46-47): dots 0 to 319 (X3 40, in 8 dots) of lines 0 to 99, far fewer dots than the V blank
	// has time for at 320 x 224 (vblank_erase.cpp has how many), so an erase reaches all of it.
	constexpr uint32_t AREA_X3 = 40, AREA_Y3 = 99;
	// The VDP2's (ST-058-R2): TVMD (p. 16), the display on, 320 x 224; EXTEN, whose read latches the counters (p. 19);
	// HCNT and VCNT (pp. 23-24).
	constexpr uint32_t TVMD = 0x25F80000, EXTEN = 0x25F80002, HCNT = 0x25F80008, VCNT = 0x25F8000A;
	constexpr uint16_t TVMD_DISP = 0x8000;
	constexpr uint32_t BLANK_FIRST_LINE = 224;                     // VCNT on V-Blank-IN's line at 224 lines

	// Where the VDP1 looks at VBE, in lines from V-Blank-IN.
	constexpr double VBE_LOOKED_AT = 0.75;
	// The write is the instruction after EXTEN's read, whose access takes 40.6 cycles (system_bus.cpp's WAIT_AREAS): it
	// is at the counters' place or a little past it, 96 cycles at most with room for the fetches.
	constexpr double WRITE_PAST_LATCH = 96.0 / (SystemBus::POINTS_PER_LINE * SystemBus::CYCLES_PER_DOT);
	// The sweep: from V-Blank-IN on, one read of EDSR more each time, until the write is a line and a half in; the most
	// reads it tries, and the places it must find on each side of the first line's 0.75.
	constexpr double SWEEP_LINES = 1.5;
	constexpr uint32_t SWEEP_MOST_READS = 400;
	constexpr int SWEEP_LEAST_PLACES = 5;
	// The places the other cases write at, taken from the sweep: early at 0.3 of the line or later, late at 0.8 or later.
	constexpr double EARLY_FROM = 0.3, LATE_FROM = 0.8;
	// How many lines later the case of FBCR writes it, and the lines of the blank it must fall between (it has 39).
	constexpr double FBCR_LINES = 20;
	constexpr double FBCR_FROM = 5, FBCR_UNTIL = 37;
	// The case of the CPU's reads writes and reads in the display: how many lines from V-Blank-IN it waits (the blank has
	// 39), and the display's lines it must fall between, past the change on line 0 and before the next blank at 224.
	constexpr double DISPLAY_LINES = 120;
	constexpr double DISPLAY_FROM = 20, DISPLAY_UNTIL = 180;

	// The program's mailbox, in work RAM high through the cache-through area: how many writes to make (the host sets it
	// at V-Blank-IN, the program clears it at the end), the list, four long words a write, and what it saw at each.
	constexpr uint32_t WRAM_H = 0x26000000;
	constexpr uint32_t COUNT_AT = WRAM_H + 0xE00, LIST_AT = WRAM_H + 0xE10, SEEN_AT = WRAM_H + 0xF00;
	constexpr uint32_t WRITE_BYTES = 16;
	constexpr uint32_t SEEN_BYTES = 12;                            // HCNT, VCNT and the word read, a long word each

	// The frame buffer's geometry at TVM 000 (TVMR's table, p. 36).
	constexpr uint32_t FB_WIDTH = 512, FB_HEIGHT = 256;
	// The values: EWDR, the bank drawn's and the bank displayed's, three a CPU would never mix up; then the word the CPU
	// paints and the EWDR it leaves for the next blank.
	constexpr uint16_t ERASED = 0x8421, DRAWN = 0x1111, SHOWN = 0x2222;
	constexpr uint16_t PAINTED = 0x4444, ERASED_NEXT = 0xFC1F;
	// The frame buffer the CPU reads (Figure 2.1's memory map), and the dots it reads: one in the erase area's middle and
	// one below it.
	constexpr uint32_t VDP1_FB = 0x25C80000;
	constexpr uint32_t DOT_X = 160, DOT_IN_Y = 50, DOT_OUT_Y = 150;
	constexpr uint32_t DOT_IN = VDP1_FB + (DOT_IN_Y * FB_WIDTH + DOT_X) * 2, DOT_OUT = VDP1_FB + (DOT_OUT_Y * FB_WIDTH + DOT_X) * 2;

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	std::string lines(double at)
	{
		char s[32];
		std::snprintf(s, sizeof s, "%.3f", at);
		return s;
	}

	// The SH7604's instruction codes (hardware manual, tables 2.12-2.16).
	uint16_t movlPc(int n, int disp) { return static_cast<uint16_t>(0xD000 | (n << 8) | (disp & 0xFF)); }   // MOV.L @(disp,PC),Rn
	uint16_t movwStore(int n, int m) { return static_cast<uint16_t>(0x2001 | (n << 8) | (m << 4)); }        // MOV.W Rm,@Rn
	uint16_t movlStore(int n, int m) { return static_cast<uint16_t>(0x2002 | (n << 8) | (m << 4)); }        // MOV.L Rm,@Rn
	uint16_t movlStoreAt(int n, int disp, int m) { return static_cast<uint16_t>(0x1000 | (n << 8) | (m << 4) | (disp & 0xF)); }   // MOV.L Rm,@(disp,Rn)
	uint16_t movwLoad(int n, int m) { return static_cast<uint16_t>(0x6001 | (n << 8) | (m << 4)); }         // MOV.W @Rm,Rn
	uint16_t movlLoad(int n, int m) { return static_cast<uint16_t>(0x6002 | (n << 8) | (m << 4)); }         // MOV.L @Rm,Rn
	uint16_t movlLoadInc(int n, int m) { return static_cast<uint16_t>(0x6006 | (n << 8) | (m << 4)); }      // MOV.L @Rm+,Rn
	uint16_t addImm(int n, int imm) { return static_cast<uint16_t>(0x7000 | (n << 8) | (imm & 0xFF)); }     // ADD #imm,Rn
	uint16_t dt(int n) { return static_cast<uint16_t>(0x4010 | (n << 8)); }                                 // DT Rn
	uint16_t tst(int n, int m) { return static_cast<uint16_t>(0x2008 | (n << 8) | (m << 4)); }              // TST Rm,Rn
	uint16_t bt(int disp) { return static_cast<uint16_t>(0x8900 | (disp & 0xFF)); }                         // BT disp
	uint16_t bf(int disp) { return static_cast<uint16_t>(0x8B00 | (disp & 0xFF)); }                         // BF disp
	uint16_t bra(int disp) { return static_cast<uint16_t>(0xA000 | (disp & 0xFFF)); }                       // BRA disp
	const uint16_t NOP = 0x0009;

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
		rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
	}

	// The program. A branch's target is PC + 4 + disp * 2 (table 2.16), MOV.L @(disp,PC)'s (PC & ~3) + 4 + disp * 4
	// (table 2.12's note).
	std::vector<uint8_t> romOf()
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, CODE_AT);
		putLong(rom, 4, RESET_SP);
		struct Literal { int reg; uint32_t value; size_t at; };
		std::vector<Literal> literals;
		std::vector<uint16_t> code;
		const auto here = [&code]() { return static_cast<int>(code.size()); };
		const auto load = [&](int reg, uint32_t value) { literals.push_back({ reg, value, code.size() }); code.push_back(0); };
		load(1, COUNT_AT);
		load(7, EDSR);
		load(9, EXTEN);
		load(10, HCNT);
		load(11, VCNT);
		const int idleAt = here();
		code.push_back(movlLoad(14, 1));       // r14 = the writes to make
		code.push_back(tst(14, 14));
		code.push_back(bt(idleAt - (here() + 2)));
		load(3, LIST_AT);
		load(13, SEEN_AT);
		const int writeAt = here();
		code.push_back(movlLoadInc(4, 3));     // r4 = the reads of EDSR before it
		code.push_back(movlLoadInc(5, 3));     // r5 = the register
		code.push_back(movlLoadInc(6, 3));     // r6 = the value
		const int waitAt = here();
		code.push_back(movwLoad(8, 7));        // EDSR
		code.push_back(dt(4));
		code.push_back(bf(waitAt - (here() + 2)));
		code.push_back(movwLoad(8, 9));        // EXTEN: latches the counters
		code.push_back(movwStore(5, 6));       // the write
		code.push_back(movlLoadInc(2, 3));     // r2 = the word to read, and then what it holds
		code.push_back(movwLoad(2, 2));
		code.push_back(movwLoad(0, 10));
		code.push_back(movwLoad(12, 11));
		code.push_back(movlStoreAt(13, 0, 0));
		code.push_back(movlStoreAt(13, 1, 12));
		code.push_back(movlStoreAt(13, 2, 2));
		code.push_back(addImm(13, SEEN_BYTES));
		code.push_back(dt(14));
		code.push_back(bf(writeAt - (here() + 2)));
		code.push_back(movlStore(1, 14));      // done: r14 is 0
		code.push_back(bra(idleAt - (here() + 2)));
		code.push_back(NOP);
		const uint32_t poolAt = (CODE_AT + 2 * static_cast<uint32_t>(code.size()) + 3) & ~3u;
		for(size_t i = 0; i < literals.size(); i++)
		{
			const uint32_t at = poolAt + 4 * static_cast<uint32_t>(i);
			putLong(rom, at, literals[i].value);
			const uint32_t base = ((CODE_AT + 2 * static_cast<uint32_t>(literals[i].at)) & ~3u) + 4;
			code[literals[i].at] = movlPc(literals[i].reg, static_cast<int>((at - base) / 4));
		}
		for(size_t i = 0; i < code.size(); i++)
		{
			rom[CODE_AT + 2 * i] = static_cast<uint8_t>(code[i] >> 8);
			rom[CODE_AT + 2 * i + 1] = static_cast<uint8_t>(code[i]);
		}
		return rom;
	}

	void fill(std::vector<uint8_t>& bank, uint16_t v)
	{
		for(size_t i = 0; i + 1 < bank.size(); i += 2) { bank[i] = static_cast<uint8_t>(v >> 8); bank[i + 1] = static_cast<uint8_t>(v); }
	}

	uint16_t dot(const std::vector<uint8_t>& bank, uint32_t x, uint32_t y)
	{
		const size_t at = (static_cast<size_t>(y) * FB_WIDTH + x) * 2;
		return static_cast<uint16_t>((bank[at] << 8) | bank[at + 1]);
	}

	// What a bank holds: `inside` in the whole erase area and `outside` everywhere else.
	bool holds(const std::vector<uint8_t>& bank, uint16_t inside, uint16_t outside)
	{
		for(uint32_t y = 0; y < FB_HEIGHT; y++)
			for(uint32_t x = 0; x < FB_WIDTH; x++)
				if(dot(bank, x, y) != (x < AREA_X3 * 8 && y <= AREA_Y3 ? inside : outside)) return false;
		return true;
	}

	std::string what(const std::vector<uint8_t>& bank)
	{
		char s[64];
		std::snprintf(s, sizeof s, "%04X inside the area, %04X outside", dot(bank, 0, 0), dot(bank, 0, AREA_Y3 + 1));
		return s;
	}

	// The drawing bank is the CPU's (bus.vdp1Fb), the display bank the VDP1's own (Figure 2.1's note 2, p. 18).
	std::vector<uint8_t>& drawn() { return bus.vdp1Fb; }
	std::vector<uint8_t>& shown() { return vdp1->_fbDisplay; }

	uint32_t wram(uint32_t address)
	{
		const size_t at = address - WRAM_H;
		return (static_cast<uint32_t>(bus.wramHigh[at]) << 24) | (static_cast<uint32_t>(bus.wramHigh[at + 1]) << 16) |
			(static_cast<uint32_t>(bus.wramHigh[at + 2]) << 8) | bus.wramHigh[at + 3];
	}

	// The lines from V-Blank-IN the counters say. HCNT has the count one bit up; the native's line starts at the H-sync,
	// where the V counter steps, with the top of the count's range before the display's dots (_hCounterOfDot, #273).
	double placeOf(uint32_t hcnt, uint32_t vcnt)
	{
		constexpr uint32_t dots = SystemBus::POINTS_PER_LINE, sync = SystemBus::HCOUNT_SYNC_AT;
		constexpr uint32_t first = sync + SystemBus::HCOUNT_TOP - dots;   // the count on the line's first dot
		const uint32_t count = hcnt >> 1;
		const uint32_t at = count >= first ? count - first : count + (dots - sync);
		return static_cast<double>(static_cast<int32_t>(vcnt) - static_cast<int32_t>(BLANK_FIRST_LINE)) + static_cast<double>(at) / dots;
	}

	// The reads of EDSR before it, where and what; and the word read just after it, EDSR again when a case wants none.
	struct Write { uint32_t reads; uint32_t address; uint16_t value; uint32_t look = EDSR; };

	// A field with those writes made from its V-Blank-IN on (runFrame() goes from V-Blank-IN to V-Blank-IN), and the
	// place of each.
	std::vector<double> runField(const std::vector<Write>& writes)
	{
		uint32_t at = LIST_AT;
		for(const Write& w : writes)
		{
			bus.writeLong(at, w.reads);
			bus.writeLong(at + 4, w.address);
			bus.writeLong(at + 8, w.value);
			bus.writeLong(at + 12, w.look);
			at += WRITE_BYTES;
		}
		bus.writeLong(COUNT_AT, static_cast<uint32_t>(writes.size()));
		runFrame();
		if(wram(COUNT_AT) != 0) throw std::runtime_error("the program didn't end its writes in the field");
		std::vector<double> places;
		for(uint32_t i = 0; i < writes.size(); i++)
			places.push_back(placeOf(wram(SEEN_AT + i * SEEN_BYTES), wram(SEEN_AT + i * SEEN_BYTES + 4)));
		return places;
	}

	// What the last field's program read after its write i.
	uint16_t looked(uint32_t i) { return static_cast<uint16_t>(wram(SEEN_AT + i * SEEN_BYTES + 8)); }

	std::string word(uint16_t v)
	{
		char s[8];
		std::snprintf(s, sizeof s, "%04X", v);
		return s;
	}

	// Both banks known and nothing asked for, at V-Blank-IN: a field with VBE 0 and no change, then the banks filled.
	void clean()
	{
		bus.writeWord(TVMR, TVMR_16);
		runFrame();
		fill(drawn(), DRAWN);
		fill(shown(), SHOWN);
	}

	void setUp()
	{
		build();
		const std::vector<uint8_t> rom = romOf();
		applyBios("vbe_time.bin", rom.data(), rom.size());
		bus.vdp1Vram[0] = static_cast<uint8_t>(CMD_END >> 8);
		bus.vdp1Vram[1] = static_cast<uint8_t>(CMD_END & 0xFF);
		runFrame();
		bus.writeWord(TVMD, TVMD_DISP);
		bus.writeWord(TVMR, TVMR_16);
		bus.writeWord(EWDR, ERASED);
		bus.writeWord(EWLR, 0);
		bus.writeWord(EWRR, static_cast<uint16_t>((AREA_X3 << 9) | AREA_Y3));
		bus.writeWord(PTMR, PTM_ON_CHANGE);
		// Manual mode, its change asked for and no erase (VBE 0).
		bus.writeWord(FBCR, FBCR_CHANGE);
		runFrame();
		clean();
		runFrame();
		check(holds(drawn(), DRAWN, DRAWN) && holds(shown(), SHOWN, SHOWN), "a field with nothing asked for leaves both banks");
	}

	// The change was made, and the bank it handed to drawing was erased or left as it was.
	void checkField(const std::string& name, bool erased)
	{
		check(holds(shown(), DRAWN, DRAWN), name + ": the change is this blank's (" + what(shown()) + ")");
		check(holds(drawn(), erased ? ERASED : SHOWN, SHOWN), name + (erased ? ": erased (" : ": nothing erased (") + what(drawn()) + ")");
	}

	// The reads of EDSR that put a write early and late in the first line, and the lines a read takes, from the sweep.
	uint32_t early = 0, late = 0;
	double linesPerRead = 0;

	void testSweep()
	{
		int before = 0, past = 0, unsure = 0, wrong = 0;
		double first = 0, last = 0;
		uint32_t reads = 1;
		for(; reads <= SWEEP_MOST_READS; reads++)
		{
			clean();
			bus.writeWord(FBCR, FBCR_CHANGE);
			last = runField({ { reads, TVMR, TVMR_VBE } })[0];
			if(reads == 1) first = last;
			if(!early && last >= EARLY_FROM) early = reads;
			if(!late && last >= LATE_FROM) late = reads;
			const bool isBefore = last + WRITE_PAST_LATCH < VBE_LOOKED_AT, isPast = last >= VBE_LOOKED_AT;
			// The write may be on either side of the place: nothing to say of it.
			if(!isBefore && !isPast) { unsure++; continue; }
			if(isBefore) before++;
			else if(last < 1) past++;
			const bool ok = holds(shown(), DRAWN, DRAWN) && holds(drawn(), isBefore ? ERASED : SHOWN, SHOWN);
			if(!ok)
			{
				wrong++;
				std::printf("     VBE set at %s lines: the bank displayed %s, the bank handed to drawing %s\n", lines(last).c_str(),
					what(shown()).c_str(), what(drawn()).c_str());
			}
			if(last >= SWEEP_LINES) break;
		}
		linesPerRead = reads > 1 ? (last - first) / (reads - 1) : 0;
		check(last >= SWEEP_LINES && before >= SWEEP_LEAST_PLACES && past >= SWEEP_LEAST_PLACES, "the sweep writes VBE from " +
			lines(first) + " to " + lines(last) + " lines: " + std::to_string(before) + " places before " + lines(VBE_LOOKED_AT) + ", " +
			std::to_string(past) + " past it in the same line, " + std::to_string(unsure) + " on it");
		check(wrong == 0, "VBE set before " + lines(VBE_LOOKED_AT) + " lines erases and past it doesn't (" + std::to_string(wrong) + " places wrong)");
	}

	// The places of the other cases are the sweep's: the program does the same up to the write.
	void checkPlaces(const std::string& name, double at, bool before)
	{
		check(before ? at + WRITE_PAST_LATCH < VBE_LOOKED_AT : (at >= VBE_LOOKED_AT && at < 1), name + ": written at " + lines(at) + " lines");
	}

	void testLateSet()
	{
		const std::string name = "VBE set past the place and left set";
		clean();
		bus.writeWord(FBCR, FBCR_CHANGE);
		checkPlaces(name, runField({ { late, TVMR, TVMR_VBE } })[0], false);
		checkField(name, false);
		fill(drawn(), DRAWN);
		fill(shown(), SHOWN);
		bus.writeWord(FBCR, FBCR_CHANGE);
		runFrame();
		checkField(name + ", the next blank", true);
	}

	void testClear(bool before)
	{
		const std::string name = std::string("VBE set before V-Blank-IN and cleared ") + (before ? "before" : "past") + " the place";
		clean();
		// The host's writes stand at the end of the field before, so VBE is set as the blank begins.
		bus.writeWord(TVMR, TVMR_VBE);
		bus.writeWord(FBCR, FBCR_CHANGE);
		checkPlaces(name, runField({ { before ? early : late, TVMR, TVMR_16 } })[0], before);
		checkField(name, !before);
		fill(drawn(), DRAWN);
		fill(shown(), SHOWN);
		bus.writeWord(FBCR, FBCR_CHANGE);
		runFrame();
		checkField(name + ", the next blank", false);
	}

	void testLateChange()
	{
		const std::string name = "VBE set in time, FBCR lines later";
		if(linesPerRead <= 0) { check(false, name + ": the sweep gave no time for a read"); return; }
		clean();
		const std::vector<double> at = runField({ { early, TVMR, TVMR_VBE }, { static_cast<uint32_t>(FBCR_LINES / linesPerRead), FBCR, FBCR_CHANGE } });
		checkPlaces(name, at[0], true);
		check(at[1] > FBCR_FROM && at[1] < FBCR_UNTIL, name + ": FBCR written at " + lines(at[1]) + " lines");
		checkField(name, true);
	}

	// VCNT starts again at 0 with the display, so placeOf, which counts from the blank's first line, is negative there.
	void checkDisplay(const std::string& name, double at)
	{
		const double line = at + BLANK_FIRST_LINE;
		check(line > DISPLAY_FROM && line < DISPLAY_UNTIL, name + " on line " + lines(line) + " of the display");
	}

	// The erase as the CPU finds it, with no drawing started since the change.
	void testCpuRead(bool vbe)
	{
		const std::string name = std::string(vbe ? "VBE" : "no VBE") + ", and the CPU reads the bank after the change";
		if(linesPerRead <= 0) { check(false, name + ": the sweep gave no time for a read"); return; }
		const uint32_t toDisplay = static_cast<uint32_t>(DISPLAY_LINES / linesPerRead);
		clean();
		bus.writeWord(PTMR, PTM_IDLE);
		// The first field: VBE and the change asked for in the display, for the blank at its end.
		const std::vector<double> asked = runField({ { toDisplay, TVMR, vbe ? TVMR_VBE : TVMR_16 }, { 1, FBCR, FBCR_CHANGE } });
		checkDisplay(name + ": asked for", asked[0]);
		check(holds(shown(), SHOWN, SHOWN) && holds(drawn(), DRAWN, DRAWN), name + ": nothing happens before the blank");
		// The second: the change is made on its first line, and the reads come before the first write to PTMR.
		const std::vector<double> at = runField({
			{ toDisplay, TVMR, TVMR_16, DOT_IN },
			{ 1, EWDR, ERASED_NEXT, DOT_OUT },
			{ 1, DOT_IN, PAINTED },
			{ 1, PTMR, PTM_ON_WRITE },
			{ 1, PTMR, PTM_IDLE, DOT_IN } });
		checkDisplay(name + ": read", at[0]);
		check(looked(0) == (vbe ? ERASED : SHOWN), name + (vbe ? ": erased in the area (" : ": kept in the area (") + word(looked(0)) + ")");
		check(looked(1) == SHOWN, name + ": kept outside it (" + word(looked(1)) + ")");
		check(looked(4) == PAINTED, name + ": a drawing started then leaves what the CPU painted (" + word(looked(4)) + ")");
		// The bank but for the painted word, as a save state would take it.
		const size_t painted = (static_cast<size_t>(DOT_IN_Y) * FB_WIDTH + DOT_X) * 2;
		std::vector<uint8_t> bank = drawn();
		bank[painted] = bank[0];
		bank[painted + 1] = bank[1];
		check(holds(bank, vbe ? ERASED : SHOWN, SHOWN), name + ": the rest of the bank stays as the blank left it (" + what(bank) + ")");
		check(holds(shown(), DRAWN, DRAWN), name + ": the bank drawn is displayed (" + what(shown()) + ")");
		bus.writeWord(EWDR, ERASED);
	}

	// VBE at a blank with no change asked for: FBCR still has FCM 1 and FCT 1, used up by the change before.
	void testNoChange()
	{
		const std::string name = "VBE at a blank with no change";
		clean();
		bus.writeWord(PTMR, PTM_IDLE);
		bus.writeWord(TVMR, TVMR_VBE);
		runFrame();
		check(holds(shown(), ERASED, SHOWN), name + ": the bank displayed is erased (" + what(shown()) + ")");
		check(holds(drawn(), DRAWN, DRAWN), name + ": the bank drawn is left (" + what(drawn()) + ")");
	}

	//? Where in the blank the game's own writes fall isn't here: only their order is known (27-07-2026). The wait goes past
	//? the place VBE is looked at, as the erase the game asks for needs.
	void testStreetFighterAlpha()
	{
		const std::string name = "Street Fighter Alpha's sequence";
		clean();
		bus.writeWord(PTMR, PTM_IDLE);
		// PTMR's write starts the drawing in the blank, on the bank the change before handed to it: the first field's
		// erase is the second's drawing's, and the second's change displays it.
		for(int field = 0; field < 2; field++)
		{
			const std::vector<double> at = runField({ { early, TVMR, TVMR_VBE }, { late, TVMR, TVMR_16 }, { 1, FBCR, FBCR_CHANGE }, { 1, PTMR, PTM_ON_WRITE } });
			check(at[0] + WRITE_PAST_LATCH < VBE_LOOKED_AT && at[1] >= VBE_LOOKED_AT, name + ": VBE set at " + lines(at[0]) + " lines and cleared at " +
				lines(at[1]) + ", FBCR at " + lines(at[2]));
		}
		check(holds(shown(), ERASED, SHOWN), name + ": the drawing started on an erased bank (" + what(shown()) + ")");
	}
}

int main()
{
	try
	{
		setUp();
		testSweep();
		if(!early || !late) check(false, "the sweep found no early or no late place");
		else
		{
			testLateSet();
			testClear(true);
			testClear(false);
			testLateChange();
			testCpuRead(true);
			testCpuRead(false);
			testNoChange();
			testStreetFighterAlpha();
		}
	}
	catch(const std::exception& e)
	{
		std::printf("FAIL %s\n", e.what());
		return 1;
	}
	std::printf("%d failures\n", failures);
	return failures ? 1 : 0;
}
