/**
 *    Name:         dma_timing.cpp
 *    Description:  The SCU DMA's time (#126): a transfer ends, and raises its end interrupt, when it has made
 *                  its writes, one a cycle, a 16-bit word on the B-bus and a long word elsewhere (SCU User's
 *                  Manual p. 43, Figure 2.1 p. 16; the best case, system_bus.cpp says why); a level started
 *                  while another runs waits on standby and runs after it (p. 47; Sega's SCU bulletin, item 22);
 *                  a bus without the system clock ends it at once. And the DMA status register (#134): while a
 *                  level's transfer runs DSTA shows it in operation, and a level started behind it on standby
 *                  (Figure 3.13, pp. 48-49). A save state keeps the transfers in flight (#91), and DSTA with them.
 *                  The data moves as the time passes (#145): a transfer's last long word is not written at its
 *                  start, an indirect table's entry is read when the engine gets to it, and a table with no last
 *                  entry keeps the engine busy while the clock runs on through two fields, inside a time limit (the
 *                  code before #145 read 65,536 entries of 1 Mbyte in the instant it started, minutes, and fails it).
 *                  A level started three times in a row, each with its own registers, makes three transfers (X-Men's
 *                  title screen): the registers are taken at each start, not when the engine gets to it.
 *    Version:      0.4.5
 *    Created:      29-11-2026
 *    Modified:     16-12-2026 (#272: a transfer into work RAM-H takes Table 3.3's 102H, the B-bus 101H; 0.4.5: #280,
 *                  the hold cases mask the ends, so their IST bits stay with a master SH-2 on the bus)
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "scheduler/scheduler.h"
#include "sh2/sh2.h"
#include "machine/state_io.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <memory>
#include <string>

namespace
{
	bool g_fail = false;

	// SCU registers (Table 3.1, p. 40; Figures 3.1-3.9, pp. 41-45; DxMD p. 163; IST Figure 3.22, p. 58)
	constexpr uint32_t SCU_BASE = 0x25FE0000;
	constexpr uint32_t LEVEL_STRIDE = 0x20;
	constexpr uint32_t OFF_R = 0x00, OFF_W = 0x04, OFF_C = 0x08, OFF_AD = 0x0C, OFF_EN = 0x10, OFF_MD = 0x14;
	constexpr uint32_t OFF_IMS = 0xA0, OFF_IST = 0xA4;
	constexpr uint32_t IMS_MASK_ALL = 0xBFFF;   // IMS's initial value, every source masked (Figure 3.21, p. 57)
	// The DMA status register (Figure 3.13, pp. 48-49): a level's operation and standby flags
	constexpr uint32_t OFF_DSTA = 0x7C;
	constexpr uint32_t DSTA_D0MV = 1u << 4, DSTA_D1MV = 1u << 8, DSTA_D1WT = 1u << 9;
	// The add values (Tables 3.2 and 3.3, p. 43): read add 4 and the write add the destination takes, 2 bytes on the
	// B-bus, a 16-bit write each, and 4 elsewhere. With 101H into work RAM-H the console doesn't copy more than 4 bytes
	// whole (#272, spec/sgl/system.md).
	constexpr uint32_t AD_B_BUS = 0x101;
	constexpr uint32_t AD_WRAM_H = 0x102;
	constexpr uint32_t MD_START = 0x7;       // direct mode, start factor 111B (p. 163)
	constexpr uint32_t MD_INDIRECT = 0x01000000;   // DxMOD, bit 24: indirect mode (p. 163)
	constexpr uint32_t EN_GO = 0x101;        // enable and start (Figure 3.9, p. 45)
	constexpr uint32_t IST_BIT_L0 = 11, IST_BIT_L1 = 10, IST_BIT_L2 = 9;   // Table 2.1, p. 27

	// Where the transfers go (Figure 1.3, p. 4)
	constexpr uint32_t SRC = 0x06001000;     // work RAM-H
	constexpr uint32_t DST_VRAM = 0x05C00000;   // VDP1 VRAM, on the B-bus: a write a 16-bit word (p. 43)
	constexpr uint32_t DST_WRAM = 0x06008000;   // work RAM-H: a write a long word (Figure 2.1, p. 16)
	constexpr uint32_t SRC_B = 0x05C10000;      // VDP1 VRAM: the source of a transfer into work RAM-H, which from work RAM-H
	                                            // raises the DMA-illegal interrupt (#109, measured on the console)
	constexpr uint32_t BYTES = 0x100;
	constexpr uint32_t BYTES_SHORT = 0x40;
	constexpr uint32_t WORD = 2, LONG = 4;

	// #145: a transfer long enough to cross the engine's slices, an indirect table and the field the clock runs through
	constexpr uint32_t BYTES_LONG = 0x1000;
	constexpr uint32_t TABLE = 0x06010000;       // work RAM-H, zeros: entries of 1 Mbyte from 0 to 0, none the last
	constexpr uint32_t TABLE_ENTRY = 12, ENTRY_COUNT = 0, ENTRY_WRITE = 4, ENTRY_READ = 8;   // the bulletin, item 25
	constexpr uint32_t ENTRY_END = 0x80000000;   // the read address's bit 31: the table's last entry
	constexpr uint32_t SRC_OTHER = 0x05C13000;   // a second source, rewritten into the table after the start
	constexpr uint32_t DST_OTHER = 0x06009000;
	constexpr uint32_t PATTERN = 0xA5000000;     // source long word n holds PATTERN | n
	constexpr uint32_t PATTERN_OTHER = 0x5A5A5A5A;
	constexpr int64_t FIELD_CYCLES = 263 * 1708;   // a field, 263 lines of 1708 cycles (system_bus.h, measured)
	constexpr int64_t FIELDS = 2;
	constexpr auto ENDLESS_LIMIT = std::chrono::seconds(30);

	// A transfer's cycles: one a write (the bus's unit a cycle, the best case; system_bus.cpp's DMA section)
	constexpr int64_t cyclesOf(uint32_t writes)
	{
		return static_cast<int64_t>(writes);
	}

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		saturn::Scheduler plan{};

		explicit Rig(bool clock = true)
		{
			if(clock) bus->connectScheduler(&plan);
			bus->writeLong(SCU_BASE + OFF_IMS, 0);
			bus->writeLong(SCU_BASE + OFF_IST, 0);
		}

		void start(int level, uint32_t dst, uint32_t bytes, uint32_t mode = MD_START, uint32_t src = SRC,
			uint32_t ad = AD_B_BUS)
		{
			const uint32_t base = SCU_BASE + static_cast<uint32_t>(level) * LEVEL_STRIDE;
			bus->writeLong(base + OFF_R, src);
			bus->writeLong(base + OFF_W, dst);
			bus->writeLong(base + OFF_C, bytes);
			bus->writeLong(base + OFF_AD, ad);
			bus->writeLong(base + OFF_MD, mode);
			bus->writeLong(base + OFF_EN, EN_GO);
		}

		// The source's long words numbered, the destination's cleared
		void fill(uint32_t src, uint32_t dst, uint32_t bytes)
		{
			for(uint32_t i = 0; i < bytes; i += LONG)
			{
				bus->writeLong(src + i, PATTERN | (i / LONG));
				bus->writeLong(dst + i, 0);
			}
		}

		void entry(uint32_t at, uint32_t bytes, uint32_t dst, uint32_t src)
		{
			bus->writeLong(at + ENTRY_COUNT, bytes);
			bus->writeLong(at + ENTRY_WRITE, dst);
			bus->writeLong(at + ENTRY_READ, src);
		}

		// The clock to `cycle`, dispatching the SCU DMA's events due by then
		void runTo(int64_t cycle)
		{
			while(plan.nextCycle() <= cycle)
			{
				plan.cycle = plan.nextCycle();
				int ev;
				while((ev = plan.takeExpired()) != -1)
					if(ev == saturn::EV_SCU_DMA) bus->scuDmaEvent();
			}
			plan.cycle = cycle;
		}

		bool ist(uint32_t bit) const
		{
			return (bus->readLong(SCU_BASE + OFF_IST) >> bit) & 1;
		}

		uint32_t dsta() const
		{
			return bus->readLong(SCU_BASE + OFF_DSTA);
		}
	};

	void report(const char* name, bool ok, const std::string& msg)
	{
		if(ok) printf("PASS %s\n", name);
		else
		{
			printf("FAIL %s: %s\n", name, msg.c_str());
			g_fail = true;
		}
	}

	// A transfer's end lands at `end`: not raised the cycle before, raised at it
	void endsAt(const char* name, Rig& r, uint32_t bit, int64_t end)
	{
		r.runTo(end - 1);
		const bool before = r.ist(bit);
		r.runTo(end);
		const bool at = r.ist(bit);
		report(name, !before && at, "IST bit " + std::to_string(bit) + " at cycle " + std::to_string(end - 1) + " expected 0, got "
			+ std::to_string(before) + "; at " + std::to_string(end) + " expected 1, got " + std::to_string(at));
	}
}

int main()
{
	// A DMA to VDP1 VRAM ends when the B-bus has taken its words, one a cycle
	{
		Rig r;
		r.start(0, DST_VRAM, BYTES);
		endsAt("vdp1_vram_words", r, IST_BIT_L0, cyclesOf(BYTES / WORD));
	}
	// A DMA to work RAM-H ends when it has made its long words, one a cycle
	{
		Rig r;
		r.start(0, DST_WRAM, BYTES, MD_START, SRC_B, AD_WRAM_H);
		endsAt("wram_h_longs", r, IST_BIT_L0, cyclesOf(BYTES / LONG));
	}
	// A level started while another runs waits on standby and runs after it (p. 47; the bulletin, item 22): its end
	// is the first's end plus its own time
	{
		Rig r;
		r.start(0, DST_VRAM, BYTES);
		r.start(1, DST_VRAM, BYTES_SHORT);
		const int64_t first = cyclesOf(BYTES / WORD);
		r.runTo(first);
		const bool firstDone = r.ist(IST_BIT_L0), secondEarly = r.ist(IST_BIT_L1);
		report("standby_runs_after", firstDone && !secondEarly, "at the first's end level 0 expected 1, got "
			+ std::to_string(firstDone) + "; level 1 expected 0, got " + std::to_string(secondEarly));
		endsAt("standby_ends_after_its_time", r, IST_BIT_L1, first + cyclesOf(BYTES_SHORT / WORD));
	}
	// A state saved with one transfer running and one on standby (#91), loaded into a machine just powered on: both
	// end at their cycles there, and one started after the load waits for the engine as it would have
	{
		Rig saved;
		saved.start(0, DST_VRAM, BYTES);
		saved.start(1, DST_VRAM, BYTES_SHORT);
		const int64_t first = cyclesOf(BYTES / WORD);
		const int64_t second = first + cyclesOf(BYTES_SHORT / WORD);
		saved.runTo(first / 2);
		saturn::StateIo out;
		saved.plan.serialize(out);
		saved.bus->serialize(out);
		const uint32_t savedDsta = saved.dsta();
		saturn::StateIo again;
		saved.plan.serialize(again);
		saved.bus->serialize(again);
		report("dsta_read_changes_no_state", out.data == again.data, "the state after reading DSTA differs from the one before");

		Rig loaded;
		saturn::StateIo in(out.data);
		loaded.plan.serialize(in);
		loaded.bus->serialize(in);
		report("state_read_to_its_end", in.pos == in.data.size(), "read " + std::to_string(in.pos) + " of "
			+ std::to_string(in.data.size()) + " bytes");
		// DSTA is read from the same transfers (#134): the loaded machine shows what the saved one did
		const uint32_t loadedDsta = loaded.dsta();
		report("state_dsta", savedDsta == (DSTA_D0MV | DSTA_D1WT) && loadedDsta == savedDsta, "DSTA saved and loaded expected 528 and 528, got "
			+ std::to_string(savedDsta) + " and " + std::to_string(loadedDsta));
		loaded.start(2, DST_VRAM, BYTES_SHORT);
		endsAt("state_running_ends", loaded, IST_BIT_L0, first);
		endsAt("state_standby_ends", loaded, IST_BIT_L1, second);
		endsAt("state_started_after_waits", loaded, IST_BIT_L2, second + cyclesOf(BYTES_SHORT / WORD));
	}
	// A bus without the system clock (a rig without the scheduler) ends the transfer at once, as before
	{
		Rig r(false);
		r.start(0, DST_VRAM, BYTES);
		report("no_clock_ends_at_once", r.ist(IST_BIT_L0), "IST bit 11 expected 1 at once, got 0");
		report("no_clock_dsta_stopped", r.dsta() == 0, "DSTA expected 0, got " + std::to_string(r.dsta()));
	}
	// DSTA (#134): a level's transfer is in operation from its start to the cycle before its end, and stopped at
	// its end (Figure 3.13, pp. 48-49: a 0 bit while interrupting or operating confirms that the DMA
	// operation has stopped)
	{
		Rig r;
		const uint32_t idle = r.dsta();
		r.start(0, DST_VRAM, BYTES);
		const int64_t end = cyclesOf(BYTES / WORD);
		const uint32_t started = r.dsta();
		r.runTo(end - 1);
		const uint32_t before = r.dsta();
		r.runTo(end);
		const uint32_t at = r.dsta();
		report("dsta_in_operation", idle == 0 && started == DSTA_D0MV && before == DSTA_D0MV && at == 0,
			"DSTA idle, started, the cycle before the end, at the end expected 0, 16, 16, 0; got " + std::to_string(idle) + ", "
			+ std::to_string(started) + ", " + std::to_string(before) + ", " + std::to_string(at));
	}
	// A level started while another runs is on standby until the engine takes it, then in operation (p. 47)
	{
		Rig r;
		r.start(0, DST_VRAM, BYTES);
		r.start(1, DST_VRAM, BYTES_SHORT);
		const int64_t first = cyclesOf(BYTES / WORD);
		const uint32_t both = r.dsta();
		r.runTo(first);
		const uint32_t second = r.dsta();
		r.runTo(first + cyclesOf(BYTES_SHORT / WORD));
		const uint32_t none = r.dsta();
		report("dsta_standby", both == (DSTA_D0MV | DSTA_D1WT) && second == DSTA_D1MV && none == 0,
			"DSTA with both started, at the first's end, at the second's expected 528, 256, 0; got " + std::to_string(both) + ", "
			+ std::to_string(second) + ", " + std::to_string(none));
	}
	// The data moves as the time passes (#145): at its start a transfer has written nothing of its end, halfway its
	// first long word is there and its last isn't, and at its end all of it
	{
		Rig r;
		r.fill(SRC_B, DST_WRAM, BYTES_LONG);
		r.start(0, DST_WRAM, BYTES_LONG, MD_START, SRC_B, AD_WRAM_H);
		const uint32_t lastOff = BYTES_LONG - LONG;
		const uint32_t lastWant = PATTERN | (lastOff / LONG);
		const uint32_t atStart = r.bus->readLong(DST_WRAM + lastOff);
		const int64_t end = cyclesOf(BYTES_LONG / LONG);
		r.runTo(end / 2);
		const uint32_t firstHalf = r.bus->readLong(DST_WRAM), lastHalf = r.bus->readLong(DST_WRAM + lastOff);
		r.runTo(end);
		const uint32_t lastEnd = r.bus->readLong(DST_WRAM + lastOff);
		report("data_moves_as_time_passes", atStart == 0 && firstHalf == PATTERN && lastHalf == 0 && lastEnd == lastWant,
			"the last long word at the start, the first and the last halfway, the last at the end expected 0, "
			+ std::to_string(PATTERN) + ", 0, " + std::to_string(lastWant) + "; got " + std::to_string(atStart) + ", "
			+ std::to_string(firstHalf) + ", " + std::to_string(lastHalf) + ", " + std::to_string(lastEnd));
		report("data_moves_ends_on_its_cycle", r.ist(IST_BIT_L0), "IST bit 11 expected 1 at the end, got 0");
	}
	// An indirect table's entry is read when the engine gets to it: one rewritten after the start, while the engine
	// makes the entry before it, is the one made
	{
		Rig r;
		r.fill(SRC_B, DST_WRAM, BYTES_LONG);
		r.bus->writeLong(SRC_OTHER, PATTERN_OTHER);
		r.bus->writeLong(DST_OTHER, 0);
		r.entry(TABLE, BYTES_LONG, DST_WRAM, SRC_B);
		r.entry(TABLE + TABLE_ENTRY, LONG, DST_OTHER, SRC_B | ENTRY_END);
		r.start(0, TABLE, 0, MD_INDIRECT | MD_START, SRC, AD_WRAM_H);
		r.entry(TABLE + TABLE_ENTRY, LONG, DST_OTHER, SRC_OTHER | ENTRY_END);
		const int64_t end = cyclesOf(BYTES_LONG / LONG) + cyclesOf(1);
		endsAt("indirect_two_entries_end", r, IST_BIT_L0, end);
		const uint32_t got = r.bus->readLong(DST_OTHER);
		report("indirect_entry_read_when_reached", got == PATTERN_OTHER, "the second entry's long word expected "
			+ std::to_string(PATTERN_OTHER) + " (the rewritten source), got " + std::to_string(got));
	}
	// A table with no last entry (cheviman/saturn-fullset#377's control at 0x05454545 read as zeros): the clock runs on through two fields,
	// the level stays in operation and its end never comes. The code before #145 read 65,536 entries of 1 Mbyte at the
	// start, for minutes: the time limit fails it.
	{
		auto endless = std::async(std::launch::async, []()
		{
			Rig r;
			r.start(0, TABLE, 0, MD_INDIRECT | MD_START);
			r.runTo(FIELDS * FIELD_CYCLES);
			return std::make_pair(r.dsta(), r.ist(IST_BIT_L0));
		});
		if(endless.wait_for(ENDLESS_LIMIT) != std::future_status::ready)
		{
			report("endless_table_clock_runs_on", false, "two fields not reached in " + std::to_string(ENDLESS_LIMIT.count()) + " s");
			std::fflush(stdout);
			std::_Exit(1);   // the transfer can't be stopped from here
		}
		const auto got = endless.get();
		report("endless_table_clock_runs_on", got.first == DSTA_D0MV && !got.second,
			"after two fields DSTA and IST bit 11 expected 16 and 0, got " + std::to_string(got.first) + " and "
			+ std::to_string(got.second));
	}
	// Level 0 started three times with no time between, each start with its own source and destination, as X-Men:
	// Children of the Atom does on its title screen: the second and third wait on standby, and each makes its own
	// transfer. Read when the engine gets to them, the second took the third's registers and its data never came.
	{
		Rig r;
		constexpr uint32_t SRC_THIRD = 0x05C15000, DST_THIRD = 0x0600A000;
		r.fill(SRC_B, DST_WRAM, BYTES);
		r.fill(SRC_OTHER, DST_OTHER, BYTES);
		r.fill(SRC_THIRD, DST_THIRD, BYTES);
		r.bus->writeLong(SRC_OTHER, PATTERN_OTHER);
		r.start(0, DST_WRAM, BYTES, MD_START, SRC_B, AD_WRAM_H);
		r.start(0, DST_OTHER, BYTES, MD_START, SRC_OTHER, AD_WRAM_H);
		r.start(0, DST_THIRD, BYTES, MD_START, SRC_THIRD, AD_WRAM_H);
		r.runTo(3 * cyclesOf(BYTES / LONG) + 1);
		const uint32_t first = r.bus->readLong(DST_WRAM), second = r.bus->readLong(DST_OTHER),
			third = r.bus->readLong(DST_THIRD);
		report("level_restarted_keeps_each_start", first == PATTERN && second == PATTERN_OTHER && third == PATTERN,
			"the three destinations' first long words expected " + std::to_string(PATTERN) + ", "
			+ std::to_string(PATTERN_OTHER) + ", " + std::to_string(PATTERN) + "; got " + std::to_string(first) + ", "
			+ std::to_string(second) + ", " + std::to_string(third));
	}
	// An indirect entry the engine can't make holds it and the master (#109): on the console an indirect work RAM-L read
	// to VDP2 VRAM (disc 0.3.0's lwr-in) and an indirect work RAM-H to work RAM-H (0.4.0's i-in) never let the CPU out
	// of its wait, its back colour the one it wrote before DxGO. The held level stays in operation, the one started
	// behind it on standby never begins, nothing is written, no interrupt comes, and the master stops; the same table
	// with a work RAM-H source to VDP2 VRAM (made on the console, 0.3.0's and 0.4.0's c-in) ends and leaves the master
	// running.
	{
		constexpr uint32_t WRAM_L_SRC = 0x00280000;   // work RAM-L, as the disc's lwr-in
		constexpr uint32_t VDP2_DST = 0x05E10000;     // VDP2 VRAM, as the disc's
		constexpr uint32_t WRAM_H_DST = DST_WRAM;     // work RAM-H, as the disc's i-in
		constexpr uint32_t IST_BIT_ILLEGAL = 12;      // Table 2.1, p. 27
		struct HoldCase { const char* name; uint32_t src, dst; bool refused; };
		const HoldCase cases[] = {
			{"indirect_refused_entry_holds", WRAM_L_SRC, VDP2_DST, true},
			{"indirect_wramh_to_wramh_holds", SRC, WRAM_H_DST, true},
			{"indirect_made_entry_control", SRC, VDP2_DST, false},
		};
		for(const HoldCase& c : cases)
		{
			Rig r;
			saturn::Sh2 cpu{*r.bus, "master"};
			r.bus->connectCpu(&cpu);
			// The ends masked: with the master on the bus, the SCU would pass an unmasked end to it and its IST bit
			// would read 0 (#280). The bits are this case's probe of the levels' ends, not what it asks.
			r.bus->writeLong(SCU_BASE + OFF_IMS, IMS_MASK_ALL);
			r.fill(c.src, c.dst, BYTES_SHORT);
			r.entry(TABLE, BYTES_SHORT, c.dst, c.src | ENTRY_END);
			r.start(0, TABLE, 0, MD_INDIRECT | MD_START);
			r.start(1, DST_VRAM, BYTES_SHORT);
			r.runTo(FIELD_CYCLES);
			const uint32_t got = r.bus->readLong(c.dst), dsta = r.dsta();
			const bool end0 = r.ist(IST_BIT_L0), end1 = r.ist(IST_BIT_L1), ill = r.ist(IST_BIT_ILLEGAL);
			const std::string seen = std::to_string(got) + ", " + std::to_string(end0) + ", " + std::to_string(end1)
				+ ", " + std::to_string(ill) + ", " + std::to_string(dsta) + ", " + std::to_string(cpu.halted);
			if(c.refused)
				report(c.name, got == 0 && !end0 && !end1 && !ill && dsta == (DSTA_D0MV | DSTA_D1WT) && cpu.halted,
					"the destination, the ends of levels 0 and 1, the illegal bit, DSTA and the master halted expected "
					"0, 0, 0, 0, 528, 1; got " + seen);
			else
				report(c.name, got == PATTERN && end0 && end1 && !ill && dsta == 0 && !cpu.halted,
					"the destination, the ends of levels 0 and 1, the illegal bit, DSTA and the master halted expected "
					+ std::to_string(PATTERN) + ", 1, 1, 0, 0, 0; got " + seen);
		}
	}
	return g_fail ? 1 : 0;
}
