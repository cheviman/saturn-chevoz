/**
 *    Name:         irq_level.cpp
 *    Description:  The SH-2's on-chip interrupt requests are levels held while their flag and enable bits are 1
 *                  (SH7604 hardware manual 5.2.5 and table 5.4, pp. 86-88; 7.2.7, p. 148): a handler that returns
 *                  without clearing the flag is interrupted again at once, a flag or enable cleared before the CPU
 *                  takes the request withdraws it, and within one level the requests are taken in table 5.4's order
 *                  (IRL before the on-chip modules; DMAC0 before DMAC1; the WDT's ITI before the BSC's CMI; the FRT's
 *                  ICI before its OVI). Each module's cleared_by_handler case is the control the one-shot model passed
 *                  too. The expected values are the manual's, not the emulator's.
 *    Version:      0.1.0
 *    Created:      02-12-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */
#include "bus.h"
#include "machine/state_io.h"
#include "sh2/sh2.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>

namespace
{
	// 1 MB of flat RAM, mirrored over the whole space, as ftcsr.cpp's.
	class FlatBus : public saturn::Bus
	{
	public:
		std::array<uint8_t, 0x100000> ram{};

		uint8_t readByte(uint32_t a) override { return ram[a & 0xFFFFF]; }
		uint16_t readWord(uint32_t a) override { return static_cast<uint16_t>((readByte(a) << 8) | readByte(a + 1)); }
		uint32_t readLong(uint32_t a) override { return (static_cast<uint32_t>(readWord(a)) << 16) | readWord(a + 2); }
		void writeByte(uint32_t a, uint8_t v) override { ram[a & 0xFFFFF] = v; }
		void writeWord(uint32_t a, uint16_t v) override
		{
			writeByte(a, static_cast<uint8_t>(v >> 8));
			writeByte(a + 1, static_cast<uint8_t>(v));
		}
		void writeLong(uint32_t a, uint32_t v) override
		{
			writeWord(a, static_cast<uint16_t>(v >> 16));
			writeWord(a + 2, static_cast<uint16_t>(v));
		}
	};

	constexpr uint16_t OP_NOP = 0x0009;
	constexpr uint16_t OP_RTE = 0x002B;
	constexpr uint16_t OP_ADD_1_R8 = 0x7801;
	constexpr uint16_t OP_ADD_1_R9 = 0x7901;

	constexpr uint32_t PROGRAM = 0x1000;
	constexpr uint32_t HANDLER_A = 0x2000;
	constexpr uint32_t HANDLER_B = 0x3000;
	constexpr uint32_t STACK_TOP = 0x8000;
	constexpr uint8_t VEC_A = 0x50;
	constexpr uint8_t VEC_B = 0x51;
	constexpr int LEVEL = 10;
	constexpr uint32_t SR_IMASK = 0xF0u;
	constexpr int STEPS = 60;
	constexpr int HELD_MIN = 5;

	// INTC
	constexpr uint32_t IPRA = 0xFFFFFEE2;
	constexpr uint32_t VCRWDT = 0xFFFFFEE4;
	constexpr uint32_t IPRB = 0xFFFFFE60;
	constexpr uint32_t VCRA = 0xFFFFFE62;
	constexpr uint32_t VCRC = 0xFFFFFE66;
	constexpr uint32_t VCRD = 0xFFFFFE68;

	// FRT
	constexpr uint32_t TIER = 0xFFFFFE10;
	constexpr uint32_t FTCSR = 0xFFFFFE11;
	constexpr uint32_t FRC_H = 0xFFFFFE12;
	constexpr uint32_t FRC_L = 0xFFFFFE13;
	constexpr uint32_t TCR = 0xFFFFFE16;
	constexpr uint8_t TIER_ONE = 0x01;
	constexpr uint8_t TIER_ICIE = 0x80;
	constexpr uint8_t TIER_OVIE = 0x02;

	// WDT
	constexpr uint32_t WTCSR = 0xFFFFFE80;
	constexpr uint16_t WTCSR_TME = 0x20;

