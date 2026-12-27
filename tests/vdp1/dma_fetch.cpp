/**
 *    Name:         dma_fetch.cpp
 *    Description:  The VDP1 reads no command table while an SCU DMA's burst writes its VRAM: "When two or more devices
 *                  attempt access at the same time, the accesses are arbitrated, with writes normally given priority
 *                  over reads", and a DMA's burst runs continuously (ST-013-R3, the glossary's "access", p. vi).
 *                  Through the whole machine, an SH-2 program starts a level 0 DMA of a command list into VDP1 VRAM and
 *                  then the drawing with PTMR. The list's first table jumps to one 4 KB on, which the burst reaches
 *                  2,048 cycles in, and that one's link is what differs from the list VRAM held. The drawing ends on the
 *                  new list's draw end (COPR, 4.8, p. 55).
 *                  The control: the CPU writes that link itself, after 32 other words, each a single access between
 *                  which the VDP1 fetches: the drawing ends on the old list's draw end.
 *                  Before the fetch waited for the burst, the DMA's case ended on the old list's too.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/machine.h"

#include <cstdint>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

namespace
{
	using namespace saturn::machine;

	// The boot ROM's size (512 KB) and where the program starts, past the vectors.
	constexpr size_t ROM_BYTES = 0x80000;
	constexpr uint32_t CODE_AT = 0x200;
	// Power-on reset: the SH-2 takes its PC from vector 0 and its SP from vector 1 (SH7604 manual, table 4.4).
	constexpr uint32_t RESET_SP = 0x06100000;
	// The VDP1 through the cache-through area (ST-013-R3 Table 4.1, p. 34).
	constexpr uint32_t VRAM = 0x25C00000, VDP1_REGS = 0x25D00000;
	constexpr uint32_t PTMR = VDP1_REGS + 0x4, EDSR = VDP1_REGS + 0x10, COPR = VDP1_REGS + 0x14;
	constexpr uint32_t EDSR_CEF = 0x2;      // 4.6, p. 52
	constexpr uint32_t PTM_ON_WRITE = 0x1;  // 4.3, p. 45
	// The SCU's level 0 DMA (SCU manual, section 3.2): read and write addresses, bytes, the address adds (4 read, 2
	// written, as the B-bus takes them), enable with the start bit, and the start factor 111B, the enable itself.
	constexpr uint32_t D0R = 0x25FE0000, D0W = D0R + 4, D0C = D0R + 8, D0AD = D0R + 0xC, D0EN = D0R + 0x10, D0MD = D0R + 0x14;
	constexpr uint32_t ADD_4_2 = 0x101, EN_GO = 0x101, ON_ENABLE = 0x7;
	// Where the program keeps what it saw, and the new list it copies, in work RAM high.
	constexpr uint32_t WRAM_H = 0x26000000;
	constexpr uint32_t SEEN_AT = WRAM_H + 0xF00;
	constexpr uint32_t LIST_AT = 0x06010000;
	// The list (7.1, p. 110; CMDLINK is the address / 8): a skipped table that jumps to FAR_AT, whose own jumps to a
	// draw end at NEW_END; in the list VRAM held before, FAR_AT's jumps to OLD_END.
	constexpr uint16_t CMD_SKIP_JUMP = 0x5000, CMD_END = 0x8000;
	constexpr uint32_t FAR_AT = 0x1000, NEW_END = 0x40, OLD_END = 0x60;
	constexpr uint32_t LIST_BYTES = 0x2000;
	// The words the CPU writes before the link in the control, to VRAM no table is read from.
	constexpr int FILLER_WORDS = 32;
	constexpr uint32_t FILLER_AT = 0x4000;

	// The SH7604's instruction codes (hardware manual, tables 2.12-2.16).
	uint16_t movlPc(int n, int disp) { return static_cast<uint16_t>(0xD000 | (n << 8) | (disp & 0xFF)); }   // MOV.L @(disp,PC),Rn
	uint16_t movwStore(int n, int m) { return static_cast<uint16_t>(0x2001 | (n << 8) | (m << 4)); }        // MOV.W Rm,@Rn
	uint16_t movlStore(int n, int m) { return static_cast<uint16_t>(0x2002 | (n << 8) | (m << 4)); }        // MOV.L Rm,@Rn
	uint16_t movwLoad(int n, int m) { return static_cast<uint16_t>(0x6001 | (n << 8) | (m << 4)); }         // MOV.W @Rm,Rn
	uint16_t tst(int n, int m) { return static_cast<uint16_t>(0x2008 | (n << 8) | (m << 4)); }              // TST Rm,Rn
	uint16_t bt(int disp) { return static_cast<uint16_t>(0x8900 | (disp & 0xFF)); }                         // BT disp
	uint16_t bra(int disp) { return static_cast<uint16_t>(0xA000 | (disp & 0xFFF)); }                       // BRA disp
	const uint16_t NOP = 0x0009;

	void putLong(std::vector<uint8_t>& rom, uint32_t at, uint32_t v)
	{
		rom[at] = static_cast<uint8_t>(v >> 24); rom[at + 1] = static_cast<uint8_t>(v >> 16);
		rom[at + 2] = static_cast<uint8_t>(v >> 8); rom[at + 3] = static_cast<uint8_t>(v);
	}

	// The program. MOV.L @(disp,PC)'s target is (PC & ~3) + 4 + disp * 4 (table 2.12's note).
	std::vector<uint8_t> romOf(bool byDma)
	{
		std::vector<uint8_t> rom(ROM_BYTES, 0);
		putLong(rom, 0, CODE_AT);
		putLong(rom, 4, RESET_SP);
		struct Literal { int reg; uint32_t value; size_t at; };
		std::vector<Literal> literals;
		std::vector<uint16_t> code;
		const auto here = [&code]() { return static_cast<int>(code.size()); };
		const auto load = [&](int reg, uint32_t value) { literals.push_back({ reg, value, code.size() }); code.push_back(0); };
		const auto storeLong = [&](uint32_t at, uint32_t value) { load(1, at); load(2, value); code.push_back(movlStore(1, 2)); };
		const auto storeWord = [&](uint32_t at, uint32_t value) { load(1, at); load(2, value); code.push_back(movwStore(1, 2)); };
		load(4, PTMR);
		load(5, PTM_ON_WRITE);
		if(byDma)
		{
			storeLong(D0R, LIST_AT);
			storeLong(D0W, VRAM);
			storeLong(D0C, LIST_BYTES);
			storeLong(D0AD, ADD_4_2);
			storeLong(D0MD, ON_ENABLE);
			storeLong(D0EN, EN_GO);
			code.push_back(movwStore(4, 5));    // PTMR: the drawing, inside the burst
		}
		else
		{
			code.push_back(movwStore(4, 5));    // PTMR: the drawing, and then the list
			for(int i = 0; i < FILLER_WORDS; i++) storeWord(VRAM + FILLER_AT + 2 * static_cast<uint32_t>(i), 0);
			storeWord(VRAM + FAR_AT + 2, NEW_END / 8);
		}
		load(6, EDSR);
		load(7, EDSR_CEF);
		const int waitAt = here();
		code.push_back(movwLoad(0, 6));     // r0 = EDSR
		code.push_back(tst(0, 7));          // T = CEF is 0
		code.push_back(bt(waitAt - (here() + 2)));
		load(1, COPR);
		load(12, SEEN_AT);
		code.push_back(movwLoad(0, 1));     // r0 = COPR
		code.push_back(movlStore(12, 0));
		const int endAt = here();
		code.push_back(bra(endAt - (here() + 2)));
		code.push_back(NOP);
		const uint32_t poolAt = (CODE_AT + 2 * static_cast<uint32_t>(code.size()) + 3) & ~3u;
		for(size_t i = 0; i < literals.size(); i++)
		{
			const uint32_t at = poolAt + 4 * static_cast<uint32_t>(i);
			putLong(rom, at, literals[i].value);
			const uint32_t base = ((CODE_AT + 2 * static_cast<uint32_t>(literals[i].at)) & ~3u) + 4;
			code[literals[i].at] = movlPc(literals[i].reg, static_cast<int>((at - base) / 4));
		}
		for(size_t i = 0; i < code.size(); i++)
		{
			rom[CODE_AT + 2 * i] = static_cast<uint8_t>(code[i] >> 8);
			rom[CODE_AT + 2 * i + 1] = static_cast<uint8_t>(code[i]);
		}
		return rom;
	}

	// The three tables that matter, the far one jumping to `end`.
	void putList(std::vector<uint8_t>& to, uint32_t at, uint32_t end)
	{
		const auto word = [&](uint32_t off, uint32_t v) {
			to[at + off] = static_cast<uint8_t>(v >> 8); to[at + off + 1] = static_cast<uint8_t>(v);
		};
		word(0, CMD_SKIP_JUMP); word(2, FAR_AT / 8);
		word(FAR_AT, CMD_SKIP_JUMP); word(FAR_AT + 2, end / 8);
		word(NEW_END, CMD_END);
		word(OLD_END, CMD_END);
	}

	// COPR once the drawing ended, or 0 if it never did.
	uint32_t run(bool byDma)
	{
		build();
		const std::vector<uint8_t> rom = romOf(byDma);
		applyBios("dma_fetch.bin", rom.data(), rom.size());
		std::vector<uint8_t> vram(LIST_BYTES, 0), list(LIST_BYTES, 0);
		putList(vram, 0, OLD_END);
		putList(list, 0, NEW_END);
		for(size_t i = 0; i < LIST_BYTES; i++)
		{
			bus.vdp1Vram[i] = vram[i];
			bus.wramHigh[LIST_AT - 0x06000000 + i] = list[i];
		}
		runFrame();
		const size_t at = SEEN_AT - WRAM_H;
		return (static_cast<uint32_t>(bus.wramHigh[at + 2]) << 8) | bus.wramHigh[at + 3];
	}
}

int main()
{
	try
	{
		const uint32_t dma = run(true), cpu = run(false);
		int failures = 0;
		const auto check = [&failures](bool ok, const std::string& what) {
			std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
			if(!ok) failures++;
		};
		check(dma == NEW_END / 8, "the list an SCU DMA is writing: the far table is read after the burst (COPR " + std::to_string(dma) + ")");
		check(cpu == OLD_END / 8, "the control, the CPU's single writes: the VDP1 fetches between them (COPR " + std::to_string(cpu) + ")");
		std::printf("%d failures\n", failures);
		return failures ? 1 : 0;
	}
	catch(const std::exception& e)
	{
		std::printf("FAIL %s\n", e.what());
		return 1;
	}
}
