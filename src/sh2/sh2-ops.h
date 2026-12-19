/**
 *    Name:         sh2-ops.h
 *    Description:  The SH-2's instructions, one inline handler each, and what they need from sh2.cpp:
 *                  the interpreter's execute() and the code the translator emits (cheviman/saturn-recomp#4) both call them,
 *                  so the translated code and the interpreter are one model of the CPU. sh2-ops.def
 *                  lists them with their codes.
 *    Version:      0.1.4
 *    Created:      26-11-2026
 *    Modified:     08-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "sh2/sh2.h"

namespace saturn
{
// EXTRA cycles when the conditional actually branches: BT/BF go from 1 to 3 (+2),
// BT/S and BF/S from 1 to 2 (+1).
constexpr int SH2_EXTRA_JUMP = 2;
constexpr int SH2_EXTRA_JUMP_S = 1;

// Table 4.6's address ranges. The on-chip peripheral modules: H'FFFFFE00-H'FFFFFFFF (table 7.3, p. 135),
// a byte access errs in their upper half and a longword access in their lower half.
#define ONCHIP_PERIPHERAL_BASE	0xFFFFFE00u
#define ONCHIP_BYTE_ERROR_BASE	0xFFFFFF00u
#define ONCHIP_LONG_ERROR_PAGE	0xFFFFFEu	// addr >> 8 of H'FFFFFE00-H'FFFFFEFF
// Note 1 of table 4.6: no address error in the synchronous DRAM mode register write cycle, which is a
// write to H'FFFF8000-H'FFFFBFFF (table 7.3).
#define SDRAM_MODE_BASE		0xFFFF8000u
#define SDRAM_MODE_END		0xFFFFBFFFu
// The cache partitions, address bits A31-A29 (table 8.2, p. 216). Table 4.6 names the purge, address array
// and data array spaces, and the "on-chip I/O space". That one is the on-chip peripheral modules, not the whole
// I/O partition (#46): on the console (#43's disc, docs/decisions.md) TAS.B to the SCI's TDR (H'FFFFFE03)
// takes vector 9, and TAS.B to H'E0003000, in the partition outside the modules, takes no exception: it hangs.
#define PART_CACHE		0	// 000, the cache area: through the cache when CCR's CE is set
#define PART_CACHE_THROUGH	1	// 001, the same space, never through the cache
#define PART_PURGE		2	// 010, associative purge
#define PART_ADDRESS_ARRAY	3	// 011
#define PART_RESERVED_101	5	// 101, H'A0000000-H'BFFFFFFF: reserved (table 7.3, p. 135); a write reaches no memory (cheviman/saturn-fullset#364)
#define PART_DATA_ARRAY		6	// 110
#define PART_IO			7	// 111

// Table 4.6: a PC-relative access to the purge or address array partition or to the on-chip modules, and a
// TAS.B to those or to the data array, is an address error whatever its size.
//? A PC-relative read of the I/O partition outside the modules is not measured, and cannot be on the Saturn
//? (the code would sit in that partition): it is let through as a plain read is.
inline bool pcRelativeErrs(uint32_t addr)
{
	const uint32_t p = addr >> 29;
	return p == PART_PURGE || p == PART_ADDRESS_ARRAY || addr >= ONCHIP_PERIPHERAL_BASE;
}

// --- Status Register flags ---
inline bool Sh2::flagT() const { return this->sr & 0x1; }
inline void Sh2::setFlagT(bool v) { this->sr = v ? (this->sr | 0x1) : (this->sr & ~0x1); }
inline bool Sh2::flagS() const { return (this->sr >> 1) & 0x1; }
inline void Sh2::setFlagS(bool v) { this->sr = v ? (this->sr | 0x2) : (this->sr & ~0x2); }
inline bool Sh2::flagQ() const { return (this->sr >> 8) & 0x1; }
inline void Sh2::setFlagQ(bool v) { this->sr = v ? (this->sr | 0x100) : (this->sr & ~0x100); }
inline bool Sh2::flagM() const { return (this->sr >> 9) & 0x1; }
inline void Sh2::setFlagM(bool v) { this->sr = v ? (this->sr | 0x200) : (this->sr & ~0x200); }

// --- Sign extension helpers ---
inline int32_t Sh2::sign8(uint32_t v)  { return (v & 0x80)   ? static_cast<int32_t>(v | 0xFFFFFF00u) : static_cast<int32_t>(v); }
inline int32_t Sh2::sign12(uint32_t v) { return (v & 0x800)  ? static_cast<int32_t>(v | 0xFFFFF000u) : static_cast<int32_t>(v); }
inline int32_t Sh2::sign16(uint32_t v) { return (v & 0x8000) ? static_cast<int32_t>(v | 0xFFFF0000u) : static_cast<int32_t>(v); }

// ---- The instruction handlers ----

// ---------- 0xxx (group0() dispatches them) ----------

// STC (various control registers to Rn)
inline void Sh2::opStcSr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(sr);
}

// STC (various control registers to Rn)
inline void Sh2::opStcGbr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(gbr);
}

// STC (various control registers to Rn)
inline void Sh2::opStcVbr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(vbr);
}

// BSRF Rm
inline void Sh2::opBsrf(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	pr = static_cast<uint32_t>(static_cast<uint32_t>(pc) + 2);
	jumpDelayed(((static_cast<uint32_t>(pc) + 2) + static_cast<uint32_t>(r[n])) & 0xFFFFFFFF);
}

// BRAF Rm
inline void Sh2::opBraf(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	jumpDelayed(((static_cast<uint32_t>(pc) + 2) + static_cast<uint32_t>(r[n])) & 0xFFFFFFFF);
}

// MOV.B Rm, @(R0,Rn)
inline void Sh2::opMovBStoreR0(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	writeByte((static_cast<uint32_t>(r[n]) + static_cast<uint32_t>(r[0])) & 0xFFFFFFFF, static_cast<uint8_t>(r[m] & 0xFF));
}

// MOV.W Rm, @(R0,Rn)
inline void Sh2::opMovWStoreR0(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	writeWord((static_cast<uint32_t>(r[n]) + static_cast<uint32_t>(r[0])) & 0xFFFFFFFF, static_cast<uint16_t>(r[m] & 0xFFFF));
}

// MOV.L Rm, @(R0,Rn)
inline void Sh2::opMovLStoreR0(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	writeLong((static_cast<uint32_t>(r[n]) + static_cast<uint32_t>(r[0])) & 0xFFFFFFFF, static_cast<uint32_t>(r[m]));
}

// MUL.L Rm, Rn -> MACL
inline void Sh2::opMulL(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	macl = static_cast<int32_t>(static_cast<int32_t>(r[n]) * static_cast<int32_t>(r[m]));
}

// CLRT
inline void Sh2::opClrt(uint16_t op)
{
	(void)op;
	setFlagT(false);
}

// SETT
inline void Sh2::opSett(uint16_t op)
{
	(void)op;
	setFlagT(true);
}

// CLRMAC
inline void Sh2::opClrmac(uint16_t op)
{
	(void)op;
	mach = 0; macl = 0;
}

// NOP
inline void Sh2::opNop(uint16_t op)
{
	(void)op;
}

// DIV0U (M=Q=T=0)
inline void Sh2::opDiv0u(uint16_t op)
{
	(void)op;
	setFlagQ(false); setFlagM(false); setFlagT(false);
}

// MOVT Rn
inline void Sh2::opMovt(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(flagT());
}

// STS MACH, Rn
inline void Sh2::opStsMach(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(mach);
}

// STS MACL, Rn
inline void Sh2::opStsMacl(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(macl);
}

// STS PR, Rn
inline void Sh2::opStsPr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(pr);
}

// RTS
inline void Sh2::opRts(uint16_t op)
{
	(void)op;
	jumpDelayed(static_cast<uint32_t>(pr));
}

// SLEEP
inline void Sh2::opSleep(uint16_t op)
{
	(void)op;
	sleeping = true;
}

// RTE
inline void Sh2::opRte(uint16_t op)
{
	(void)op;
	rte();
}

// MOV.B @(R0,Rm), Rn (signed)
inline void Sh2::opMovBLoadR0(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(static_cast<int8_t>(readByte((static_cast<uint32_t>(r[m]) + static_cast<uint32_t>(r[0])) & 0xFFFFFFFF)));
}

// MOV.W @(R0,Rm), Rn (signed)
inline void Sh2::opMovWLoadR0(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(static_cast<int16_t>(readWord((static_cast<uint32_t>(r[m]) + static_cast<uint32_t>(r[0])) & 0xFFFFFFFF)));
}

// MOV.L @(R0,Rm), Rn
inline void Sh2::opMovLLoadR0(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(readLong((static_cast<uint32_t>(r[m]) + static_cast<uint32_t>(r[0])) & 0xFFFFFFFF));
}

// MAC.L @Rm+, @Rn+
inline void Sh2::opMacL(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	macLong(n, m);
}

// ---------- 1xxx, 5xxx, 7xxx, 9xxx, Axxx, Bxxx, Dxxx, Exxx (execute() dispatches them) ----------

// MOV.L Rm,@(disp,Rn)
inline void Sh2::opMovLStoreDisp(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	writeLong((static_cast<uint32_t>(r[n]) + ((op & 0xF) << 2)) & 0xFFFFFFFF, static_cast<uint32_t>(r[m]));
}

// MOV.L @(disp,Rm),Rn
inline void Sh2::opMovLLoadDisp(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(readLong((static_cast<uint32_t>(r[m]) + ((op & 0xF) << 2)) & 0xFFFFFFFF));
}

// ADD #imm,Rn
inline void Sh2::opAddImm(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(static_cast<int32_t>(r[n]) + sign8(op & 0xFF));
}

// MOV.W @(disp,PC),Rn
inline void Sh2::opMovWLoadPc(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const uint32_t a = ((static_cast<uint32_t>(pc) + 2) + ((op & 0xFF) << 1)) & 0xFFFFFFFF;
	if(pcRelativeErrs(a)) _addressError(a, 2, "PC-relative read", _aeLate(a, 2, false));
	r[n] = static_cast<int32_t>(sign16(readWord(a)));
}

// BRA disp
inline void Sh2::opBra(uint16_t op)
{
	jumpDelayed(((static_cast<uint32_t>(pc) + 2) + (static_cast<uint32_t>(sign12(op & 0xFFF)) << 1)) & 0xFFFFFFFF);
}

// BSR disp
inline void Sh2::opBsr(uint16_t op)
{
	pr = static_cast<uint32_t>(static_cast<uint32_t>(pc) + 2);
	jumpDelayed(((static_cast<uint32_t>(pc) + 2) + (static_cast<uint32_t>(sign12(op & 0xFFF)) << 1)) & 0xFFFFFFFF);
}

// MOV.L @(disp,PC), Rn
inline void Sh2::opMovLLoadPc(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const uint32_t a = ((((static_cast<uint32_t>(pc) + 2) & 0xFFFFFFFC) & 0xFFFFFFFF) + ((op & 0xFF) << 2)) & 0xFFFFFFFF;
	if(pcRelativeErrs(a)) _addressError(a, 4, "PC-relative read", _aeLate(a, 4, false));
	r[n] = static_cast<int32_t>(readLong(a));
}

// MOV #imm, Rn
inline void Sh2::opMovImm(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(sign8(op & 0xFF));
}

// ---------- 2xxx (group2() dispatches them) ----------

// MOV.B Rm,@Rn
inline void Sh2::opMovBStore(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	writeByte(static_cast<uint32_t>(r[n]), static_cast<uint8_t>(r[m] & 0xFF));
}

// MOV.W Rm,@Rn
inline void Sh2::opMovWStore(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	writeWord(static_cast<uint32_t>(r[n]), static_cast<uint16_t>(r[m] & 0xFFFF));
}

// MOV.L Rm,@Rn
inline void Sh2::opMovLStore(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	writeLong(static_cast<uint32_t>(r[n]), static_cast<uint32_t>(r[m]));
}

// Pre-decrement: the ORIGINAL value of Rm is written. With n==m it has to be
// read before decrementing, otherwise the already decremented pointer is stored.
// MOV.B Rm, @-Rn
inline void Sh2::opMovBStoreDec(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	const uint8_t v = static_cast<uint8_t>(r[m] & 0xFF);
	r[n] = static_cast<int32_t>(static_cast<int32_t>(r[n]) - 1);
	writeByte(static_cast<uint32_t>(r[n]), v);
}

// MOV.W Rm, @-Rn
inline void Sh2::opMovWStoreDec(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	const uint16_t v = static_cast<uint16_t>(r[m] & 0xFFFF);
	r[n] = static_cast<int32_t>(static_cast<int32_t>(r[n]) - 2);
	writeWord(static_cast<uint32_t>(r[n]), v);
}

// MOV.L Rm, @-Rn
inline void Sh2::opMovLStoreDec(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	const uint32_t v = static_cast<uint32_t>(r[m]);
	r[n] = static_cast<int32_t>(static_cast<int32_t>(r[n]) - 4);
	writeLong(static_cast<uint32_t>(r[n]), v);
}

// DIV0S Rm, Rn
inline void Sh2::opDiv0s(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	setFlagQ((static_cast<uint32_t>(r[n]) >> 31) & 1);
	setFlagM((static_cast<uint32_t>(r[m]) >> 31) & 1);
	setFlagT(flagQ() ^ flagM());
}

// TST Rm, Rn
inline void Sh2::opTst(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	setFlagT(((r[n] & r[m]) == 0) ? 1 : 0);
}

// AND Rm,Rn
inline void Sh2::opAnd(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(r[n] & r[m]);
}

// XOR Rm,Rn
inline void Sh2::opXor(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(r[n] ^ r[m]);
}

// OR Rm,Rn
inline void Sh2::opOr(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(r[n] | r[m]);
}

// CMP/STR Rm, Rn (some byte equal)
inline void Sh2::opCmpStr(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	const uint32_t x = static_cast<uint32_t>(r[n]) ^ static_cast<uint32_t>(r[m]);
	const bool hasZero =
		((x & 0xFF000000) == 0) || ((x & 0x00FF0000) == 0) ||
		((x & 0x0000FF00) == 0) || ((x & 0x000000FF) == 0);
	setFlagT(hasZero ? 1 : 0);
}

// XTRCT Rm, Rn
inline void Sh2::opXtrct(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(((static_cast<uint32_t>(r[m]) << 16) & 0xFFFF0000) | ((static_cast<uint32_t>(r[n]) >> 16) & 0xFFFF));
}

// MULU.W Rm, Rn -> MACL (unsigned, 16x16)
inline void Sh2::opMuluW(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	macl = static_cast<int32_t>((static_cast<uint32_t>(r[n]) & 0xFFFF) * (static_cast<uint32_t>(r[m]) & 0xFFFF));
}

// MULS.W Rm, Rn -> MACL (signed, 16x16)
inline void Sh2::opMulsW(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	macl = static_cast<int32_t>((static_cast<int32_t>(static_cast<int16_t>(r[n])) * static_cast<int32_t>(static_cast<int16_t>(r[m]))));
}

// ---------- 3xxx (group3() dispatches them) ----------

// CMP/EQ
inline void Sh2::opCmpEq(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	setFlagT((r[n] == r[m]) ? 1 : 0);
}

// CMP/HS
inline void Sh2::opCmpHs(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	setFlagT(((static_cast<uint32_t>(r[n]) >= static_cast<uint32_t>(r[m])) ? 1 : 0));
}

// CMP/GE
inline void Sh2::opCmpGe(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	setFlagT((r[n] >= r[m]) ? 1 : 0);
}

// DIV1
inline void Sh2::opDiv1(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	div1(m, n);
}

// DMULU.L (unsigned, 64 bits)
inline void Sh2::opDmuluL(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	dmul(n, m, false);
}

// CMP/HI
inline void Sh2::opCmpHi(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	setFlagT(((static_cast<uint32_t>(r[n]) >  static_cast<uint32_t>(r[m])) ? 1 : 0));
}

// CMP/GT
inline void Sh2::opCmpGt(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	setFlagT((r[n] >  r[m]) ? 1 : 0);
}

// SUB
inline void Sh2::opSub(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(r[n] - r[m]);
}

// SUBC
inline void Sh2::opSubc(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	subc(n, m);
}

// SUBV
inline void Sh2::opSubv(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	subv(n, m);
}

// ADD
inline void Sh2::opAdd(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(r[n] + r[m]);
}

// DMULS.L (signed, 64 bits)
inline void Sh2::opDmulsL(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	dmul(n, m, true);
}

// ADDC
inline void Sh2::opAddc(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	addc(n, m);
}

// ADDV
inline void Sh2::opAddv(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	addv(n, m);
}

// ---------- 4xxx (group4() dispatches them) ----------

// LDC (Rn -> control register)
// LDC Rm,SR
inline void Sh2::opLdcSr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	sr = static_cast<uint32_t>(r[n]) & 0x000003F3;
}

// LDC Rm,GBR
inline void Sh2::opLdcGbr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	gbr = static_cast<uint32_t>(r[n]);
}

// LDC Rm,VBR
inline void Sh2::opLdcVbr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	vbr = static_cast<uint32_t>(r[n]);
}

// LDS (Rn -> MACH/MACL/PR)
// LDS Rm,MACH
inline void Sh2::opLdsMach(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	mach = static_cast<int32_t>(r[n]);
}

// LDS Rm,MACL
inline void Sh2::opLdsMacl(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	macl = static_cast<int32_t>(r[n]);
}

// LDS Rm,PR
inline void Sh2::opLdsPr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	pr = static_cast<uint32_t>(r[n]);
}

// STS.L (MACH/MACL/PR -> @-Rn)
// STS.L MACH
inline void Sh2::opStsLMach(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(r[n] - 4); writeLong(static_cast<uint32_t>(r[n]), static_cast<uint32_t>(mach));
}

// STS.L MACL
inline void Sh2::opStsLMacl(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(r[n] - 4); writeLong(static_cast<uint32_t>(r[n]), static_cast<uint32_t>(macl));
}

// STS.L PR
inline void Sh2::opStsLPr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(r[n] - 4); writeLong(static_cast<uint32_t>(r[n]), static_cast<uint32_t>(pr));
}

// STC.L (SR/GBR/VBR -> @-Rn)
// STC.L SR
inline void Sh2::opStcLSr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(r[n] - 4); writeLong(static_cast<uint32_t>(r[n]), sr);
}

// STC.L GBR
inline void Sh2::opStcLGbr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(r[n] - 4); writeLong(static_cast<uint32_t>(r[n]), gbr);
}

// STC.L VBR
inline void Sh2::opStcLVbr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(r[n] - 4); writeLong(static_cast<uint32_t>(r[n]), vbr);
}

// LDS.L (@Rn+ -> MACH/MACL/PR)
inline void Sh2::opLdsLMach(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	mach = static_cast<int32_t>(readLong(static_cast<uint32_t>(r[n]))); r[n] = static_cast<int32_t>(r[n] + 4);
}

// LDS.L (@Rn+ -> MACH/MACL/PR)
inline void Sh2::opLdsLMacl(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	macl = static_cast<int32_t>(readLong(static_cast<uint32_t>(r[n]))); r[n] = static_cast<int32_t>(r[n] + 4);
}

// LDS.L (@Rn+ -> MACH/MACL/PR)
inline void Sh2::opLdsLPr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	pr   = static_cast<uint32_t>(readLong(static_cast<uint32_t>(r[n]))); r[n] = static_cast<int32_t>(r[n] + 4);
}

// LDC.L (@Rn+ -> SR/GBR/VBR)
inline void Sh2::opLdcLSr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	sr  = readLong(static_cast<uint32_t>(r[n])) & 0x000003F3; r[n] = static_cast<int32_t>(r[n] + 4);
}

// LDC.L (@Rn+ -> SR/GBR/VBR)
inline void Sh2::opLdcLGbr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	gbr = readLong(static_cast<uint32_t>(r[n])); r[n] = static_cast<int32_t>(r[n] + 4);
}

// LDC.L (@Rn+ -> SR/GBR/VBR)
inline void Sh2::opLdcLVbr(uint16_t op)
{
	holdInterrupts();
	const int n = (op >> 8) & 0xF;
	vbr = readLong(static_cast<uint32_t>(r[n])); r[n] = static_cast<int32_t>(r[n] + 4);
}

// SHLL Rn
inline void Sh2::opShll(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	shll(n);
}

// SHLR Rn
inline void Sh2::opShlr(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	shlr(n);
}

// ROTL Rn
inline void Sh2::opRotl(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	rotl(n);
}

// ROTR Rn
inline void Sh2::opRotr(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	rotr(n);
}

// SHLL2 Rn
inline void Sh2::opShll2(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(r[n] << 2);
}

// SHLR2 Rn
inline void Sh2::opShlr2(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(static_cast<uint32_t>(r[n]) >> 2);
}

// SHLL8 Rn
inline void Sh2::opShll8(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(r[n] << 8);
}

// SHLR8 Rn
inline void Sh2::opShlr8(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(static_cast<uint32_t>(r[n]) >> 8);
}

// SHLL16 Rn
inline void Sh2::opShll16(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(r[n] << 16);
}

// SHLR16 Rn
inline void Sh2::opShlr16(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(static_cast<uint32_t>(r[n]) >> 16);
}

// SHAL Rn
inline void Sh2::opShal(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	shal(n);
}

// SHAR Rn
inline void Sh2::opShar(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	shar(n);
}

// ROTCL Rn
inline void Sh2::opRotcl(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	rotcl(n);
}

// ROTCR Rn
inline void Sh2::opRotcr(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	rotcr(n);
}

// DT Rn
inline void Sh2::opDt(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	r[n] = static_cast<int32_t>(r[n] - 1);
	setFlagT((r[n] == 0) ? 1 : 0);
}

// CMP/PZ Rn
inline void Sh2::opCmpPz(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	setFlagT((r[n] >= 0) ? 1 : 0);
}

// CMP/PL Rn
inline void Sh2::opCmpPl(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	setFlagT((r[n] >  0) ? 1 : 0);
}

// JSR @Rn (saves the return address in PR)
inline void Sh2::opJsr(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	pr = static_cast<uint32_t>(static_cast<uint32_t>(pc) + 2);
	jumpDelayed(static_cast<uint32_t>(r[n]));
}

// JMP @Rn
inline void Sh2::opJmp(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	jumpDelayed(static_cast<uint32_t>(r[n]));
}

// TAS.B @Rn
inline void Sh2::opTasB(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	tas(n);
}

// MAC.W @Rm+,@Rn+
inline void Sh2::opMacW(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	macWord(n, m);
}

// ---------- 6xxx (group6() dispatches them) ----------

// MOV.B @Rm,Rn
inline void Sh2::opMovBLoad(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(static_cast<int8_t>(readByte(static_cast<uint32_t>(r[m]))));
}

// MOV.W @Rm,Rn
inline void Sh2::opMovWLoad(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(static_cast<int16_t>(readWord(static_cast<uint32_t>(r[m]))));
}

// MOV.L @Rm,Rn
inline void Sh2::opMovLLoad(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(readLong(static_cast<uint32_t>(r[m])));
}

// MOV Rm,Rn
inline void Sh2::opMov(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = r[m];
}

// Post-increment: if n==m the register is left with the data read, it is NOT
// incremented (the data overwrites the pointer). It is the SH-2's rule.
// MOV.B @Rm+, Rn
inline void Sh2::opMovBLoadInc(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(static_cast<int8_t>(readByte(static_cast<uint32_t>(r[m]))));
	if(n != m) r[m] = static_cast<int32_t>(r[m] + 1);
}

// MOV.W @Rm+, Rn
inline void Sh2::opMovWLoadInc(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(static_cast<int16_t>(readWord(static_cast<uint32_t>(r[m]))));
	if(n != m) r[m] = static_cast<int32_t>(r[m] + 2);
}

// MOV.L @Rm+, Rn
inline void Sh2::opMovLLoadInc(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(readLong(static_cast<uint32_t>(r[m])));
	if(n != m) r[m] = static_cast<int32_t>(r[m] + 4);
}

// NOT Rm,Rn
inline void Sh2::opNot(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(~r[m]);
}

// SWAP.B Rm,Rn
inline void Sh2::opSwapB(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(((static_cast<uint32_t>(r[m]) & 0xFFFF0000) | ((static_cast<uint32_t>(r[m]) & 0xFF) << 8) | ((static_cast<uint32_t>(r[m]) >> 8) & 0xFF)));
}

// SWAP.W Rm,Rn
inline void Sh2::opSwapW(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(((static_cast<uint32_t>(r[m]) << 16) | ((static_cast<uint32_t>(r[m]) >> 16) & 0xFFFF)));
}

// NEGC Rm,Rn
inline void Sh2::opNegc(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	negc(n, m);
}

// NEG Rm,Rn
inline void Sh2::opNeg(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(0 - r[m]);
}

// EXTU.B
inline void Sh2::opExtuB(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = r[m] & 0xFF;
}

// EXTU.W
inline void Sh2::opExtuW(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = r[m] & 0xFFFF;
}

// EXTS.B
inline void Sh2::opExtsB(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(static_cast<int8_t>(r[m]));
}

// EXTS.W
inline void Sh2::opExtsW(uint16_t op)
{
	const int n = (op >> 8) & 0xF;
	const int m = (op >> 4) & 0xF;
	r[n] = static_cast<int32_t>(static_cast<int16_t>(r[m]));
}

// ---------- 8xxx (group8() dispatches them) ----------

// MOV.B R0, @(disp,Rn)
inline void Sh2::opMovBStoreDispR0(uint16_t op)
{
	const int m = (op >> 4) & 0xF;
	writeByte((static_cast<uint32_t>(r[m]) + (op & 0xF)) & 0xFFFFFFFF, static_cast<uint8_t>(r[0] & 0xFF));
}

// MOV.W R0, @(disp,Rn)
inline void Sh2::opMovWStoreDispR0(uint16_t op)
{
	const int m = (op >> 4) & 0xF;
	writeWord((static_cast<uint32_t>(r[m]) + ((op & 0xF) << 1)) & 0xFFFFFFFF, static_cast<uint16_t>(r[0] & 0xFFFF));
}

// MOV.B @(disp,Rm), R0 (signed)
inline void Sh2::opMovBLoadDispR0(uint16_t op)
{
	const int m = (op >> 4) & 0xF;
	r[0] = static_cast<int32_t>(static_cast<int8_t>(readByte((static_cast<uint32_t>(r[m]) + (op & 0xF)) & 0xFFFFFFFF)));
}

// MOV.W @(disp,Rm), R0 (signed)
inline void Sh2::opMovWLoadDispR0(uint16_t op)
{
	const int m = (op >> 4) & 0xF;
	r[0] = static_cast<int32_t>(static_cast<int16_t>(readWord((static_cast<uint32_t>(r[m]) + ((op & 0xF) << 1)) & 0xFFFFFFFF)));
}

// CMP/EQ #imm, R0
inline void Sh2::opCmpEqImm(uint16_t op)
{
	setFlagT((r[0] == static_cast<int32_t>(sign8(op & 0xFF))) ? 1 : 0);
}

// The 4 conditionals cost MORE when they take the branch (SH7604:
// BT/BF 3 versus 1, BT/S and BF/S 2 versus 1). The SH2_CYCLES table has the
// "does not branch" case; the extra is added here, which is where the T flag is known.
// BT disp (no delay slot)
inline void Sh2::opBt(uint16_t op)
{
	if(flagT())
	{
		pc = ((static_cast<uint32_t>(pc) + 2) + (static_cast<uint32_t>(sign8(op & 0xFF)) << 1)) & 0xFFFFFFFF;
		cycles += SH2_EXTRA_JUMP;
	}
}

// BF disp
inline void Sh2::opBf(uint16_t op)
{
	if(!flagT())
	{
		pc = ((static_cast<uint32_t>(pc) + 2) + (static_cast<uint32_t>(sign8(op & 0xFF)) << 1)) & 0xFFFFFFFF;
		cycles += SH2_EXTRA_JUMP;
	}
}

// BT/S disp (with delay slot)
inline void Sh2::opBtS(uint16_t op)
{
	if(flagT())
	{
		jumpDelayed(((static_cast<uint32_t>(pc) + 2) + (static_cast<uint32_t>(sign8(op & 0xFF)) << 1)) & 0xFFFFFFFF);
		cycles += SH2_EXTRA_JUMP_S;
	}
}

// BF/S disp
inline void Sh2::opBfS(uint16_t op)
{
	if(!flagT())
	{
		jumpDelayed(((static_cast<uint32_t>(pc) + 2) + (static_cast<uint32_t>(sign8(op & 0xFF)) << 1)) & 0xFFFFFFFF);
		cycles += SH2_EXTRA_JUMP_S;
	}
}

// ---------- Cxxx (groupC() dispatches them) ----------

// MOV.B R0,@(disp,GBR)
inline void Sh2::opMovBStoreGbr(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	this->writeByte(static_cast<uint32_t>(this->gbr + imm), this->r[0] & 0xFF);
}

// MOV.W
inline void Sh2::opMovWStoreGbr(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	this->writeWord(static_cast<uint32_t>(this->gbr + (imm << 1)), this->r[0] & 0xFFFF);
}

// MOV.L
inline void Sh2::opMovLStoreGbr(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	this->writeLong(static_cast<uint32_t>(this->gbr + (imm << 2)), static_cast<uint32_t>(this->r[0]));
}

// TRAPA #imm
inline void Sh2::opTrapa(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	this->trapa(imm);
}

// MOV.B @(disp,GBR),R0
inline void Sh2::opMovBLoadGbr(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	this->r[0] = static_cast<int32_t>(static_cast<int8_t>(this->readByte(static_cast<uint32_t>(this->gbr + imm))));
}

// MOV.W
inline void Sh2::opMovWLoadGbr(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	this->r[0] = static_cast<int32_t>(static_cast<int16_t>(this->readWord(static_cast<uint32_t>(this->gbr + (imm << 1)))));
}

// MOV.L
inline void Sh2::opMovLLoadGbr(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	this->r[0] = static_cast<int32_t>(this->readLong(static_cast<uint32_t>(this->gbr + (imm << 2))));
}

// MOVA @(disp,PC), R0
inline void Sh2::opMova(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	this->r[0] = static_cast<int32_t>(static_cast<uint32_t>((this->pc + 2) & 0xFFFFFFFC) + (imm << 2));
}

// TST #imm,R0
inline void Sh2::opTstImm(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	this->setFlagT(((this->r[0] & imm) == 0) ? true : false);
}

// AND #imm,R0
inline void Sh2::opAndImm(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	this->r[0] = static_cast<int32_t>(this->r[0] & imm);
}

// XOR #imm,R0
inline void Sh2::opXorImm(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	this->r[0] = static_cast<int32_t>(this->r[0] ^ imm);
}

// OR #imm,R0
inline void Sh2::opOrImm(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	this->r[0] = static_cast<int32_t>(this->r[0] | imm);
}

// TST.B #imm, @(R0,GBR)
inline void Sh2::opTstB(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	this->setFlagT(((this->readByte(static_cast<uint32_t>(this->r[0] + this->gbr)) & imm) == 0) ? true : false);
}

// AND.B #imm, @(R0,GBR)
inline void Sh2::opAndB(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	const uint32_t d = static_cast<uint32_t>(this->r[0] + this->gbr);
	this->writeByte(d, this->readByte(d) & imm);
}

// XOR.B #imm, @(R0,GBR)
inline void Sh2::opXorB(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	const uint32_t d = static_cast<uint32_t>(this->r[0] + this->gbr);
	this->writeByte(d, this->readByte(d) ^ imm);
}

// OR.B #imm, @(R0,GBR)
inline void Sh2::opOrB(uint16_t op)
{
	const uint8_t imm = op & 0xFF;
	const uint32_t d = static_cast<uint32_t>(this->r[0] + this->gbr);
	this->writeByte(d, this->readByte(d) | imm);
}

}