	// BSC
	constexpr uint32_t RTCSR = 0xFFFFFFF0;
	constexpr uint32_t RTCNT = 0xFFFFFFF4;
	constexpr uint32_t RTCOR = 0xFFFFFFF8;
	constexpr uint32_t BSC_KEY = 0xA55A0000;
	constexpr uint32_t RTCSR_CMF = 0x80;
	constexpr uint32_t RTCSR_CMIE = 0x40;
	constexpr uint32_t RTCSR_CLK4 = 0x08;

	// SCI
	constexpr uint32_t SCR = 0xFFFFFE02;
	constexpr uint32_t SSR = 0xFFFFFE04;
	constexpr int SSR_OFF = 0x04;
	constexpr uint8_t SCR_RIE = 0x40;
	constexpr uint8_t SSR_RDRF = 0x40;

	// DMAC
	constexpr uint32_t SAR0 = 0xFFFFFF80;
	constexpr uint32_t DAR0 = 0xFFFFFF84;
	constexpr uint32_t TCR0 = 0xFFFFFF88;
	constexpr uint32_t CHCR0 = 0xFFFFFF8C;
	constexpr uint32_t SAR1 = 0xFFFFFF90;
	constexpr uint32_t DAR1 = 0xFFFFFF94;
	constexpr uint32_t TCR1 = 0xFFFFFF98;
	constexpr uint32_t CHCR1 = 0xFFFFFF9C;
	constexpr uint32_t VCRDMA0 = 0xFFFFFFA0;
	constexpr uint32_t VCRDMA1 = 0xFFFFFFA8;
	constexpr uint32_t DMAOR = 0xFFFFFFB0;
	constexpr uint32_t CHCR_DE = 0x1;
	constexpr uint32_t CHCR_TE = 0x2;
	constexpr uint32_t CHCR_IE = 0x4;
	constexpr uint32_t CHCR_AR = 0x200;
	constexpr uint32_t CHCR_SM_INC = 0x1000;
	constexpr uint32_t CHCR_DM_INC = 0x4000;
	constexpr uint32_t DMAOR_DME = 0x1;

	// DIVU
	constexpr uint32_t DVSR = 0xFFFFFF00;
	constexpr uint32_t DVDNT = 0xFFFFFF04;
	constexpr uint32_t DVCR = 0xFFFFFF08;
	constexpr uint32_t VCRDIV = 0xFFFFFF0C;
	constexpr uint32_t DVCR_OVF = 0x1;
	constexpr uint32_t DVCR_OVFIE = 0x2;

	bool g_fail = false;

	void check(const char* name, bool ok, const char* detail)
	{
		if(ok) printf("PASS %s\n", name);
		else
		{
			printf("FAIL %s: %s\n", name, detail);
			g_fail = true;
		}
	}

	struct Rig
	{
		std::unique_ptr<FlatBus> bus = std::make_unique<FlatBus>();
		saturn::Sh2 cpu{ *bus, "master" };

		Rig()
		{
			for(uint32_t a = 0; a < bus->ram.size(); a += 2) bus->writeWord(a, OP_NOP);
			bus->writeWord(HANDLER_A, OP_ADD_1_R8);
			bus->writeWord(HANDLER_A + 2, OP_RTE);
			bus->writeWord(HANDLER_A + 4, OP_NOP);
			bus->writeWord(HANDLER_B, OP_ADD_1_R9);
			bus->writeWord(HANDLER_B + 2, OP_RTE);
			bus->writeWord(HANDLER_B + 4, OP_NOP);
			bus->writeLong(VEC_A * 4, HANDLER_A);
			bus->writeLong(VEC_B * 4, HANDLER_B);
			cpu.vbr = 0;
			cpu.pc = PROGRAM;
			cpu.r[15] = STACK_TOP;
			cpu.r[8] = 0;
			cpu.r[9] = 0;
			cpu.sr = SR_IMASK;
		}

