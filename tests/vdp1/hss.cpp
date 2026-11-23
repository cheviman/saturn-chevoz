/**
 *    Name:         hss.cpp
 *    Description:  The dots a scaled or distorted sprite shows, by the VDP1 manual's Figure 6.5 (ST-013-R3
 *                  p.82): with high-speed shrink (CMDPMOD bit 12, p.81, #133) on reduced lines, and without it,
 *                  reduced and enlarged (#165). Every sprite of hss.py's case file (each width, EOS and flip,
 *                  HSS on and off) is checked against the columns it works out, in every row. Beside them, what
 *                  the manual says HSS leaves alone, checked against the same sprite drawn with it off: a line
 *                  not reduced, a normal sprite (HSS is valid only for scaled and distorted ones), and the end
 *                  codes, ignored with HSS on whether reduced or enlarged (p.81) as ECD 1 ignores them. The
 *                  last line is a hash of control scenes (polygons, lines, polylines, normal sprites, sprites
 *                  as wide as their character) that #165 must leave as they were: the same in both builds.
 *    Version:      0.1.2
 *    Created:      23-11-2026
 *    Modified:     23-11-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace
{
	// VDP1 registers (offsets from 25D00000H), ST-013-R3
	constexpr uint32_t TVMR = 0x00;   // TV mode selection, p.36
	constexpr uint32_t FBCR = 0x02;   // frame buffer change mode, p.38
	constexpr uint16_t FBCR_EOS = 0x0010;   // bit 4, p.44

	// The draw bank with TVMR 0: 512x256, 16 bits per dot (p.36)
	constexpr int BANK_W = 512;
	constexpr int BANK_H = 256;

	// CMDCTRL (p.70): command selection bits 3-0, character read direction bits 5-4 (Dir, bit 4 horizontal)
	constexpr uint16_t CTRL_NORMAL = 0x0;
	constexpr uint16_t CTRL_SCALED = 0x1;   // zoom point bits 11-8 at 0: vertices A and C given
	constexpr uint16_t CTRL_DISTORTED = 0x2;
	constexpr uint16_t CTRL_POLYGON = 0x4;   // polygon, p.70
	constexpr uint16_t CTRL_POLYLINE = 0x5;  // polyline, p.70
	constexpr uint16_t CTRL_LINE = 0x6;      // line, p.70
	constexpr uint16_t CTRL_FLIP_H = 0x0010;

	// CMDPMOD (p.79): HSS bit 12, ECD bit 7, colour mode bits 5-3, gouraud bit 2
	constexpr uint16_t PMOD_HSS = 0x1000;
	constexpr uint16_t PMOD_ECD = 0x0080;
	constexpr uint16_t PMOD_RGB = 0x0028;    // colour mode 5, RGB, p.91
	constexpr uint16_t PMOD_BANK16 = 0x0000; // colour mode 0, 16-colour bank, p.89
	constexpr uint16_t PMOD_GOURAUD = 0x0004; // gouraud shading, p.79

	// The character: RGB dots that say where they come from, MSB set (an RGB dot, p.91) | row << 8 | column,
	// so no dot is transparent and none is RGB's end code 7FFFH (p.86)
	constexpr uint16_t RGB_DOT = 0x8000;
	constexpr int CHAR_ROWS = 4;
	constexpr uint32_t CHAR_ADDR = 0x10000;   // in VDP1 VRAM; CMDSRCA holds it divided by 8 (p.103)
	constexpr uint32_t SRCA_UNIT = 8;
	constexpr int CMDSIZE_X_UNIT = 8;         // CMDSIZE's width is in units of 8 dots (p.104)

	// The end code character: 16 colours, 16 dots wide, end codes (FH, p.86) at columns 5 and 9, the rest
	// colour (column % 14) + 1, never 0 (transparent) nor FH
	constexpr int END_W = 16;
	constexpr int END_COL_A = 5;
	constexpr int END_COL_B = 9;
	constexpr uint32_t END_CODE_16 = 0xF;
	constexpr uint16_t COLR_BANK = 0x0100;   // CMDCOLR's colour bank, the upper bits of each dot (p.98)

	// The sprite's top-left corner in the bank
	constexpr int X0 = 16;
	constexpr int Y0 = 8;

	// Control scenes: a polygon's colour (an RGB colour, MSB set, p.91), the gouraud table's address in VDP1
	// VRAM (CMDGRDA holds it divided by 8, as _loadGouraud reads it) and its four entries, one per vertex,
	// 5 bits each of R, G and B as _loadGouraud reads them
	constexpr uint16_t POLY_COLR = 0x801F;
	constexpr uint32_t GOURAUD_ADDR = 0x20000;
	constexpr uint16_t GRD_0 = 0x8000 | 0x001F;
	constexpr uint16_t GRD_1 = 0x8000 | 0x03E0;
	constexpr uint16_t GRD_2 = 0x8000 | 0x7C00;
	constexpr uint16_t GRD_3 = 0x8000 | 0x7FFF;
	// The control quad (polygon, polyline) A, B, C, D, and the control line from A to E
	constexpr int QA_X = 16, QA_Y = 8, QB_X = 60, QB_Y = 12, QC_X = 50, QC_Y = 40, QD_X = 20, QD_Y = 36;
	constexpr int LE_X = 80, LE_Y = 30;

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		std::unique_ptr<saturn::Vdp1> vdp1 = std::make_unique<saturn::Vdp1>(bus.get());

		void reg(uint32_t off, uint16_t v)
		{
			bus->vdp1Regs[off] = static_cast<uint8_t>(v >> 8);
			bus->vdp1Regs[off + 1] = static_cast<uint8_t>(v & 0xFF);
		}
		void vram8(uint32_t a, uint8_t v) { bus->vdp1Vram[a] = v; }
		void vram16(uint32_t a, uint16_t v) { vram8(a, static_cast<uint8_t>(v >> 8)); vram8(a + 1, static_cast<uint8_t>(v & 0xFF)); }
		uint16_t dot(int x, int y) const
		{
			const size_t o = static_cast<size_t>(y * BANK_W + x) * 2;
			return static_cast<uint16_t>((bus->vdp1Fb[o] << 8) | bus->vdp1Fb[o + 1]);
		}

		// a clean bank, TVMR 0 and FBCR with EOS, latched by a frame buffer switch as the drawing reads it
		// (p.35, #166), the system clipping over the whole bank
		void reset(uint32_t eos)
		{
			reg(TVMR, 0);
			reg(FBCR, eos ? FBCR_EOS : 0);
			vdp1->_swapBanks();
			vdp1->_configureGeometry();
			vdp1->sysX2 = BANK_W - 1;
			vdp1->sysY2 = BANK_H - 1;
			vdp1->localX = 0;
			vdp1->localY = 0;
			std::fill(bus->vdp1Fb.begin(), bus->vdp1Fb.end(), uint8_t{0});
		}
		void rgbCharacter(int w)
		{
			for(int y = 0; y < CHAR_ROWS; y++)
				for(int x = 0; x < w; x++)
					vram16(CHAR_ADDR + static_cast<uint32_t>((y * w + x) * 2), static_cast<uint16_t>(RGB_DOT | (y << 8) | x));
		}
		void endCodeCharacter()
		{
			for(int y = 0; y < CHAR_ROWS; y++)
				for(int x = 0; x < END_W; x += 2)
				{
					const auto nib = [](int c) { return (c == END_COL_A || c == END_COL_B) ? END_CODE_16 : static_cast<uint32_t>(c % 14 + 1); };
					vram8(CHAR_ADDR + static_cast<uint32_t>((y * END_W + x) / 2), static_cast<uint8_t>((nib(x) << 4) | nib(x + 1)));
				}
		}
		// the sprite: a scaled one from A (X0, Y0) to C, a distorted one as the same rectangle, a normal one
		// at A; n dots wide and as tall as the character, so each row shows its own row (only X is scaled)
		void draw(uint16_t type, uint16_t flip, uint16_t pmod, int w, int n)
		{
			saturn::Vdp1::Command c{};
			c.ctrl = static_cast<uint16_t>(type | flip);
			c.pmod = pmod;
			c.colr = COLR_BANK;
			c.srca = static_cast<uint16_t>(CHAR_ADDR / SRCA_UNIT);
			c.size = static_cast<uint16_t>(((w / CMDSIZE_X_UNIT) << 8) | CHAR_ROWS);
			const int x1 = X0 + n - 1, y1 = Y0 + CHAR_ROWS - 1;
			c.xa = X0; c.already = Y0;
			if(type == CTRL_SCALED) { c.xc = x1; c.yc = y1; vdp1->_spriteScaled(c); }
			else if(type == CTRL_DISTORTED)
			{
				c.xb = x1; c.yb = Y0; c.xc = x1; c.yc = y1; c.xd = X0; c.yd = y1;
				vdp1->_spriteDistorted(c);
			}
			else vdp1->_spriteNormal(c);
		}
		std::vector<uint8_t> bank() const { return bus->vdp1Fb; }
		// the gouraud table of the control scenes, and the command that reads it
		void gouraud(saturn::Vdp1::Command& c)
		{
			vram16(GOURAUD_ADDR, GRD_0);
			vram16(GOURAUD_ADDR + 2, GRD_1);
			vram16(GOURAUD_ADDR + 4, GRD_2);
			vram16(GOURAUD_ADDR + 6, GRD_3);
			c.pmod = static_cast<uint16_t>(c.pmod | PMOD_GOURAUD);
			c.grda = static_cast<uint16_t>(GOURAUD_ADDR / SRCA_UNIT);
		}
	};

	int cases = 0, failed = 0;
	int hssOnReduced = 0, hssOnNotReduced = 0, hssOff = 0;
	int hssOnReducedFailed = 0, hssOnNotReducedFailed = 0, hssOffFailed = 0;
	uint64_t controlHashValue = 14695981039346656037ull;   // FNV-1a over every control scene's bank

	void hashBank(const std::vector<uint8_t>& b)
	{
		for(uint8_t v : b) { controlHashValue ^= v; controlHashValue *= 1099511628211ull; }
	}

	const char* cmdName(uint16_t t) { return t == CTRL_SCALED ? "scaled" : t == CTRL_DISTORTED ? "distorted" : "normal"; }

	// the bank of the sprite drawn as given
	std::vector<uint8_t> drawn(uint32_t eos, uint16_t type, uint16_t flip, uint16_t pmod, int w, int n, bool endCodes)
	{
		Rig rig;
		rig.reset(eos);
		if(endCodes) rig.endCodeCharacter(); else rig.rgbCharacter(w);
		rig.draw(type, flip, pmod, w, n);
		return rig.bank();
	}

	// one sprite against hss.py's columns, every row
	void spriteCase(uint16_t type, int hss, int w, int n, uint32_t eos, uint16_t flip, const std::vector<int>& cols)
	{
		cases++;
		const bool isReduced = (hss && n < w);
		const bool isNotReduced = (hss && n >= w);
		const bool isOff = (!hss);

		Rig rig;
		rig.reset(eos);
		rig.rgbCharacter(w);
		rig.draw(type, flip, static_cast<uint16_t>(PMOD_RGB | (hss ? PMOD_HSS : 0)), w, n);
		int bad = 0;
		std::string first;
		for(int y = 0; y < CHAR_ROWS; y++)
			for(int k = 0; k < n; k++)
			{
				const uint16_t want = static_cast<uint16_t>(RGB_DOT | (y << 8) | cols[static_cast<size_t>(k)]);
				const uint16_t got = rig.dot(X0 + k, Y0 + y);
				if(got != want && bad++ == 0)
				{
					char m[96];
					std::snprintf(m, sizeof m, "row %d dot %d: column %d, expected %d", y, k, got & 0xFF, cols[static_cast<size_t>(k)]);
					first = m;
				}
			}
		// nothing outside the sprite
		const int outside = [&] { int o = 0; for(int y = 0; y < BANK_H; y++) for(int x = 0; x < BANK_W; x++)
			if((x < X0 || x >= X0 + n || y < Y0 || y >= Y0 + CHAR_ROWS) && rig.dot(x, y)) o++; return o; }();
		if(bad || outside)
		{
			failed++;
			const char* hssStr = hss ? "HSS on" : "HSS off";
			std::printf("%s %s W=%d n=%d EOS=%u flip=%d: %d dots differ (%s), %d outside\n", hssStr, cmdName(type), w, n, eos, flip ? 1 : 0, bad, first.c_str(), outside);
			if(isReduced) hssOnReducedFailed++;
			else if(isNotReduced) hssOnNotReducedFailed++;
			else if(isOff) hssOffFailed++;
		}
		else
		{
			if(isReduced) hssOnReduced++;
			else if(isNotReduced) hssOnNotReduced++;
			else if(isOff) hssOff++;
		}
	}

	// two banks that must be equal
	void same(const char* what, const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
	{
		cases++;
		if(a != b) { failed++; std::printf("%s: the banks differ\n", what); }
	}
	void differ(const char* what, const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
	{
		cases++;
		if(a == b) { failed++; std::printf("%s: the banks are equal\n", what); }
	}

	// Scenes #165 must not change: lines, polylines and polygons have no character to pick dots from, and a
	// normal sprite or a sprite as wide as its character gets dot i from either rule, so every one of these
	// banks is the same before and after the fix, and so is their hash
	saturn::Vdp1::Command controlCommand(uint16_t ctrl, bool gouraud, Rig& rig)
	{
		saturn::Vdp1::Command c{};
		c.ctrl = ctrl;
		c.pmod = PMOD_RGB;
		c.colr = POLY_COLR;
		c.xa = QA_X; c.already = QA_Y;
		if(ctrl == CTRL_LINE) { c.xb = LE_X; c.yb = LE_Y; }
		else { c.xb = QB_X; c.yb = QB_Y; c.xc = QC_X; c.yc = QC_Y; c.xd = QD_X; c.yd = QD_Y; }
		if(gouraud) rig.gouraud(c);
		return c;
	}
	void controlHash()
	{
		// a, b. polygons, lines and polylines, each without gouraud and with it
		for(uint16_t ctrl : { CTRL_POLYGON, CTRL_LINE, CTRL_POLYLINE })
			for(bool gouraud : { false, true })
			{
				Rig rig;
				rig.reset(0);
				const saturn::Vdp1::Command c = controlCommand(ctrl, gouraud, rig);
				if(ctrl == CTRL_POLYGON) rig.vdp1->_polygon(c);
				else if(ctrl == CTRL_LINE) rig.vdp1->_line(c);
				else rig.vdp1->_polyline(c);
				hashBank(rig.bank());
			}

		// c. normal sprites: no scaling, so no rule to change
		for(int w : { 8, 16, 32 })
			for(uint16_t flip : { uint16_t(0), CTRL_FLIP_H })
			{
				Rig rig;
				rig.reset(0);
				rig.rgbCharacter(w);
				rig.draw(CTRL_NORMAL, flip, PMOD_RGB, w, w);
				hashBank(rig.bank());
			}

		// d. scaled and distorted sprites as wide as their character, HSS off: dot i either way
		for(uint16_t type : { CTRL_SCALED, CTRL_DISTORTED })
			for(int w : { 8, 16, 32 })
				for(uint16_t flip : { uint16_t(0), CTRL_FLIP_H })
				{
					Rig rig;
					rig.reset(0);
					rig.rgbCharacter(w);
					rig.draw(type, flip, PMOD_RGB, w, w);
					hashBank(rig.bank());
				}
	}
}

int main(int argc, char** argv)
{
	if(argc != 2) { std::printf("usage: test_vdp1_hss <vdp1-hss.txt from hss.py>\n"); return 2; }
	std::ifstream in(argv[1]);
	if(!in) { std::printf("cannot read %s\n", argv[1]); return 2; }

	// The sprites, from hss.py
	std::string line;
	while(std::getline(in, line))
	{
		std::istringstream ls(line);
		int cmd, hss, w, n, flip; uint32_t eos;
		if(!(ls >> cmd >> hss >> w >> n >> eos >> flip)) continue;
		std::vector<int> cols;
		for(int v; ls >> v;) cols.push_back(v);
		if(static_cast<int>(cols.size()) != n) { std::printf("bad case line: %s\n", line.c_str()); return 2; }
		spriteCase(cmd == 1 ? CTRL_SCALED : CTRL_DISTORTED, hss, w, n, eos, flip ? CTRL_FLIP_H : 0, cols);
	}

	// What HSS leaves alone, against the same sprite without it
	for(uint16_t type : { CTRL_SCALED, CTRL_DISTORTED })
		for(int w : { 8, 32 })
			for(int n : { w, w + 1, w + 5, 2 * w })   // lines not reduced: the same dots (p.81, "lines to be reduced")
				for(uint32_t eos : { 0u, 1u })
					for(uint16_t flip : { uint16_t(0), CTRL_FLIP_H })
					{
						char what[96];
						std::snprintf(what, sizeof what, "%s W=%d n=%d EOS=%u flip=%d, not reduced", cmdName(type), w, n, eos, flip ? 1 : 0);
						same(what, drawn(eos, type, flip, PMOD_RGB | PMOD_HSS, w, n, false), drawn(eos, type, flip, PMOD_RGB, w, n, false));
					}
	for(uint32_t eos : { 0u, 1u })   // a normal sprite: HSS is not valid there (p.81), read as off
		same(eos ? "normal sprite, EOS=1" : "normal sprite, EOS=0", drawn(eos, CTRL_NORMAL, 0, PMOD_RGB | PMOD_HSS, 16, 16, false), drawn(eos, CTRL_NORMAL, 0, PMOD_RGB, 16, 16, false));

	// End codes: with HSS on they are ignored, enlarged or reduced (p.81), as ECD 1 ignores them (p.145)
	for(uint16_t type : { CTRL_SCALED, CTRL_DISTORTED })
	{
		char what[96];
		const int big = END_W + 8, small = END_W / 2 - 1;
		// the control: the scene has end codes, so without HSS or ECD the line is cut
		std::snprintf(what, sizeof what, "%s end codes, enlarged, the scene cuts lines (control)", cmdName(type));
		differ(what, drawn(0, type, 0, PMOD_BANK16, END_W, big, true), drawn(0, type, 0, PMOD_BANK16 | PMOD_ECD, END_W, big, true));
		std::snprintf(what, sizeof what, "%s end codes, enlarged: HSS as ECD", cmdName(type));
		same(what, drawn(0, type, 0, PMOD_BANK16 | PMOD_HSS, END_W, big, true), drawn(0, type, 0, PMOD_BANK16 | PMOD_ECD, END_W, big, true));
		for(uint32_t eos : { 0u, 1u })
		{
			std::snprintf(what, sizeof what, "%s end codes, reduced, EOS=%u: HSS with ECD 0 as with ECD 1", cmdName(type), eos);
			same(what, drawn(eos, type, 0, PMOD_BANK16 | PMOD_HSS, END_W, small, true), drawn(eos, type, 0, PMOD_BANK16 | PMOD_HSS | PMOD_ECD, END_W, small, true));
		}
	}

	controlHash();

	const int groupCases = hssOnReduced + hssOnNotReduced + hssOff
		+ hssOnReducedFailed + hssOnNotReducedFailed + hssOffFailed;
	const int groupFailed = hssOnReducedFailed + hssOnNotReducedFailed + hssOffFailed;

	std::printf("HSS on, reduced: %d of %d pass\n", hssOnReduced, hssOnReduced + hssOnReducedFailed);
	std::printf("HSS on, not reduced: %d of %d pass\n", hssOnNotReduced, hssOnNotReduced + hssOnNotReducedFailed);
	std::printf("HSS off: %d of %d pass\n", hssOff, hssOff + hssOffFailed);
	std::printf("the rest: %d of %d pass\n", (cases - groupCases) - (failed - groupFailed), cases - groupCases);
	std::printf("control hash: %016llx\n", static_cast<unsigned long long>(controlHashValue));
	return failed ? 1 : 0;
}
