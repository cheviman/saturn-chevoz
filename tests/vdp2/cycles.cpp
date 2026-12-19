/**
 *    Name:         cycles.cpp
 *    Description:  The VDP2's VRAM cycle patterns and ZMCTL (#25): scenes whose answers come from ST-058-R2's tables (3.2, 3.3, 3.4, 5.2, Figure 3.5, ZMCTL p. 129),
 *                  and the screens the NBG0 and NBG1 colour counts take off (p. 61, #55), and p. 33's rule that pattern
 *                  names are read from two banks at most, one of A0 and B0 and one of A1 and B1 (#133), which the
 *                  console breaks only at the same timing of a pair, where the B screen reads at the OR of the two
 *                  screens' addresses (#249),
 *                  each checked for the report Vdp2::configFromRegisters() leaves in cfg->cycleFaults, the screens left in
 *                  cfg->layers and, where it says, a pixel of the rendered frame. The expected values come from
 *                  the manual's rules, never from a run, but for the CPU timing cases (#136) and the pattern name
 *                  bank cases (#133, #249), whose answers are the console's (docs/decisions.md). Built with -DVDP2_CYCLES_FRAMES_ONLY against the VDP2
 *                  before #25, it checks only the layers and pixels, and fails: there the screens without
 *                  their reads are still drawn.
 *    Version:      0.6.0
 *    Created:      22-11-2026
 *    Modified:     10-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "vdp2/vdp2.h"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// VDP2 register base on the Saturn bus
#define VDP2_REG_BASE 0x05F80000u

// Register offsets from 180000H (ST-058-R2)
#define REG_TVMD 0x00 // TV Screen Mode Register (p. 16; HRESO's modes: Table 2.1, p. 12)
#define REG_RAMCTL 0x0E // RAM Control Register (p. 45; VRAMD/VRBMD p. 29; RDBSxx p. 149)
#define REG_BGON 0x20 // Screen Display Enable Register (p. 48)
#define REG_CHCTLA 0x28 // Character Control Register, NBG0/NBG1 (p. 60)
#define REG_CHCTLB 0x2A // Character Control Register, NBG2/NBG3 and RBG0 (p. 60)
#define REG_PNCN0 0x30 // Pattern Name Control Register, NBG0 (p. 76)
#define REG_PNCN1 0x32 // Pattern Name Control Register, NBG1 (p. 76)
#define REG_PNCN2 0x34 // Pattern Name Control Register, NBG2 (p. 76)
#define REG_PNCN3 0x36 // Pattern Name Control Register, NBG3 (p. 76)
#define REG_PLSZ 0x3A // Plane Size Register (p. 80)
#define REG_MPOFN 0x3C // Map Offset Register (p. 85)
#define REG_MPABN0 0x40 // Normal Scroll Screen Map Register, NBG0 planes A and B (p. 87)
#define REG_MPCDN0 0x42 // Normal Scroll Screen Map Register, NBG0 planes C and D (p. 87)
#define REG_MPABN1 0x44 // Normal Scroll Screen Map Register, NBG1 planes A and B (p. 87)
#define REG_MPCDN1 0x46 // Normal Scroll Screen Map Register, NBG1 planes C and D (p. 87)
#define REG_MPABN2 0x48 // Normal Scroll Screen Map Register, NBG2 planes A and B (p. 87)
#define REG_MPCDN2 0x4A // Normal Scroll Screen Map Register, NBG2 planes C and D (p. 87)
#define REG_MPABN3 0x4C // Normal Scroll Screen Map Register, NBG3 planes A and B (p. 87)
#define REG_MPCDN3 0x4E // Normal Scroll Screen Map Register, NBG3 planes C and D (p. 87)
#define REG_ZMXIN0 0x78 // Coordinate Increment Register, NBG0 horizontal, integer part (p. 127)
#define REG_ZMYIN0 0x7C // Coordinate Increment Register, NBG0 vertical, integer part (p. 127)
#define REG_PRINA 0xF8 // Priority Number Register, NBG0/NBG1 (p. 209)
#define REG_PRINB 0xFA // Priority Number Register, NBG2/NBG3 (p. 209)
#define REG_ZMCTL 0x98 // Reduction Enable Register (p. 129)
#define REG_SCRCTL 0x9A // Line and Vertical Cell Scroll Control Register (p. 137)
#define REG_VCSTAU 0x9C // Vertical Cell Scroll Table Address Register, upper (p. 141)
#define REG_VCSTAL 0x9E // Vertical Cell Scroll Table Address Register, lower (p. 141)

// VRAM Cycle Pattern Registers (p. 39)
#define CYCA0L 0x10 // VRAM cycle pattern A0, T0-T3 (ST-058-R2 p. 39)
#define CYCA0U 0x12 // VRAM cycle pattern A0, T4-T7 (ST-058-R2 p. 39)
#define CYCA1L 0x14 // VRAM cycle pattern A1, T0-T3 (ST-058-R2 p. 39)
#define CYCA1U 0x16 // VRAM cycle pattern A1, T4-T7 (ST-058-R2 p. 39)
#define CYCB0L 0x18 // VRAM cycle pattern B0, T0-T3 (ST-058-R2 p. 39)
#define CYCB0U 0x1A // VRAM cycle pattern B0, T4-T7 (ST-058-R2 p. 39)
#define CYCB1L 0x1C // VRAM cycle pattern B1, T0-T3 (ST-058-R2 p. 39)
#define CYCB1U 0x1E // VRAM cycle pattern B1, T4-T7 (ST-058-R2 p. 39)

// One 4-bit access command a timing, T0 in the register's top bits (p. 39)
#define CYC_FIELD_BITS 4

// Access commands (Table 3.5, p. 40)
#define CMD_N0PN 0x0 // NBG0 pattern name read
#define CMD_N1PN 0x1 // NBG1 pattern name read
#define CMD_N2PN 0x2 // NBG2 pattern name read
#define CMD_N3PN 0x3 // NBG3 pattern name read
#define CMD_N0CG 0x4 // NBG0 character read
#define CMD_N1CG 0x5 // NBG1 character read
#define CMD_N2CG 0x6 // NBG2 character read
#define CMD_N3CG 0x7 // NBG3 character read
#define CMD_N0VCS 0xC // NBG0 vertical cell scroll read
#define CMD_CPU 0xE // CPU read/write
#define CMD_NONE 0xF // No access

// VRAM addresses
#define VRAM_CHAR_ADDR 0x40 // 8x8 character at 0x40 (character number 2)
#define VRAM_PNT_ADDR 0x4000 // Pattern name table at 0x4000
#define VRAM_VCS_ADDR 0x10000 // Vertical cell scroll table address: zeros, so no scroll
#define VCSTA_HIGH 0 // VCSTAU for VRAM_VCS_ADDR
#define VCSTA_LOW ((VRAM_VCS_ADDR >> 1) & 0xFFFF) // VCSTAL: the register holds the table's address / 2

// The scene's data
#define CRAM_COLOURS 256 // CRAM entries written, one per 256-colour dot value
#define CRAM_BLUE 0x7C00 // RGB555 blue ORed with the index: every colour differs from the black back screen
#define CHAR_BYTES 64 // an 8x8 cell at 256 colours: one byte a dot
#define CHAR_DOT 0x11 // the value of every dot of the character: CRAM entry 0x11
#define PN_ENTRIES 4096 // two-word pattern names of one 64x64 page
#define PN_ENTRY_BYTES 4 // a two-word pattern name
#define PN_CHAR_NO 2 // the character number, in the name's last byte: 0x40 / 0x20
#define PNCN_TWO_WORDS 0x0000 // PNCNx bit 15 = 0: two-word pattern names
#define PLSZ_1X1 0 // one-page planes
#define MPOFN_0 0 // map offset 0
#define MAP_AT_PN_TABLE 0x0101 // map value 1 for both planes: the table at 0x4000 for 8x8 cells
#define ZOOM_1 1 // increment 1: no reduction
#define ZOOM_2 2 // increment 2: a 1/2 reduction
#define CYC_ALL_NONE 0xFFFF // all four timings of a register: no access
#define ZMCTL_OFF 0 // no reduction on either screen
#define CHCTLB_16_8X8 0 // NBG2 16 colours, 8x8 cells

// Base register values
#define TVMD_ON_320 0x8000 // Display on, 320x224
#define TVMD_ON_640 0x8002 // Display on, 640x224
#define RAMCTL_SPLIT_AB 0x0300 // VRAM-A and VRAM-B split
#define RAMCTL_NO_SPLIT_A 0x0200 // VRAM-A not split
#define RAMCTL_SPLIT_RBG 0x03C0 // Split, RDBSB1 = 3 (VRAM-B1 is RBG0)
#define CHCTLA_256_8x8 0x0010 // NBG0 256 colours, 8x8 cells
#define CHCTLA_16_8x8 0x0000 // NBG0 16 colours, 8x8 cells
#define CHCTLA_BITMAP_256 0x0012 // NBG0 bitmap, 256 colours
#define CHCTLA_2048 0x0020 // NBG0 2048 colours
// p. 61's colour counts (N0CHCN bits 6-4, N1CHCN bits 13-12, p. 60); the other screen's bits 0: 16 colours
#define CHCTLA_N0_32768 0x0030 // NBG0 32,768 colours, 8x8 cells
#define CHCTLA_N0_16M 0x0040 // NBG0 16,770,000 colours, 8x8 cells
#define CHCTLA_N1_256 0x1000 // NBG1 256 colours, 8x8 cells
#define CHCTLA_N1_2048 0x2000 // NBG1 2048 colours, 8x8 cells
#define CHCTLA_N1_32768 0x3000 // NBG1 32,768 colours, 8x8 cells
#define CHCTLB_N2N3_16 0x0000 // NBG2 and NBG3 16 colours, 8x8 cells
#define BGON_NBG0 0x0101 // NBG0 on, dot 0 not transparent
#define BGON_NBG0_NBG2 0x0105 // NBG0 and NBG2 on
#define BGON_NBG0_RBG0 0x0111 // NBG0 and RBG0 on
#define BGON_NBG0_TO_NBG3 0x010F // NBG0 to NBG3 on (N0ON-N3ON, bits 0-3, p. 48)
#define CHCTLA_N0N1_16 0x0000 // NBG0 and NBG1 16 colours, 8x8 cells (p. 60)
#define NBGS 4 // NBG0 to NBG3
// The banks in the order of their cycle pattern registers (p. 39)
#define BANK_A0 0
#define BANK_A1 1
#define BANK_B0 2
#define BANK_B1 3
#define BGON_NBG1_NBG3 0x000A // NBG1 and NBG3 on (N1ON bit 1, N3ON bit 3, p. 48)
#define BGON_NBG3 0x0008 // NBG3 alone on, as Janus's exception screen shows it (#136)
#define BGON_NBG3_RBG0 0x0018 // NBG3 and RBG0 on
#define RAMCTL_SPLIT_RBG_B0 0x0330 // Split, RDBSB0 = 3 (VRAM-B0 is RBG0's character patterns)
#define ZMCTL_N0ZMHF 0x0001 // NBG0 zoom 1/2 horizontal
#define ZMCTL_N0ZMQT 0x0002 // NBG0 zoom 1/4
#define SCRCTL_N0VCSC 0x0001 // NBG0 vertical cell scroll enable
#define PRINA_7 7 // NBG0 priority 7
#define PRINB_6 6 // NBG2 priority 6
#define PRINA_N0_7_N1_5 0x0507 // NBG0 priority 7, NBG1 priority 5 (bits 10-8, p. 209)
#define PRINB_N2_6_N3_4 0x0406 // NBG2 priority 6, NBG3 priority 4 (bits 10-8, p. 209)
// #249's scenes (pn_timing 0.1.0): every NBG at 256 colours, one pattern name and two character reads (Tables 3.2, 3.3)
#define CHCTLA_N0N1_256 0x1010 // NBG0 (N0CHCN bits 6-4) and NBG1 (N1CHCN bits 13-12) 256 colours, 8x8 cells (p. 60)
#define CHCTLB_N2N3_256 0x0022 // NBG2 (N2CHCN bit 1) and NBG3 (N3CHCN bit 5) 256 colours, 8x8 cells (p. 60)
#define BGON_NBG2_NBG3 0x000C // NBG2 and NBG3 on (N2ON bit 2, N3ON bit 3, p. 48)
#define BANKS 4 // A0, A1, B0, B1
#define CYC_WORD_HIGH_SHIFT 16 // pn_timing's words: CYCxxL (T0-T3) in the high half, CYCxxU (T4-T7) in the low
#define CYC_WORD_LOW_MASK 0xFFFFu
// #249's second disc (pn_timing 0.2.0): NBG k's page at (k + 1) x 4000H of the bank of its pattern name read. A map
// value names a 4000H-byte page here (two-word names, 64x64 cells, one-page planes, p. 74); MPOFN is 0.
#define BGON_NBG0_NBG1 0x0003 // NBG0 and NBG1 on (N0ON bit 0, N1ON bit 1, p. 48)
#define PAGE_BYTES 0x4000
#define MAP_BOTH(page) (((page) << 8) | (page)) // MPxxN's plane A (bits 5-0) and plane B (bits 13-8), p. 87
#define OR_N0_PAGE (0x24000 / PAGE_BYTES) // NBG0's page: 4000H of A1
#define OR_N1_PAGE (0x68000 / PAGE_BYTES) // NBG1's page: 8000H of B1
#define OR_PAGE_ADDR (0x24000 | 0x68000) // the page the console read for NBG1: C000H of B1

// Expected pixel colours: CRAM[0x11] = 0x7C11, each RGB555 channel times 8 (the emulator's expansion)
#define EXPECTED_R 136 // red 0x11
#define EXPECTED_G 0 // green 0
#define EXPECTED_B 248 // blue 0x1F
#define BACK_R 0 // the back screen: BKTAU/BKTAL at 0 point at VRAM 0, which is zero: black
#define BACK_G 0
#define BACK_B 0

namespace
{
	constexpr uint16_t cyc(int t0, int t1, int t2, int t3)
	{
		return static_cast<uint16_t>((t0 << (3 * CYC_FIELD_BITS)) | (t1 << (2 * CYC_FIELD_BITS)) | (t2 << CYC_FIELD_BITS) | t3);
	}

	struct Case
	{
		std::string name;
		std::function<void(saturn::SystemBus&)> setup;
		std::vector<std::string> expectedReport;
		std::vector<std::string> expectedLayers;
		bool checkPixel = false;
		int pixelR = 0, pixelG = 0, pixelB = 0;
	};

	void setupBase(saturn::SystemBus& bus)
	{
		// CRAM: 256 entries, entry i at bytes 2i (high) and 2i+1 (low) = 0x7C00 | i
		for(int i = 0; i < CRAM_COLOURS; i++)
		{
			uint16_t val = static_cast<uint16_t>(CRAM_BLUE | i);
			bus.cram[2 * i] = static_cast<uint8_t>(val >> 8);
			bus.cram[2 * i + 1] = static_cast<uint8_t>(val & 0xFF);
		}

		// VRAM: 8x8 character at 0x40, 64 bytes all 0x11
		for(int i = 0; i < CHAR_BYTES; i++)
			bus.vdp2Vram[VRAM_CHAR_ADDR + i] = CHAR_DOT;

		// Pattern name table at 0x4000: 4096 two-word entries, each {0x00, 0x00, 0x00, 0x02}
		for(int i = 0; i < PN_ENTRIES; i++)
		{
			int addr = VRAM_PNT_ADDR + i * PN_ENTRY_BYTES;
			bus.vdp2Vram[addr + PN_ENTRY_BYTES - 1] = PN_CHAR_NO;   // the other three bytes stay 0: palette 0, no flip
		}

		// Registers
		bus.writeWord(VDP2_REG_BASE + REG_TVMD, TVMD_ON_320);
		bus.writeWord(VDP2_REG_BASE + REG_RAMCTL, RAMCTL_SPLIT_AB);
		bus.writeWord(VDP2_REG_BASE + REG_CHCTLA, CHCTLA_256_8x8);
		bus.writeWord(VDP2_REG_BASE + REG_PNCN0, PNCN_TWO_WORDS);
		bus.writeWord(VDP2_REG_BASE + REG_PLSZ, PLSZ_1X1);
		bus.writeWord(VDP2_REG_BASE + REG_MPOFN, MPOFN_0);
		bus.writeWord(VDP2_REG_BASE + REG_MPABN0, MAP_AT_PN_TABLE);
		bus.writeWord(VDP2_REG_BASE + REG_MPCDN0, MAP_AT_PN_TABLE);
		bus.writeWord(VDP2_REG_BASE + REG_ZMXIN0, ZOOM_1);
		bus.writeWord(VDP2_REG_BASE + REG_ZMYIN0, ZOOM_1);
		bus.writeWord(VDP2_REG_BASE + REG_PRINA, PRINA_7);
		bus.writeWord(VDP2_REG_BASE + REG_BGON, BGON_NBG0);

		// Default cycle patterns: no access
		bus.writeWord(VDP2_REG_BASE + CYCA0L, CYC_ALL_NONE);
		bus.writeWord(VDP2_REG_BASE + CYCA0U, CYC_ALL_NONE);
		bus.writeWord(VDP2_REG_BASE + CYCA1L, CYC_ALL_NONE);
		bus.writeWord(VDP2_REG_BASE + CYCA1U, CYC_ALL_NONE);
		bus.writeWord(VDP2_REG_BASE + CYCB0L, CYC_ALL_NONE);
		bus.writeWord(VDP2_REG_BASE + CYCB0U, CYC_ALL_NONE);
		bus.writeWord(VDP2_REG_BASE + CYCB1L, CYC_ALL_NONE);
		bus.writeWord(VDP2_REG_BASE + CYCB1U, CYC_ALL_NONE);
	}

	// NBG1, NBG2 and NBG3 on the base scene's pattern name table, 16 colours (CHCTLB 0), priorities apart
	void setupOtherNbgs(saturn::SystemBus& bus)
	{
		bus.writeWord(VDP2_REG_BASE + REG_CHCTLB, CHCTLB_N2N3_16);
		bus.writeWord(VDP2_REG_BASE + REG_PNCN1, PNCN_TWO_WORDS);
		bus.writeWord(VDP2_REG_BASE + REG_PNCN2, PNCN_TWO_WORDS);
		bus.writeWord(VDP2_REG_BASE + REG_PNCN3, PNCN_TWO_WORDS);
		bus.writeWord(VDP2_REG_BASE + REG_MPABN1, MAP_AT_PN_TABLE);
		bus.writeWord(VDP2_REG_BASE + REG_MPCDN1, MAP_AT_PN_TABLE);
		bus.writeWord(VDP2_REG_BASE + REG_MPABN2, MAP_AT_PN_TABLE);
		bus.writeWord(VDP2_REG_BASE + REG_MPCDN2, MAP_AT_PN_TABLE);
		bus.writeWord(VDP2_REG_BASE + REG_MPABN3, MAP_AT_PN_TABLE);
		bus.writeWord(VDP2_REG_BASE + REG_MPCDN3, MAP_AT_PN_TABLE);
		bus.writeWord(VDP2_REG_BASE + REG_PRINA, PRINA_N0_7_N1_5);
		bus.writeWord(VDP2_REG_BASE + REG_PRINB, PRINB_N2_6_N3_4);
	}

	// p. 61's first case: NBG0 at the colours given, with NBG2 on. NBG0's reads are enough for 32,768 colours
	// (Table 3.3, p. 34: 1 pattern name, 4 character reads at x1), all four character reads in the range of
	// its pattern name read in T0 (Table 3.4: T0-T2, T4-T7); NBG2 at 16 colours gets its 1 and 1 in VRAM-B0.
	// Both pattern name reads are in VRAM-B0, as p. 33 asks (#133: before it NBG0's was in A0, which the
	// console does not read beside B0's).
	void setupNbg0Nbg2(saturn::SystemBus& bus, uint16_t chctla)
	{
		setupOtherNbgs(bus);
		bus.writeWord(VDP2_REG_BASE + REG_CHCTLA, chctla);
		bus.writeWord(VDP2_REG_BASE + REG_BGON, BGON_NBG0_NBG2);
		bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_NONE, CMD_N0CG, CMD_N0CG, CMD_NONE));
		bus.writeWord(VDP2_REG_BASE + CYCA1L, cyc(CMD_NONE, CMD_N0CG, CMD_N0CG, CMD_NONE));
		bus.writeWord(VDP2_REG_BASE + CYCB0L, cyc(CMD_N0PN, CMD_N2PN, CMD_N2CG, CMD_NONE));
	}

	// p. 61's second case: NBG0 at the colours given, with NBG1 to NBG3 on. NBG0's reads are enough for
	// 16,770,000 colours (Table 3.3: 1 pattern name, 8 character reads at x1), all eight in the range of its
	// pattern name read in T0 (Table 3.4); NBG1 to NBG3 at 16 colours get their 1 and 1 in VRAM-B0 and B1.
	// NBG0's pattern name read is in VRAM-B1 with NBG3's, so every pattern name is in B0 or B1, as p. 33 asks
	// (#133: before it NBG0's was in A0, which the console does not read beside B0's).
	void setupNbg0ToNbg3(saturn::SystemBus& bus, uint16_t chctla)
	{
		setupOtherNbgs(bus);
		bus.writeWord(VDP2_REG_BASE + REG_CHCTLA, chctla);
		bus.writeWord(VDP2_REG_BASE + REG_BGON, BGON_NBG0_TO_NBG3);
		bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_NONE, CMD_N0CG, CMD_N0CG, CMD_NONE));
		bus.writeWord(VDP2_REG_BASE + CYCA0U, cyc(CMD_N0CG, CMD_N0CG, CMD_NONE, CMD_NONE));
		bus.writeWord(VDP2_REG_BASE + CYCA1L, cyc(CMD_NONE, CMD_N0CG, CMD_N0CG, CMD_NONE));
		bus.writeWord(VDP2_REG_BASE + CYCA1U, cyc(CMD_N0CG, CMD_N0CG, CMD_NONE, CMD_NONE));
		bus.writeWord(VDP2_REG_BASE + CYCB0L, cyc(CMD_N1PN, CMD_N1CG, CMD_N2PN, CMD_N2CG));
		bus.writeWord(VDP2_REG_BASE + CYCB1L, cyc(CMD_N0PN, CMD_N3PN, CMD_N3CG, CMD_NONE));
	}

	// p. 61's third case: NBG1 at the colours given (NBG0 off), with NBG3 on. NBG1's reads are enough for
	// 32,768 colours (1 pattern name, 4 character reads, all in Table 3.4's range of T0); NBG3 at 16 colours
	// gets its 1 and 1 in VRAM-B0. Both pattern name reads are in VRAM-B0, as p. 33 asks (#133).
	void setupNbg1Nbg3(saturn::SystemBus& bus, uint16_t chctla)
	{
		setupOtherNbgs(bus);
		bus.writeWord(VDP2_REG_BASE + REG_CHCTLA, chctla);
		bus.writeWord(VDP2_REG_BASE + REG_BGON, BGON_NBG1_NBG3);
		bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_NONE, CMD_N1CG, CMD_N1CG, CMD_NONE));
		bus.writeWord(VDP2_REG_BASE + CYCA1L, cyc(CMD_NONE, CMD_N1CG, CMD_N1CG, CMD_NONE));
		bus.writeWord(VDP2_REG_BASE + CYCB0L, cyc(CMD_N1PN, CMD_N3PN, CMD_N3CG, CMD_NONE));
	}

#ifndef VDP2_CYCLES_FRAMES_ONLY
	std::string formatFault(const saturn::Vdp2::CycleFault& f)
	{
		return f.screen + " " + f.read + " " + (f.drawn ? "drawn" : "left-out") + " " + f.detail;
	}
#endif

	std::vector<std::string> getLayerNames(const saturn::Vdp2::Vdp2Config& cfg)
	{
		std::vector<std::string> names;
		for(const auto& l : cfg.layers)
			names.push_back(l.name);
		return names;
	}

	std::string joinNames(const std::vector<std::string>& names)
	{
		std::string out;
		for(size_t i = 0; i < names.size(); i++)
			out += (i ? ", " : "") + names[i];
		return out.empty() ? "(none)" : out;
	}
} // anonymous namespace

int main()
{
	std::vector<Case> cases;

	// 1. fed: Tables 3.2 and 3.3 (pp. 33-34): 256 colours at x1 need 1 pattern name and 2 character reads; given
	cases.push_back({
		"fed",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_N0CG, CMD_NONE));
		},
		{},
		{"nbg0"},
		true, EXPECTED_R, EXPECTED_G, EXPECTED_B
	});

	// 2. no-pattern-name: Table 3.2 (p. 33): a cell screen at x1 needs one pattern name read; none is reserved
	cases.push_back({
		"no-pattern-name",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_NONE, CMD_N0CG, CMD_N0CG, CMD_NONE));
		},
		{"nbg0 pattern-name left-out needed 1 reserved 0"},
		{},
		true, BACK_R, BACK_G, BACK_B
	});

	// 3. short-character: Table 3.3 (p. 34): 256 colours at x1 need two character reads; one is reserved
	cases.push_back({
		"short-character",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_NONE, CMD_NONE));
		},
		{"nbg0 character left-out needed 2 reserved 1"},
		{},
		true, BACK_R, BACK_G, BACK_B
	});

	// 4. vertical-cell-scroll-fed: p. 35: one vertical cell scroll table read a cycle, NBG0's in T0 or T1 (Figure 3.5); given
	cases.push_back({
		"vertical-cell-scroll-fed",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_SCRCTL, SCRCTL_N0VCSC);
			bus.writeWord(VDP2_REG_BASE + REG_VCSTAU, VCSTA_HIGH);
			bus.writeWord(VDP2_REG_BASE + REG_VCSTAL, VCSTA_LOW);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0VCS, CMD_N0PN, CMD_N0CG, CMD_N0CG));
		},
		{},
		{"nbg0"},
		true, EXPECTED_R, EXPECTED_G, EXPECTED_B
	});

	// 5. no-vertical-cell-scroll: p. 35: vertical cell scroll on needs its table read; none is reserved
	cases.push_back({
		"no-vertical-cell-scroll",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_SCRCTL, SCRCTL_N0VCSC);
			bus.writeWord(VDP2_REG_BASE + REG_VCSTAU, VCSTA_HIGH);
			bus.writeWord(VDP2_REG_BASE + REG_VCSTAL, VCSTA_LOW);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_NONE, CMD_N0PN, CMD_N0CG, CMD_N0CG));
		},
		{"nbg0 vertical-cell-scroll left-out needed 1 reserved 0"},
		{},
		true, BACK_R, BACK_G, BACK_B
	});

	// 6. half-not-doubled: ZMCTL up to 1/2 (p. 129) doubles Tables 3.2 and 3.3's reads: 2 and 4; the x1 counts are reserved
	cases.push_back({
		"half-not-doubled",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_ZMCTL, ZMCTL_N0ZMHF);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_N0CG, CMD_NONE));
		},
		{"nbg0 character left-out needed 4 reserved 2",
		 "nbg0 pattern-name left-out needed 2 reserved 1"},
		{},
		false, 0, 0, 0
	});

	// 7. half-doubled: ZMCTL up to 1/2: 2 pattern name and 4 character reads, over VRAM-A0 and A1
	cases.push_back({
		"half-doubled",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_ZMCTL, ZMCTL_N0ZMHF);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_N0CG, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCA1L, cyc(CMD_N0PN, CMD_N0CG, CMD_N0CG, CMD_NONE));
		},
		{},
		{"nbg0"},
		true, EXPECTED_R, EXPECTED_G, EXPECTED_B
	});

	// 8. quarter-not-quadrupled: ZMCTL up to 1/4 at 16 colours (p. 129) quadruples the reads: 4 and 4; half are reserved
	cases.push_back({
		"quarter-not-quadrupled",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_CHCTLA, CHCTLA_16_8x8);
			bus.writeWord(VDP2_REG_BASE + REG_ZMCTL, ZMCTL_N0ZMQT);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCA1L, cyc(CMD_N0PN, CMD_N0CG, CMD_NONE, CMD_NONE));
		},
		{"nbg0 character left-out needed 4 reserved 2",
		 "nbg0 pattern-name left-out needed 4 reserved 2"},
		{},
		false, 0, 0, 0
	});

	// 9. quarter-quadrupled: ZMCTL up to 1/4 at 16 colours: 4 pattern name and 4 character reads
	cases.push_back({
		"quarter-quadrupled",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_CHCTLA, CHCTLA_16_8x8);
			bus.writeWord(VDP2_REG_BASE + REG_ZMCTL, ZMCTL_N0ZMQT);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCA0U, cyc(CMD_N0PN, CMD_N0CG, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCA1L, cyc(CMD_N0PN, CMD_N0CG, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCA1U, cyc(CMD_N0PN, CMD_N0CG, CMD_NONE, CMD_NONE));
		},
		{},
		{"nbg0"},
		false, 0, 0, 0
	});

	// 10. nbg2-cannot-display: Table 5.2 (p. 130): NBG0 at 256 colours up to 1/2 takes NBG2 off the screen. NBG2's
	// pattern name read is in VRAM-A0 with NBG0's, so no pair of p. 33 holds pattern names in both banks (#133)
	cases.push_back({
		"nbg2-cannot-display",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_ZMCTL, ZMCTL_N0ZMHF);
			bus.writeWord(VDP2_REG_BASE + REG_BGON, BGON_NBG0_NBG2);
			bus.writeWord(VDP2_REG_BASE + REG_CHCTLB, CHCTLB_16_8X8);
			bus.writeWord(VDP2_REG_BASE + REG_PNCN2, PNCN_TWO_WORDS);
			bus.writeWord(VDP2_REG_BASE + REG_MPABN2, MAP_AT_PN_TABLE);
			bus.writeWord(VDP2_REG_BASE + REG_MPCDN2, MAP_AT_PN_TABLE);
			bus.writeWord(VDP2_REG_BASE + REG_PRINB, PRINB_6);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_N0CG, CMD_N2PN));
			bus.writeWord(VDP2_REG_BASE + CYCA1L, cyc(CMD_N0PN, CMD_N0CG, CMD_N0CG, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCB0L, cyc(CMD_N2CG, CMD_NONE, CMD_NONE, CMD_NONE));
		},
		{"nbg2 cannot-display left-out nbg0 at 256 colours up to 1/2"},
		{"nbg0"},
		false, 0, 0, 0
	});

	// 11. nbg2-control: Table 5.2's control: NBG0 at x1, both screens fed and shown (pattern names in A0, as in 10)
	cases.push_back({
		"nbg2-control",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_ZMCTL, ZMCTL_OFF);
			bus.writeWord(VDP2_REG_BASE + REG_BGON, BGON_NBG0_NBG2);
			bus.writeWord(VDP2_REG_BASE + REG_CHCTLB, CHCTLB_16_8X8);
			bus.writeWord(VDP2_REG_BASE + REG_PNCN2, PNCN_TWO_WORDS);
			bus.writeWord(VDP2_REG_BASE + REG_MPABN2, MAP_AT_PN_TABLE);
			bus.writeWord(VDP2_REG_BASE + REG_MPCDN2, MAP_AT_PN_TABLE);
			bus.writeWord(VDP2_REG_BASE + REG_PRINB, PRINB_6);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_N0CG, CMD_N2PN));
			bus.writeWord(VDP2_REG_BASE + CYCB0L, cyc(CMD_N2CG, CMD_NONE, CMD_NONE, CMD_NONE));
		},
		{},
		{"nbg0", "nbg2"},
		false, 0, 0, 0
	});

	// 12. a1-ignored-unsplit: p. 40: with VRAM-A not split the A1 register is ignored, so its character read does not count
	cases.push_back({
		"a1-ignored-unsplit",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_RAMCTL, RAMCTL_NO_SPLIT_A);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCA1L, cyc(CMD_NONE, CMD_N0CG, CMD_NONE, CMD_NONE));
		},
		{"nbg0 character left-out needed 2 reserved 1"},
		{},
		false, 0, 0, 0
	});

	// 13. a1-counted-split: p. 40's control: with VRAM-A split the A1 read counts
	cases.push_back({
		"a1-counted-split",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_RAMCTL, RAMCTL_SPLIT_AB);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCA1L, cyc(CMD_NONE, CMD_N0CG, CMD_NONE, CMD_NONE));
		},
		{},
		{"nbg0"},
		false, 0, 0, 0
	});

	// 14. hires-ignores-t4-t7: p. 31: a hi-res cycle is four accesses, T0-T3, so reads in T4-T7 do not happen
	cases.push_back({
		"hires-ignores-t4-t7",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_TVMD, TVMD_ON_640);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_NONE, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCA0U, cyc(CMD_N0CG, CMD_N0CG, CMD_NONE, CMD_NONE));
		},
		{"nbg0 character left-out needed 2 reserved 0"},
		{},
		false, 0, 0, 0
	});

	// 15. normal-counts-t4-t7: p. 31's control: a normal cycle is eight accesses
	cases.push_back({
		"normal-counts-t4-t7",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_TVMD, TVMD_ON_320);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_NONE, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCA0U, cyc(CMD_N0CG, CMD_N0CG, CMD_NONE, CMD_NONE));
		},
		{},
		{"nbg0"},
		false, 0, 0, 0
	});

	// 16. rbg0-takes-b1: pp. 31, 149: a bank RAMCTL gives to RBG0 ignores its cycle pattern while RBG0 is displayed
	cases.push_back({
		"rbg0-takes-b1",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_BGON, BGON_NBG0_RBG0);
			bus.writeWord(VDP2_REG_BASE + REG_RAMCTL, RAMCTL_SPLIT_RBG);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCB1L, cyc(CMD_NONE, CMD_N0CG, CMD_NONE, CMD_NONE));
		},
		{"nbg0 character left-out needed 2 reserved 1"},
		{"rbg0"},
		false, 0, 0, 0
	});

	// 17. b1-counted-without-rbg0: pp. 31, 149's control: without RBG0 the B1 read counts
	cases.push_back({
		"b1-counted-without-rbg0",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_BGON, BGON_NBG0);
			bus.writeWord(VDP2_REG_BASE + REG_RAMCTL, RAMCTL_SPLIT_AB);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCB1L, cyc(CMD_NONE, CMD_N0CG, CMD_NONE, CMD_NONE));
		},
		{},
		{"nbg0"},
		false, 0, 0, 0
	});

	// 18. bitmap-fed: Table 3.3 (p. 34): a 256-colour bitmap needs 2 bitmap reads and no pattern name read
	cases.push_back({
		"bitmap-fed",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_CHCTLA, CHCTLA_BITMAP_256);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0CG, CMD_N0CG, CMD_NONE, CMD_NONE));
		},
		{},
		{"nbg0"},
		false, 0, 0, 0
	});

	// 19. bitmap-short: Table 3.3: one bitmap read of the two needed
	cases.push_back({
		"bitmap-short",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_CHCTLA, CHCTLA_BITMAP_256);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_NONE, CMD_N0CG, CMD_NONE, CMD_NONE));
		},
		{"nbg0 character left-out needed 2 reserved 1"},
		{},
		false, 0, 0, 0
	});

	// 20. character-timing: Table 3.4 (p. 34): after a pattern name read in T7 only T3 may hold character reads; reported, drawn
	cases.push_back({
		"character-timing",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0CG, CMD_N0CG, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCA0U, cyc(CMD_NONE, CMD_NONE, CMD_NONE, CMD_N0PN));
		},
		{"nbg0 character-timing drawn pattern name at t7: 0 of 2 in table 3.4's range"},
		{"nbg0"},
		false, 0, 0, 0
	});

	// 21. zoom-past-zmctl: p. 129: the increment must not exceed ZMCTL's range (x1 here); reported, drawn
	cases.push_back({
		"zoom-past-zmctl",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_ZMXIN0, ZOOM_2);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_N0CG, CMD_NONE));
		},
		{"nbg0 reduction drawn increment 2 past zmctl x1"},
		{"nbg0"},
		false, 0, 0, 0
	});

	// 22. reduction-not-allowed: p. 129: up to 1/2 only at 16 or 256 colours, not 2048; reported, drawn
	cases.push_back({
		"reduction-not-allowed",
		[](saturn::SystemBus& bus) {
			bus.writeWord(VDP2_REG_BASE + REG_CHCTLA, CHCTLA_2048);
			bus.writeWord(VDP2_REG_BASE + REG_ZMCTL, ZMCTL_N0ZMHF);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N0CG, CMD_N0CG, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCA1L, cyc(CMD_N0PN, CMD_N0CG, CMD_N0CG, CMD_NONE));
		},
		{"nbg0 reduction drawn zmctl 1/2 not allowed at 2048 colours"},
		{"nbg0"},
		false, 0, 0, 0
	});

	// 23-24. nbg0-2048 / nbg0-32768-takes-nbg2: p. 61: NBG0 at 2048 or 32,768 colours takes NBG2 off the screen
	cases.push_back({
		"nbg0-2048-takes-nbg2",
		[](saturn::SystemBus& bus) { setupNbg0Nbg2(bus, CHCTLA_2048); },
		{"nbg2 cannot-display left-out nbg0 at 2048 colours"},
		{"nbg0"},
		false, 0, 0, 0
	});
	cases.push_back({
		"nbg0-32768-takes-nbg2",
		[](saturn::SystemBus& bus) { setupNbg0Nbg2(bus, CHCTLA_N0_32768); },
		{"nbg2 cannot-display left-out nbg0 at 32768 colours"},
		{"nbg0"},
		false, 0, 0, 0
	});

	// 25. nbg0-256-keeps-nbg2: p. 61's control: the same screens with NBG0 at 256 colours, nothing taken off
	cases.push_back({
		"nbg0-256-keeps-nbg2",
		[](saturn::SystemBus& bus) { setupNbg0Nbg2(bus, CHCTLA_256_8x8); },
		{},
		{"nbg0", "nbg2"},
		false, 0, 0, 0
	});

	// 26. nbg0-16m-takes-nbg1-to-nbg3: p. 61: NBG0 at 16,770,000 colours takes NBG1 to NBG3 off the screen
	cases.push_back({
		"nbg0-16m-takes-nbg1-to-nbg3",
		[](saturn::SystemBus& bus) { setupNbg0ToNbg3(bus, CHCTLA_N0_16M); },
		{"nbg1 cannot-display left-out nbg0 at 16770000 colours",
		 "nbg2 cannot-display left-out nbg0 at 16770000 colours",
		 "nbg3 cannot-display left-out nbg0 at 16770000 colours"},
		{"nbg0"},
		false, 0, 0, 0
	});

	// 27. nbg0-256-keeps-nbg1-to-nbg3: p. 61's control: the same screens with NBG0 at 256 colours
	cases.push_back({
		"nbg0-256-keeps-nbg1-to-nbg3",
		[](saturn::SystemBus& bus) { setupNbg0ToNbg3(bus, CHCTLA_256_8x8); },
		{},
		{"nbg0", "nbg1", "nbg2", "nbg3"},
		false, 0, 0, 0
	});

	// 28-29. nbg1-2048 / nbg1-32768-takes-nbg3: p. 61: NBG1 at 2048 or 32,768 colours takes NBG3 off the screen
	cases.push_back({
		"nbg1-2048-takes-nbg3",
		[](saturn::SystemBus& bus) { setupNbg1Nbg3(bus, CHCTLA_N1_2048); },
		{"nbg3 cannot-display left-out nbg1 at 2048 colours"},
		{"nbg1"},
		false, 0, 0, 0
	});
	cases.push_back({
		"nbg1-32768-takes-nbg3",
		[](saturn::SystemBus& bus) { setupNbg1Nbg3(bus, CHCTLA_N1_32768); },
		{"nbg3 cannot-display left-out nbg1 at 32768 colours"},
		{"nbg1"},
		false, 0, 0, 0
	});

	// 30. nbg1-256-keeps-nbg3: p. 61's control: the same screens with NBG1 at 256 colours
	cases.push_back({
		"nbg1-256-keeps-nbg3",
		[](saturn::SystemBus& bus) { setupNbg1Nbg3(bus, CHCTLA_N1_256); },
		{},
		{"nbg1", "nbg3"},
		false, 0, 0, 0
	});

	// The console's rule (#136, docs/decisions.md): NBG3 at 16 colours with its reads in VRAM-B1 at T3 (character) and
	// T7 (pattern name), as dbgio's VDP2 device sets them for Janus's exception screen. On the US Model 2, VRAM-B0 at
	// CPU read/write in T3 and T7 (libsgl's base state, T1 to T7) leaves NBG3 off the screen; B0 at CPU in other
	// timings, VRAM-A0 and A1 at CPU in every timing, B0 at another screen's read, or B0 taken by RBG0 do not.
	// A helper: NBG3 alone, its two reads in B1
	const auto nbg3InB1 = [](saturn::SystemBus& bus) {
		setupOtherNbgs(bus);
		bus.writeWord(VDP2_REG_BASE + REG_BGON, BGON_NBG3);
		bus.writeWord(VDP2_REG_BASE + CYCB1L, cyc(CMD_NONE, CMD_NONE, CMD_NONE, CMD_N3CG));
		bus.writeWord(VDP2_REG_BASE + CYCB1U, cyc(CMD_NONE, CMD_NONE, CMD_NONE, CMD_N3PN));
	};

	// 23. cpu-timing-other-half: B0 at CPU read/write in T1 to T7 takes T3 and T7 from B1; NBG3 is left without its
	// reads and out of the frame (the console: the probe's sgl disc, the sweep's base)
	cases.push_back({
		"cpu-timing-other-half",
		[nbg3InB1](saturn::SystemBus& bus) {
			nbg3InB1(bus);
			bus.writeWord(VDP2_REG_BASE + CYCB0L, cyc(CMD_NONE, CMD_CPU, CMD_CPU, CMD_CPU));
			bus.writeWord(VDP2_REG_BASE + CYCB0U, cyc(CMD_CPU, CMD_CPU, CMD_CPU, CMD_CPU));
		},
		{"nbg3 cpu-timing drawn t3 of vram-b1 taken by cpu read/write in vram-b0",
		 "nbg3 cpu-timing drawn t7 of vram-b1 taken by cpu read/write in vram-b0",
		 "nbg3 character left-out needed 1 reserved 0",
		 "nbg3 pattern-name left-out needed 1 reserved 0"},
		{},
		false, 0, 0, 0
	});

	// 24. cpu-timing-other-timings: B0 at CPU read/write in T1, T2, T4, T5 and T6 only: NBG3's T3 and T7 stay its own
	// (the console: the second sweep's "CPU all but T3 T7")
	cases.push_back({
		"cpu-timing-other-timings",
		[nbg3InB1](saturn::SystemBus& bus) {
			nbg3InB1(bus);
			bus.writeWord(VDP2_REG_BASE + CYCB0L, cyc(CMD_NONE, CMD_CPU, CMD_CPU, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCB0U, cyc(CMD_CPU, CMD_CPU, CMD_CPU, CMD_NONE));
		},
		{},
		{"nbg3"},
		false, 0, 0, 0
	});

	// 25. cpu-timing-vram-a: A0 and A1 at CPU read/write in T1 to T7 take nothing from VRAM-B (the console: the second
	// sweep's "B0 FFFF, A0 A1 FEEE")
	cases.push_back({
		"cpu-timing-vram-a",
		[nbg3InB1](saturn::SystemBus& bus) {
			nbg3InB1(bus);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_NONE, CMD_CPU, CMD_CPU, CMD_CPU));
			bus.writeWord(VDP2_REG_BASE + CYCA0U, cyc(CMD_CPU, CMD_CPU, CMD_CPU, CMD_CPU));
			bus.writeWord(VDP2_REG_BASE + CYCA1L, cyc(CMD_NONE, CMD_CPU, CMD_CPU, CMD_CPU));
			bus.writeWord(VDP2_REG_BASE + CYCA1U, cyc(CMD_CPU, CMD_CPU, CMD_CPU, CMD_CPU));
		},
		{},
		{"nbg3"},
		false, 0, 0, 0
	});

	// 26. cpu-timing-screen-read: B0 at NBG0's pattern name read in every timing, NBG0 off, takes nothing (the console:
	// the second sweep's "NBG0 PN (0000)")
	cases.push_back({
		"cpu-timing-screen-read",
		[nbg3InB1](saturn::SystemBus& bus) {
			nbg3InB1(bus);
			bus.writeWord(VDP2_REG_BASE + CYCB0L, cyc(CMD_N0PN, CMD_N0PN, CMD_N0PN, CMD_N0PN));
			bus.writeWord(VDP2_REG_BASE + CYCB0U, cyc(CMD_N0PN, CMD_N0PN, CMD_N0PN, CMD_N0PN));
		},
		{},
		{"nbg3"},
		false, 0, 0, 0
	});

	// 27. cpu-timing-rbg0-bank: B0 RBG0's while RBG0 is displayed: its cycle pattern is ignored (pp. 31, 149), CPU
	// timings included (the console: cheviman/saturn-fullset#16's 18 discs under libsgl's state with RBG0 on)
	cases.push_back({
		"cpu-timing-rbg0-bank",
		[nbg3InB1](saturn::SystemBus& bus) {
			nbg3InB1(bus);
			bus.writeWord(VDP2_REG_BASE + REG_BGON, BGON_NBG3_RBG0);
			bus.writeWord(VDP2_REG_BASE + REG_RAMCTL, RAMCTL_SPLIT_RBG_B0);
			bus.writeWord(VDP2_REG_BASE + CYCB0L, cyc(CMD_NONE, CMD_CPU, CMD_CPU, CMD_CPU));
			bus.writeWord(VDP2_REG_BASE + CYCB0U, cyc(CMD_CPU, CMD_CPU, CMD_CPU, CMD_CPU));
		},
		{},
		{"nbg3", "rbg0"},
		false, 0, 0, 0
	});

	// The console's rule (#133, docs/decisions.md): pattern names are read from two banks at most, one of VRAM-A0
	// and B0 and one of A1 and B1 (p. 33, Figure 3.3); when both banks of a pair hold pattern name reads, the A
	// bank's are not made. Measured with cc_ratio's scene, four NBGs at 16 colours, each with its pattern name read
	// at T0 and its character read at T1 of one bank. A helper: NBG k's two reads in the bank given
	const auto fourNbgs = [](saturn::SystemBus& bus, const int bankOf[NBGS]) {
		static const int cyclo[NBGS] = { CYCA0L, CYCA1L, CYCB0L, CYCB1L };
		setupOtherNbgs(bus);
		bus.writeWord(VDP2_REG_BASE + REG_CHCTLA, CHCTLA_N0N1_16);
		bus.writeWord(VDP2_REG_BASE + REG_BGON, BGON_NBG0_TO_NBG3);
		for(int k = 0; k < NBGS; k++)
			bus.writeWord(VDP2_REG_BASE + cyclo[bankOf[k]], cyc(CMD_N0PN + k, CMD_N0CG + k, CMD_NONE, CMD_NONE));
	};

	// 28. pn-four-banks: NBG k in bank k (cc_ratio 0.1, the console 29-11-2026): NBG0 (A0) and NBG1 (A1) lose their
	// pattern names to NBG2's (B0) and NBG3's (B1) and are left out
	cases.push_back({
		"pn-four-banks",
		[fourNbgs](saturn::SystemBus& bus) { static const int banks[NBGS] = { BANK_A0, BANK_A1, BANK_B0, BANK_B1 }; fourNbgs(bus, banks); },
		{"nbg0 pattern-name-bank drawn t0 of vram-a0 lost to pattern names in vram-b0",
		 "nbg0 pattern-name left-out needed 1 reserved 0",
		 "nbg1 pattern-name-bank drawn t0 of vram-a1 lost to pattern names in vram-b1",
		 "nbg1 pattern-name left-out needed 1 reserved 0"},
		{"nbg2", "nbg3"},
		false, 0, 0, 0
	});

	// 29. pn-four-banks-swapped: VRAM-A and VRAM-B swapped (cc_ratio_swapped, the console 04-12-2026): now NBG2 (A0) and
	// NBG3 (A1) lose theirs and NBG0 (B0) and NBG1 (B1) are drawn: the bank loses, not the screen
	cases.push_back({
		"pn-four-banks-swapped",
		[fourNbgs](saturn::SystemBus& bus) { static const int banks[NBGS] = { BANK_B0, BANK_B1, BANK_A0, BANK_A1 }; fourNbgs(bus, banks); },
		{"nbg2 pattern-name-bank drawn t0 of vram-a0 lost to pattern names in vram-b0",
		 "nbg2 pattern-name left-out needed 1 reserved 0",
		 "nbg3 pattern-name-bank drawn t0 of vram-a1 lost to pattern names in vram-b1",
		 "nbg3 pattern-name left-out needed 1 reserved 0"},
		{"nbg0", "nbg1"},
		false, 0, 0, 0
	});

	// 30. pn-two-banks: the control, the rule kept: every pattern name in A0 and A1, the characters in B0 and B1,
	// all four drawn
	cases.push_back({
		"pn-two-banks",
		[](saturn::SystemBus& bus) {
			setupOtherNbgs(bus);
			bus.writeWord(VDP2_REG_BASE + REG_CHCTLA, CHCTLA_N0N1_16);
			bus.writeWord(VDP2_REG_BASE + REG_BGON, BGON_NBG0_TO_NBG3);
			bus.writeWord(VDP2_REG_BASE + CYCA0L, cyc(CMD_N0PN, CMD_N2PN, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCA1L, cyc(CMD_N1PN, CMD_N3PN, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCB0L, cyc(CMD_N0CG, CMD_N2CG, CMD_NONE, CMD_NONE));
			bus.writeWord(VDP2_REG_BASE + CYCB1L, cyc(CMD_N1CG, CMD_N3CG, CMD_NONE, CMD_NONE));
		},
		{},
		{"nbg0", "nbg1", "nbg2", "nbg3"},
		false, 0, 0, 0
	});

	// #249 (pn_timing 0.1.0, the console 10-12-2026, docs/decisions.md): pattern names in both banks of a pair at
	// DIFFERENT timings are all read; the cut of #133 is only at the same timing. Each scene is a page of the disc:
	// its four cycle pattern words (A0, A1, B0, B1) and its screens on, every NBG at 256 colours. At the same timing
	// the B screen reads at the OR of the two pages' addresses (the second disc, pn-same-or). A helper:
	const auto pnTiming = [](saturn::SystemBus& bus, const uint32_t words[BANKS], uint16_t bgon) {
		static const int cycL[BANKS] = { CYCA0L, CYCA1L, CYCB0L, CYCB1L };
		static const int cycU[BANKS] = { CYCA0U, CYCA1U, CYCB0U, CYCB1U };
		setupOtherNbgs(bus);
		bus.writeWord(VDP2_REG_BASE + REG_CHCTLA, CHCTLA_N0N1_256);
		bus.writeWord(VDP2_REG_BASE + REG_CHCTLB, CHCTLB_N2N3_256);
		bus.writeWord(VDP2_REG_BASE + REG_BGON, bgon);
		for(int b = 0; b < BANKS; b++)
		{
			bus.writeWord(VDP2_REG_BASE + cycL[b], static_cast<uint16_t>(words[b] >> CYC_WORD_HIGH_SHIFT));
			bus.writeWord(VDP2_REG_BASE + cycU[b], static_cast<uint16_t>(words[b] & CYC_WORD_LOW_MASK));
		}
	};

	// 31. pn-1003-logo: the Japanese boot ROM 1.003's logo layout, NBG3's pattern names at T2 of A1, NBG2's at T0 of
	// B1 (page 1): both drawn
	cases.push_back({
		"pn-1003-logo",
		[pnTiming](saturn::SystemBus& bus) { static const uint32_t w[BANKS] = { 0x7744FFFFu, 0xFF30FFFFu, 0x6655FFFFu, 0x21FFFFFFu }; pnTiming(bus, w, BGON_NBG2_NBG3); },
		{},
		{"nbg2", "nbg3"},
		false, 0, 0, 0
	});

	// 32. pn-1003-logo-four: the same words with the four on, NBG0's pattern names at T3 of A1 and NBG1's at T1 of B1
	// (page 2): all four drawn
	cases.push_back({
		"pn-1003-logo-four",
		[pnTiming](saturn::SystemBus& bus) { static const uint32_t w[BANKS] = { 0x7744FFFFu, 0xFF30FFFFu, 0x6655FFFFu, 0x21FFFFFFu }; pnTiming(bus, w, BGON_NBG0_TO_NBG3); },
		{},
		{"nbg0", "nbg1", "nbg2", "nbg3"},
		false, 0, 0, 0
	});

	// 33. pn-reverse: NBG3's at T0 of A1, NBG2's at T2 of B1, NBG0's at T1 of A1, NBG1's at T3 of B1 (page 3): all
	// four drawn
	cases.push_back({
		"pn-reverse",
		[pnTiming](saturn::SystemBus& bus) { static const uint32_t w[BANKS] = { 0x7744FFFFu, 0x30FFFFFFu, 0x6655FFFFu, 0xFF21FFFFu }; pnTiming(bus, w, BGON_NBG0_TO_NBG3); },
		{},
		{"nbg0", "nbg1", "nbg2", "nbg3"},
		false, 0, 0, 0
	});

	// 34. pn-pair-a0-b0: the other pair, NBG3's at T2 of A0, NBG2's at T0 of B0, NBG0's at T3 of A0, NBG1's at T1 of
	// B0 (page 5): all four drawn
	cases.push_back({
		"pn-pair-a0-b0",
		[pnTiming](saturn::SystemBus& bus) { static const uint32_t w[BANKS] = { 0xFF30FFFFu, 0x7744FFFFu, 0x21FFFFFFu, 0x6655FFFFu }; pnTiming(bus, w, BGON_NBG0_TO_NBG3); },
		{},
		{"nbg0", "nbg1", "nbg2", "nbg3"},
		false, 0, 0, 0
	});

	// 35. pn-rule-kept: the control keeping p. 33, the pattern names in A1 and B0 (page 6): all four drawn
	cases.push_back({
		"pn-rule-kept",
		[pnTiming](saturn::SystemBus& bus) { static const uint32_t w[BANKS] = { 0x7744FFFFu, 0xFF30FFFFu, 0x21FFFFFFu, 0x6655FFFFu }; pnTiming(bus, w, BGON_NBG0_TO_NBG3); },
		{},
		{"nbg0", "nbg1", "nbg2", "nbg3"},
		false, 0, 0, 0
	});

	// 36. pn-1003-logo-alone: only NBG2's and NBG3's reads in the cycle patterns, NBG3's pattern names at T2 of A1,
	// NBG2's at T0 of B1 (page 7): both drawn
	cases.push_back({
		"pn-1003-logo-alone",
		[pnTiming](saturn::SystemBus& bus) { static const uint32_t w[BANKS] = { 0x77FFFFFFu, 0xFF3FFFFFu, 0x66FFFFFFu, 0x2FFFFFFFu }; pnTiming(bus, w, BGON_NBG2_NBG3); },
		{},
		{"nbg2", "nbg3"},
		false, 0, 0, 0
	});

	// 37. pn-far: NBG3's at T4 of A1, NBG2's at T0 of B1 (page 9): both drawn
	cases.push_back({
		"pn-far",
		[pnTiming](saturn::SystemBus& bus) { static const uint32_t w[BANKS] = { 0x77FFFFFFu, 0xFFFF3FFFu, 0x66FFFFFFu, 0x2FFFFFFFu }; pnTiming(bus, w, BGON_NBG2_NBG3); },
		{},
		{"nbg2", "nbg3"},
		false, 0, 0, 0
	});

	// 38. pn-same-or: the second disc's page 1, NBG0's pattern names at T1 of A1 (its page at 4000H of A1) against
	// NBG1's at T1 of B1 (its page at 8000H of B1): NBG0 is left out and NBG1 draws the page at C000H of B1, the OR of
	// the two; its own page is blank (character 0, all transparent), so the pixel is the OR page's, not the back
	// screen's
	cases.push_back({
		"pn-same-or",
		[pnTiming](saturn::SystemBus& bus) {
			static const uint32_t w[BANKS] = { 0xFF44FFFFu, 0xF0FFFFFFu, 0xFF55FFFFu, 0xF1FFFFFFu };
			pnTiming(bus, w, BGON_NBG0_NBG1);
			bus.writeWord(VDP2_REG_BASE + REG_MPABN0, MAP_BOTH(OR_N0_PAGE));
			bus.writeWord(VDP2_REG_BASE + REG_MPCDN0, MAP_BOTH(OR_N0_PAGE));
			bus.writeWord(VDP2_REG_BASE + REG_MPABN1, MAP_BOTH(OR_N1_PAGE));
			bus.writeWord(VDP2_REG_BASE + REG_MPCDN1, MAP_BOTH(OR_N1_PAGE));
			for(int i = 0; i < PN_ENTRIES; i++)
				bus.vdp2Vram[OR_PAGE_ADDR + i * PN_ENTRY_BYTES + PN_ENTRY_BYTES - 1] = PN_CHAR_NO;
		},
		{"nbg0 pattern-name-bank drawn t1 of vram-a1 lost to pattern names in vram-b1",
		 "nbg0 pattern-name left-out needed 1 reserved 0",
		 "nbg1 pattern-name-or drawn t1 of vram-b1 read at the or of its address and nbg0's"},
		{"nbg1"},
		true, EXPECTED_R, EXPECTED_G, EXPECTED_B
	});

	int totalCases = static_cast<int>(cases.size());
	int failCases = 0;

	for(const auto& c : cases)
	{
		auto bus = std::make_unique<saturn::SystemBus>();
		auto vdp2 = std::make_unique<saturn::Vdp2>(bus.get());

		setupBase(*bus);
		c.setup(*bus);

		std::vector<std::string> diffs;
		// configFromRegisters() returns a config the caller owns (new)
		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(vdp2->configFromRegisters());
		if(cfg->displayOff)
		{
			std::printf("%s: FAIL\n\tno config (display off)\n", c.name.c_str());
			failCases++;
			continue;
		}

#ifndef VDP2_CYCLES_FRAMES_ONLY
		// the report, line for line and in order
		std::vector<std::string> gotReport;
		for(const auto& f : cfg->cycleFaults)
			gotReport.push_back(formatFault(f));
		if(gotReport != c.expectedReport)
		{
			diffs.push_back("expected report:");
			for(const auto& line : c.expectedReport) diffs.push_back("\t" + line);
			diffs.push_back("got report:");
			for(const auto& line : gotReport) diffs.push_back("\t" + line);
		}
#endif

		// the screens left in the frame
		const std::vector<std::string> gotLayers = getLayerNames(*cfg);
		if(gotLayers != c.expectedLayers)
			diffs.push_back("expected layers: " + joinNames(c.expectedLayers) + "; got: " + joinNames(gotLayers));

		// the pixel at (0, 0)
		if(c.checkPixel)
		{
			vdp2->render(cfg.get());
			const int r = vdp2->fb[0], g = vdp2->fb[1], b = vdp2->fb[2];
			if(r != c.pixelR || g != c.pixelG || b != c.pixelB)
				diffs.push_back("expected pixel (" + std::to_string(c.pixelR) + "," + std::to_string(c.pixelG) + ","
					+ std::to_string(c.pixelB) + "), got (" + std::to_string(r) + "," + std::to_string(g) + "," + std::to_string(b) + ")");
		}

		if(diffs.empty())
			std::printf("%s: ok\n", c.name.c_str());
		else
		{
			std::printf("%s: FAIL\n", c.name.c_str());
			for(const auto& d : diffs) std::printf("\t%s\n", d.c_str());
			failCases++;
		}
	}

	std::printf("VDP2 cycle patterns: %d cases, %d fail\n", totalCases, failCases);
	return (failCases == 0) ? 0 : 1;
}