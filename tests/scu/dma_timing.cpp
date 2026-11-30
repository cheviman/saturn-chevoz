/**
 *    Name:         dma_timing.cpp
 *    Description:  The SCU DMA's time (#326): a transfer ends, and raises its end interrupt, when it has made
 *                  its writes, one a cycle, a 16-bit word on the B-bus and a long word elsewhere (SCU User's
 *                  Manual p. 43, Figure 2.1 p. 16; the best case, system_bus.cpp says why); a level started
 *                  while another runs waits on standby and runs after it (p. 47; Sega's SCU bulletin, item 22);
 *                  a bus without the system clock ends it at once. And the DMA status register (#346): while a
 *                  level's transfer runs DSTA shows it in operation, and a level started behind it on standby
 *                  (Figure 3.13, pp. 48-49). A save state keeps the transfers in flight (#264), and DSTA with them.
 *    Version:      0.3.0
 *    Created:      29-11-2026
 *    Modified:     30-11-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "scheduler/scheduler.h"
#include "machine/state_io.h"

#include <cstdint>
#include <cstdio>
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
	// The DMA status register (Figure 3.13, pp. 48-49): a level's operation and standby flags
	constexpr uint32_t OFF_DSTA = 0x7C;
	constexpr uint32_t DSTA_D0MV = 1u << 4, DSTA_D1MV = 1u << 8, DSTA_D1WT = 1u << 9;
	constexpr uint32_t AD_NORMAL = 0x101;    // read add 4, write add 2: "the address add value indicated in normal DMA" (p. 21)
	constexpr uint32_t MD_START = 0x7;       // direct mode, start factor 111B (p. 163)
	constexpr uint32_t EN_GO = 0x101;        // enable and start (Figure 3.9, p. 45)
	constexpr uint32_t IST_BIT_L0 = 11, IST_BIT_L1 = 10, IST_BIT_L2 = 9;   // Table 2.1, p. 27

	// Where the transfers go (Figure 1.3, p. 4)
	constexpr uint32_t SRC = 0x06001000;     // work RAM-H
	constexpr uint32_t DST_VRAM = 0x05C00000;   // VDP1 VRAM, on the B-bus: a write a 16-bit word (p. 43)
	constexpr uint32_t DST_WRAM = 0x06008000;   // work RAM-H: a write a long word (Figure 2.1, p. 16)
	constexpr uint32_t BYTES = 0x100;
	constexpr uint32_t BYTES_SHORT = 0x40;
	constexpr uint32_t WORD = 2, LONG = 4;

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

		void start(int level, uint32_t dst, uint32_t bytes)
		{
			const uint32_t base = SCU_BASE + static_cast<uint32_t>(level) * LEVEL_STRIDE;
			bus->writeLong(base + OFF_R, SRC);
			bus->writeLong(base + OFF_W, dst);
			bus->writeLong(base + OFF_C, bytes);
			bus->writeLong(base + OFF_AD, AD_NORMAL);
			bus->writeLong(base + OFF_MD, MD_START);
			bus->writeLong(base + OFF_EN, EN_GO);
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
		r.start(0, DST_WRAM, BYTES);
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
	// A state saved with one transfer running and one on standby (#264), loaded into a machine just powered on: both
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
		// DSTA is read from the same transfers (#346): the loaded machine shows what the saved one did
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
	// DSTA (#346): a level's transfer is in operation from its start to the cycle before its end, and stopped at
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
	return g_fail ? 1 : 0;
}
