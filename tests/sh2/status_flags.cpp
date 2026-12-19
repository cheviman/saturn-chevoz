/**
 *    Name:         status_flags.cpp
 *    Description:  The SH-2's on-chip status flags outside the FRT (#140): SSR's TDRE, RDRF, ORER, FER and PER (13.2.7,
 *                  p. 342), WTCSR's OVF (12.2.2, p. 322), RSTCSR's WOVF (12.2.3, p. 324), CHCR's TE (9.2.4, p. 240)
 *                  and DMAOR's AE and NMIF (table 9.2, p. 235, notes 1 and 2), and FTCSR's (11.2.5, pp. 300-301)
 *                  through a word written at H'FE10. Each is cleared by a 0 only when written after a read that gave
 *                  1, a 1 written leaves it, and no write raises it. Each register: not read; read at 0 and raised
 *                  before the write (a flag raised between the program's read and its write, the window cheviman/saturn-fullset#327 found
 *                  on FTCSR); read at 1; with SSR, a second flag raised between the read and the write; and the read
 *                  kept by a save state. The flags are looked at in the emulator's fields, since a read through
 *                  the CPU counts as the program's. The expected values are the manual's, not the emulator's.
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
#include <memory>

namespace
{
	// 1 MB of flat RAM, mirrored over the whole space, as refresh.cpp's.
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

	// The registers and their bits: tables 13.2 (p. 335), 12.2 (p. 321), 9.2 (p. 235) and 11.2 (p. 297).
	constexpr uint32_t SSR = 0xFFFFFE04;
	// RDRF and ORER are raised by the receiver, which the emulator doesn't model: the test raises them in the register.
	constexpr uint8_t SSR_RDRF = 0x40, SSR_ORER = 0x20;
	constexpr int SSR_OFF = 0x04;

	constexpr uint32_t WTCSR = 0xFFFFFE80;
	constexpr uint16_t WDT_KEY_WTCSR = 0xA5;
	constexpr uint16_t WDT_KEY_WTCNT = 0x5A;
	constexpr uint32_t RSTCSR_R = 0xFFFFFE83;
	constexpr uint32_t RSTCSR_W = 0xFFFFFE82;
	constexpr uint16_t RSTCSR_CLEAR = 0xA500;
	constexpr uint8_t WTCSR_OVF = 0x80, WTCSR_WT = 0x40, WTCSR_TME = 0x20;
	constexpr uint8_t RSTCSR_WOVF = 0x80;
	constexpr int WTCSR_OFF = 0x80, RSTCSR_OFF = 0x83;

	constexpr uint32_t SAR0 = 0xFFFFFF80;
	constexpr uint32_t DAR0 = 0xFFFFFF84;
	constexpr uint32_t TCR0 = 0xFFFFFF88;
	constexpr uint32_t CHCR0 = 0xFFFFFF8C;
	constexpr uint32_t DMAOR = 0xFFFFFFB0;
	constexpr uint32_t CHCR_DE = 0x1, CHCR_TE = 0x2, CHCR_AR = 0x200, CHCR_SM_INC = 0x1000, CHCR_DM_INC = 0x4000,
		CHCR_TS_WORD = 0x400;
	constexpr uint32_t DMAOR_DME = 0x1, DMAOR_NMIF = 0x2, DMAOR_AE = 0x4;

	constexpr uint32_t TIER = 0xFFFFFE10;
	constexpr int FTCSR_OFF = 0x11;
	constexpr uint8_t ICF = 0x80;

	constexpr uint16_t OP_NOP = 0x0009;

	bool g_fail = false;

	void check(const char* name, uint32_t got, uint32_t expected)
	{
		if(got == expected) printf("PASS %s\n", name);
		else
		{
			printf("FAIL %s: expected %X, got %X\n", name, expected, got);
			g_fail = true;
		}
	}

	struct Rig
	{
		// On the heap: its 1 MB is all of a Windows program's stack.
		std::unique_ptr<FlatBus> bus = std::make_unique<FlatBus>();
		saturn::Sh2 cpu{ *bus, "master" };

		Rig()
		{
			for(uint32_t a = 0; a < bus->ram.size(); a += 2) bus->writeWord(a, OP_NOP);
			cpu.pc = 0x1000;
		}
	};

	uint8_t ssr(Rig& r) { return r.cpu.internalRegs[SSR_OFF]; }
	uint8_t wtcsr(Rig& r) { return r.cpu.internalRegs[WTCSR_OFF]; }
	uint8_t rstcsr(Rig& r) { return r.cpu.internalRegs[RSTCSR_OFF]; }
	uint32_t chcr(Rig& r) { return r.cpu.dmac.chcr[0]; }
	uint32_t dmaor(Rig& r) { return r.cpu.dmac.dmaor; }
	uint8_t ftcsr(Rig& r) { return r.cpu.internalRegs[FTCSR_OFF]; }

	void wdtOverflow(Rig& r, bool watchdog)
	{
		r.cpu.writeWord(WTCSR, (WDT_KEY_WTCNT << 8) | 0xFF);
		r.cpu.writeWord(WTCSR, (WDT_KEY_WTCSR << 8) | WTCSR_TME | (watchdog ? WTCSR_WT : 0));
		for(int i = 0; i < 8; i++) r.cpu.step();
	}

	void wdtWrite(Rig& r, uint8_t data) { r.cpu.writeWord(WTCSR, (WDT_KEY_WTCSR << 8) | data); }

	void dmaDone(Rig& r)
	{
		r.cpu.writeLong(SAR0, 0x4000);
		r.cpu.writeLong(DAR0, 0x5000);
		r.cpu.writeLong(TCR0, 1);
		r.cpu.writeLong(DMAOR, DMAOR_DME);
		r.cpu.writeLong(CHCR0, CHCR_AR | CHCR_SM_INC | CHCR_DM_INC | CHCR_DE);
	}

	void dmaError(Rig& r)
	{
		r.cpu.writeLong(SAR0, 0x4001);
		r.cpu.writeLong(DAR0, 0x5000);
		r.cpu.writeLong(TCR0, 1);
		r.cpu.writeLong(DMAOR, DMAOR_DME);
		r.cpu.writeLong(CHCR0, CHCR_AR | CHCR_TS_WORD | CHCR_SM_INC | CHCR_DM_INC | CHCR_DE);
	}
}

int main()
{
	// SSR
	{
		Rig r;
		r.cpu.internalRegs[SSR_OFF] |= SSR_RDRF;
		r.cpu.writeByte(SSR, static_cast<uint8_t>(~SSR_RDRF));
		check("ssr_not_read", ssr(r) & SSR_RDRF, SSR_RDRF);
	}
	{
		Rig r;
		(void)r.cpu.readByte(SSR);
		r.cpu.internalRegs[SSR_OFF] |= SSR_RDRF;
		r.cpu.writeByte(SSR, static_cast<uint8_t>(~SSR_RDRF));
		check("ssr_read_at_0", ssr(r) & SSR_RDRF, SSR_RDRF);
	}
	{
		Rig r;
		r.cpu.internalRegs[SSR_OFF] |= SSR_RDRF;
		(void)r.cpu.readByte(SSR);
		r.cpu.writeByte(SSR, static_cast<uint8_t>(~SSR_RDRF));
		check("ssr_read_as_1", ssr(r) & SSR_RDRF, 0);
		r.cpu.writeByte(SSR, 0xFF);
		check("ssr_no_write_raises", ssr(r) & SSR_RDRF, 0);
	}
	{
		Rig r;
		r.cpu.internalRegs[SSR_OFF] |= SSR_RDRF;
		(void)r.cpu.readByte(SSR);
		r.cpu.internalRegs[SSR_OFF] |= SSR_ORER;
		r.cpu.writeByte(SSR, static_cast<uint8_t>(~(SSR_RDRF | SSR_ORER)));
		check("ssr_raised_between", ssr(r) & (SSR_RDRF | SSR_ORER), SSR_ORER);
	}
	{
		Rig saved;
		saved.cpu.internalRegs[SSR_OFF] |= SSR_RDRF;
		(void)saved.cpu.readByte(SSR);
		saturn::StateIo out;
		saved.cpu.serialize(out);

		Rig loaded;
		saturn::StateIo in(out.data);
		loaded.cpu.serialize(in);
		loaded.cpu.writeByte(SSR, static_cast<uint8_t>(~SSR_RDRF));
		check("ssr_state_keeps_the_read", ssr(loaded) & SSR_RDRF, 0);
	}
	{
		Rig r;
		r.cpu.internalRegs[SSR_OFF] |= SSR_RDRF;
		r.cpu.writeWord(SSR, 0x0000);
		check("ssr_word_write_not_read", ssr(r) & SSR_RDRF, SSR_RDRF);
		(void)r.cpu.readWord(SSR);
		r.cpu.writeWord(SSR, 0x0000);
		check("ssr_word_write_read", ssr(r) & SSR_RDRF, 0);
	}

	// WTCSR
	{
		Rig r;
		wdtOverflow(r, false);
		wdtWrite(r, 0);
		check("wtcsr_not_read", wtcsr(r) & WTCSR_OVF, WTCSR_OVF);
	}
	{
		Rig r;
		(void)r.cpu.readByte(WTCSR);
		wdtOverflow(r, false);
		wdtWrite(r, 0);
		check("wtcsr_read_at_0", wtcsr(r) & WTCSR_OVF, WTCSR_OVF);
	}
	{
		Rig r;
		wdtOverflow(r, false);
		(void)r.cpu.readByte(WTCSR);
		wdtWrite(r, 0);
		check("wtcsr_read_as_1", wtcsr(r) & WTCSR_OVF, 0);
		wdtWrite(r, WTCSR_OVF);
		check("wtcsr_no_write_raises", wtcsr(r) & WTCSR_OVF, 0);
	}
	{
		Rig saved;
		wdtOverflow(saved, false);
		(void)saved.cpu.readByte(WTCSR);
		saturn::StateIo out;
		saved.cpu.serialize(out);

		Rig loaded;
		saturn::StateIo in(out.data);
		loaded.cpu.serialize(in);
		wdtWrite(loaded, 0);
		check("wtcsr_state_keeps_the_read", wtcsr(loaded) & WTCSR_OVF, 0);
	}

	// RSTCSR
	{
		Rig r;
		wdtOverflow(r, true);
		r.cpu.writeWord(RSTCSR_W, RSTCSR_CLEAR);
		check("rstcsr_not_read", rstcsr(r) & RSTCSR_WOVF, RSTCSR_WOVF);
	}
	{
		Rig r;
		(void)r.cpu.readByte(RSTCSR_R);
		wdtOverflow(r, true);
		r.cpu.writeWord(RSTCSR_W, RSTCSR_CLEAR);
		check("rstcsr_read_at_0", rstcsr(r) & RSTCSR_WOVF, RSTCSR_WOVF);
	}
	{
		Rig r;
		wdtOverflow(r, true);
		(void)r.cpu.readByte(RSTCSR_R);
		r.cpu.writeWord(RSTCSR_W, RSTCSR_CLEAR);
		check("rstcsr_read_as_1", rstcsr(r) & RSTCSR_WOVF, 0);
		r.cpu.writeWord(RSTCSR_W, 0x5A00 | 0x60);
		check("rstcsr_no_write_raises", rstcsr(r) & RSTCSR_WOVF, 0);
	}
	{
		Rig saved;
		wdtOverflow(saved, true);
		(void)saved.cpu.readByte(RSTCSR_R);
		saturn::StateIo out;
		saved.cpu.serialize(out);

		Rig loaded;
		saturn::StateIo in(out.data);
		loaded.cpu.serialize(in);
		loaded.cpu.writeWord(RSTCSR_W, RSTCSR_CLEAR);
		check("rstcsr_state_keeps_the_read", rstcsr(loaded) & RSTCSR_WOVF, 0);
	}

	// CHCR
	{
		Rig r;
		dmaDone(r);
		r.cpu.writeLong(CHCR0, chcr(r) & ~CHCR_TE & ~CHCR_DE);
		check("chcr_not_read", chcr(r) & CHCR_TE, CHCR_TE);
	}
	{
		Rig r;
		(void)r.cpu.readLong(CHCR0);
		dmaDone(r);
		r.cpu.writeLong(CHCR0, chcr(r) & ~CHCR_TE & ~CHCR_DE);
		check("chcr_read_at_0", chcr(r) & CHCR_TE, CHCR_TE);
	}
	{
		Rig r;
		dmaDone(r);
		(void)r.cpu.readLong(CHCR0);
		r.cpu.writeLong(CHCR0, chcr(r) & ~CHCR_TE & ~CHCR_DE);
		check("chcr_read_as_1", chcr(r) & CHCR_TE, 0);
		r.cpu.writeLong(CHCR0, CHCR_TE);
		check("chcr_no_write_raises", chcr(r) & CHCR_TE, 0);
	}
	{
		Rig saved;
		dmaDone(saved);
		(void)saved.cpu.readLong(CHCR0);
		saturn::StateIo out;
		saved.cpu.serialize(out);

		Rig loaded;
		saturn::StateIo in(out.data);
		loaded.cpu.serialize(in);
		loaded.cpu.writeLong(CHCR0, chcr(loaded) & ~CHCR_TE & ~CHCR_DE);
		check("chcr_state_keeps_the_read", chcr(loaded) & CHCR_TE, 0);
	}

	// DMAOR
	{
		Rig r;
		dmaError(r);
		r.cpu.writeLong(DMAOR, 0);
		check("dmaor_not_read", dmaor(r) & DMAOR_AE, DMAOR_AE);
	}
	{
		Rig r;
		(void)r.cpu.readLong(DMAOR);
		dmaError(r);
		r.cpu.writeLong(DMAOR, 0);
		check("dmaor_read_at_0", dmaor(r) & DMAOR_AE, DMAOR_AE);
	}
	{
		Rig r;
		dmaError(r);
		(void)r.cpu.readLong(DMAOR);
		r.cpu.writeLong(DMAOR, 0);
		check("dmaor_read_as_1", dmaor(r) & DMAOR_AE, 0);
		r.cpu.writeLong(DMAOR, DMAOR_AE | DMAOR_NMIF);
		check("dmaor_no_write_raises", dmaor(r) & (DMAOR_AE | DMAOR_NMIF), 0);
	}
	{
		Rig saved;
		dmaError(saved);
		(void)saved.cpu.readLong(DMAOR);
		saturn::StateIo out;
		saved.cpu.serialize(out);

		Rig loaded;
		saturn::StateIo in(out.data);
		loaded.cpu.serialize(in);
		loaded.cpu.writeLong(DMAOR, 0);
		check("dmaor_state_keeps_the_read", dmaor(loaded) & DMAOR_AE, 0);
	}

	// FTCSR
	{
		Rig r;
		r.cpu.inputCapture();
		r.cpu.writeWord(TIER, 0x0100);
		check("ftcsr_word_not_read", ftcsr(r) & ICF, ICF);
	}
	{
		Rig r;
		r.cpu.inputCapture();
		(void)r.cpu.readWord(TIER);
		r.cpu.writeWord(TIER, 0x0100);
		check("ftcsr_word_read_as_1", ftcsr(r) & ICF, 0);
		r.cpu.writeWord(TIER, 0x01FF);
		check("ftcsr_word_no_write_raises", ftcsr(r) & ICF, 0);
	}
	{
		Rig saved;
		saved.cpu.inputCapture();
		(void)saved.cpu.readWord(TIER);
		saturn::StateIo out;
		saved.cpu.serialize(out);

		Rig loaded;
		saturn::StateIo in(out.data);
		loaded.cpu.serialize(in);
		loaded.cpu.writeWord(TIER, 0x0100);
		check("ftcsr_word_state_keeps_the_read", ftcsr(loaded) & ICF, 0);
	}

	return g_fail ? 1 : 0;
}