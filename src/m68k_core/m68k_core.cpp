/**
 *    Name:         m68k_core.cpp
 *    Description:  Ported from htmlsaturn (comments kept).
 *    Version:      0.1.1
 *    Created:      17-11-2026
 *    Modified:     12-12-2026 (0.1.1: #164, instructionHook)
 *    Author:       Sebastian Toyos
 */
#include "sh2/sh2.h"
#include "cart/cart.h"
#include "cd/cd.h"
#include "m68k/m68k.h"
#include "m68k_core/m68k_core.h"
#include "scheduler/scheduler.h"
#include "scsp/scsp.h"
#include "scu/scu.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp1_worker/vdp1_worker.h"
#include "vdp2/vdp2.h"
#include "vdp2_worker/vdp2_worker.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cctype>
#include <algorithm>
#include <string>
#include <vector>
#include <array>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <memory>
#include <regex>
#include <map>

namespace saturn
{

// ==== chunk m68k_core_00 ====
// 68000 cpu emulator code for EstyJs
	// adapted from SAE - Scripted Amiga Emulator, created by Rupert Hausberger
	// https://github.com/naTmeg/ScriptedAmigaEmulator
	// Originally licensed under GPL v2 or later

	/*-----------------------------------------------------------------------*/

	static const bool undef = false; /* use undef */

	static const char* ccNames[] = {"T", "F", "HI", "LS", "CC", "CS", "NE", "EQ", "VC", "VS", "PL", "MI", "GE", "LT", "GT", "LE"};

	char saturn::M68kCore::szChr(int z) {
		switch (z) {
			case 0: return 'S';
			case 1: return 'B';
			case 2: return 'W';
			case 4: return 'L';
			default:
				Fatal(SAEE_CPU_Internal, "cpu.szChr() invalid size");
		}
	}

	std::string saturn::M68kCore::regsStr(uint32_t v, bool inv) {
		std::string out = "";
		for (int i = 0; i < 16; i++) {
			if (v & (1 << (inv ? 15 - i : i))) {
				if (i < 8) {
					out += 'D';
					out += static_cast<char>('0' + i);
					out += ' ';
				} else {
					out += 'A';
					out += static_cast<char>('0' + (i - 8));
					out += ' ';
				}
			}
		}
		return out;
	}

	uint8_t saturn::M68kCore::castByte(uint32_t v) {
		return static_cast<uint8_t>((v & 0x80) ? (v - 0x100) : v);
	}

	int16_t saturn::M68kCore::castWord(uint32_t v) {
		return static_cast<int16_t>((v & 0x8000) ? (v - 0x10000) : v);
	}

	uint16_t saturn::M68kCore::castUWord(uint32_t v) {
		return static_cast<uint16_t>((v < 0) ? (0x10000 + v) : v);
	}

	int32_t saturn::M68kCore::castLong(uint32_t v) {
		return static_cast<int32_t>((v & 0x80000000) ? (v - 0x100000000) : v);
	}

	uint32_t saturn::M68kCore::castULong(uint32_t v) {
		return (v < 0) ? (0x100000000 + v) : v;
	}

	// The word as the JS gives it, 0x0000-0xFFFF (//ok, 28-11-2026, #73): a port fault, not the JS's. It
	// returned int16_t, so EXT.W's r = 0xFF9D became 0xFFFFFF9D and stEA's word store,
	// (Dn & 0xFFFF0000) | v, set Dn's upper word to FFFF, where EXT.W writes only the word.
	uint16_t saturn::M68kCore::extByteToWord(uint32_t v) {
		return static_cast<uint16_t>((v & 0x80) ? (0xff00 | v) : v);
	}

	int32_t saturn::M68kCore::extByte(uint32_t v) {
		return (v & 0x80) ? ((0xffffff00 | v) & 0xffffffff) : v;
	}

	int32_t saturn::M68kCore::extWord(uint32_t v) {
		return (v & 0x8000) ? ((0xffff0000 | v) & 0xffffffff) : v;
	}

	int32_t saturn::M68kCore::add32(int32_t a, int32_t b) {
		return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b));   // (a + b) & 0xffffffff: ToInt32
	}

	/*function addAuto(a, b, z) {
	switch (z) {
	case 1: return (a + b) & 0xff;;
	case 2: return (a + b) & 0xffff;
	case 4: return (a + b) & 0xffffffff;
	default:
	Fatal(SAEE_CPU_Internal, "cpu.addAuto() invalid size");
	}
	}*/
// ==== chunk m68k_core_01 ====
int32_t M68kCore::addAuto(int32_t a, int32_t b, int z) {
		// the JS (a + b) & 0xffffffff: a SIGNED 32-bit value (ToInt32)
		const int32_t r = static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b));
		switch (z) {
			case 1: return r > 0xff ? r - 0x100 : r;
			case 2: return r > 0xffff ? r - 0x10000 : r;
			case 4: return r;   // a ToInt32 value is never > 0xffffffff
			default:
				Fatal(SAEE_CPU_Internal, "cpu.addAuto() invalid size");
		}
	}

	int32_t M68kCore::sub32(int32_t a, int32_t b) {
		return static_cast<int32_t>(static_cast<uint32_t>(a) - static_cast<uint32_t>(b));
	}

	/*	function subAuto(a, b, z) {
	switch (z) {
	case 1: return (a - b) & 0xff;
	case 2: return (a - b) & 0xffff;
	case 4: return (a - b) & 0xffffffff;
	default:
	Fatal(SAEE_CPU_Internal, "cpu.subAuto() invalid size");
	}
	}*/

	int32_t M68kCore::subAuto(int32_t a, int32_t b, int z) {
		// the JS (a - b) & 0xffffffff: a SIGNED 32-bit value (ToInt32), so r < 0 does happen
		const int32_t r = static_cast<int32_t>(static_cast<uint32_t>(a) - static_cast<uint32_t>(b));
		switch (z) {
			case 1: return r < 0 ? r + 0x100 : r;
			case 2: return r < 0 ? r + 0x10000 : r;
			case 4: return r;   // r < 0 ? r + 0x100000000 : r -> the same 32 bits
			default:
				Fatal(SAEE_CPU_Internal, "cpu.subAuto() invalid size");
		}
	}

	uint16_t M68kCore::nextOPCode() {
		uint16_t op = prefetch1;
		prefetch1 = prefetch2;
		fault.pc = regs.pc;
		fault.op = op;
		regs.pc += 2;
		prefetch2 = memory->readWord(regs.pc + 2);
		return op;
	}

	uint8_t M68kCore::nextIByte() {
		uint8_t r = prefetch1 & 0xff;
		prefetch1 = prefetch2;
		regs.pc += 2;
		prefetch2 = memory->readWord(regs.pc + 2);
		return r;
	}

	uint16_t M68kCore::nextIWord() {
		uint16_t r = prefetch1;
		prefetch1 = prefetch2;
		regs.pc += 2;
		prefetch2 = memory->readWord(regs.pc + 2);
		return r;
	}

	uint32_t M68kCore::nextILong() {
		uint32_t r = memory->readLong(regs.pc);
		regs.pc += 4;
		prefetch1 = memory->readWord(regs.pc);
		prefetch2 = memory->readWord(regs.pc + 2);
		return r;
	}

	//var scale = 1 << ((ext & 0x600) >> 9); if (scale != 1) alert('exII() scale '+scale);
	uint32_t M68kCore::exII(uint32_t base) {
		uint16_t ext = nextIWord();
		// MODIFIED (HTMLSATURN): the Saturn's 68EC000 is a 68000, which does NOT have the
		// "full extension index" (that is 68020+). The original core threw
		// Fatal(SAEE_CPU_68020_Required, ...) -> and that constant is not even
		// defined, so it blew up with a ReferenceError and hung the emulator.
		// A real 68000 always decodes the extension word as a brief one: bits 7-0 =
		// signed displacement, bit 15 = A/D, bits 14-12 = index register,
		// bit 11 = size; bits 8-10 (the 68020's scale/full) are ignored.
		int32_t disp = extByte(ext & 0xff);
		int r = (ext & 0x7000) >> 12;
		int32_t reg = (ext & 0x8000) ? regs.a[r] : regs.d[r];
		if (!(ext & 0x800)) reg = extWord(reg & 0xffff);
		return add32(add32(base, disp), reg);
	}

	M68kCore::EffAddr& M68kCore::exEA_M_rdd(EffAddr& ea, int z) {
		ea.a = ea.r;
		ea.t = T_RD;
		return ea;
	}

	M68kCore::EffAddr& M68kCore::exEA_M_rda(EffAddr& ea, int z) {
		ea.a = ea.r;
		ea.t = T_RA;
		return ea;
	}

	M68kCore::EffAddr& M68kCore::exEA_M_ria(EffAddr& ea, int z) {
		ea.a = regs.a[ea.r];
		ea.t = T_AD;
		return ea;
	}

	M68kCore::EffAddr& M68kCore::exEA_M_ripo(EffAddr& ea, int z) {
		ea.a = regs.a[ea.r];
		ea.t = T_AD;
		regs.a[ea.r] += z;
		return ea;
	}

	M68kCore::EffAddr& M68kCore::exEA_M_ripr(EffAddr& ea, int z) {
		regs.a[ea.r] -= z;
		/*if (regs.a[ea.r] < 0) {
		BUG.say(sprintf("exEA() M_ripr A%d < 0 ($%x)", ea.r, regs.a[ea.r]));
		regs.a[ea.r] += 0x100000000;
		//AMIGA.cpu.diss(fault.pc, 1);
		//AMIGA.cpu.dump();  
		//exception2(regs.a[ea.r], 0);
		}*/
		ea.a = regs.a[ea.r];
		ea.t = T_AD;
		return ea;
	}

	M68kCore::EffAddr& M68kCore::exEA_M_rid(EffAddr& ea, int z) {
		uint16_t dp = (nextIWord());
		ea.a = add32(regs.a[ea.r], extWord(dp));
		ea.t = T_AD;
		return ea;
	}

	M68kCore::EffAddr& M68kCore::exEA_M_rii(EffAddr& ea, int z) {
		ea.a = exII(regs.a[ea.r]);
		ea.t = T_AD;
		return ea;
	}

	M68kCore::EffAddr& M68kCore::exEA_M_pcid(EffAddr& ea, int z) {
		int32_t dp = extWord(nextIWord());
		ea.a = add32(regs.pc - 2, dp);
		ea.t = T_AD;
		return ea;
	}

	M68kCore::EffAddr& M68kCore::exEA_M_pcii(EffAddr& ea, int z) {
		ea.a = exII(regs.pc);
		ea.t = T_AD;
		return ea;
	}

	M68kCore::EffAddr& M68kCore::exEA_M_absw(EffAddr& ea, int z) {
		ea.a = extWord(nextIWord());
		ea.t = T_AD;
		return ea;
	}

	M68kCore::EffAddr& M68kCore::exEA_M_absl(EffAddr& ea, int z) {
		ea.a = nextILong();
		ea.t = T_AD;
		return ea;
	}

	M68kCore::EffAddr& M68kCore::exEA_M_imm(EffAddr& ea, int z) {
		if (ea.r == -1) {
			switch (z) {
				case 1: ea.a = nextIByte(); break;
				case 2: ea.a = nextIWord(); break;
				case 4: ea.a = nextILong(); break;
				default:
					Fatal(SAEE_CPU_Internal, "cpu.exEA() invalid size");
			}
		} else
			ea.a = ea.r;
		ea.t = T_IM;
		return ea;
	}

	M68kCore::EffAddr& M68kCore::exEA(EffAddr& ea, int z) {
		return exeaTable[ea.m](ea, z);
		// (the JS keeps an older version of exEA after this return: unreachable)
	}
// ==== chunk m68k_core_02 ====
int saturn::M68kCore::exEAM(EffAddr& ea) {
		/* MOVEM */
		int32_t dp;

		switch (ea.m) {
			case M_ria:
			case M_ripo:
			case M_ripr:
				ea.a = regs.a[ea.r];
				ea.t = T_AD;
				break;
			case M_rid:
				dp = extWord(nextIWord());
				ea.a = add32(regs.a[ea.r], dp);
				ea.t = T_AD;
				break;
			case M_rii:
				ea.a = exII(regs.a[ea.r]);
				ea.t = T_AD;
				break;
			case M_pcid:
				dp = extWord(nextIWord());
				ea.a = add32(regs.pc - 2, dp);
				ea.t = T_AD;
				break;
			case M_pcii:
				ea.a = exII(regs.pc);
				ea.t = T_AD;
				break;
			case M_absw:
				ea.a = extWord(nextIWord());
				ea.t = T_AD;
				break;
			case M_absl:
				ea.a = nextILong();
				ea.t = T_AD;
				break;
			case M_list: /* M_imm */
				ea.a = nextIWord();
				ea.t = T_IM;
				break;
			default:
				Fatal(SAEE_CPU_Internal, "cpu.exEAM() invalid mode (" + std::to_string(ea.m) + ")");
		}
		ea.c.fill(0);
		return 0;
	}

	uint32_t saturn::M68kCore::ldEA_T_RD(EffAddr& ea, int z) {
		switch (z) {
			case 1: return regs.d[ea.a] & 0xff;
			case 2: return regs.d[ea.a] & 0xffff;
			case 4: return regs.d[ea.a];
			default:
				Fatal(SAEE_CPU_Internal, "cpu.ldEA() T_RD invalid size");
		}
	}

	uint32_t saturn::M68kCore::ldEA_T_RA(EffAddr& ea, int z) {
		switch (z) {
			case 1: return regs.a[ea.a] & 0xff;
			case 2: return regs.a[ea.a] & 0xffff;
			case 4: return regs.a[ea.a];
			default:
				Fatal(SAEE_CPU_Internal, "cpu.ldEA() T_RA invalid size");
		}
	}

	uint32_t saturn::M68kCore::ldEA_T_AD(EffAddr& ea, int z) {
		/* The USP must not be byte-aligned */
		if (ea.m == M_ripo && ea.r == 7 && z == 1) {
			//BUG.say(sprintf('ldEA() USP ADDRESS ERROR A7 $%08x', regs.a[7]));
			regs.a[7]++;
			return static_cast<uint32_t>(static_cast<uint32_t>(memory->readWord(regs.a[7] - 2)) >> 8);
		}
		// The address error frame stacks the full 32-bit address, top byte included (//ok, 28-11-2026,
		// #73; docs/decisions.md): only A23-A1 reach the bus, so the mask is for the access, not for the
		// frame. The JS masks before exception3 too, but its `ea.a > 0xffffff` is false for a negative
		// int, so it kept the top byte only when the address came out negative (htmlsaturn's fault, left
		// as it is; export-differential.mjs mends its copy).
		const uint32_t accessAddress = static_cast<uint32_t>(ea.a);   // ea.a is int64_t; the frame takes its low 32 bits
		if (ea.a > 0xffffff) { //&& ea.m != M_absl) {
			//BUG.say(sprintf('ldEA() BUS ERROR, $%08x > 24bit, reducing address to $%08x', ea.a, ea.a & 0xffffff));
			ea.a &= 0xffffff;
		}
		if ((ea.a & 1) && z != 1) {
			//BUG.say(sprintf('ldEA() ADDRESS ERROR $%08x, pc $%08x', ea.a, fault.pc));
			//AMIGA.cpu.diss(fault.pc-8, 20);
			//AMIGA.cpu.dump();  
			exception3(accessAddress, 1);
		}
		switch (z) {
			case 1: return memory->readByte(ea.a);
			case 2: return memory->readWord(ea.a);
			case 4: return memory->readLong(ea.a);
			default:
				Fatal(SAEE_CPU_Internal, "cpu.ldEA() T_AD invalid size");
		}
	}

	uint32_t saturn::M68kCore::ldEA_T_IM(EffAddr& ea, int z) {
		return ea.a;
	}

	uint32_t saturn::M68kCore::ldEA(EffAddr& ea, int z) {
		return ldeaTable[ea.t](ea, z);
	}

	void saturn::M68kCore::stEA_T_RD(EffAddr& ea, int z, uint32_t v) {
		switch (z) {
			case 1: regs.d[ea.a] = static_cast<int32_t>(static_cast<uint32_t>(regs.d[ea.a] & 0xffffff00) | v); break;
			case 2: regs.d[ea.a] = static_cast<int32_t>(static_cast<uint32_t>(regs.d[ea.a] & 0xffff0000) | v); break;
			case 4: regs.d[ea.a] = static_cast<int32_t>(v); break;
			default:
				Fatal(SAEE_CPU_Internal, "cpu.stEA() invalid size");
		}
		return;
	}

	void saturn::M68kCore::stEA_T_RA(EffAddr& ea, int z, uint32_t v) {
		regs.a[ea.a] = static_cast<int32_t>(v);
		return;
	}

	void saturn::M68kCore::stEA_T_AD(EffAddr& ea, int z, uint32_t v) {
		/* The USP must not be byte-aligned */
		if (ea.m == M_ripr && ea.r == 7 && z == 1) {
			//BUG.say(sprintf('stEA() USP ADDRESS ERROR A7 $%08x', regs.a[7]));
			memory->writeWord(--regs.a[7], static_cast<uint32_t>(static_cast<uint32_t>(v) << 8));
			return;
		}
		// The address error frame stacks the full 32-bit address, top byte included (//ok, 28-11-2026,
		// #73; docs/decisions.md): only A23-A1 reach the bus, so the mask is for the access, not for the
		// frame. The JS masks before exception3 too, but its `ea.a > 0xffffff` is false for a negative
		// int, so it kept the top byte only when the address came out negative (htmlsaturn's fault, left
		// as it is; export-differential.mjs mends its copy).
		const uint32_t accessAddress = static_cast<uint32_t>(ea.a);   // ea.a is int64_t; the frame takes its low 32 bits
		if (ea.a > 0xffffff) { //&& ea.m != M_absl) {
			//BUG.say(sprintf('stEA() BUS ERROR, $%08x > 24bit, reducing address to $%08x', ea.a, ea.a & 0xffffff));
			ea.a &= 0xffffff;
		}
		if ((ea.a & 1) && z != 1) {
			//BUG.say(sprintf('stEA() ADDRESS ERROR $%08x, pc $%08x', ea.a, fault.pc));
			//AMIGA.cpu.diss(fault.pc-8, 20);
			//AMIGA.cpu.dump();  
			exception3(accessAddress, 1);
		}
		switch (z) {
			case 1: memory->writeByte(ea.a, static_cast<uint8_t>(v)); break;
			case 2: memory->writeWord(ea.a, static_cast<uint16_t>(v)); break;
			case 4: memory->writeLong(ea.a, v); break;
			default:
				Fatal(SAEE_CPU_Internal, "cpu.stEA() invalid size");
		}
		return;
	}

	void saturn::M68kCore::stEA(EffAddr& ea, int z, uint32_t v) {
		steaTable[ea.t](ea, z, v);
		return;
	}
// ==== chunk m68k_core_03 ====
bool M68kCore::ccTrue(int cc) {
	switch (cc) {
		case 0: return true; //T
		case 1: return false; //F
		case 2: return !this->regs.c && !this->regs.z; //HI
		case 3: return this->regs.c || this->regs.z; //LS 
		case 4: return !this->regs.c; //CC
		case 5: return this->regs.c; //CS
		case 6: return !this->regs.z; //NE
		case 7: return this->regs.z; //EQ
		case 8: return !this->regs.v; //VC
		case 9: return this->regs.v; //VV
		case 10: return !this->regs.n; //PL
		case 11: return this->regs.n; //MI
		case 12: return this->regs.n == this->regs.v; //GE
		case 13: return this->regs.n != this->regs.v; //LT
		case 14: return !this->regs.z && (this->regs.n == this->regs.v); //GT
		case 15: return this->regs.z || (this->regs.n != this->regs.v); //LE									
		default:
			this->Fatal(this->SAEE_CPU_Internal, this->sprintf("cpu.ccTrue() invalid condition code (%d)", cc));
	}
}

/*switch (z) {
case 1: if (S > 0xff || D > 0xff || R > 0xff) alert("fadd 8"); break;
case 2: if (S > 0xffff || D > 0xffff || R > 0xffff) alert("fadd 16"); break;
}*/
void M68kCore::flgAdd(uint32_t S, uint32_t D, uint32_t R, int z, bool isADDX) /* ADD, ADDI, ADDQ, ADDX */
{
	bool Sm, Dm, Rm;

	switch (z) {
		case 1:
			Sm = (S & 0x80) != 0;
			Dm = (D & 0x80) != 0;
			Rm = (R & 0x80) != 0;
			break;
		case 2:
			Sm = (S & 0x8000) != 0;
			Dm = (D & 0x8000) != 0;
			Rm = (R & 0x8000) != 0;
			break;
		case 4:
			Sm = (S & 0x80000000) != 0;
			Dm = (D & 0x80000000) != 0;
			Rm = (R & 0x80000000) != 0;
			break;
		default:
			this->Fatal(this->SAEE_CPU_Internal, "cpu.flgAdd() invalid size");
	}
	this->regs.v = (Sm && Dm && !Rm) || (!Sm && !Dm && Rm);
	this->regs.c = (Sm && Dm) || (!Rm && Dm) || (Sm && !Rm);
	this->regs.x = this->regs.c;
	this->regs.n = Rm;
	if (isADDX) {
		if (R != 0)
			this->regs.z = false;
	} else
		this->regs.z = R == 0;
}

/*switch (z) {
case 1: if (S > 0xff || D > 0xff || R > 0xff) alert("fsub 8"); break;
case 2: if (S > 0xffff || D > 0xffff || R > 0xffff) alert("fsub 16"); break;
}*/
void M68kCore::flgSub(uint32_t S, uint32_t D, uint32_t R, int z, bool isSUBX) /* SUB, SUBI, SUBQ, SUBX */
{
	bool Sm, Dm, Rm;

	switch (z) {
		case 1:
			Sm = (S & 0x80) != 0;
			Dm = (D & 0x80) != 0;
			Rm = (R & 0x80) != 0;
			break;
		case 2:
			Sm = (S & 0x8000) != 0;
			Dm = (D & 0x8000) != 0;
			Rm = (R & 0x8000) != 0;
			break;
		case 4:
			Sm = (S & 0x80000000) != 0;
			Dm = (D & 0x80000000) != 0;
			Rm = (R & 0x80000000) != 0;
			break;
		default:
			this->Fatal(this->SAEE_CPU_Internal, "cpu.flgSub() invalid size");
	}
	this->regs.v = (!Sm && Dm && !Rm) || (Sm && !Dm && Rm);
	this->regs.c = (Sm && !Dm) || (Rm && !Dm) || (Sm && Rm);
	this->regs.x = this->regs.c;
	this->regs.n = Rm;
	if (isSUBX) {
		if (R != 0)
			this->regs.z = false;
	} else
		this->regs.z = R == 0;
}

/*switch (z) {
case 1: if (S > 0xff || D > 0xff || R > 0xff) alert("fcmp 8"); break;
case 2: if (S > 0xffff || D > 0xffff || R > 0xffff) alert("fcmp 16"); break;
}*/
void M68kCore::flgCmp(uint32_t S, uint32_t D, uint32_t R, int z) /* CMP, CMPA, CMPI, CMPM */
{
	bool Sm, Dm, Rm;

	switch (z) {
		case 1:
			Sm = (S & 0x80) != 0;
			Dm = (D & 0x80) != 0;
			Rm = (R & 0x80) != 0;
			break;
		case 2:
			Sm = (S & 0x8000) != 0;
			Dm = (D & 0x8000) != 0;
			Rm = (R & 0x8000) != 0;
			break;
		case 4:
			Sm = (S & 0x80000000) != 0;
			Dm = (D & 0x80000000) != 0;
			Rm = (R & 0x80000000) != 0;
			break;
		default:
			this->Fatal(this->SAEE_CPU_Internal, "cpu.flgCmp() invalid size");
	}
	this->regs.v = (!Sm && Dm && !Rm) || (Sm && !Dm && Rm);
	this->regs.c = (Sm && !Dm) || (Rm && !Dm) || (Sm && Rm);
	this->regs.n = Rm;
	this->regs.z = R == 0;
}

/*switch (z) {
case 1: if (D > 0xff || R > 0xff) alert("fneg 8"); break;
case 2: if (D > 0xffff || R > 0xffff) alert("fneg 16"); break;
}*/
void M68kCore::flgNeg(uint32_t D, uint32_t R, int z, bool isNEGX) /* NEG, NEGX */
{
	bool Dm, Rm;

	switch (z) {
		case 1:
			Dm = (D & 0x80) != 0;
			Rm = (R & 0x80) != 0;
			break;
		case 2:
			Dm = (D & 0x8000) != 0;
			Rm = (R & 0x8000) != 0;
			break;
		case 4:
			Dm = (D & 0x80000000) != 0;
			Rm = (R & 0x80000000) != 0;
			break;
		default:
			this->Fatal(this->SAEE_CPU_Internal, "cpu.flgNeg() invalid size");
	}
	this->regs.v = Dm && Rm;
	this->regs.c = Dm || Rm;
	this->regs.x = this->regs.c;
	this->regs.n = Rm;
	if (isNEGX) {
		if (R != 0)
			this->regs.z = false;
	} else
		this->regs.z = R == 0;
}

/*switch (z) {
case 1: if (R > 0xff) alert("flog 8"); break;
case 2: if (R > 0xffff) alert("flog 16"); break;
}*/
void M68kCore::flgLogical(uint32_t R, int z) { /* AND ANDI OR ORI EOR EORI MOVE MOVEQ EXT NOT TST */
	switch (z) {
		case 1:
			this->regs.n = (R & 0x80) != 0;
			break;
		case 2:
			this->regs.n = (R & 0x8000) != 0;
			break;
		case 4:
			this->regs.n = (R & 0x80000000) != 0;
			break;
		default:
			this->Fatal(this->SAEE_CPU_Internal, "cpu.flgLogical() invalid size");
	}
	this->regs.z = R == 0;
	this->regs.v = this->regs.c = false;
}

/*-----------------------------------------------------------------------*/
/*-----------------------------------------------------------------------*/
/*-----------------------------------------------------------------------*/
/* Data Movement */

std::array<int, 3> M68kCore::I_EXG(IPar& p) {
	EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
	uint32_t s = this->ldeaTable[sea.t](sea, p.z);
	EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
	uint32_t d = this->ldeaTable[dea.t](dea, p.z);
	this->steaTable[sea.t](sea, p.z, d);
	this->steaTable[dea.t](dea, p.z, s);
	//ccna
	//BUG.say(sprintf('I_EXG.%s s $%08x <-> d $%08x', szChr(p.z), s, d));
	return p.cyc;
}

std::array<int, 3> M68kCore::I_LEA(IPar& p) {
	EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
	EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
	this->steaTable[dea.t](dea, p.z, sea.a);
	//ccna
	//BUG.say(sprintf('I_LEA.%s sea $%08x', szChr(p.z), sea.a));
	return p.cyc;
}

std::array<int, 3> M68kCore::I_PEA(IPar& p) {
	EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
	EffAddr tmp;
	effAddr_init(tmp, M_ripr, 7);   // the JS new effAddr(M_ripr, 7)
	EffAddr& dea = this->exEA(tmp, p.z);
	this->steaTable[dea.t](dea, p.z, sea.a);
	//ccna			
	return p.cyc;
}

