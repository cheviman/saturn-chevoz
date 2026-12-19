/**
 *    Name:         ftcsr.cpp
 *    Description:  The SH-2 FRT's status flags, ICF, OCFA, OCFB and OVF of FTCSR (cheviman/saturn-fullset#327): a 0 clears a flag only after
 *                  it was read while it was 1, a 1 leaves it as it was, and no write raises one (SH7604 hardware
 *                  manual 11.2.5, pp. 300-301). So a flag raised between a program's read of FTCSR and its write of
 *                  what it read stays up: the notification of one SH-2 to the other (ICF) during an FTCSR &= ~OVF. And
 *                  a save state keeps which flags were read. The expected values are the manual's, not the emulator's.
 *    Version:      0.1.0
 *    Created:      30-11-2026
 *    Modified:     30-11-2026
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

	// The FRT's registers (Table 11.2, p. 297) and FTCSR's bits (11.2.5).
	constexpr uint32_t TIER = 0xFFFFFE10;
	constexpr uint32_t FTCSR = 0xFFFFFE11;
	constexpr uint32_t FRC_H = 0xFFFFFE12;
	constexpr uint32_t FRC_L = 0xFFFFFE13;
	constexpr uint32_t TCR = 0xFFFFFE16;
	constexpr uint8_t ICF = 0x80, OCFA = 0x08, OCFB = 0x04, OVF = 0x02, CCLRA = 0x01;
	// phi/8, the fastest the FRC counts (TCR's CKS1-0 at 00, 11.2.6).
	constexpr int32_t CYCLES_A_COUNT = 8;
	constexpr uint16_t OP_NOP = 0x0009;

	bool g_fail = false;

	void check(const char* name, uint8_t got, uint8_t expected)
	{
		if(got == expected) printf("PASS %s\n", name);
		else
		{
			printf("FAIL %s: FTCSR expected %02X, got %02X\n", name, expected, got);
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
			cpu.writeByte(TCR, 0);
			cpu.writeByte(TIER, 0x01);   // no FRT interrupt: bit 0 reads 1 and is written 1 (11.2.4)
		}

		// Runs until the FRC, set to its last value before 0, has wrapped: OVF, and the compare matches of OCRA and
		// OCRB, which are H'FFFF after a reset, so they come on the count before.
		void wrap()
		{
			cpu.writeByte(FRC_H, 0xFF);
			cpu.writeByte(FRC_L, 0xFE);
			for(int32_t i = 0; i < CYCLES_A_COUNT * 4; i++) cpu.step();
		}
	};
}

int main()
{
	// No write raises a flag, and CCLRA is the one bit a program writes both ways
	{
		Rig r;
		r.cpu.writeByte(FTCSR, 0xFF);
		check("no_write_raises_a_flag", r.cpu.readByte(FTCSR), CCLRA);
		r.cpu.writeByte(FTCSR, 0);
		check("cclra_is_read_write", r.cpu.readByte(FTCSR), 0);
	}
	// ICF: raised, not read, written 0: still up. Read, then written 1: still up. Read and written 0: cleared
	{
		Rig r;
		r.cpu.inputCapture();
		r.cpu.writeByte(FTCSR, 0);
		check("icf_not_read_stays", r.cpu.readByte(FTCSR), ICF);
		r.cpu.writeByte(FTCSR, ICF);
		check("icf_written_1_stays", r.cpu.readByte(FTCSR), ICF);
		r.cpu.writeByte(FTCSR, 0);
		check("icf_read_then_0_clears", r.cpu.readByte(FTCSR), 0);
		// The read that counted was of that 1: the next one raised has not been read
		r.cpu.inputCapture();
		r.cpu.writeByte(FTCSR, 0);
		check("icf_raised_again_not_read", r.cpu.readByte(FTCSR), ICF);
	}
	// The read of a 0 doesn't count: the flag is raised after it
	{
		Rig r;
		(void)r.cpu.readByte(FTCSR);
		r.cpu.inputCapture();
		r.cpu.writeByte(FTCSR, 0);
		check("read_at_0_does_not_clear", r.cpu.readByte(FTCSR), ICF);
	}
	// cheviman/saturn-fullset#327: FTCSR &= ~OVF, as Janus's overflow handler does, with the other SH-2's notification between the read and
	// the write. OVF is cleared, the notification is not
	{
		Rig r;
		r.wrap();
		const uint8_t before = r.cpu.readByte(FTCSR);
		check("the_wrap_raises_the_three", before, OCFA | OCFB | OVF);
		r.cpu.inputCapture();
		r.cpu.writeByte(FTCSR, static_cast<uint8_t>(before & ~OVF));
		check("a_notification_between_stays", r.cpu.readByte(FTCSR), ICF | OCFA | OCFB);
		// And the three others are cleared the same way, each by its own 0
		r.cpu.writeByte(FTCSR, static_cast<uint8_t>(ICF | OCFB));
		check("ocfa_clears_alone", r.cpu.readByte(FTCSR), ICF | OCFB);
		r.cpu.writeByte(FTCSR, 0);
		check("icf_and_ocfb_clear", r.cpu.readByte(FTCSR), 0);
	}
	// A 16-bit read that carries FTCSR reads its flags too
	{
		Rig r;
		r.cpu.inputCapture();
		(void)r.cpu.readWord(TIER);
		r.cpu.writeByte(FTCSR, 0);
		check("a_word_read_counts", r.cpu.readByte(FTCSR), 0);
	}
	// A state saved between the read and the write keeps it
	{
		Rig saved;
		saved.cpu.inputCapture();
		(void)saved.cpu.readByte(FTCSR);
		saturn::StateIo out;
		saved.cpu.serialize(out);

		Rig loaded;
		saturn::StateIo in(out.data);
		loaded.cpu.serialize(in);
		loaded.cpu.writeByte(FTCSR, 0);
		check("the_state_keeps_what_was_read", loaded.cpu.readByte(FTCSR), 0);
	}
	return g_fail ? 1 : 0;
}
