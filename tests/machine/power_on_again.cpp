/**
 *    Name:         power_on_again.cpp
 *    Description:  The machine powering on again in one process (#332): two small SH-2 programs stand for the BIOS
 *                  (no Sega code: their instructions are written here from the SH7604 manual's code tables), each
 *                  leaving its own marks in the memories, the VDP2's registers and the field's timing. In one
 *                  process the first program is powered on (the process's own start, the reference), then the
 *                  other, then the first again, which must end in the state its first power-on ended in, field
 *                  for field. The control: the two programs end in different states, and each one's marks are
 *                  where it wrote them, so a program that didn't run, or two that leave the same machine, can't
 *                  pass. The order is the argument (ab or ba), so each program is a process's reference once.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace
{
	using namespace saturn::machine;

	// The boot ROM's size (512 KB, 00000000H-0007FFFFH) and where the programs start, past the vectors.
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x100;
	// Power-on reset: the SH-2 takes its PC from vector 0 and its SP from vector 1 (SH7604 manual, table 4.4).
	constexpr uint32_t RESET_SP = 0x06100000;
	constexpr int FRAMES = 20;

	// The areas each program writes, through their cache-through addresses: work RAM high and low, the sound RAM, the
	// VDP1's and the VDP2's VRAM, and the VDP2's registers (ST-058-R2 p. 16: TVMD at 25F80000H; p. 48: BGON at
	// 25F80020H).
	constexpr uint32_t WRAM_H = 0x26000000;
	constexpr uint32_t WRAM_L = 0x20200000;
	constexpr uint32_t SOUND_RAM = 0x25A00000;
	constexpr uint32_t VDP1_VRAM = 0x25C00000;
	constexpr uint32_t VDP2_VRAM = 0x25E00000;
	constexpr uint32_t VDP2_REGS = 0x25F80000;
	constexpr uint32_t VDP2_BGON = 0x25F80020;
	constexpr uint32_t BGON_OFFSET = 0x20;
	constexpr uint32_t TVMD_OFFSET = 0x00;

	// A program: what it writes, how much of each area, and one mark it leaves at an address of its own.
	struct Program
	{
		const char* name;
		uint32_t seed;        // the first longword written
		uint32_t step;        // added to it after every write
		uint32_t mask;        // the window of each area it fills, from its base
		uint32_t tvmd;        // its TV mode: DISP, VRESO, HRESO (ST-058-R2 p. 16)
		uint32_t markAt;      // a word written once
		uint32_t mark;
	};
	// A fills 64 KB of each area at 320x224; B fills 128 KB at 352x240 and turns NBG0 on: what B leaves past A's
	// window and in BGON, A doesn't write again, so a machine that kept them would show in A's second run.
	const Program PROGRAM_A = { "A", 0x11111111u, 0x01010101u, 0x0000FFFCu, 0x8000u, WRAM_H + 0xF0000u, 0x00A5u };
	const Program PROGRAM_B = { "B", 0x22222222u, 0x00030007u, 0x0001FFFCu, 0x8011u, VDP2_BGON, 0x0001u };

	// The SH7604's instruction codes (hardware manual, tables 2.12-2.16; tests/sh2/sh7604_codes.h lists them).
	uint16_t movlPc(int n, int disp) { return static_cast<uint16_t>(0xD000 | (n << 8) | (disp & 0xFF)); }    // MOV.L @(disp,PC),Rn  1101nnnndddddddd
	uint16_t movwStore(int n, int m) { return static_cast<uint16_t>(0x2001 | (n << 8) | (m << 4)); }          // MOV.W Rm,@Rn          0010nnnnmmmm0001
	uint16_t movReg(int n, int m) { return static_cast<uint16_t>(0x6003 | (n << 8) | (m << 4)); }             // MOV Rm,Rn             0110nnnnmmmm0011
	uint16_t andReg(int n, int m) { return static_cast<uint16_t>(0x2009 | (n << 8) | (m << 4)); }             // AND Rm,Rn             0010nnnnmmmm1001
	uint16_t movlR0(int n, int m) { return static_cast<uint16_t>(0x0006 | (n << 8) | (m << 4)); }             // MOV.L Rm,@(R0,Rn)     0000nnnnmmmm0110
	uint16_t addImm(int n, int i) { return static_cast<uint16_t>(0x7000 | (n << 8) | (i & 0xFF)); }           // ADD #imm,Rn           0111nnnniiiiiiii
	uint16_t addReg(int n, int m) { return static_cast<uint16_t>(0x300C | (n << 8) | (m << 4)); }             // ADD Rm,Rn             0011nnnnmmmm1100
	uint16_t bra(int disp) { return static_cast<uint16_t>(0xA000 | (disp & 0xFFF)); }                         // BRA disp              1010dddddddddddd
	const uint16_t NOP = 0x0009;                                                                              // NOP                   0000000000001001

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
		rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
	}

	// The program as a boot ROM: the reset vectors, the code, then its literals. Each MOV.L @(disp,PC) reads
	// (PC & ~3) + 4 + disp * 4 (table 2.12's note), so the displacements are worked out from where each one sits.
	std::vector<uint8_t> romOf(const Program& p)
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, CODE_AT);
		putLong(rom, 4, RESET_SP);
		// The literals, in the order the loads take them, and the register each one goes to.
		struct Literal { int reg; uint32_t value; };
		const Literal literals[] = {
			{ 1, WRAM_H }, { 6, WRAM_L }, { 7, SOUND_RAM }, { 8, VDP1_VRAM }, { 9, VDP2_VRAM },
			{ 2, p.seed }, { 12, p.step }, { 11, p.mask }, { 4, VDP2_REGS }, { 5, p.tvmd }, { 13, p.markAt }, { 3, p.mark },
		};
		const int LOADS = static_cast<int>(sizeof literals / sizeof literals[0]);
		std::vector<uint16_t> code;
		std::vector<uint32_t> loadAt;
		// Loads 0-9, the TVMD write, loads 10-11, the mark's write: the literals' place is known once the code's
		// length is, so the loads are patched after.
		for(int i = 0; i < 10; i++) { loadAt.push_back(CODE_AT + 2 * static_cast<uint32_t>(code.size())); code.push_back(0); }
		code.push_back(movwStore(4, 5));      // TVMD = r5
		for(int i = 10; i < LOADS; i++) { loadAt.push_back(CODE_AT + 2 * static_cast<uint32_t>(code.size())); code.push_back(0); }
		code.push_back(movwStore(13, 3));     // the mark: @r13 = r3
		const size_t loop = code.size();
		code.push_back(movReg(0, 10));        // r0 = r10, the offset
		code.push_back(andReg(0, 11));        // r0 &= the window
		code.push_back(movlR0(1, 2));         // each area's longword at the offset = r2
		code.push_back(movlR0(6, 2));
		code.push_back(movlR0(7, 2));
		code.push_back(movlR0(8, 2));
		code.push_back(movlR0(9, 2));
		code.push_back(addImm(10, 4));        // the next longword
		code.push_back(addReg(2, 12));        // the next value
		const uint32_t braAt = CODE_AT + 2 * static_cast<uint32_t>(code.size());
		const uint32_t loopAt = CODE_AT + 2 * static_cast<uint32_t>(loop);
		code.push_back(bra((static_cast<int>(loopAt) - static_cast<int>(braAt + 4)) / 2));   // BRA: PC + 4 + disp * 2 (table 2.16)
		code.push_back(NOP);                  // its delay slot
		const uint32_t poolAt = (CODE_AT + 2 * static_cast<uint32_t>(code.size()) + 3) & ~3u;
		for(int i = 0; i < LOADS; i++)
		{
			const uint32_t at = poolAt + 4 * static_cast<uint32_t>(i);
			putLong(rom, at, literals[i].value);
			const uint32_t base = (loadAt[i] & ~3u) + 4;
			code[(loadAt[i] - CODE_AT) / 2] = movlPc(literals[i].reg, static_cast<int>((at - base) / 4));
		}
		for(size_t i = 0; i < code.size(); i++)
		{
			rom[CODE_AT + 2 * i] = static_cast<uint8_t>(code[i] >> 8);
			rom[CODE_AT + 2 * i + 1] = static_cast<uint8_t>(code[i]);
		}
		return rom;
	}

	// FNV-1a 32, as chevoz_headless --trace hashes the memories.
	uint32_t fnv1a(const uint8_t* data, size_t size)
	{
		uint32_t h = 0x811C9DC5u;
		for(size_t i = 0; i < size; i++) { h ^= data[i]; h *= 0x01000193u; }
		return h;
	}

	std::string hex8(uint32_t v)
	{
		char text[16];
		std::snprintf(text, sizeof text, "%08x", static_cast<unsigned>(v));
		return text;
	}

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	// Powers the machine on with the program as its BIOS (as CoreThread::start does: build, then the BIOS), runs it
	// and returns the state every field ended in: the trace's fields, the field's lines and the frame composed.
	std::vector<std::string> powerOn(const Program& p)
	{
		build();
		const std::vector<uint8_t> rom = romOf(p);
		applyBios("power_on_again.bin", rom.data(), rom.size());
		std::vector<std::string> fields;
		for(int f = 0; f < FRAMES; f++)
		{
			runFrame();
			bool displayOff = false;
			std::string error;
			const bool composed = composeFrame(displayOff, error);
			std::ostringstream line;
			line << "f=" << f << " m=" << hex8(cpu->pc) << " mc=" << cpu->cycles << " s=" << hex8(cpuSlave->pc)
				<< " sc=" << cpuSlave->cycles << " sh=" << (bus.smpcSlaveOn ? 1 : 0)
				<< " wl=" << hex8(fnv1a(bus.wramLow.data(), bus.wramLow.size()))
				<< " wh=" << hex8(fnv1a(bus.wramHigh.data(), bus.wramHigh.size()))
				<< " vr=" << hex8(fnv1a(bus.vdp2Vram.data(), bus.vdp2Vram.size()))
				<< " v1=" << hex8(fnv1a(bus.vdp1Vram.data(), bus.vdp1Vram.size()))
				<< " sr=" << hex8(fnv1a(bus.soundRam.data(), bus.soundRam.size()))
				<< " rt=" << bus.rtcMs << " lines=" << bus.linesPerFrame << " frames=" << framesEmulated
				<< " fb=" << (composed ? hex8(fnv1a(vdp2->fb.data(), vdp2->fb.size())) : "error " + error)
				<< ' ' << vdp2->width << 'x' << vdp2->height;
			fields.push_back(line.str());
		}
		return fields;
	}

	uint32_t wramHighWord(uint32_t address)
	{
		const uint32_t at = address - WRAM_H;
		return (static_cast<uint32_t>(bus.wramHigh[at]) << 8) | bus.wramHigh[at + 1];
	}

	// Its marks, read back from the machine it left: TVMD, and the mark (a word of work RAM for A, BGON for B).
	void checkMarks(const Program& p, const char* when)
	{
		const uint32_t tvmd = vdp2->_r(TVMD_OFFSET);
		check(tvmd == p.tvmd, std::string(p.name) + " " + when + ": TVMD reads " + hex8(tvmd) + ", the program wrote " + hex8(p.tvmd));
		const uint32_t mark = (p.markAt == VDP2_BGON) ? vdp2->_r(BGON_OFFSET) : wramHighWord(p.markAt);
		check(mark == p.mark, std::string(p.name) + " " + when + ": its mark reads " + hex8(mark) + ", the program wrote " + hex8(p.mark));
	}

	// The first field where two runs part, or "" when they don't.
	std::string firstDifference(const std::vector<std::string>& a, const std::vector<std::string>& b)
	{
		for(size_t i = 0; i < a.size() && i < b.size(); i++)
			if(a[i] != b[i]) return a[i] + "\n       against " + b[i];
		return a.size() == b.size() ? "" : "a different number of fields";
	}
}

int main(int argc, char** argv)
{
	using namespace saturn::machine;
	const std::string order = argc > 1 ? argv[1] : "ab";
	if(order != "ab" && order != "ba") { std::fprintf(stderr, "usage: %s ab|ba\n", argv[0]); return 2; }
	const Program& first = order == "ab" ? PROGRAM_A : PROGRAM_B;
	const Program& second = order == "ab" ? PROGRAM_B : PROGRAM_A;

	const std::vector<std::string> reference = powerOn(first);   // the process's first power-on: a fresh machine
	checkMarks(first, "first power-on");
	const std::vector<std::string> other = powerOn(second);
	checkMarks(second, "after the other");
	check(!firstDifference(reference, other).empty(), std::string("control: ") + first.name + " and " + second.name + " end in different states");
	const std::vector<std::string> again = powerOn(first);
	checkMarks(first, "powered on again");
	const std::string difference = firstDifference(again, reference);
	check(difference.empty(), std::string(first.name) + " powered on again after " + second.name + ": every one of its " +
		std::to_string(FRAMES) + " fields as at its first power-on" + (difference.empty() ? "" : ":\n       " + difference));
	powerOff();
	check(!cpu && !cpuSlave && !vdp1 && !vdp2 && !reader && !cart && framesEmulated == 0 && !biosLoaded, "powerOff leaves no chip, disc or frame behind");

	std::printf(failures ? "FAILED: %d\n" : "all passed\n", failures);
	return failures ? 1 : 0;
}