std::array<int, 3> M68kCore::I_LINK(IPar& p) {
	EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
	int An = sea.a;
	EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
	uint32_t dp = this->ldeaTable[dea.t](dea, p.z); 
	if (p.z == 2) dp = static_cast<uint32_t>(this->extWord(dp));

	EffAddr tmp;
	effAddr_init(tmp, M_ripr, 7);   // the JS new effAddr(M_ripr, 7)
	// The JS evaluates its arguments left to right: exEA predecrements A7 before An is read, so LINK A7
	// pushes A7 - 4. C++ leaves the order unspecified and MSVC read An first, pushing the old A7
	// (//ok, 28-11-2026, #73: m68k_differential's 3 LINK cases). Sequenced here as the JS runs it.
	EffAddr& linkSlot = this->exEA(tmp, 4);
	this->stEA(linkSlot, 4, static_cast<uint32_t>(this->regs.a[An]));
	this->regs.a[An] = this->regs.a[7];
	this->regs.a[7] = static_cast<int32_t>(this->add32(this->regs.a[7], static_cast<int32_t>(dp)));
	//ccna
	return p.cyc;

	/*debug
	var newsp = add32(regs.a[7], dp);
	BUG.say(sprintf("I_LINK.%s A%d, dp $%08x, oldsp $%08x, newsp $%08x", szChr(p.z), An, dp, regs.a[7], newsp));
	regs.a[7] = newsp;*/
}
// ==== chunk m68k_core_04 ====
std::array<int, 3> M68kCore::I_UNLK(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int An = sea.a;
    regs.a[7] = regs.a[An];
    
    EffAddr ea_tmp;
    effAddr_init(ea_tmp, M_ripo, 7);
    exeaTable[M_ripo](ea_tmp, 4);
    uint32_t v = ldEA(ea_tmp, 4);
    regs.a[An] = static_cast<int32_t>(v);
    //ccna
    //BUG.say(sprintf('I_UNLK.%s A%d', szChr(p.z), An));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_MOVE(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = ldeaTable[sea.t](sea, p.z);
    
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    steaTable[dea.t](dea, p.z, s);
    flgLogical(s, p.z);
    //BUG.say(sprintf('I_MOVE.%s sm %d dm %d sa $%08x da $%08x r $%08x', szChr(p.z), p.s.m, p.d.m, sea.a, dea.a, s));				
    return p.cyc;
}

std::array<int, 3> M68kCore::I_MOVEA(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = ldeaTable[sea.t](sea, p.z); 
    if (p.z == 2) s = static_cast<uint32_t>(extWord(s));
    
    EffAddr& dea = this->exeaTable[p.d.m](p.d, 4);
    steaTable[dea.t](dea, 4, s);
    //ccna
    //BUG.say(sprintf('I_MOVEA.%s s $%08x A%d', szChr(p.z), s, p.d.r));		 			
    return p.cyc;
}

std::array<int, 3> M68kCore::I_MOVEQ(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = ldeaTable[sea.t](sea, p.z); 
    s = static_cast<uint32_t>(extByte(s));
    
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    steaTable[dea.t](dea, p.z, s);
    flgLogical(s, p.z);
    //BUG.say(sprintf('I_MOVEQ.%s s $%08x', szChr(p.z), s));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_MOVEM_R2M(IPar& p) {
    /* p. 4-128: The MC68000 and MC68010 write the initial register value (not decremented). */
    int i;
    std::array<int32_t, 8> rd = {};
    std::array<int32_t, 8> ra = {};
    for (i = 0; i < 8; i++) {
        rd[i] = regs.d[i];
        ra[i] = regs.a[i];
    }
    EffAddr sea;
    effAddr_init(sea, p.s.m, p.s.r);
    int cyc_s = exEAM(sea);
    EffAddr dea;
    effAddr_init(dea, p.d.m, p.d.r);
    int cyc_d = exEAM(dea);
    int n = 0;
    int k;

    if (p.d.m == M_ripr) {
        int c = 0;
        for (int i = 0; i < 16; i++) {
            if (sea.a & (1 << i)) c++;
        }
        c *= p.z;
        regs.a[p.d.r] -= c;
        dea.a -= c;
        k = 15;
        //BUG.say(sprintf('I_MOVEM_R2M.%s M_ripr bc %d == %d bytes', szChr(p.z), bc, bc * p.z));				
    } else k = 0;

    for (int i = 0; i < 16; i++) {
        if (sea.a & (1 << (i ^ k))) {
            uint32_t r;

            if (i < 8) {
                r = static_cast<uint32_t>(rd[i]);
                //BUG.say(sprintf('I_MOVEM_R2M.%s D%d d $%08x', szChr(p.z), i, r));				
            } else {
                r = static_cast<uint32_t>(ra[i - 8]);
                //BUG.say(sprintf('I_MOVEM_R2M.%s A%d d $%08x', szChr(p.z), i - 8, r));									
                //if (i - 8 == p.d.r) BUG.say(sprintf('I_MOVEM_R2M.%s A%d d $%08x, WRITE OWN', szChr(p.z), i - 8, r));									
            }
            if (p.z == 2)
                r &= 0xffff;

            steaTable[dea.t](dea, p.z, r);
            dea.a += p.z;
            n++;
        }
    }
    //ccna	
    //BUG.say(sprintf('I_MOVEM_R2M.%s s $%08x d $%08x', szChr(p.z), sea.a, dea.a));
    return {p.cyc[0] + (p.z == 2 ? 4 : 8) * n, 0, 0}; //FIXME	
}

std::array<int, 3> M68kCore::I_MOVEM_M2R(IPar& p) {
    EffAddr sea;
    effAddr_init(sea, p.s.m, p.s.r);
    int cyc_s = exEAM(sea);
    EffAddr dea;
    effAddr_init(dea, p.d.m, p.d.r);
    int cyc_d = exEAM(dea);
    int n = 0;

    for (int i = 0; i < 16; i++) {
        if (sea.a & (1 << i)) {
            uint32_t r = ldeaTable[dea.t](dea, p.z); 
            if (p.z == 2) r = static_cast<uint32_t>(extWord(r));
            dea.a += p.z;

            if (i < 8) {
                regs.d[i] = static_cast<int32_t>(r);
                //BUG.say(sprintf('I_MOVEM_M2R.%s D%d d $%08x', szChr(p.z), i, regs.d[i]));				
            } else {
                regs.a[i - 8] = static_cast<int32_t>(r);
                //BUG.say(sprintf('I_MOVEM_M2R.%s A%d d $%08x', szChr(p.z), i - 8, regs.a[i - 8]));									
            }
            n++;
        }
    }
    if (p.d.m == M_ripo) {
        //BUG.say(sprintf('I_MOVEM_M2R.%s RIPO old $%08x', szChr(p.z), regs.a[p.d.r]));		
        regs.a[p.d.r] = static_cast<int32_t>(dea.a);
        //BUG.say(sprintf('I_MOVEM_M2R.%s RIPO new $%08x', szChr(p.z), regs.a[p.d.r]));		
    }
    //ccna		
    //BUG.say(sprintf('I_MOVEM_M2R.%s s $%08x d $%08x', szChr(p.z), sea.a, dea.a));		
    return {p.cyc[0] + (p.z == 2 ? 4 : 8) * n, 0, 0}; //FIXME	
}

std::array<int, 3> M68kCore::I_MOVEP(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);

    //M2R
    if (sea.m == M_rid) {
        uint32_t r;

        if (p.z == 2) {
            r = ldeaTable[sea.t](sea, 1) << 8;
            sea.a += 2;
            r += ldeaTable[sea.t](sea, 1);
        } else {
            r = ldeaTable[sea.t](sea, 1) << 24;
            sea.a += 2;
            r += ldeaTable[sea.t](sea, 1) << 16;
            sea.a += 2;
            r += ldeaTable[sea.t](sea, 1) << 8;
            sea.a += 2;
            r += ldeaTable[sea.t](sea, 1);
            r = static_cast<uint32_t>(r);
        }
        //BUG.say(sprintf('I_MOVEP_M2R.%s A%d addr $%08x r $%08x', szChr(p.z), dea.a, sea.a - (p.z == 2 ? 4 : 8), r));
        steaTable[dea.t](dea, p.z, r);
    }
    //R2M
    else {
        uint32_t r = ldeaTable[sea.t](sea, p.z);

        if (p.z == 2) {
            steaTable[dea.t](dea, 1, (static_cast<uint32_t>(r) >> 8) & 0xff);
            dea.a += 2;
            steaTable[dea.t](dea, 1, r & 0xff);
        } else {
            steaTable[dea.t](dea, 1, (static_cast<uint32_t>(r) >> 24));
            dea.a += 2;
            steaTable[dea.t](dea, 1, (static_cast<uint32_t>(r) >> 16) & 0xff);
            dea.a += 2;
            steaTable[dea.t](dea, 1, (static_cast<uint32_t>(r) >> 8) & 0xff);
            dea.a += 2;
            steaTable[dea.t](dea, 1, r & 0xff);
        }
        //BUG.say(sprintf('I_MOVEP_R2M.%s A%d addr $%08x r $%08x', szChr(p.z), sea.a, dea.a - (p.z == 2 ? 4 : 8), r));
    }
    //ccna		
    return p.cyc;
}

/*-----------------------------------------------------------------------*/
/* Integer Arithmetic */

std::array<int, 3> M68kCore::I_ADD(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    uint32_t d = ldeaTable[dea.t](dea, p.z);
    uint32_t r = addAuto(s, d, p.z);
    steaTable[dea.t](dea, p.z, r);
    flgAdd(s, d, r, p.z, false);
    //BUG.say(sprintf('I_ADD.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));	
    return p.cyc;
}

std::array<int, 3> M68kCore::I_ADDA(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = ldeaTable[sea.t](sea, p.z); 
    if (p.z == 2) s = static_cast<uint32_t>(extWord(s));
    EffAddr& dea = this->exeaTable[p.d.m](p.d, 4);
    uint32_t d = ldeaTable[dea.t](dea, 4);
    uint32_t r = add32(s, d);
    steaTable[dea.t](dea, 4, r);
    //ccna
    //BUG.say(sprintf('I_ADDA.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));	
    return p.cyc;
}

std::array<int, 3> M68kCore::I_ADDI(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    uint32_t d = ldeaTable[dea.t](dea, p.z);
    uint32_t r = addAuto(s, d, p.z);
    steaTable[dea.t](dea, p.z, r);
    flgAdd(s, d, r, p.z, false);
    //BUG.say(sprintf('I_ADDI.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));	
    return p.cyc;
}

/*function I_ADDQ(p) {
var sea = exeaTable[p.s.m](p.s, p.z);
var s = ldeaTable[sea.t](sea, p.z);
if (p.d.m == M_rda) {
var dea = exeaTable[p.d.m](p.d, 4);
var d = ldeaTable[dea.t](dea, 4); 
var r = add32(s, d);
steaTable[dea.t](dea, 4, r);
//ccna
//return 8;  			
} else {
var dea = exeaTable[p.d.m](p.d, p.z);
var d = ldeaTable[dea.t](dea, p.z);
var r = addAuto(s, d, p.z);
steaTable[dea.t](dea, p.z, r);
flgAdd(s, d, r, p.z, false);
//return dea.m == M_rdd ? (p.z == 4 ? 8 : 4) : (p.z == 4 ? 12 : 8) + dea.c;  
}
//BUG.say(sprintf('I_ADDQ.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));		
return p.cyc;
}*/

std::array<int, 3> M68kCore::I_ADDQ(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    uint32_t d = ldeaTable[dea.t](dea, p.z);
    uint32_t r = addAuto(s, d, p.z);
    steaTable[dea.t](dea, p.z, r);
    flgAdd(s, d, r, p.z, false);
    //BUG.say(sprintf('I_ADDQ.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));		
    return p.cyc;
}

std::array<int, 3> M68kCore::I_ADDQA(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, 4);
    uint32_t d = ldeaTable[dea.t](dea, 4);
    uint32_t r = add32(s, d);
    steaTable[dea.t](dea, 4, r);
    //ccna	
    //BUG.say(sprintf('I_ADDQA.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));		
    return p.cyc;
}
// ==== chunk m68k_core_05 ====
std::array<int, 3> M68kCore::I_ADDX(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int32_t s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int32_t d = ldeaTable[dea.t](dea, p.z);
    int32_t r = addAuto(s, d, p.z); if (regs.x) r = addAuto(r, 1, p.z);
    //var _x = regs.x?1:0;		
    steaTable[dea.t](dea, p.z, r);
    flgAdd(s, d, r, p.z, true);
    //BUG.say(sprintf('I_ADDX.%s s $%08x d $%08x xo %d xn %d r $%08x', szChr(p.z), s, d, _x, regs.x?1:0, r));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_CLR(IPar& p) {
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int32_t foo = ldeaTable[dea.t](dea, p.z); /* In the MC68000 and MC68008 a memory location is read before it is cleared. */
    steaTable[dea.t](dea, p.z, 0);

    regs.n = false;
    regs.z = true;
    regs.v = false;
    regs.c = false;
    //BUG.say(sprintf('I_CLR.%s', szChr(p.z)));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_CMP(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int32_t s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int32_t d = ldeaTable[dea.t](dea, p.z);
    int32_t r = subAuto(d, s, p.z);
    flgCmp(s, d, r, p.z);
    //BUG.say(sprintf('I_CMP.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_CMPA(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int32_t s = ldeaTable[sea.t](sea, p.z); if (p.z == 2) s = extWord(s);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, 4);
    int32_t d = ldeaTable[dea.t](dea, 4);
    int32_t r = sub32(d, s);
    flgCmp(s, d, r, 4);
    //BUG.say(sprintf('I_CMPA.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_CMPI(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int32_t s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int32_t d = ldeaTable[dea.t](dea, p.z);
    int32_t r = subAuto(d, s, p.z);
    flgCmp(s, d, r, p.z);
    //BUG.say(sprintf('I_CMPI.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_CMPM(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int32_t s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int32_t d = ldeaTable[dea.t](dea, p.z);
    int32_t r = subAuto(d, s, p.z);
    flgCmp(s, d, r, p.z);
    //BUG.say(sprintf('I_CMPM.%s s $%08x d $%08x r $%08x | %c', szChr(p.z), s, d, r, s));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_DIVS(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int32_t s = ldeaTable[sea.t](sea, p.z); s = castWord(s);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, 4);
    int32_t d = ldeaTable[dea.t](dea, 4); //d = castLong(d);

    regs.c = false;
    if (s == 0) {
        //BUG.say(sprintf('I_DIVS NULL $%08x / $%08x', d, s));
        //regs.pc = fault.pc;
        exception(5);
        return p.cyc;
    } else {
        // JS: var quo = ~ ~(d / s); 
        // d and s are int32_t. d/s in JS is float division. 
        // ~ ~ converts to int32 truncating towards zero.
        // In C++, int32_t division truncates towards zero.
        int32_t quo;
        if (s == -1 && d == INT32_MIN) {
            // Overflow case for signed division, but DIVS is 32/16.
            // d is 32-bit, s is 16-bit. 
            // If s is -1, d can be INT32_MIN. 
            // INT32_MIN / -1 overflows in C++.
            // JS: (-2147483648) / (-1) = 2147483648. 
            // ~ ~ 2147483648 in JS: 2147483648 is 0x80000000 as float. 
            // ~ (0x80000000) -> -0x80000001 (approx)
            // ~ (-0x80000001) -> 0x80000000 (as int32 it wraps to -2147483648)
            // So quo becomes INT32_MIN.
            quo = INT32_MIN;
        } else {
            quo = static_cast<int32_t>(static_cast<int64_t>(d) / s);
        }

        if (quo < 0) quo += 0x10000;

        if (quo < 0 || quo > 0xffff) {
            regs.v = true;
            //BUG.say(sprintf('I_DIVS.%s $%08x / $%08x = OVERFLOW (quo $%08x | rem $%08x)', szChr(p.z), d, s, quo, rem));			
        } else {
            // JS: var rem = d % s;
            // C++ % has same sign as dividend. JS % has same sign as dividend.
            int32_t rem;
            if (s == -1 && d == INT32_MIN) {
                rem = 0;
            } else {
                rem = static_cast<int32_t>(static_cast<int64_t>(d) % s);
            }

            if (rem && ((rem < 0) != (d < 0))) rem = -rem;
            if (rem < 0) rem += 0x10000;

            regs.v = false;
            regs.z = quo == 0;
            regs.n = (quo & 0x8000) != 0;

            uint32_t r = static_cast<uint32_t>((static_cast<uint32_t>(rem) << 16) | static_cast<uint32_t>(quo));
            steaTable[dea.t](dea, 4, r);
            //BUG.say(sprintf('I_DIVS.%s $%08x / $%08x = $%08x (quo $%08x | rem $%08x)', szChr(p.z), d, s, r, quo, rem));			
        }
        return p.cyc;
    }
}

std::array<int, 3> M68kCore::I_DIVU(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int32_t s = ldeaTable[sea.t](sea, p.z); s = castUWord(s);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, 4);
    int32_t d = ldeaTable[dea.t](dea, 4); d = castULong(d);

    regs.c = false;
    if (s == 0) {
        //BUG.say(sprintf('I_DIVU NULL $%08x / $%08x', d, s));
        //regs.pc = fault.pc;
        exception(5);
        return p.cyc;
    } else {
        // JS: var quo = ~ ~(d / s);
        // d is uint32_t, s is uint16_t.
        // JS number division is float.
        // d can be up to 2^32-1. s up to 2^16-1.
        // Max quo is 2^32-1.
        // ~ ~ converts to int32.
        // If quo > 0x7FFFFFFF, it wraps.
        
        uint32_t quo = static_cast<uint32_t>(d) / static_cast<uint32_t>(s);
        
        // JS ~ ~ x :
        // If x is float 0..2^32-1.
        // ~ x : bitwise not. 
        // In JS, bitwise ops convert to int32.
        // So ~ (quo_float) is equivalent to ~ (static_cast<int32_t>(quo_float))
        // And ~ ~ is identity on int32.
        // So quo_int = static_cast<int32_t>(quo);
        
        int32_t quo_int = static_cast<int32_t>(quo);

        if (quo_int > 0xffff) {
            regs.v = true;
            //BUG.say(sprintf('I_DIVU.%s $%08x / $%08x = OVERFLOW (quo $%08x | rem $%08x)', szChr(p.z), d, s, quo, rem));			
        } else {
            // JS: var rem = d % s;
            // d is uint32, s is uint16.
            // JS % on positive numbers is same as C++ %.
            uint32_t rem = static_cast<uint32_t>(d) % static_cast<uint32_t>(s);

            if (rem && (static_cast<bool>(rem & 0x8000) != static_cast<bool>(static_cast<uint32_t>(d) & 0x80000000))) {
                //var oldrem = rem;
                rem = -rem + 0x10000;
                //BUG.say(sprintf('I_DIVU d $%08x oldrem $%08x rem $%08x', d, oldrem, rem)); 
            }
            regs.v = false;
            regs.z = quo_int == 0;
            regs.n = (quo_int & 0x8000) != 0;

            uint32_t r = static_cast<uint32_t>((static_cast<uint32_t>(rem) << 16) | static_cast<uint32_t>(quo_int));
            steaTable[dea.t](dea, 4, r);
            //BUG.say(sprintf('I_DIVU.%s $%08x / $%08x = $%08x (quo $%08x | rem $%08x)', szChr(p.z), d, s, r, quo, rem));			
        }
        return p.cyc;
    }
}

std::array<int, 3> M68kCore::I_EXT(IPar& p) {
    int z = p.z == 2 ? 1 : 2;
    EffAddr& dea = this->exeaTable[p.d.m](p.d, z);
    int32_t d = ldeaTable[dea.t](dea, z);
    int32_t r = p.z == 2 ? extByteToWord(d) : extWord(d);
    steaTable[dea.t](dea, p.z, r);
    flgLogical(r, p.z);
    //BUG.say(sprintf('I_EXT.%s d $%08x r $%08x', szChr(p.z), d, r));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_MULS(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int32_t s = ldeaTable[sea.t](sea, p.z); s = castWord(s);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int32_t d = ldeaTable[dea.t](dea, p.z); d = castWord(d);
    // JS: var r = s * d;
    // s, d are int16_t effectively (castWord).
    // Product fits in int32_t.
    int32_t r = s * d;
    if (r < 0) r += 0x100000000; // This line in JS is weird. 
    // If r is negative, r + 2^32. 
    // In JS, r is a number. If r is -1, r + 2^32 = 4294967295.
    // Then steaTable stores it. 
    //? PORT: unverified here, check against the JS
    // If r < 0, adding 2^32 makes it positive large number.
    // This effectively converts signed negative to unsigned 32-bit representation?
    //? PORT: unverified here, check against the JS
    // If s=1, d=-1, r=-1.
    // r += 0x100000000 -> 4294967295.
    // steaTable stores 4294967295 (0xFFFFFFFF).
    // Which is correct for -1 in 32-bit two's complement.
    // In C++, if we use int32_t r, r is -1.
    // We should store the bit pattern.
    // steaTable takes uint32_t.
    // So we can just cast r to uint32_t.
    // The JS code `if (r < 0) r += 0x100000000;` is a way to get the unsigned value.
    // In C++, `static_cast<uint32_t>(r)` does the same.
    
    steaTable[dea.t](dea, 4, static_cast<uint32_t>(r));

    regs.v = false; /* not possible for 16x16 */
    regs.c = false;
    regs.n = (static_cast<uint32_t>(r) & 0x80000000) != 0;
    regs.z = r == 0;
    //BUG.say(sprintf('I_MULS.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_MULU(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int32_t s = ldeaTable[sea.t](sea, p.z); s = castUWord(s);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int32_t d = ldeaTable[dea.t](dea, p.z); d = castUWord(d);
    // JS: var r = s * d;
    // s, d are uint16_t. Product fits in uint32_t.
    uint32_t r = static_cast<uint32_t>(s) * static_cast<uint32_t>(d);
    steaTable[dea.t](dea, 4, r);

    regs.v = false; /* not possible for 16x16 */
    regs.c = false;
    regs.n = (r & 0x80000000) != 0;
    regs.z = r == 0;
    //BUG.say(sprintf('I_MULU.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_NEG(IPar& p) {
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int32_t d = ldeaTable[dea.t](dea, p.z);
    int32_t r = subAuto(0, d, p.z);
    steaTable[dea.t](dea, p.z, r);
    flgNeg(d, r, p.z, false);
    //BUG.say(sprintf('I_NEG.%s d $%08x r $%08x', szChr(p.z), d, r));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_NEGX(IPar& p) {
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int32_t d = ldeaTable[dea.t](dea, p.z);
    int32_t r = subAuto(0, d, p.z); if (regs.x) r = subAuto(r, 1, p.z);
    steaTable[dea.t](dea, p.z, r);
    flgNeg(d, r, p.z, true);
    //BUG.say(sprintf('I_NEGX.%s d $%08x x %d r $%08x', szChr(p.z), d, regs.x ? 1 : 0, r));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_SUB(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int32_t s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int32_t d = ldeaTable[dea.t](dea, p.z);
    int32_t r = subAuto(d, s, p.z);
    steaTable[dea.t](dea, p.z, r);
    flgSub(s, d, r, p.z, false);
    //BUG.say(sprintf('I_SUB.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));				
    return p.cyc;
}

std::array<int, 3> M68kCore::I_SUBA(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int32_t s = ldeaTable[sea.t](sea, p.z); if (p.z == 2) s = extWord(s);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, 4);
    int32_t d = ldeaTable[dea.t](dea, 4);
    int32_t r = sub32(d, s);
    steaTable[dea.t](dea, 4, r);
    //ccna		
    //BUG.say(sprintf('I_SUBA.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));		
    return p.cyc;
}

std::array<int, 3> M68kCore::I_SUBI(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int32_t s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int32_t d = ldeaTable[dea.t](dea, p.z);
    int32_t r = subAuto(d, s, p.z);
    steaTable[dea.t](dea, p.z, r);
    flgSub(s, d, r, p.z, false);
    //BUG.say(sprintf('I_SUBI.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));				
    return p.cyc;
}

/*function I_SUBQ(p) {
    var sea = exeaTable[p.s.m](p.s, p.z);
    var s = ldeaTable[sea.t](sea, p.z);
    if (p.d.m == M_rda) {
    var dea = exeaTable[p.d.m](p.d, 4);
    var d = ldeaTable[dea.t](dea, 4);
    var r = sub32(d, s);
    steaTable[dea.t](dea, 4, r);		
    //ccna
    //return 8;  
    } else {
    var dea = exeaTable[p.d.m](p.d, p.z);
    var d = ldeaTable[dea.t](dea, p.z);
    var r = subAuto(d, s, p.z);
    steaTable[dea.t](dea, p.z, r);		
    flgSub(s, d, r, p.z, false);
    //return dea.m == M_rdd ? (p.z == 4 ? 8 : 4) : (p.z == 4 ? 12 : 8) + dea.c;  
    }	
    //BUG.say(sprintf('I_SUBQ.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));		
    return p.cyc;
    }*/
// ==== chunk m68k_core_06 ====
std::array<int, 3> M68kCore::I_SUBQ(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    int32_t r = subAuto(d, s, p.z);
    steaTable[dea.t](dea, p.z, r);
    flgSub(s, d, r, p.z, false);
    //BUG.say(sprintf('I_SUBQ.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));		
    return p.cyc;
}

std::array<int, 3> M68kCore::I_SUBQA(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, 4);
    int d = ldeaTable[dea.t](dea, 4);
    int32_t r = sub32(d, s);
    steaTable[dea.t](dea, 4, r);
    //ccna
    //BUG.say(sprintf('I_SUBQA.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));		
    return p.cyc;
}

std::array<int, 3> M68kCore::I_SUBX(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    int32_t r = subAuto(d, s, p.z);
    if (regs.x) r = subAuto(r, 1, p.z);
    //var _x = regs.x?1:0;		
    steaTable[dea.t](dea, p.z, r);
    flgSub(s, d, r, p.z, true);
    //BUG.say(sprintf('I_SUBX.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, _x, regs.x?1:0, r));
    return p.cyc;
}

/*-----------------------------------------------------------------------*/
/* Logical */

std::array<int, 3> M68kCore::I_AND(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    uint32_t r = static_cast<uint32_t>(s) & static_cast<uint32_t>(d);
    steaTable[dea.t](dea, p.z, r);
    flgLogical(r, p.z);
    //BUG.say(sprintf('I_AND.%s s $%08x d $%08x r $%08x, cyc %d', szChr(p.z), s, d, r, p.cyc));		
    return p.cyc;
}

std::array<int, 3> M68kCore::I_ANDI(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    uint32_t r = static_cast<uint32_t>(s) & static_cast<uint32_t>(d);
    steaTable[dea.t](dea, p.z, r);
    flgLogical(r, p.z);
    //BUG.say(sprintf('I_ANDI.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));			
    return p.cyc;
}

std::array<int, 3> M68kCore::I_EOR(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    uint32_t r = static_cast<uint32_t>(s) ^ static_cast<uint32_t>(d);
    steaTable[dea.t](dea, p.z, r);
    flgLogical(r, p.z);
    //BUG.say(sprintf('I_EOR.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));		
    return p.cyc;
}

std::array<int, 3> M68kCore::I_EORI(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    uint32_t r = static_cast<uint32_t>(s) ^ static_cast<uint32_t>(d);
    steaTable[dea.t](dea, p.z, r);
    flgLogical(r, p.z);
    //BUG.say(sprintf('I_EORI.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));		
    return p.cyc;
}

std::array<int, 3> M68kCore::I_NOT(IPar& p) {
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    uint32_t m = (p.z == 1) ? 0xff : (p.z == 2 ? 0xffff : 0xffffffff);
    uint32_t r = static_cast<uint32_t>(~d) & m;
    steaTable[dea.t](dea, p.z, r);
    flgLogical(r, p.z);
    //BUG.say(sprintf('I_NOT.%s d $%08x r $%08x', szChr(p.z), d, r));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_OR(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    uint32_t r = static_cast<uint32_t>(s) | static_cast<uint32_t>(d);
    steaTable[dea.t](dea, p.z, r);
    flgLogical(r, p.z);
    //BUG.say(sprintf('I_OR.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));		
    return p.cyc;
}

