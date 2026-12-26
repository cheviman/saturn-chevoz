/**
 *    Name:         system_bus_peek.cpp
 *    Description:  What the debugging core reads of the bus's register areas (#166): the byte a program's read would
 *                  give now, with what the real read changes put back. The read goes through the same code the program's
 *                  does, so a computed bit (VDP2's TVSTAT, the SCSP's CA, the CD block's data port) is the one a
 *                  program would see, and what that read consumes or clears (EXLTFG, the data port's next word, the
 *                  DSP's V flag) is as it was after.
 *    Version:      0.1.1
 *    Created:      09-12-2026
 *    Modified:     21-12-2026 (0.1.1: the cartridge's slow path, #295), 09-12-2026
 *    Author:       Sebastian Toyos
 */
#include "cart/cart.h"
#include "cd/cd_board.h"
#include "scu/scu.h"
#include "sh2/sh2.h"
#include "system_bus/system_bus.h"

#include <array>

namespace saturn
{
	namespace
	{
		// The ranges _mmioReadDevice decodes (the SCU User's Manual's memory map, Figure 1.3, p. 4; ST-169-R1 for the
		// SMPC's).
		constexpr uint32_t PEEK_SMPC_AT = 0x00100000, PEEK_SMPC_END = 0x00180000;
		constexpr uint32_t PEEK_CD_AT = 0x05890000, PEEK_CD_END = 0x058A0000;
		// The CD block's data port as the A-bus has it, which the SCU's DMA reads.
		constexpr uint32_t PEEK_CD_DATA_AT = 0x05818000, PEEK_CD_DATA_END = 0x05818004;
		constexpr uint32_t PEEK_SCSP_AT = 0x05B00000, PEEK_SCSP_END = 0x05C00000;
		constexpr uint32_t PEEK_VDP1_AT = 0x05D00000, PEEK_VDP1_END = 0x05D80000;
		constexpr uint32_t PEEK_VDP2_AT = 0x05F80000, PEEK_VDP2_END = 0x05FC0000;
		constexpr uint32_t PEEK_SCU_AT = 0x05FE0000, PEEK_SCU_END = 0x05FF0000;
		// The A-bus's CS0 and CS1, the cartridge's (cart.h).
		constexpr uint32_t PEEK_CART_AT = 0x02000000, PEEK_CART_END = 0x05000000;
		// The SCSP's registers repeat each 4 KB and the others as _mmioReadDevice masks them.
		constexpr uint32_t PEEK_SCSP_MASK = 0xFFF;
		constexpr uint32_t PEEK_VDP1_MASK = 0x1F;
		constexpr uint32_t PEEK_SCU_MASK = 0xFF;
		// The SCU DSP's two readable ports, its Program Control Port and Data RAM Data Port (SCU manual, 3.3).
		constexpr uint32_t PEEK_DSP_PCP = 0x80, PEEK_DSP_DATA = 0x8C;
		constexpr uint32_t PEEK_BYTES_PER_LONG = 4;

		// The byte of a big-endian value of `bytes` bytes at its offset `at`.
		uint8_t byteOf(uint32_t value, uint32_t at, uint32_t bytes)
		{
			return static_cast<uint8_t>(value >> (8 * (bytes - 1 - (at % bytes))));
		}
	}

