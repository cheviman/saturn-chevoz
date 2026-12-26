/**
 *    Name:         dsp_time.cpp
 *    Description:  The SCU DSP's program takes its time on the system clock (#224): a command every two SH-2 cycles
 *                  ("DSP operates at half the frequency of the main CPU... one step takes about 70 nsec", SCU User's
 *                  Manual, ST-097-R5, chapter 1). While it runs EX reads 1, and T0 while its DMA moves words (Table
 *                  4.6, p. 87); the end interrupt and EX's fall come on END's cycle; a program with no END runs until
 *                  the CPU stops it. The cycle counts are arithmetic on those pages: the commands run, two cycles each
 *                  (LPS repeats the next command LOP + 1 times, p. 155), and a DMA's long words at the SCU DMA's best
 *                  case, a cycle a write, two writes a long word to the B-bus (not measured: #210). The control: the
 *                  native before #224 ran the whole program at the PPAF write, so it reads EX 0 at once.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
*/
#include "system_bus/system_bus.h"
#include "scheduler/scheduler.h"
#include "scu/scu.h"
#include "machine/state_io.h"

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <string>

namespace
{
	bool g_fail = false;

	// SCU registers: IMS, IST (Table 3.1, p. 40; Figure 3.22, p. 58), DSTA (Figure 3.13, pp. 48-49) and the DSP's ports
	// (3.3, pp. 50-54)
	constexpr uint32_t SCU_BASE = 0x25FE0000;
	constexpr uint32_t OFF_IMS = 0xA0, OFF_IST = 0xA4, OFF_DSTA = 0x7C;
	constexpr uint32_t OFF_PPAF = 0x80, OFF_PPD = 0x84, OFF_PDA = 0x88, OFF_PDD = 0x8C;
	constexpr uint32_t PPAF_LE = 1u << saturn::PCP_LE, PPAF_EX = 1u << saturn::PCP_EX, PPAF_T0 = 1u << saturn::PCP_T0;
	constexpr uint32_t PPAF_PC = 0xFF;
	constexpr uint32_t DSTA_DDMV = 1u << 0;
	constexpr uint32_t IST_DSP_END = 1u << 5;    // Table 2.1, p. 27

	// The commands (4.5): MVI Imm,[LOP] (Figure 4.6, p. 120), LPS (p. 153), ENDI (p. 156), JMP T0 (p. 141) and the
	// DMA D0,[M1] and [M1],D0 with an immediate count and add number 2 (Figure 4.8, p. 131)
	constexpr uint32_t NOP = 0x00000000;
	constexpr uint32_t MVI_LOP = 0xA8000000;
	constexpr uint32_t LPS = 0xE8000000;
	constexpr uint32_t ENDI = 0xF8000000;
	constexpr uint32_t JMP_T0 = 0xD3400000;
	constexpr uint32_t DMA_IN = 0xC0010100;
	constexpr uint32_t DMA_OUT = 0xC0011100;
	constexpr uint32_t MOV_RA0 = 0x00003604;     // MOV MC0,RA0
	constexpr uint32_t MOV_WA0 = 0x00003704;     // MOV MC0,WA0
	constexpr uint32_t MOV_0_CT0 = 0x00001C00;
	constexpr uint32_t MOV_0_CT1 = 0x00001D00;

	constexpr uint32_t WORK_RAM = 0x26001000;
	constexpr uint32_t VDP1_VRAM = 0x25C00000;

	constexpr int64_t STEP = 2;

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		saturn::Scheduler plan{};

		Rig()
		{
			bus->connectScheduler(&plan);
			bus->writeLong(SCU_BASE + OFF_IMS, 0);
			bus->writeLong(SCU_BASE + OFF_IST, 0);
		}

		// The program at 0, RAM0 from word 0, and started at cycle 0
		void start(std::initializer_list<uint32_t> program, std::initializer_list<uint32_t> ram0 = {})
		{
			bus->writeLong(SCU_BASE + OFF_PPAF, PPAF_LE);
			for(uint32_t w : program) bus->writeLong(SCU_BASE + OFF_PPD, w);
			bus->writeLong(SCU_BASE + OFF_PDA, 0);
			for(uint32_t w : ram0) bus->writeLong(SCU_BASE + OFF_PDD, w);
			bus->writeLong(SCU_BASE + OFF_PPAF, PPAF_LE | PPAF_EX);
		}

		void runTo(int64_t cycle)
		{
			while(plan.nextCycle() <= cycle)
			{
				plan.cycle = plan.nextCycle();
				int ev;
				while((ev = plan.takeExpired()) != -1)
					if(ev == saturn::EV_SCU_DSP) bus->scuDspEvent();
			}
			plan.cycle = cycle;
		}

		bool endIrq() const { return (bus->readLong(SCU_BASE + OFF_IST) & IST_DSP_END) != 0; }
		uint32_t ppaf() const { return bus->readLong(SCU_BASE + OFF_PPAF); }
		uint32_t dsta() const { return bus->readLong(SCU_BASE + OFF_DSTA); }
	};

	void report(const std::string& name, bool ok, const std::string& msg)
	{
		if(ok) printf("PASS %s\n", name.c_str());
		else
		{
			printf("FAIL %s: %s\n", name.c_str(), msg.c_str());
			g_fail = true;
		}
	}

	std::string state(const Rig& r)
	{
		char s[96];
		std::snprintf(s, sizeof s, "at cycle %lld PPAF %08X, end interrupt %d", static_cast<long long>(r.plan.cycle), r.ppaf(),
			r.endIrq() ? 1 : 0);
		return s;
	}

	// The program is running one cycle before `end`, and has ended with its interrupt at it
	void endsAt(const std::string& name, Rig& r, int64_t end)
	{
		r.runTo(end - 1);
		const bool before = (r.ppaf() & PPAF_EX) != 0 && !r.endIrq();
		const std::string at = state(r);
		r.runTo(end);
		// The interrupt read first, before any port read brings the program up: its event raised it
		const bool irq = r.endIrq();
		const bool after = irq && (r.ppaf() & PPAF_EX) == 0;
		report(name, before && after, at + "; " + state(r));
	}
}