		void unmask() { cpu.sr &= ~SR_IMASK; }

		void steps(int n)
		{
			for(int i = 0; i < n; i++) cpu.step();
		}

		int runCounting(int n, const std::function<void()>& clearFlag)
		{
			int lastR8 = cpu.r[8];
			for(int i = 0; i < n; i++)
			{
				cpu.step();
				if(cpu.r[8] > lastR8 && clearFlag) clearFlag();
				lastR8 = cpu.r[8];
			}
			return cpu.r[8];
		}

		int firstHandler()
		{
			for(int i = 0; i < STEPS; i++)
			{
				cpu.step();
				if(cpu.r[8] + cpu.r[9] > 0)
				{
					if(cpu.r[8] > 0) return 8;
					if(cpu.r[9] > 0) return 9;
				}
			}
			return 0;
		}
	};

	void raiseFrtOvf(Rig& r, uint8_t vec)
	{
		r.cpu.writeWord(IPRB, LEVEL << 8);
		r.cpu.writeWord(VCRD, vec << 8);
		r.cpu.writeByte(TCR, 0);
		r.cpu.writeByte(TIER, TIER_ONE | TIER_OVIE);
		r.cpu.writeByte(FRC_H, 0xFF);
		r.cpu.writeByte(FRC_L, 0xFF);
		r.steps(16);
	}

	void raiseFrtIcf(Rig& r, uint8_t vec)
	{
		r.cpu.writeWord(IPRB, LEVEL << 8);
		r.cpu.writeWord(VCRC, vec << 8);
		r.cpu.writeByte(TIER, r.cpu.readByte(TIER) | TIER_ICIE);
		r.cpu.inputCapture();
	}

	void raiseWdtOvf(Rig& r, uint8_t vec)
	{
		r.cpu.writeWord(IPRA, LEVEL << 4);
		r.cpu.writeWord(VCRWDT, (vec << 8) | (r.cpu.readWord(VCRWDT) & 0x7F));
		r.cpu.writeWord(WTCSR, 0x5AFF);
		r.cpu.writeWord(WTCSR, 0xA500 | WTCSR_TME);
		r.steps(8);
	}

	void raiseBscCmf(Rig& r, uint8_t vec)
	{
		r.cpu.writeWord(IPRA, LEVEL << 4);
		r.cpu.writeWord(VCRWDT, (r.cpu.readWord(VCRWDT) & 0x7F00) | vec);
		r.cpu.writeLong(RTCOR, BSC_KEY | 0xFF);
		r.cpu.writeLong(RTCNT, BSC_KEY | 0xFE);
		r.cpu.writeLong(RTCSR, BSC_KEY | RTCSR_CMIE | RTCSR_CLK4);
		r.steps(8);
	}

	void raiseSciRdrf(Rig& r, uint8_t vec)
	{
		r.cpu.writeWord(IPRB, LEVEL << 12);
		r.cpu.writeWord(VCRA, vec);
		r.cpu.internalRegs[SSR_OFF] |= SSR_RDRF;
		r.cpu.writeByte(SCR, SCR_RIE);
	}

	void raiseDmacTe(Rig& r, int ch, uint8_t vec)
	{
		uint32_t sar = (ch == 0) ? SAR0 : SAR1;
		uint32_t dar = (ch == 0) ? DAR0 : DAR1;
		uint32_t tcr = (ch == 0) ? TCR0 : TCR1;
		uint32_t chcr = (ch == 0) ? CHCR0 : CHCR1;
		uint32_t vcr = (ch == 0) ? VCRDMA0 : VCRDMA1;

		r.cpu.writeWord(IPRA, LEVEL << 8);
		r.cpu.writeLong(vcr, vec);
		r.cpu.writeLong(sar, 0x4000 + 0x100 * ch);
		r.cpu.writeLong(dar, 0x5000 + 0x100 * ch);
		r.cpu.writeLong(tcr, 1);
		r.cpu.writeLong(DMAOR, DMAOR_DME);
		r.cpu.writeLong(chcr, CHCR_AR | CHCR_SM_INC | CHCR_DM_INC | CHCR_IE | CHCR_DE);
	}