	bool SystemBus::peekByte(uint32_t a, uint8_t& out, const char*& why)
	{
		// The CD block's registers and its data port (#82): A1 is not looked at, A5-A2 pick the register, and the data
		// port gives the transfer's words one after another, so the word at +2 is the second one a long read takes.
		const bool dataPort = a >= PEEK_CD_DATA_AT && a < PEEK_CD_DATA_END;
		if(dataPort || (a >= PEEK_CD_AT && a < PEEK_CD_END))
		{
			if(!dataPort && !SystemBus::_cdDecodes(a)) { out = 0; return true; }
			const uint32_t reg = dataPort ? CD_REG_DTR : SystemBus::_cdRegister(a);
			uint32_t word = 0;
			if(this->cdBoard && !this->smpcCdHeld)
			{
				// The board's interface chip, with no effect on it (#231). The data port's word at +2 is the one after the
				// next, as a long read takes them.
				uint16_t v = 0;
				if(!this->cdBoard->peekRegister(reg, (reg == CD_REG_DTR && (a & 2)) ? 1 : 0, v))
				{
					why = "the CD block board's data port (#179): the word DREQ1's unit brings has not been read yet";
					return false;
				}
				out = byteOf(v, a, 2);
				return true;
			}
			if(reg == CD_REG_DTR)
			{
				const bool transfer = !this->cdBoard && !this->smpcCdHeld && this->cdBootFields <= 0 && this->cd;
				if(transfer)
				{
					// A word takes the transfer on, so its state is put back (what _cdDtReadWord changes is `dt`).
					const auto saved = this->cd->dt;
					const int words = (a & 2) ? 2 : 1;
					for(int i = 0; i < words; i++) word = this->_cdReadDtr(2);
					this->cd->dt = saved;
				}
				else if(dataPort && !this->cdBoard) word = 0;   // nothing answers without a disc
				else word = this->_cdReadReg(reg);
			}
			else
			{
				// Reading CR4 marks the response as read (#80), which the periodic report waits for.
				const bool resultsRead = this->cd ? this->cd->resultsRead : false;
				word = this->_cdReadReg(reg);
				if(this->cd) this->cd->resultsRead = resultsRead;
			}
			out = byteOf(word, a, 2);
			return true;
		}
		// The SCSP's computed registers are made into its bank by the read (CA, the MIDI flags, the DSP's buffers).
		if(a >= PEEK_SCSP_AT && a < PEEK_SCSP_END)
		{
			const auto bank = this->scspRam;
			out = static_cast<uint8_t>(this->scspRead(a & PEEK_SCSP_MASK, 1));
			this->scspRam = bank;
			return true;
		}
		// VDP2: reading EXTEN latches the counters, TVSTAT clears EXLTFG and EXSYFG and marks the CPUs as polling.
		if(a >= PEEK_VDP2_AT && a < PEEK_VDP2_END)
		{
			const uint16_t tvstatWas = this->tvstat, hcnt = this->hcntLatch, vcnt = this->vcntLatch;
			const bool master = this->cpuMaster && this->cpuMaster->readInternalReg;
			const bool slave = this->cpuSlave && this->cpuSlave->readInternalReg;
			out = static_cast<uint8_t>(this->_vdp2RegRead(a & 0x1FF, 1));
			this->tvstat = tvstatWas;
			this->hcntLatch = hcnt;
			this->vcntLatch = vcnt;
			if(this->cpuMaster) this->cpuMaster->readInternalReg = master;
			if(this->cpuSlave) this->cpuSlave->readInternalReg = slave;
			return true;
		}
		// The SCU DSP's ports are read as longs, and reading them clears V or moves the data address on.
		if(a >= PEEK_SCU_AT && a < PEEK_SCU_END)
		{
			const uint32_t port = a & PEEK_SCU_MASK & ~(PEEK_BYTES_PER_LONG - 1);
			if(this->scuDsp && (port == PEEK_DSP_PCP || port == PEEK_DSP_DATA))
				out = byteOf(this->scuDsp->peekRegister(port), a, PEEK_BYTES_PER_LONG);
			else out = static_cast<uint8_t>(this->_mmioReadDevice(a, 1));
			return true;
		}
		// VDP1's bank as it stands. A drawing in progress that has not caught up is the debugger's to walk and undo (COPR).
		if(a >= PEEK_VDP1_AT && a < PEEK_VDP1_END)
		{
			out = static_cast<uint8_t>(this->_readRegBE(this->vdp1Regs.data(), a & PEEK_VDP1_MASK, 1));
			return true;
		}
		// The SMPC's reads change nothing (PDR1 and PDR2 are made from the ports as they are, SF from COMREG).
		if(a >= PEEK_SMPC_AT && a < PEEK_SMPC_END)
		{
			out = static_cast<uint8_t>(this->_mmioReadDevice(a, 1));
			return true;
		}
		// The cartridge's slow path (the Action Replay's flash and Comms Link, #295; open bus and the ID register).
		if(this->cart && a >= PEEK_CART_AT && a < PEEK_CART_END)
		{
			out = this->cart->peekByte(a);
			return true;
		}
		why = "no register area there";
		return false;
	}
}