int main()
{
	// A loop of N commands: MVI, LPS, the repeated NOP N times, ENDI
	{
		constexpr uint32_t N = 1000;
		Rig r;
		r.start({ MVI_LOP | (N - 1), LPS, NOP, ENDI });
		endsAt("loop_of_commands", r, (N + 3) * STEP);
	}
	// The same, longer than any look ahead of the bus's, and the PC read while it runs
	{
		constexpr uint32_t N = 4000;
		Rig r;
		r.start({ MVI_LOP | (N - 1), LPS, NOP, ENDI });
		endsAt("loop_of_commands_long", r, (N + 3) * STEP);
	}
	// A program with no END runs on, its PC going round the program RAM, until the CPU writes EX 0
	{
		Rig r;
		r.start({});
		constexpr int64_t LONG_RUN = 1000000;
		r.runTo(LONG_RUN);
		const uint32_t ppaf = r.ppaf();
		report("no_end_runs_on", (ppaf & PPAF_EX) != 0 && (ppaf & PPAF_PC) == 0 && !r.endIrq(), state(r));
		r.bus->writeLong(SCU_BASE + OFF_PPAF, 0);
		r.runTo(LONG_RUN * 2);
		report("no_end_stopped", (r.ppaf() & PPAF_EX) == 0 && r.plan.nextCycle() == INT64_MAX, state(r));
	}
	// A DMA of 64 long words from work RAM-H: T0 and DDMV from its command's end for 64 cycles, the program's JMP T0 loop
	// round until then (the DMA ends at 8 + 64 = 72, where a JMP starts), then JMP, its slot and ENDI: 78
	{
		Rig r;
		r.start({ MOV_0_CT0, MOV_RA0, MOV_0_CT1, DMA_IN | 64, JMP_T0 | 4, NOP, ENDI }, { WORK_RAM >> 2 });
		const int64_t dmaAt = 4 * STEP, dmaEnd = dmaAt + 64;
		r.runTo(dmaAt);
		report("dma_sets_t0", (r.ppaf() & PPAF_T0) != 0 && (r.dsta() & DSTA_DDMV) != 0, state(r));
		r.runTo(dmaEnd - 1);
		report("dma_holds_t0", (r.ppaf() & PPAF_T0) != 0 && (r.dsta() & DSTA_DDMV) != 0, state(r));
		r.runTo(dmaEnd);
		report("dma_drops_t0", (r.ppaf() & PPAF_T0) == 0 && (r.dsta() & DSTA_DDMV) == 0, state(r));
		endsAt("dma_in_then_end", r, dmaEnd + 3 * STEP);
	}
	// 16 long words to VDP1 VRAM take 32 cycles, two writes each. END does not wait for them: T0 stays past EX
	{
		Rig r;
		r.start({ MOV_0_CT0, MOV_WA0, MOV_0_CT1, DMA_OUT | 16, ENDI }, { VDP1_VRAM >> 2 });
		const int64_t dmaEnd = 4 * STEP + 32;
		endsAt("dma_out_end_first", r, 5 * STEP);
		report("dma_t0_past_end", (r.ppaf() & PPAF_T0) != 0, state(r));
		r.runTo(dmaEnd - 1);
		report("dma_out_holds_t0", (r.ppaf() & PPAF_T0) != 0, state(r));
		r.runTo(dmaEnd);
		report("dma_out_drops_t0", (r.ppaf() & PPAF_T0) == 0 && (r.dsta() & DSTA_DDMV) == 0, state(r));
	}
	// A second DMA command waits for the first: it starts at the first's end
	{
		Rig r;
		r.start({ MOV_0_CT0, MOV_RA0, MOV_0_CT1, DMA_IN | 64, DMA_IN | 8, ENDI }, { WORK_RAM >> 2 });
		endsAt("second_dma_waits", r, 4 * STEP + 64 + 2 * STEP);
	}
	// A state saved in the middle of a program and of its DMA goes on to the same cycle
	{
		Rig saved;
		saved.start({ MOV_0_CT0, MOV_RA0, MOV_0_CT1, DMA_IN | 64, JMP_T0 | 4, NOP, ENDI }, { WORK_RAM >> 2 });
		saved.runTo(30);
		saturn::StateIo out;
		saved.plan.serialize(out);
		saved.bus->serialize(out);
		saved.bus->scuDsp->serialize(out);

		Rig loaded;
		saturn::StateIo in(out.data);
		loaded.plan.serialize(in);
		loaded.bus->serialize(in);
		loaded.bus->scuDsp->serialize(in);
		endsAt("state_goes_on", loaded, 8 + 64 + 3 * STEP);
	}
	if(g_fail)
	{
		printf("scu_dsp_time: failed\n");
		return 1;
	}
	printf("scu_dsp_time: the DSP's program and its DMA take their time\n");
	return 0;
}
