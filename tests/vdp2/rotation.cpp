/**
 *    Name:         rotation.cpp
 *    Description:  VDP2 rotation planes against the VDP2 manual's rules (ST-058-R2), #26: screen-over 1 draws
 *                  OVPNRA's character outside the plane, a table changed between lines moves the lines below when
 *                  RPRCTL reads Xst again, and a 2-word coefficient's line colour data colours each line; each with
 *                  its control (screen-over 0, RPRCTL 0, KLCE off, 1-word coefficients). The expected CRAM index of
 *                  every pixel comes from the registers and the manual, not from a run. Built against the VDP2
 *                  before #26 (the two latch calls as no-ops) the three cases and the RPRCTL 0 control fail: that
 *                  build read the table once, at the frame's end, after the change.
 *                  #199: the Hcnt and Vcnt of a 704-dot and of a double-density screen, one per two dots and one per
 *                  field line, in the coordinates and in the coefficient table's address. The expected values are
 *                  Mednafen 1.29's recorded rule (ST-058-R2 p.146 names the counters and not their unit; not measured
 *                  on a console, #258), with 320 x 224 as the control, one per dot and per line.
 *                  #344: the same coefficient table in VRAM and, with RAMCTL's CRKTE, in colour RAM gives the same
 *                  picture, the one its entries say; on the VDP2 before it the colour RAM half of each pair fails.
 *                  #194: with no VRAM bank for the coefficients a table is read per line, delta KAx moving nothing (p.163);
 *                  on the VDP2 before it the two _nobank cases fail.
 *                  #379: RPMD 2 and 3 with parameter A's plane size different from B's (RAPLSZ, RBPLSZ, p.80): each
 *                  parameter's pages and screen-over limits are its own size's; on the VDP2 before it, which mapped B
 *                  with A's size, the eight cases with two sizes fail and the four with one size pass.
 *                  #381: RPMD 2 and 3 with a bitmap: parameter B's dots come from MPOFR's RBMP address; on the VDP2 before
 *                  it, which read them from A's, the four cases with two addresses fail and the two with one pass.
 *    Version:      0.6.0
 *    Created:      22-11-2026
 *    Modified:     28-12-2026 (0.6.0: #381; 0.5.0: #379), 26-12-2026 (0.4.0: #194; 0.3.0: #199; 0.2.0: #344), 22-11-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "vdp2/vdp2.h"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{
	// VDP2 register base on the Saturn bus (vdp2.js: bus.writeWord(0x05F80000 + offset, value))
	constexpr uint32_t VDP2_REG_BASE = 0x05F80000u;

	// VDP2 register offsets (VDP2 manual ST-058-R2, the register list of chapter 15)
	constexpr uint16_t REG_TVMD = 0x00;
	constexpr uint16_t REG_RAMCTL = 0x0E;
	constexpr uint16_t REG_BGON = 0x20;
	constexpr uint16_t REG_CHCTLB = 0x2A;
	constexpr uint16_t REG_PNCR = 0x32;
	constexpr uint16_t REG_PLSZ = 0x3A;
	constexpr uint16_t REG_MPOFR = 0x3E;
	constexpr uint16_t REG_MPABRA = 0x50;   // the first of RBG0's 8 map registers, one word apart
	constexpr uint16_t REG_MPABRB = 0x60;   // and of parameter B's
	constexpr int MAP_REGS = 8;
	constexpr uint16_t REG_LCTAU = 0xA8;
	constexpr uint16_t REG_LCTAL = 0xAA;
	constexpr uint16_t REG_RPMD = 0xB0;
	constexpr uint16_t REG_RPRCTL = 0xB2;
	constexpr uint16_t REG_KTCTL = 0xB4;
	constexpr uint16_t REG_KTAOF = 0xB6;
	constexpr uint16_t REG_OVPNRA = 0xB8;
	constexpr uint16_t REG_RPTAU = 0xBC;
	constexpr uint16_t REG_RPTAL = 0xBE;
	constexpr uint16_t REG_LNCLEN = 0xE8;
	constexpr uint16_t REG_CCCTL = 0xEC;
	constexpr uint16_t REG_PRIR = 0xFC;

	// register values of the scene, with the bits they set
	constexpr uint16_t TVMD_320X224 = 0x8000;        // DISP on, HRESO 0, VRESO 0 (p.16)
	constexpr uint16_t TVMD_704 = 0x0003;            // HRESO 011: 704 dots (p.16)
	constexpr uint16_t TVMD_DOUBLE_DENSITY = 0x00C0; // LSMD 11 (p.16)
	constexpr uint16_t CHCTLB_R0_256 = 0x1000;       // R0CHCN = 1: 256 colours, 8x8 cells (p.60)
	constexpr uint16_t MAP_PLANES_AT_1 = 0x0101;     // both planes of a map register at map value 1: 0x4000
	constexpr uint16_t PLSZ_RAOVR_PATTERN = 0x0400;  // RAOVR (bits 11-10) = 01: OVPNRA's pattern outside (p.81)
	constexpr uint16_t RPRCTL_RAXSTRE = 0x0001;      // read Xst of parameter A again on each line (p.157)
	constexpr uint16_t KTAOF_1 = 1;                  // RAKTAOS = 1: coefficient table at 0x10000 x data size (p.170)
	constexpr uint16_t KTCTL_RAKTE = 0x0001;         // coefficient table on, 2 words, mode 0 (kx, ky) (p.168)
	constexpr uint16_t KTCTL_RAKDBS = 0x0002;        // 1-word coefficients (p.168)
	constexpr uint16_t KTCTL_RAKLCE = 0x0010;        // line colour screen data in the coefficient data used (p.168)
	constexpr uint16_t LNCLEN_R0LCEN = 0x0010;       // insert the line colour screen where RBG0 is on top (p.230)
	constexpr uint16_t CCCTL_ADD_R0 = 0x0110;        // CCMD (bit 8) = add the second image, R0CCEN (bit 4)
	// #379: the planes of each parameter. PLSZ 01 is 2 x 1 pages and 11 is 2 x 2, A's in bits 9-8 and B's in 13-12,
	// RAOVR in bits 11-10 and RBOVR in 15-14 (p.80, p.81); 10: transparent outside the display area (p.81)
	constexpr uint16_t PLSZ_2X1 = 1, PLSZ_2X2 = 3;
	constexpr int PLSZ_A_SHIFT = 8, PLSZ_B_SHIFT = 12;
	constexpr uint16_t PLSZ_OVR_CLEAR_AB = 0x8800;
	constexpr uint16_t REG_WPSX0 = 0xC0, REG_WPSY0 = 0xC2, REG_WPEX0 = 0xC4, REG_WPEY0 = 0xC6, REG_WCTLD = 0xD6;
	constexpr uint16_t RPMD_COEF = 2, RPMD_WINDOW = 3;   // p.160
	// RPW0E with RPW0A 0: inside W0 is the transparent-processed part, which shows parameter B (Figure 6.5)
	constexpr uint16_t WCTLD_RPW0_INSIDE = 0x0002;
	constexpr uint16_t MAP_PLANES_AT_4 = 0x0404;
	// map value 4 puts a 2 x 1 plane (4 >> 1) x 0x8000 and a 2 x 2 one (4 >> 2) x 0x10000: both at 0x10000, pages
	// of 0x4000 one after another (p.83-85); page k is filled with character PAGE_CHAR[k]
	constexpr uint32_t PAGES_AT = 0x10000u;
	constexpr uint32_t PAGE_BYTES = 0x4000u;
	constexpr int PAGE_DOTS = 512;
	constexpr int MAP_PLANES = 4;                    // a rotation map is 4 x 4 planes
	constexpr uint8_t PAGE_CHAR[4] = { 2, 4, 6, 8 };
	constexpr uint8_t PAGE_IDX[4] = { 1, 2, 3, 5 };
	// #381: CHCTLB's R0BMEN (bit 9), a 512 x 256 bitmap with R0BMSZ 0 (p.60); a map offset places it at x 20000H
	constexpr uint16_t CHCTLB_R0_BITMAP = 0x0200;
	constexpr uint32_t BITMAP_UNIT = 0x20000u;
	constexpr int BITMAP_W = 512, BITMAP_H = 256;
	constexpr int MPOFR_B_SHIFT = 4;                 // RBMP in bits 6-4, RAMP in bits 2-0
	constexpr uint16_t PRIORITY_7 = 7;               // PRIR bits 2-0
	constexpr uint16_t BGON_R0 = 0x1010;             // R0ON (bit 4) + R0TPON (bit 12): dot 0 is drawn

	// the 2-word coefficient's line colour data: bits 30-24 (Figure 6.7, p.165), and the line colour table's
	// 11-bit colour RAM address keeps bits 10-7 (Figure 7.3, p.173; the composition is #26's //? in vdp2.cpp)
	constexpr int COEF_LC_SHIFT = 24;
	constexpr uint32_t COEF_LC_MASK = 0x7F;
	constexpr uint16_t LNCL_HIGH_MASK = 0x780;
	constexpr uint32_t COEF_KX_KY_ONE = 0x00010000u;   // bits 23-0: 1.0, bit 31 = 0: the dot is drawn

	// #344: RAMCTL with CRKTE (bit 15) and colour RAM mode 1 (bits 13-12), as p.149 asks; the table's place then, the
	// latter half of colour RAM, 100800H-100FFFH (6.4, p.163); parameter B's KTCTL bits and RPTA + 80H (ch. 6)
	constexpr uint16_t RAMCTL_CRKTE_MODE1 = 0x9000;
	constexpr uint16_t RAMCTL_MODE1 = 0x1000;
	// RDBS = 01, the coefficient table's bank (p.149): RDBSA0 in bits 1-0, RDBSB0 in bits 5-4
	constexpr uint16_t RDBS_COEF_A = 0x0001, RDBS_COEF_B = 0x0010;
	constexpr uint32_t CRAM_COEF = 0x800;
	constexpr int KTCTL_B_SHIFT = 8;
	constexpr uint32_t ROT_B_TABLE = 0x80;
	constexpr uint16_t RPMD_B = 1;                  // RPMD: parameter B for the whole screen (p.160)
	constexpr uint32_t COEF_MSB = 0x80000000u;      // 2 words: the transparency bit (Figure 6.7, p.165)
	constexpr uint32_t COEF_TWO = 0x00020000u;      // 2 words, mode 0: kx, ky 2.0
	constexpr uint16_t COEF_MSB_1WORD = 0x8000u;
	constexpr uint16_t TWO_1WORD = 0x0800u;
	constexpr int COEF_IN_RAMS = 1024;              // 10 bits of the address count in colour RAM

	// 16.16 fixed-point 1.0 (VDP2 manual ST-058-R2, p.155)
	constexpr uint32_t ONE = 0x10000u;

	// 1-word coefficient 1.0: sign 0, 4-bit integer 1, 10-bit fraction 0 (Figure 6.7, p.165)
	constexpr uint16_t ONE_1WORD = 0x0400u;

	// character numbers (CHCTLB R0CHCN = 1: 256 colours, 8x8 cells, p.60); a 256-colour cell takes two 32-byte
	// units, so they go two apart
	constexpr uint8_t CHAR_EVEN = 2;
	constexpr uint8_t CHAR_ODD = 4;
	constexpr uint8_t CHAR_OVER = 6;

	// a character number counts 32-byte units, and an 8x8 cell of 256 colours is 64 bytes, a byte a dot
	constexpr uint32_t CHAR_UNIT = 0x20;
	constexpr int CELL_BYTES = 64;
	// RGB555 blue at its top, ORed with the index: entries 1-3 distinct and none black
	constexpr uint16_t CRAM_BLUE = 0x7C00;
	// the line colours, entries 0x100-0x1FF: green at its top, ORed with the index, distinct and none black
	constexpr int LC_FIRST = 0x100;
	constexpr int LC_END = 0x200;
	constexpr uint16_t CRAM_GREEN = 0x4000;

	// CRAM indices
	constexpr uint8_t IDX_EVEN = 1;
	constexpr uint8_t IDX_ODD = 2;
	constexpr uint8_t IDX_OVER = 3;
	constexpr uint8_t IDX_BLACK = 4;

	// pattern-name table: 64 x 64 two-word entries at 0x4000 (PNCR = 0, 2-word names)
	constexpr uint32_t PNT_BASE = 0x4000u;
	constexpr uint32_t PNT_STRIDE = 64u;

	// rotation table (RPTAU/RPTAL, p.155)
	constexpr uint32_t ROT_TABLE = 0x3FF00u;
	constexpr uint32_t ROT_XST = 0x00u;
	constexpr uint32_t ROT_YST = 0x04u;
	constexpr uint32_t ROT_ZST = 0x08u;
	constexpr uint32_t ROT_DXST = 0x0Cu;
	constexpr uint32_t ROT_DYST = 0x10u;
	constexpr uint32_t ROT_DX = 0x14u;
	constexpr uint32_t ROT_DY = 0x18u;
	constexpr uint32_t ROT_A = 0x1Cu;
	constexpr uint32_t ROT_B = 0x20u;
	constexpr uint32_t ROT_C = 0x24u;
	constexpr uint32_t ROT_D = 0x28u;
	constexpr uint32_t ROT_E = 0x2Cu;
	constexpr uint32_t ROT_F = 0x30u;
	constexpr uint32_t ROT_PX = 0x34u;
	constexpr uint32_t ROT_PY = 0x36u;
	constexpr uint32_t ROT_PZ = 0x38u;
	constexpr uint32_t ROT_CX = 0x3Cu;
	constexpr uint32_t ROT_CY = 0x3Eu;
	constexpr uint32_t ROT_CZ = 0x40u;
	constexpr uint32_t ROT_MX = 0x44u;
	constexpr uint32_t ROT_MY = 0x48u;
	constexpr uint32_t ROT_KX = 0x4Cu;
	constexpr uint32_t ROT_KY = 0x50u;
	constexpr uint32_t ROT_KAST = 0x54u;
	constexpr uint32_t ROT_DKAST = 0x58u;
	constexpr uint32_t ROT_DKAX = 0x5Cu;

	// coefficient table (KTAOF = 1, KAst = 0: (1 * 0x10000 + 0) * 4 = 0x40000, p.168)
	constexpr uint32_t COEF_TABLE = 0x40000u;

	// 1-word coefficient table (KTAOF = 1, KAst = 0: (1 * 0x10000 + 0) * 2 = 0x20000, p.168)
	constexpr uint32_t COEF_TABLE_1WORD = 0x20000u;

	// line colour table (LCTAU/LCTAL, Figure 7.3, p.173)
	constexpr uint32_t LNCL_TABLE = 0x3FE00u;
	constexpr uint16_t LNCL_CRAM = 0x0180u;

	// screen-over 1 covers the rightmost 160 pixels (case 1)
	constexpr int SCREENOVER_WIDTH = 160;

	// plane is 2048 x 2048 (4 x 4 planes of 512 pixels)
	constexpr int PLANE_SIZE = 2048;

	// frame size (TVMD = 0x8000, p.16)
	constexpr int FRAME_W = 320;
	constexpr int FRAME_H = 224;

	// RPRCTL split line (cases 3 and 4)
	constexpr int SPLIT_LINE = 112;

	struct Scene
	{
		std::unique_ptr<saturn::SystemBus> bus;
		std::unique_ptr<saturn::Vdp2> vdp2;
	};

	void w16(std::unique_ptr<saturn::SystemBus>& bus, uint32_t vramAddr, uint16_t value)
	{
		bus->vdp2Vram[vramAddr] = static_cast<uint8_t>(value >> 8);
		bus->vdp2Vram[vramAddr + 1] = static_cast<uint8_t>(value & 0xFF);
	}

	void w32(std::unique_ptr<saturn::SystemBus>& bus, uint32_t vramAddr, uint32_t value)
	{
		bus->vdp2Vram[vramAddr] = static_cast<uint8_t>(value >> 24);
		bus->vdp2Vram[vramAddr + 1] = static_cast<uint8_t>((value >> 16) & 0xFF);
		bus->vdp2Vram[vramAddr + 2] = static_cast<uint8_t>((value >> 8) & 0xFF);
		bus->vdp2Vram[vramAddr + 3] = static_cast<uint8_t>(value & 0xFF);
	}

	void setCram(std::unique_ptr<saturn::SystemBus>& bus, int i, uint16_t rgb555)
	{
		bus->cram[2 * i] = static_cast<uint8_t>(rgb555 >> 8);
		bus->cram[2 * i + 1] = static_cast<uint8_t>(rgb555 & 0xFF);
	}

	void reg(std::unique_ptr<saturn::SystemBus>& bus, uint16_t off, uint16_t value)
	{
		bus->writeWord(VDP2_REG_BASE + off, value);
	}

	Scene makeScene()
	{
		Scene s;
		s.bus = std::make_unique<saturn::SystemBus>();
		s.vdp2 = std::make_unique<saturn::Vdp2>(s.bus.get());

		// TVMD = 0x8000: DISP on, 320x224 (p.16)
		reg(s.bus, REG_TVMD, TVMD_320X224);
		// RAMCTL = 0: CRAM mode 0, RGB555
		reg(s.bus, REG_RAMCTL, 0);

		// CHCTLB = 0x1000: R0CHCN = 1 (256 colours, 8x8 cells, p.60)
		reg(s.bus, REG_CHCTLB, CHCTLB_R0_256);
		// PNCR = 0: 2-word pattern names
		reg(s.bus, REG_PNCR, 0);

		// PLSZ = 0: RBG0 plane 1x1 page, screen-over 0 (p.81)
		reg(s.bus, REG_PLSZ, 0);
		// MPOFR = 0
		reg(s.bus, REG_MPOFR, 0);

		// all 8 map registers = 0x0101: every plane at map value 1 (pattern-name table at 0x4000)
		for(int i = 0; i < MAP_REGS; i++)
			reg(s.bus, static_cast<uint16_t>(REG_MPABRA + 2 * i), MAP_PLANES_AT_1);

		// pattern-name table at 0x4000: 64 x 64 two-word entries
		// entry (r, c) at 0x4000 + (r * 64 + c) * 4
		// word0 = 0 (no flip, palette 0), word1 = character number
		// character CHAR_EVEN when c is even, CHAR_ODD when c is odd
		for(int r = 0; r < 64; r++)
		{
			for(int c = 0; c < 64; c++)
			{
				uint32_t addr = PNT_BASE + (static_cast<uint32_t>(r) * PNT_STRIDE + static_cast<uint32_t>(c)) * 4;
				uint8_t ch = (c & 1) ? CHAR_ODD : CHAR_EVEN;
				w16(s.bus, addr, 0);
				w16(s.bus, addr + 2, ch);
			}
		}

		// characters: 8x8 256-colour cell = 64 bytes, one byte per dot = CRAM index
		// CHAR_EVEN: all bytes IDX_EVEN
		for(int i = 0; i < CELL_BYTES; i++)
			s.bus->vdp2Vram[CHAR_EVEN * CHAR_UNIT + i] = IDX_EVEN;
		// CHAR_ODD: all bytes IDX_ODD
		for(int i = 0; i < CELL_BYTES; i++)
			s.bus->vdp2Vram[CHAR_ODD * CHAR_UNIT + i] = IDX_ODD;
		// CHAR_OVER: all bytes IDX_OVER
		for(int i = 0; i < CELL_BYTES; i++)
			s.bus->vdp2Vram[CHAR_OVER * CHAR_UNIT + i] = IDX_OVER;

		// CRAM
		setCram(s.bus, 0, 0x0000);
		setCram(s.bus, IDX_EVEN, static_cast<uint16_t>(CRAM_BLUE | IDX_EVEN));
		setCram(s.bus, IDX_ODD, static_cast<uint16_t>(CRAM_BLUE | IDX_ODD));
		setCram(s.bus, IDX_OVER, static_cast<uint16_t>(CRAM_BLUE | IDX_OVER));
		setCram(s.bus, IDX_BLACK, 0x0000);
		// entries 0x100..0x1FF: distinct non-black line colours
		for(int i = LC_FIRST; i < LC_END; i++)
			setCram(s.bus, i, static_cast<uint16_t>(CRAM_GREEN | i));

		// rotation table at 0x3FF00: identity
		// RPTAU = (0x3FF00 >> 1) >> 16 = 0x001F, RPTAL = (0x3FF00 >> 1) & 0xFFFF = 0xFF80
		reg(s.bus, REG_RPTAU, static_cast<uint16_t>((ROT_TABLE >> 1) >> 16));
		reg(s.bus, REG_RPTAL, static_cast<uint16_t>((ROT_TABLE >> 1) & 0xFFFF));

		// identity: dYst = ONE, dX = ONE, A = ONE, E = ONE, kx = ONE, ky = ONE, everything else 0
		w32(s.bus, ROT_TABLE + ROT_DYST, ONE);
		w32(s.bus, ROT_TABLE + ROT_DX, ONE);
		w32(s.bus, ROT_TABLE + ROT_A, ONE);
		w32(s.bus, ROT_TABLE + ROT_E, ONE);
		w32(s.bus, ROT_TABLE + ROT_KX, ONE);
		w32(s.bus, ROT_TABLE + ROT_KY, ONE);

		// RPMD = 0 (parameter A), KTCTL = 0, PRIR = 7
		reg(s.bus, REG_RPMD, 0);
		reg(s.bus, REG_KTCTL, 0);
		reg(s.bus, REG_PRIR, PRIORITY_7);

		// BGON = 0x1010: R0ON + R0TPON
		reg(s.bus, REG_BGON, BGON_R0);

		return s;
	}

	bool gAllPass = true;

	void check(const std::string& name, saturn::Vdp2* vdp2, const std::function<int(int, int)>& expectFn,
		int width = FRAME_W, int height = FRAME_H)
	{
		int total = 0;
		int diff = 0;
		int firstX = -1, firstY = -1;
		int gotR = 0, gotG = 0, gotB = 0;
		int wantR = 0, wantG = 0, wantB = 0;

		for(int y = 0; y < height; y++)
		{
			for(int x = 0; x < width; x++)
			{
				total++;
				int wantIdx = expectFn(x, y);
				auto want = vdp2->colorFromCram(wantIdx, 0);
				int ni = (y * vdp2->width + x) * 4;
				int gr = vdp2->fb[ni];
				int gg = vdp2->fb[ni + 1];
				int gb = vdp2->fb[ni + 2];
				if(gr != want[0] || gg != want[1] || gb != want[2])
				{
					if(diff == 0)
					{
						firstX = x;
						firstY = y;
						gotR = gr;
						gotG = gg;
						gotB = gb;
						wantR = want[0];
						wantG = want[1];
						wantB = want[2];
					}
					diff++;
				}
			}
		}

		if(diff == 0)
		{
			std::printf("PASS %s\n", name.c_str());
		}
		else
		{
			gAllPass = false;
			std::printf("FAIL %s: %d pixels differ, first at (%d,%d) got %d,%d,%d want %d,%d,%d\n",
				name.c_str(), diff, firstX, firstY, gotR, gotG, gotB, wantR, wantG, wantB);
		}
	}

	// case 1: screen-over 1, rightmost 160 pixels
	void caseScreenover1()
	{
		Scene s = makeScene();
		// OVPNRA = CHAR_OVER = 4 (1-word pattern name: character number in bits 9-0, p.115)
		reg(s.bus, REG_OVPNRA, CHAR_OVER);
		// PLSZ = 0x0400: RAOVR = 01 (screen-over 1)
		reg(s.bus, REG_PLSZ, PLSZ_RAOVR_PATTERN);
		// table Xst = (2048 - 160) * ONE = 1888 * ONE
		w32(s.bus, ROT_TABLE + ROT_XST, static_cast<uint32_t>(PLANE_SIZE - SCREENOVER_WIDTH) * ONE);

		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(s.vdp2->configFromRegisters());
		s.vdp2->render(cfg.get());

		check("screenover1", s.vdp2.get(), [](int x, int y) -> int {
			(void)y;
			if(x < SCREENOVER_WIDTH)
			{
				int planeX = (PLANE_SIZE - SCREENOVER_WIDTH) + x;
				return (((planeX >> 3) & 1) == 0) ? IDX_EVEN : IDX_ODD;
			}
			return IDX_OVER;
		});
	}

	// case 2: screen-over 0 (repeat), control
	void caseScreenover0Control()
	{
		Scene s = makeScene();
		// OVPNRA = CHAR_OVER = 4
		reg(s.bus, REG_OVPNRA, CHAR_OVER);
		// PLSZ = 0: RAOVR = 00 (repeat)
		reg(s.bus, REG_PLSZ, 0);
		// table Xst = (2048 - 160) * ONE
		w32(s.bus, ROT_TABLE + ROT_XST, static_cast<uint32_t>(PLANE_SIZE - SCREENOVER_WIDTH) * ONE);

		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(s.vdp2->configFromRegisters());
		s.vdp2->render(cfg.get());

		check("screenover0_control", s.vdp2.get(), [](int x, int y) -> int {
			(void)y;
			int planeX = ((PLANE_SIZE - SCREENOVER_WIDTH) + x) & (PLANE_SIZE - 1);
			return (((planeX >> 3) & 1) == 0) ? IDX_EVEN : IDX_ODD;
		});
	}

	// case 3: RPRCTL = 1, table Xst changes between lines
	void caseRprctlXst()
	{
		Scene s = makeScene();
		// RPRCTL = 0x0001: RAXSTRE (p.157)
		reg(s.bus, REG_RPRCTL, RPRCTL_RAXSTRE);
		// table Xst = 0 initially
		w32(s.bus, ROT_TABLE + ROT_XST, 0);

		s.vdp2->rotationFrameStart();
		for(int j = 0; j < SPLIT_LINE; j++)
			s.vdp2->latchRotationLine(j);
		// write Xst = 8 * ONE
		w32(s.bus, ROT_TABLE + ROT_XST, 8 * ONE);
		for(int j = SPLIT_LINE; j < FRAME_H; j++)
			s.vdp2->latchRotationLine(j);

		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(s.vdp2->configFromRegisters());
		s.vdp2->render(cfg.get());

		check("rprctl_xst", s.vdp2.get(), [](int x, int y) -> int {
			if(y < SPLIT_LINE)
				return (((x >> 3) & 1) == 0) ? IDX_EVEN : IDX_ODD;
			return ((((x + 8) >> 3) & 1) == 0) ? IDX_EVEN : IDX_ODD;
		});
	}

	// case 4: RPRCTL = 0, control
	void caseRprctlOffControl()
	{
		Scene s = makeScene();
		// RPRCTL = 0
		reg(s.bus, REG_RPRCTL, 0);
		// table Xst = 0 initially
		w32(s.bus, ROT_TABLE + ROT_XST, 0);

		s.vdp2->rotationFrameStart();
		for(int j = 0; j < SPLIT_LINE; j++)
			s.vdp2->latchRotationLine(j);
		// write Xst = 8 * ONE (ignored because RPRCTL = 0)
		w32(s.bus, ROT_TABLE + ROT_XST, 8 * ONE);
		for(int j = SPLIT_LINE; j < FRAME_H; j++)
			s.vdp2->latchRotationLine(j);

		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(s.vdp2->configFromRegisters());
		s.vdp2->render(cfg.get());

		check("rprctl_off_control", s.vdp2.get(), [](int x, int y) -> int {
			(void)y;
			return (((x >> 3) & 1) == 0) ? IDX_EVEN : IDX_ODD;
		});
	}

	// cases 5-7: the layer black (CHAR_EVEN and CHAR_ODD all IDX_BLACK), one coefficient per line (KAst 0, delta KAst 1,
	// delta KAx 0) in the table KTAOF puts at COEF_TABLE (2 words) or COEF_TABLE_1WORD (1 word), RBG0 inserts the
	// line colour screen, single colour LNCL_CRAM, and adds it to its black: each pixel shows its line colour
	void caseLineColour(const char* name, uint16_t ktctl, const std::function<int(int, int)>& expectFn)
	{
		Scene s = makeScene();
		for(int i = 0; i < CELL_BYTES; i++)
		{
			s.bus->vdp2Vram[CHAR_EVEN * CHAR_UNIT + i] = IDX_BLACK;
			s.bus->vdp2Vram[CHAR_ODD * CHAR_UNIT + i] = IDX_BLACK;
		}
		w32(s.bus, ROT_TABLE + ROT_KAST, 0);
		w32(s.bus, ROT_TABLE + ROT_DKAST, ONE);
		w32(s.bus, ROT_TABLE + ROT_DKAX, 0);
		reg(s.bus, REG_KTAOF, KTAOF_1);
		reg(s.bus, REG_KTCTL, ktctl);
		for(int j = 0; j < FRAME_H; j++)
		{
			// 2 words: line j's line colour data in bits 30-24 and 1.0; 1 word: 1.0 (no line colour field)
			w32(s.bus, COEF_TABLE + static_cast<uint32_t>(j) * 4,
				((static_cast<uint32_t>(j) & COEF_LC_MASK) << COEF_LC_SHIFT) | COEF_KX_KY_ONE);
			w16(s.bus, COEF_TABLE_1WORD + static_cast<uint32_t>(j) * 2, ONE_1WORD);
		}
		reg(s.bus, REG_LNCLEN, LNCLEN_R0LCEN);
		reg(s.bus, REG_LCTAU, static_cast<uint16_t>((LNCL_TABLE >> 1) >> 16));   // LCCLMD 0: single colour
		reg(s.bus, REG_LCTAL, static_cast<uint16_t>((LNCL_TABLE >> 1) & 0xFFFF));
		w16(s.bus, LNCL_TABLE, LNCL_CRAM);
		reg(s.bus, REG_CCCTL, CCCTL_ADD_R0);

		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(s.vdp2->configFromRegisters());
		s.vdp2->render(cfg.get());
		check(name, s.vdp2.get(), expectFn);
	}

	// #344: what entry `n` of the table holds, by the block of `block` entries it is in: kx 1.0, kx 2.0 or transparent
	uint32_t coefEntry(int n, int block, int size)
	{
		switch((n / block) % 3)
		{
			case 0: return size == 4 ? COEF_KX_KY_ONE : ONE_1WORD;
			case 1: return size == 4 ? COEF_TWO : TWO_1WORD;
			default: return size == 4 ? COEF_MSB : COEF_MSB_1WORD;
		}
	}

	// the colour RAM entry the pixel x of that entry's plane shows: the plane's columns of 8 dots are even and odd
	int coefIndex(int x, int n, int block)
	{
		const int kind = (n / block) % 3;
		if(kind == 2) return 0;
		return ((((kind == 1 ? 2 * x : x) >> 3) & 1) == 0) ? IDX_EVEN : IDX_ODD;
	}

	// Parameter A or B, 1 or 2-word coefficients, one a line or one a dot, the table in VRAM or in colour RAM. KTAOF
	// is 1 for both: it moves the VRAM table and, above the 10 bits that count, leaves the colour RAM one. KAst has
	// bits above those 10 too, and the 1-word per-line table runs past entry 1023, back to 0.
	void caseCoefficients(int param, int size, bool perDot, bool inCram, bool bank = true)
	{
		Scene s = makeScene();
		// a table read per dot from VRAM needs its bank given to the coefficients (p.163); VRAM is not split here:
		// the 1-word table at 0x20000 is in VRAM-A, the 2-word one at 0x40000 in VRAM-B
		const uint16_t rdbs = static_cast<uint16_t>(perDot && bank ? (size == 2 ? RDBS_COEF_A : RDBS_COEF_B) : 0);
		reg(s.bus, REG_RAMCTL, inCram ? RAMCTL_CRKTE_MODE1 : static_cast<uint16_t>(RAMCTL_MODE1 | rdbs));
		const uint32_t table = ROT_TABLE + (param ? ROT_B_TABLE : 0);
		for(const uint32_t at : { ROT_DYST, ROT_DX, ROT_A, ROT_E, ROT_KX, ROT_KY })
			w32(s.bus, table + at, ONE);
		// a 2-word entry past 511 isn't in the manual (//? in vdp2.cpp): its tables stay below it
		const int first = size == 2 ? 900 : 16;
		const uint32_t kast = 3 * COEF_IN_RAMS + first;
		w32(s.bus, table + ROT_KAST, kast * ONE);
		w32(s.bus, table + ROT_DKAST, perDot ? 0 : ONE);
		w32(s.bus, table + ROT_DKAX, perDot ? ONE : 0);
		// parameter B has map registers of its own
		for(int i = 0; i < MAP_REGS; i++)
			reg(s.bus, static_cast<uint16_t>(REG_MPABRB + 2 * i), MAP_PLANES_AT_1);
		const int shift = param ? KTCTL_B_SHIFT : 0;
		reg(s.bus, REG_KTAOF, static_cast<uint16_t>(KTAOF_1 << shift));
		reg(s.bus, REG_KTCTL, static_cast<uint16_t>((KTCTL_RAKTE | (size == 2 ? KTCTL_RAKDBS : 0)) << shift));
		reg(s.bus, REG_RPMD, param ? RPMD_B : 0);

		const int block = perDot ? 32 : 8, count = perDot ? FRAME_W : FRAME_H;
		for(int n = 0; n < count; n++)
		{
			const uint32_t v = coefEntry(n, block, size);
			if(inCram)
			{
				const uint32_t a = CRAM_COEF + ((static_cast<uint32_t>(first + n) % COEF_IN_RAMS) * size) % CRAM_COEF;
				for(int b = 0; b < size; b++)
					s.bus->cram[a + b] = static_cast<uint8_t>(v >> (8 * (size - 1 - b)));
			}
			else
			{
				const uint32_t a = (KTAOF_1 * 0x10000u + kast + static_cast<uint32_t>(n)) * static_cast<uint32_t>(size);
				if(size == 4) w32(s.bus, a, v);
				else w16(s.bus, a, static_cast<uint16_t>(v));
			}
		}

		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(s.vdp2->configFromRegisters());
		s.vdp2->render(cfg.get());
		const std::string name = std::string("coef_") + (inCram ? "cram" : "vram") + (param ? "_b" : "_a") +
			(size == 4 ? "_2word" : "_1word") + (perDot ? "_dot" : "_line") + (bank ? "" : "_nobank");
		// with no bank for the coefficients the table is read per line: every dot takes its line's entry, here the
		// first one (delta KAst 0), delta KAx moving nothing (#194)
		check(name, s.vdp2.get(), [perDot, bank, block](int x, int y) -> int {
			return coefIndex(x, perDot ? (bank ? x : 0) : y, block);
		});
	}

	// #344 with #26: CRKTE is read with each line's parameters. The lines above SPLIT_LINE take VRAM's table (kx 1.0),
	// the rest colour RAM's (kx 2.0), the same entry numbers.
	void caseCrkteByLine()
	{
		Scene s = makeScene();
		w32(s.bus, ROT_TABLE + ROT_KAST, 0);
		w32(s.bus, ROT_TABLE + ROT_DKAST, ONE);
		reg(s.bus, REG_KTAOF, KTAOF_1);
		reg(s.bus, REG_KTCTL, KTCTL_RAKTE);
		for(int j = 0; j < FRAME_H; j++)
		{
			w32(s.bus, COEF_TABLE + static_cast<uint32_t>(j) * 4, COEF_KX_KY_ONE);
			const uint32_t a = CRAM_COEF + static_cast<uint32_t>(j) * 4;
			for(int b = 0; b < 4; b++)
				s.bus->cram[a + b] = static_cast<uint8_t>(COEF_TWO >> (8 * (3 - b)));
		}
		reg(s.bus, REG_RAMCTL, RAMCTL_MODE1);
		s.vdp2->rotationFrameStart();
		for(int j = 0; j < SPLIT_LINE; j++)
			s.vdp2->latchRotationLine(j);
		reg(s.bus, REG_RAMCTL, RAMCTL_CRKTE_MODE1);
		for(int j = SPLIT_LINE; j < FRAME_H; j++)
			s.vdp2->latchRotationLine(j);

		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(s.vdp2->configFromRegisters());
		s.vdp2->render(cfg.get());
		check("coef_crkte_by_line", s.vdp2.get(), [](int x, int y) -> int {
			return ((((y < SPLIT_LINE ? x : 2 * x) >> 3) & 1) == 0) ? IDX_EVEN : IDX_ODD;
		});
	}

	// #360: in double density each field's lines take the tables as the frame that scanned it read them at that field's
	// line: the last frame's lines all with Xst 0, this one's (TVSTAT's ODD: the picture's lines 0, 2, 4...) with Xst
	// 8 from the field's line 112 on, RAXSTRE reading it each line.
	void caseFieldTables()
	{
		Scene s = makeScene();
		reg(s.bus, REG_TVMD, TVMD_320X224 | TVMD_DOUBLE_DENSITY);
		reg(s.bus, REG_RPRCTL, RPRCTL_RAXSTRE);
		for(int frame = 0; frame < 2; frame++)
		{
			w32(s.bus, ROT_TABLE + ROT_XST, 0);
			s.vdp2->rotationFrameStart();
			for(int j = 0; j < FRAME_H; j++)
			{
				if(frame == 1 && j == SPLIT_LINE) w32(s.bus, ROT_TABLE + ROT_XST, 8 * ONE);
				s.vdp2->latchRotationLine(j);
				s.vdp2->latchRegisterLine(j);
			}
		}
		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(s.vdp2->configFromRegisters());
		s.vdp2->render(cfg.get());
		s.vdp2->render(cfg.get());
		check("rprctl_xst_double_density", s.vdp2.get(), [](int x, int y) -> int {
			const bool moved = !(y & 1) && (y >> 1) >= SPLIT_LINE;
			return ((((moved ? x + 8 : x) >> 3) & 1) == 0) ? IDX_EVEN : IDX_ODD;
		}, FRAME_W, 2 * FRAME_H);
	}

	// #199: the frame of a screen mode; a double-density one is rasterized a field per render()
	void renderMode(Scene& s, uint16_t tvmd)
	{
		reg(s.bus, REG_TVMD, static_cast<uint16_t>(TVMD_320X224 | tvmd));
		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(s.vdp2->configFromRegisters());
		s.vdp2->render(cfg.get());
		if(tvmd & TVMD_DOUBLE_DENSITY)
			s.vdp2->render(cfg.get());
	}

	// cases 8-11: B = 4.0 and delta Yst = 2.0 add 8 x Vcnt to X, so the column pattern shows both counters:
	// X = Hcnt + 8 x Vcnt
	void caseCounters(const char* name, uint16_t tvmd, int hcntShift, int vcntShift)
	{
		Scene s = makeScene();
		w32(s.bus, ROT_TABLE + ROT_B, 4 * ONE);
		w32(s.bus, ROT_TABLE + ROT_DYST, 2 * ONE);
		renderMode(s, tvmd);
		check(name, s.vdp2.get(), [=](int x, int y) -> int {
			const int planeX = (x >> hcntShift) + 8 * (y >> vcntShift);
			return (((planeX >> 3) & 1) == 0) ? IDX_EVEN : IDX_ODD;
		}, (tvmd & TVMD_704) ? 704 : FRAME_W, FRAME_H << ((tvmd & TVMD_DOUBLE_DENSITY) ? 1 : 0));
	}

	// cases 12-13: 1-word coefficients, delta KAst 0 and delta KAx 1.0: entries from 128 on have the transparent
	// bit, so the back screen (black) starts where the address reaches 128
	void caseCoefficientDots(const char* name, uint16_t tvmd, int hcntShift)
	{
		constexpr int FIRST_CLEAR = 128;
		constexpr uint16_t COEF_1WORD_CLEAR = 0x8000;   // bit 15 (Figure 6.7, p.165)
		Scene s = makeScene();
		w32(s.bus, ROT_TABLE + ROT_DKAX, ONE);
		reg(s.bus, REG_RAMCTL, RDBS_COEF_A);   // read per dot from VRAM-A (p.163)
		reg(s.bus, REG_KTAOF, KTAOF_1);
		reg(s.bus, REG_KTCTL, KTCTL_RAKTE | KTCTL_RAKDBS);
		for(int i = 0; i < 704; i++)
			w16(s.bus, COEF_TABLE_1WORD + static_cast<uint32_t>(i) * 2,
				i < FIRST_CLEAR ? ONE_1WORD : COEF_1WORD_CLEAR);
		renderMode(s, tvmd);
		check(name, s.vdp2.get(), [=](int x, int) -> int {
			if((x >> hcntShift) >= FIRST_CLEAR) return IDX_BLACK;
			return ((((x >> hcntShift) >> 3) & 1) == 0) ? IDX_EVEN : IDX_ODD;
		}, (tvmd & TVMD_704) ? 704 : FRAME_W);
	}

	// cases 14-15: delta KAst 1.0, a 2-word coefficient per table line whose line colour is its number: the
	// layer black, each line shows the line colour of its Vcnt
	void caseCoefficientLines(const char* name, uint16_t tvmd, int vcntShift)
	{
		Scene s = makeScene();
		for(int i = 0; i < CELL_BYTES; i++)
		{
			s.bus->vdp2Vram[CHAR_EVEN * CHAR_UNIT + i] = IDX_BLACK;
			s.bus->vdp2Vram[CHAR_ODD * CHAR_UNIT + i] = IDX_BLACK;
		}
		w32(s.bus, ROT_TABLE + ROT_DKAST, ONE);
		reg(s.bus, REG_KTAOF, KTAOF_1);
		reg(s.bus, REG_KTCTL, KTCTL_RAKTE | KTCTL_RAKLCE);
		for(int j = 0; j < 2 * FRAME_H; j++)
			w32(s.bus, COEF_TABLE + static_cast<uint32_t>(j) * 4,
				((static_cast<uint32_t>(j) & COEF_LC_MASK) << COEF_LC_SHIFT) | COEF_KX_KY_ONE);
		reg(s.bus, REG_LNCLEN, LNCLEN_R0LCEN);
		reg(s.bus, REG_LCTAU, static_cast<uint16_t>((LNCL_TABLE >> 1) >> 16));
		reg(s.bus, REG_LCTAL, static_cast<uint16_t>((LNCL_TABLE >> 1) & 0xFFFF));
		w16(s.bus, LNCL_TABLE, LNCL_CRAM);
		reg(s.bus, REG_CCCTL, CCCTL_ADD_R0);
		renderMode(s, tvmd);
		check(name, s.vdp2.get(), [=](int, int y) -> int {
			return static_cast<int>((LNCL_CRAM & LNCL_HIGH_MASK) | (static_cast<uint32_t>(y >> vcntShift) & COEF_LC_MASK));
		}, FRAME_W, FRAME_H << ((tvmd & TVMD_DOUBLE_DENSITY) ? 1 : 0));
	}

	// #379: a plane's size in pages
	struct Pages
	{
		int w, h;
		uint16_t bits;
	};
	constexpr Pages PAGES_2X1 = { 2, 1, PLSZ_2X1 }, PAGES_2X2 = { 2, 2, PLSZ_2X2 };

	// The dot (x, y) of a parameter's map: page k of the plane is k = down x pages across + across. Outside the map,
	// 4 planes each way, the dot is transparent (screen-over 10) and the back screen, black here, shows.
	int planeIndex(const Pages& p, int x, int y)
	{
		if(x >= MAP_PLANES * p.w * PAGE_DOTS || y >= MAP_PLANES * p.h * PAGE_DOTS) return IDX_BLACK;
		return PAGE_IDX[((y / PAGE_DOTS) % p.h) * p.w + (x / PAGE_DOTS) % p.w];
	}

	// The dots parameter B shows: in RPMD 2 every other 8 lines, in RPMD 3 the left half of the screen
	bool showsB(int rpmd, int x, int y)
	{
		return rpmd == RPMD_COEF ? ((y / 8) & 1) != 0 : x < FRAME_W / 2;
	}

	// RPMD 2 or 3 set so that showsB() holds: in mode 2 parameter A's coefficient, one a line, has its msb set on B's
	// lines; in mode 3 W0 gives B the left half
	void splitParameters(Scene& s, int rpmd)
	{
		reg(s.bus, REG_RPMD, static_cast<uint16_t>(rpmd));
		if(rpmd == RPMD_COEF)
		{
			w32(s.bus, ROT_TABLE + ROT_DKAST, ONE);
			reg(s.bus, REG_KTAOF, KTAOF_1);
			reg(s.bus, REG_KTCTL, KTCTL_RAKTE);
			for(int j = 0; j < FRAME_H; j++)
				w32(s.bus, COEF_TABLE + static_cast<uint32_t>(j) * 4, showsB(rpmd, 0, j) ? COEF_MSB : COEF_KX_KY_ONE);
		}
		else
		{
			// W0 in the normal mode's horizontal units, two a dot (p.183)
			reg(s.bus, REG_WPSX0, 0);
			reg(s.bus, REG_WPSY0, 0);
			reg(s.bus, REG_WPEX0, static_cast<uint16_t>(2 * (FRAME_W / 2 - 1)));
			reg(s.bus, REG_WPEY0, FRAME_H - 1);
			reg(s.bus, REG_WCTLD, WCTLD_RPW0_INSIDE);
		}
	}

	// Both parameters identity from (xst, yst), so the screen straddles a page's edge both ways, each showing its part
	// of the screen (splitParameters).
	void casePlaneSizes(int rpmd, const Pages& a, const Pages& b, bool edge)
	{
		constexpr int XST = PAGE_DOTS - FRAME_W / 2;
		// the middle line on the second page, or on the first line past a 2 x 1 map's 4 planes
		const int yst = (edge ? MAP_PLANES * PAGE_DOTS : PAGE_DOTS) - FRAME_H / 2;
		Scene s = makeScene();
		for(int k = 0; k < 4; k++)
		{
			for(int i = 0; i < CELL_BYTES; i++)
				s.bus->vdp2Vram[PAGE_CHAR[k] * CHAR_UNIT + i] = PAGE_IDX[k];
			setCram(s.bus, PAGE_IDX[k], static_cast<uint16_t>(CRAM_BLUE | PAGE_IDX[k]));
			for(uint32_t e = 0; e < PAGE_BYTES; e += 4)
			{
				w16(s.bus, PAGES_AT + k * PAGE_BYTES + e, 0);
				w16(s.bus, PAGES_AT + k * PAGE_BYTES + e + 2, PAGE_CHAR[k]);
			}
		}
		for(int i = 0; i < MAP_REGS; i++)
		{
			reg(s.bus, static_cast<uint16_t>(REG_MPABRA + 2 * i), MAP_PLANES_AT_4);
			reg(s.bus, static_cast<uint16_t>(REG_MPABRB + 2 * i), MAP_PLANES_AT_4);
		}
		for(const uint32_t table : { ROT_TABLE, ROT_TABLE + ROT_B_TABLE })
		{
			for(const uint32_t at : { ROT_DYST, ROT_DX, ROT_A, ROT_E, ROT_KX, ROT_KY })
				w32(s.bus, table + at, ONE);
			w32(s.bus, table + ROT_XST, static_cast<uint32_t>(XST) * ONE);
			w32(s.bus, table + ROT_YST, static_cast<uint32_t>(yst) * ONE);
		}
		reg(s.bus, REG_PLSZ, static_cast<uint16_t>((a.bits << PLSZ_A_SHIFT) | (b.bits << PLSZ_B_SHIFT) |
			PLSZ_OVR_CLEAR_AB));
		splitParameters(s, rpmd);

		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(s.vdp2->configFromRegisters());
		s.vdp2->render(cfg.get());
		const std::string name = std::string("plsz_rpmd") + std::to_string(rpmd) + "_a" + std::to_string(a.w) + "x" +
			std::to_string(a.h) + "_b" + std::to_string(b.w) + "x" + std::to_string(b.h) + (edge ? "_edge" : "");
		check(name, s.vdp2.get(), [=](int x, int y) -> int {
			return planeIndex(showsB(rpmd, x, y) ? b : a, XST + x, yst + y);
		});
	}

	// #381: a bitmap at A's map offset, all IDX_EVEN, and at B's, all IDX_ODD, the screen split between the
	// parameters as in casePlaneSizes: in RPMD 2 B shows every other 8 lines, in RPMD 3 the left half. The offsets
	// are 0 and 3: a bitmap at 1 or 2 would cover the rotation table or the coefficients.
	void caseBitmaps(int rpmd, int offsetA, int offsetB)
	{
		Scene s = makeScene();
		for(const auto& [offset, index] : { std::pair<int, uint8_t>{ offsetB, IDX_ODD }, { offsetA, IDX_EVEN } })
			for(int i = 0; i < BITMAP_W * BITMAP_H; i++)
				s.bus->vdp2Vram[offset * BITMAP_UNIT + i] = index;
		reg(s.bus, REG_CHCTLB, CHCTLB_R0_256 | CHCTLB_R0_BITMAP);
		reg(s.bus, REG_MPOFR, static_cast<uint16_t>(offsetA | (offsetB << MPOFR_B_SHIFT)));
		for(const uint32_t at : { ROT_DYST, ROT_DX, ROT_A, ROT_E, ROT_KX, ROT_KY })
			w32(s.bus, ROT_TABLE + ROT_B_TABLE + at, ONE);
		splitParameters(s, rpmd);
		std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(s.vdp2->configFromRegisters());
		s.vdp2->render(cfg.get());
		const std::string name = std::string("bitmap_rpmd") + std::to_string(rpmd) + "_a" + std::to_string(offsetA) +
			"_b" + std::to_string(offsetB);
		// with one address for both, B's bitmap is A's, written last
		check(name, s.vdp2.get(), [=](int x, int y) -> int {
			return (offsetA != offsetB && showsB(rpmd, x, y)) ? IDX_ODD : IDX_EVEN;
		});
	}

} // anonymous namespace

int main()
{
	for(const int param : { 0, 1 })
		for(const int size : { 4, 2 })
			for(const bool perDot : { false, true })
				for(const bool inCram : { false, true })
					caseCoefficients(param, size, perDot, inCram);
	for(const int size : { 4, 2 })
		caseCoefficients(0, size, true, false, false);
	caseCrkteByLine();
	caseScreenover1();
	caseScreenover0Control();
	caseRprctlXst();
	caseRprctlOffControl();
	caseFieldTables();
	// case 5: RAKLCE on, 2-word coefficients: line y's colour RAM address is the table's bits 10-7 and y's 7 bits
	caseLineColour("coef_linecolour", KTCTL_RAKTE | KTCTL_RAKLCE, [](int, int y) -> int {
		return static_cast<int>((LNCL_CRAM & LNCL_HIGH_MASK) | (static_cast<uint32_t>(y) & COEF_LC_MASK));
	});
	// case 6, control: RAKLCE off, every line the table's colour, as before #26
	caseLineColour("coef_linecolour_off_control", KTCTL_RAKTE, [](int, int) -> int {
		return LNCL_CRAM;
	});
	// case 7, control: RAKLCE on with 1-word coefficients, which carry no line colour data (Figure 6.7)
	caseLineColour("coef_linecolour_1word_control", KTCTL_RAKTE | KTCTL_RAKDBS | KTCTL_RAKLCE, [](int, int) -> int {
		return LNCL_CRAM;
	});

	// #199: the counters by screen mode, 320 x 224 the control
	caseCounters("counters_320_control", 0, 0, 0);
	caseCounters("counters_704", TVMD_704, 1, 0);
	caseCounters("counters_double_density", TVMD_DOUBLE_DENSITY, 0, 1);
	caseCounters("counters_704_double_density", TVMD_704 | TVMD_DOUBLE_DENSITY, 1, 1);
	caseCoefficientDots("coef_dots_320_control", 0, 0);
	caseCoefficientDots("coef_dots_704", TVMD_704, 1);
	caseCoefficientLines("coef_lines_320_control", 0, 0);
	caseCoefficientLines("coef_lines_double_density", TVMD_DOUBLE_DENSITY, 1);

	// #379: two plane sizes, both ways round, in modes 2 and 3; the same size in both is the control
	for(const int rpmd : { RPMD_COEF, RPMD_WINDOW })
		for(const bool edge : { false, true })
		{
			casePlaneSizes(rpmd, PAGES_2X2, PAGES_2X1, edge);
			casePlaneSizes(rpmd, PAGES_2X1, PAGES_2X2, edge);
		}
	for(const int rpmd : { RPMD_COEF, RPMD_WINDOW })
		for(const Pages& size : { PAGES_2X1, PAGES_2X2 })
			casePlaneSizes(rpmd, size, size, true);

	// #381: a bitmap's two addresses, in different VRAM banks; one address for both is the control
	for(const int rpmd : { RPMD_COEF, RPMD_WINDOW })
	{
		caseBitmaps(rpmd, 0, 3);
		caseBitmaps(rpmd, 3, 0);
		caseBitmaps(rpmd, 3, 3);
	}

	return gAllPass ? 0 : 1;
}