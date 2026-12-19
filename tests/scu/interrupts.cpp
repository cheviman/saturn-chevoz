/**
 *    Name:         interrupts.cpp
 *    Description:  The SCU's interrupt controller: every source of Table 2.1 (p. 27) sets its IST bit and
 *                  requests its vector and level; the Interrupt Mask Register (IMS, Figure 3.21, p. 57)
 *                  masks requests and its bit 15 masks the A-bus; the Interrupt Status Register (IST,
 *                  Table 3.8, p. 59) resets on a 0 write and keeps on a 1 write; and the priorities are
 *                  the levels of Table 2.1 (p. 27). The SCU passing a request to the SH-2 at the IMS write that
 *                  unmasks it clears its IST bit, one passed at its rise keeps it until the SH-2 takes the request,
 *                  which clears it, a 0 written to IST leaves a request passed, and a source the SH-2 took is held
 *                  until IMS is written, as the console does (#280, over #107's bit cleared at the acknowledge and in
 *                  place of #98's request taken back by a 0 write). AIACK reads its bit 0 as written, and an A-bus request's arrival
 *                  takes it to 0, as the console's own CD block gives it (#204).
 *    Version:      0.2.2
 *    Created:      28-11-2026
 *    Modified:     17-12-2026 (0.2.2: #280, a rise's bit kept until the taking, as smpc_intback_when's console run);
 *                  16-12-2026 (0.2.0, 0.2.1: #280's cases, over 0.1.6); 15-12-2026 (0.1.6: AIACK as the console's own
 *                  CD block reads it, #204); 08-12-2026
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
	constexpr uint32_t REG_AIACK = 0xA8;  // A-Bus Interrupt Acknowledge (Figure 3.23, p. 61)
	// AIACK's bit 0 written 1 and 0 (Table 3.9, p. 61), and what the console read back (#204's scu_aiack 0.2.0)
	constexpr uint32_t AIACK_WRITE_VALID = 1;
	constexpr uint32_t AIACK_WRITE_INVALID = 0;
	constexpr uint32_t AIACK_READ_VALID = 1;
	constexpr uint32_t AIACK_READ_INVALID = 0;
	// The CD block's HIRQ_MASK and HIRQ with CMOK (bit 0) let through, and with nothing let through
	constexpr uint16_t CD_CMOK = 1;
	constexpr uint16_t CD_MASK_NONE = 0;
	constexpr uint32_t REG_T0C = 0x90;    // timer 0 compare (Figure 3.18, p. 55)
	constexpr uint32_t REG_T1S = 0x94;    // timer 1 set data (Figure 3.19, p. 55)
	constexpr uint32_t REG_T1MD = 0x98;   // timer 1 mode, bit 0 the timer enable (Figure 1.16, p. 11)
	constexpr uint32_t REG_D0R = 0x00;    // a level's read address (Figure 3.1, p. 41)
	constexpr uint32_t REG_D0W = 0x04;    // write address (Figure 3.2, p. 41)
	constexpr uint32_t REG_D0C = 0x08;    // transfer byte number (Figure 3.3, p. 42)
	constexpr uint32_t REG_D0AD = 0x0C;   // address add value (Figure 3.5, p. 42)
	constexpr uint32_t REG_D0EN = 0x10;   // enable and start bits (Figure 3.9, p. 45)
	constexpr uint32_t REG_D0MD = 0x14;   // mode and start factor (Figure 3.10, p. 46)
	constexpr uint32_t DMA_STRIDE = 0x20; // the levels' set registers 20H apart (Table 3.1, p. 40)

	// IMS (Figure 3.21, p. 57): 1 masks. Its initial value, 0000BFFFH, masks everything but bit 14; bit 15 masks
	// the sixteen A-bus interrupts; IMS has no bits 16-31
	constexpr uint32_t IMS_INIT = 0xBFFF;
	constexpr uint32_t IMS_NONE = 0;
	constexpr uint32_t IMS_ABUS = 0x8000;
	constexpr uint32_t IMS_ABUS_OPEN = IMS_INIT & ~IMS_ABUS;   // 3FFFH
	constexpr uint32_t IMS_ABUS_OPEN_HIGH_SET = 0xFFFF7FFF;    // bit 15 clear, bits 16-31 set

	// IST writes (Table 3.8, p. 59): 0 resets a bit, 1 keeps it
	constexpr uint32_t IST_RESET_ALL = 0;

	// Table 2.1, p. 27: each source's IST bit, vector and level
	struct Src
	{
		uint32_t bit;
		uint32_t vec;
		uint32_t lvl;
		const char *name;
	};
	const Src SOURCES[] = {
		{ 0,  0x40, 0xF, "vblank_in" },
		{ 1,  0x41, 0xE, "vblank_out" },
		{ 2,  0x42, 0xD, "hblank_in" },
		{ 3,  0x43, 0xC, "timer0" },
		{ 4,  0x44, 0xB, "timer1" },
		{ 5,  0x45, 0xA, "dsp_end" },
		{ 6,  0x46, 0x9, "sound_req" },
		{ 7,  0x47, 0x8, "smpc" },
		{ 9,  0x49, 0x6, "dma2" },
		{ 10, 0x4A, 0x6, "dma1" },
		{ 11, 0x4B, 0x5, "dma0" },
		{ 13, 0x4D, 0x2, "sprite_end" },
		{ 16, 0x50, 0x7, "ext00" },
	};
	constexpr size_t N_SRC = sizeof(SOURCES) / sizeof(SOURCES[0]);
	// The rows the cases use by name (Table 2.1, p. 27)
	constexpr uint32_t VBLANK_IN_BIT = 0, VBLANK_IN_VEC = 0x40, VBLANK_IN_LVL = 0xF;
	constexpr uint32_t VBLANK_OUT_BIT = 1, VBLANK_OUT_VEC = 0x41, VBLANK_OUT_LVL = 0xE;
	constexpr uint32_t HBLANK_IN_VEC = 0x42, HBLANK_IN_LVL = 0xD;
	constexpr uint32_t SPRITE_END_VEC = 0x4D, SPRITE_END_LVL = 0x2;
	constexpr uint32_t EXT_IST_BIT = 16, EXT_VEC = 0x50, EXT_LVL = 0x7;
	constexpr uint32_t MAX_LEVEL = 0xF;   // level F is the highest (p. 27)

	// Timer 0's row (Table 2.1, p. 27), for the acknowledge case (#107)
	constexpr uint32_t TIMER0_BIT = 3, TIMER0_VEC = 0x43;
	constexpr uint32_t TIMER0_SOURCE = 3;   // its index in SOURCES and fireSource
	constexpr uint32_t IMS_TIMER0_OPEN = IMS_INIT & ~(1u << TIMER0_BIT);
	constexpr uint32_t IST_KEEP_ALL_BUT_TIMER0 = ~(1u << TIMER0_BIT);   // FFFFFFF7H: a 0 resets timer 0's bit alone

	// The master SH-2 run on NOPs in work RAM-H for the acknowledge case: its vector table at the RAM's start, the
	// program and timer 0's handler apart (test choices). SR's I3-I0 are bits 7-4 (SH7604 manual, 2.2.2): 0 takes
	// every level, F holds them all.
	constexpr uint32_t CPU_VBR = 0x06000000;
	constexpr uint32_t CPU_PROGRAM = 0x06001000;
	constexpr uint32_t CPU_HANDLER = 0x06002000;
	constexpr uint32_t CPU_CODE_BYTES = 0x40;
	constexpr uint16_t OP_NOP = 0x0009;
	constexpr uint32_t SR_OPEN = 0x00;
	constexpr uint32_t SR_HOLD_ALL = 0xF0;
	constexpr uint32_t VECTOR_BYTES = 4;
	constexpr int STEPS = 4;

	// The IMS and IST values the cases write
	constexpr uint32_t IMS_VBLANK_IN_OPEN = IMS_INIT & ~(1u << VBLANK_IN_BIT);                           // BFFEH
	constexpr uint32_t IMS_VBLANKS_OPEN = IMS_INIT & ~((1u << VBLANK_IN_BIT) | (1u << VBLANK_OUT_BIT));   // BFFCH
	constexpr uint32_t IMS_VBLANK_IN_ONLY = 1u << VBLANK_IN_BIT;                                         // 0001H
	constexpr uint32_t IST_KEEP_ALL_BUT_VBLANK_IN = ~(1u << VBLANK_IN_BIT);                              // FFFFFFFEH
	constexpr uint32_t IST_KEEP_VBLANK_IN_ONLY = 1u << VBLANK_IN_BIT;                                    // 00000001H

	// How the sources are made to fire. A level's DMA of 4 bytes from VDP1 VRAM to work RAM-H (from work RAM-H it
	// raises the DMA-illegal interrupt instead, #109) started by its start bit (the
	// manual's normal add value 101H, p. 21; DxMD 7, factor 111B; DxEN enable and start, p. 45): test choices
	constexpr uint32_t DMA_SRC_ADDR = 0x05C01000;
	constexpr uint32_t DMA_DST_ADDR = 0x06002000;
	constexpr uint32_t DMA_COUNT = 4;
	constexpr uint32_t DMA_AD = 0x101;
	constexpr uint32_t DMA_MD = 7;
	constexpr uint32_t DMA_EN = 0x101;
	// The SCSP's MCIEB (scspRam[0x42A-0x42B]) and MCIPD (scspRam[0x42C-0x42D]), big-endian: bit 0 enabled and pending
	// is the low byte of each (the bus's _scspEvalInt reads them so)
	constexpr uint32_t SCSP_MCEIB_OFF = 0x42A;
	constexpr uint32_t SCSP_MCIPD_OFF = 0x42D;
	constexpr uint8_t MCIEB_BIT0 = 0x01;
	constexpr uint8_t MCIPD_BIT0 = 0x01;
	constexpr uint8_t SCSP_BYTE_CLEAR = 0x00;
	// Timer 0 at V-Blank-OUT with T0C 0 (the bulletin, item 30); timer 1 at an H-Blank-IN with T1S 1 (item 31)
	constexpr uint32_t T1MD_ENABLE = 1;
	constexpr uint32_t T0C_AT_VBLANK_OUT = 0;
	constexpr uint32_t T1S_ONE_DOT = 1;
	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		saturn::Scheduler plan{};
		saturn::Sh2 cpu{*bus, "master"};

		Rig()
		{
			bus->connectCpu(&cpu);
			bus->connectScheduler(&plan);
		}

		void reg(uint32_t off, uint32_t v)
		{
			bus->writeLong(SCU_BASE + off, v);
		}

		// An SCU DMA ends when its time is up (#126), and timer 1 reaches 0 T1S dots after its H-Blank-IN (#110):
		// the clock runs to each of those events.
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

		// The CPU at CPU_PROGRAM on NOPs, timer 0's vector at CPU_HANDLER on NOPs, I3-I0 as given
		void cpuOnNops(uint32_t sr)
		{
			for (uint32_t a = 0; a < CPU_CODE_BYTES; a += 2)
			{
				bus->writeWord(CPU_PROGRAM + a, OP_NOP);
				bus->writeWord(CPU_HANDLER + a, OP_NOP);
			}
			bus->writeLong(CPU_VBR + TIMER0_VEC * VECTOR_BYTES, CPU_HANDLER);
			cpu.vbr = CPU_VBR;
			cpu.pc = CPU_PROGRAM;
			cpu.sr = sr;
			cpu.invalidateFetch();
		}

		void steps(int n)
		{
			for (int i = 0; i < n; i++)
				cpu.step();
		}

		bool inHandler() const
		{
			return cpu.pc >= CPU_HANDLER && cpu.pc < CPU_HANDLER + CPU_CODE_BYTES;
		}

		uint32_t readIst() const
		{
			return bus->readLong(SCU_BASE + REG_IST);
		}

		bool istBit(uint32_t bit) const
		{
			return (readIst() >> bit) & 1;
		}

		bool waiting(uint32_t vec) const
		{
			for (const auto &e : cpu.irqPending)
			{
				if (static_cast<uint32_t>(e.vector) == vec)
					return true;
			}
			return false;
		}

		int levelOf(uint32_t vec) const
		{
			for (const auto &e : cpu.irqPending)
			{
				if (static_cast<uint32_t>(e.vector) == vec)
					return e.level;
			}
			return -1;
		}

		int irqLevelMax() const
		{
			return cpu.irqLevelMax;
		}

		void fireSource(size_t i)
		{
			// test choice: zero makes the SMPC pending fire on the next tick
			constexpr double SMPC_PENDING_ZERO = 0.0;
			switch (i)
			{
			case 0:  bus->vblankIn(); break;
			case 1:  bus->vblankOut(); break;
			case 2:  bus->hblankIn(0); break;
			case 3:
				reg(REG_T1MD, 1);
				reg(REG_T0C, 0);
				bus->vblankOut();
				break;
			case 4:
				reg(REG_T1MD, 1);
				reg(REG_T1S, 1);
				bus->hblankIn(0);
				runEvents();
				break;
			case 5:  bus->scuDsp->onFinish(); break;
			case 6:
				bus->scspRam[SCSP_MCEIB_OFF] = SCSP_BYTE_CLEAR;
				bus->scspRam[SCSP_MCEIB_OFF + 1] = MCIEB_BIT0;
				bus->scspRam[SCSP_MCEIB_OFF + 2] = SCSP_BYTE_CLEAR;
				bus->scspRam[SCSP_MCIPD_OFF] = MCIPD_BIT0;
				bus->_scspEvalInt();
				break;
			case 7:
				bus->smpcPending = saturn::SystemBus::SmpcPending{SMPC_PENDING_ZERO, true};
				bus->smpcTick(1);
				break;
			case 8:
			case 9:
			case 10:
			{
				const uint32_t L = (i == 8) ? 2 : (i == 9) ? 1 : 0;
				const uint32_t base = L * DMA_STRIDE;
				reg(REG_D0R + base, DMA_SRC_ADDR);
				reg(REG_D0W + base, DMA_DST_ADDR);
				reg(REG_D0C + base, DMA_COUNT);
				reg(REG_D0AD + base, DMA_AD);
				reg(REG_D0MD + base, DMA_MD);
				reg(REG_D0EN + base, DMA_EN);
				runEvents();
				break;
			}
			case 11: bus->vdp1EndDraw(); break;
			case 12:
				bus->cdHirqMask = 1;
				bus->cdHirq = 1;
				bus->_cdUpdateIrq();
				break;
			}
		}
	};

	bool g_fail = false;

	void report(const char *name, bool ok, const std::string &msg)
	{
		if (ok)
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
	// Case 1: table_2_1. Each source fired masked sets its IST bit and asks nothing; the IMS write that unmasks it
	// passes its vector at its level, and the bit is 0 from then (#280: the console's "dir", scu_mask_chg)
	{
		bool allOk = true;
		std::string failMsg;
		for (size_t i = 0; i < N_SRC && allOk; ++i)
		{
			Rig r;
			r.reg(REG_IMS, IMS_INIT);
			r.reg(REG_IST, IST_RESET_ALL);
			r.fireSource(i);
			const Src &s = SOURCES[i];
			if (!r.istBit(s.bit) || r.waiting(s.vec))
			{
				allOk = false;
				failMsg = std::string(s.name) + " masked: IST bit " + std::to_string(s.bit) + " expected 1, got " + std::to_string(r.istBit(s.bit)) + "; vector " + hex32(s.vec) + " waiting expected 0, got " + std::to_string(r.waiting(s.vec));
				break;
			}
			r.reg(REG_IMS, IMS_NONE);
			if (r.istBit(s.bit))
			{
				allOk = false;
				failMsg = std::string(s.name) + " unmasked: IST bit " + std::to_string(s.bit) + " expected 0, got 1";
			}
			else if (!r.waiting(s.vec))
			{
				allOk = false;
				failMsg = std::string(s.name) + ": vector " + hex32(s.vec) + " not waiting";
			}
			else if (r.levelOf(s.vec) != static_cast<int>(s.lvl))
			{
				allOk = false;
				failMsg = std::string(s.name) + ": level expected " + hex32(s.lvl) + ", got " + hex32(static_cast<uint32_t>(r.levelOf(s.vec)));
			}
		}
		report("table_2_1", allOk, allOk ? "" : failMsg);
	}

	// Case 2: ims_reset_value_masks
	{
		Rig r;
		r.bus->vblankIn();
		bool ok = r.istBit(VBLANK_IN_BIT) && !r.waiting(VBLANK_IN_VEC);
		std::string msg;
		if (!ok)
		{
			msg = "IST bit " + std::to_string(VBLANK_IN_BIT) + " expected 1, got " + std::to_string(r.istBit(VBLANK_IN_BIT)) + "; 0x40 waiting expected 0, got " + std::to_string(r.waiting(VBLANK_IN_VEC));
		}
		else
		{
			r.reg(REG_IMS, IMS_VBLANK_IN_OPEN);
			if (!r.waiting(VBLANK_IN_VEC) || r.levelOf(VBLANK_IN_VEC) != static_cast<int>(VBLANK_IN_LVL))
			{
				ok = false;
				msg = "after IMS=0xBFFE: 0x40 waiting expected 1, got " + std::to_string(r.waiting(VBLANK_IN_VEC)) + "; level expected " + hex32(VBLANK_IN_LVL) + ", got " + hex32(static_cast<uint32_t>(r.levelOf(VBLANK_IN_VEC)));
			}
		}
		report("ims_reset_value_masks", ok, msg);
	}

	// Case 3: ist_write_zero_resets
	{
		Rig r;
		r.bus->vblankIn();
		r.reg(REG_IST, IST_KEEP_ALL_BUT_VBLANK_IN);
		bool ok = !r.istBit(VBLANK_IN_BIT);
		std::string msg;
		if (!ok)
		{
			msg = "IST bit " + std::to_string(VBLANK_IN_BIT) + " after write 0xFFFFFFFE expected 0, got 1";
		}
		else
		{
			r.reg(REG_IMS, IMS_VBLANK_IN_OPEN);
			if (r.waiting(VBLANK_IN_VEC))
			{
				ok = false;
				msg = "after IMS=0xBFFE: 0x40 waiting expected 0, got 1";
			}
		}
		report("ist_write_zero_resets", ok, msg);
	}

	// Case 4: ist_write_one_keeps
	{
		Rig r;
		r.bus->vblankIn();
		r.bus->vblankOut();
		r.reg(REG_IST, IST_KEEP_VBLANK_IN_ONLY);
		bool ok = r.istBit(VBLANK_IN_BIT) && !r.istBit(VBLANK_OUT_BIT);
		std::string msg;
		if (!ok)
		{
			msg = "IST bit " + std::to_string(VBLANK_IN_BIT) + " expected 1, got " + std::to_string(r.istBit(VBLANK_IN_BIT)) + "; IST bit " + std::to_string(VBLANK_OUT_BIT) + " expected 0, got " + std::to_string(r.istBit(VBLANK_OUT_BIT));
		}
		else
		{
			r.reg(REG_IMS, IMS_VBLANKS_OPEN);
			if (!r.waiting(VBLANK_IN_VEC) || r.waiting(VBLANK_OUT_VEC))
			{
				ok = false;
				msg = "after IMS=0xBFFC: 0x40 waiting expected 1, got " + std::to_string(r.waiting(VBLANK_IN_VEC)) + "; 0x41 waiting expected 0, got " + std::to_string(r.waiting(VBLANK_OUT_VEC));
			}
		}
		report("ist_write_one_keeps", ok, msg);
	}

	// Case 5: ims_masks_a_waiting_request
	{
		Rig r;
		r.reg(REG_IMS, IMS_NONE);
		r.bus->vblankIn();
		bool ok = r.waiting(VBLANK_IN_VEC);
		std::string msg;
		if (!ok)
		{
			msg = "after vblankIn with IMS=0: 0x40 waiting expected 1, got 0";
		}
		else
		{
			r.reg(REG_IMS, IMS_VBLANK_IN_ONLY);
			if (r.waiting(VBLANK_IN_VEC))
			{
				ok = false;
				msg = "after IMS=0x0001: 0x40 waiting expected 0, got 1";
			}
			else
			{
				r.reg(REG_IMS, IMS_NONE);
				if (!r.waiting(VBLANK_IN_VEC))
				{
					ok = false;
					msg = "after IMS=0 again: 0x40 waiting expected 1, got 0";
				}
			}
		}
		report("ims_masks_a_waiting_request", ok, msg);
	}

	// Case 6: ist_reset_leaves_a_passed_request (#280). The console took timer 0 passed before a 0 written to IST:
	// "bios", whose BIOS call resets the bit after it unmasks, and "bkeep" (scu_mask_chg 0.2.0, 16-12-2026, 4 of 4
	// each). #98 had the write take it back, the manual's reading.
	{
		Rig r;
		r.reg(REG_IMS, IMS_NONE);
		r.bus->vblankIn();
		bool ok = r.waiting(VBLANK_IN_VEC);
		std::string msg;
		if (!ok)
		{
			msg = "after vblankIn with IMS=0: 0x40 waiting expected 1, got 0";
		}
		else
		{
			r.reg(REG_IST, IST_RESET_ALL);
			if (!r.waiting(VBLANK_IN_VEC))
			{
				ok = false;
				msg = "after IST=0: 0x40 waiting expected 1, got 0";
			}
		}
		report("ist_reset_leaves_a_passed_request", ok, msg);
	}

	// Case 7: abus_mask_is_bit_15
	{
		{
			Rig r;
			r.reg(REG_IMS, IMS_ABUS_OPEN);
			r.bus->cdHirqMask = 1;
			r.bus->cdHirq = 1;
			r.bus->_cdUpdateIrq();
			bool ok = r.waiting(EXT_VEC) && r.levelOf(EXT_VEC) == static_cast<int>(EXT_LVL);
			std::string msg;
			if (!ok)
			{
				msg = "IMS=0x3FFF: 0x50 waiting expected 1, got " + std::to_string(r.waiting(EXT_VEC)) + "; level expected " + hex32(EXT_LVL) + ", got " + hex32(static_cast<uint32_t>(r.levelOf(EXT_VEC)));
			}
			report("abus_mask_is_bit_15", ok, msg);
		}
		{
			Rig r;
			r.reg(REG_IMS, IMS_INIT);
			r.bus->cdHirqMask = 1;
			r.bus->cdHirq = 1;
			r.bus->_cdUpdateIrq();
			bool ok = r.istBit(EXT_IST_BIT) && !r.waiting(EXT_VEC);
			std::string msg;
			if (!ok)
			{
				msg = "IMS=0xBFFF: IST bit " + std::to_string(EXT_IST_BIT) + " expected 1, got " + std::to_string(r.istBit(EXT_IST_BIT)) + "; 0x50 waiting expected 0, got " + std::to_string(r.waiting(EXT_VEC));
			}
			else
			{
				r.reg(REG_IMS, IMS_ABUS_OPEN);
				if (!r.waiting(EXT_VEC))
				{
					ok = false;
					msg = "after IMS=0x3FFF: 0x50 waiting expected 1, got 0";
				}
			}
			report("abus_mask_is_bit_15", ok, msg);
		}
	}

	// Case 8: abus_bits_16_up_are_not_masks
	{
		Rig r;
		r.reg(REG_IMS, IMS_ABUS_OPEN_HIGH_SET);
		r.bus->cdHirqMask = 1;
		r.bus->cdHirq = 1;
		r.bus->_cdUpdateIrq();
		bool ok = r.waiting(EXT_VEC);
		std::string msg;
		if (!ok)
		{
			msg = "IMS=0xFFFF7FFF: 0x50 waiting expected 1, got 0";
		}
		report("abus_bits_16_up_are_not_masks", ok, msg);
	}

	// Case 9: priorities_by_level
	{
		Rig r;
		r.reg(REG_IMS, IMS_INIT);
		r.bus->vdp1EndDraw();
		r.bus->hblankIn(0);
		r.bus->vblankIn();
		r.reg(REG_IMS, IMS_NONE);
		bool ok = r.waiting(SPRITE_END_VEC) && r.waiting(HBLANK_IN_VEC) && r.waiting(VBLANK_IN_VEC);
		std::string msg;
		if (!ok)
		{
			msg = "0x4D waiting " + std::to_string(r.waiting(SPRITE_END_VEC)) + ", 0x42 waiting " + std::to_string(r.waiting(HBLANK_IN_VEC)) + ", 0x40 waiting " + std::to_string(r.waiting(VBLANK_IN_VEC));
		}
		else
		{
			const int l0 = r.levelOf(SPRITE_END_VEC);
			const int l1 = r.levelOf(HBLANK_IN_VEC);
			const int l2 = r.levelOf(VBLANK_IN_VEC);
			if (l0 != static_cast<int>(SPRITE_END_LVL) || l1 != static_cast<int>(HBLANK_IN_LVL) || l2 != static_cast<int>(VBLANK_IN_LVL))
			{
				ok = false;
				msg = "levels: 0x4D expected " + hex32(SPRITE_END_LVL) + " got " + hex32(static_cast<uint32_t>(l0)) + ", 0x42 expected " + hex32(HBLANK_IN_LVL) + " got " + hex32(static_cast<uint32_t>(l1)) + ", 0x40 expected " + hex32(VBLANK_IN_LVL) + " got " + hex32(static_cast<uint32_t>(l2));
			}
			else if (r.irqLevelMax() != static_cast<int>(MAX_LEVEL))
			{
				ok = false;
				msg = "irqLevelMax expected " + hex32(MAX_LEVEL) + ", got " + hex32(static_cast<uint32_t>(r.irqLevelMax()));
			}
		}
		report("priorities_by_level", ok, msg);
	}

	// Case 10: rise_kept_until_taken and pass_clears_ist. The console: timer 0 unmasked reads 0 at its handler's first
	// read (sdk/tests/scu_ist, 04-12-2026, #107), and the SMPC's request, risen with IMS unmasking it and SR's mask at
	// 15, read 1 in IST until the program reset it (sdk/tests/smpc_intback_when, 13-12-2026, cheviman/saturn-fullset#744: 90 statuses of 90):
	// a rise's bit stands while SR holds the request, and the taking clears it (#280). Masked, timer 0 rises to 1, and
	// once unmasked it is taken and reads 0 after: the unmasking IMS write clears it ("dir" read 0 right after its
	// unmask with SR's mask at 15).
	{
		Rig r;
		r.reg(REG_IMS, IMS_TIMER0_OPEN);
		r.cpuOnNops(SR_HOLD_ALL);
		r.fireSource(TIMER0_SOURCE);
		r.steps(STEPS);
		bool ok = r.istBit(TIMER0_BIT) && r.waiting(TIMER0_VEC) && !r.inHandler();
		std::string msg;
		if (!ok)
		{
			msg = "held by SR: IST bit 3 expected 1, got " + std::to_string(r.istBit(TIMER0_BIT)) + "; 0x43 waiting expected 1, got " + std::to_string(r.waiting(TIMER0_VEC)) + "; in handler expected 0, got " + std::to_string(r.inHandler());
		}
		else
		{
			r.cpu.sr = SR_OPEN;
			r.steps(STEPS);
			if (!r.inHandler() || r.istBit(TIMER0_BIT) || r.waiting(TIMER0_VEC))
			{
				ok = false;
				msg = "taken: in handler expected 1, got " + std::to_string(r.inHandler()) + "; IST bit 3 expected 0, got " + std::to_string(r.istBit(TIMER0_BIT)) + "; 0x43 waiting expected 0, got " + std::to_string(r.waiting(TIMER0_VEC));
			}
		}
		report("rise_kept_until_taken", ok, msg);
	}
	{
		Rig r;
		r.reg(REG_IMS, IMS_INIT);
		r.cpuOnNops(SR_OPEN);
		r.fireSource(TIMER0_SOURCE);
		r.steps(STEPS);
		bool ok = r.istBit(TIMER0_BIT) && !r.inHandler();
		std::string msg;
		if (!ok)
		{
			msg = "masked: IST bit 3 expected 1, got " + std::to_string(r.istBit(TIMER0_BIT)) + "; in handler expected 0, got " + std::to_string(r.inHandler());
		}
		else
		{
			r.reg(REG_IMS, IMS_TIMER0_OPEN);
			r.steps(STEPS);
			if (!r.inHandler() || r.istBit(TIMER0_BIT))
			{
				ok = false;
				msg = "unmasked: in handler expected 1, got " + std::to_string(r.inHandler()) + "; IST bit 3 expected 0, got " + std::to_string(r.istBit(TIMER0_BIT));
			}
		}
		report("pass_clears_ist", ok, msg);
	}

	// Case 11: aiack_reads_the_request. The reference is the console's own CD block (#204, scu_aiack 0.2.0 from a CD-R
	// through SAROO's switch with SS_CTRL 3000, 15-12-2026, both repeats): with the A-bus's request down AIACK reads
	// what was written, 1 or 0, IMS bit 15 masked or open; the request's arrival reads 0 with IMS bit 15 masked and
	// still 0 with it open; a write of 1 with the request down reads 1 again. The steps are the disc's, in its order.
	//? AIACK at power on isn't judged: the console's program read 1 at its start, after the BIOS.
	{
		Rig r;
		std::string msg;
		auto aiack = [&r]() { return r.bus->readLong(SCU_BASE + REG_AIACK); };
		auto request = [&r](uint16_t mask) { r.bus->cdHirqMask = mask; r.bus->cdHirq = CD_CMOK; r.bus->_cdUpdateIrq(); };
		struct Step { const char *name; uint32_t ims; uint16_t mask; bool write; uint32_t value; uint32_t expect; };
		const Step steps[] = {
			{ "off1",  IMS_INIT,      CD_MASK_NONE, true,  AIACK_WRITE_VALID,   AIACK_READ_VALID },
			{ "off0",  IMS_INIT,      CD_MASK_NONE, true,  AIACK_WRITE_INVALID, AIACK_READ_INVALID },
			{ "offim", IMS_ABUS_OPEN, CD_MASK_NONE, true,  AIACK_WRITE_VALID,   AIACK_READ_VALID },
			{ "onims", IMS_INIT,      CD_CMOK,      false, 0,                   AIACK_READ_INVALID },
			{ "on",    IMS_ABUS_OPEN, CD_CMOK,      false, 0,                   AIACK_READ_INVALID },
			{ "off",   IMS_INIT,      CD_MASK_NONE, true,  AIACK_WRITE_VALID,   AIACK_READ_VALID },
		};
		bool ok = true;
		for (const Step &st : steps)
		{
			if (!ok)
				break;
			r.reg(REG_IMS, st.ims);
			request(st.mask);
			if (st.write)
				r.reg(REG_AIACK, st.value);
			const uint32_t got = aiack();
			if (got != st.expect)
			{
				ok = false;
				msg = std::string(st.name) + ": expected " + hex32(st.expect) + ", got " + hex32(got);
			}
		}
		report("aiack_reads_the_request", ok, msg);
	}

	// Case 12: unmask_pass_clears_ist. The console's "dir" (sdk/tests/scu_mask_chg 0.1.0 and 0.2.0, cheviman/saturn-fullset#780 and #280):
	// IST read 0 right after the IMS write that unmasked timer 0 with SR's mask at 15, and the handler ran once SR
	// opened.
	{
		Rig r;
		r.reg(REG_IMS, IMS_INIT);
		r.cpuOnNops(SR_HOLD_ALL);
		r.fireSource(TIMER0_SOURCE);
		r.steps(STEPS);
		bool ok = r.istBit(TIMER0_BIT) && !r.waiting(TIMER0_VEC) && !r.inHandler();
		std::string msg;
		if (!ok)
		{
			msg = "masked: IST bit " + std::to_string(TIMER0_BIT) + " expected 1, got "
				+ std::to_string(r.istBit(TIMER0_BIT))
				+ "; " + hex32(TIMER0_VEC) + " waiting expected 0, got " + std::to_string(r.waiting(TIMER0_VEC))
				+ "; in handler expected 0, got " + std::to_string(r.inHandler());
		}
		else
		{
			r.reg(REG_IMS, IMS_TIMER0_OPEN);
			if (r.istBit(TIMER0_BIT) || !r.waiting(TIMER0_VEC) || r.inHandler())
			{
				ok = false;
				msg = "unmasked: IST bit " + std::to_string(TIMER0_BIT) + " expected 0, got "
					+ std::to_string(r.istBit(TIMER0_BIT))
					+ "; " + hex32(TIMER0_VEC) + " waiting expected 1, got " + std::to_string(r.waiting(TIMER0_VEC))
					+ "; in handler expected 0, got " + std::to_string(r.inHandler());
			}
			else
			{
				r.cpu.sr = SR_OPEN;
				r.steps(STEPS);
				if (!r.inHandler() || r.istBit(TIMER0_BIT) || r.waiting(TIMER0_VEC))
				{
					ok = false;
					msg = "taken: in handler expected 1, got " + std::to_string(r.inHandler())
						+ "; IST bit " + std::to_string(TIMER0_BIT) + " expected 0, got "
						+ std::to_string(r.istBit(TIMER0_BIT))
						+ "; " + hex32(TIMER0_VEC) + " waiting expected 0, got "
						+ std::to_string(r.waiting(TIMER0_VEC));
				}
			}
		}
		report("unmask_pass_clears_ist", ok, msg);
	}

	// Case 13: rise_while_waiting_stays. The console's "bkeep" and "bkpnw" (scu_mask_chg 0.2.0, #280): timer 0 passed
	// at its rise and held by SR, its bit standing, reset with a 0 and risen again, read 1 after an IMS write and at
	// its handler's first read: the taking clears only a bit that has stood since the pass.
	{
		Rig r;
		r.reg(REG_IMS, IMS_TIMER0_OPEN);
		r.cpuOnNops(SR_HOLD_ALL);
		r.fireSource(TIMER0_SOURCE);
		r.steps(STEPS);
		bool ok = r.istBit(TIMER0_BIT) && r.waiting(TIMER0_VEC) && !r.inHandler();
		std::string msg;
		if (!ok)
		{
			msg = "passed: IST bit " + std::to_string(TIMER0_BIT) + " expected 1, got "
				+ std::to_string(r.istBit(TIMER0_BIT))
				+ "; " + hex32(TIMER0_VEC) + " waiting expected 1, got " + std::to_string(r.waiting(TIMER0_VEC))
				+ "; in handler expected 0, got " + std::to_string(r.inHandler());
		}
		else
		{
			r.reg(REG_IST, IST_KEEP_ALL_BUT_TIMER0);
			if (!r.waiting(TIMER0_VEC))
			{
				ok = false;
				msg = "reset: " + hex32(TIMER0_VEC) + " waiting expected 1, got "
					+ std::to_string(r.waiting(TIMER0_VEC));
			}
			else
			{
				r.fireSource(TIMER0_SOURCE);
				if (!r.istBit(TIMER0_BIT) || !r.waiting(TIMER0_VEC))
				{
					ok = false;
					msg = "risen again: IST bit " + std::to_string(TIMER0_BIT) + " expected 1, got "
						+ std::to_string(r.istBit(TIMER0_BIT))
						+ "; " + hex32(TIMER0_VEC) + " waiting expected 1, got "
						+ std::to_string(r.waiting(TIMER0_VEC));
				}
				else
				{
					r.reg(REG_IMS, IMS_TIMER0_OPEN);
					if (!r.istBit(TIMER0_BIT) || !r.waiting(TIMER0_VEC))
					{
						ok = false;
						msg = "IMS written: IST bit " + std::to_string(TIMER0_BIT) + " expected 1, got "
							+ std::to_string(r.istBit(TIMER0_BIT))
							+ "; " + hex32(TIMER0_VEC) + " waiting expected 1, got "
							+ std::to_string(r.waiting(TIMER0_VEC));
					}
					else
					{
						r.cpu.sr = SR_OPEN;
						r.steps(STEPS);
						if (!r.inHandler() || !r.istBit(TIMER0_BIT) || r.waiting(TIMER0_VEC))
						{
							ok = false;
							msg = "taken: in handler expected 1, got " + std::to_string(r.inHandler())
								+ "; IST bit " + std::to_string(TIMER0_BIT) + " expected 1, got "
								+ std::to_string(r.istBit(TIMER0_BIT))
								+ "; " + hex32(TIMER0_VEC) + " waiting expected 0, got "
								+ std::to_string(r.waiting(TIMER0_VEC));
						}
					}
				}
			}
		}
		report("rise_while_waiting_stays", ok, msg);
	}

	// Case 14: taken_source_held_until_ims. The console's "ack" (scu_mask_chg 0.2.0, #280): timer 0 taken with SR's
	// mask at 0, reset with a 0 and risen again with no IMS write, was not taken and read 1; scu_ist's "ack", the rise
	// right after an IMS write, was taken (#107).
	{
		Rig r;
		r.reg(REG_IMS, IMS_TIMER0_OPEN);
		r.cpuOnNops(SR_OPEN);
		r.fireSource(TIMER0_SOURCE);
		r.steps(STEPS);
		bool ok = r.inHandler() && !r.istBit(TIMER0_BIT) && !r.waiting(TIMER0_VEC);
		std::string msg;
		if (!ok)
		{
			msg = "taken: in handler expected 1, got " + std::to_string(r.inHandler())
				+ "; IST bit " + std::to_string(TIMER0_BIT) + " expected 0, got " + std::to_string(r.istBit(TIMER0_BIT))
				+ "; " + hex32(TIMER0_VEC) + " waiting expected 0, got " + std::to_string(r.waiting(TIMER0_VEC));
		}
		else
		{
			r.reg(REG_IST, IST_KEEP_ALL_BUT_TIMER0);
			r.fireSource(TIMER0_SOURCE);
			if (!r.istBit(TIMER0_BIT) || r.waiting(TIMER0_VEC))
			{
				ok = false;
				msg = "held: IST bit " + std::to_string(TIMER0_BIT) + " expected 1, got "
					+ std::to_string(r.istBit(TIMER0_BIT))
					+ "; " + hex32(TIMER0_VEC) + " waiting expected 0, got " + std::to_string(r.waiting(TIMER0_VEC));
			}
			else
			{
				r.reg(REG_IMS, IMS_TIMER0_OPEN);
				if (r.istBit(TIMER0_BIT) || !r.waiting(TIMER0_VEC))
				{
					ok = false;
					msg = "IMS written: IST bit " + std::to_string(TIMER0_BIT) + " expected 0, got "
						+ std::to_string(r.istBit(TIMER0_BIT))
						+ "; " + hex32(TIMER0_VEC) + " waiting expected 1, got "
						+ std::to_string(r.waiting(TIMER0_VEC));
				}
			}
		}
		report("taken_source_held_until_ims", ok, msg);
	}

	return g_fail ? 1 : 0;
}
