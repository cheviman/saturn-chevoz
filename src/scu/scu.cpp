/**
 *    Name:         scu.cpp
 *    Description:  Ported from htmlsaturn (comments kept).
 *    Version:      0.2.3
 *    Created:      17-11-2026
 *    Modified:     27-12-2026 (#353: the data RAM port counts across its pages, and the DSP DMA reads work RAM-H a long word at any add), 21-12-2026 (#240: a DSP DMA count of 00H moves 100H long words; #241: the DMA to program RAM)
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

// ==== chunk scu_00 ====
ScuDspEngine::ScuDspEngine()
{
	// Program RAM: 256 32-bit words (the game's microprogram).
	// (Initialized by reset() called below)

	// Data RAM: 4 banks (CT0..CT3) of 64 32-bit words.
	// (Initialized by reset() called below)

	// SCU bus callbacks (bus.js injects them). No-op by default.
	this->readLong = [](std::uint32_t) -> std::uint32_t { return 0; }; //? with no bus connected, it reads 0
	this->writeLong = [](std::uint32_t, std::uint32_t) -> void {};
	this->writeWord = [](std::uint32_t, std::uint16_t) -> void {};

	// Optional callback for the end-of-program IRQ (ENDI).
	this->onFinish = nullptr;

	// Optional observer of every command executed (cheviman/saturn-fullset#49).
	this->stepHook = nullptr;

	this->reset();
}

void ScuDspEngine::connectBus(std::function<std::uint32_t(std::uint32_t)> readLong, std::function<void(std::uint32_t, std::uint32_t)> writeLong,
	std::function<void(std::uint32_t, std::uint16_t)> writeWord)
{
	if (readLong)
		this->readLong = readLong;
	if (writeLong)
		this->writeLong = writeLong;
	if (writeWord)
		this->writeWord = writeWord;
}

void ScuDspEngine::reset()
{
	this->programRam.fill(0);
	for (int b = 0; b < 4; b++)
		this->md[b].fill(0);

	this->pcp = 0;                 // Program Control Port (u32, source of truth for the flags)
	this->pc = 0;                  // program counter (0..255)
	this->top = 0;                 // loop top address (for BTM)
	this->lop = 0;                 // loop counter
	this->jmpaddr = -1;            // -1 == no pending jump (0xFFFFFFFF in C)
	this->delayed = false;         // handling of the jumps' delay slot

	this->dataRamPage = 0;         // page selected by the Data RAM Address Port
	this->dataRamReadAddress = 0;  // offset within the page

	this->ct = {0, 0, 0, 0};       // pointers of each Data RAM bank (0..63)

	this->rx = 0;                  // multiplier X register (s32)
	this->ry = 0;                  // multiplier Y register (s32)

	// 48-bit registers (BigInt, signed).
	this->ac = 0;                  // accumulator (ALU input)
	this->p = 0;                   // P register (product/ALU operand)
	this->alu = 0;                 // ALU output
	this->mul = 0;                 // multiplier output (RX*RY)

	// CT auto-increment flags used by the MC0..MC3 sources.
	this->incFlg = {false, false, false, false};

	// The DMA's external addresses. reset() left them out, so each engine started with whatever its memory held and
	// two runs of a program that reads one before writing it could differ (tests/scu/step_hook.cpp found it, cheviman/saturn-fullset#49).
	//? What they hold after a reset on the console is not known: 0 here, so the emulator is deterministic.
	this->ra0 = 0;
	this->wa0 = 0;

	this->at = 0;
	this->dmaEnd = 0;
	this->dmaCycles = 0;
}

bool ScuDspEngine::_bit(int b)
{
	return (static_cast<uint32_t>(this->pcp) >> b) & 1;
}

void ScuDspEngine::_setBit(int b, bool v)
{
	if (v)
		this->pcp = static_cast<uint32_t>(this->pcp | (1 << b));
	else
		this->pcp = static_cast<uint32_t>(this->pcp & ~(1 << b));
}

bool ScuDspEngine::executing() const
{
	return ((static_cast<uint32_t>(this->pcp) >> PCP_EX) & 1) == 1;
}

bool ScuDspEngine::flagZ() const
{
	return (static_cast<uint32_t>(this->pcp) >> PCP_Z) & 1;
}

bool ScuDspEngine::flagS() const
{
	return (static_cast<uint32_t>(this->pcp) >> PCP_S) & 1;
}

bool ScuDspEngine::flagC() const
{
	return (static_cast<uint32_t>(this->pcp) >> PCP_C) & 1;
}

bool ScuDspEngine::flagT0() const
{
	return (static_cast<uint32_t>(this->pcp) >> PCP_T0) & 1;
}

// T0 is set by a DMA of the DSP's in flight, which has its end's cycle (dmaEnd, #224), and by a DMA command waiting for
// the SCU's DMA engine (step), which has none: a running program with T0 at 1 and no end is one on standby (#250).
bool ScuDspEngine::dmaWaiting() const
{
	return this->executing() && this->flagT0() && this->dmaEnd == 0;
}

void ScuDspEngine::writeRegister(std::uint32_t offset, std::uint32_t value)
{
	value = static_cast<uint32_t>(value);
	switch (offset & 0xFF)
	{
		case 0x80: // Program Control Port
			this->_writeControl(value);
			break;
		case 0x84: // Program RAM Data Port (loads one microprogram word)
			this->_writeProgram(value);
			break;
		case 0x88: // Data RAM Address Port (selects page + offset)
			this->dataRamPage = (value >> 6) & 3;
			this->dataRamReadAddress = value & 0x3F;
			break;
		case 0x8C: // Data RAM Data Port (writes into the selected data RAM)
			this->_writeDataDataRam(value);
			break;
		default:
			//? unrecognized control offset; bus.js should not route it here
			break;
	}
}

std::uint32_t ScuDspEngine::readRegister(std::uint32_t offset)
{
	switch (offset & 0xFF)
	{
		case 0x80: // Program Control Port
		{
			// Yabause exposes only these bits on read.
			std::uint32_t v = static_cast<uint32_t>(this->pcp & 0x00FD00FF);
			// READING THIS PORT CLEARS THE V FLAG. On hardware, a read of the
			// program control port of the DSP (address 25FE0080H) also resets
			// the V flag (overflow flag), so the flag cannot be sampled while
			// the DSP is running. Easy to miss: nothing in the port's bit
			// description mentions it; the read itself is what causes it.
			// The value returned is the one from BEFORE clearing, which is the
			// same treatment EXLTFG/EXSYFG of TVSTAT already get in bus.js:
			// whoever reads learns about the overflow once, and the second read
			// already gives 0.
			this->_setBit(PCP_V, false);
			//? Also, polling this port while the DSP runs "may" keep its end interrupt
			//? factor from coming up. That is not modeled:
			//? it is a "may", that is a hardware race with no published condition, and
			//? making up a deterministic rule for it would be worse than not having one.
			return v;
		}
		case 0x8C: // Data RAM Data Port
			return this->_readDataDataRam();
		default:
			//? only 0x80 and 0x8C are readable on the hardware
			return 0;
	}
}

std::uint32_t ScuDspEngine::peekRegister(std::uint32_t offset) const
{
	switch (offset & 0xFF)
	{
		case 0x80: return static_cast<uint32_t>(this->pcp & 0x00FD00FF);   // readRegister's, V not cleared
		case 0x8C: return this->executing() ? 0 : static_cast<std::uint32_t>(this->md[this->dataRamPage][this->dataRamReadAddress & 0x3F]);
		default: return 0;
	}
}

void ScuDspEngine::_writeControl(std::uint32_t val)
{
	// Only certain bits are writable; the rest are preserved.
	//   writable (val & 0x060380FF): P, LE, EX, ES, EP, PR
	//   preserved (pcp & 0x00F80000): V, C, Z, S, T0
	// E (bit 18) is cleared by a write of 0 to it (#181): the Saturn technical bulletin No. 26 (SCU) has the CPU
	// set 0 to E when it activates the DSP, since with E at 1 an ENDI raises no interrupt. Keeping E on every write,
	// as htmlsaturn's scu.js does, let only the first ENDI interrupt: Sonic R writes 0 to the port before each
	// program and hung after its first one. A write of 1 leaves E as it was.
	//? whether a write of 1 sets E: the SCU User's Manual's entry for E (3.3, p. 52) is missing from our copy
	const std::uint32_t keptE = (val & (1u << PCP_E)) != 0 ? (this->pcp & (1u << PCP_E)) : 0u;
	// A DMA command's wait for the SCU's DMA engine ends with a write (#250): T0 is not kept then, the program goes on
	// from where the write leaves it, and a run still at the command waits again (system_bus.cpp runs it after the write).
	// T0 of a DMA in flight stays: it is read only (p. 51) and the transfer goes on.
	//? What the console does with a DMA command on standby when the port is written is not known.
	const std::uint32_t kept = this->dmaEnd != 0 ? 0x00F80000u : 0x00F80000u & ~(1u << PCP_T0);
	this->pcp = static_cast<uint32_t>((this->pcp & kept) | keptE | (val & 0x060380FF));

	if (this->_bit(PCP_LE))
	{
		// Load the program counter with the P field (bits 0..7).
		this->pc = this->pcp & 0xFF;
	}
}

void ScuDspEngine::_writeProgram(std::uint32_t val)
{
	this->programRam[this->pc] = static_cast<uint32_t>(val);
	this->pc = (this->pc + 1) & 0xFF;
	// Reflect the new PC in the P field of the control port.
	this->pcp = static_cast<uint32_t>((this->pcp & ~0xFF) | (this->pc & 0xFF));
}
// ==== chunk scu_01 ====
void ScuDspEngine::_writeDataDataRam(std::uint32_t val)
{
	// Only allowed while the DSP is NOT executing.
	if (!this->executing())
	{
		this->md[this->dataRamPage][this->dataRamReadAddress & 0x3F] = static_cast<std::uint32_t>(val);
		this->_countDataRamAddress();
	}
}

// The address port's RA7-0 is one address: bits 7-6 the page, 5-0 the word in it (SCU User's Manual, Figure 3.16 and
// Table 3.5, p. 53; RA7-0 in the register map), and it counts up 1 on each access to the data port (p. 54; Figure
// 2.20, p. 37), so it goes on from the end of a page into the next. X-Men vs. Street Fighter writes 256 words from
// address 0: with the count held in its page, page 1 was never written, and its palettes, which the program makes
// with that table, came out black (#353).
//? What follows 0FFH isn't on a page: taken to be 00H, as an 8-bit address.
void ScuDspEngine::_countDataRamAddress()
{
	this->dataRamReadAddress = (this->dataRamReadAddress + 1) & 0x3F;
	if(this->dataRamReadAddress == 0) this->dataRamPage = (this->dataRamPage + 1) & 3;
}

//ok, 15-07-2026 - read of Data RAM through the Data Ram Data Port
std::uint32_t ScuDspEngine::_readDataDataRam()
{
	if (!this->executing())
	{
		const std::uint32_t v = this->md[this->dataRamPage][this->dataRamReadAddress & 0x3F];
		this->_countDataRamAddress();
		return static_cast<std::uint32_t>(v);
	}
	return 0;
}

// ------------------------------------------------------------------
//  Internal buses: sources (readgensrc) and destinations (writed1busdest,
//  writeloadimdest) of the DSP.
// ------------------------------------------------------------------

//ok, 15-07-2026 - reads a generic source (MD0..MC3, ALL, ALH). Returns u32.
std::uint32_t ScuDspEngine::_readSource(std::uint32_t num)
{
	if (num <= 7)
	{
		const std::uint32_t bank = num & 3;
		// num 4..7 == MC0..MC3: flags auto-increment of the CT pointer.
		this->incFlg[bank] |= (num >> 2) & 1;
		return static_cast<std::uint32_t>(this->md[bank][this->ct[bank] & 0x3F]);
	}
	if (num == 0x9) // ALL: low part (32 bits) of the ALU
		return static_cast<std::uint32_t>(this->alu & SCU_MASK32);
	if (num == 0xA) // ALH: bits 16..47 of the ALU
		return static_cast<std::uint32_t>((this->alu & SCU_MASK_MH) >> 16 & SCU_MASK32);
	return 0; //? other sources not defined by the ISA
}

//ok, 15-07-2026 - D1 bus destination (MOV [s],[d] / MOV SImm,[d])
void ScuDspEngine::_writeD1(std::uint32_t num, std::uint32_t val)
{
	switch (num)
	{
		case 0x0: // MC0 (with auto-increment)
		case 0x1: // MC1
		case 0x2: // MC2
		case 0x3: // MC3
			this->md[num][this->ct[num] & 0x3F] = static_cast<std::uint32_t>(val);
			this->ct[num] = (this->ct[num] + 1) & 0x3F;
			return;
		case 0x4: // RX
			this->rx = static_cast<std::int32_t>(val);
			return;
		case 0x5: // P (sign extension from 32 to 48 bits)
			this->p = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(val)));
			return;
		case 0x6: // RA0
			this->ra0 = static_cast<std::uint32_t>(val);
			return;
		case 0x7: // WA0
			this->wa0 = static_cast<std::uint32_t>(val);
			return;
		case 0xA: // LOP
			this->lop = val & 0xFFFF;
			return;
		case 0xB: // TOP
			this->top = val & 0xFF;
			return;
		case 0xC: // CT0
			this->ct[0] = val & 0x3F; //? the HW stores u8; we mask to 6 bits
			return;
		case 0xD: // CT1
			this->ct[1] = val & 0x3F;
			return;
		case 0xE: // CT2
			this->ct[2] = val & 0x3F;
			return;
		case 0xF: // CT3
			this->ct[3] = val & 0x3F;
			return;
		default:
			return;
	}
}

//ok, 15-07-2026 - MVI (load immediate) destination. val already comes sign-extended.
void ScuDspEngine::_writeLoadImm(std::uint32_t num, std::uint32_t val)
{
	switch (num)
	{
		case 0x0: // MC0
		case 0x1: // MC1
		case 0x2: // MC2
		case 0x3: // MC3
			this->md[num][this->ct[num] & 0x3F] = static_cast<std::uint32_t>(val);
			this->ct[num] = (this->ct[num] + 1) & 0x3F;
			return;
		case 0x4: // RX
			this->rx = static_cast<std::int32_t>(val);
			return;
		case 0x5: // PL
			this->p = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(val)));
			return;
		case 0x6: // RA0
			this->ra0 = static_cast<std::uint32_t>(val & 0x1FFFFFF);
			return;
		case 0x7: // WA0
			this->wa0 = static_cast<std::uint32_t>(val & 0x1FFFFFF);
			return;
		case 0xA: // LOP
			this->lop = val & 0xFFFF;
			return;
		case 0xC: // PC -> TOP, jumps to val
			this->top = (this->pc + 1) & 0xFF;
			this->jmpaddr = static_cast<std::int32_t>(val & 0xFF);
			this->delayed = false;
			return;
		default:
			return;
	}
}

// ------------------------------------------------------------------
//  Execution core
// ------------------------------------------------------------------

//ok, 15-07-2026 - executes up to maxSteps instructions while EX is active
void ScuDspEngine::execute(int maxSteps)
{
	if (maxSteps == 0) //? PORT: JS default 0x10000 if undefined; C++ has no undefined, using 0 as sentinel for "no limit" or caller passes 0x10000. Actually header says void execute(int maxSteps). JS: if (maxSteps === undefined) maxSteps = 0x10000.
		maxSteps = 0x10000;
	int n = 0;
	while (this->executing() && n < maxSteps)
	{
		this->step();
		// A DMA command waiting for the SCU's DMA engine (#250): the bus runs the program again when it is free.
		if (this->dmaWaiting())
			break;
		n++;
	}
}

// The other commands' bits 31-28: END and ENDI 1111 (Figure 4.12, p. 156); LPS 1110 with bit 27 (Figure 4.11, p. 153)
static constexpr std::uint32_t DSP_CMD_END = 0xF;
static constexpr std::uint32_t DSP_LPS_MASK = 0xF8000000u;
static constexpr std::uint32_t DSP_LPS = 0xE8000000u;

// A DMA command: bits 31-30 11 (the other commands) and 29-28 00 (SCU User's Manual 4.5, Figures 4.8-4.9, p. 132)
static constexpr std::uint32_t DSP_CMD_SHIFT = 28;
static constexpr std::uint32_t DSP_CMD_DMA = 0xC;

// The T0 of a DMA in flight falls at its end (Table 4.6, p. 87)
static void dspDmaEnded(ScuDspEngine& e, std::int64_t now)
{
	if (e.dmaEnd != 0 && e.dmaEnd <= now)
	{
		e.dmaEnd = 0;
		e._setBit(PCP_T0, false);
	}
}

// What the command at the PC takes. LPS "repeats the next step" LOP + 1 times (p. 155): it is one command, and only the
// repeated one is run again. The native comes back through LPS for each repeat, so those passes take no time and the
// last one, with LOP at 0, is the one counted.
static std::int64_t dspCommandCycles(const ScuDspEngine& e)
{
	return (e.programRam[e.pc] & DSP_LPS_MASK) == DSP_LPS && e.lop != 0 ? 0 : DSP_STEP_CYCLES;
}

//ok, 26-12-2026 - one command on the clock, if it has ended by `now` (#224)
// A DMA command with the DSP's own DMA still in flight waits for its end.
//? No page says what a second DMA command does while T0 is set: one channel (1.1: four in all, levels 2-0 and the
//? DSP's), so it waits.
bool ScuDspEngine::_clockedStep(std::int64_t now)
{
	if (!this->executing())
		return false;
	dspDmaEnded(*this, this->at);
	if (this->dmaEnd != 0 && (this->programRam[this->pc] >> DSP_CMD_SHIFT) == DSP_CMD_DMA)
	{
		if (this->dmaEnd > now)
			return false;
		this->at = this->dmaEnd;
		dspDmaEnded(*this, this->at);
	}
	const std::int64_t cost = dspCommandCycles(*this);
	if (this->at + cost > now)
		return false;
	this->dmaCycles = 0;
	this->step();
	// Waiting for the SCU's DMA engine: the command has not run, and no time of the DSP's passes (#250).
	if (this->dmaWaiting())
		return false;
	this->at += cost;
	if (this->dmaCycles != 0)
	{
		this->_setBit(PCP_T0, true);
		this->dmaEnd = this->at + this->dmaCycles;
	}
	return true;
}

// A program with no END runs on, its PC going round the program RAM, until the CPU stops it: nothing caps it.
void ScuDspEngine::advance(std::int64_t now)
{
	while (this->_clockedStep(now))
	{
	}
	dspDmaEnded(*this, now);
}

// A copy of the engine runs ahead to the next command that is seen outside it: up to there the program depends on
// nothing outside (the CPU's writes to the ports set the time again), so the cycle is exact.
std::int64_t ScuDspEngine::nextEffect(int maxSteps) const
{
	const std::int64_t dma = this->dmaEnd != 0 ? this->dmaEnd : INT64_MAX;
	if (!this->executing() || this->dmaWaiting())
		return dma;
	ScuDspEngine ahead = *this;
	ahead.stepHook = nullptr;
	for (int n = 0; n < maxSteps; n++)
	{
		const std::uint32_t kind = ahead.programRam[ahead.pc] >> DSP_CMD_SHIFT;
		if (kind == DSP_CMD_DMA)
		{
			const std::int64_t start = ahead.dmaEnd > ahead.at ? ahead.dmaEnd : ahead.at;
			return std::min(dma, start + DSP_STEP_CYCLES);
		}
		if (kind == DSP_CMD_END)
			return std::min(dma, ahead.at + DSP_STEP_CYCLES);
		ahead._clockedStep(INT64_MAX);
	}
	return std::min(dma, ahead.at);
}

//ok, 28-11-2026 - executes exactly one VLIW instruction of the microprogram (the ALU only for operation commands, #20)
void ScuDspEngine::step()
{
	if (!this->executing())
		return;

	const std::uint32_t instruction = static_cast<std::uint32_t>(this->programRam[this->pc]);

	// A DMA command waits while the SCU's DMA engine makes its levels' transfers (#250). The DSP's DMA is a channel
	// of the same controller as levels 2-0 (SCU User's Manual 1.1, pp. 2-3: "total 4 channel DMA transfer"), DSTA
	// has a standby flag for it (Figure 3.13, pp. 48-49), and the engine already runs its transfers one at a time in
	// the order they started (system_bus.cpp, #126): the DSP's goes behind the ones it finds. The boot ROM 1.003 needs
	// it: it starts a level 0 of 64 KB from work RAM-H into VDP1 VRAM, and 64 cycles later a DSP program whose DMA
	// copies that VRAM into sound RAM, the buffer its power-on sound loops; made at once, the copy read the VRAM
	// before the level wrote it and the sound's first lap, 1.88 to 3.01 s, was silent, where Mednafen plays it.
	// The command is issued and waits: T0 is set, and the program stays at the command. The observer sees
	// it once, when it runs.
	//? Where the DSP's channel stands among the levels' priorities (2 over 1 over 0, 3.2, p. 41) is not given: the
	//? engine's order is #126's //?. On the console the DSP runs on while its DMA waits (a JMP T0 loop); here it stops
	//? at the command (#255). The console decides (a level 0 into VRAM and a DSP DMA reading it back at once).
	if ((instruction >> DSP_CMD_SHIFT) == DSP_CMD_DMA && this->dmaBusy && this->dmaBusy())
	{
		this->_setBit(PCP_T0, true);
		return;
	}

	// The observer sees the DSP as the command finds it (cheviman/saturn-fullset#49).
	if (this->stepHook != nullptr)
		this->stepHook(*this, this->pc, instruction);

	this->incFlg[0] = false;
	this->incFlg[1] = false;
	this->incFlg[2] = false;
	this->incFlg[3] = false;

	switch (static_cast<std::uint32_t>(instruction) >> 30)
	{
		case 0x0: // Operation Commands (ALU + X/Y/D1 buses)
			// Only an operation command has an ALU field: SCU User's Manual (ST-097-R5, third
			// version), 4.5, Figure 4.5 p. 92 gives bits 31-30 = 00 and ALU control in 29-26.
			// In the other formats those bits are other fields: MVI's destination (Figures
			// 4.6-4.7 p. 120), DMA's (4.8-4.9 p. 132), JMP's 1101 + status (4.10 p. 141),
			// BTM/LPS's 1110 + MOD (4.11 p. 153), END/ENDI's (4.12 p. 156). The command pages
			// say the same: every JMP's flag line is "No change" (pp. 142-152), LPS's names
			// only LOP (p. 155), END's only EX (p. 157), MVI's only its destination (from p.
			// 121). Running the ALU on every word (htmlsaturn's scu.js:407, ported here) gave JMP
			// an ADD, MVI to RA0 an AD2, BTM an SR and LPS an SL, each writing Z/S/C before
			// the command ran, so a conditional JMP or MVI tested AC+P instead of the last
			// operation's flags (#20). MAME, Mednafen, Yabause and Kronos run it only here.
			// The ALU runs before the buses, which read its latch (the D1 bus's ALU source).
			//? No console has run #20's jmp_z and its control yet: the manual's formats and
			// the four emulators agree, the hardware hasn't been asked.
			this->_executeAlu(instruction);
			this->_executeOperation(instruction);
			break;
		case 0x2: // Load Immediate Commands (MVI)
			this->_executeLoadImm(instruction);
			break;
		case 0x3: // Other (DMA / JMP / LOOP / END)
			this->_executeOthers(instruction);
			break;
		default:
			//? invalid DSP opcode
			break;
	}

	// The multiplier is updated every cycle with the current RX/RY, both two's complement (scu.h, #196).
	this->mul = static_cast<std::uint64_t>(static_cast<std::int64_t>(this->rx) * static_cast<std::int64_t>(this->ry));

	this->pc = (this->pc + 1) & 0xFF;

	// Handling of the delayed jump (1 delay slot).
	if (this->jmpaddr != -1)
	{
		if (this->delayed)
		{
			this->pc = static_cast<std::uint32_t>(this->jmpaddr & 0xFF);
			this->jmpaddr = -1;
		}
		else
		{
			this->delayed = true;
		}
	}
}

//ok, 15-07-2026 - ALU commands (bits 26..29 of the instruction)
void ScuDspEngine::_executeAlu(std::uint32_t inst)
{
	const std::uint32_t op = (inst >> 26) & 0xF;
	const std::uint64_t acLu = this->ac & SCU_MASK32;      // low part (unsigned 32) of AC
	const std::uint64_t acHi = this->ac & SCU_UPPER16;     // bits 32..47 of AC (preserved)
	const std::uint64_t pLu = this->p & SCU_MASK32;        // low part of P

	std::uint64_t low;

	switch (op)
	{
		case 0x0: // NOP: AC passes as is to the ALU (low part only)
			this->alu = acLu;
			break;

		case 0x1: // AND
			low = (acLu & pLu);
			this->alu = low | acHi;
			this->_fixZS32(static_cast<std::uint32_t>(low));
			this->_setBit(PCP_C, false);
			break;

		case 0x2: // OR
			low = (acLu | pLu);
			this->alu = low | acHi;
			this->_fixZS32(static_cast<std::uint32_t>(low));
			this->_setBit(PCP_C, false);
			break;

		case 0x3: // XOR
			low = (acLu ^ pLu);
			this->alu = low | acHi;
			this->_fixZS32(static_cast<std::uint32_t>(low));
			this->_setBit(PCP_C, false);
			break;

		case 0x4: // ADD
		{
			const std::uint64_t sum = acLu + pLu;
			low = sum & SCU_MASK32;
			this->alu = low | acHi;
			this->_fixZS32(static_cast<std::uint32_t>(low));
			// carry = bit 32 of the unsigned sum
			this->_setBit(PCP_C, (sum & 0x100000000ULL) != 0ULL);
			break;
		}

		case 0x5: // SUB
		{
			const std::int64_t remaining = static_cast<std::int64_t>(acLu) - static_cast<std::int64_t>(pLu); // BigInt: it can be negative
			low = static_cast<std::uint64_t>(remaining) & SCU_MASK32;
			this->alu = low | acHi;
			this->_fixZS32(static_cast<std::uint32_t>(low));
			// carry if there was a borrow (AC.L < P.L)
			this->_setBit(PCP_C, acLu < pLu);
			break;
		}

		case 0x6: // AD2 (full 48-bit addition)
		{
			// The result is 48 bits, [ACH][ACL] + [PH][PL] (AD2, p. 97), and Z is "1 when operation result is 0":
			// the sum is cut to 48 bits before Z. AC and P can hold a value sign-extended past bit 47 (MOV [s],A and
			// MOV [s],P, the signed product, #196) or cut at bit 47 (the other ALU results): a 48-bit AC of -16 and
			// a P of 16 gave 1000000000000H, Z 0, where the register holds 0.
			this->alu = (this->ac + this->p) & SCU_MASK48;
			this->_setBit(PCP_Z, this->alu == 0ULL);
			this->_setBit(PCP_S, (this->alu & SCU_BIT47) != 0ULL);
			const std::uint64_t carry = ((this->ac & SCU_MASK48) + (this->p & SCU_MASK48)) & SCU_BIT48;
			this->_setBit(PCP_C, carry != 0ULL);
			break;
		}

		case 0x8: // SR (arithmetic shift right: preserves the sign bit)
			this->_setBit(PCP_C, (acLu & 0x1ULL) != 0ULL);
			low = ((acLu & 0x80000000ULL) | (acLu >> 1));
			this->alu = low | acHi;
			this->_setBit(PCP_Z, this->alu == 0ULL);
			this->_setBit(PCP_S, (low & 0x80000000ULL) != 0ULL);
			break;

		case 0x9: // RR (rotate right)
		{
			const std::uint32_t c = static_cast<std::uint32_t>(acLu & 0x1ULL);
			this->_setBit(PCP_C, c != 0);
			low = ((static_cast<std::uint64_t>(c) << 31) | (acLu >> 1));
			this->alu = low | acHi;
			this->_setBit(PCP_Z, this->alu == 0ULL);
			this->_setBit(PCP_S, (low & 0x80000000ULL) != 0ULL);
			break;
		}

		case 0xA: // SL (shift left)
			this->_setBit(PCP_C, ((acLu >> 31) & 0x1ULL) != 0ULL);
			low = (acLu << 1) & SCU_MASK32;
			this->alu = low | acHi;
			this->_fixZS32(static_cast<std::uint32_t>(low));
			break;

		case 0xB: // RL (rotate left by 1)
		{
			const std::uint32_t c = static_cast<std::uint32_t>((acLu >> 31) & 0x1ULL);
			this->_setBit(PCP_C, c != 0);
			low = ((acLu << 1) | c) & SCU_MASK32;
			this->alu = low | acHi;
			this->_setBit(PCP_Z, this->alu == 0ULL);
			this->_setBit(PCP_S, (low & 0x80000000ULL) != 0ULL);
			break;
		}

		case 0xF: // RL8 (rotate left by 8)
			low = ((acLu << 8) | ((acLu >> 24) & 0xFFULL)) & SCU_MASK32;
			this->alu = low | acHi;
			this->_setBit(PCP_Z, this->alu == 0ULL);
			this->_setBit(PCP_S, (low & 0x80000000ULL) != 0ULL);
			this->_setBit(PCP_C, ((acLu >> 24) & 0x1ULL) != 0ULL);
			break;

		default:
			//? undefined ALU sub-opcode (7, C, D, E): no-op
			if(SystemBus::alertHook) SystemBus::alertHook("scu-dsp-undefined", 0, 0, "an SCU DSP ALU operation there is none of");
			break;
	}
}

//ok, 15-07-2026 - sets Z and S looking at the low 32-bit part (BigInt)
// ==== chunk scu_02 ====
void ScuDspEngine::_fixZS32(std::uint32_t low)
{
	this->_setBit(PCP_Z, (low & SCU_MASK32) == 0 ? true : false);
	this->_setBit(PCP_S, (low & 0x80000000u) != 0 ? true : false);
}

//ok, 15-07-2026 - Operation Commands: X, Y and D1 buses
void ScuDspEngine::_executeOperation(std::uint32_t inst)
{
	// --- X bus ---
	if ((static_cast<uint32_t>(inst) >> 23) & 0x4)
		this->rx = static_cast<int32_t>(this->_readSource((static_cast<uint32_t>(inst) >> 20) & 0x7)); // MOV [s], X

	switch ((static_cast<uint32_t>(inst) >> 23) & 0x3)
	{
		case 2: // MOV MUL, P
			this->p = this->mul;
			break;
		case 3: // MOV [s], P (with sign extension)
			this->p = static_cast<std::uint64_t>(static_cast<int32_t>(this->_readSource((static_cast<uint32_t>(inst) >> 20) & 0x7)));
			break;
		default:
			break;
	}

	// --- Y bus ---
	if ((static_cast<uint32_t>(inst) >> 17) & 0x4)
		this->ry = static_cast<int32_t>(this->_readSource((static_cast<uint32_t>(inst) >> 14) & 0x7)); // MOV [s], Y

	switch ((static_cast<uint32_t>(inst) >> 17) & 0x3)
	{
		case 1: // CLR A
			this->ac = 0;
			break;
		case 2: // MOV ALU, A
			this->ac = this->alu;
			break;
		case 3: // MOV [s], A (with sign extension)
			this->ac = static_cast<std::uint64_t>(static_cast<int32_t>(this->_readSource((static_cast<uint32_t>(inst) >> 14) & 0x7)));
			break;
		default:
			break;
	}

	// Apply pending CT auto-increments (MC0..MC3 sources).
	this->_applyIncrements();

	// --- D1 bus ---
	switch ((static_cast<uint32_t>(inst) >> 12) & 0x3)
	{
		case 1: // MOV SImm, [d]  (signed 8-bit immediate)
			this->_writeD1((static_cast<uint32_t>(inst) >> 8) & 0xF, (inst & 0x80) ? static_cast<std::uint32_t>(static_cast<int32_t>(inst | 0xFFFFFF00u)) : (inst & 0xFF));
			break;
		case 3: // MOV [s], [d]
			this->_writeD1((static_cast<uint32_t>(inst) >> 8) & 0xF, this->_readSource(inst & 0xF));
			this->_applyIncrements();
			break;
		default:
			break;
	}
}

//ok, 15-07-2026 - applies the CT auto-increments flagged by incFlg
void ScuDspEngine::_applyIncrements()
{
	for (int i = 0; i < 4; i++)
	{
		if (this->incFlg[i] != false)
		{
			this->ct[i] = (this->ct[i] + 1) & 0x3F;
			this->incFlg[i] = false;
		}
	}
}

//ok, 15-07-2026 - Load Immediate Commands (MVI, with or without condition)
void ScuDspEngine::_executeLoadImm(std::uint32_t inst)
{
	const std::uint32_t dst = (static_cast<uint32_t>(inst) >> 26) & 0xF;
	// Signed 19-bit immediate (bit 18 is the sign).
	const std::uint32_t imm19 = (inst & 0x7FFFF) | ((inst & 0x40000) ? 0xFFF80000u : 0);

	if ((static_cast<uint32_t>(inst) >> 25) & 1)
	{
		// Conditional MVI: the condition code is in bits 19..24.
		const std::uint32_t cond = (static_cast<uint32_t>(inst) >> 19) & 0x3F;
		bool ok = false;
		switch (cond)
		{
			case 0x01: ok = !this->flagZ(); break;                    // NZ
			case 0x02: ok = !this->flagS(); break;                    // NS
			case 0x03: ok = !this->flagZ() || !this->flagS(); break;  // NZS
			case 0x04: ok = !this->flagC(); break;                    // NC
			case 0x08: ok = !this->flagT0(); break;                   // NT0
			case 0x21: ok = this->flagZ() != false; break;                   // Z
			case 0x22: ok = this->flagS() != false; break;                   // S
			case 0x23: ok = this->flagZ() || this->flagS(); break;    // ZS
			case 0x24: ok = this->flagC() != false; break;                   // C
			case 0x28: ok = this->flagT0() != false; break;                  // T0
			default: ok = false; if(SystemBus::alertHook) SystemBus::alertHook("scu-dsp-undefined", 0, 0, "an SCU DSP load condition there is none of"); break;   //? undefined condition
		}
		if (ok)
			this->_writeLoadImm(dst, static_cast<int32_t>(imm19));
	}
	else
	{
		// Unconditional MVI: signed 25-bit immediate.
		std::uint32_t value = inst & 0x1FFFFFF;
		if (value & 0x1000000)
			value |= 0xFE000000u;
		this->_writeLoadImm(dst, static_cast<int32_t>(value));
	}
}

//ok, 15-07-2026 - "Other" commands: DMA, JMP, LOOP (BTM/LPS) and END/ENDI
void ScuDspEngine::_executeOthers(std::uint32_t inst)
{
	switch ((static_cast<uint32_t>(inst) >> 28) & 0xF)
	{
		case 0x0C: // DMA Commands
			this->_executeDma(inst);
			break;

		case 0x0D: // Jump Commands
		{
			const std::uint32_t cond = (static_cast<uint32_t>(inst) >> 19) & 0x7F;
			bool jumps = false;
			switch (cond)
			{
				case 0x00: jumps = true; break;                            // JMP
				case 0x41: jumps = !this->flagZ(); break;                  // JMP NZ
				case 0x42: jumps = !this->flagS(); break;                  // JMP NS
				case 0x43: jumps = !this->flagZ() || !this->flagS(); break;// JMP NZS
				case 0x44: jumps = !this->flagC(); break;                  // JMP NC
				case 0x48: jumps = !this->flagT0(); break;                 // JMP NT0
				case 0x61: jumps = this->flagZ() != false; break;                 // JMP Z
				case 0x62: jumps = this->flagS() != false; break;                 // JMP S
				case 0x63: jumps = this->flagZ() || this->flagS(); break;  // JMP ZS
				case 0x64: jumps = this->flagC() != false; break;                 // JMP C
				case 0x68: jumps = this->flagT0() != false; break;                // JMP T0
				default: jumps = false; if(SystemBus::alertHook) SystemBus::alertHook("scu-dsp-undefined", 0, 0, "an SCU DSP jump condition there is none of"); break;   //? unrecognized JMP
			}
			if (jumps)
			{
				this->jmpaddr = static_cast<std::int32_t>(inst & 0xFF);
				this->delayed = false;
			}
			break;
		}

		case 0x0E: // Loop bottom (BTM / LPS)
			if (inst & 0x8000000)
			{
				// LPS: repeats the last block (jumps to the current PC)
				if (this->lop != 0)
				{
					this->jmpaddr = static_cast<std::int32_t>(this->pc);
					this->delayed = false;
					this->lop--;
				}
			}
			else
			{
				// BTM: goes back to the loop TOP
				if (this->lop != 0)
				{
					this->jmpaddr = static_cast<std::int32_t>(this->top);
					this->delayed = false;
					this->lop--;
				}
			}
			break;

		case 0x0F: // End Commands (END / ENDI)
			this->_setBit(PCP_EX, false); // stops execution
			if (inst & 0x8000000)
			{
				// ENDI: finishes with an interrupt.
				// BUT IF THE E FLAG WAS ALREADY 1, IT IS NOT ISSUED. It is easy to miss,
				// because it is not in the basic description of ENDI: when activating
				// the DSP, the program termination interrupt flag of the DSP program
				// control port, bit 18 (E), has to be set to 0. While that flag reads 1,
				// the termination interrupt is NOT issued, not even when the DSP program
				// is terminated by the ENDI
				// instruction.
				// So E is not a simple "I finished" notice: it is also the gate of
				// its own interrupt, and whoever wants it again has to clear it
				// before starting the DSP. We fired it ALWAYS, so a game
				// that does not clear it got an IRQ the hardware holds back.
				const bool alreadyWas = (static_cast<uint32_t>(this->pcp) >> PCP_E) & 1;
				this->_setBit(PCP_E, true);
				if (!alreadyWas && this->onFinish != nullptr)
					this->onFinish();
			}
			// Reflect PC+1 in the P field of the control port.
			this->pcp = static_cast<uint32_t>((static_cast<uint32_t>(this->pcp) & ~0xFFu) | ((this->pc + 1) & 0xFFu));
			break;

		default:
			//? undefined "Other" sub-command
			if(SystemBus::alertHook) SystemBus::alertHook("scu-dsp-undefined", 0, 0, "an SCU DSP command there is none of");
			break;
	}
}

// ------------------------------------------------------------------
//  DSP DMA instructions (transfers with the SCU bus)
//  The immediate path is implemented (without per-cycle timing).
// ------------------------------------------------------------------

// The immediate count is bits 7-0 (Figure 4.8, p. 131), in long words (p. 87)
static constexpr std::uint32_t DSP_DMA_IMM_MASK = 0xFF;
// Sega's Technical Bulletin #39 (6 May 1996, Figure 1, the DSP row): a setting of 01H-FFH moves that many words and
// 00H moves 100H, the maximum, both directions alike ("DMA transfer for the DSP is done in word units (4 bytes)")
static constexpr std::uint32_t DSP_DMA_IMM_ZERO_COUNT = 0x100;

//ok, 21-12-2026 - the long words an immediate count moves (#240)
// The native looped the setting's value times, so 00H moved nothing. Into data RAM the bulletin's example (6001000H
// into RAM0 from 00H, count 00H) reads 256 long words and writes the page's 40H words four times over: "Access does
// not move to another address during a DSP DMA", which is CT's 6-bit wrap in _dmaFromBus.
static std::uint32_t dspDmaImmCount(std::uint32_t inst)
{
	const std::uint32_t setting = inst & DSP_DMA_IMM_MASK;
	return setting == 0 ? DSP_DMA_IMM_ZERO_COUNT : setting;
}

static bool isDspDmaBBus(std::uint32_t addr);
// A long word to the B-bus is two 16-bit writes
static constexpr std::int64_t DSP_DMA_BBUS_WRITES = 2;

// The DMA command's fields (SCU User's Manual, Figures 4.8 and 4.9, p. 131): H in bit 14, the count's form in 13 (0
// an immediate in 7-0, 1 a data RAM in 2-0), the direction in 12 (0 D0 to the DSP, 1 the DSP to D0) and the RAM in
// 10-8. Bit 10 is program RAM (pp. 134, 136, 138: "PRG selects program RAM", bits 9-8 then 00).
static constexpr int DSP_DMA_HOLD_BIT = 14;
static constexpr int DSP_DMA_FROM_RAM_BIT = 13;
static constexpr int DSP_DMA_TO_BUS_BIT = 12;
static constexpr int DSP_DMA_BIT11 = 11;
static constexpr int DSP_DMA_PRG_BIT = 10;

static bool dspDmaBit(std::uint32_t inst, int bit)
{
	return ((inst >> bit) & 1) != 0;
}

//ok, 21-12-2026 - decodes the DMA command by its fields and executes it (#241)
// The native decoded bits 14-10 and 14-11 as eight patterns (htmlsaturn's scu.js): bit 10 set was nothing with an
// immediate count and data RAM bank 0-3 with a count from data RAM, so a DMA to program RAM never loaded a program
// (p. 89's "DMA D0,[PRG],SImm"). Each form now goes by its own bits; what the patterns gave stays the same for the
// rest:
//? - Bit 11 is not in the figures' fields (between dir and RAM): a command with it set does nothing, as before.
//? - From program RAM to D0: pp. 135 and 139 name PR among the sources in their labels, but no page gives a bit for
//?   it (the tables of pp. 133, 135, 137, 139 have bits 9-8 only): bit 10 with the direction to D0 does nothing, as
//?   before.
// The hold forms keep the transfer's start address, RA0 or WA0 (p. 87, Table 4.6, and pp. 136-139).
void ScuDspEngine::_executeDma(std::uint32_t inst)
{
	if (dspDmaBit(inst, DSP_DMA_BIT11))
		return;
	const bool toBus = dspDmaBit(inst, DSP_DMA_TO_BUS_BIT);
	const bool toProgram = !toBus && dspDmaBit(inst, DSP_DMA_PRG_BIT);
	if (toBus && dspDmaBit(inst, DSP_DMA_PRG_BIT))
		return;

	const std::uint32_t count = dspDmaBit(inst, DSP_DMA_FROM_RAM_BIT) ? this->_readCounterMd(inst) : dspDmaImmCount(inst);
	// Its time (#224): a cycle each write, the SCU DMA's best case (system_bus.cpp, #126), two for a long word to the
	// B-bus, whose writes are 16 bits (pp. 133, 135).
	//? Not measured for the DSP's channel, neither way: the source's reads are not counted, sound RAM's 13.47 cycles a
	//? write (#206) was measured on level 2 only, and the data moves whole at the command, T0 held for its time (#210).
	const bool toBBus = toBus && isDspDmaBBus(this->wa0 << 2);
	this->dmaCycles = static_cast<std::int64_t>(count) * (toBBus ? DSP_DMA_BBUS_WRITES : 1);
	const std::uint32_t startRa0 = this->ra0;
	const std::uint32_t startWa0 = this->wa0;
	if (toBus)
		this->_dmaToBus(inst, count);
	else if (toProgram)
		this->_dmaToProgram(inst, count);
	else
		this->_dmaFromBus(inst, count);

	if (dspDmaBit(inst, DSP_DMA_HOLD_BIT))
	{
		this->ra0 = startRa0;
		this->wa0 = startWa0;
	}
}

// "add" table (address step) according to bits 15..17
std::uint32_t ScuDspEngine::_addDma(std::uint32_t inst)
{
	switch ((static_cast<uint32_t>(inst) >> 15) & 0x07)
	{
		case 0: return 0;
		case 1: return 1;
		case 2: return 2;
		case 3: return 4;
		case 4: return 8;
		case 5: return 16;
		case 6: return 32;
		case 7: return 64;
	}
	return 0;
}

// ==== chunk scu_03 ====

// The bus side of the DSP's DMA (SCU User's Manual, Figure 3.2, p. 41: the SCU decodes bits 26-0)
static constexpr std::uint32_t DSP_DMA_ADDR_MASK = 0x07FFFFFF;
// The B-bus (Figure 1.3, p. 4): the sound region from 05A00000H, VDP1 from 05C00000H and VDP2 up to 05FC0000H, the
// range system_bus.cpp's SCU DMA writes 16 bits at a time
static constexpr std::uint32_t DSP_DMA_BBUS_FIRST = 0x05A00000;
static constexpr std::uint32_t DSP_DMA_BBUS_END = 0x05FC0000;
// A B-bus write is 16 bits: the long word's high half, then its low half (pp. 133, 135; the bus is big-endian)
static constexpr std::uint32_t DSP_DMA_HALF_SHIFT = 16;
static constexpr std::uint32_t DSP_DMA_HALF_MASK = 0xFFFF;
// "written at intervals of 16bit X (0-64)" (pp. 133, 135): each half is 2 bytes x the add number after the last
static constexpr std::uint32_t DSP_DMA_HALF_BYTES = 2;
// add field 001B, the add number 1: the assembler's value when it is omitted (pp. 132, 134)
static constexpr std::uint32_t DSP_DMA_ADD_ONE = 1;
// RA0 counts long words (p. 87): one a read is a step of 1
static constexpr std::uint32_t DSP_DMA_ONE_LONG = 1;

static bool isDspDmaBBus(std::uint32_t addr)
{
	const std::uint32_t chk = addr & DSP_DMA_ADDR_MASK;
	return chk >= DSP_DMA_BBUS_FIRST && chk < DSP_DMA_BBUS_END;
}

//ok, 09-12-2026 - bus -> Data RAM (each form of DMA D0,[M0-M3]): one read step for both counts (#213)
// The step is in long words, RA0's unit (p. 87: as DMA moves 1 long word per unit, the external address
// steps by the address add number). What the pages and the bulletin give:
// - Immediate count (p. 132): the add numbers 0 to 64, no rule per area. Count from data RAM (p. 134): add 0 or 1
//   only, "Valid only for A-Bus", "Address add is 32bit units".
// - The bulletin's item 16, which also covers DSP DMA instructions: the read add is 0 or 1 for the A-bus
//   I/O area, and only 1 for every other one. The SCU's read add value 1 is 4 bytes (D0RA, bit 8), one long word.
// - Item 27: from the B-bus the DSP's DMA must use 010B.
// So:
// - A-bus: add 0 stays, any other add moves one long word. //? Add 0 outside the I/O area (item 16) and 2-64 there
//   aren't allowed, and aren't known.
// - Work RAM-H: any add but 0 moves one long word. The SCU's read add "is effective only for the CS2 space of the
//   A-Bus, everything else should set 1B" (p. 43, DxRA: one bit, 0 or 4 bytes), the DSP's DMA is a channel of that
//   controller (the bulletin's item 20), and the read forms of pp. 134 and 136 have the add in bit 15 alone (p. 132, the immediate count's, lists 0-64 as
//   the writes' pages do; p. 43 is taken, which the console bears out at add 2). Add 1:
//   item 16 too. Add 2: measured on the console (cheviman/saturn-fullset#49, sdk/tests/jobs/transform.dsp). Add 4:
//   X-Men vs. Street Fighter reads its palette blocks, 400H bytes of source for 400H written, with it: stepping
//   add / 2 long words read every other pair and ran into the next block (#353). The native before #213 stepped
//   add / 2, so the omitted add (1) re-read one address; MAME's scudsp.cpp keeps RA0 with add 1, and an emulator
//   isn't a source.
//   //? Add 8-64 weren't seen or measured: one long word, by the same text. Add 0 isn't allowed there and isn't
//   //? known: it stays (add / 2, htmlsaturn's).
// - B-bus: add 2 moves one long word (item 27). //? What the other adds do there isn't known: add / 2 long words is
//   kept, so add 1 reads one address again.
// The console decides every //? here.
std::uint32_t ScuDspEngine::_dmaReadStep(std::uint32_t inst, std::uint32_t start)
{
	const std::uint32_t add = this->_addDma(inst);
	if (this->_isABus(start))
		return add == 0 ? 0 : DSP_DMA_ONE_LONG;
	if (add != 0 && !isDspDmaBBus(start))
		return DSP_DMA_ONE_LONG;
	return add >> 1;
}

void ScuDspEngine::_dmaFromBus(std::uint32_t inst, std::uint32_t count)
{
	const std::uint32_t sel = (inst >> 8) & 0x03;
	const std::uint32_t step = this->_dmaReadStep(inst, this->ra0 << 2);

	for (std::uint32_t i = 0; i < count; i++)
	{
		this->md[sel][this->ct[sel] & 0x3F] = this->readLong(this->ra0 << 2);
		this->ct[sel] = (this->ct[sel] + 1) & 0x3F;
		this->ra0 = static_cast<uint32_t>(this->ra0 + step);
	}
	this->_setBit(PCP_T0, 0);
}

// Program RAM holds 256 long words (Figure 4.1, p. 77: "PROGRAM RAM (256 word X 32 bit)")
static constexpr std::uint32_t DSP_PRG_MASK = 0xFF;

//ok, 21-12-2026 - bus -> program RAM (DMA D0,[PRG], its four forms): loading a program by the DMA command (#241)
// p. 89: "MVI Imm,[RA0]" sets the transfer's start address, "DMA D0,[PRG],SImm" its count and begins it, and "MVI
// Imm,[PC],SImm" sets where the loaded program starts. RA0 steps as into data RAM (_dmaReadStep: the read side is the
// same D0 transfer, Table 4.6). Each long word read goes to the next program RAM address, in the order read, as each
// one goes to CT + 1 in data RAM (Table 4.6).
//? Where in program RAM the load starts isn't on any page: data RAM's DMA starts at CTx (pp. 132, 134), and program
//? RAM has no CT. It starts at address 0: the one register program RAM has, the program control port's program RAM
//? address (p. 51), is the PC (jumps store into it, p. 85), and a load from the PC would write over the loader's own
//? next commands, p. 89's MVI to PC among them; p. 89 then points the PC at the loaded program's start. Past 256
//? words it wraps, as data RAM's page does (Technical Bulletin #39).
//? The PC: the DMA doesn't change it (no page says it does), and the program goes on from the command after the DMA.
//? On the console the DSP runs on while its DMA moves words (Table 4.6: T0 until the end signal; the JMP T0 loops)
//? and the command after the DMA is already fetched (p. 85: pre-fetched commands are executed); here the words move
//? whole at the command, before the next one is fetched (T0 alone is held for the transfer's time, #224). A load over
//? the commands the loader runs next is where the two could differ. The console decides (a load at the loader's own
//? addresses).
void ScuDspEngine::_dmaToProgram(std::uint32_t inst, std::uint32_t count)
{
	const std::uint32_t step = this->_dmaReadStep(inst, this->ra0 << 2);

	for (std::uint32_t i = 0; i < count; i++)
	{
		this->programRam[i & DSP_PRG_MASK] = this->readLong(this->ra0 << 2);
		this->ra0 = static_cast<uint32_t>(this->ra0 + step);
	}
	this->_setBit(PCP_T0, 0);
}

//ok, 08-12-2026 - Data RAM -> bus (each form of DMA [M0-M3],D0): one rule for both counts (#197)
// The two forms' pages give one text for the address (SCU User's Manual, p. 133 for the immediate count and p. 135 for
// the count from data RAM): the A-Bus allows only add numbers 0 and 1 and writes 32bit at a time; for the B-Bus
// every add number 0 - 64 is allowed and the write unit is 16bit; 32bit data is split in two and written
// 16X apart (0-64). The add field's three bits are Table 3.3's (p. 43: 001B 2 bytes up to 111B 128): the DSP's
// DMA is a channel of the SCU's DMA controller (the bulletin's item 20), and item 18's write add values per area
// "apply also to the DMA instruction of DSP". The native had two rules: the immediate count stepped WA0 by add / 2
// long words (add 1 by one), the count from data RAM by add, so with add 2 into work RAM-H it wrote every other long
// word, past Jo Engine's benchmark's array and over its mesh pointers (cheviman/saturn-fullset#81, #197).
// - B-bus: each half is its own 16-bit write, 2 x add bytes after the last, so a long word moves WA0 by add.
// - Work RAM-H and the A-bus, a 32-bit write: add 2 (010B), the one value p. 43 and item 18 give work RAM-H, adds 4
//   bytes, a long word, the step Jo's benchmark (add 2) is written for.
//? Any other add there isn't known: p. 43 says work RAM-H "should be set to 010B", and for the A-bus p. 133 allows 0
//? and 1 where item 18 allows 000B and 010B. Here add 1 moves WA0 by one long word and add 2n by n (the immediate
//? form's step since the port, htmlsaturn's scu.js); the SCU's own DMA (system_bus.cpp) moves one long word for any
//? of them. The console decides (cheviman/saturn-fullset#439, Jo's benchmark disc).
void ScuDspEngine::_dmaToBus(std::uint32_t inst, std::uint32_t count)
{
	const std::uint32_t sel = (inst >> 8) & 0x03;
	const std::uint32_t add = this->_addDma(inst);
	const bool bBus = isDspDmaBBus(this->wa0 << 2);

	for (std::uint32_t i = 0; i < count; i++)
	{
		const std::uint32_t val = static_cast<uint32_t>(this->md[sel][this->ct[sel] & 0x3F]);
		const std::uint32_t addr = this->wa0 << 2;
		if (bBus)
		{
			this->writeWord(addr, static_cast<std::uint16_t>(val >> DSP_DMA_HALF_SHIFT));
			this->writeWord(addr + add * DSP_DMA_HALF_BYTES, static_cast<std::uint16_t>(val & DSP_DMA_HALF_MASK));
			this->wa0 = static_cast<uint32_t>(this->wa0 + add);
		}
		else
		{
			this->writeLong(addr, val);
			this->wa0 = static_cast<uint32_t>(this->wa0 + (add == 1 ? 1 : (add >> 1)));
		}
		this->ct[sel] = (this->ct[sel] + 1) & 0x3F;
	}
	this->_setBit(PCP_T0, 0);
}

// reads the count of an indirect DMA from Data RAM (with optional CT++)
// The count is the whole 32-bit word (#240). //? What the pages give: p. 134 takes "[s] data ... as a transfer counter",
//? and the list of commands (4.2) sets an immediate count into the transfer word number counter [TN0]; Technical
//? Bulletin #39's DSP row gives only the immediate form, 00H-FFH with 00H as 100H, which is an 8-bit counter, and
//? leaves the DSP's indirect column empty. No page gives TN0's width or says that [s] goes through it, so whether a
//? word above FFH moves its low 8 bits (and 0 moves 100H) is not known: the word is kept as it is, and 0 moves
//? nothing. The console decides (a count of 101H and one of 0 from data RAM).
std::uint32_t ScuDspEngine::_readCounterMd(std::uint32_t inst)
{
	const std::uint32_t idx = inst & 0x7;
	const std::uint32_t bank = idx & 0x3;
	const std::uint32_t count = static_cast<uint32_t>(this->md[bank][this->ct[bank] & 0x3F]);
	if (idx >= 0x04) // 4..7: increments the bank pointer
		this->ct[bank] = (this->ct[bank] + 1) & 0x3F;
	return count;
}

// restored from the translation (a fix had dropped them)
bool ScuDspEngine::_isABus(std::uint32_t addr)
{
	const std::uint32_t chk = addr & 0x0FF00000;
	return (chk >= 0x02000000 && chk < 0x05900000);
}

}