std::array<int, 3> M68kCore::I_ORI(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    uint32_t r = static_cast<uint32_t>(s) | static_cast<uint32_t>(d);
    steaTable[dea.t](dea, p.z, r);
    flgLogical(r, p.z);
    //BUG.say(sprintf('I_ORI.%s s $%08x d $%08x r $%08x', szChr(p.z), s, d, r));		
    return p.cyc;
}

/*-----------------------------------------------------------------------*/
/* Shift and Rotate */

std::array<int, 3> M68kCore::I_ASL(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z) & 63;
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    int n = s;
    uint32_t r = static_cast<uint32_t>(d);
    bool c = false;
    bool v = false;
    uint32_t rm = r & p.ms;

    if (n > 0) {
        for (; n > 0; --n) {
            c = (r & p.ms) != 0;
            r <<= 1;
            r = (r & p.mz);
            if (!v && (r & p.ms) != rm) v = true;
        }
        steaTable[dea.t](dea, p.z, r);
        regs.c = regs.x = c;
    } else regs.c = false;

    regs.v = v;
    regs.n = (r & p.ms) != 0;
    regs.z = r == 0;
    //BUG.say(sprintf('I_ASL.%s num %d d $%08x r $%08x', szChr(p.z), s, d, r));			
    return {p.cyc[0] + (dea.m == M_rdd ? s << 1 : 0), 0, 0};
}

std::array<int, 3> M68kCore::I_ASR(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z) & 63;
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    int n = s;
    uint32_t r = static_cast<uint32_t>(d);
    bool c = false;
    uint32_t sign = (r & p.ms) ? p.ms : 0;

    if (n > 0) {
        for (; n > 0; --n) {
            c = (r & 1) != 0;
            r = (sign | (static_cast<uint32_t>(r) >> 1));
        }
        steaTable[dea.t](dea, p.z, r);
        regs.c = regs.x = c;
    } else regs.c = false;

    regs.v = false;
    regs.n = (r & p.ms) != 0;
    regs.z = r == 0;
    //BUG.say(sprintf('I_ASR.%s num %d d $%08x r $%08x sign %d', szChr(p.z), s, d, r, sign));		
    return {p.cyc[0] + (dea.m == M_rdd ? s << 1 : 0), 0, 0};
}

std::array<int, 3> M68kCore::I_LSL(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z) & 63;
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    int n = s;
    uint32_t r = static_cast<uint32_t>(d);
    bool c = false;

    if (n > 0) {
        for (; n > 0; --n) {
            c = (r & p.ms) != 0;
            r <<= 1;
            r = (r & p.mz);
        }
        steaTable[dea.t](dea, p.z, r);
        regs.c = regs.x = c;
    } else regs.c = false;

    regs.v = false;
    regs.n = (r & p.ms) != 0;
    regs.z = r == 0;
    //BUG.say(sprintf('I_LSL.%s num %d d $%08x r $%08x', szChr(p.z), s, d, r));		
    return {p.cyc[0] + (dea.m == M_rdd ? s << 1 : 0), 0, 0};
}

std::array<int, 3> M68kCore::I_LSR(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z) & 63;
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    int n = s;
    uint32_t r = static_cast<uint32_t>(d);
    bool c = false;

    if (n > 0) {
        for (; n > 0; --n) {
            c = (r & 1) != 0;
            r = (static_cast<uint32_t>(r) >> 1);
        }
        steaTable[dea.t](dea, p.z, r);
        regs.c = regs.x = c;
    } else regs.c = false;

    regs.v = false;
    regs.n = (r & p.ms) != 0;
    regs.z = r == 0;
    //BUG.say(sprintf('I_LSR.%s num %d d $%08x r $%08x', szChr(p.z), s, d, r));		
    return {p.cyc[0] + (dea.m == M_rdd ? s << 1 : 0), 0, 0};
}

std::array<int, 3> M68kCore::I_ROL(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    int s = ldeaTable[sea.t](sea, p.z) & 63;
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    int d = ldeaTable[dea.t](dea, p.z);
    int n = s;
    uint32_t r = static_cast<uint32_t>(d);
    bool c = false;

    if (n > 0) {
        for (; n > 0; --n) {
            c = (r & p.ms) != 0;
            r <<= 1;
            r = (r & p.mz);
            if (c) r = (r | 1);
        }
        steaTable[dea.t](dea, p.z, r);
        regs.c = c;
    } else regs.c = false;

    regs.v = false;
    regs.n = (r & p.ms) != 0;
    regs.z = r == 0;
    //BUG.say(sprintf('I_ROL.%s num %d d $%08x r $%08x', szChr(p.z), s, d, r));		
    return {p.cyc[0] + (dea.m == M_rdd ? s << 1 : 0), 0, 0};
}
// ==== chunk m68k_core_07 ====
std::array<int, 3> M68kCore::I_ROR(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = static_cast<uint32_t>(ldeaTable[sea.t](sea, p.z) & 63);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    uint32_t d = static_cast<uint32_t>(ldeaTable[dea.t](dea, p.z));
    int n = s;
    uint32_t r = d;
    bool c = false;

    if (n > 0) {
        for (; n > 0; --n) {
            c = (r & 1) != 0;
            r = static_cast<uint32_t>(r) >> 1;
            if (c) r = (p.ms | r) & 0xFFFFFFFF;
        }
        steaTable[dea.t](dea, p.z, r);
        regs.c = c;
    } else regs.c = false;

    regs.v = false;
    regs.n = (r & p.ms) != 0;
    regs.z = r == 0;
    //BUG.say(sprintf('I_ROR.%s num %d d $%08x r $%08x', szChr(p.z), s, d, r));		
    return {static_cast<int>(p.cyc[0] + (dea.m == M_rdd ? s << 1 : 0)), 0, 0}; //FIXME
}

std::array<int, 3> M68kCore::I_ROXL(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = static_cast<uint32_t>(ldeaTable[sea.t](sea, p.z) & 63);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    uint32_t d = static_cast<uint32_t>(ldeaTable[dea.t](dea, p.z));
    int n = s;
    uint32_t r = d;
    bool c = false;
    bool x = regs.x; //var _x = x?1:0;

    if (n > 0) {
        for (; n > 0; --n) {
            c = (r & p.ms) != 0;
            r = static_cast<uint32_t>(r) << 1;
            r = (r & p.mz) & 0xFFFFFFFF;
            if (x) r = (r | 1) & 0xFFFFFFFF;
            x = c;
        }
        steaTable[dea.t](dea, p.z, r);
        regs.c = regs.x = c;
    } else regs.c = regs.x;

    regs.v = false;
    regs.n = (r & p.ms) != 0;
    regs.z = r == 0;
    //BUG.say(sprintf('I_ROXL.%s num %d d $%08x ox %d nx %d r $%08x', szChr(p.z), s, d, _x, regs.x?1:0, r));		
    return {static_cast<int>(p.cyc[0] + (dea.m == M_rdd ? s << 1 : 0)), 0, 0}; //FIXME
}

std::array<int, 3> M68kCore::I_ROXR(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = static_cast<uint32_t>(ldeaTable[sea.t](sea, p.z) & 63);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    uint32_t d = static_cast<uint32_t>(ldeaTable[dea.t](dea, p.z));
    int n = s;
    uint32_t r = d;
    bool c = false;
    bool x = regs.x; //var _x = x?1:0;

    if (n > 0) {
        for (; n > 0; --n) {
            c = (r & 1) != 0;
            r = static_cast<uint32_t>(r) >> 1;
            if (x) r = (p.ms | r) & 0xFFFFFFFF;
            x = c;
        }
        steaTable[dea.t](dea, p.z, r);
        regs.c = regs.x = c;
    } else regs.c = regs.x;

    regs.v = false;
    regs.n = (r & p.ms) != 0;
    regs.z = r == 0;
    //BUG.say(sprintf('I_ROXR.%s num %d d $%08x ox %d nx %d r $%08x', szChr(p.z), s, d, _x, regs.x?1:0, r));		
    return {static_cast<int>(p.cyc[0] + (dea.m == M_rdd ? s << 1 : 0)), 0, 0}; //FIXME
}

std::array<int, 3> M68kCore::I_SWAP(IPar& p) {
    EffAddr& dea = this->exeaTable[p.d.m](p.d, 4);
    uint32_t d = static_cast<uint32_t>(ldeaTable[dea.t](dea, 4));
    uint32_t r = ((d << 16) | (static_cast<uint32_t>(d) >> 16)) & 0xFFFFFFFF;
    steaTable[dea.t](dea, 4, r);

    regs.n = (r & 0x80000000) != 0;
    regs.z = r == 0;
    regs.v = false;
    regs.c = false;
    //BUG.say(sprintf('I_SWAP.%s d $%08x r $%08x', szChr(p.z), d, r));								
    return p.cyc;
}

/*-----------------------------------------------------------------------*/
/* Bit Manipulation */

std::array<int, 3> M68kCore::I_BCHG(IPar& p) {
    int dz = p.d.m == M_rdd ? 4 : 1;
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = static_cast<uint32_t>(ldeaTable[sea.t](sea, p.z) & 0xffff);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, dz);
    uint32_t d = static_cast<uint32_t>(ldeaTable[dea.t](dea, dz));
    uint32_t m = (1u << (s % (p.d.m == M_rdd ? 32 : 8))) & 0xFFFFFFFF;

    uint32_t r = ((d & m) ? (d & ~m) : (d | m)) & 0xFFFFFFFF;
    steaTable[dea.t](dea, dz, r);
    regs.z = (d & m) == 0;

    /*if (p.d.m == M_rdd)			
    BUG.say(sprintf("I_BCHG.%s s $%08x == m $%08x, d $%08x, r $%08x", szChr(p.z), s, m, d, r));
    else
    BUG.say(sprintf("I_BCHG.%s s $%02x == m $%02x, d $%02x, r $%02x", szChr(p.z), s, m, d, r));*/

    return p.cyc;
}

std::array<int, 3> M68kCore::I_BCLR(IPar& p) {
    int dz = p.d.m == M_rdd ? 4 : 1;
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = static_cast<uint32_t>(ldeaTable[sea.t](sea, p.z) & 0xffff);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, dz);
    uint32_t d = static_cast<uint32_t>(ldeaTable[dea.t](dea, dz));
    uint32_t m = (1u << (s % (p.d.m == M_rdd ? 32 : 8))) & 0xFFFFFFFF;

    uint32_t r = (d & ~m) & 0xFFFFFFFF;
    steaTable[dea.t](dea, dz, r);
    regs.z = (d & m) == 0;

    /*if (p.d.m == M_rdd)			
    BUG.say(sprintf("I_BCLR.%s s $%08x == m $%08x, d $%08x, r $%08x", szChr(p.z), s, m, d, r));
    else
    BUG.say(sprintf("I_BCLR.%s s $%02x == m $%02x, d $%02x, r $%02x", szChr(p.z), s, m, d, r));*/
    return p.cyc;
}

std::array<int, 3> M68kCore::I_BSET(IPar& p) {
    int dz = p.d.m == M_rdd ? 4 : 1;
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = static_cast<uint32_t>(ldeaTable[sea.t](sea, p.z) & 0xffff);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, dz);
    uint32_t d = static_cast<uint32_t>(ldeaTable[dea.t](dea, dz));
    uint32_t m = (1u << (s % (p.d.m == M_rdd ? 32 : 8))) & 0xFFFFFFFF;

    uint32_t r = (d | m) & 0xFFFFFFFF;
    steaTable[dea.t](dea, dz, r);
    regs.z = (d & m) == 0;

    /*if (p.d.m == M_rdd)			
    BUG.say(sprintf("I_BSET.%s s $%08x == m $%08x, d $%08x, r $%08x", szChr(p.z), s, m, d, r));
    else
    BUG.say(sprintf("I_BSET.%s s $%02x == m $%02x, d $%02x, r $%02x", szChr(p.z), s, m, d, r));*/
    return p.cyc;
}

std::array<int, 3> M68kCore::I_BTST(IPar& p) {
    int dz = p.d.m == M_rdd ? 4 : 1;
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = static_cast<uint32_t>(ldeaTable[sea.t](sea, p.z) & 0xffff);
    EffAddr& dea = this->exeaTable[p.d.m](p.d, dz);
    uint32_t d = static_cast<uint32_t>(ldeaTable[dea.t](dea, dz));
    uint32_t m = (1u << (s % (p.d.m == M_rdd ? 32 : 8))) & 0xFFFFFFFF;

    regs.z = (d & m) == 0;

    /*if (p.d.m == M_rdd)			
    BUG.say(sprintf("I_BTST.%s s $%08x == m $%08x, d $%08x, r $%08x", szChr(p.z), s, m, d, r));
    else
    BUG.say(sprintf("I_BTST.%s s $%02x == m $%02x, d $%02x, r $%02x", szChr(p.z), s, m, d, r));*/
    return p.cyc;
}

/*-----------------------------------------------------------------------*/
/* Binary-Coded Decimal */

std::array<int, 3> M68kCore::I_ABCD(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = static_cast<uint32_t>(ldeaTable[sea.t](sea, p.z));
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    uint32_t d = static_cast<uint32_t>(ldeaTable[dea.t](dea, p.z));
    int x = regs.x ? 1 : 0;
    bool c = false;

    int s_h = (s >> 4) & 0xf;
    int s_l = s & 0xf;
    int d_h = (d >> 4) & 0xf;
    int d_l = d & 0xf;

    int l = s_l + d_l + x;
    if (l > 9) {
        l -= 10;
        c = true;
    }
    int h = s_h + d_h + (c ? 1 : 0);
    c = false;
    if (h > 9) {
        h -= 10;
        c = true;
    }
    uint32_t r = (h << 4) | l;

    steaTable[dea.t](dea, p.z, r);

    regs.x = regs.c = c;
    if (r) regs.z = false;
    if (false) { //? PORT: 'undef' is not defined in C++. In JS, this might be a global flag or a typo for 'true' or a specific state. 
        regs.n = !regs.n; //undef
        regs.v = !regs.v; //undef
    }
    //BUG.say(sprintf('I_ABCD.%s s $%02x d $%02x x %d | s_h %d s_l %d d_h %d d_l %d | r $%02x c %d', szChr(p.z), s, d, x, s_h, s_l, d_h, d_l, r, c?1:0));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_NBCD(IPar& p) {
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    uint32_t d = static_cast<uint32_t>(ldeaTable[dea.t](dea, p.z));
    bool c = false;

    int d_h = (d >> 4) & 0xf;
    int d_l = d & 0xf;

    int l = 0 - d_l;
    if (l < 0) {
        l += 10;
        c = true;
    }
    int h = 0 - d_h - (c ? 1 : 0);
    c = false;
    if (h < 0) {
        h += 10;
        c = true;
    }
    uint32_t r = (h << 4) | l;

    steaTable[dea.t](dea, p.z, r);

    regs.x = regs.c = c;
    if (r) regs.z = false;
    if (false) { //? PORT: 'undef' is not defined in C++.
        regs.n = !regs.n; //undef
        regs.v = !regs.v; //undef
    }
    //BUG.say(sprintf('I_NBCD.%s s $%02x d $%02x x %d | s_h %d s_l %d d_h %d d_l %d | r $%02x c %d', szChr(p.z), s, d, x, s_h, s_l, d_h, d_l, r, c?1:0));
    return p.cyc;
}
// ==== chunk m68k_core_08 ====
std::array<int, 3> M68kCore::I_SBCD(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = ldeaTable[sea.t](sea, p.z);
    
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    uint32_t d = ldeaTable[dea.t](dea, p.z);
    
    int x = regs.x ? 1 : 0;
    bool c = false;

    int s_h = (s >> 4) & 0xf;
    int s_l = s & 0xf;
    int d_h = (d >> 4) & 0xf;
    int d_l = d & 0xf;

    int l = d_l - s_l - x;
    if (l < 0) {
        l += 10;
        c = true;
    }
    int h = d_h - s_h - (c ? 1 : 0);
    c = false;
    if (h < 0) {
        h += 10;
        c = true;
    }
    uint32_t r = (h << 4) | l;

    steaTable[dea.t](dea, p.z, r);

    regs.x = regs.c = c;
    if (r) regs.z = false;
    if (undef) {
        regs.n = !regs.n; //undef
        regs.v = !regs.v; //undef
    }
    //BUG.say(sprintf('I_SBCD.%s s $%02x d $%02x x %d | s_h %d s_l %d d_h %d d_l %d | r $%02x c %d', szChr(p.z), s, d, x, s_h, s_l, d_h, d_l, r, c?1:0));
    return p.cyc;
}

/*-----------------------------------------------------------------------*/
/* Program Control */

std::array<int, 3> M68kCore::I_Bcc(IPar& p) {
    int cc = p.c.cc;
    int dp = p.c.dp;
    int16_t dp16;
    uint32_t pc;

    if (dp == 0) dp16 = nextIWord();
    //else if (dp == 255) Fatal(SAEE_CPU_68020_Required, 'cpu.I_Bcc() Full extension index detected (not a 68000 programm)');

    if (ccTrue(cc)) {
        if (dp == 0) pc = add32(regs.pc - 2, extWord(dp16));
        else pc = add32(regs.pc, extByte(dp));
        //BUG.say(sprintf('I_Bcc pc $%08x', pc));		
        setPC(pc);
        return p.cycTaken;
    }
    //ccna
    return p.cyc;
}

std::array<int, 3> M68kCore::I_DBcc(IPar& p) {
    int cc = p.c.cc;
    int16_t dp = nextIWord();
    std::array<int, 3> cyc;

    if (!ccTrue(cc)) {
        EffAddr ea;
        effAddr_init(ea, M_rdd, p.c.dr);
        exEA(ea, p.z);
        uint32_t dr = ldEA(ea, p.z);

        if (dr--) {
            uint32_t pc = add32(regs.pc - 2, extWord(dp));
            setPC(pc);
            cyc = p.cycFalseTaken;
        } else {
            dr = 0xffff;
            cyc = p.cycFalse;
        }
        stEA(ea, p.z, dr);
    } else cyc = p.cycTrue;
    //ccna
    return cyc;
}

std::array<int, 3> M68kCore::I_Scc(IPar& p) {
    //var cc = p.s.r;
    int cc = p.c.cc;
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    uint32_t foo = ldeaTable[dea.t](dea, p.z); /* In the MC68000 and MC68008 a memory location is read before it is cleared. */
    bool isTrue = ccTrue(cc);
    steaTable[dea.t](dea, p.z, isTrue ? 0xff : 0);
    //ccna
    //BUG.say(sprintf('I_S%s, cc %d, ccTrue %d, cyc %d', ccNames[cc], cc, ccTrue(cc)?1:0, isTrue ? p.cycTrue : p.cycFalse));		
    return isTrue ? p.cycTrue : p.cycFalse;
}

std::array<int, 3> M68kCore::I_BRA(IPar& p) {
    int dp = p.c.dp;
    uint32_t pc;

    if (dp == 0) {
        dp = extWord(nextIWord());
        pc = add32(regs.pc - 2, dp);
    }
    //else if (dp == 255) Fatal(SAEE_CPU_68020_Required, 'cpu.I_BRA() Full extension index detected (not a 68000 programm)');
    else pc = add32(regs.pc, extByte(dp));

    setPC(pc);
    //ccna
    return p.cycTaken;
}

std::array<int, 3> M68kCore::I_BSR(IPar& p) {
    int dp = p.c.dp;
    uint32_t pc;

    if (dp == 0) {
        dp = extWord(nextIWord());
        pc = add32(regs.pc - 2, dp);
    }
    //else if (dp == 255) Fatal(SAEE_CPU_68020_Required, 'cpu.I_BSR() Full extension index detected (not a 68000 programm)');
    else pc = add32(regs.pc, extByte(dp));

    EffAddr ea;
    effAddr_init(ea, M_ripr, 7);
    exEA(ea, 4);
    stEA(ea, 4, regs.pc);
    setPC(pc);
    //ccna
    return p.cycTaken;
}

std::array<int, 3> M68kCore::I_JMP(IPar& p) {
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    setPC(dea.a);
    //ccna		
    //BUG.say(sprintf('I_JMP $%08x', dea.a));		
    return p.cyc;
}

std::array<int, 3> M68kCore::I_JSR(IPar& p) {
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    
    EffAddr ea;
    effAddr_init(ea, M_ripr, 7);
    exEA(ea, 4);
    stEA(ea, 4, regs.pc);
    setPC(dea.a);
    //ccna		
    //BUG.say(sprintf('I_JSR $%08x', dea.a));			
    return p.cyc;
}

std::array<int, 3> M68kCore::I_RTR(IPar& p) {
    EffAddr ea_ccr;
    effAddr_init(ea_ccr, M_ripo, 7);
    exEA(ea_ccr, 2);
    uint32_t ccr = ldeaTable[ea_ccr.t](ea_ccr, 2) & 0xff;
    
    EffAddr ea_pc;
    effAddr_init(ea_pc, M_ripo, 7);
    exEA(ea_pc, 4);
    uint32_t pc = ldeaTable[ea_pc.t](ea_pc, 4);
    
    setCCR(ccr);
    setPC(pc);
    //BUG.say(sprintf('I_RTR crr $%04x pc $%08x', crr, pc));		
    return p.cyc;
}

std::array<int, 3> M68kCore::I_RTS(IPar& p) {
    EffAddr ea;
    effAddr_init(ea, M_ripo, 7);
    exEA(ea, 4);
    uint32_t pc = ldeaTable[ea.t](ea, 4);
    //BUG.say(sprintf('I_RTS() regs.pc $%08x newpc $%08x', regs.pc, pc));	
    setPC(pc);
    //ccna                                  
    return p.cyc;
}

std::array<int, 3> M68kCore::I_TST(IPar& p) {
    EffAddr& dea = this->exeaTable[p.d.m](p.d, p.z);
    uint32_t r = ldeaTable[dea.t](dea, p.z); //r = extAuto(r, p.z);
    flgLogical(r, p.z);
    //BUG.say(sprintf('I_TST.%s r $%08x', szChr(p.z), r));
    return p.cyc;
}

std::array<int, 3> M68kCore::I_NOP(IPar& p) {
    //BUG.say('I_NOP');	
    return p.cyc;
}

/*-----------------------------------------------------------------------*/
/* System Control - CCR */

std::array<int, 3> M68kCore::I_ANDI_CCR(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = ldeaTable[sea.t](sea, p.z);
    uint32_t d = getCCR();
    uint32_t r = s & d;
    setCCR(r);
    //BUG.say(sprintf('I_ANDI_CCR.%s val $%02x, old $%02x new $%02x', szChr(p.z), s, d, r));				
    return p.cyc;
}

std::array<int, 3> M68kCore::I_EORI_CCR(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = ldeaTable[sea.t](sea, p.z);
    uint32_t d = getCCR();
    uint32_t r = s ^ d;
    setCCR(r);
    //BUG.say(sprintf('I_EORI_CCR.%s val $%02x, old $%02x new $%02x', szChr(p.z), s, d, r));		
    return p.cyc;
}

std::array<int, 3> M68kCore::I_ORI_CCR(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t s = ldeaTable[sea.t](sea, p.z);
    uint32_t d = getCCR();
    uint32_t r = s | d;
    setCCR(r);
    //BUG.say(sprintf('I_ORI_CCR.%s val $%02x, old $%02x new $%02x', szChr(p.z), s, d, r));				
    return p.cyc;
}

std::array<int, 3> M68kCore::I_MOVE_2CCR(IPar& p) {
    EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
    uint32_t ccr = ldeaTable[sea.t](sea, p.z) & 0xff;
    //BUG.say(sprintf('I_MOVE_2CCR.%s old $%02x new $%02x', szChr(p.z), getCCR(), ccr));		
    setCCR(ccr);
    return p.cyc;
}

/*function I_MOVE_CCR2(p) { //ups, not for the 68000
var ccr = getCCR();
var dea = exeaTable[p.d.m](p.d, p.z);
steaTable[dea.t](dea, p.z, ccr);  	
//ccna	
//BUG.say(sprintf('I_MOVE_CCR2.%s $%02x', szChr(p.z), ccr));		
return p.cyc;
}*/

/*-----------------------------------------------------------------------*/
/* System Control - SR */

std::array<int, 3> M68kCore::I_ANDI_SR(IPar& p) {
    if (regs.s) {
        EffAddr& sea = this->exeaTable[p.s.m](p.s, p.z);
        uint32_t s = ldeaTable[sea.t](sea, p.z);
        uint32_t d = getSR();
        uint32_t r = s & d;
        //BUG.say(sprintf('I_ANDI_SR.%s val $%02x, old $%02x new $%02x', szChr(p.z), s, d, r));				
        setSR(r);
        return p.cyc;
    } else {
        BUG.say("I_ANDI_SR PRIVILIG VIOLATION");
        regs.pc = fault.pc;
        return exception(8);
    }
}
// ==== chunk m68k_core_09 ====
std::array<int, 3> M68kCore::I_EORI_SR(IPar& p) {
    if (regs.s) {
        EffAddr& sea = exeaTable[p.s.m](p.s, p.z);
        uint32_t s = ldeaTable[sea.t](sea, p.z);
        uint32_t d = getSR();
        uint32_t r = s ^ d;
        //BUG.say(sprintf('I_EORI_SR.%s val $%02x, old $%02x new $%02x', szChr(p.z), s, d, r));		
        setSR(r);
        return p.cyc;
    } else {
        BUG.say("I_EORI_SR PRIVILIG VIOLATION");
        regs.pc = fault.pc;
        return exception(8);
    }
}

std::array<int, 3> M68kCore::I_ORI_SR(IPar& p) {
    if (regs.s) {
        EffAddr& sea = exeaTable[p.s.m](p.s, p.z);
        uint32_t s = ldeaTable[sea.t](sea, p.z);
        uint32_t d = getSR();
        uint32_t r = s | d;
        //BUG.say(sprintf('I_ORI_SR.%s val $%02x, old $%02x new $%02x', szChr(p.z), s, d, r));				
        setSR(r);
        return p.cyc;
    } else {
        BUG.say("I_ORI_SR PRIVILIG VIOLATION");
        regs.pc = fault.pc;
        return exception(8);
    }
}

std::array<int, 3> M68kCore::I_MOVE_2SR(IPar& p) {
    if (regs.s) {
        EffAddr& sea = exeaTable[p.s.m](p.s, p.z);
        uint32_t sr = ldeaTable[sea.t](sea, p.z);
        //BUG.say(sprintf('I_MOVE_2SR.%s sr $%04x', szChr(p.z), sr));		 			
        setSR(sr);
        return p.cyc;
    } else {
        BUG.say("I_MOVE_2SR PRIVILIG VIOLATION");
        regs.pc = fault.pc;
        return exception(8);
    }
}

std::array<int, 3> M68kCore::I_MOVE_SR2(IPar& p) {
    uint32_t sr = getSR();
    EffAddr& dea = exeaTable[p.d.m](p.d, p.z);
    uint32_t foo = ldeaTable[dea.t](dea, p.z); /* Memory destination is read before it is written to. */
    steaTable[dea.t](dea, p.z, sr);
    //ccna	
    //BUG.say(sprintf('I_MOVE_SR2.%s sr $%04x', szChr(p.z), sr));		 			
    return p.cyc;
}

/*-----------------------------------------------------------------------*/
/* System Control - USP */

std::array<int, 3> M68kCore::I_MOVE_USP2A(IPar& p) {
    if (regs.s) {
        EffAddr& dea = exeaTable[p.d.m](p.d, p.z);
        steaTable[dea.t](dea, p.z, regs.usp);
        return p.cyc;
    } else {
        BUG.say("I_MOVE_USP PRIVILIG VIOLATION");
        regs.pc = fault.pc;
        return exception(8);
    }
}

