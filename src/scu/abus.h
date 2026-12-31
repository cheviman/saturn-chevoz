/**
 *    Name:         abus.h
 *    Description:  The SCU's A-bus Set Register, ASR0 (25FE00B0H): its fields for CS0 and CS1, the two spaces of the
 *                  cartridge slot (#228). The register is stored with the other SCU registers; this decodes it.
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>

namespace saturn {

// The register's offset from 25FE0000H, a long word, write only in the manual (SCU User's Manual, Figure 1.20, p. 13).
//? What a read of it gives on the console isn't known; the native gives what was written.
constexpr uint32_t SCU_ASR0_AT = 0xB0;

// The fields' bits in CS1's half, bits 15-0; CS0's are the same, 16 bits up (Figure 1.20, p. 13: items 1-15 are CS0's,
// 16-30 CS1's).
constexpr uint32_t SCU_ASR_CS0_SHIFT = 16;
constexpr uint32_t SCU_ASR_EXTERNAL_WAIT_BIT = 12;	// items 4 and 19 (A0EWT bit 28, A1EWT bit 12): 1 is effective
constexpr uint32_t SCU_ASR_BURST_WAIT_BIT = 8;		// items 5-8 and 20-23, four bits (Tables 3.10 and 3.14, pp. 65-67)
constexpr uint32_t SCU_ASR_NORMAL_WAIT_BIT = 4;		// items 9-12 and 24-27, four bits (Tables 3.11 and 3.15, pp. 65-67)
constexpr uint32_t SCU_ASR_BURST_LENGTH_BIT = 2;	// items 13-14 and 28-29, two bits (Table 3.12, p. 65)
constexpr uint32_t SCU_ASR_BUS_SIZE_BIT = 0;		// items 15 and 30: 0 is 16 bits, 1 is 8 (Figure 1.20, p. 13)
constexpr uint32_t SCU_ASR_WAIT_MASK = 0xF;
constexpr uint32_t SCU_ASR_BURST_LENGTH_MASK = 0x3;

// A burst's length setting (Table 3.12, p. 65).
enum class ScuAbusBurst : uint8_t { NONE = 0, ADDRESSES_4 = 1, ADDRESSES_256 = 2, NO_BOUNDARY = 3 };

// One space's settings. A wait count of 0 is "no wait, wait does not sample", 1 to 15 that many (Tables 3.10 and 3.11).
//? Only externalWait changes what an access gives here. The wait counts cost nothing: the manual gives them as
//? counts of cycles, but not the cycles of an access without them, and the console figure there is of a cartridge
//? read, the 4 MB RAM cartridge's (system_bus.cpp, CART_RAM_4M_WAITS), was taken with them set, under 33301FF0H,
//? and with the SAROO's own WAIT inside it: adding them would count them twice (#228). The burst and the bus size
//? are decoded and not acted on: no cartridge here differs with them.
struct ScuAbusSpace
{
	bool externalWait;		// whether the cartridge's WAIT holds the access (p. 67: "wait will continue as long as the external signal is Low")
	uint8_t burstWait;
	uint8_t normalWait;
	ScuAbusBurst burstLength;
	bool bus8;
};

// CS0's fields of ASR0, or CS1's.
constexpr ScuAbusSpace scuAbusSpace(uint32_t asr0, bool cs1)
{
	const uint32_t half = cs1 ? asr0 : asr0 >> SCU_ASR_CS0_SHIFT;
	return ScuAbusSpace{
		((half >> SCU_ASR_EXTERNAL_WAIT_BIT) & 1) != 0,
		static_cast<uint8_t>((half >> SCU_ASR_BURST_WAIT_BIT) & SCU_ASR_WAIT_MASK),
		static_cast<uint8_t>((half >> SCU_ASR_NORMAL_WAIT_BIT) & SCU_ASR_WAIT_MASK),
		static_cast<ScuAbusBurst>((half >> SCU_ASR_BURST_LENGTH_BIT) & SCU_ASR_BURST_LENGTH_MASK),
		((half >> SCU_ASR_BUS_SIZE_BIT) & 1) != 0,
	};
}

} // namespace saturn
