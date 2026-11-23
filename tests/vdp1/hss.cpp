/**
 *    Name:         hss.cpp
 *    Description:  The VDP1's high-speed shrink (CMDPMOD bit 12, ST-013-R3 p.81), #133. Scaled and distorted
 *                  sprites reduced with it on must show the character's columns hss.py works out from the
 *                  manual (Figure 6.5, p.82) for each width, EOS and flip, in every row. Beside them, what the
 *                  manual says HSS leaves alone, checked against the same sprite drawn with it off: a line
 *                  not reduced, a normal sprite (HSS is valid only for scaled and distorted ones), and the end
 *                  codes, ignored with HSS on whether reduced or enlarged (p.81) as ECD 1 ignores them. The
 *                  last line is a hash of every sprite drawn with HSS off, for the control: it must not change
 *                  with the fix.
 *    Version:      0.1.0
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
	constexpr uint16_t CTRL_FLIP_H = 0x0010;

	// CMDPMOD (p.79): HSS bit 12, ECD bit 7, colour mode bits 5-3
	constexpr uint16_t PMOD_HSS = 0x1000;
	constexpr uint16_t PMOD_ECD = 0x0080;
	constexpr uint16_t PMOD_RGB = 0x0028;    // colour mode 5, RGB, p.91
	constexpr uint16_t PMOD_BANK16 = 0x0000; // colour mode 0, 16-colour bank, p.89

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

		// a clean bank, TVMR 0 and FBCR with EOS, the system clipping over the whole bank
		void reset(uint32_t eos)
		{
			reg(TVMR, 0);
			reg(FBCR, eos ? FBCR_EOS : 0);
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
	};

	int cases = 0, failed = 0;
	uint64_t offHash = 1469598103934665603ull;   // FNV-1a over every HSS-off bank

	void hashBank(const std::vector<uint8_t>& b)
	{
		for(uint8_t v : b) { offHash ^= v; offHash *= 1099511628211ull; }
	}

	const char* cmdName(uint16_t t) { return t == CTRL_SCALED ? "scaled" : t == CTRL_DISTORTED ? "distorted" : "normal"; }

	// the bank of the sprite drawn as given; the HSS-off ones go into the control's hash
	std::vector<uint8_t> drawn(uint32_t eos, uint16_t type, uint16_t flip, uint16_t pmod, int w, int n, bool endCodes)
	{
		Rig rig;
		rig.reset(eos);
		if(endCodes) rig.endCodeCharacter(); else rig.rgbCharacter(w);
		rig.draw(type, flip, pmod, w, n);
		std::vector<uint8_t> b = rig.bank();
		if(!(pmod & PMOD_HSS)) hashBank(b);
		return b;
	}

	// one reduced sprite against hss.py's columns, every row; and the same sprite with HSS off for the hash
	void reducedCase(uint16_t type, int w, int n, uint32_t eos, uint16_t flip, const std::vector<int>& cols)
	{
		cases++;
		Rig rig;
		rig.reset(eos);
		rig.rgbCharacter(w);
		rig.draw(type, flip, PMOD_RGB | PMOD_HSS, w, n);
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
			std::printf("%s W=%d n=%d EOS=%u flip=%d: %d dots differ (%s), %d outside\n", cmdName(type), w, n, eos, flip ? 1 : 0, bad, first.c_str(), outside);
		}
		drawn(eos, type, flip, PMOD_RGB, w, n, false);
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
}

int main(int argc, char** argv)
{
	if(argc != 2) { std::printf("usage: test_vdp1_hss <vdp1-hss.txt from hss.py>\n"); return 2; }
	std::ifstream in(argv[1]);
	if(!in) { std::printf("cannot read %s\n", argv[1]); return 2; }

	// The reduced sprites, from hss.py
	int reduced = 0;
	std::string line;
	while(std::getline(in, line))
	{
		std::istringstream ls(line);
		int cmd, w, n, flip; uint32_t eos;
		if(!(ls >> cmd >> w >> n >> eos >> flip)) continue;
		std::vector<int> cols;
		for(int v; ls >> v;) cols.push_back(v);
		if(static_cast<int>(cols.size()) != n) { std::printf("bad case line: %s\n", line.c_str()); return 2; }
		reducedCase(cmd == 1 ? CTRL_SCALED : CTRL_DISTORTED, w, n, eos, flip ? CTRL_FLIP_H : 0, cols);
		reduced++;
	}
	const int reducedFailed = failed;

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

	std::printf("reduced sprites: %d of %d pass\n", reduced - reducedFailed, reduced);
	std::printf("the rest: %d of %d pass\n", (cases - reduced) - (failed - reducedFailed), cases - reduced);
	std::printf("HSS-off banks hash: %016llx\n", static_cast<unsigned long long>(offHash));
	return failed ? 1 : 0;
}