std::array<int, 3> M68kCore::I_MOVE_A2USP(IPar& p) {
    if (regs.s) {
        EffAddr& sea = exeaTable[p.s.m](p.s, p.z);
        regs.usp = ldeaTable[sea.t](sea, p.z);
        return p.cyc;
    } else {
        BUG.say("I_MOVE_USP PRIVILIG VIOLATION");
        regs.pc = fault.pc;
        return exception(8);
    }
}

/*-----------------------------------------------------------------------*/
/* System Control */

std::array<int, 3> M68kCore::I_CHK(IPar& p) {
    EffAddr& sea = exeaTable[p.s.m](p.s, p.z);
    uint32_t s = ldeaTable[sea.t](sea, p.z);
    EffAddr& dea = exeaTable[p.d.m](p.d, p.z);
    uint32_t d = ldeaTable[dea.t](dea, p.z);

    //BUG.say(sprintf('I_CHK.%s s $%08x d $%08x (d>s||d<0)', szChr(p.z), s, d));

    //? PORT: 'undef' is undefined in the JS source (likely a typo or missing global). 
    // In JS, referencing an undefined variable throws a ReferenceError.
    // However, in this context, it might be intended as a flag or always false.
    // Given the strict "bit-identical" requirement and the likely crash in JS if 'undef' is truly undefined,
    //? PORT: unverified here, check against the JS
    // If 'undef' is not defined in the JS scope, this function would crash.
    // Looking at typical ports, this might be a remnant. 
    //? PORT: unverified here, check against the JS
    // If 'undef' is not defined, the JS would throw.
    // However, often in these decompiles, 'undef' might be a global flag.
    //? PORT: unverified here, check against the JS
    bool undef = false; 
    if (undef) {
        regs.z = !regs.z; //undef
        regs.v = !regs.v; //undef
        regs.c = !regs.c; //undef
    }
    if (d > s) {
        regs.n = false;
        regs.pc = fault.pc;
        //? PORT: JS returns exception(6) + p.cycTaken. In JS, this is likely an array addition or object merge?
        // exception(6) returns std::array<int,3>. p.cycTaken is std::array<int,3>.
        // The JS code `return exception(6) + p.cycTaken;` suggests it returns a combined cycle count.
        // In the header, I_CHK returns std::array<int,3>.
        // How does JS add two arrays? It doesn't natively. 
        //? PORT: unverified here, check against the JS
        // And `std::array<int, 3> I_CHK(IPar& p);`
        // If JS returns an array, `array + array` is not valid JS.
        //? PORT: unverified here, check against the JS
        // This is a conflict. 
        //? PORT: unverified here, check against the JS
        // `I_CHK` has `+ p.cycTaken`.
        // If `exception` returns an array, this JS is invalid unless `exception` returns a number.
        // But the header declares it returns an array.
        //? PORT: unverified here, check against the JS
        // If I look at `mkCyc`, it returns an array.
        //? PORT: unverified here, check against the JS
        // If `exception` returns an array, this is fine.
        // If `I_CHK` does `exception(6) + p.cycTaken`, and both are arrays, JS would fail.
        // UNLESS `exception` returns a number in JS.
        // If `exception` returns a number in JS, then the header `std::array<int, 3> exception` is a mismatch.
        //? PORT: unverified here, check against the JS
        std::array<int, 3> excCyc = exception(6);
        return { excCyc[0] + p.cycTaken[0], excCyc[1] + p.cycTaken[1], excCyc[2] + p.cycTaken[2] };
    } else if (d & 0x8000) { /* 68000 word only */
        regs.n = true;
        regs.pc = fault.pc;
        std::array<int, 3> excCyc = exception(6);
        return { excCyc[0] + p.cycTaken[0], excCyc[1] + p.cycTaken[1], excCyc[2] + p.cycTaken[2] };
    }
    return p.cyc;
}

std::array<int, 3> M68kCore::I_ILLEGAL(IPar& p) {
    if (illegalHook) illegalHook(fault.pc, fault.op);
    uint16_t op = fault.op;
    uint32_t pc = fault.pc;

    //if (op == 0x4E7B && AMIGA.mem.load32(0x10) == 0 && (pc & 0xf80000) == 0xf80000)
    //	Fatal(SAEE_CPU_68020_Required, 'Your Kickstart requires a 68020');

    if ((op & 0xf000) == 0xf000) {
        //BUG.say(sprintf('I_ILLEGAL exception 11, line F[1111] emulator, op $%04x, pc $%08x', op, pc));
        //AMIGA.cpu.diss(fault.pc - 8, 20);
        //AMIGA.cpu.dump();
        regs.pc = fault.pc;
        return exception(11);
    } else if ((op & 0xf000) == 0xa000) {
        //BUG.say(sprintf('I_ILLEGAL exception 10, line A[1010] emulator, op $%04x, pc $%08x', op, pc));
        //AMIGA.cpu.diss(fault.pc - 8, 20);
        //AMIGA.cpu.dump();
        regs.pc = fault.pc;
        return exception(10);
    }

    //BUG.say(sprintf('I_ILLEGAL exception 4, op $%04x, pc $%08x', op, pc));
    //AMIGA.cpu.diss(fault.pc - 8, 20);
    //AMIGA.cpu.dump();
    regs.pc = fault.pc;
    return exception(4);
    //ccna
}

std::array<int, 3> M68kCore::I_RESET(IPar& p) {
    if (regs.s) {
        BUG.say("I_RESET()");
        //AMIGA.reset();

        return p.cyc;
    } else {
        BUG.say("I_RESET PRIVILIG VIOLATION");
        regs.pc = fault.pc;
        return exception(8);
    }
}

std::array<int, 3> M68kCore::I_RTE(IPar& p) {
    if (regs.s) {
        EffAddr ea1;
        ea1.m = M_ripo;
        ea1.r = 7;
        uint32_t sr = ldEA(exEA(ea1, 2), 2);
        EffAddr ea2;
        ea2.m = M_ripo;
        ea2.r = 7;
        uint32_t pc = ldEA(exEA(ea2, 4), 4);
        setSR(sr);
        //BUG.say(sprintf('I_RTE sr $%04x newpc $%08x oldpc $%08x', sr, pc, regs.pc));		
        setPC(pc);
        return p.cyc;
    } else {
        BUG.say("I_RTE PRIVILEG VIOLATION");
        regs.pc = fault.pc;
        return exception(8);
    }
}

std::array<int, 3> M68kCore::I_STOP(IPar& p) {
    if (regs.s) {
        EffAddr& sea = exeaTable[p.s.m](p.s, p.z);
        uint32_t sr = ldeaTable[sea.t](sea, p.z);
        setSR(sr);

        regs.stopped = true;
        //if ((AMIGA.spcflags & SPCFLAG_DOTRACE) == 0)
        //	set_special(SPCFLAG_STOP);

        //BUG.say(sprintf('I_STOP() new sr $%04x', regs.sr));
        return p.cyc;
    } else {
        BUG.say("I_STOP PRIVILIG VIOLATION");
        regs.pc = fault.pc;
        return exception(8);
    }
}

std::array<int, 3> M68kCore::I_TRAP(IPar& p) {
    EffAddr& dea = exeaTable[p.d.m](p.d, p.z);
    uint32_t vec = ldeaTable[dea.t](dea, p.z);
    //BUG.say(sprintf('I_TRAP exception 32 + %d', vec));										
    return exception(32 + vec);
    //ccna
}

std::array<int, 3> M68kCore::I_TRAPV(IPar& p) {
    if (regs.v) {
        BUG.say("I_TRAPV exception 7");
        return exception(7);
    }
    //ccna
    return p.cyc;
}

std::array<int, 3> M68kCore::I_TAS(IPar& p) {
    EffAddr& dea = exeaTable[p.d.m](p.d, p.z);
    uint32_t d = ldeaTable[dea.t](dea, p.z);
    uint32_t r = 0x80 | d;
    steaTable[dea.t](dea, p.z, r);
    regs.n = (d & 0x80) != 0;
    regs.z = d == 0;
    regs.v = false;
    regs.c = false;
    //BUG.say(sprintf('I_TAS.%s d $%02x r $%02x', szChr(p.z), d, r));
    return p.cyc;
}

/*-----------------------------------------------------------------------*/
/*-----------------------------------------------------------------------*/
/*-----------------------------------------------------------------------*/

std::array<int, 3> M68kCore::mkCyc(int z, int m) {
    /*switch (m) {
    case M_rdd:
    case M_rda: return 0;	
    case M_ria: return z == 4 ? 8 : 4;
    case M_ripo: return z == 4 ? 8 : 4;
    case M_ripr: return z == 4 ? 10 : 6;
    case M_rid: return z == 4 ? 12 : 8;
    case M_rii: return z == 4 ? 14 : 10;
    case M_pcid: return z == 4 ? 12 : 8;
    case M_pcii: return z == 4 ? 14 : 10;
    case M_absw: return z == 4 ? 12 : 8;
    case M_absl: return z == 4 ? 16 : 12;
    case M_imm:
    case M_list: return z == 4 ? 8 : 4;
    }*/
    switch (m) {
        case M_rdd:
        case M_rda: return z == 4 ? std::array<int, 3>{0, 0, 0} : std::array<int, 3>{0, 0, 0};
        case M_ria: return z == 4 ? std::array<int, 3>{8, 2, 0} : std::array<int, 3>{4, 1, 0};
        case M_ripo: return z == 4 ? std::array<int, 3>{8, 2, 0} : std::array<int, 3>{4, 1, 0};
        case M_ripr: return z == 4 ? std::array<int, 3>{10, 2, 0} : std::array<int, 3>{6, 1, 0};
        case M_rid: return z == 4 ? std::array<int, 3>{12, 3, 0} : std::array<int, 3>{8, 2, 0};
        case M_rii: return z == 4 ? std::array<int, 3>{14, 3, 0} : std::array<int, 3>{10, 2, 0};
        case M_pcid: return z == 4 ? std::array<int, 3>{12, 3, 0} : std::array<int, 3>{8, 2, 0};
        case M_pcii: return z == 4 ? std::array<int, 3>{14, 3, 0} : std::array<int, 3>{10, 2, 0};
        case M_absw: return z == 4 ? std::array<int, 3>{12, 3, 0} : std::array<int, 3>{8, 2, 0};
        case M_absl: return z == 4 ? std::array<int, 3>{16, 4, 0} : std::array<int, 3>{12, 3, 0};
        case M_imm:
        case M_list: return z == 4 ? std::array<int, 3>{8, 2, 0} : std::array<int, 3>{4, 1, 0};
    }
    //? PORT: JS switch falls through or returns undefined if no case matches. 
    // In C++, we must return something. The JS likely relies on the caller handling undefined or 
    // the cases covering all valid modes. 
    //? PORT: unverified here, check against the JS
    return std::array<int, 3>{0, 0, 0};
}
// ==== chunk m68k_core_10 ====
M68kCore::IDef M68kCore::mkN(uint16_t op, const std::string& mn, std::array<int, 3> cyc) {
    IDef i;
    i.op = op;
    i.pr = false;
    i.mn = mn;
    i.f = nullptr;
    i.p = IPar();
    i.p.cyc = cyc;
    return i;
}

M68kCore::IDef M68kCore::mkS(uint16_t op, const std::string& mn, int z, int s, int r, std::array<int, 3> cyc, bool add) {
    IDef i;
    i.op = op;
    i.pr = false;
    i.mn = mn;
    i.f = nullptr;
    i.p = IPar();
    i.p.z = z;
    i.p.s = {s, 0, r, 0, {0, 0, 0}};   // new effAddr(m, r): fields m, t, r, a, c
    i.p.s.c = mkCyc(z, s);
    i.p.cyc = cyc;
    if (add) i.p.cyc[0] += i.p.s.c[0];
    i.p.cyc[1] += i.p.s.c[1];
    i.p.cyc[2] += i.p.s.c[2];
    return i;
}

M68kCore::IDef M68kCore::mkD(uint16_t op, const std::string& mn, int z, int d, int r, std::array<int, 3> cyc, bool add) {
    IDef i;
    i.op = op;
    i.pr = false;
    i.mn = mn;
    i.f = nullptr;
    i.p = IPar();
    i.p.z = z;
    i.p.d = {d, 0, r, 0, {0, 0, 0}};   // new effAddr(m, r): fields m, t, r, a, c
    i.p.d.c = mkCyc(z, d);
    i.p.cyc = cyc;
    if (add) i.p.cyc[0] += i.p.d.c[0];
    i.p.cyc[1] += i.p.d.c[1];
    i.p.cyc[2] += i.p.d.c[2];
    return i;
}

M68kCore::IDef M68kCore::mkSD(uint16_t op, const std::string& mn, int z, int sm, int sr, int dm, int dr, std::array<int, 3> cyc, bool sa, bool da) {
    IDef i;
    i.op = op;
    i.pr = false;
    i.mn = mn;
    i.f = nullptr;
    i.p = IPar();
    i.p.z = z;
    i.p.ms = z == 1 ? 0x80 : (z == 2 ? 0x8000 : 0x80000000);
    i.p.mz = z == 1 ? 0xff : (z == 2 ? 0xffff : 0xffffffff);
    i.p.s = {sm, 0, sr, 0, {0, 0, 0}};   // new effAddr(m, r): fields m, t, r, a, c
    i.p.d = {dm, 0, dr, 0, {0, 0, 0}};   // new effAddr(m, r): fields m, t, r, a, c
    i.p.s.c = mkCyc(z, sm);
    i.p.d.c = mkCyc(z, dm);
    i.p.cyc = cyc;
    if (sa) i.p.cyc[0] += i.p.s.c[0];
    if (da) i.p.cyc[0] += i.p.d.c[0];
    i.p.cyc[1] += i.p.s.c[1];
    i.p.cyc[2] += i.p.s.c[2];
    i.p.cyc[1] += i.p.d.c[1];
    i.p.cyc[2] += i.p.d.c[2];
    return i;
}

M68kCore::IDef M68kCore::mkC(uint16_t op, const std::string& mn, int sz, int cc, int dp, int dr, std::array<int, 3> cycTaken, std::array<int, 3> cyc) {
    IDef i;
    i.op = op;
    i.pr = false;
    i.mn = mn;
    i.f = nullptr;
    i.p = IPar();
    i.p.z = sz;
    i.p.c = {cc, dp, dr};
    i.p.cycTaken = cycTaken;
    i.p.cyc = cyc;
    return i;
}

M68kCore::IDef M68kCore::mkDBcc(uint16_t op, const std::string& mn, int sz, int cc, int dp, int dr, std::array<int, 3> cycTrue, std::array<int, 3> cycFalseTaken, std::array<int, 3> cycFalse) {
    IDef i;
    i.op = op;
    i.pr = false;
    i.mn = mn;
    i.f = nullptr;
    i.p = IPar();
    i.p.z = sz;
    i.p.c = {cc, dp, dr};
    i.p.cycTrue = cycTrue;
    i.p.cycFalseTaken = cycFalseTaken;
    i.p.cycFalse = cycFalse;
    return i;
}

M68kCore::IDef M68kCore::mkCD(uint16_t op, const std::string& mn, int z, int cc, int dp, int dr, int m, int r, std::array<int, 3> cycTrue, std::array<int, 3> cycFalse, bool add) {
    IDef i;
    i.op = op;
    i.pr = false;
    i.mn = mn;
    i.f = nullptr;
    i.p = IPar();
    i.p.z = z;
    i.p.c = {cc, dp, dr};
    i.p.d = {m, 0, r, 0, {0, 0, 0}};   // new effAddr(m, r): fields m, t, r, a, c
    i.p.d.c = mkCyc(z, m);
    i.p.cycTrue = cycTrue;
    i.p.cycFalse = cycFalse;
    if (add) {
        i.p.cycTrue[0] += i.p.d.c[0];
        i.p.cycFalse[0] += i.p.d.c[0];
    }
    i.p.cycTrue[1] += i.p.d.c[1];
    i.p.cycTrue[2] += i.p.d.c[2];
    i.p.cycFalse[1] += i.p.d.c[1];
    i.p.cycFalse[2] += i.p.d.c[2];
    return i;
}

std::array<int, 3> M68kCore::mkEA(int mr, const std::vector<int>& en, bool inv) {
    int m = (mr >> 3) & 7;
    int r = mr & 7;
    int b = inv ? (r << 3) | m : (m << 3) | r;

    if (m != 7) {
        switch (m) {
            case 0: { if (std::find(en.begin(), en.end(), M_rdd) != en.end()) return {b, M_rdd, r}; break; }
            case 1: { if (std::find(en.begin(), en.end(), M_rda) != en.end()) return {b, M_rda, r}; break; }
            case 2: { if (std::find(en.begin(), en.end(), M_ria) != en.end()) return {b, M_ria, r}; break; }
            case 3: { if (std::find(en.begin(), en.end(), M_ripo) != en.end()) return {b, M_ripo, r}; break; }
            case 4: { if (std::find(en.begin(), en.end(), M_ripr) != en.end()) return {b, M_ripr, r}; break; }
            case 5: { if (std::find(en.begin(), en.end(), M_rid) != en.end()) return {b, M_rid, r}; break; }
            case 6: { if (std::find(en.begin(), en.end(), M_rii) != en.end()) return {b, M_rii, r}; break; }
        }
    } else {
        if (r == 0 && std::find(en.begin(), en.end(), M_absw) != en.end()) return {b, M_absw, -1};
        if (r == 1 && std::find(en.begin(), en.end(), M_absl) != en.end()) return {b, M_absl, -1};
        if (r == 2 && std::find(en.begin(), en.end(), M_pcid) != en.end()) return {b, M_pcid, -1};
        if (r == 3 && std::find(en.begin(), en.end(), M_pcii) != en.end()) return {b, M_pcii, -1};
        if (r == 4 && std::find(en.begin(), en.end(), M_imm) != en.end()) return {b, M_imm, -1};
    }
    return {-1, -1, -1};
}

