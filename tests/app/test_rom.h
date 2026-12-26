/**
 *    Name:         test_rom.h
 *    Description:  Boot ROMs written by the tests (#261, #93): a few SH-2 instructions from the SH7604 manual's
 *                  section 6 and their constants, so a run has a picture that follows the pad with no Sega BIOS.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstdint>
#include <vector>

namespace testrom
{
	constexpr size_t ROM_BYTES = 0x80000;   // the boot ROM's 512 KB
	constexpr uint32_t CODE_AT = 0x100;
	constexpr uint32_t POOL_AT = 0x400;     // the constants, within MOV.L @(disp,PC)'s 1,020 bytes of the code
	constexpr uint32_t RESET_SP = 0x06100000;

	// The program as it is written: op() appends an instruction, load() one that brings a constant into Rn.
	struct Program
	{
		std::vector<uint8_t> rom = std::vector<uint8_t>(ROM_BYTES, 0);
		uint32_t at = CODE_AT, pool = POOL_AT;

		Program() { longword(0, CODE_AT); longword(4, RESET_SP); }
		void word(uint32_t a, uint16_t v) { rom[a] = static_cast<uint8_t>(v >> 8); rom[a + 1] = static_cast<uint8_t>(v); }
		void longword(uint32_t a, uint32_t v) { word(a, static_cast<uint16_t>(v >> 16)); word(a + 2, static_cast<uint16_t>(v)); }
		void op(uint16_t v) { word(at, v); at += 2; }
		// MOV.L @(disp,PC),Rn with its constant in the pool: disp counts longs from (PC+4) with the low two bits clear.
		void load(int n, uint32_t value)
		{
			longword(pool, value);
			op(static_cast<uint16_t>(0xD000 | n << 8 | (pool - ((at + 4) & ~3u)) / 4));
			pool += 4;
		}
		void movImm(int n, int imm) { op(static_cast<uint16_t>(0xE000 | n << 8 | (imm & 0xFF))); }
		void addImm(int n, int imm) { op(static_cast<uint16_t>(0x7000 | n << 8 | (imm & 0xFF))); }
		void storeByte(int m, int n) { op(static_cast<uint16_t>(0x2000 | n << 8 | m << 4)); }
		void storeWord(int m, int n) { op(static_cast<uint16_t>(0x2001 | n << 8 | m << 4)); }
		void storeLong(int m, int n) { op(static_cast<uint16_t>(0x2002 | n << 8 | m << 4)); }
		// The SATURN pad read in SH-2 direct mode (ST-169-R1 p.7-9) through the PDR Rp points at: the four TH/TR
		// selects, their nibbles put together in Rd. R0 is used.
		void readPad(int p, int d)
		{
			for(int select = 0; select < 4; select++)
			{
				movImm(0, select << 5);
				storeByte(0, p);
				op(static_cast<uint16_t>(0x6000 | p << 4));                    // MOV.B @Rp,R0
				op(0xC90F);                                                    // AND #15,R0
				if(select >= 2) op(0x4018);                                    // SHLL8 R0
				if(select & 1) { op(0x4008); op(0x4008); }                     // SHLL2 R0, twice
				if(select == 0) op(static_cast<uint16_t>(0x6003 | d << 8));    // MOV R0,Rd
				else op(static_cast<uint16_t>(0x200B | d << 8));               // OR R0,Rd
			}
		}
		// BRA `to` and its delay slot's NOP.
		void branch(uint32_t to)
		{
			const int disp = (static_cast<int>(to) - static_cast<int>(at + 4)) / 2;
			op(static_cast<uint16_t>(0xA000 | (disp & 0xFFF)));
			op(0x0009);
		}
	};
}