	void raiseDivuOvf(Rig& r, uint8_t vec)
	{
		r.cpu.writeWord(IPRA, LEVEL << 12);
		r.cpu.writeLong(VCRDIV, vec);
		r.cpu.writeLong(DVCR, DVCR_OVFIE);
		r.cpu.writeLong(DVSR, 0);
		r.cpu.writeLong(DVDNT, 1);
	}
}

int main()
{
	// FRT OVF
	{
		Rig r;
		raiseFrtOvf(r, VEC_A);
		r.unmask();
		int n = r.runCounting(STEPS, nullptr);
		char d[96];
		snprintf(d, sizeof(d), "count %d < %d", n, HELD_MIN);
		check("frt_held", n >= HELD_MIN, d);
	}
	{
		Rig r;
		raiseFrtOvf(r, VEC_A);
		r.unmask();
		int n = r.runCounting(STEPS, [&r]() { (void)r.cpu.readByte(FTCSR); r.cpu.writeByte(FTCSR, 0); });
		char d[96];
		snprintf(d, sizeof(d), "count %d != 1", n);
		check("frt_cleared_by_handler", n == 1, d);
	}
	{
		Rig r;
		raiseFrtOvf(r, VEC_A);
		(void)r.cpu.readByte(FTCSR);
		r.cpu.writeByte(FTCSR, 0);
		r.unmask();
		r.steps(STEPS);
		char d[96];
		snprintf(d, sizeof(d), "R8 %d != 0", r.cpu.r[8]);
		check("frt_cleared_before_served", r.cpu.r[8] == 0, d);
	}
	{
		Rig r;
		raiseFrtOvf(r, VEC_A);
		r.cpu.writeByte(TIER, TIER_ONE);
		r.unmask();
		r.steps(STEPS);
		char d[96];
		snprintf(d, sizeof(d), "R8 %d != 0", r.cpu.r[8]);
		check("frt_enable_cleared_before_served", r.cpu.r[8] == 0, d);
	}

	// WDT OVF
	{
		Rig r;
		raiseWdtOvf(r, VEC_A);
		r.unmask();
		int n = r.runCounting(STEPS, nullptr);
		char d[96];
		snprintf(d, sizeof(d), "count %d < %d", n, HELD_MIN);
		check("wdt_held", n >= HELD_MIN, d);
	}
	{
		Rig r;
		raiseWdtOvf(r, VEC_A);
		r.unmask();
		int n = r.runCounting(STEPS, [&r]() { (void)r.cpu.readByte(WTCSR); r.cpu.writeWord(WTCSR, 0xA500); });
		char d[96];
		snprintf(d, sizeof(d), "count %d != 1", n);
		check("wdt_cleared_by_handler", n == 1, d);
	}
	{
		Rig r;
		raiseWdtOvf(r, VEC_A);
		(void)r.cpu.readByte(WTCSR);
		r.cpu.writeWord(WTCSR, 0xA500);
		r.unmask();
		r.steps(STEPS);
		char d[96];
		snprintf(d, sizeof(d), "R8 %d != 0", r.cpu.r[8]);
		check("wdt_cleared_before_served", r.cpu.r[8] == 0, d);
	}

	// BSC CMF
	{
		Rig r;
		raiseBscCmf(r, VEC_A);
		r.unmask();
		int n = r.runCounting(STEPS, nullptr);
		char d[96];
		snprintf(d, sizeof(d), "count %d < %d", n, HELD_MIN);
		check("bsc_held", n >= HELD_MIN, d);
	}
	{
		Rig r;
		raiseBscCmf(r, VEC_A);
		r.unmask();
		int n = r.runCounting(STEPS, [&r]() { (void)r.cpu.readLong(RTCSR); r.cpu.writeLong(RTCSR, BSC_KEY | RTCSR_CMIE | RTCSR_CLK4); });
		char d[96];
		snprintf(d, sizeof(d), "count %d != 1", n);
		check("bsc_cleared_by_handler", n == 1, d);
	}
	{
		Rig r;
		raiseBscCmf(r, VEC_A);
		(void)r.cpu.readLong(RTCSR);
		r.cpu.writeLong(RTCSR, BSC_KEY | RTCSR_CMIE | RTCSR_CLK4);
		r.unmask();
		r.steps(STEPS);
		char d[96];
		snprintf(d, sizeof(d), "R8 %d != 0", r.cpu.r[8]);
		check("bsc_cleared_before_served", r.cpu.r[8] == 0, d);
	}
	{
		Rig r;
		raiseBscCmf(r, VEC_A);
		r.cpu.writeLong(RTCSR, BSC_KEY | RTCSR_CMF | RTCSR_CLK4);
		r.unmask();
		r.steps(STEPS);
		char d[96];
		snprintf(d, sizeof(d), "R8 %d != 0", r.cpu.r[8]);
		check("bsc_enable_cleared_before_served", r.cpu.r[8] == 0, d);
	}

	// SCI RDRF
	{
		Rig r;
		raiseSciRdrf(r, VEC_A);
		r.unmask();
		int n = r.runCounting(STEPS, nullptr);
		char d[96];
		snprintf(d, sizeof(d), "count %d < %d", n, HELD_MIN);
		check("sci_held", n >= HELD_MIN, d);
	}
	{
		Rig r;
		raiseSciRdrf(r, VEC_A);
		r.unmask();
		int n = r.runCounting(STEPS, [&r]() { (void)r.cpu.readByte(SSR); r.cpu.writeByte(SSR, static_cast<uint8_t>(~SSR_RDRF)); });
		char d[96];
		snprintf(d, sizeof(d), "count %d != 1", n);
		check("sci_cleared_by_handler", n == 1, d);
	}
	{
		Rig r;
		raiseSciRdrf(r, VEC_A);
		(void)r.cpu.readByte(SSR);
		r.cpu.writeByte(SSR, static_cast<uint8_t>(~SSR_RDRF));
		r.unmask();
		r.steps(STEPS);
		char d[96];
		snprintf(d, sizeof(d), "R8 %d != 0", r.cpu.r[8]);
		check("sci_cleared_before_served", r.cpu.r[8] == 0, d);
	}
	{
		Rig r;
		raiseSciRdrf(r, VEC_A);
		r.cpu.writeByte(SCR, 0);
		r.unmask();
		r.steps(STEPS);
		char d[96];
		snprintf(d, sizeof(d), "R8 %d != 0", r.cpu.r[8]);
		check("sci_enable_cleared_before_served", r.cpu.r[8] == 0, d);
	}

	// DMAC TE (ch 0)
	{
		Rig r;
		raiseDmacTe(r, 0, VEC_A);
		r.unmask();
		int n = r.runCounting(STEPS, nullptr);
		char d[96];
		snprintf(d, sizeof(d), "count %d < %d", n, HELD_MIN);
		check("dmac_held", n >= HELD_MIN, d);
	}
	{
		Rig r;
		raiseDmacTe(r, 0, VEC_A);
		r.unmask();
		int n = r.runCounting(STEPS, [&r]() { uint32_t c = r.cpu.readLong(CHCR0); r.cpu.writeLong(CHCR0, c & ~CHCR_TE & ~CHCR_DE); });
		char d[96];
		snprintf(d, sizeof(d), "count %d != 1", n);
		check("dmac_cleared_by_handler", n == 1, d);
	}
	{
		Rig r;
		raiseDmacTe(r, 0, VEC_A);
		uint32_t c = r.cpu.readLong(CHCR0);
		r.cpu.writeLong(CHCR0, c & ~CHCR_TE & ~CHCR_DE);
		r.unmask();
		r.steps(STEPS);
		char d[96];
		snprintf(d, sizeof(d), "R8 %d != 0", r.cpu.r[8]);
		check("dmac_cleared_before_served", r.cpu.r[8] == 0, d);
	}
	{
		Rig r;
		raiseDmacTe(r, 0, VEC_A);
		r.cpu.writeLong(CHCR0, CHCR_TE | CHCR_AR);
		r.unmask();
		r.steps(STEPS);
		char d[96];
		snprintf(d, sizeof(d), "R8 %d != 0", r.cpu.r[8]);
		check("dmac_enable_cleared_before_served", r.cpu.r[8] == 0, d);
	}

	// DIVU OVF
	{
		Rig r;
		raiseDivuOvf(r, VEC_A);
		r.unmask();
		int n = r.runCounting(STEPS, nullptr);
		char d[96];
		snprintf(d, sizeof(d), "count %d < %d", n, HELD_MIN);
		check("divu_held", n >= HELD_MIN, d);
	}
	{
		Rig r;
		raiseDivuOvf(r, VEC_A);
		r.unmask();
		int n = r.runCounting(STEPS, [&r]() { r.cpu.writeLong(DVCR, DVCR_OVFIE); });
		char d[96];
		snprintf(d, sizeof(d), "count %d != 1", n);
		check("divu_cleared_by_handler", n == 1, d);
	}
	{
		Rig r;
		raiseDivuOvf(r, VEC_A);
		r.cpu.writeLong(DVCR, DVCR_OVFIE);
		r.unmask();
		r.steps(STEPS);
		char d[96];
		snprintf(d, sizeof(d), "R8 %d != 0", r.cpu.r[8]);
		check("divu_cleared_before_served", r.cpu.r[8] == 0, d);
	}
	{
		Rig r;
		raiseDivuOvf(r, VEC_A);
		r.cpu.writeLong(DVCR, DVCR_OVF);
		r.unmask();
		r.steps(STEPS);
		char d[96];
		snprintf(d, sizeof(d), "R8 %d != 0", r.cpu.r[8]);
		check("divu_enable_cleared_before_served", r.cpu.r[8] == 0, d);
	}

	// Order: WDT ITI before BSC CMI
	{
		Rig r;
		raiseBscCmf(r, VEC_B);
		raiseWdtOvf(r, VEC_A);
		r.unmask();
		int h = r.firstHandler();
		char d[96];
		snprintf(d, sizeof(d), "handler %d != 8", h);
		check("wdt_iti_before_bsc_cmi", h == 8, d);
	}

	// Order: DMAC0 before DMAC1
	{
		Rig r;
		raiseDmacTe(r, 1, VEC_B);
		raiseDmacTe(r, 0, VEC_A);
		r.unmask();
		int h = r.firstHandler();
		char d[96];
		snprintf(d, sizeof(d), "handler %d != 8", h);
		check("dmac0_before_dmac1", h == 8, d);
	}

	// Order: FRT ICI before OVI
	{
		Rig r;
		raiseFrtOvf(r, VEC_B);
		raiseFrtIcf(r, VEC_A);
		r.unmask();
		int h = r.firstHandler();
		char d[96];
		snprintf(d, sizeof(d), "handler %d != 8", h);
		check("frt_ici_before_ovi", h == 8, d);
	}

	// Order: IRL before on-chip
	{
		Rig r;
		raiseFrtOvf(r, VEC_B);
		r.cpu.requestInterrupt(LEVEL, VEC_A);
		r.unmask();
		int h = r.firstHandler();
		char d[96];
		snprintf(d, sizeof(d), "handler %d != 8", h);
		check("irl_before_onchip", h == 8, d);
	}

	// Order: Higher level first
	{
		Rig r;
		raiseFrtOvf(r, VEC_B);
		raiseDivuOvf(r, VEC_A);
		r.cpu.writeWord(IPRA, (LEVEL + 1) << 12);
		r.unmask();
		int h = r.firstHandler();
		char d[96];
		snprintf(d, sizeof(d), "handler %d != 8", h);
		check("higher_level_first", h == 8, d);
	}

	return g_fail ? 1 : 0;
}