/* Start of the fun part... */
bool M68kCore::mkiTab() {
    int op, cnt = 0;

    iTab = std::vector<IDef>(0x10000);
    for (op = 0; op < 0x10000; op++) {
        iTab[op] = IDef();
        iTab[op].op = -1;
        iTab[op].pr = false;
        iTab[op].mn = "ILLEGAL";
        iTab[op].f = [this](IPar& p) { return this->I_ILLEGAL(p); };
        iTab[op].p = IPar();
    }

    //ABCD
    {
        int rm, Rx, Ry;

        for (rm = 0; rm < 2; rm++) {
            for (Rx = 0; Rx < 8; Rx++) {
                for (Ry = 0; Ry < 8; Ry++) {
                    op = (12 << 12) | (Rx << 9) | (1 << 8) | (rm << 3) | Ry;

                    if (iTab[op].op == -1) {
                        if (rm == 0)
                            iTab[op] = mkSD(op, "ABCD", 1, M_rdd, Ry, M_rdd, Rx, {6, 1, 0}, false, false);
                        else
                            iTab[op] = mkSD(op, "ABCD", 1, M_ripr, Ry, M_ripr, Rx, {18, 3, 1}, false, false);

                        iTab[op].f = [this](IPar& p) { return this->I_ABCD(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS ABCD " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
    }
    //ADD
    {
        int z, z2, dir, Dn, mr;
        std::vector<int> en;
        std::array<int, 3> ea;
        std::array<int, 3> cyc;

        for (z = 0; z < 3; z++) {
            z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
            for (dir = 0; dir < 2; dir++) {
                if (dir == 0) en = {M_rdd, M_rda, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
                else en = {M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};

                for (Dn = 0; Dn < 8; Dn++) {
                    for (mr = 0; mr < 64; mr++) {
                        ea = mkEA(mr, en, 0); 
                        if (ea[0] != -1) {
                            //if (dir == 0 && ea[1] == M_rda && z == 0) continue; //An word and long only

                            op = (13 << 12) | (Dn << 9) | (dir << 8) | (z << 6) | ea[0];

                            cyc = dir == 0 ? (z2 == 4 ? (ea[1] == M_rdd || ea[1] == M_imm ? std::array<int, 3>{8, 1, 0} : std::array<int, 3>{6, 1, 0}) : std::array<int, 3>{4, 1, 0}) : (z2 == 4 ? std::array<int, 3>{12, 1, 2} : std::array<int, 3>{8, 1, 1});

                            if (iTab[op].op == -1) {
                                if (dir == 0)
                                    iTab[op] = mkSD(op, "ADD", z2, ea[1], ea[2], M_rdd, Dn, cyc, true, false);
                                else
                                    iTab[op] = mkSD(op, "ADD", z2, M_rdd, Dn, ea[1], ea[2], cyc, false, true);

                                iTab[op].f = [this](IPar& p) { return this->I_ADD(p); };
                                cnt++;
                            } else {
                                BUG.say("OP EXISTS ADD " + std::to_string(op));
                                return false;
                            }
                        }
                    }
                }
            }
        }
    }
    //ADDA
    {
        std::vector<int> en = {M_rdd, M_rda, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
        int z, z2, z3, An, mr;
        std::array<int, 3> ea;

        for (z = 0; z < 2; z++) {
            z2 = z == 0 ? 2 : 4;
            z3 = z == 0 ? 3 : 7;
            for (An = 0; An < 8; An++) {
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (13 << 12) | (An << 9) | (z3 << 6) | ea[0];

                        if (iTab[op].op == -1) {
                            iTab[op] = mkSD(op, "ADDA", z2, ea[1], ea[2], M_rda, An, z2 == 4 ? (ea[1] == M_rdd || ea[1] == M_imm ? std::array<int, 3>{8, 1, 0} : std::array<int, 3>{6, 1, 0}) : std::array<int, 3>{8, 1, 0}, true, false);
                            iTab[op].f = [this](IPar& p) { return this->I_ADDA(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS ADDA " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
    }
    //ADDI	
    {
        std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
        int z, z2, mr;
        std::array<int, 3> ea;

        for (z = 0; z < 3; z++) {
            z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
            for (mr = 0; mr < 64; mr++) {
                ea = mkEA(mr, en, 0);
                if (ea[0] != -1) {
                    op = (6 << 8) | (z << 6) | ea[0];

                    if (iTab[op].op == -1) {
                        iTab[op] = mkSD(op, "ADDI", z2, M_imm, -1, ea[1], ea[2], ea[1] == M_rdd ? (z2 == 4 ? std::array<int, 3>{16, 3, 0} : std::array<int, 3>{8, 2, 0}) : (z2 == 4 ? std::array<int, 3>{20, 3, 2} : std::array<int, 3>{12, 2, 1}), false, ea[1] != M_rdd);
                        iTab[op].f = [this](IPar& p) { return this->I_ADDI(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS ADDI " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
    }
    //ADDQ	
    {
        std::vector<int> en = {M_rdd, M_rda, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
        int z, z2, id, mr;
        std::array<int, 3> ea;
        std::array<int, 3> cyc;

        for (z = 0; z < 3; z++) {
            z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
            for (id = 0; id < 8; id++) {
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        //if (ea[1] == M_rda && z == 0) continue; //An word and long only

                        op = (5 << 12) | (id << 9) | (z << 6) | ea[0];
                        cyc = ea[1] == M_rda ? std::array<int, 3>{8, 1, 0} : (ea[1] == M_rdd ? (z2 == 4 ? std::array<int, 3>{8, 1, 0} : std::array<int, 3>{4, 1, 0}) : (z2 == 4 ? std::array<int, 3>{12, 1, 2} : std::array<int, 3>{8, 1, 1}));

                        if (iTab[op].op == -1) {
                            iTab[op] = mkSD(op, "ADDQ", z2, M_imm, id == 0 ? 8 : id, ea[1], ea[2], cyc, false, ea[1] != M_rdd && ea[1] != M_rda);
                            //iTab[op].f = [this](IPar& p) { return this->I_ADDQ(p); };								
                            if (ea[1] != M_rda) {
                                iTab[op].f = [this](IPar& p) { return this->I_ADDQ(p); };
                            } else {
                                iTab[op].f = [this](IPar& p) { return this->I_ADDQA(p); };
                            }
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS ADDQ " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
    }
    //ADDX
    {
        int z, z2, rm, Rx, Ry;
// ==== chunk m68k_core_11 ====
for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (rm = 0; rm < 2; rm++) {
                    for (Rx = 0; Rx < 8; Rx++) {
                        for (Ry = 0; Ry < 8; Ry++) {
                            op = (13 << 12) | (Rx << 9) | (1 << 8) | (z << 6) | (rm << 3) | Ry;

                            if (this->iTab[op].op == -1) {
                                if (rm == 0)
                                    this->iTab[op] = this->mkSD(op, "ADDX", z2, M_rdd, Ry, M_rdd, Rx, z2 == 4 ? std::array<int, 3>{8, 1, 0} : std::array<int, 3>{4, 1, 0}, false, false);
                                else
                                    this->iTab[op] = this->mkSD(op, "ADDX", z2, M_ripr, Ry, M_ripr, Rx, z2 == 4 ? std::array<int, 3>{30, 5, 2} : std::array<int, 3>{18, 1, 0}, false, false);

                                this->iTab[op].f = [this](IPar& p) { return this->I_ADDX(p); };
                                cnt++;
                            } else {
                                BUG.say("OP EXISTS ADDX " + std::to_string(op) + " " + this->iTab[op].mn + " " + std::to_string(this->iTab[op].p.s.r) + " " + std::to_string(this->iTab[op].p.d.r));
                                return false;
                            }
                        }
                    }
                }
            }
        }
        //AND
        {
            int z, z2, dir, en, Dn, mr, ea;
            std::array<int, 3> cyc;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (dir = 0; dir < 2; dir++) {
                    std::vector<int> en;
                    if (dir == 0) en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
                    else en = {M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};

                    for (Dn = 0; Dn < 8; Dn++) {
                        for (mr = 0; mr < 64; mr++) {
                            auto ea = this->mkEA(mr, en, 0);
                            if (ea[0] != -1) {
                                op = (12 << 12) | (Dn << 9) | (dir << 8) | (z << 6) | ea[0];

                                if (dir == 0) {
                                    if (z2 == 4) {
                                        if (ea[1] == M_rdd || ea[1] == M_imm) cyc = {8, 1, 0};
                                        else cyc = {6, 1, 0};
                                    } else {
                                        cyc = {4, 1, 0};
                                    }
                                } else {
                                    if (z2 == 4) cyc = {12, 1, 2};
                                    else cyc = {8, 1, 1};
                                }

                                if (this->iTab[op].op == -1) {
                                    if (dir == 0)
                                        this->iTab[op] = this->mkSD(op, "AND", z2, ea[1], ea[2], M_rdd, Dn, cyc, true, false);
                                    else
                                        this->iTab[op] = this->mkSD(op, "AND", z2, M_rdd, Dn, ea[1], ea[2], cyc, false, true);

                                    this->iTab[op].f = [this](IPar& p) { return this->I_AND(p); };
                                    cnt++;
                                } else {
                                    BUG.say("OP EXISTS AND " + std::to_string(op));
                                    return false;
                                }
                            }
                        }
                    }
                }
            }
        }
        //ANDI	
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, mr, ea;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (mr = 0; mr < 64; mr++) {
                    auto ea = this->mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (2 << 8) | (z << 6) | ea[0];

                        if (this->iTab[op].op == -1) {
                            this->iTab[op] = this->mkSD(op, "ANDI", z2, M_imm, -1, ea[1], ea[2], ea[1] == M_rdd ? (z2 == 4 ? std::array<int, 3>{16, 3, 0} : std::array<int, 3>{8, 2, 0}) : (z2 == 4 ? std::array<int, 3>{20, 3, 2} : std::array<int, 3>{12, 2, 1}), false, ea[1] != M_rdd);
                            this->iTab[op].f = [this](IPar& p) { return this->I_ANDI(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS ANDI " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //ANDI_CCR	
        {
            op = 0x23C;

            if (this->iTab[op].op == -1) {
                this->iTab[op] = this->mkS(op, "ANDI_CCR", 1, M_imm, -1, std::array<int, 3>{20, 3, 0}, false);
                this->iTab[op].f = [this](IPar& p) { return this->I_ANDI_CCR(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS ANDI " + std::to_string(op));
                return false;
            }
        }
        //ANDI_SR	
        {
            op = 0x27C;

            if (this->iTab[op].op == -1) {
                this->iTab[op] = this->mkS(op, "ANDI_SR", 2, M_imm, -1, std::array<int, 3>{20, 3, 0}, false);
                this->iTab[op].pr = true;
                this->iTab[op].f = [this](IPar& p) { return this->I_ANDI_SR(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS ANDI " + std::to_string(op));
                return false;
            }
        }
        //ASL,ASR	
        {
            std::vector<int> en = {M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, dr, ir, cr, Dy, mr, ea;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);

                for (dr = 0; dr < 2; dr++) {
                    for (ir = 0; ir < 2; ir++) {
                        for (cr = 0; cr < 8; cr++) {
                            for (Dy = 0; Dy < 8; Dy++) {
                                op = (14 << 12) | (cr << 9) | (dr << 8) | (z << 6) | (ir << 5) | Dy;

                                if (this->iTab[op].op == -1) {
                                    if (ir == 0)
                                        this->iTab[op] = this->mkSD(op, dr == 0 ? "ASR_RI" : "ASL_RI", z2, M_imm, cr == 0 ? 8 : cr, M_rdd, Dy, z2 == 4 ? std::array<int, 3>{8, 1, 0} : std::array<int, 3>{6, 1, 0}, false, false);
                                    else
                                        this->iTab[op] = this->mkSD(op, dr == 0 ? "ASR_RD" : "ASL_RD", z2, M_rdd, cr, M_rdd, Dy, z2 == 4 ? std::array<int, 3>{8, 1, 0} : std::array<int, 3>{6, 1, 0}, false, false);

                                    if (dr == 0)
                                        this->iTab[op].f = [this](IPar& p) { return this->I_ASR(p); };
                                    else
                                        this->iTab[op].f = [this](IPar& p) { return this->I_ASL(p); };
                                    cnt++;
                                } else {
                                    BUG.say("OP EXISTS ASx " + std::to_string(op));
                                    return false;
                                }
                            }
                        }
                    }
                }
            }
            for (dr = 0; dr < 2; dr++) {
                for (mr = 0; mr < 64; mr++) {
                    auto ea = this->mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (112 << 9) | (dr << 8) | (3 << 6) | ea[0];

                        if (this->iTab[op].op == -1) {
                            this->iTab[op] = this->mkSD(op, dr == 0 ? "ASR_M" : "ASL_M", 2, M_imm, 1, ea[1], ea[2], std::array<int, 3>{8, 1, 1}, false, true);
                            if (dr == 0)
                                this->iTab[op].f = [this](IPar& p) { return this->I_ASR(p); };
                            else
                                this->iTab[op].f = [this](IPar& p) { return this->I_ASL(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS ASx " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //Bcc	
        {
            int cc, dp;

            for (cc = 2; cc < 16; cc++) {
                for (dp = 0; dp < 255; dp++) /* 0xff = long, 68020 only */
                {
                    op = (6 << 12) | (cc << 8) | dp;

                    if (this->iTab[op].op == -1) {
                        this->iTab[op] = this->mkC(op, std::string("B") + ccNames[cc], dp == 0 ? 1 : 2, cc, dp, -1, std::array<int, 3>{10, 2, 0}, dp == 0 ? std::array<int, 3>{12, 1, 0} : std::array<int, 3>{8, 1, 0});
                        this->iTab[op].f = [this](IPar& p) { return this->I_Bcc(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS B" + std::string(ccNames[cc]) + " " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //BCHG
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int Dn, mr, ea;

            for (Dn = 0; Dn < 8; Dn++) {
                for (mr = 0; mr < 64; mr++) {
                    auto ea = this->mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (Dn << 9) | (5 << 6) | ea[0];

                        if (this->iTab[op].op == -1) {
                            this->iTab[op] = this->mkSD(op, "BCHG1", 4, M_rdd, Dn, ea[1], ea[2], std::array<int, 3>{8, 1, 0}, false, false);
                            this->iTab[op].f = [this](IPar& p) { return this->I_BCHG(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS BCHG1 " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
            for (mr = 0; mr < 64; mr++) {
                auto ea = this->mkEA(mr, en, 0);
                if (ea[0] != -1) {
                    op = (33 << 6) | ea[0];

                    if (this->iTab[op].op == -1) {
                        this->iTab[op] = this->mkSD(op, "BCHG2", 1, M_imm, -1, ea[1], ea[2], std::array<int, 3>{8, 1, 1}, false, true);
                        this->iTab[op].f = [this](IPar& p) { return this->I_BCHG(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS BCHG2 " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //BCLR
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int Dn, mr, ea;

            for (Dn = 0; Dn < 8; Dn++) {
                for (mr = 0; mr < 64; mr++) {
                    auto ea = this->mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (Dn << 9) | (6 << 6) | ea[0];

                        if (this->iTab[op].op == -1) {
                            this->iTab[op] = this->mkSD(op, "BCLR1", 4, M_rdd, Dn, ea[1], ea[2], std::array<int, 3>{10, 1, 0}, false, false);
                            this->iTab[op].f = [this](IPar& p) { return this->I_BCLR(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS BCHG1 " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
            for (mr = 0; mr < 64; mr++) {
                auto ea = this->mkEA(mr, en, 0);
                if (ea[0] != -1) {
                    op = (34 << 6) | ea[0];

                    if (this->iTab[op].op == -1) {
                        this->iTab[op] = this->mkSD(op, "BCLR2", 1, M_imm, -1, ea[1], ea[2], std::array<int, 3>{8, 1, 1}, false, true);
                        this->iTab[op].f = [this](IPar& p) { return this->I_BCLR(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS BCHG2 " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //BSET
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int Dn, mr, ea;

            for (Dn = 0; Dn < 8; Dn++) {
                for (mr = 0; mr < 64; mr++) {
                    auto ea = this->mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (Dn << 9) | (7 << 6) | ea[0];

                        if (this->iTab[op].op == -1) {
                            this->iTab[op] = this->mkSD(op, "BSET1", 4, M_rdd, Dn, ea[1], ea[2], std::array<int, 3>{8, 1, 0}, false, false);
                            this->iTab[op].f = [this](IPar& p) { return this->I_BSET(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS BSET1 " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
            for (mr = 0; mr < 64; mr++) {
                auto ea = this->mkEA(mr, en, 0);
                if (ea[0] != -1) {
                    op = (35 << 6) | ea[0];

                    if (this->iTab[op].op == -1) {
                        this->iTab[op] = this->mkSD(op, "BSET2", 1, M_imm, -1, ea[1], ea[2], std::array<int, 3>{8, 1, 1}, false, true);
                        this->iTab[op].f = [this](IPar& p) { return this->I_BSET(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS BSET2 " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //BTST
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
            int Dn, mr, ea;

            for (Dn = 0; Dn < 8; Dn++) {
                for (mr = 0; mr < 64; mr++) {
                    auto ea = this->mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (Dn << 9) | (4 << 6) | ea[0];
// ==== chunk m68k_core_12 ====
            if (this->iTab[op].op == -1) {
                            this->iTab[op] = this->mkSD(op, "BTST1", 4, M_rdd, Dn, ea[1], ea[2], {6, 1, 0}, false, false);
                            this->iTab[op].f = [this](IPar& p) { return this->I_BTST(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS BTST1 " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
            en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl};
            for (mr = 0; mr < 64; mr++) {
                auto ea = this->mkEA(mr, en, 0);
                if (ea[0] != -1) {
                    op = (32 << 6) | ea[0];

                    if (this->iTab[op].op == -1) {
                        this->iTab[op] = this->mkSD(op, "BTST2", 1, M_imm, -1, ea[1], ea[2], {4, 1, 0}, false, true);
                        this->iTab[op].f = [this](IPar& p) { return this->I_BTST(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS BTST2 " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //BRA	
        {
            int dp;

            for (dp = 0; dp < 255; dp++) /* 0xff = 68020 only */
            {
                op = (96 << 8) | dp;

                if (this->iTab[op].op == -1) {
                    this->iTab[op] = this->mkC(op, "BRA", dp == 0 ? 1 : 2, 0, dp, -1, {10, 2, 0}, {0, 0, 0});
                    this->iTab[op].f = [this](IPar& p) { return this->I_BRA(p); };
                    cnt++;
                } else {
                    BUG.say("OP EXISTS BRA " + std::to_string(op));
                    return false;
                }
            }
        }
        //BSR	
        {
            int dp;

            for (dp = 0; dp < 255; dp++) /* 0xff = 68020 only */
            {
                op = (97 << 8) | dp;

                if (this->iTab[op].op == -1) {
                    this->iTab[op] = this->mkC(op, "BSR", dp == 0 ? 1 : 2, 1, dp, -1, {18, 2, 2}, {0, 0, 0});
                    this->iTab[op].f = [this](IPar& p) { return this->I_BSR(p); };
                    cnt++;
                } else {
                    BUG.say("OP EXISTS BSR " + std::to_string(op));
                    return false;
                }
            }
        }
        //CHK	
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
            int z2 = 2,
                z3 = 3,
                Dn, mr;
            std::array<int, 3> ea;

            for (Dn = 0; Dn < 8; Dn++) {
                for (mr = 0; mr < 64; mr++) {
                    ea = this->mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (4 << 12) | (Dn << 9) | (z3 << 7) | ea[0];

                        if (this->iTab[op].op == -1) {
                            this->iTab[op] = this->mkSD(op, "CHK", z2, ea[1], ea[2], M_rdd, Dn, {10, 1, 0}, true, false);
                            this->iTab[op].f = [this](IPar& p) { return this->I_CHK(p); };
                            this->iTab[op].p.cycTaken = this->iTab[op].p.s.c;
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS CHK " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //CLR	
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, mr;
            std::array<int, 3> ea;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (mr = 0; mr < 64; mr++) {
                    ea = this->mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (66 << 8) | (z << 6) | ea[0];

                        if (this->iTab[op].op == -1) {
                            this->iTab[op] = this->mkD(op, "CLR", z2, ea[1], ea[2], ea[1] == M_rdd ? (z2 == 4 ? std::array<int, 3>{6, 1, 0} : std::array<int, 3>{4, 1, 0}) : (z2 == 4 ? std::array<int, 3>{12, 1, 2} : std::array<int, 3>{8, 1, 1}), ea[1] != M_rdd);
                            this->iTab[op].f = [this](IPar& p) { return this->I_CLR(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS CLR " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //CMP	
        {
            std::vector<int> en = {M_rdd, M_rda, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
            int z, z2, Dn, mr;
            std::array<int, 3> ea;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (Dn = 0; Dn < 8; Dn++) {
                    for (mr = 0; mr < 64; mr++) {
                        ea = this->mkEA(mr, en, 0);
                        if (ea[0] != -1) {
                            //if (ea[1] == M_rda && z == 0) continue; //An word and long only

                            op = (11 << 12) | (Dn << 9) | (z << 6) | ea[0];

                            if (this->iTab[op].op == -1) {
                                this->iTab[op] = this->mkSD(op, "CMP", z2, ea[1], ea[2], M_rdd, Dn, z2 == 4 ? std::array<int, 3>{6, 1, 0} : std::array<int, 3>{4, 1, 0}, true, false);
                                this->iTab[op].f = [this](IPar& p) { return this->I_CMP(p); };
                                cnt++;
                            } else {
                                BUG.say("OP EXISTS CMP " + std::to_string(op));
                                return false;
                            }
                        }
                    }
                }
            }
        }
        //CMPA	
        {
            std::vector<int> en = {M_rdd, M_rda, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
            int z, z2, z3, An, mr;
            std::array<int, 3> ea;

            for (z = 1; z < 3; z++) {
                z2 = z == 1 ? 2 : 4;
                z3 = z == 1 ? 3 : 7;
                for (An = 0; An < 8; An++) {
                    for (mr = 0; mr < 64; mr++) {
                        ea = this->mkEA(mr, en, 0);
                        if (ea[0] != -1) {
                            op = (11 << 12) | (An << 9) | (z3 << 6) | ea[0];

                            if (this->iTab[op].op == -1) {
                                this->iTab[op] = this->mkSD(op, "CMPA", z2, ea[1], ea[2], M_rda, An, {6, 1, 0}, true, false);
                                this->iTab[op].f = [this](IPar& p) { return this->I_CMPA(p); };
                                cnt++;
                            } else {
                                BUG.say("OP EXISTS CMPA " + std::to_string(op));
                                return false;
                            }
                        }
                    }
                }
            }
        }
        //CMPI	
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, mr;
            std::array<int, 3> ea;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (mr = 0; mr < 64; mr++) {
                    ea = this->mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (12 << 8) | (z << 6) | ea[0];

                        if (this->iTab[op].op == -1) {
                            this->iTab[op] = this->mkSD(op, "CMPI", z2, M_imm, -1, ea[1], ea[2], ea[1] == M_rdd ? (z2 == 4 ? std::array<int, 3>{14, 3, 0} : std::array<int, 3>{8, 2, 0}) : (z2 == 4 ? std::array<int, 3>{12, 3, 0} : std::array<int, 3>{8, 2, 0}), false, ea[1] != M_rdd);
                            this->iTab[op].f = [this](IPar& p) { return this->I_CMPI(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS CMPI " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //CMPM
        {
            int z, z2, Ax, Ay;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (Ax = 0; Ax < 8; Ax++) {
                    for (Ay = 0; Ay < 8; Ay++) {
                        op = (11 << 12) | (Ax << 9) | (1 << 8) | (z << 6) | (1 << 3) | Ay;

                        if (this->iTab[op].op == -1) {
                            this->iTab[op] = this->mkSD(op, "CMPM", z2, M_ripo, Ay, M_ripo, Ax, z2 == 4 ? std::array<int, 3>{20, 5, 0} : std::array<int, 3>{12, 3, 0}, false, false);
                            this->iTab[op].f = [this](IPar& p) { return this->I_CMPM(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS CMPM " + std::to_string(op) + " " + this->iTab[op].mn + " " + std::to_string(this->iTab[op].p.s.r) + " " + std::to_string(this->iTab[op].p.d.r));
                            return false;
                        }
                    }
                }
            }
        }
        //DBcc
        {
            int cc, dr;

            for (cc = 0; cc < 16; cc++) {
                for (dr = 0; dr < 8; dr++) {
                    op = (5 << 12) | (cc << 8) | (25 << 3) | dr;

                    if (this->iTab[op].op == -1) {
                        this->iTab[op] = this->mkDBcc(op, std::string("DB") + ccNames[cc], 2, cc, -1, dr, {12, 2, 0}, {10, 2, 0}, {14, 3, 0});
                        this->iTab[op].f = [this](IPar& p) { return this->I_DBcc(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS DBcc " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //DIVS	
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
            int Dn, mr;
            std::array<int, 3> ea;

            for (Dn = 0; Dn < 8; Dn++) {
                for (mr = 0; mr < 64; mr++) {
                    ea = this->mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (8 << 12) | (Dn << 9) | (7 << 6) | ea[0];

                        if (this->iTab[op].op == -1) {
                            this->iTab[op] = this->mkSD(op, "DIVS", 2, ea[1], ea[2], M_rdd, Dn, {158, 1, 0}, true, false);
                            this->iTab[op].f = [this](IPar& p) { return this->I_DIVS(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS DIVS " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //DIVU	
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
            int Dn, mr;
            std::array<int, 3> ea;

            for (Dn = 0; Dn < 8; Dn++) {
                for (mr = 0; mr < 64; mr++) {
                    ea = this->mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (8 << 12) | (Dn << 9) | (3 << 6) | ea[0];

                        if (this->iTab[op].op == -1) {
                            this->iTab[op] = this->mkSD(op, "DIVU", 2, ea[1], ea[2], M_rdd, Dn, {140, 1, 0}, true, false);
                            this->iTab[op].f = [this](IPar& p) { return this->I_DIVU(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS DIVU " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //EOR
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, z3, Dn, mr;
            std::array<int, 3> ea;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                z3 = z == 0 ? 4 : (z == 1 ? 5 : 6);
                for (Dn = 0; Dn < 8; Dn++) {
                    for (mr = 0; mr < 64; mr++) {
                        ea = this->mkEA(mr, en, 0);
                        if (ea[0] != -1) {
                            op = (11 << 12) | (Dn << 9) | (z3 << 6) | ea[0];

                            if (this->iTab[op].op == -1) {
                                this->iTab[op] = this->mkSD(op, "EOR", z2, M_rdd, Dn, ea[1], ea[2], ea[1] == M_rdd ? (z2 == 4 ? std::array<int, 3>{8, 1, 0} : std::array<int, 3>{4, 1, 0}) : (z2 == 4 ? std::array<int, 3>{12, 1, 2} : std::array<int, 3>{8, 1, 1}), false, true);
                                this->iTab[op].f = [this](IPar& p) { return this->I_EOR(p); };
                                cnt++;
                            } else {
                                BUG.say("OP EXISTS EOR " + std::to_string(op));
                                return false;
                            }
                        }
                    }
                }
            }
        }
        //EORI	
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, mr;
            std::array<int, 3> ea;
// ==== chunk m68k_core_13 ====
            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (mr = 0; mr < 64; mr++) {
                    auto ea = mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (10 << 8) | (z << 6) | ea[0];

                        if (this->iTab[op].op == -1) {
                            this->iTab[op] = mkSD(op, "EORI", z2, M_imm, -1, ea[1], ea[2], ea[1] == M_rdd ? (z2 == 4 ? std::array<int, 3>{16, 3, 0} : std::array<int, 3>{8, 2, 0}) : (z2 == 4 ? std::array<int, 3>{20, 3, 2} : std::array<int, 3>{12, 2, 1}), false, ea[1] != M_rdd);
                            this->iTab[op].f = [this](IPar& p) { return this->I_EORI(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS EORI " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //EORI_CCR	
        {
            op = 0xA3C;

            if (this->iTab[op].op == -1) {
                this->iTab[op] = mkS(op, "EORI_CCR", 1, M_imm, -1, std::array<int, 3>{20, 3, 0}, false);
                this->iTab[op].f = [this](IPar& p) { return this->I_EORI_CCR(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS EORI " + std::to_string(op));
                return false;
            }
        }
        //EORI_SR	
        {
            op = 0xA7C;

            if (this->iTab[op].op == -1) {
                this->iTab[op] = mkS(op, "EORI_SR", 2, M_imm, -1, std::array<int, 3>{20, 3, 0}, false);
                this->iTab[op].pr = true;
                this->iTab[op].f = [this](IPar& p) { return this->I_EORI_SR(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS EORI " + std::to_string(op));
                return false;
            }
        }
        //EXG
        {
            int m, opm, Rx, Ry;

            for (m = 0; m < 3; m++) {
                opm = m == 0 ? 8 : (m == 1 ? 9 : 17);
                for (Rx = 0; Rx < 8; Rx++) {
                    for (Ry = 0; Ry < 8; Ry++) {
                        op = (12 << 12) | (Rx << 9) | (1 << 8) | (opm << 3) | Ry;

                        if (this->iTab[op].op == -1) {
                            if (m == 0)
                                this->iTab[op] = mkSD(op, "EXG", 4, M_rdd, Rx, M_rdd, Ry, std::array<int, 3>{6, 1, 0}, false, false);
                            else if (m == 1)
                                this->iTab[op] = mkSD(op, "EXG", 4, M_rda, Rx, M_rda, Ry, std::array<int, 3>{6, 1, 0}, false, false);
                            else
                                this->iTab[op] = mkSD(op, "EXG", 4, M_rdd, Rx, M_rda, Ry, std::array<int, 3>{6, 1, 0}, false, false);

                            this->iTab[op].f = [this](IPar& p) { return this->I_EXG(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS EXG " + std::to_string(op) + " " + this->iTab[op].mn + " " + std::to_string(this->iTab[op].p.s.r) + " " + std::to_string(this->iTab[op].p.d.r));
                            return false;
                        }
                    }
                }
            }
        }
        //EXT
        {
            int z, z2, opm, Dn;

            for (z = 1; z < 3; z++) {
                z2 = z == 1 ? 2 : 4;
                opm = z == 1 ? 2 : 3;
                for (Dn = 0; Dn < 8; Dn++) {
                    op = (36 << 9) | (opm << 6) | Dn;

                    if (this->iTab[op].op == -1) {
                        this->iTab[op] = mkD(op, "EXT", z2, M_rdd, Dn, std::array<int, 3>{4, 1, 0}, false);
                        this->iTab[op].f = [this](IPar& p) { return this->I_EXT(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS EXT " + std::to_string(op) + " " + this->iTab[op].mn + " " + std::to_string(this->iTab[op].p.s.r) + " " + std::to_string(this->iTab[op].p.d.r));
                        return false;
                    }
                }
            }
        }
        //ILLEGAL	
        {
            op = 0x4AFC;

            if (this->iTab[op].op == -1) {
                this->iTab[op] = mkN(op, "ILLEGAL", std::array<int, 3>{0, 0, 0});
                this->iTab[op].f = [this](IPar& p) { return this->I_ILLEGAL(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS ILLEGAL " + std::to_string(op));
                return false;
            }
        }
        //JMP	
        {
            std::vector<int> en = {M_ria, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl};
            int mr; std::array<int, 3> ea; std::array<int, 3> cyc;

            for (mr = 0; mr < 64; mr++) {
                ea = mkEA(mr, en, 0);
                if (ea[0] != -1) {
                    op = (315 << 6) | ea[0];

                    if (this->iTab[op].op == -1) {
                        switch (ea[1]) {
                            case M_ria: cyc = std::array<int, 3>{8, 2, 0}; break;
                            case M_rid: cyc = std::array<int, 3>{10, 2, 0}; break;
                            case M_rii: cyc = std::array<int, 3>{14, 3, 0}; break;
                            case M_pcid: cyc = std::array<int, 3>{10, 2, 0}; break;
                            case M_pcii: cyc = std::array<int, 3>{14, 3, 0}; break;
                            case M_absw: cyc = std::array<int, 3>{10, 2, 0}; break;
                            case M_absl: cyc = std::array<int, 3>{12, 3, 0}; break;
                        }
                        this->iTab[op] = mkD(op, "JMP", 0, ea[1], ea[2], cyc, false);
                        this->iTab[op].f = [this](IPar& p) { return this->I_JMP(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS JMP " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //JSR	
        {
            std::vector<int> en = {M_ria, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl};
            int mr; std::array<int, 3> ea; std::array<int, 3> cyc;

            for (mr = 0; mr < 64; mr++) {
                ea = mkEA(mr, en, 0);
                if (ea[0] != -1) {
                    op = (314 << 6) | ea[0];

                    if (this->iTab[op].op == -1) {
                        switch (ea[1]) {
                            case M_ria: cyc = std::array<int, 3>{16, 2, 2}; break;
                            case M_rid: cyc = std::array<int, 3>{18, 2, 2}; break;
                            case M_rii: cyc = std::array<int, 3>{22, 2, 2}; break;
                            case M_pcid: cyc = std::array<int, 3>{18, 2, 2}; break;
                            case M_pcii: cyc = std::array<int, 3>{22, 2, 2}; break;
                            case M_absw: cyc = std::array<int, 3>{18, 2, 2}; break;
                            case M_absl: cyc = std::array<int, 3>{20, 3, 2}; break;
                        }
                        this->iTab[op] = mkD(op, "JSR", 0, ea[1], ea[2], cyc, false);
                        this->iTab[op].f = [this](IPar& p) { return this->I_JSR(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS JSR " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //LEA	
        {
            std::vector<int> en = {M_ria, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl};
            int An, mr; std::array<int, 3> ea; std::array<int, 3> cyc;

            for (An = 0; An < 8; An++) {
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (4 << 12) | (An << 9) | (7 << 6) | ea[0];

                        if (this->iTab[op].op == -1) {
                            switch (ea[1]) {
                                case M_ria: cyc = std::array<int, 3>{4, 1, 0}; break;
                                case M_rid: cyc = std::array<int, 3>{8, 2, 0}; break;
                                case M_rii: cyc = std::array<int, 3>{12, 2, 0}; break;
                                case M_pcid: cyc = std::array<int, 3>{8, 2, 0}; break;
                                case M_pcii: cyc = std::array<int, 3>{12, 2, 0}; break;
                                case M_absw: cyc = std::array<int, 3>{8, 2, 0}; break;
                                case M_absl: cyc = std::array<int, 3>{12, 3, 0}; break;
                            }
                            this->iTab[op] = mkSD(op, "LEA", 4, ea[1], ea[2], M_rda, An, cyc, false, false);
                            this->iTab[op].f = [this](IPar& p) { return this->I_LEA(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS LEA " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //LINK		
        {
            int An;

            for (An = 0; An < 8; An++) {
                op = (2506 << 3) | An;

                if (this->iTab[op].op == -1) {
                    this->iTab[op] = mkSD(op, "LINK", 2, M_rda, An, M_imm, -1, std::array<int, 3>{16, 2, 2}, false, false);
                    this->iTab[op].f = [this](IPar& p) { return this->I_LINK(p); };
                    cnt++;
                } else {
                    BUG.say("OP EXISTS LINK " + std::to_string(op));
                    return false;
                }
            }
        }
        //LSL,LSR
        {
            std::vector<int> en = {M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, dr, ir, cr, Dy, mr; std::array<int, 3> ea;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);

                for (dr = 0; dr < 2; dr++) {
                    for (ir = 0; ir < 2; ir++) {
                        for (cr = 0; cr < 8; cr++) {
                            for (Dy = 0; Dy < 8; Dy++) {
                                op = (14 << 12) | (cr << 9) | (dr << 8) | (z << 6) | (ir << 5) | (1 << 3) | Dy;

                                if (this->iTab[op].op == -1) {
                                    if (ir == 0)
                                        this->iTab[op] = mkSD(op, dr == 0 ? "LSR_RI" : "LSL_RI", z2, M_imm, cr == 0 ? 8 : cr, M_rdd, Dy, z2 == 4 ? std::array<int, 3>{8, 1, 0} : std::array<int, 3>{6, 1, 0}, false, false);
                                    else
                                        this->iTab[op] = mkSD(op, dr == 0 ? "LSR_RD" : "LSL_RD", z2, M_rdd, cr, M_rdd, Dy, z2 == 4 ? std::array<int, 3>{8, 1, 0} : std::array<int, 3>{6, 1, 0}, false, false);

                                    if (dr == 0)
                                        this->iTab[op].f = [this](IPar& p) { return this->I_LSR(p); };
                                    else
                                        this->iTab[op].f = [this](IPar& p) { return this->I_LSL(p); };
                                    cnt++;
                                } else {
                                    BUG.say("OP EXISTS LSx " + std::to_string(op));
                                    return false;
                                }
                            }
                        }
                    }
                }
            }
            for (dr = 0; dr < 2; dr++) {
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (113 << 9) | (dr << 8) | (3 << 6) | ea[0];

                        if (this->iTab[op].op == -1) {
                            this->iTab[op] = mkSD(op, dr == 0 ? "LSR_M" : "LSL_M", 2, M_imm, 1, ea[1], ea[2], std::array<int, 3>{8, 1, 1}, false, true);
                            if (dr == 0)
                                this->iTab[op].f = [this](IPar& p) { return this->I_LSR(p); };
                            else
                                this->iTab[op].f = [this](IPar& p) { return this->I_LSL(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS LSx " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //MOVE	
        {
            std::vector<std::vector<std::array<int, 3>>> tab2 = {
				{std::array<int, 3>{4, 1, 0}, {}, std::array<int, 3>{8, 1, 1}, std::array<int, 3>{8, 1, 1}, std::array<int, 3>{8, 1, 1}, std::array<int, 3>{12, 2, 1}, std::array<int, 3>{14, 2, 1}, {}, {}, std::array<int, 3>{12, 2, 1}, std::array<int, 3>{16, 3, 1}, {}},
				{std::array<int, 3>{4, 1, 0}, {}, std::array<int, 3>{8, 1, 1}, std::array<int, 3>{8, 1, 1}, std::array<int, 3>{8, 1, 1}, std::array<int, 3>{12, 2, 1}, std::array<int, 3>{14, 2, 1}, {}, {}, std::array<int, 3>{12, 2, 1}, std::array<int, 3>{16, 3, 1}, {}},
				{std::array<int, 3>{8, 2, 0}, {}, std::array<int, 3>{12, 2, 1}, std::array<int, 3>{12, 2, 1}, std::array<int, 3>{12, 2, 1}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{18, 3, 1}, {}, {}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{20, 4, 1}, {}},
				{std::array<int, 3>{8, 2, 0}, {}, std::array<int, 3>{12, 2, 1}, std::array<int, 3>{12, 2, 1}, std::array<int, 3>{12, 2, 1}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{18, 3, 1}, {}, {}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{20, 4, 1}, {}},
				{std::array<int, 3>{10, 2, 0}, {}, std::array<int, 3>{14, 2, 1}, std::array<int, 3>{14, 2, 1}, std::array<int, 3>{14, 2, 1}, std::array<int, 3>{18, 3, 1}, std::array<int, 3>{20, 4, 1}, {}, {}, std::array<int, 3>{18, 3, 1}, std::array<int, 3>{22, 4, 1}, {}},
				{std::array<int, 3>{12, 3, 0}, {}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{20, 4, 1}, std::array<int, 3>{22, 4, 1}, {}, {}, std::array<int, 3>{20, 4, 1}, std::array<int, 3>{24, 5, 1}, {}},
				{std::array<int, 3>{14, 3, 0}, {}, std::array<int, 3>{18, 3, 1}, std::array<int, 3>{18, 3, 1}, std::array<int, 3>{18, 3, 1}, std::array<int, 3>{22, 4, 1}, std::array<int, 3>{24, 4, 1}, {}, {}, std::array<int, 3>{22, 4, 1}, std::array<int, 3>{26, 5, 1}, {}},
				{std::array<int, 3>{12, 3, 0}, {}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{20, 4, 1}, std::array<int, 3>{22, 4, 1}, {}, {}, std::array<int, 3>{20, 4, 1}, std::array<int, 3>{24, 5, 1}, {}},
				{std::array<int, 3>{14, 3, 0}, {}, std::array<int, 3>{18, 3, 1}, std::array<int, 3>{18, 3, 1}, std::array<int, 3>{18, 3, 1}, std::array<int, 3>{22, 4, 1}, std::array<int, 3>{24, 4, 1}, {}, {}, std::array<int, 3>{22, 4, 1}, std::array<int, 3>{26, 5, 1}, {}},
				{std::array<int, 3>{12, 3, 0}, {}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{20, 4, 1}, std::array<int, 3>{22, 4, 1}, {}, {}, std::array<int, 3>{20, 4, 1}, std::array<int, 3>{24, 5, 1}, {}},
				{std::array<int, 3>{16, 4, 0}, {}, std::array<int, 3>{20, 4, 1}, std::array<int, 3>{20, 4, 1}, std::array<int, 3>{20, 4, 1}, std::array<int, 3>{24, 5, 1}, std::array<int, 3>{26, 5, 1}, {}, {}, std::array<int, 3>{24, 5, 1}, std::array<int, 3>{28, 6, 1}, {}},
				{std::array<int, 3>{8, 2, 0}, {}, std::array<int, 3>{12, 2, 1}, std::array<int, 3>{12, 2, 1}, std::array<int, 3>{12, 2, 1}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{18, 3, 1}, {}, {}, std::array<int, 3>{16, 3, 1}, std::array<int, 3>{20, 4, 1}, {}}
			};
            std::vector<std::vector<std::array<int, 3>>> tab4 = {
				{std::array<int, 3>{4, 1, 0}, {}, std::array<int, 3>{12, 1, 2}, std::array<int, 3>{12, 1, 2}, std::array<int, 3>{12, 1, 2}, std::array<int, 3>{16, 2, 2}, std::array<int, 3>{18, 2, 2}, {}, {}, std::array<int, 3>{16, 2, 2}, std::array<int, 3>{20, 3, 2}, {}},
				{std::array<int, 3>{4, 1, 0}, {}, std::array<int, 3>{12, 1, 2}, std::array<int, 3>{12, 1, 2}, std::array<int, 3>{12, 1, 2}, std::array<int, 3>{16, 2, 2}, std::array<int, 3>{18, 2, 2}, {}, {}, std::array<int, 3>{16, 2, 2}, std::array<int, 3>{20, 3, 2}, {}},
				{std::array<int, 3>{12, 3, 0}, {}, std::array<int, 3>{20, 3, 2}, std::array<int, 3>{20, 3, 2}, std::array<int, 3>{20, 3, 2}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{26, 4, 2}, {}, {}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{28, 5, 2}, {}},
				{std::array<int, 3>{12, 3, 0}, {}, std::array<int, 3>{20, 3, 2}, std::array<int, 3>{20, 3, 2}, std::array<int, 3>{20, 3, 2}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{26, 4, 2}, {}, {}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{28, 5, 2}, {}},
				{std::array<int, 3>{14, 3, 0}, {}, std::array<int, 3>{22, 3, 2}, std::array<int, 3>{22, 3, 2}, std::array<int, 3>{22, 3, 2}, std::array<int, 3>{26, 4, 2}, std::array<int, 3>{28, 4, 2}, {}, {}, std::array<int, 3>{26, 4, 2}, std::array<int, 3>{30, 5, 2}, {}},
				{std::array<int, 3>{16, 4, 0}, {}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{28, 5, 2}, std::array<int, 3>{30, 5, 2}, {}, {}, std::array<int, 3>{28, 5, 2}, std::array<int, 3>{32, 6, 2}, {}},
				{std::array<int, 3>{18, 4, 0}, {}, std::array<int, 3>{26, 4, 2}, std::array<int, 3>{26, 4, 2}, std::array<int, 3>{26, 4, 2}, std::array<int, 3>{30, 5, 2}, std::array<int, 3>{32, 5, 2}, {}, {}, std::array<int, 3>{30, 5, 2}, std::array<int, 3>{34, 6, 2}, {}},
				{std::array<int, 3>{16, 4, 0}, {}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{28, 5, 2}, std::array<int, 3>{30, 5, 2}, {}, {}, std::array<int, 3>{28, 5, 2}, std::array<int, 3>{32, 5, 2}, {}},
				{std::array<int, 3>{18, 4, 0}, {}, std::array<int, 3>{26, 4, 2}, std::array<int, 3>{26, 4, 2}, std::array<int, 3>{26, 4, 2}, std::array<int, 3>{30, 5, 2}, std::array<int, 3>{32, 5, 2}, {}, {}, std::array<int, 3>{30, 5, 2}, std::array<int, 3>{34, 6, 2}, {}},
				{std::array<int, 3>{16, 4, 0}, {}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{28, 5, 2}, std::array<int, 3>{30, 5, 2}, {}, {}, std::array<int, 3>{28, 5, 2}, std::array<int, 3>{32, 6, 2}, {}},
				{std::array<int, 3>{20, 5, 0}, {}, std::array<int, 3>{28, 5, 2}, std::array<int, 3>{28, 5, 2}, std::array<int, 3>{28, 5, 2}, std::array<int, 3>{32, 6, 2}, std::array<int, 3>{34, 6, 2}, {}, {}, std::array<int, 3>{32, 6, 2}, std::array<int, 3>{36, 7, 2}, {}},
				{std::array<int, 3>{12, 3, 0}, {}, std::array<int, 3>{20, 3, 2}, std::array<int, 3>{20, 3, 2}, std::array<int, 3>{20, 3, 2}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{26, 4, 2}, {}, {}, std::array<int, 3>{24, 4, 2}, std::array<int, 3>{28, 5, 2}, {}}
			};
            std::array<int, 12> sen = {M_rdd, M_rda, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
            std::array<int, 8> den = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, z3, smr, dmr; std::array<int, 3> sea; std::array<int, 3> dea;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                z3 = z == 0 ? 1 : (z == 1 ? 3 : 2);
// ==== chunk m68k_core_14 ====
for (dmr = 0; dmr < 64; dmr++) {
                    std::vector<int> den_vec(den.begin(), den.end());
                    dea = mkEA(dmr, den_vec, 1);
                    if (dea[0] != -1) {
                        for (smr = 0; smr < 64; smr++) {
                            std::vector<int> sen_vec(sen.begin(), sen.end());
                            sea = mkEA(smr, sen_vec, 0);
                            if (sea[0] != -1) {
                                //if (sea[1] == M_rda && z == 0) //For byte size operation, address register direct is not allowed.
                                //    continue;

                                op = (z3 << 12) | (dea[0] << 6) | sea[0];

                                if (iTab[op].op == -1) {
                                    iTab[op] = mkSD(op, "MOVE", z2, sea[1], sea[2], dea[1], dea[2], z2 == 4 ? tab4[sea[1] - 1][dea[1] - 1] : tab2[sea[1] - 1][dea[1] - 1], false, false);
                                    iTab[op].f = [this](IPar& p) { return this->I_MOVE(p); };
                                    //iTab[op].p.cyc = z2 == 4 ? tab4[sea[1]-1][dea[1]-1] : tab2[sea[1]-1][dea[1]-1];
                                    //if (typeof(iTab[op].p.cyc) != 'number') console.log(op, z2, sea[1], dea[1]);
                                    cnt++;
                                } else {
                                    BUG.say("OP EXISTS MOVE op " + std::to_string(op) + ", size " + std::to_string(z2) + ", sm " + std::to_string(sea[1]) + ", sr " + std::to_string(sea[2]) + ", dm " + std::to_string(dea[1]) + ", dr " + std::to_string(dea[2]));
                                    return false;
                                }
                            }
                        }
                    }
                }
            }
        }
        //MOVEA	
        {
            int tab2[12][3] = {
				{4, 1, 0},
				{4, 1, 0},
				{8, 2, 0},
				{8, 2, 0},
				{10, 2, 0},
				{12, 3, 0},
				{14, 3, 0},
				{12, 3, 0},
				{14, 3, 0},
				{12, 3, 0},
				{16, 4, 0},
				{8, 2, 0}
			};
            int tab4[12][3] = {
				{4, 1, 0},
				{4, 1, 0},
				{12, 3, 0},
				{12, 3, 0},
				{14, 3, 0},
				{16, 4, 0},
				{18, 4, 0},
				{16, 4, 0},
				{18, 4, 0},
				{16, 4, 0},
				{20, 5, 0},
				{12, 3, 0}
			};
            int en[12] = {M_rdd, M_rda, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
            int z, z2, z3, An, mr;
            std::array<int, 3> ea;
            std::vector<int> en_vec(en, en + 12);

            for (z = 1; z < 3; z++) {
                z2 = z == 1 ? 2 : 4;
                z3 = z == 1 ? 3 : 2;

                for (An = 0; An < 8; An++) {
                    for (mr = 0; mr < 64; mr++) {
                        ea = mkEA(mr, en_vec, 0);
                        if (ea[0] != -1) {
                            op = (z3 << 12) | (An << 9) | (1 << 6) | ea[0];

                            if (iTab[op].op == -1) {
                                iTab[op] = mkSD(op, "MOVEA", z2, ea[1], ea[2], M_rda, An, z2 == 4 ? std::array<int,3>{tab4[ea[1] - 1][0], tab4[ea[1] - 1][1], tab4[ea[1] - 1][2]} : std::array<int,3>{tab2[ea[1] - 1][0], tab2[ea[1] - 1][1], tab2[ea[1] - 1][2]}, false, false);
                                iTab[op].f = [this](IPar& p) { return this->I_MOVEA(p); };
                                //iTab[op].p.cyc = z2 == 4 ? tab4[ea[1]-1] : tab2[ea[1]-1];
                                cnt++;
                            } else {
                                BUG.say("OP EXISTS MOVEA op " + std::to_string(op) + ", size " + std::to_string(z2) + ", sm " + std::to_string(ea[1]) + ", sr " + std::to_string(ea[2]) + ", dm " + std::to_string(M_rda) + ", dr " + std::to_string(An));
                                return false;
                            }
                        }
                    }
                }
            }
        }
        //MOVE_CCR2 ups, not for the 68000
        /*{
        var en = [M_rdd,M_ria,M_ripo,M_ripr,M_rid,M_rii,M_absw,M_absl];
        var mr, ea;

        for (mr = 0; mr < 64; mr++)
        {
        ea = mkEA(mr, en, 0);
        if (ea[0] != -1)
        {
        op = (267 << 6) | ea[0];  

        if (iTab[op].op === -1) {
        iTab[op] = mkD(op, "MOVE_CCR2", 2, ea[1], ea[2], std::array<int, 3>{0, 0, 0}, false);
        iTab[op].f = [this](IPar& p) { return this->I_MOVE_CCR2(p); };
        cnt++;
        } else {
        BUG.say(std::string("OP EXISTS MOVE_CCR2 ") + std::to_string(op));
        return false;
        }
        }
        }
        }*/
        //MOVE_2CCR	     
        {
            int en[11] = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
            int mr;
            std::array<int, 3> ea;
            std::vector<int> en_vec(en, en + 11);

            for (mr = 0; mr < 64; mr++) {
                ea = mkEA(mr, en_vec, 0);
                if (ea[0] != -1) {
                    op = (275 << 6) | ea[0];

                    if (iTab[op].op == -1) {
                        iTab[op] = mkS(op, "MOVE_2CCR", 2, ea[1], ea[2], std::array<int,3>{12, 1, 0}, ea[1] == M_rdd ? false : true);
                        iTab[op].f = [this](IPar& p) { return this->I_MOVE_2CCR(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS MOVE_2CCR " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //MOVE_SR2
        {
            int en[8] = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int mr;
            std::array<int, 3> ea;
            std::vector<int> en_vec(en, en + 8);

            for (mr = 0; mr < 64; mr++) {
                ea = mkEA(mr, en_vec, 0);
                if (ea[0] != -1) {
                    op = (259 << 6) | ea[0];

                    if (iTab[op].op == -1) {
                        iTab[op] = mkD(op, "MOVE_SR2", 2, ea[1], ea[2], ea[1] == M_rdd ? std::array<int,3>{6, 1, 0} : std::array<int,3>{8, 1, 1}, ea[1] != M_rdd);
                        iTab[op].f = [this](IPar& p) { return this->I_MOVE_SR2(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS MOVE_SR2 " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //MOVE_2SR	
        {
            int en[11] = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
            int mr;
            std::array<int, 3> ea;
            std::vector<int> en_vec(en, en + 11);

            for (mr = 0; mr < 64; mr++) {
                ea = mkEA(mr, en_vec, 0);
                if (ea[0] != -1) {
                    op = (283 << 6) | ea[0];

                    if (iTab[op].op == -1) {
                        iTab[op] = mkS(op, "MOVE_2SR", 2, ea[1], ea[2], std::array<int,3>{12, 1, 0}, ea[1] == M_rdd ? false : true);
                        iTab[op].pr = true;
                        iTab[op].f = [this](IPar& p) { return this->I_MOVE_2SR(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS MOVE_2SR " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //MOVE_USP
        {
            int dr, An;

            for (dr = 0; dr < 2; dr++) {
                for (An = 0; An < 8; An++) {
                    op = (1254 << 4) | (dr << 3) | An;

                    if (iTab[op].op == -1) {
                        if (dr == 0)
                            iTab[op] = mkS(op, "MOVE_A2USP", 4, M_rda, An, std::array<int,3>{4, 1, 0}, false);
                        else
                            iTab[op] = mkD(op, "MOVE_USP2A", 4, M_rda, An, std::array<int,3>{4, 1, 0}, false);

                        iTab[op].pr = true;
                        if (dr == 0)
                            iTab[op].f = [this](IPar& p) { return this->I_MOVE_A2USP(p); };
                        else
                            iTab[op].f = [this](IPar& p) { return this->I_MOVE_USP2A(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS MOVE_USP " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //MOVEM
        /*		
        instr	size	(An)		(An)+	-(An)	d(An)	   	d(An,ix)+   d(PC)      d(PC,ix)*     xxx.W      xxx.L                    
        MOVEM	                                                                                                                  
        word	   12+4n	   12+4n	  -	  16+4n       18+4n     16+4n      18+4n          16+4n      20+4n	                  
        M->R		 (3+n/0)	 (3+n/0)	  -	(4+n/0)     (4+n/0)   (4+n/0)    (4+n/0)        (4+n/0)    (5+n/0)	                  
        long	   12+8n	   12+8n	  -	  16+8n       18+8n     16+8n      18+8n          16+8n      20+8n	                  
        (3+2n/0)	(3+2n/0)	  -    (4+2n/0)   (4+2n/0)   (4+2n/0)   (4+2n/0)     (4+2n/0)   (5+2n/0)  
					                 
        MOVEM	                                                                                                                  
        word	    8+4n	   -		  8+4n	  12+4n    14+4n     -				-              12+4n      16+4n	                        
        R->M		   (2/n)	   -		 (2/n)	  (3/n)    (3/n)     -				-              (3/n)      (4/n)	                        
        long	    8+8n	   -		  8+8n	  12+8n    14+8n     -				-              12+8n      16+8n	                        
        (2/2n)	   -		(2/2n)	 (3/2n)    (3/2n)  	 -				-		         (3/2n)     (4/2n)*/
        {
            int z, z2, dr, mr;
            std::array<int, 3> ea;
            std::array<int, 3> cyc;
            std::vector<int> en_vec;

            for (z = 0; z < 2; z++) {
                z2 = z == 0 ? 2 : 4;
                for (dr = 0; dr < 2; dr++) {
                    if (dr == 0) {
                        int en_arr[6] = {M_ria, M_ripr, M_rid, M_rii, M_absw, M_absl};
                        en_vec.assign(en_arr, en_arr + 6);
                    } else {
                        int en_arr[8] = {M_ria, M_ripo, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl};
                        en_vec.assign(en_arr, en_arr + 8);
                    }

                    for (mr = 0; mr < 64; mr++) {
                        ea = mkEA(mr, en_vec, 0);
                        if (ea[0] != -1) {
                            op = (9 << 11) | (dr << 10) | (1 << 7) | (z << 6) | ea[0];

                            if (iTab[op].op == -1) {
                                if (dr == 0) {
                                    switch (ea[1]) {
                                        case M_ria: cyc = {8, 2, 0}; break;
                                        case M_ripr: cyc = {8, 2, 0}; break;
                                        case M_rid: cyc = {12, 3, 0}; break;
                                        case M_rii: cyc = {14, 3, 0}; break;
                                        case M_absw: cyc = {12, 3, 0}; break;
                                        case M_absl: cyc = {16, 4, 0}; break;
                                    }
                                    iTab[op] = mkSD(op, "MOVEM_R2M", z2, M_list, -1, ea[1], ea[2], cyc, false, false);
                                    iTab[op].f = [this](IPar& p) { return this->I_MOVEM_R2M(p); };
                                } else {
                                    switch (ea[1]) {
                                        case M_ria: cyc = {12, 3, 0}; break;
                                        case M_ripo: cyc = {12, 3, 0}; break;
                                        case M_rid: cyc = {16, 4, 0}; break;
                                        case M_rii: cyc = {18, 4, 0}; break;
                                        case M_pcid: cyc = {16, 4, 0}; break;
                                        case M_pcii: cyc = {18, 4, 0}; break;
                                        case M_absw: cyc = {16, 4, 0}; break;
                                        case M_absl: cyc = {20, 5, 0}; break;
                                    }
                                    iTab[op] = mkSD(op, "MOVEM_M2R", z2, M_list, -1, ea[1], ea[2], cyc, false, false);
                                    iTab[op].f = [this](IPar& p) { return this->I_MOVEM_M2R(p); };
                                }
                                cnt++;
                            } else {
                                BUG.say("OP EXISTS MOVEM " + std::to_string(op));
                                return false;
                            }
                        }
                    }
                }
            }
        }
        //MOVEP
        {
            int m, opm, Dn, An;

            for (m = 0; m < 4; m++) {
                opm = m + 4;
                for (Dn = 0; Dn < 8; Dn++) {
                    for (An = 0; An < 8; An++) {
                        op = (Dn << 9) | (opm << 6) | (1 << 3) | An;

                        if (iTab[op].op == -1) {
                            if (m == 0)
                                iTab[op] = mkSD(op, "MOVEP", 2, M_rid, An, M_rdd, Dn, std::array<int,3>{16, 4, 0}, false, false); 
                            else if (m == 1)
                                iTab[op] = mkSD(op, "MOVEP", 4, M_rid, An, M_rdd, Dn, std::array<int,3>{24, 6, 0}, false, false); 
                            else if (m == 2)
                                iTab[op] = mkSD(op, "MOVEP", 2, M_rdd, Dn, M_rid, An, std::array<int,3>{16, 2, 2}, false, false); 
                            else
                                iTab[op] = mkSD(op, "MOVEP", 4, M_rdd, Dn, M_rid, An, std::array<int,3>{24, 2, 4}, false, false); 

                            iTab[op].f = [this](IPar& p) { return this->I_MOVEP(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS MOVEP " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //MOVEQ	
        {
            int Dn, d;

            for (Dn = 0; Dn < 8; Dn++) {
                for (d = 0; d < 256; d++) {
                    op = (7 << 12) | (Dn << 9) | d;

                    if (iTab[op].op == -1) {
                        iTab[op] = mkSD(op, "MOVEQ", 4, M_imm, d, M_rdd, Dn, std::array<int,3>{4, 1, 0}, false, false); 
                        iTab[op].f = [this](IPar& p) { return this->I_MOVEQ(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS MOVEQ " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //MULS	
        {
            int en[11] = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
            int Dn, mr;
            std::array<int, 3> ea;
            std::vector<int> en_vec(en, en + 11);
// ==== chunk m68k_core_15 ====
for (int Dn = 0; Dn < 8; Dn++) {
                for (int mr = 0; mr < 64; mr++) {
                    auto ea = mkEA(mr, std::vector<int>{M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm}, false);
                    if (ea[0] != -1) {
                        int op = (12 << 12) | (Dn << 9) | (7 << 6) | ea[0];

                        if (iTab[op].op == -1) {
                            iTab[op] = mkSD(op, "MULS", 2, ea[1], ea[2], M_rdd, Dn, {70, 1, 0}, true, false);
                            iTab[op].f = [this](IPar& p) { return this->I_MULS(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS MULS " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //MULU	
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
            int Dn, mr;
            std::array<int, 3> ea;

            for (Dn = 0; Dn < 8; Dn++) {
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, false);
                    if (ea[0] != -1) {
                        int op = (12 << 12) | (Dn << 9) | (3 << 6) | ea[0];

                        if (iTab[op].op == -1) {
                            iTab[op] = mkSD(op, "MULU", 2, ea[1], ea[2], M_rdd, Dn, {70, 1, 0}, true, false);
                            iTab[op].f = [this](IPar& p) { return this->I_MULU(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS MULU " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //NBCD
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int mr;
            std::array<int, 3> ea;

            for (mr = 0; mr < 64; mr++) {
                ea = mkEA(mr, en, false);
                if (ea[0] != -1) {
                    int op = (288 << 6) | ea[0];

                    if (iTab[op].op == -1) {
                        iTab[op] = mkD(op, "NBCD", 1, ea[1], ea[2], ea[1] == M_rdd ? std::array<int,3>{6, 1, 0} : std::array<int,3>{8, 1, 1}, ea[1] != M_rdd);
                        iTab[op].f = [this](IPar& p) { return this->I_NBCD(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS NBCD " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //NEG	
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, mr;
            std::array<int, 3> ea;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, false);
                    if (ea[0] != -1) {
                        int op = (68 << 8) | (z << 6) | ea[0];

                        if (iTab[op].op == -1) {
                            iTab[op] = mkD(op, "NEG", z2, ea[1], ea[2], ea[1] == M_rdd ? (z2 == 4 ? std::array<int,3>{6, 1, 0} : std::array<int,3>{4, 1, 0}) : (z2 == 4 ? std::array<int,3>{12, 1, 2} : std::array<int,3>{8, 1, 1}), ea[1] != M_rdd);
                            iTab[op].f = [this](IPar& p) { return this->I_NEG(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS NEG " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //NEGX	
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, mr;
            std::array<int, 3> ea;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, false);
                    if (ea[0] != -1) {
                        int op = (64 << 8) | (z << 6) | ea[0];

                        if (iTab[op].op == -1) {
                            iTab[op] = mkD(op, "NEGX", z2, ea[1], ea[2], ea[1] == M_rdd ? (z2 == 4 ? std::array<int,3>{6, 1, 0} : std::array<int,3>{4, 1, 0}) : (z2 == 4 ? std::array<int,3>{12, 1, 2} : std::array<int,3>{8, 1, 1}), ea[1] != M_rdd);
                            iTab[op].f = [this](IPar& p) { return this->I_NEGX(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS NEGX " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //NOP	
        {
            int op = 0x4E71;

            if (iTab[op].op == -1) {
                iTab[op] = mkN(op, "NOP", {4, 1, 0});
                iTab[op].f = [this](IPar& p) { return this->I_NOP(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS NOP " + std::to_string(op));
                return false;
            }
        }
        //NOT	
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, mr;
            std::array<int, 3> ea;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, false);
                    if (ea[0] != -1) {
                        int op = (70 << 8) | (z << 6) | ea[0];

                        if (iTab[op].op == -1) {
                            iTab[op] = mkD(op, "NOT", z2, ea[1], ea[2], ea[1] == M_rdd ? (z2 == 4 ? std::array<int,3>{6, 1, 0} : std::array<int,3>{4, 1, 0}) : (z2 == 4 ? std::array<int,3>{12, 1, 2} : std::array<int,3>{8, 1, 1}), ea[1] != M_rdd);
                            iTab[op].f = [this](IPar& p) { return this->I_NOT(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS NOT " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //OR
        {
            int z, z2, dir;
            std::vector<int> en;
            int Dn, mr;
            std::array<int, 3> ea;
            std::array<int, 3> cyc;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (dir = 0; dir < 2; dir++) {
                    if (dir == 0) en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
                    else en = {M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};

                    for (Dn = 0; Dn < 8; Dn++) {
                        for (mr = 0; mr < 64; mr++) {
                            ea = mkEA(mr, en, false);
                            if (ea[0] != -1) {
                                int op = (8 << 12) | (Dn << 9) | (dir << 8) | (z << 6) | ea[0];

                                cyc = dir == 0 ? (z2 == 4 ? (ea[1] == M_rdd || ea[1] == M_imm ? std::array<int,3>{8, 1, 0} : std::array<int,3>{6, 1, 0}) : (ea[1] == M_rdd || ea[1] == M_imm ? std::array<int,3>{8, 1, 0} : std::array<int,3>{4, 1, 0})) : (z2 == 4 ? std::array<int,3>{12, 1, 2} : std::array<int,3>{8, 1, 1});

                                if (iTab[op].op == -1) {
                                    if (dir == 0)
                                        iTab[op] = mkSD(op, "OR", z2, ea[1], ea[2], M_rdd, Dn, cyc, true, false);
                                    else
                                        iTab[op] = mkSD(op, "OR", z2, M_rdd, Dn, ea[1], ea[2], cyc, false, true);

                                    iTab[op].f = [this](IPar& p) { return this->I_OR(p); };
                                    cnt++;
                                } else {
                                    BUG.say("OP EXISTS OR " + std::to_string(op));
                                    return false;
                                }
                            }
                        }
                    }
                }
            }
        }
        //ORI	
        {
            std::vector<int> en = {M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, mr;
            std::array<int, 3> ea;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, false);
                    if (ea[0] != -1) {
                        int op = (z << 6) | ea[0];

                        if (iTab[op].op == -1) {
                            iTab[op] = mkSD(op, "ORI", z2, M_imm, -1, ea[1], ea[2], ea[1] == M_rdd ? (z2 == 4 ? std::array<int,3>{16, 3, 0} : std::array<int,3>{8, 2, 0}) : (z2 == 4 ? std::array<int,3>{20, 3, 2} : std::array<int,3>{12, 2, 1}), false, ea[1] != M_rdd);
                            iTab[op].f = [this](IPar& p) { return this->I_ORI(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS ORI " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //ORI_CCR	
        {
            int op = 0x3C;

            if (iTab[op].op == -1) {
                iTab[op] = mkS(op, "ORI_CCR", 1, M_imm, -1, {20, 3, 0}, false);
                iTab[op].f = [this](IPar& p) { return this->I_ORI_CCR(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS ORI_CCR " + std::to_string(op));
                return false;
            }
        }
        //ORI_SR	
        {
            int op = 0x7C;

            if (iTab[op].op == -1) {
                iTab[op] = mkS(op, "ORI_SR", 2, M_imm, -1, {20, 3, 0}, false);
                iTab[op].pr = true;
                iTab[op].f = [this](IPar& p) { return this->I_ORI_SR(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS ORI_SR " + std::to_string(op));
                return false;
            }
        }
        //PEA	
        {
            std::vector<int> en = {M_ria, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl};
            int mr;
            std::array<int, 3> ea;
            std::array<int, 3> cyc;

            for (mr = 0; mr < 64; mr++) {
                ea = mkEA(mr, en, false);
                if (ea[0] != -1) {
                    int op = (289 << 6) | ea[0];

                    if (iTab[op].op == -1) {
                        switch (ea[1]) {
                            case M_ria: cyc = {12, 1, 2}; break;
                            case M_rid: cyc = {16, 2, 2}; break;
                            case M_rii: cyc = {20, 2, 2}; break;
                            case M_pcid: cyc = {16, 2, 2}; break;
                            case M_pcii: cyc = {20, 2, 2}; break;
                            case M_absw: cyc = {16, 2, 2}; break;
                            case M_absl: cyc = {20, 3, 2}; break;
                        }
                        iTab[op] = mkS(op, "PEA", 4, ea[1], ea[2], cyc, false);
                        iTab[op].f = [this](IPar& p) { return this->I_PEA(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS PEA " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //RESET	
        {
            int op = 0x4E70;

            if (iTab[op].op == -1) {
                iTab[op] = mkN(op, "RESET", {132, 1, 0});
                iTab[op].f = [this](IPar& p) { return this->I_RESET(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS RESET " + std::to_string(op));
                return false;
            }
        }
        //ROL,ROR
        {
            std::vector<int> en = {M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, dr, ir, cr, Dy, mr;
            std::array<int, 3> ea;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);

                for (dr = 0; dr < 2; dr++) {
                    for (ir = 0; ir < 2; ir++) {
                        for (cr = 0; cr < 8; cr++) {
                            for (Dy = 0; Dy < 8; Dy++) {
                                int op = (14 << 12) | (cr << 9) | (dr << 8) | (z << 6) | (ir << 5) | (3 << 3) | Dy;

                                if (iTab[op].op == -1) {
                                    if (ir == 0)
                                        iTab[op] = mkSD(op, dr == 0 ? "ROR_RI" : "ROL_RI", z2, M_imm, cr == 0 ? 8 : cr, M_rdd, Dy, z2 == 4 ? std::array<int,3>{8, 1, 0} : std::array<int,3>{6, 1, 0}, false, false);
                                    else
                                        iTab[op] = mkSD(op, dr == 0 ? "ROR_RD" : "ROL_RD", z2, M_rdd, cr, M_rdd, Dy, z2 == 4 ? std::array<int,3>{8, 1, 0} : std::array<int,3>{6, 1, 0}, false, false);

                                    iTab[op].f = (dr == 0) ? std::function<std::array<int, 3>(IPar&)>([this](IPar& p) { return this->I_ROR(p); }) : std::function<std::array<int, 3>(IPar&)>([this](IPar& p) { return this->I_ROL(p); });
                                    cnt++;
                                } else {
                                    BUG.say("OP EXISTS ROx " + std::to_string(op));
                                    return false;
                                }
                            }
                        }
                    }
                }
            }
            for (dr = 0; dr < 2; dr++) {
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, false);
                    if (ea[0] != -1) {
                        int op = (115 << 9) | (dr << 8) | (3 << 6) | ea[0];
// ==== chunk m68k_core_16 ====
                        if (iTab[op].op == -1) {
                            iTab[op] = mkSD(op, dr == 0 ? "ROR_M" : "ROL_M", 2, M_imm, 1, ea[1], ea[2], std::array<int, 3>{8, 1, 1}, false, true);
                            iTab[op].f = (dr == 0) ? std::function<std::array<int, 3>(IPar&)>([this](IPar& p) { return this->I_ROR(p); }) : std::function<std::array<int, 3>(IPar&)>([this](IPar& p) { return this->I_ROL(p); });
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS ROx " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //ROXL,ROXR
        {
            auto en = std::vector<int>{M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, dr, ir, cr, Dy, mr;
            auto ea = std::array<int, 3>();

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);

                for (dr = 0; dr < 2; dr++) {
                    for (ir = 0; ir < 2; ir++) {
                        for (cr = 0; cr < 8; cr++) {
                            for (Dy = 0; Dy < 8; Dy++) {
                                op = (14 << 12) | (cr << 9) | (dr << 8) | (z << 6) | (ir << 5) | (2 << 3) | Dy;

                                if (iTab[op].op == -1) {
                                    if (ir == 0)
                                        iTab[op] = mkSD(op, dr == 0 ? "ROXR_RI" : "ROXL_RI", z2, M_imm, cr == 0 ? 8 : cr, M_rdd, Dy, z2 == 4 ? std::array<int, 3>{8, 1, 0} : std::array<int, 3>{6, 1, 0}, false, false);
                                    else
                                        iTab[op] = mkSD(op, dr == 0 ? "ROXR_RD" : "ROXL_RD", z2, M_rdd, cr, M_rdd, Dy, z2 == 4 ? std::array<int, 3>{8, 1, 0} : std::array<int, 3>{6, 1, 0}, false, false);

                                    iTab[op].f = (dr == 0) ? std::function<std::array<int, 3>(IPar&)>([this](IPar& p) { return this->I_ROXR(p); }) : std::function<std::array<int, 3>(IPar&)>([this](IPar& p) { return this->I_ROXL(p); });
                                    cnt++;
                                } else {
                                    BUG.say("OP EXISTS ROx " + std::to_string(op));
                                    return false;
                                }
                            }
                        }
                    }
                }
            }
            for (dr = 0; dr < 2; dr++) {
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (114 << 9) | (dr << 8) | (3 << 6) | ea[0];

                        if (iTab[op].op == -1) {
                            iTab[op] = mkSD(op, dr == 0 ? "ROXR_M" : "ROXL_M", 2, M_imm, 1, ea[1], ea[2], std::array<int, 3>{8, 1, 1}, false, true);
                            iTab[op].f = (dr == 0) ? std::function<std::array<int, 3>(IPar&)>([this](IPar& p) { return this->I_ROXR(p); }) : std::function<std::array<int, 3>(IPar&)>([this](IPar& p) { return this->I_ROXL(p); });
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS ROx " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //RTE	
        {
            op = 0x4E73;

            if (iTab[op].op == -1) {
                iTab[op] = mkN(op, "RTE", std::array<int, 3>{20, 5, 0});
                iTab[op].pr = true;
                iTab[op].f = [this](IPar& p) { return this->I_RTE(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS RTE " + std::to_string(op));
                return false;
            }
        }
        //RTR	
        {
            op = 0x4E77;

            if (iTab[op].op == -1) {
                iTab[op] = mkN(op, "RTR", std::array<int, 3>{20, 5, 0});
                iTab[op].f = [this](IPar& p) { return this->I_RTR(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS RTR " + std::to_string(op));
                return false;
            }
        }
        //RTS	
        {
            op = 0x4E75;

            if (iTab[op].op == -1) {
                iTab[op] = mkN(op, "RTS", std::array<int, 3>{16, 4, 0});
                iTab[op].f = [this](IPar& p) { return this->I_RTS(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS RTS " + std::to_string(op));
                return false;
            }
        }
        //SBCD
        {
            int rm, Rx, Ry;

            for (rm = 0; rm < 2; rm++) {
                for (Rx = 0; Rx < 8; Rx++) {
                    for (Ry = 0; Ry < 8; Ry++) {
                        op = (8 << 12) | (Ry << 9) | (1 << 8) | (rm << 3) | Rx;

                        if (iTab[op].op == -1) {
                            if (rm == 0)
                                iTab[op] = mkSD(op, "SBCD", 1, M_rdd, Rx, M_rdd, Ry, std::array<int, 3>{6, 3, 1}, false, false);
                            else
                                iTab[op] = mkSD(op, "SBCD", 1, M_ripr, Rx, M_ripr, Ry, std::array<int, 3>{18, 3, 1}, false, false);

                            iTab[op].f = [this](IPar& p) { return this->I_SBCD(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS SBCD " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //Scc	
        {
            auto en = std::vector<int>{M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int cc, mr;
            auto ea = std::array<int, 3>();

            for (cc = 0; cc < 16; cc++) {
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (5 << 12) | (cc << 8) | (3 << 6) | ea[0];

                        if (iTab[op].op == -1) {
                            iTab[op] = mkCD(op, std::string("S") + ccNames[cc], 1, cc, -1, -1, ea[1], ea[2], ea[1] == M_rdd ? std::array<int, 3>{6, 1, 0} : std::array<int, 3>{8, 1, 1}, ea[1] == M_rdd ? std::array<int, 3>{4, 1, 0} : std::array<int, 3>{8, 1, 1}, ea[1] != M_rdd);
                            iTab[op].f = [this](IPar& p) { return this->I_Scc(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS S" + std::string(ccNames[cc]) + " " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //STOP	
        {
            op = 0x4E72;

            if (iTab[op].op == -1) {
                iTab[op] = mkS(op, "STOP", 2, M_imm, -1, std::array<int, 3>{4, 0, 0}, false);
                iTab[op].pr = true;
                iTab[op].f = [this](IPar& p) { return this->I_STOP(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS STOP " + std::to_string(op));
                return false;
            }
        }
        //SUB
        {
            int z, z2, dir;
            auto en = std::vector<int>();
            int Dn, mr;
            auto ea = std::array<int, 3>();
            auto cyc = std::array<int, 3>();

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (dir = 0; dir < 2; dir++) {
                    if (dir == 0) en = {M_rdd, M_rda, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
                    else en = {M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};

                    for (Dn = 0; Dn < 8; Dn++) {
                        for (mr = 0; mr < 64; mr++) {
                            ea = mkEA(mr, en, 0);
                            if (ea[0] != -1) {
                                //if (dir == 0 && ea[1] == M_rda && z == 0) //For byte-sized operation, address register direct is not allowed
                                //    continue;

                                op = (9 << 12) | (Dn << 9) | (dir << 8) | (z << 6) | ea[0];

                                if (dir == 0) {
                                    if (z2 == 4) {
                                        if (ea[1] == M_rdd || ea[1] == M_imm) cyc = {8, 1, 0};
                                        else cyc = {6, 1, 0};
                                    } else {
                                        cyc = {4, 1, 0};
                                    }
                                } else {
                                    if (z2 == 4) cyc = {12, 1, 2};
                                    else cyc = {8, 1, 1};
                                }

                                if (iTab[op].op == -1) {
                                    if (dir == 0)
                                        iTab[op] = mkSD(op, "SUB", z2, ea[1], ea[2], M_rdd, Dn, cyc, true, false);
                                    else
                                        iTab[op] = mkSD(op, "SUB", z2, M_rdd, Dn, ea[1], ea[2], cyc, false, true);

                                    iTab[op].f = [this](IPar& p) { return this->I_SUB(p); };
                                    cnt++;
                                } else {
                                    BUG.say("OP EXISTS SUB " + std::to_string(op));
                                    return false;
                                }
                            }
                        }
                    }
                }
            }
        }
        //SUBA
        {
            auto en = std::vector<int>{M_rdd, M_rda, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_pcid, M_pcii, M_absw, M_absl, M_imm};
            int z, z2, z3, An, mr;
            auto ea = std::array<int, 3>();

            for (z = 0; z < 2; z++) {
                z2 = z == 0 ? 2 : 4;
                z3 = z == 0 ? 3 : 7;
                for (An = 0; An < 8; An++) {
                    for (mr = 0; mr < 64; mr++) {
                        ea = mkEA(mr, en, 0);
                        if (ea[0] != -1) {
                            op = (9 << 12) | (An << 9) | (z3 << 6) | ea[0];

                            if (iTab[op].op == -1) {
                                auto cyc = z2 == 4 ? (ea[1] == M_rdd || ea[1] == M_imm ? std::array<int, 3>{8, 1, 0} : std::array<int, 3>{6, 1, 0}) : std::array<int, 3>{8, 1, 0};
                                iTab[op] = mkSD(op, "SUBA", z2, ea[1], ea[2], M_rda, An, cyc, true, false);
                                iTab[op].f = [this](IPar& p) { return this->I_SUBA(p); };
                                cnt++;
                            } else {
                                BUG.say("OP EXISTS SUBA " + std::to_string(op));
                                return false;
                            }
                        }
                    }
                }
            }
        }
        //SUBI	
        {
            auto en = std::vector<int>{M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, mr;
            auto ea = std::array<int, 3>();

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (4 << 8) | (z << 6) | ea[0];

                        if (iTab[op].op == -1) {
                            auto cyc = ea[1] == M_rdd ? (z2 == 4 ? std::array<int, 3>{16, 3, 0} : std::array<int, 3>{8, 2, 0}) : (z2 == 4 ? std::array<int, 3>{20, 3, 2} : std::array<int, 3>{12, 2, 1});
                            iTab[op] = mkSD(op, "SUBI", z2, M_imm, -1, ea[1], ea[2], cyc, false, ea[1] != M_rdd);
                            iTab[op].f = [this](IPar& p) { return this->I_SUBI(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS SUBI " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //SUBQ	
        {
            auto en = std::vector<int>{M_rdd, M_rda, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int z, z2, id, mr;
            auto ea = std::array<int, 3>();
            auto cyc = std::array<int, 3>();

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (id = 0; id < 8; id++) {
                    for (mr = 0; mr < 64; mr++) {
                        ea = mkEA(mr, en, 0);
                        if (ea[0] != -1) {
                            //if (ea[1] == M_rda && z == 0) continue; //An word and long only

                            op = (5 << 12) | (id << 9) | (1 << 8) | (z << 6) | ea[0];
                            if (ea[1] == M_rda) {
                                cyc = {8, 1, 0};
                            } else if (ea[1] == M_rdd) {
                                if (z2 == 4) cyc = {8, 1, 0};
                                else cyc = {4, 1, 0};
                            } else {
                                if (z2 == 4) cyc = {12, 1, 2};
                                else cyc = {8, 1, 1};
                            }

                            if (iTab[op].op == -1) {
                                iTab[op] = mkSD(op, "SUBQ", z2, M_imm, id == 0 ? 8 : id, ea[1], ea[2], cyc, false, ea[1] != M_rdd && ea[1] != M_rda);
                                //iTab[op].f = [this](IPar& p) { return this->I_SUBQ(p); };
                                iTab[op].f = (ea[1] != M_rda) ? std::function<std::array<int, 3>(IPar&)>([this](IPar& p) { return this->I_SUBQ(p); }) : std::function<std::array<int, 3>(IPar&)>([this](IPar& p) { return this->I_SUBQA(p); });
                                cnt++;
                            } else {
                                BUG.say("OP EXISTS SUBQ " + std::to_string(op));
                                return false;
                            }
                        }
                    }
                }
            }
        }
        //SUBX
        {
            int z, z2, rm, Rx, Ry;

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (rm = 0; rm < 2; rm++) {
                    for (Rx = 0; Rx < 8; Rx++) {
                        for (Ry = 0; Ry < 8; Ry++) {
                            op = (9 << 12) | (Ry << 9) | (1 << 8) | (z << 6) | (rm << 3) | Rx;

                            if (iTab[op].op == -1) {
                                if (rm == 0)
                                    iTab[op] = mkSD(op, "SUBX", z2, M_rdd, Rx, M_rdd, Ry, z2 == 4 ? std::array<int, 3>{8, 1, 0} : std::array<int, 3>{4, 1, 0}, false, false);
                                else
                                    iTab[op] = mkSD(op, "SUBX", z2, M_ripr, Rx, M_ripr, Ry, z2 == 4 ? std::array<int, 3>{30, 5, 2} : std::array<int, 3>{18, 1, 0}, false, false);

                                iTab[op].f = [this](IPar& p) { return this->I_SUBX(p); };
                                cnt++;
                            } else {
                                BUG.say("OP EXISTS SUBX " + std::to_string(op) + " " + iTab[op].mn + " " + std::to_string(iTab[op].p.s.r) + " " + std::to_string(iTab[op].p.d.r));
                                return false;
                            }
                        }
                    }
                }
            }
        }
        //SWAP		
        {
            int Dn;

            for (Dn = 0; Dn < 8; Dn++) {
                op = (2312 << 3) | Dn;

                if (iTab[op].op == -1) {
                    iTab[op] = mkD(op, "SWAP", 2, M_rdd, Dn, std::array<int, 3>{4, 1, 0}, false);
                    iTab[op].f = [this](IPar& p) { return this->I_SWAP(p); };
                    cnt++;
                } else {
                    BUG.say("OP EXISTS SWAP " + std::to_string(op));
                    return false;
                }
            }
        }
        //TAS
        {
            auto en = std::vector<int>{M_rdd, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl};
            int mr;
            auto ea = std::array<int, 3>();

            for (mr = 0; mr < 64; mr++) {
                ea = mkEA(mr, en, 0);
                if (ea[0] != -1) {
                    op = (299 << 6) | ea[0];

                    if (iTab[op].op == -1) {
                        iTab[op] = mkD(op, "TAS", 1, ea[1], ea[2], ea[1] == M_rdd ? std::array<int, 3>{4, 1, 0} : std::array<int, 3>{10, 1, 1}, ea[1] != M_rdd);
                        iTab[op].f = [this](IPar& p) { return this->I_TAS(p); };
                        cnt++;
                    } else {
                        BUG.say("OP EXISTS TAS " + std::to_string(op));
                        return false;
                    }
                }
            }
        }
        //TRAP		
        {
            int v;

            for (v = 0; v < 16; v++) {
                op = (1252 << 4) | v;

                if (iTab[op].op == -1) {
                    iTab[op] = mkD(op, "TRAP", 0, M_imm, v, std::array<int, 3>{38, 4, 3}, false);
                    iTab[op].f = [this](IPar& p) { return this->I_TRAP(p); };
                    cnt++;
                } else {
                    BUG.say("OP EXISTS TRAP " + std::to_string(op));
                    return false;
                }
            }
        }
        //TRAPV	
        {
            op = 0x4E76;

            if (iTab[op].op == -1) {
                iTab[op] = mkN(op, "TRAPV", std::array<int, 3>{4, 1, 0});
                iTab[op].f = [this](IPar& p) { return this->I_TRAPV(p); };
                cnt++;
            } else {
                BUG.say("OP EXISTS TRAPV " + std::to_string(op));
                return false;
            }
        }
        //TST	
        {
            auto en = std::vector<int>{M_rdd, M_rda, M_ria, M_ripo, M_ripr, M_rid, M_rii, M_absw, M_absl, M_imm};
            int z, z2, mr;
            auto ea = std::array<int, 3>();

            for (z = 0; z < 3; z++) {
                z2 = z == 0 ? 1 : (z == 1 ? 2 : 4);
                for (mr = 0; mr < 64; mr++) {
                    ea = mkEA(mr, en, 0);
                    if (ea[0] != -1) {
                        op = (74 << 8) | (z << 6) | ea[0];

                        if (iTab[op].op == -1) {
                            iTab[op] = mkD(op, "TST", z2, ea[1], ea[2], std::array<int, 3>{4, 1, 0}, ea[1] != M_rdd && ea[1] != M_rda);
                            iTab[op].f = [this](IPar& p) { return this->I_TST(p); };
                            cnt++;
                        } else {
                            BUG.say("OP EXISTS TST " + std::to_string(op));
                            return false;
                        }
                    }
                }
            }
        }
        //UNLK		
        {
            int An;

            for (An = 0; An < 8; An++) {
                op = (2507 << 3) | An;

                if (iTab[op].op == -1) {
                    iTab[op] = mkS(op, "UNLK", 0, M_rda, An, std::array<int, 3>{12, 3, 0}, false);
                    iTab[op].f = [this](IPar& p) { return this->I_UNLK(p); };
                    cnt++;
                } else {
                    BUG.say("OP EXISTS UNLK " + std::to_string(op));
                    return false;
                }
            }
        }

        //for (op = 0; op < 0x10000; op++) if (iTab[op].op !== -1 && !(iTab[op].p.cyc || iTab[op].p.cycTaken || iTab[op].p.cycTrue || iTab[op].p.cycFalse || typeof(iTab[op].p.cyc) == 'number')) console.log(iTab[op].mn, iTab[op].p.z);

        //BUG.say(sprintf('cpu.mkiTab() build %d instructions', cnt));
        return true;
    }
    /* ...end of the fun part. */

    /*-----------------------------------------------------------------------*/
    /*-----------------------------------------------------------------------*/
    /*-----------------------------------------------------------------------*/

    /*function printIdx(base, ar, pc) {
    var ext = memory.readWord(pc);
    var disp = castByte(ext & 0xff);
    var r = (ext & 0x7000) >>> 12;
    var idx = (ext & 0x8000) ? regs.a[r] : regs.d[r];
    if (ext & 0x800) idx = castLong(idx);
    else idx = castWord(idx & 0xffff);
    var addr = (base + disp + idx);
    if (ar != -1)
    return sprintf("(%d,A%d,%s%d)[$%08x]", disp, ar, (ext & 0x8000) ? "A\" : \"D", r, addr);
    else
    return sprintf("(%d,PC,%s%d)[$%08x]", disp, (ext & 0x8000) ? "A\" : \"D", r, addr);
    }*/   // the JS comments printIdx out, and printEA, printC and printI with it (up to its line 4947)
// ==== chunk m68k_core_17 ====
	std::string M68kCore::printIdxData(const uint8_t* data, uint32_t base, int ar, uint32_t pc)
	{
		uint16_t ext = (data[pc] << 8) | data[pc + 1];
		int32_t dp8 = this->castByte(ext & 0xff);
		int r = (ext & 0x7000) >> 12;
		int32_t idx = (ext & 0x8000) ? this->regs.a[r] : this->regs.d[r];
		if (ext & 0x800)
			idx = this->castLong(idx);
		else
			idx = this->castWord(idx & 0xffff);
		uint32_t addr = (base + dp8 + idx);
		if (ar != -1)
			return this->sprintf("(%d,A%d,%s%d)[$%08x]", dp8, ar, (ext & 0x8000) ? "A" : "D", r, addr);
		else
			return this->sprintf("(%d,PC,%s%d)[$%08x]", dp8, (ext & 0x8000) ? "A" : "D", r, addr);
	}

	M68kCore::Dis M68kCore::printEAData(const uint8_t* data, const EffAddr& ea, int z, uint32_t pc)
	{
		int32_t dp;
		std::string o = " ";

		switch (ea.m)
		{
		case M_rdd:
			o += this->sprintf("D%d", ea.r);
			break;
		case M_rda:
			o += this->sprintf("A%d", ea.r);
			break;
		case M_ria:
			o += this->sprintf("(A%d)", ea.r);
			break;
		case M_ripo:
			o += this->sprintf("(A%d)+", ea.r);
			break;
		case M_ripr:
			o += this->sprintf("-(A%d)", ea.r);
			break;
		case M_rid:
			dp = this->castWord((data[pc] << 8) | data[pc + 1]); pc += 2;
			o += this->sprintf("($%04x,A%d)[$%08x]", dp, ea.r, this->regs.a[ea.r] + dp);
			break;
		case M_rii:
			o += this->printIdxData(data, this->regs.a[ea.r], ea.r, pc);
			break;
		case M_pcid:
			dp = this->castWord((data[pc] << 8) | data[pc + 1]); pc += 2;
			o += this->sprintf("($%04x,PC)[$%08x]", dp, pc + dp);
			break;
		case M_pcii:
			o += this->printIdxData(data, pc, -1, pc); pc += 2;
			break;
		case M_absw:
			dp = (data[pc] << 8) | data[pc + 1]; pc += 2;
			o += this->sprintf("($%04x).W", dp);
			break;
		case M_absl:
			dp = this->castLong((data[pc] << 24) | (data[pc + 1] << 16) | (data[pc + 2] << 8) | data[pc + 3]);
			pc += 4;
			o += this->sprintf("($%08x).L", dp);
			break;
		case M_imm:
		{
			if (ea.r == -1)
			{
				switch (z)
				{
				case 1:
					dp = this->castByte((data[pc] << 8) | data[pc + 1]); pc += 2;
					o += this->sprintf("#<$%02x>", dp & 0xff);
					break;
				case 2:
					dp = this->castWord((data[pc] << 8) | data[pc + 1]); pc += 2;
					o += this->sprintf("#<$%04x>", dp);
					break;
				case 4:
					dp = this->castLong((data[pc] << 24) | (data[pc + 1] << 16) | (data[pc + 2] << 8) | data[pc + 3]);
					pc += 4;
					o += this->sprintf("#<$%08x>", dp);
					break;
				}
			}
			else
				o += this->sprintf("#<$%02x>", this->castByte(ea.r));
			break;
		}
		case M_list:
			dp = (data[pc] << 8) | data[pc + 1]; pc += 2;
			o += this->sprintf("[$%04x]", dp);
			break;
		}
		return {o, pc};
	}

	M68kCore::Dis M68kCore::printCData(const uint8_t* data, const ICon& c, uint32_t pc)
	{
		std::string o = " ";

		if (c.dp != -1)
		{
			if (c.dp == 0)
			{
				int32_t dp = this->castWord((data[pc] << 8) | data[pc + 1]);
				o += this->sprintf("$%08x", pc + dp);
				pc += 2;
			}
			else
			{
				int32_t dp = this->castByte(c.dp);
				o += this->sprintf("$%08x", pc + dp);
			}
		}
		else
		{
			int32_t dp = this->castWord((data[pc] << 8) | data[pc + 1]);
			o += this->sprintf("D%d,$%08x", c.dr, pc + dp);
			pc += 2;
		}
		return {o, pc};
	}
// ==== chunk m68k_core_18 ====
M68kCore::Dis M68kCore::printIData(const uint8_t* data, const IDef& i, uint32_t pc) {
    std::string o = i.mn;

    if (o == "ILLEGAL") return {o, pc};

    if (i.p.z) o += "." + szChr(i.p.z);
    o += " ";
    if (i.p.s.m) {
        Dis ip = printEAData(data, i.p.s, i.p.z, pc);
        o += ip.o;
        pc = ip.pc;
    }
    if (i.p.s.m && i.p.d.m) o += ",";
    if (i.p.d.m) {
        Dis ip = printEAData(data, i.p.d, i.p.z, pc);
        o += ip.o;
        pc = ip.pc;
    }
    if (i.p.c.cc) {
        Dis ip = printCData(data, i.p.c, pc);
        o += ip.o;
        pc = ip.pc;
    }
    return {o, pc};
}

uint32_t M68kCore::nextILongData(const uint8_t* data, uint32_t pc) {
    return (static_cast<uint32_t>(data[pc]) << 24) | (static_cast<uint32_t>(data[pc+1]) << 16) | (static_cast<uint32_t>(data[pc+2]) << 8) | static_cast<uint32_t>(data[pc+3]);
}

std::string M68kCore::getTaskName(int task) {
    //? PORT: The JS implementation of getTaskName is commented out in the provided chunk.
    return "";
}

void M68kCore::userState(bool s) {
    if (s) {
        int32_t temp = regs.usp;
        regs.usp = regs.a[7];
        regs.a[7] = temp;
        BUG.col();
    }
}

uint32_t M68kCore::getCCR() {
    return (((regs.x ? 1 : 0) << 4) | ((regs.n ? 1 : 0) << 3) | ((regs.z ? 1 : 0) << 2) | ((regs.v ? 1 : 0) << 1) | (regs.c ? 1 : 0));
}

void M68kCore::setCCR(uint32_t ccr) {
    regs.x = ((ccr >> 4) & 1) == 1;
    regs.n = ((ccr >> 3) & 1) == 1;
    regs.z = ((ccr >> 2) & 1) == 1;
    regs.v = ((ccr >> 1) & 1) == 1;
    regs.c = (ccr & 1) == 1;
}

uint32_t M68kCore::getSR() {
    return (((regs.t ? 1 : 0) << 15) | ((regs.s ? 1 : 0) << 13) | (regs.intmask << 8) | ((regs.x ? 1 : 0) << 4) | ((regs.n ? 1 : 0) << 3) | ((regs.z ? 1 : 0) << 2) | ((regs.v ? 1 : 0) << 1) | (regs.c ? 1 : 0));
}

void M68kCore::setSR(uint32_t sr) {
    regs.x = ((sr >> 4) & 1) == 1;
    regs.n = ((sr >> 3) & 1) == 1;
    regs.z = ((sr >> 2) & 1) == 1;
    regs.v = ((sr >> 1) & 1) == 1;
    regs.c = (sr & 1) == 1;

    bool t = ((sr >> 15) & 1) == 1;
    bool s = ((sr >> 13) & 1) == 1;
    int intmask = ((sr >> 8) & 7);

    if (regs.t == t && regs.s == s && regs.intmask == intmask) {
        //BUG.say('cpu.setSR() mode ok!');
        return;
    }

    bool olds = regs.s;
    regs.t = t;
    regs.s = s;
    regs.intmask = intmask;

    if (regs.s != olds) {
        //BUG.say(sprintf('cpu.setSR() mode switch %s', olds ? 'userstate' : 'superstate'));
        //userState(olds); 

        if (olds) {
            regs.isp = regs.a[7];
            regs.a[7] = regs.usp;

            BUG.col();
        } else {
            BUG.say("cpu.setSR() mode switch to superstate!");

            regs.usp = regs.a[7];
            regs.a[7] = regs.isp;

            BUG.col();
        }
    }

    //AMIGA.doint();
    //if (regs.t1 || regs.t0)
    if (regs.t)
        SPCFLAG_TRACE_val = true;
    else
        // Keep SPCFLAG_DOTRACE, we still want a trace exception for SR-modifying instructions (including STOP).  
        SPCFLAG_TRACE_val = false;
}

void M68kCore::setPC(uint32_t pc) {

    if (pc & 1) {
        //BUG.say(sprintf('cpu.setPC() ADDRESS ERROR pc $%08x', pc));
        //AMIGA.cpu.diss(fault.pc, 1);
        //AMIGA.cpu.dump();  
        exception3(pc, 0);
    }
    /*else if (pc > 0xffffff) {
    //BUG.say(sprintf('cpu.setPC() BUS ERROR, $%08x > 24bit, reducing address to $%08x', pc, pc & 0xffffff));
    //AMIGA.cpu.diss(fault.pc, 1);
    //AMIGA.cpu.dump();  
    //exception2(pc, 0);
    pc &= 0xffffff;
    }*/
    else if (pc < 4) {
        //BUG.say(sprintf('cpu.setPC() BUS ERROR pc $%08x', pc));
        //AMIGA.cpu.diss(fault.pc, 1);
        //AMIGA.cpu.dump();  
        //exception2(pc, 0);
        //AMIGA.state = 0;
    }
    regs.pc = pc;
    prefetch1 = memory->readWord(pc);
    prefetch2 = memory->readWord(pc + 2);
}

void M68kCore::exception_trace(int n) {
    SPCFLAG_TRACE_val = false;
    SPCFLAG_DOTRACE_val = false;
    //if (regs.t1 && !regs.t0) {
    if (regs.t) {
        // trace stays pending if exception is div by zero, chk, trapv or trap #x 
        if (n == 5 || n == 6 || n == 7 || (n >= 32 && n <= 47))
            SPCFLAG_DOTRACE_val = true;
    }
    //regs.t1 = regs.t0 = regs.m = 0;
    regs.t = 0;
}

std::array<int, 3> M68kCore::exception_cycles(int n) {
    std::array<int, 3> c = {0, 0, 0};
    if (n < 16)
        switch (n) {
        case 0: c = {40, 6, 0}; break; //Reset Initial Interrupt Stack Pointer             
        case 1: c = {40, 6, 0}; break; //Reset Initial Program Counter                     
        case 2: c = {50, 4, 7}; break; //Access Fault                                      
        case 3: c = {50, 4, 7}; break; //Address Error                                     
        case 4: c = {34, 4, 3}; break; //Illegal Instruction                               
        case 5: c = {42, 5, 3}; break; //Integer Divide by Zero                            
        case 6: c = {44, 5, 3}; break; //CHK, CHK2 Instruction                             
        case 7: c = {34, 4, 3}; break; //FTRAPcc, TRAPcc, TRAPV Instructions               
        case 8: c = {34, 4, 3}; break; //Privilege Violation                               
        case 9: c = {34, 4, 3}; break; //Trace                                             
        case 10: c = {34, 4, 3}; break; //Line 1010 Emulator (Unimplemented A- Line Opcode) 
        case 11: c = {34, 4, 3}; break; //Line 1111 Emulator (Unimplemented F-Line Opcode)			
        }
    else if (n >= 24 && n < 32)
        c = {44 + 4, 5, 3};
    else if (n >= 32 && n < 48)
        c = {38, 4, 3};
    else {
        //BUG.say(sprintf('cpu.exception() no cycle for %d', n));
        c = {4, 0, 0};
    }
    return c;
}
// ==== chunk m68k_core_19 ====
std::array<int, 3> saturn::M68kCore::exception(int n) {
	//BUG.say(sprintf('cpu.exception() nr %d', n));
	bool olds = regs.s;

	/*if (n >= 24 && n < 24 + 8) {
	var oldn = n;
	n =memory.readByte(0x00fffff1 | (n << 1));
	if (n != oldn) BUG.say(sprintf("cpu.exception() exception from %d to %d", oldn, n));
	}*/

	uint32_t sr = getSR();
	//superState();		
	if (!regs.s) {
		regs.s = true;
		regs.usp = regs.a[7];
		regs.a[7] = regs.isp;

		BUG.col(2);
	}

	if (n == 2) {
		//BUG.say(sprintf('cpu.exception() %d, regs.pc $%08x, fault.pc $%08x, fault.op $%04x, fault.ad $%08x, fault.ia %d', n, regs.pc, fault.pc, fault.op, fault.ad, fault.ia ? 1 : 0));

		bool ia = fault.ia;
		int wa = 0;
		uint16_t cd = (fault.op & 0xffe0) | (wa ? 0 : 16) | (olds ? 4 : 0) | (ia ? 2 : 1);

		//stEA(exEA(new effAddr(M_ripr, 7), 4), 4, regs.pc);
		//stEA(exEA(new effAddr(M_ripr, 7), 2), 2, sr);

		EffAddr ea1;
		effAddr_init(ea1, M_ripr, 7);
		stEA(this->exEA(ea1, 4), 4, regs.pc);
		EffAddr ea2;
		effAddr_init(ea2, M_ripr, 7);
		stEA(this->exEA(ea2, 2), 2, sr);
		EffAddr ea3;
		effAddr_init(ea3, M_ripr, 7);
		stEA(this->exEA(ea3, 2), 2, fault.op);
		EffAddr ea4;
		effAddr_init(ea4, M_ripr, 7);
		stEA(this->exEA(ea4, 4), 4, fault.ad);
		EffAddr ea5;
		effAddr_init(ea5, M_ripr, 7);
		stEA(this->exEA(ea5, 2), 2, cd);

	} else if (n == 3) {
		//BUG.say(sprintf('cpu.exception() %d, regs.pc $%08x, fault.pc $%08x, fault.op $%04x, fault.ad $%08x, fault.ia %d', n, regs.pc, fault.pc, fault.op, fault.ad, fault.ia ? 1 : 0));

		bool ia = fault.ia;
		int wa = 0;
		uint16_t cd = (fault.op & 0xffe0) | (wa ? 0 : 16) | (olds ? 4 : 0) | (ia ? 2 : 1);
		
		EffAddr ea1;
		effAddr_init(ea1, M_ripr, 7);
		stEA(this->exEA(ea1, 4), 4, regs.pc);
		EffAddr ea2;
		effAddr_init(ea2, M_ripr, 7);
		stEA(this->exEA(ea2, 2), 2, sr);
		EffAddr ea3;
		effAddr_init(ea3, M_ripr, 7);
		stEA(this->exEA(ea3, 2), 2, fault.op);
		EffAddr ea4;
		effAddr_init(ea4, M_ripr, 7);
		stEA(this->exEA(ea4, 4), 4, fault.ad);
		EffAddr ea5;
		effAddr_init(ea5, M_ripr, 7);
		stEA(this->exEA(ea5, 2), 2, cd);
	} else {
		EffAddr ea1;
		effAddr_init(ea1, M_ripr, 7);
		stEA(this->exEA(ea1, 4), 4, regs.pc);
		EffAddr ea2;
		effAddr_init(ea2, M_ripr, 7);
		stEA(this->exEA(ea2, 2), 2, sr);
	}

	uint32_t pc = memory->readLong(n * 4);
	if (pc & 1) {
		//BUG.say(sprintf('cpu.exception() ADDRESS ERROR pc $%08x', pc));
		if (n == 2 || n == 3) {
			//AMIGA.reset();
			throw std::runtime_error("double address/bus-error");
		} else
			exception3(pc, 0);
	}
	/*else if (pc > 0xffffff) {
	BUG.say(sprintf("cpu.exception() BUS ERROR pc $%08x", pc));
	//AMIGA.cpu.diss(fault.pc, 1);
	//AMIGA.cpu.dump();  
	exception2(pc, 0);		
	}*/
	setPC(pc);
	//regs.pc = pc;

	exception_trace(n);
	return exception_cycles(n);
}

void saturn::M68kCore::exception2(uint32_t ad) {
	fault.ad = ad;
	fault.ia = false;
	throw Exception23{2};
}

void saturn::M68kCore::exception3(uint32_t ad, bool ia) {
	fault.ad = ad;
	fault.ia = ia;
	throw Exception23{3};
}

void saturn::M68kCore::interrupt_req(int intr) {
	pendingInterrupts[intr] = 255;
	/*if (intr > 0 && (intr > regs.intmask || intr == 7)) {
	interrupt(intr);
	} else {
	pendingInterrupts[intr]=255;	
	}*/
}

void saturn::M68kCore::interrupt(int nr) {
	regs.stopped = false;
	//clr_special(SPCFLAG_STOP);
	//assert(nr < 8 && nr >= 0);

	// HTMLSATURN: the interrupt mask is ALWAYS set, even if exception() fails.
	//
	// It was a separate assignment AFTER exception(), so any throw from inside it
	// -reading a vector that points to an odd address, or pushing the frame with
	// A7 at an invalid address- skipped it and regs.intmask stayed at 0. With the
	// mask at 0 the CPU accepts THE SAME level again on the next instruction, and
	// since whoever requests it (an SCSP timer) keeps requesting it, it nests forever:
	// the stack drops 22 bytes per round until it blows up. Measured in X-Men
	// (frame 1661): PC stuck at 0x6C -that is, executing the vector table
	// itself-, S=1, mask=0 and level 2 requested in all 96 samples of the ring.
	//
	// The 68000 updates the mask as part of acknowledging the interrupt, BEFORE
	// pushing the frame, and what it pushes is the OLD copy of the SR. The
	// try/finally keeps both: exception() sees the old SR -it reads it on
	// entry-, and the mask is set no matter what.
	try {
		if (nr == 6) {
			//mfp vectored interrupt
			exception(mfp.getInterrupt());
		} else {
			//auto vectored interrupts
			exception(nr + 24);
		}
	} catch (...) {
		regs.intmask = nr;
		throw;
	}
	regs.intmask = nr;
	//AMIGA.doint();
}

void saturn::M68kCore::trace() {
	if (regs.t) {
		SPCFLAG_TRACE_val = false;
		SPCFLAG_DOTRACE_val = true;
	}
}

/*function cycle_spc(cycles) {
if (AMIGA.spcflags & SPCFLAG_COPPER)
AMIGA.copper.cycle();

while ((AMIGA.spcflags & SPCFLAG_BLTNASTY) && AMIGA.dmaen(DMAF_BLTEN) && cycles > 0) {
var c = AMIGA.blitter.blitnasty();
if (c > 0) {
cycles -= c * CYCLE_UNIT * 2;
if (cycles < CYCLE_UNIT)
cycles = 0;
} else
c = 4;

AMIGA.events.cycle(c * CYCLE_UNIT);
if (AMIGA.spcflags & SPCFLAG_COPPER)
AMIGA.copper.cycle();
}

if (AMIGA.spcflags & SPCFLAG_DOTRACE)
exception(9);
if (AMIGA.spcflags & SPCFLAG_TRAP) {
clr_special(SPCFLAG_TRAP);
exception(3);
}

while (AMIGA.spcflags & SPCFLAG_STOP) {
AMIGA.events.cycle(4 * CYCLE_UNIT);
		
if (AMIGA.spcflags & SPCFLAG_COPPER)
AMIGA.copper.cycle();

if (AMIGA.spcflags & (SPCFLAG_INT | SPCFLAG_DOINT)) {
clr_special(SPCFLAG_INT | SPCFLAG_DOINT);
var intr = AMIGA.intlev();
if (intr > 0 && intr > regs.intmask)
interrupt(intr);
}
//if (AMIGA.spcflags & SPCFLAG_BRK) {
//	clr_special(SPCFLAG_BRK);
//	clr_special(SPCFLAG_STOP);
//	regs.stopped = false;
//	return true;
//}		
}

if (AMIGA.spcflags & SPCFLAG_TRACE)
trace();

if (AMIGA.spcflags & SPCFLAG_INT) {
clr_special(SPCFLAG_INT | SPCFLAG_DOINT);
var intr = AMIGA.intlev();
if (intr > 0 && (intr > regs.intmask || intr == 7))
interrupt(intr);
}
if (AMIGA.spcflags & SPCFLAG_DOINT) {
clr_special(SPCFLAG_DOINT);
set_special(SPCFLAG_INT);
}
//if (AMIGA.spcflags & SPCFLAG_BRK) {
//	clr_special(SPCFLAG_BRK);
//	return true;
//}		
return false;		
}*/

void saturn::M68kCore::setup() {
	if (iTab.empty()) {
		BUG.say("cpu.setup() no instruction table, generating...");
		if (!mkiTab())
			Fatal(SAEE_CPU_Internal, "cpu.setup() error generating function table");
	} else
		BUG.say("cpu.setup() instruction table is cached");
}

void saturn::M68kCore::reset(uint32_t addr) {
	for (int i = 0; i < 8; i++)
		regs.d[i] = regs.a[i] = 0;

	regs.t = false;
	regs.s = true;
	regs.intmask = 7;
	regs.x = regs.n = regs.z = regs.v = regs.c = false;
	regs.usp = 0;
	regs.isp = 0;
	regs.a[7] = memory->readLong(addr);
	regs.pc = memory->readLong(addr + 4);
	prefetch1 = memory->readWord(regs.pc);
	prefetch2 = memory->readWord(regs.pc + 2);
	regs.stopped = false;

	//BUG.say(sprintf('cpu.reset() addr 0x%08x, A7 0x%08x, PC 0x%08x', addr, regs.a[7], regs.pc));
}

void (*saturn::M68kCore::instructionHook)(saturn::M68kCore& core) = nullptr;

void saturn::M68kCore::runCode() {
	"use strict";
	while (tot_cycles < frameRowCycles) {
		//AMIGA.events.cycle(cpu_cycles);

		// HTMLSATURN: doInterrupts returns the LEVEL the SCSP is requesting NOW (0-7),
		// not a fixed level-6 flag, so the 68k vectors to the right handler.
		//
		// The 68000's IPL0-2 inputs are LEVEL-SENSITIVE: the CPU samples the level
		// present on the pins at every instruction boundary and acts on the CURRENT
		// level, not on an old request. The original core
		// latched the request in pendingInterrupts[] and kept it pending
		// even if the level dropped. That broke the sound driver: if the SCSP requested a
		// level with the 68k IRQs masked (e.g. Timer B = level 2, inherited from the
		// SCIEB the PREVIOUS driver left, because the SCSP is not reset by SNDOFF) and
		// the NEW driver dropped to another level (Timer A = level 1) before unmasking,
		// "MOVE #imm,SR" fired the OLD latched level. Since the new driver's
		// autovector table (0x64-0x7C of Sound RAM) no longer has a valid handler
		// for that level, the 68k jumped to an ODD address -> Address Error
		// (Exception 3), thrown outside runCode's try, and the sound subsystem
		// went down (index.html set m68k=null). A GENERAL bug: it hits any game that
		// reloads the sound driver with a different IRQ setup (X-Men, Sonic 3D, etc.).
		//
		// Fix: reflect ONLY the current level (without latching old ones) and service the
		// highest one above the mask, like the hardware. When the level drops, the old
		// request disappears and can no longer fire late with an invalid vector.
		int __ssLvl = mfp.doInterrupts();
		pendingInterrupts[1] = pendingInterrupts[2] = pendingInterrupts[3] = 0;
		pendingInterrupts[4] = pendingInterrupts[5] = pendingInterrupts[6] = pendingInterrupts[7] = 0;
		if (__ssLvl) pendingInterrupts[__ssLvl] = __ssLvl;

		// HTMLSATURN: the interrupt acknowledge goes INSIDE a try, like the
		// instruction execution further down.
		//
		// interrupt(i) -> exception(i+24) -> memory.readLong(vector). If the vector points
		// to an ODD address, exception() calls exception3(), which throws Exception23.
		// Being outside the try, that throw escaped runCode() and reached
		// m68k.run(): the emulator was left without a sound CPU over something the REAL
		// 68000 handles on its own. On the 68000 the Address Error is just another
		// exception -vector 3, address 0x0C-, and it only halts
		// the CPU if it fails again INSIDE it (a double bus fault, which
		// exception() already tells apart with its 'double address/bus-error').
		//
		// It shows up when a game reloads the sound driver with a different IRQ setup and the
		// new driver has not installed its autovector table yet (0x64-0x7C of Sound
		// RAM): X-Men does it at frame 1661.
		try {
			for (int i = 6; i > 0; i--) {
				if (pendingInterrupts[i]!=0 && i > regs.intmask) {
					pendingInterrupts[i] = 0;
					interrupt(i);
				}
			}
		} catch (const Exception23& eInt) {
			// Same rule as the instruction catch further down: if
			// processing the exception fails again, it is a double bus fault.
			try {
				std::array<int, 3> cycInt = exception(eInt.num);
				tot_cycles += ((cycInt[0] + 3) & 0xfffc);
			} catch (const Exception23&) {
				throw std::runtime_error("double address/bus-error");
			}
		}

		if (regs.stopped) {
			tot_cycles += 4;
			continue;
		}

		if (instructionHook) instructionHook(*this);

		try {
			uint16_t op = prefetch1;
			prefetch1 = prefetch2;
			fault.pc = regs.pc;
			fault.op = op;
			regs.pc += 2;
			prefetch2 = memory->readWord(regs.pc + 2);

			uint32_t lastPc = regs.pc;

			std::array<int, 3> cycles = iTab[op].f(iTab[op].p);
			cpu_cycles = cycles[0];
		} catch (const Exception23& e) {
			//BUG.info('cpu.cycle_real() USER EXCEPTION [%d]', e.num);
			// HTMLSATURN: exception() can fail again while it processes the
			// exception -it pushes PC and SR on the stack, and if A7 was left pointing to an
			// invalid address those stores raise another address error-. That throw comes
			// FROM INSIDE this catch, so this same catch does not take it and it
			// escaped runCode(), killing the sound CPU.
			// A bus/address error DURING a group 0 exception is, by
			// definition, a DOUBLE BUS FAULT: the 68000 halts and asserts the HALT
			// line until the next
			// RESET. The same error exception() already throws is reused, the one
			// m68k.js turns into HALT.
			try {
				std::array<int, 3> cycles = exception(e.num);
				cpu_cycles = cycles[0];
			} catch (const Exception23&) {
				throw std::runtime_error("double address/bus-error");
			}
		} catch (const FatalError& e) {
			BUG.info(sprintf("cpu.cycle_real() FATAL ERROR [%s]", e.message));
			Fatal(e.error, e.message);
		}
		/*else if (e instanceof VSync) { 
		//BUG.info('cpu.cycle_real() VSYNC [%s]', e);
		cpu_cycles = 48 * cpu_cycle_unit;	
		throw new VSync(e.error, e.message);
		} */
		catch (const std::exception& e) {
			Fatal(SAEE_CPU_Internal, e.what());
		}


		// A bus or address error while taking the trace exception is taken as that exception, and
		// one inside that a double bus fault (M68000UM 6.3.9.1 p.6-16, 6.3.10 p.6-19: only reset, bus
		// error and address error halt when they fail), as the instruction's catch above already does
		// (//ok, 28-11-2026, #73). It escaped runCode, as it does in the JS (htmlsaturn's, left as it is): with an
		// odd SSP and T set, an Exception23 m68k.cpp doesn't catch, where the 68000 halts. The trace exception's
		// cycles stay uncounted, as before.
		if (SPCFLAG_DOTRACE_val) {
			try {
				exception(9);
			} catch (const Exception23& eTrace) {
				try {
					exception(eTrace.num);
				} catch (const Exception23&) {
					throw std::runtime_error("double address/bus-error");
				}
			}
		}
		if (SPCFLAG_TRACE_val) trace();


		cpu_cycles = ((cpu_cycles + 3) & 0xfffc);
		//mfp.timerCycles(cpu_cycles);
		tot_cycles += cpu_cycles;



	}

	tot_cycles -= frameRowCycles;
}

int64_t saturn::M68kCore::getRowCycleCount() {
	return tot_cycles;
}

void saturn::M68kCore::setRowCycles(int n) {
	frameRowCycles = n;
}

void saturn::M68kCore::memoryError(uint32_t addr) {
	//cause bus exception
	exception2(addr);
}

void saturn::M68kCore::vblInterrupt() {
	interrupt_req(4);
}

void saturn::M68kCore::hblInterrupt() {
	interrupt_req(2);
}

void saturn::M68kCore::mfpInterrupt() {
	interrupt_req(6);
}

/* HTMLSATURN: read-only accessor to the register bank. The original core
   only exposed setSnapshotRegs() (write) and kept `regs` shut in the
   closure, so there was no way to observe the 68000's state from outside:
   neither to debug the sound driver nor to write tests for the core. It returns
   the live object; do not mutate it except from the tests. See CREDITS.md. */
saturn::M68kCore::Registers& saturn::M68kCore::getRegs() {
	return regs;
}

void saturn::M68kCore::setSnapshotRegs(const SnapshotRegs& regvalues) {

	setPC(regvalues.pc);
	setSR(regvalues.sr);

	for (int i = 0; i < 8; i++) {
		regs.d[i] = regvalues.regs[i];
		regs.a[i] = regvalues.regs[i + 8];
	}

	if (regs.s) {
		regs.usp = regvalues.othersp;
	}
	else {
		regs.isp = regvalues.othersp;
	}

}
// ==== chunk m68k_core_ctor (hand port) ====

// EstyJs.Processor = function (opts): the JS keeps opts.memory, opts.mfp and opts.bug as locals
M68kCore::M68kCore(Memory* memory, const Mfp& mfp, const Bug& bug)
{
	this->memory = memory;
	this->mfp = mfp;
	this->BUG = bug;
	this->_fillEaTables();
}

/* Effective Address: the JS "new effAddr(m, r)" */
void M68kCore::effAddr_init(EffAddr& ea, int m, int r)
{
	ea.m = m; /* Mode M_ */
	ea.t = 0; /* Type T_ */
	ea.r = r; /* Register An/Dn */
	ea.a = 0; /* Address */
	ea.c = {0, 0, 0}; /* Cycles */
}

// The JS fills the three addressing tables in its declarations (estyjs-processor.js 55-57):
//   ldeaTable = [null, ldEA_T_RD, ldEA_T_RA, ldEA_T_AD, ldEA_T_IM]
//   steaTable = [null, stEA_T_RD, stEA_T_RA, stEA_T_AD]
//   exeaTable = [null, exEA_M_rdd ... exEA_M_imm, null, null, null, null]
// An empty std::function is the JS null.
void M68kCore::_fillEaTables()
{
	this->ldeaTable = { nullptr,
		[this](EffAddr& ea, int z) { return this->ldEA_T_RD(ea, z); },
		[this](EffAddr& ea, int z) { return this->ldEA_T_RA(ea, z); },
		[this](EffAddr& ea, int z) { return this->ldEA_T_AD(ea, z); },
		[this](EffAddr& ea, int z) { return this->ldEA_T_IM(ea, z); } };
	this->steaTable = { nullptr,
		[this](EffAddr& ea, int z, uint32_t v) { this->stEA_T_RD(ea, z, v); },
		[this](EffAddr& ea, int z, uint32_t v) { this->stEA_T_RA(ea, z, v); },
		[this](EffAddr& ea, int z, uint32_t v) { this->stEA_T_AD(ea, z, v); } };
	this->exeaTable = { nullptr,
		[this](EffAddr& ea, int z) -> EffAddr& { return this->exEA_M_rdd(ea, z); },
		[this](EffAddr& ea, int z) -> EffAddr& { return this->exEA_M_rda(ea, z); },
		[this](EffAddr& ea, int z) -> EffAddr& { return this->exEA_M_ria(ea, z); },
		[this](EffAddr& ea, int z) -> EffAddr& { return this->exEA_M_ripo(ea, z); },
		[this](EffAddr& ea, int z) -> EffAddr& { return this->exEA_M_ripr(ea, z); },
		[this](EffAddr& ea, int z) -> EffAddr& { return this->exEA_M_rid(ea, z); },
		[this](EffAddr& ea, int z) -> EffAddr& { return this->exEA_M_rii(ea, z); },
		[this](EffAddr& ea, int z) -> EffAddr& { return this->exEA_M_pcid(ea, z); },
		[this](EffAddr& ea, int z) -> EffAddr& { return this->exEA_M_pcii(ea, z); },
		[this](EffAddr& ea, int z) -> EffAddr& { return this->exEA_M_absw(ea, z); },
		[this](EffAddr& ea, int z) -> EffAddr& { return this->exEA_M_absl(ea, z); },
		[this](EffAddr& ea, int z) -> EffAddr& { return this->exEA_M_imm(ea, z); },
		nullptr, nullptr, nullptr, nullptr };
}


}
