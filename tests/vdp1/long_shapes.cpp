/**
 *    Name:         long_shapes.cpp
 *    Description:  Shapes whose lines run over 999 dots inside the vertex range -1024..1023 (ST-013-R3 6.7, p.105) are
 *                  drawn (#30): flat polygons and a line against the manual, the whole draw bank compared word for
 *                  word, and the console's quad of cheviman/saturn-fullset#145's disc mic3d_ortho1 (table 5, whose edge A-D runs 1043 dots).
 *                  The 999-dot shapes are the control: they pass with the old 999-dot cut too, the others don't.
 *    Version:      0.1.0
 *    Created:      02-12-2026
 *    Modified:     02-12-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

namespace
{
	constexpr uint32_t TVMR = 0x00;   // TV mode selection, p.36
	constexpr uint32_t FBCR = 0x02;   // frame buffer change mode, p.38
	constexpr int BANK_W = 512;       // the draw bank with TVMR 0, 16 bits a dot (p.36)
	constexpr int BANK_H = 256;
	constexpr uint32_t CMD_BYTES = 0x20;   // a command table (Figure 8.3, p.142)
	constexpr uint32_t GRD_ADDR = 0x30000;
	constexpr uint32_t ADDR_UNIT = 8;      // CMDGRDA is the address divided by 8 (p.95)
	constexpr uint16_t CMD_END = 0x8000;   // draw end (7.10, p.132)
	constexpr uint16_t CTRL_POLYGON = 0x4;     // 7.7 p.126
	constexpr uint16_t CTRL_LINE = 0x6;        // 7.9 p.130
	constexpr uint16_t CTRL_USER_CLIP = 0x8;   // 7.2 p.112
	constexpr uint16_t CTRL_SYS_CLIP = 0x9;    // 7.1 p.110
	constexpr uint16_t CTRL_LOCAL = 0xA;       // 7.3 p.116
	constexpr uint16_t PMOD_GOURAUD = 0x4;     // colour calculation bit 2 (p.93)
	constexpr int VERTEX_MIN = -1024;          // the vertex range (p.105)
	constexpr int VERTEX_MAX = 1023;
	constexpr int GOURAUD_NEUTRAL = 0x10;      // a Gouraud value of 10H adds nothing (Table 5.3, p.65)

	constexpr uint16_t rgb(int r, int g, int b) { return static_cast<uint16_t>(0x8000 | (b << 10) | (g << 5) | r); }
	constexpr uint16_t RED = rgb(31, 0, 0);

	struct Quad { int xa, ya, xb, yb, xc, yc, xd, yd; };

	struct Rig
	{
		std::unique_ptr<saturn::SystemBus> bus = std::make_unique<saturn::SystemBus>();
		std::unique_ptr<saturn::Vdp1> vdp1 = std::make_unique<saturn::Vdp1>(bus.get());
		int sysXC = BANK_W - 1, sysYC = BANK_H - 1, localX = 0, localY = 0;

		Rig()
		{
			reg(TVMR, 0);
			reg(FBCR, 0);
			vdp1->_swapBanks();
			std::fill(bus->vdp1Fb.begin(), bus->vdp1Fb.end(), uint8_t{0});
		}
		void reg(uint32_t off, uint16_t v)
		{
			bus->vdp1Regs[off] = static_cast<uint8_t>(v >> 8);
			bus->vdp1Regs[off + 1] = static_cast<uint8_t>(v & 0xFF);
		}
		void vram16(uint32_t a, uint16_t v)
		{
			bus->vdp1Vram[a] = static_cast<uint8_t>(v >> 8);
			bus->vdp1Vram[a + 1] = static_cast<uint8_t>(v & 0xFF);
		}
		uint16_t dot(int x, int y) const
		{
			const size_t o = static_cast<size_t>(y * BANK_W + x) * 2;
			return static_cast<uint16_t>((bus->vdp1Fb[o] << 8) | bus->vdp1Fb[o + 1]);
		}
		void command(uint32_t slot, uint16_t ctrl, uint16_t pmod, uint16_t colr, const Quad& q, uint16_t grda = 0)
		{
			const uint16_t w[15] = { ctrl, 0, pmod, colr, 0, 0,
				static_cast<uint16_t>(q.xa), static_cast<uint16_t>(q.ya), static_cast<uint16_t>(q.xb), static_cast<uint16_t>(q.yb),
				static_cast<uint16_t>(q.xc), static_cast<uint16_t>(q.yc), static_cast<uint16_t>(q.xd), static_cast<uint16_t>(q.yd), grda };
			for(uint32_t i = 0; i < 15; i++) vram16(slot * CMD_BYTES + i * 2, w[i]);
		}
		// The set commands, then one drawing command, then the draw end
		bool draw(uint16_t ctrl, uint16_t pmod, uint16_t colr, const Quad& q, uint16_t grda = 0)
		{
			command(0, CTRL_SYS_CLIP, 0, 0, Quad{0, 0, 0, 0, sysXC, sysYC, 0, 0});
			command(1, CTRL_USER_CLIP, 0, 0, Quad{0, 0, 0, 0, sysXC, sysYC, 0, 0});
			command(2, CTRL_LOCAL, 0, 0, Quad{localX, localY, 0, 0, 0, 0, 0, 0});
			command(3, ctrl, pmod, colr, q, grda);
			vram16(4 * CMD_BYTES, CMD_END);
			vdp1->_configureGeometry();
			return vdp1->_drawCommands();
		}
	};

	int checks = 0;
	int failed = 0;

	void report(const char* name, int bad, const char* first)
	{
		checks++;
		if(!bad) { std::printf("ok   %s\n", name); return; }
		failed++;
		std::printf("FAIL %s: %d dots differ, %s\n", name, bad, first);
	}

	// The whole bank against a rectangle of 'inside' (inclusive, p.127) and 0 around it
	void rectangle(const char* name, uint16_t ctrl, uint16_t pmod, uint16_t colr, const Quad& q, int x0, int y0, int x1, int y1, uint16_t inside, bool gouraud = false)
	{
		Rig rig;
		uint16_t grda = 0;
		if(gouraud)
		{
			// the four entries equal, so nothing depends on how the values are stepped between the vertices (#108)
			for(uint32_t i = 0; i < 4; i++) rig.vram16(GRD_ADDR + i * 2, rgb(GOURAUD_NEUTRAL + 4, GOURAUD_NEUTRAL + 4, GOURAUD_NEUTRAL + 4) & 0x7FFF);
			grda = static_cast<uint16_t>(GRD_ADDR / ADDR_UNIT);
		}
		if(!rig.draw(ctrl, pmod, colr, q, grda)) { report(name, 1, "the drawing did not finish"); return; }
		int bad = 0;
		char first[96] = {0};
		for(int y = 0; y < BANK_H; y++)
			for(int x = 0; x < BANK_W; x++)
			{
				const uint16_t want = (x >= x0 && x <= x1 && y >= y0 && y <= y1) ? inside : 0;
				const uint16_t got = rig.dot(x, y);
				if(got == want) continue;
				if(!bad++) std::snprintf(first, sizeof first, "first at (%d,%d): %04X, expected %04X", x, y, got, want);
			}
		report(name, bad, first);
	}

	// A polygon across 'span' dots horizontally, rows 10..20, and one down 'span' rows, columns 100..110
	void wide(const char* name, int xa, int span)
	{
		rectangle(name, CTRL_POLYGON, 0, RED, Quad{xa, 10, xa + span, 10, xa + span, 20, xa, 20},
			std::max(xa, 0), 10, std::min(xa + span, BANK_W - 1), 20, RED);
	}
	void tall(const char* name, int ya, int span)
	{
		rectangle(name, CTRL_POLYGON, 0, RED, Quad{100, ya, 110, ya, 110, ya + span, 100, ya + span},
			100, std::max(ya, 0), 110, std::min(ya + span, BANK_H - 1), RED);
	}

	// The console's quad (#30's comment; cheviman/saturn-fullset#145's disc mic3d_ortho1, VDP1 table 5, local origin 176,112, a 352x224
	// screen): A (20,84), B (-251,-172), C (-1022,-172), D (-1023,25); A-D runs 1043 dots. The console fills the
	// triangle up and to the left of the edge A-B. The dots checked are well away from the edges: A-B crosses y 100 at
	// x 94 and y 150 at x 147, A-D is at y 186 at x 10, B-C is above the screen.
	void consoleQuad()
	{
		Rig rig;
		rig.sysXC = 351; rig.sysYC = 223;
		rig.localX = 176; rig.localY = 112;
		if(!rig.draw(CTRL_POLYGON, 0, RED, Quad{20, 84, -251, -172, -1022, -172, -1023, 25})) { report("console quad", 1, "the drawing did not finish"); return; }
		const struct { int x, y; uint16_t want; } dots[] = {
			{20, 50, RED}, {60, 100, RED}, {100, 150, RED}, {10, 170, RED},
			{60, 10, 0}, {150, 100, 0}, {60, 200, 0}, {300, 150, 0},
		};
		int bad = 0;
		char first[96] = {0};
		for(const auto& d : dots)
		{
			const uint16_t got = rig.dot(d.x, d.y);
			if(got == d.want) continue;
			if(!bad++) std::snprintf(first, sizeof first, "first at (%d,%d): %04X, expected %04X", d.x, d.y, got, d.want);
		}
		report("console quad, an edge of 1043 dots (mic3d_ortho1 table 5)", bad, first);
	}
}

int main()
{
	// control: up to 999 dots, drawn the same under the old cut
	wide("control: a polygon 999 dots wide", -488, 999);
	tall("control: a polygon 999 rows tall", -744, 999);

	// over 999 dots, inside the vertex range (p.105): the rows' lines for the wide ones, the edges for the tall ones
	wide("a polygon 1000 dots wide", -489, 1000);
	wide("a polygon 2046 dots wide", -1023, 2046);
	tall("a polygon 1000 rows tall", -745, 1000);
	tall("a polygon 2046 rows tall", -1023, 2046);
	rectangle("a polygon over the whole vertex range", CTRL_POLYGON, 0, RED,
		Quad{VERTEX_MIN, VERTEX_MIN, VERTEX_MAX, VERTEX_MIN, VERTEX_MAX, VERTEX_MAX, VERTEX_MIN, VERTEX_MAX},
		0, 0, BANK_W - 1, BANK_H - 1, RED);
	rectangle("a line over the whole vertex range", CTRL_LINE, 0, RED, Quad{VERTEX_MIN, 40, VERTEX_MAX, 40, 0, 0, 0, 0},
		0, 40, BANK_W - 1, 40, RED);
	rectangle("a Gouraud polygon 2046 dots wide, equal entries", CTRL_POLYGON, PMOD_GOURAUD, rgb(8, 8, 8),
		Quad{-1023, 10, 1023, 10, 1023, 20, -1023, 20}, 0, 10, BANK_W - 1, 20, rgb(12, 12, 12), true);
	consoleQuad();

	std::printf("%d checks, %d failed\n", checks, failed);
	return failed ? 1 : 0;
}
