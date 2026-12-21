/**
 *    Name:         dma_end_held.cpp
 *    Description:  A level's end request held behind SR's mask (#314): the four rows the
 *                  console gave with saturn-fullset's sdk/tests/dma_list dma_stale 0.3.0 and 0.4.0 (US Model 2 + SAROO, 21-12-2026,
 *                  cheviman/saturn-fullset#863), on each of the three levels.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "sh2/sh2.h"
#include "scheduler/scheduler.h"
#include "scu/scu.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{
	// The SCU's registers, offsets from 25FE0000H, the cache-through address (the bulletin, item 05), long words
	constexpr uint32_t SCU_BASE = 0x25FE0000;
	constexpr uint32_t REG_IMS = 0xA0;    // Interrupt Mask Register (Figure 3.21, p. 57)
	constexpr uint32_t REG_IST = 0xA4;    // Interrupt Status Register (Figure 3.22, p. 58)
	constexpr uint32_t REG_DSTA = 0x7C;   // DMA status register (Figure 3.11, p. 47)
	// A level's set registers, 20H apart (Table 3.1, p. 40)
	constexpr uint32_t REG_D0R = 0x00;    // read address (Figure 3.1, p. 41)
	constexpr uint32_t REG_D0W = 0x04;    // write address (Figure 3.2, p. 41)
	constexpr uint32_t REG_D0C = 0x08;    // transfer byte number (Figure 3.3, p. 42)
	constexpr uint32_t REG_D0AD = 0x0C;   // address add value (Figure 3.5, p. 42)
	constexpr uint32_t REG_D0EN = 0x10;   // enable and start bits (Figure 3.9, p. 45)
	constexpr uint32_t REG_D0MD = 0x14;   // mode and start factor (Figure 3.10, p. 46)
	constexpr uint32_t DMA_STRIDE = 0x20; // the levels' set registers 20H apart (Table 3.1, p. 40)

	// The three levels' end request (Table 2.1, p. 27): dma0's bit 11, vector 0x4B, dma1's bit 10, vector 0x4A,
	// dma2's bit 9, vector 0x49
	struct Lvl
	{
		uint32_t bit;
		uint32_t vec;
	};
	const Lvl LEVELS[3] = {
		{ 11, 0x4B },   // dma0
		{ 10, 0x4A },   // dma1
		{ 9,  0x49 },   // dma2
	};

	// DSTA's busy bits of level L: DxMV in operation and DxWT on standby (Figure 3.11, p. 47)
	constexpr uint32_t DSTA_BUSY(uint32_t L)
	{
		return 0x30u << (4 * L);
	}

	// IMS (Figure 3.21, p. 57): 1 masks. Its initial value, 0000BFFFH, masks everything but bit 14; the console's
	// disc ran with 0000A1FC (dma_stale's "ims 0000A1FC"), which leaves the three DMA ends unmasked
	constexpr uint32_t IMS_INIT = 0xBFFF;
	constexpr uint32_t IMS_DISC = 0x0000A1FC;

	// The copies (dma_stale's two): from VDP1 VRAM to work RAM-H, the manual's normal add value 101H (p. 21),
	// DxMD 7 (factor 111B), DxEN enable and start (p. 45)
	constexpr uint32_t DMA_SRC_ADDR = 0x05C01000;
	constexpr uint32_t DMA_DST_ADDR = 0x06004000;
	constexpr uint32_t DMA_AD = 0x101;
	constexpr uint32_t DMA_MD = 7;
	constexpr uint32_t DMA_EN = 0x101;
	constexpr uint32_t FIRST_BYTES = 16;      // dma_stale's short copy
	constexpr uint32_t LONG_BYTES = 0x800;    // dma_stale's 2 KB copy

	// The master SH-2 run on the program in work RAM-H for the cases: its vector table at the RAM's start, the
	// program and the handler apart (test choices). SR's I3-I0 are bits 7-4 (SH7604 manual, 2.2.2): 0 takes
	// every level, F holds them all.
	constexpr uint32_t CPU_VBR = 0x06000000;
	constexpr uint32_t CPU_PROGRAM = 0x06001000;
	constexpr uint32_t CPU_HANDLER = 0x06002000;
	constexpr uint32_t CPU_STACK = 0x06003000;   // R15: an entry pushes SR and PC there
	constexpr uint16_t OP_BRA_SELF = 0xAFFE;  // BRA's target is PC+4+disp*2, so disp -2 is itself
	constexpr uint16_t OP_NOP = 0x0009;
	constexpr uint16_t OP_RTE = 0x002B;
	constexpr uint16_t OP_ADD_1_R1 = 0x7101;  // the handler counts its own entries in R1, which nothing else uses
	constexpr uint32_t SR_OPEN = 0x00;
	constexpr uint32_t SR_HOLD_ALL = 0xF0;
	constexpr uint32_t VECTOR_BYTES = 4;
	constexpr int STEPS = 64;

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		saturn::Scheduler plan{};
		saturn::Sh2 cpu{*bus, "master"};
		uint32_t ims = IMS_INIT;   // the IMS value the case wrote last
		int entries = 0;           // how many times the CPU entered CPU_HANDLER, by its R1

		Rig()
		{
			bus->connectCpu(&cpu);
			bus->connectScheduler(&plan);
		}

		void reg(uint32_t off, uint32_t v)
		{
			bus->writeLong(SCU_BASE + off, v);
		}

		void setIms(uint32_t v)
		{
			ims = v;
			reg(REG_IMS, v);
		}

		// The CPU at CPU_PROGRAM on a loop on itself, the handler at CPU_HANDLER, I3-I0 as given, and
		// CPU_HANDLER at each of the three levels' vectors. The program is a loop on itself so that the run stops
		// only on the STEPS count: an RTE returns to the loop, never past it
		void cpuReady(uint32_t sr)
		{
			bus->writeWord(CPU_PROGRAM, OP_BRA_SELF);
			bus->writeWord(CPU_PROGRAM + 2, OP_NOP);
			bus->writeWord(CPU_HANDLER, OP_ADD_1_R1);
			bus->writeWord(CPU_HANDLER + 2, OP_RTE);
			bus->writeWord(CPU_HANDLER + 4, OP_NOP);
			for(const auto &l : LEVELS)
				bus->writeLong(CPU_VBR + l.vec * VECTOR_BYTES, CPU_HANDLER);
			cpu.vbr = CPU_VBR;
			cpu.pc = CPU_PROGRAM;
			cpu.r[15] = CPU_STACK;
			cpu.sr = sr;
			cpu.invalidateFetch();
		}

		// The level's copy set up and started; the clock is not run, so the level stays busy until the case runs
		// the events itself
		void start(uint32_t L, uint32_t bytes)
		{
			const uint32_t base = L * DMA_STRIDE;
			reg(REG_D0R + base, DMA_SRC_ADDR);
			reg(REG_D0W + base, DMA_DST_ADDR);
			reg(REG_D0C + base, bytes);
			reg(REG_D0AD + base, DMA_AD);
			reg(REG_D0MD + base, DMA_MD);
			reg(REG_D0EN + base, DMA_EN);
		}

		bool busy(uint32_t L) const
		{
			return (bus->readLong(SCU_BASE + REG_DSTA) & DSTA_BUSY(L)) != 0;
		}

		// STEPS steps. The IMS write at each entry stands for the BIOS dispatcher's, which writes IMS as it
		// enters (Janus's handlers are set through it): the case's own IMS value is written again so that the
		// request is not left masked behind the entry
		void run(int n)
		{
			for(int i = 0; i < n; i++)
			{
				cpu.step();
				if(cpu.r[1] != entries)
				{
					entries = cpu.r[1];
					reg(REG_IMS, ims);
				}
			}
		}

		void runEvents()
		{
			while(plan.nextCycle() != INT64_MAX)
			{
				plan.cycle = plan.nextCycle();
				int ev;
				while((ev = plan.takeExpired()) != -1)
				{
					if(ev == saturn::EV_SCU_DMA) bus->scuDmaEvent();
					else if(ev == saturn::EV_SCU_TIMER1) bus->scuTimer1Zero();
				}
			}
		}

		uint32_t readIst() const
		{
			return bus->readLong(SCU_BASE + REG_IST);
		}

		bool istBit(uint32_t bit) const
		{
			return (readIst() >> bit) & 1;
		}
	};

	bool g_fail = false;

	void report(const char *name, bool ok, const std::string &msg)
	{
		if(ok)
			printf("ok %s\n", name);
		else
		{
			printf("FAIL %s: %s\n", name, msg.c_str());
			g_fail = true;
		}
	}

	std::string hex32(uint32_t v)
	{
		char buf[16];
		snprintf(buf, sizeof(buf), "0x%08X", v);
		return buf;
	}
}
int main()
{
	for(uint32_t L = 0; L < 3; L++)
	{
		char name[64];

		// Case 1, raw_open: one 2 KB copy with SR as it is, its end taken once (row 1)
		{
			Rig rig;
			snprintf(name, sizeof(name), "raw_open_L%u", L);
			rig.setIms(IMS_DISC);
			rig.cpuReady(SR_OPEN);
			rig.start(L, LONG_BYTES);
			rig.runEvents();
			rig.run(STEPS);
			bool ok = rig.entries == 1;
			char msg[256];
			snprintf(msg, sizeof(msg), "expected entries 1, got %d", rig.entries);
			report(name, ok, msg);
		}

		// Case 2, raw_held: SR 15 until the copy stops, then down, the end taken once (row 2)
		{
			Rig rig;
			snprintf(name, sizeof(name), "raw_held_L%u", L);
			rig.setIms(IMS_DISC);
			rig.cpuReady(SR_HOLD_ALL);
			rig.start(L, LONG_BYTES);
			rig.runEvents();
			rig.run(STEPS);
			bool held = rig.entries == 0;
			char msg[256];
			snprintf(msg, sizeof(msg), "expected entries 0 under SR %s, got %d", hex32(SR_HOLD_ALL).c_str(), rig.entries);
			if(!held)
			{
				report(name, false, msg);
				continue;
			}
			rig.cpu.sr = SR_OPEN;
			rig.run(STEPS);
			bool ok = rig.entries == 1;
			snprintf(msg, sizeof(msg), "expected entries 1 after SR %s, got %d", hex32(SR_OPEN).c_str(), rig.entries);
			report(name, ok, msg);
		}

		// Case 3, ist_hidden: under SR 15 with its end unmasked, IST never shows the request (row 3, pending 0 of 600)
		{
			Rig rig;
			snprintf(name, sizeof(name), "ist_hidden_L%u", L);
			rig.setIms(IMS_DISC);
			rig.cpuReady(SR_HOLD_ALL);
			rig.start(L, FIRST_BYTES);
			rig.runEvents();
			rig.run(STEPS);
			bool ok = !rig.istBit(LEVELS[L].bit) && rig.entries == 0;
			char msg[256];
			snprintf(msg, sizeof(msg), "expected IST bit %u clear and entries 0, got IST bit %d and entries %d",
				LEVELS[L].bit, (int)rig.istBit(LEVELS[L].bit), rig.entries);
			report(name, ok, msg);
		}

		// Case 4, ist_hidden_control: the control writes IMS to unmask the end right before the copy (row 3's
		// control, pending 0/20)
		{
			Rig rig;
			snprintf(name, sizeof(name), "ist_hidden_control_L%u", L);
			rig.setIms(IMS_INIT);
			rig.cpuReady(SR_HOLD_ALL);
			rig.setIms(IMS_DISC);
			rig.start(L, FIRST_BYTES);
			rig.runEvents();
			rig.run(STEPS);
			bool ok = !rig.istBit(LEVELS[L].bit);
			char msg[256];
			snprintf(msg, sizeof(msg), "expected IST bit %u clear, got %d", LEVELS[L].bit, (int)rig.istBit(LEVELS[L].bit));
			report(name, ok, msg);
		}

		// Case 5, next_transfer: the level runs on with the end held, and both ends are taken after it stops
		// (row 4, callback_busy 0, calls 2, 200/200 on each level)
		{
			Rig rig;
			snprintf(name, sizeof(name), "next_transfer_L%u", L);
			rig.setIms(IMS_DISC);
			rig.cpuReady(SR_HOLD_ALL);
			rig.start(L, FIRST_BYTES);
			rig.runEvents();
			rig.run(STEPS);
			rig.start(L, LONG_BYTES);
			rig.cpu.sr = SR_OPEN;
			rig.run(STEPS);
			bool running = rig.busy(L);
			char msg[256];
			snprintf(msg, sizeof(msg), "expected the level busy with the clock not run, got DSTA %s",
				hex32(rig.bus->readLong(SCU_BASE + REG_DSTA)).c_str());
			if(!running)
			{
				report(name, false, msg);
				continue;
			}
			if(rig.entries != 0)
			{
				snprintf(msg, sizeof(msg), "expected entries 0 while the level runs, got %d", rig.entries);
				report(name, false, msg);
				continue;
			}
			rig.runEvents();
			rig.run(STEPS);
			bool ok = !rig.busy(L) && rig.entries == 2;
			snprintf(msg, sizeof(msg), "expected the level clear and entries 2, got DSTA %s and entries %d",
				hex32(rig.bus->readLong(SCU_BASE + REG_DSTA)).c_str(), rig.entries);
			report(name, ok, msg);
		}
	}
	return g_fail ? 1 : 0;
}
