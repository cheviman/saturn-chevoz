/**
 *    Name:         frt_temp.cpp
 *    Description:  The SH-2 FRT's TEMP register (#120). FRC, OCRA, OCRB and FICR are 16 bits behind an 8-bit data bus,
 *                  so the CPU reaches them through one 8-bit TEMP (SH7604 hardware manual 11.3, p. 304): reading the
 *                  upper byte of FRC or FICR copies the lower byte to TEMP and reading the lower byte gives TEMP;
 *                  writing the upper byte of FRC or OCR stores TEMP and writing the lower byte writes TEMP and it.
 *                  OCRA's and OCRB's reads skip TEMP, and a word access is the two byte accesses, upper first. The
 *                  carry case is the one the native got 256 low; the read with no carry is the control, which the
 *                  native passed before. The expected values are the manual's, not the emulator's.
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

	// The FRT's registers (Table 11.2, p. 297) and TOCR's OCRS bit (11.2.6).
	constexpr uint32_t TIER = 0xFFFFFE10;
	constexpr uint32_t FRC_H = 0xFFFFFE12;
	constexpr uint32_t FRC_L = 0xFFFFFE13;
	constexpr uint32_t OCR_H = 0xFFFFFE14;
	constexpr uint32_t OCR_L = 0xFFFFFE15;
	constexpr uint32_t TCR = 0xFFFFFE16;
	constexpr uint32_t TOCR = 0xFFFFFE17;
	constexpr uint32_t FICR_H = 0xFFFFFE18;
	constexpr uint32_t FICR_L = 0xFFFFFE19;
	constexpr uint8_t TOCR_OCRS = 0x10;
	// phi/8, the fastest the FRC counts (TCR's CKS1-0 at 00, 11.2.6).
	constexpr int32_t CYCLES_A_COUNT = 8;
	constexpr uint16_t OP_NOP = 0x0009;

	bool g_fail = false;

	void check(const char* name, uint32_t got, uint32_t expected)
	{
		if(got == expected) printf("PASS %s\n", name);
		else
		{
			printf("FAIL %s: expected %04X, got %04X\n", name, expected, got);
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

		void setFrc(uint16_t v)
		{
			cpu.writeByte(FRC_H, static_cast<uint8_t>(v >> 8));
			cpu.writeByte(FRC_L, static_cast<uint8_t>(v & 0xFF));
		}

		void counts(int n)
		{
			for(int i = 0; i < n * CYCLES_A_COUNT; i++) cpu.step();
		}

		uint16_t frcNow()
		{
			// Through peekByte and not the register bank, which the counter is brought to only when somebody looks (#374)
			uint8_t temp = 0;
			const uint8_t high = cpu.peekByte(FRC_H, temp);
			return static_cast<uint16_t>((high << 8) | cpu.peekByte(FRC_L, temp));
		}
	};
}

int main()
{
	// The control: the old emulator passes it too
	{
		Rig r;
		r.setFrc(0x1234);
		uint8_t h = r.cpu.readByte(FRC_H);
		uint8_t l = r.cpu.readByte(FRC_L);
		check("read_without_a_carry", (h << 8) | l, 0x1234);
	}
	// The upper byte is read before the counter wraps, the lower after: the lower byte read is the one that was in
	// TEMP, not the live counter
	{
		Rig r;
		r.setFrc(0x12FE);
		uint8_t h = r.cpu.readByte(FRC_H);
		r.counts(3);
		uint8_t l = r.cpu.readByte(FRC_L);
		check("read_across_a_carry", (h << 8) | l, 0x12FE);
		check("live_counter_went_on", r.frcNow() >= 0x1300 ? 1 : 0, 1);
	}
	// A word access is the two byte accesses, upper first
	{
		Rig r;
		r.setFrc(0xABCD);
		check("word_read_is_upper_then_lower", r.cpu.readWord(FRC_H), 0xABCD);
	}
	// Writing the upper byte only stores TEMP, the lower byte writes the 16-bit register
	{
		Rig r;
		r.setFrc(0x0000);
		r.cpu.writeByte(FRC_H, 0x55);
		check("upper_write_only_in_temp", r.frcNow(), 0x0000);
		r.cpu.writeByte(FRC_L, 0xAA);
		check("lower_write_writes_16_bits", r.frcNow(), 0x55AA);
	}
	// A word write is the two byte writes, upper first
	{
		Rig r;
		r.cpu.writeWord(FRC_H, 0x1357);
		check("word_write", r.frcNow(), 0x1357);
	}
	// OCRA/OCRB reads do not use TEMP
	{
		Rig r;
		r.setFrc(0x4321);
		(void)r.cpu.readByte(FRC_H);
		uint8_t oh = r.cpu.readByte(OCR_H);
		uint8_t ol = r.cpu.readByte(OCR_L);
		check("ocr_read_skips_temp", (oh << 8) | ol, 0xFFFF);
		uint8_t l = r.cpu.readByte(FRC_L);
		check("temp_kept_over_ocr_read", l, 0x21);
	}
	// OCR writes go through TEMP
	{
		Rig r;
		r.cpu.writeByte(OCR_H, 0x12);
		check("ocr_upper_only_in_temp", (r.cpu.readByte(OCR_H) << 8) | r.cpu.readByte(OCR_L), 0xFFFF);
		r.cpu.writeByte(OCR_L, 0x34);
		check("ocr_lower_writes", (r.cpu.readByte(OCR_H) << 8) | r.cpu.readByte(OCR_L), 0x1234);
		// OCRS picks B: the write goes to OCRB, OCRA is kept
		r.cpu.writeByte(TOCR, 0xE0 | TOCR_OCRS);
		r.cpu.writeWord(OCR_H, 0x5678);
		check("ocrb_word", (r.cpu.readByte(OCR_H) << 8) | r.cpu.readByte(OCR_L), 0x5678);
		r.cpu.writeByte(TOCR, 0xE0);
		check("ocra_kept", (r.cpu.readByte(OCR_H) << 8) | r.cpu.readByte(OCR_L), 0x1234);
	}
	// One TEMP for all: the upper byte of FRC and the lower byte of OCR share it
	{
		Rig r;
		r.cpu.writeByte(FRC_H, 0x77);
		r.cpu.writeByte(OCR_L, 0x88);
		check("one_temp_for_all", (r.cpu.readByte(OCR_H) << 8) | r.cpu.readByte(OCR_L), 0x7788);
	}
	// FICR goes through TEMP, and is read only
	{
		Rig r;
		r.setFrc(0xABCD);
		r.cpu.inputCapture();
		uint8_t h = r.cpu.readByte(FICR_H);
		// The counter moves on without a CPU access: setFrc's write of FRC's upper byte would itself go through TEMP.
		r.cpu.internalRegs[0x12] = 0x11;
		r.cpu.internalRegs[0x13] = 0x00;
		r.cpu.inputCapture();
		uint8_t l = r.cpu.readByte(FICR_L);
		check("ficr_through_temp", (h << 8) | l, 0xABCD);
		r.cpu.writeByte(FICR_H, 0);
		r.cpu.writeByte(FICR_L, 0);
		check("ficr_is_read_only", r.cpu.readWord(FICR_H), 0x1100);
	}
	// A state saved after the upper read keeps TEMP
	{
		Rig saved;
		saved.setFrc(0x2468);
		(void)saved.cpu.readByte(FRC_H);
		saturn::StateIo out;
		saved.cpu.serialize(out);

		Rig loaded;
		saturn::StateIo in(out.data);
		loaded.cpu.serialize(in);
		check("the_state_keeps_temp", loaded.cpu.readByte(FRC_L), 0x68);
	}
	return g_fail ? 1 : 0;
}