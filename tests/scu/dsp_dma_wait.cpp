/**
 *    Name:         dsp_dma_wait.cpp
 *    Description:  The SCU DSP's DMA waits for the SCU's DMA engine (#250). The DSP's DMA is a channel of the same
 *                  controller as levels 2-0 (SCU User's Manual 1.1, pp. 2-3) with its own standby flag in DSTA
 *                  (Figure 3.13, pp. 48-49): a DSP program started while a level's transfer runs reads, with its DMA,
 *                  what the level has written by its end, and ends after it; while it waits T0 is set (Table 4.6, p.
 *                  87) and DSTA shows the DSP's DMA on standby. The boot ROM 1.003 copies a level 0's VRAM into
 *                  sound RAM this way, 64 cycles after the level's start, and its power-on sound's first lap was
 *                  silent while the DSP's DMA read the VRAM before the level wrote it. Controls: with the engine
 *                  free, the program ends in its own time, and on a bus without the system clock it runs whole at its
 *                  start; a state saved while the DSP waits ends the same way loaded. Since #224 a command takes two
 *                  SH-2 cycles (SCU User's Manual, chapter 1): the DMA command is reached after the three before it,
 *                  and ENDI comes a command after the DMA's.
 *    Version:      0.2.0
 *    Created:      10-12-2026
 *    Modified:     26-12-2026 (#224)
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "scheduler/scheduler.h"
#include "scu/scu.h"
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
	constexpr uint32_t OFF_R = 0x00, OFF_W = 0x04, OFF_C = 0x08, OFF_AD = 0x0C, OFF_EN = 0x10, OFF_MD = 0x14;
	constexpr uint32_t OFF_IMS = 0xA0, OFF_IST = 0xA4;
	constexpr uint32_t AD_NORMAL = 0x101;    // read add 4, write add 2 (p. 21)
	constexpr uint32_t MD_START = 0x7;       // direct mode, start factor 111B (p. 163)
	constexpr uint32_t EN_GO = 0x101;        // enable and start (Figure 3.9, p. 45)
	// The DMA status register (Figure 3.13, pp. 48-49): level 0 in operation, the DSP's DMA on standby
	constexpr uint32_t OFF_DSTA = 0x7C;
	constexpr uint32_t DSTA_D0MV = 1u << 4, DSTA_DDWT = 1u << 1, DSTA_DDMV = 1u << 0;
	// The DSP's ports (3.3, pp. 50-54): program control, program RAM data, data RAM address and data
	constexpr uint32_t OFF_PPAF = 0x80, OFF_PPD = 0x84, OFF_PDA = 0x88, OFF_PDD = 0x8C;
	constexpr uint32_t PPAF_LE = 1u << saturn::PCP_LE;    // load the P field (0) into the program counter
	constexpr uint32_t PPAF_START = PPAF_LE | (1u << saturn::PCP_EX);
	constexpr uint32_t PPAF_EX = 1u << saturn::PCP_EX, PPAF_T0 = 1u << saturn::PCP_T0;
	// The DSP's end interrupt (Table 2.1, p. 27)
	constexpr uint32_t IST_BIT_DSP = 5, IST_BIT_L0 = 11;

	// Level 0 copies numbered long words from work RAM-H into VDP1 VRAM (Figure 1.3, p. 4), a 16-bit word a cycle
	// on the B-bus (dma_timing.cpp): BYTES / 2 cycles
	constexpr uint32_t SRC = 0x06001000;
	constexpr uint32_t DST_VRAM = 0x05C00000;
	constexpr uint32_t BYTES = 0x100;
	constexpr uint32_t WORD = 2, LONG = 4;
	constexpr int64_t LEVEL_END = BYTES / WORD;
	constexpr uint32_t PATTERN = 0xA5000000;     // source long word n holds PATTERN | n
	constexpr uint32_t OLD = 0x0BAD0000;         // what VRAM long word n held before the level, OLD | n

	// The DSP's program, the boot ROM 1.003's first commands and its copy's DMA (4.5, pp. 92-157):
	// MOV 0,CT0; MOV MC0,RA0 (RA0 from data RAM bank 0, word 0); MOV 0,CT1; DMA D0,MC1,16 with add 010B, the
	// B-bus's (the bulletin's item 27); ENDI
	constexpr uint32_t DSP_RAM_BANK = 1;
	constexpr uint32_t DSP_LONGS = 16;
	constexpr uint32_t DSP_PROGRAM[] = {0x00001C00, 0x00003604, 0x00001D00, 0xC0010100 | DSP_LONGS, 0xF8000000};
	constexpr uint32_t DSP_READ_AT = 0x25C00000; // VDP1 VRAM through the cache-through mirror, as the boot ROM's
	constexpr uint32_t LONG_SHIFT = 2;           // RA0 counts long words (p. 87)
	constexpr int64_t STEP = 2;                  // a command's SH-2 cycles (chapter 1)
	constexpr int64_t AT_DMA = 4 * STEP;         // the DMA is the program's fourth command
	constexpr int64_t WHOLE = 5 * STEP;          // and ENDI its fifth

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		saturn::Scheduler plan{};

		explicit Rig(bool clock = true)
		{
			if(clock) bus->connectScheduler(&plan);
			bus->writeLong(SCU_BASE + OFF_IMS, 0);
			bus->writeLong(SCU_BASE + OFF_IST, 0);
			for(uint32_t i = 0; i < BYTES; i += LONG)
			{
				bus->writeLong(SRC + i, PATTERN | (i / LONG));
				bus->writeLong(DST_VRAM + i, OLD | (i / LONG));
			}
			bus->writeLong(SCU_BASE + OFF_PPAF, PPAF_LE);
			for(uint32_t w : DSP_PROGRAM) bus->writeLong(SCU_BASE + OFF_PPD, w);
			bus->writeLong(SCU_BASE + OFF_PDA, 0);
			bus->writeLong(SCU_BASE + OFF_PDD, DSP_READ_AT >> LONG_SHIFT);
		}

		void level0()
		{
			bus->writeLong(SCU_BASE + OFF_R, SRC);
			bus->writeLong(SCU_BASE + OFF_W, DST_VRAM);
			bus->writeLong(SCU_BASE + OFF_C, BYTES);
			bus->writeLong(SCU_BASE + OFF_AD, AD_NORMAL);
			bus->writeLong(SCU_BASE + OFF_MD, MD_START);
			bus->writeLong(SCU_BASE + OFF_EN, EN_GO);
		}

		void dsp()
		{
			bus->writeLong(SCU_BASE + OFF_PPAF, PPAF_START);
		}

		// The clock to `cycle`, dispatching the SCU DMA's events due by then
		void runTo(int64_t cycle)
		{
			while(plan.nextCycle() <= cycle)
			{
				plan.cycle = plan.nextCycle();
				int ev;
				while((ev = plan.takeExpired()) != -1)
				{
					if(ev == saturn::EV_SCU_DMA) bus->scuDmaEvent();
					if(ev == saturn::EV_SCU_DSP) bus->scuDspEvent();
				}
			}
			plan.cycle = cycle;
		}

		bool ist(uint32_t bit) const { return (bus->readLong(SCU_BASE + OFF_IST) >> bit) & 1; }
		uint32_t dsta() const { return bus->readLong(SCU_BASE + OFF_DSTA); }
		uint32_t ppaf() const { return bus->scuDsp->peekRegister(OFF_PPAF); }

		// What the DSP's DMA put in its data RAM: the long words it read, as `first | n`
		std::string read(uint32_t first) const
		{
			for(uint32_t n = 0; n < DSP_LONGS; n++)
			{
				const uint32_t got = bus->scuDsp->md[DSP_RAM_BANK][n];
				if(got != (first | n))
				{
					char msg[96];
					std::snprintf(msg, sizeof msg, "data RAM word %u is %08X, expected %08X", n, got, first | n);
					return msg;
				}
			}
			return "";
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

	std::string hex(uint32_t v)
	{
		char s[16];
		std::snprintf(s, sizeof s, "%08X", v);
		return s;
	}
}

int main()
{
	// The boot ROM 1.003's order: a level 0 into VRAM, then at once a DSP program whose DMA reads that VRAM. The DSP
	// waits at its DMA command, T0 set and DSTA's DDWT with level 0's D0MV; it reads the level's data and ends with it.
	{
		Rig r;
		r.level0();
		r.dsp();
		r.runTo(AT_DMA);
		const uint32_t ppaf = r.ppaf(), dsta = r.dsta();
		report("dsp_dma_waits_for_level", (ppaf & PPAF_EX) && (ppaf & PPAF_T0) && dsta == (DSTA_D0MV | DSTA_DDWT),
			"after the start PPAF " + hex(ppaf) + " (EX and T0 expected), DSTA " + hex(dsta) + " (expected "
			+ hex(DSTA_D0MV | DSTA_DDWT) + ")");
		// The DMA command goes at the level's end, and ENDI after it
		r.runTo(LEVEL_END + 2 * STEP - 1);
		const bool early = r.ist(IST_BIT_DSP) || !r.bus->scuDsp->executing();
		r.runTo(LEVEL_END + 2 * STEP);
		const uint32_t ist = r.bus->readLong(SCU_BASE + OFF_IST);
		const bool ended = !r.bus->scuDsp->executing();
		report("dsp_ends_with_level", !early && r.ist(IST_BIT_L0) && r.ist(IST_BIT_DSP) && ended
			// Its DMA of 16 long words goes on past ENDI: DDMV
			&& r.dsta() == DSTA_DDMV, "the DSP ended before two commands past the level's end, or not at them (IST " + hex(ist)
			+ ", DSTA " + hex(r.dsta()) + ")");
		const std::string got = r.read(PATTERN);
		report("dsp_dma_reads_level_data", got.empty(), got);
	}
	// Control: with the engine free the program ends after its five commands, having read what VRAM holds
	{
		Rig r;
		r.dsp();
		r.runTo(WHOLE);
		const std::string got = r.read(OLD);
		report("dsp_free_engine_runs_at_once", !r.bus->scuDsp->executing() && r.ist(IST_BIT_DSP) && got.empty(),
			got.empty() ? "the DSP did not end in its five commands" : got);
	}
	// Control: a bus without the system clock makes the level whole at its start, so the DSP reads its data at once
	{
		Rig r(false);
		r.level0();
		r.dsp();
		const std::string got = r.read(PATTERN);
		report("no_clock_runs_at_once", !r.bus->scuDsp->executing() && r.ist(IST_BIT_DSP) && got.empty(),
			got.empty() ? "the DSP did not end at its start" : got);
	}
	// A state saved while the DSP waits needs nothing new (#91): EX and T0 are in its control port. Loaded into
	// a machine just powered on, the DSP goes on at the level's end with the level's data.
	{
		Rig saved;
		saved.level0();
		saved.dsp();
		saved.runTo(LEVEL_END / 2);
		saturn::StateIo out;
		saved.plan.serialize(out);
		saved.bus->serialize(out);
		saved.bus->scuDsp->serialize(out);

		Rig loaded;
		saturn::StateIo in(out.data);
		loaded.plan.serialize(in);
		loaded.bus->serialize(in);
		loaded.bus->scuDsp->serialize(in);
		report("state_read_to_its_end", in.pos == in.data.size(), "read " + std::to_string(in.pos) + " of "
			+ std::to_string(in.data.size()) + " bytes");
		report("state_dsp_waits", loaded.bus->scuDsp->dmaWaiting() && loaded.dsta() == (DSTA_D0MV | DSTA_DDWT),
			"loaded: waiting " + std::to_string(loaded.bus->scuDsp->dmaWaiting()) + ", DSTA " + hex(loaded.dsta()));
		loaded.runTo(LEVEL_END + 2 * STEP);
		// Read without a port or DSTA, which would bring the program up by themselves: its event did it
		const std::string got = loaded.read(PATTERN);
		report("state_dsp_ends_with_level", !loaded.bus->scuDsp->executing() && loaded.ist(IST_BIT_DSP) && got.empty(),
			got.empty() ? "the loaded DSP did not end at the level's end" : got);
	}
	if(g_fail)
	{
		printf("scu_dsp_dma_wait: failed\n");
		return 1;
	}
	printf("scu_dsp_dma_wait: the DSP's DMA reads a level's data after its end, and runs at once with the engine free\n");
	return 0;
}
