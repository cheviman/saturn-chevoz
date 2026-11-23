/**
 *    Name:         fbcr_latch.cpp
 *    Description:  The VDP1's FBCR latch (#166): EOS, DIE and DIL take effect when the frame buffers switch
 *                  (ST-013-R3 p.35), so the drawing reads them from what Vdp1::_swapBanks() latched and not
 *                  from the register. The scenes write FBCR between two commands of a frame -the drawing
 *                  stopped by _drawCommands' pixel budget and resumed- and after the switch, before the
 *                  drawing; the controls write it before the switch.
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
#include <memory>
#include <string>
#include <vector>

namespace
{
	// VDP1 registers (offsets from 25D00000H), ST-013-R3
	constexpr uint32_t TVMR = 0x00;   // TV mode selection, p.36
	constexpr uint32_t FBCR = 0x02;   // frame buffer change mode, p.38
	constexpr uint16_t FBCR_EOS = 0x0010;   // EOS, bit 4, p.44
	constexpr uint16_t FBCR_DIE = 0x0008;   // DIE, bit 3, FBCR, p.38
	constexpr uint16_t FBCR_DIL = 0x0004;   // DIL, bit 2, FBCR, p.38
	constexpr uint16_t FBCR_FCM = 0x0002;   // FCM, bit 1, FBCR, p.38

	// The draw bank with TVMR 0: 512x256, 16 bits per dot (p.36)
	constexpr int BANK_W = 512;
	constexpr int BANK_H = 256;

	// The command table in VDP1 VRAM: one command per 32 bytes, 16-bit big-endian words, each field at the
	// offset Vdp1::_readCommand reads it from
	constexpr uint32_t CMD_CTRL = 0x00;   // CMDCTRL
	constexpr uint32_t CMD_LINK = 0x02;   // CMDLINK
	constexpr uint32_t CMD_PMOD = 0x04;   // CMDPMOD
	constexpr uint32_t CMD_COLR = 0x06;   // CMDCOLR
	constexpr uint32_t CMD_SRCA = 0x08;   // CMDSRCA
	constexpr uint32_t CMD_SIZE = 0x0A;   // CMDSIZE
	constexpr uint32_t CMD_XA = 0x0C;     // CMDXA
	constexpr uint32_t CMD_YA = 0x0E;     // CMDYA
	constexpr uint32_t CMD_XB = 0x10;     // CMDXB
	constexpr uint32_t CMD_YB = 0x12;     // CMDYB
	constexpr uint32_t CMD_XC = 0x14;     // CMDXC
	constexpr uint32_t CMD_YC = 0x16;     // CMDYC
	constexpr uint32_t CMD_XD = 0x18;     // CMDXD
	constexpr uint32_t CMD_YD = 0x1A;     // CMDYD
	constexpr uint32_t CMD_GRDA = 0x1C;   // CMDGRDA
	constexpr uint32_t CMD_BYTES = 0x20;  // one command
	constexpr uint16_t CMD_END = 0x8000;  // CMDCTRL's END bit: the list ends here, p.70

	// CMDCTRL (p.70): command selection bits 3-0
	constexpr uint16_t CTRL_NORMAL = 0x0;
	constexpr uint16_t CTRL_SCALED = 0x1;

	// CMDPMOD (p.79): HSS bit 12, colour mode bits 5-3
	constexpr uint16_t PMOD_HSS = 0x1000;   // high-speed shrink, p.81
	constexpr uint16_t PMOD_RGB = 0x0028;   // colour mode 5, RGB, p.91

	// The character: RGB dots that say where they come from, MSB set (an RGB dot, p.91) | row << 8 | column,
	// so no dot is transparent and none is RGB's end code 7FFFH (p.86). 16 dots wide, CMDSRCA holds
	// CHAR_ADDR divided by 8 (p.103) and CMDSIZE the width in units of 8 dots (p.104)
	constexpr uint16_t RGB_DOT = 0x8000;
	constexpr uint32_t CHAR_ADDR = 0x10000;
	constexpr uint32_t SRCA_UNIT = 8;
	constexpr int CMDSIZE_X_UNIT = 8;
	constexpr int CHAR_W = 16;
	constexpr int EOS_CHAR_ROWS = 4;   // the EOS scene's character: the 5-dot sprite is 4 dots tall
	constexpr int DIE_CHAR_ROWS = 8;   // the interlace scene's character: the normal sprite is 8 dots tall

	// The sprites' top-left corner in the bank; the EOS scene's second sprite is SECOND_DY lower, the interlace
	// scene's SECOND_DX to the right
	constexpr int X0 = 16;
	constexpr int Y0 = 8;
	constexpr int SECOND_DY = 8;
	constexpr int SECOND_DX = 32;

	// The EOS scene: the sprite is 5 dots wide, and hss.py gives which character column each of them takes
	constexpr int EOS_DOTS = 5;
	const std::vector<int> EOS_COLS_0 = { 0, 4, 8, 10, 14 };
	const std::vector<int> EOS_COLS_1 = { 1, 5, 9, 11, 15 };

	// The interlace scene: what each of the three settings shows, as the first bank row the sprite fills, the
	// character row that lands on it and the step between rows. DIE 0 draws every line; DIE 1 draws one
	// field, at bank row y / 2 (Vdp1::_putpixel)
	const int DIE_ROW[3] = { Y0, Y0 / 2, Y0 / 2 };
	const int DIE_CHAR[3] = { 0, 0, 1 };
	const int DIE_STEP[3] = { 1, 2, 2 };
	constexpr int DIE_KIND_OFF = 0;   // DIE 0
	constexpr int DIE_KIND_EVEN = 1;  // DIE 1, DIL 0: the even screen lines
	constexpr int DIE_KIND_ODD = 2;   // DIE 1, DIL 1: the odd ones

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

		// a clean bank, TVMR 0 and FBCR 0, the system clipping over the whole bank, and the switch that
		// latches FBCR 0 so the first drawing starts from a known latch (p.35, #166)
		void reset()
		{
			reg(TVMR, 0);
			reg(FBCR, 0);
			vdp1->sysX2 = BANK_W - 1;
			vdp1->sysY2 = BANK_H - 1;
			vdp1->localX = 0;
			vdp1->localY = 0;
			switchBanks();
			std::fill(bus->vdp1Fb.begin(), bus->vdp1Fb.end(), uint8_t{0});
		}

		// the FBCR switch: with FCM 0 it always switches; with FCM 1 only if the program asked for it, and
		// the request is consumed
		bool switchBanks() { return vdp1->_swapBanks(); }

		// one frame: the geometry from the latch, a clean bank, and the drawing. `split` stops it after the
		// first command with _drawCommands' pixel budget, writes FBCR and resumes it, which is how a register
		// write lands BETWEEN two commands of the same frame. Returns what went wrong, or nothing
		std::string frame(bool split, uint16_t fbcrBetween)
		{
			vdp1->_configureGeometry();
			std::fill(bus->vdp1Fb.begin(), bus->vdp1Fb.end(), uint8_t{0});
			if(!split)
			{
				if(!vdp1->_drawCommands()) return "the drawing did not finish";
				return {};
			}
			if(vdp1->_drawCommands(1)) return "the budget of 1 pixel did not stop the drawing";
			reg(FBCR, fbcrBetween);
			if(!vdp1->_drawCommands()) return "the resumed drawing did not finish";
			return {};
		}

		// the character, as hss.cpp's: RGB_DOT | row << 8 | column
		void rgbCharacter(int rows)
		{
			for(int y = 0; y < rows; y++)
				for(int x = 0; x < CHAR_W; x++)
					vram16(CHAR_ADDR + static_cast<uint32_t>((y * CHAR_W + x) * 2), static_cast<uint16_t>(RGB_DOT | (y << 8) | x));
		}

		// one command at a table slot, field for field as Vdp1::_readCommand reads it
		void command(uint32_t slot, const saturn::Vdp1::Command& c)
		{
			const uint32_t a = slot * CMD_BYTES;
			vram16(a + CMD_CTRL, c.ctrl);
			vram16(a + CMD_LINK, c.link);
			vram16(a + CMD_PMOD, c.pmod);
			vram16(a + CMD_COLR, c.colr);
			vram16(a + CMD_SRCA, c.srca);
			vram16(a + CMD_SIZE, c.size);
			vram16(a + CMD_XA, static_cast<uint16_t>(c.xa));
			vram16(a + CMD_YA, static_cast<uint16_t>(c.already));
			vram16(a + CMD_XB, static_cast<uint16_t>(c.xb));
			vram16(a + CMD_YB, static_cast<uint16_t>(c.yb));
			vram16(a + CMD_XC, static_cast<uint16_t>(c.xc));
			vram16(a + CMD_YC, static_cast<uint16_t>(c.yc));
			vram16(a + CMD_XD, static_cast<uint16_t>(c.xd));
			vram16(a + CMD_YD, static_cast<uint16_t>(c.yd));
			vram16(a + CMD_GRDA, c.grda);
		}
		void end(uint32_t slot) { vram16(slot * CMD_BYTES, CMD_END); }

		// the EOS scene's table: two scaled sprites, 5 dots wide and 4 tall, HSS on
		void eosTable()
		{
			saturn::Vdp1::Command c{};
			c.ctrl = CTRL_SCALED;
			c.pmod = static_cast<uint16_t>(PMOD_RGB | PMOD_HSS);
			c.srca = static_cast<uint16_t>(CHAR_ADDR / SRCA_UNIT);
			c.size = static_cast<uint16_t>(((CHAR_W / CMDSIZE_X_UNIT) << 8) | EOS_CHAR_ROWS);
			c.xa = X0; c.already = Y0; c.xc = X0 + EOS_DOTS - 1; c.yc = Y0 + EOS_CHAR_ROWS - 1;
			command(0, c);
			c.xa = X0; c.already = Y0 + SECOND_DY; c.xc = X0 + EOS_DOTS - 1; c.yc = Y0 + SECOND_DY + EOS_CHAR_ROWS - 1;
			command(1, c);
			end(2);
		}

		// the interlace scene's table: two normal sprites side by side at Y0, 16 dots wide and 8 tall
		void dieTable()
		{
			saturn::Vdp1::Command c{};
			c.ctrl = CTRL_NORMAL;
			c.pmod = PMOD_RGB;
			c.srca = static_cast<uint16_t>(CHAR_ADDR / SRCA_UNIT);
			c.size = static_cast<uint16_t>(((CHAR_W / CMDSIZE_X_UNIT) << 8) | DIE_CHAR_ROWS);
			c.xa = X0; c.already = Y0;
			command(0, c);
			c.xa = X0 + SECOND_DX; c.already = Y0;
			command(1, c);
			end(2);
		}

		// the EOS scene's check: both sprites, every row, against hss.py's columns
		std::string eosScene(const std::vector<int>& cols)
		{
			for(int s = 0; s < 2; s++)
				for(int y = 0; y < EOS_CHAR_ROWS; y++)
					for(int k = 0; k < EOS_DOTS; k++)
					{
						const int col = cols[static_cast<size_t>(k)];
						const uint16_t want = static_cast<uint16_t>(RGB_DOT | (y << 8) | col);
						const uint16_t got = dot(X0 + k, Y0 + SECOND_DY * s + y);
						if(got != want)
						{
							char m[128];
							std::snprintf(m, sizeof m, "sprite %d row %d dot %d: column %d, expected %d", s, y, k, got & 0xFF, col);
							return m;
						}
					}
			return {};
		}

		// the interlace scene's check: what the setting shows, and (interlaced) that the field's other rows
		// hold nothing
		std::string dieScene(int kind)
		{
			const int rows = (kind == DIE_KIND_OFF) ? DIE_CHAR_ROWS : DIE_CHAR_ROWS / 2;
			for(int s = 0; s < 2; s++)
				for(int i = 0; i < rows; i++)
					for(int c = 0; c < CHAR_W; c++)
					{
						const int bankRow = DIE_ROW[kind] + i;
						const int charRow = DIE_CHAR[kind] + i * DIE_STEP[kind];
						const uint16_t want = static_cast<uint16_t>(RGB_DOT | (charRow << 8) | c);
						const uint16_t got = dot(X0 + SECOND_DX * s + c, bankRow);
						if(got != want)
						{
							char m[128];
							std::snprintf(m, sizeof m, "sprite %d bank row %d dot %d: character row %d column %d, expected row %d column %d", s, bankRow, c, (got & ~RGB_DOT) >> 8, got & 0xFF, charRow, c);
							return m;
						}
					}
			if(kind != DIE_KIND_OFF)
				for(int s = 0; s < 2; s++)
					for(int y = Y0; y < Y0 + DIE_CHAR_ROWS; y++)
						for(int x = 0; x < CHAR_W; x++)
							if(dot(X0 + SECOND_DX * s + x, y))
							{
								char m[128];
								std::snprintf(m, sizeof m, "sprite %d bank row %d dot %d holds a dot", s, y, x);
								return m;
							}
			return {};
		}
	};

	int checks = 0, failed = 0;

	// one check: PASS when nothing differed, FAIL with the first dot that did
	void check(const char* name, const std::string& what)
	{
		checks++;
		if(what.empty()) { std::printf("PASS %s\n", name); return; }
		failed++;
		std::printf("FAIL %s: %s\n", name, what.c_str());
	}
}

int main()
{
	// 1-2: EOS written between two commands of a frame, then the switch that takes it
	{
		Rig rig;
		rig.reset();
		rig.rgbCharacter(EOS_CHAR_ROWS);
		rig.eosTable();
		std::string what = rig.frame(true, FBCR_EOS);
		if(what.empty()) what = rig.eosScene(EOS_COLS_0);
		check("EOS written between two commands: that frame keeps EOS 0", what);

		rig.switchBanks();
		what = rig.frame(false, 0);
		if(what.empty()) what = rig.eosScene(EOS_COLS_1);
		check("EOS written between two commands: the next frame takes EOS 1", what);
	}

	// 3: EOS written after the switch, before the drawing
	{
		Rig rig;
		rig.reset();
		rig.rgbCharacter(EOS_CHAR_ROWS);
		rig.eosTable();
		rig.reg(FBCR, FBCR_EOS);
		std::string what = rig.frame(false, 0);
		if(what.empty()) what = rig.eosScene(EOS_COLS_0);
		check("EOS written after the switch, before drawing: that frame keeps EOS 0", what);
	}

	// 4: control, EOS written before the switch
	{
		Rig rig;
		rig.reset();
		rig.rgbCharacter(EOS_CHAR_ROWS);
		rig.eosTable();
		rig.reg(FBCR, FBCR_EOS);
		rig.switchBanks();
		std::string what = rig.frame(false, 0);
		if(what.empty()) what = rig.eosScene(EOS_COLS_1);
		check("control: EOS written before the switch, the next frame takes EOS 1", what);
	}

	// 5-6: DIL written between two commands, then the switch that takes it
	{
		Rig rig;
		rig.reset();
		rig.rgbCharacter(DIE_CHAR_ROWS);
		rig.dieTable();
		rig.reg(FBCR, FBCR_DIE);
		rig.switchBanks();
		std::string what = rig.frame(true, static_cast<uint16_t>(FBCR_DIE | FBCR_DIL));
		if(what.empty()) what = rig.dieScene(DIE_KIND_EVEN);
		check("DIL written between two commands: that frame keeps DIL 0", what);

		rig.switchBanks();
		what = rig.frame(false, 0);
		if(what.empty()) what = rig.dieScene(DIE_KIND_ODD);
		check("DIL written between two commands: the next frame takes DIL 1", what);
	}

	// 7: DIL written after the switch, before the drawing
	{
		Rig rig;
		rig.reset();
		rig.rgbCharacter(DIE_CHAR_ROWS);
		rig.dieTable();
		rig.reg(FBCR, FBCR_DIE);
		rig.switchBanks();
		rig.reg(FBCR, static_cast<uint16_t>(FBCR_DIE | FBCR_DIL));
		std::string what = rig.frame(false, 0);
		if(what.empty()) what = rig.dieScene(DIE_KIND_EVEN);
		check("DIL written after the switch, before drawing: that frame keeps DIL 0", what);
	}

	// 8: control, DIL written before the switch
	{
		Rig rig;
		rig.reset();
		rig.rgbCharacter(DIE_CHAR_ROWS);
		rig.dieTable();
		rig.reg(FBCR, static_cast<uint16_t>(FBCR_DIE | FBCR_DIL));
		rig.switchBanks();
		std::string what = rig.frame(false, 0);
		if(what.empty()) what = rig.dieScene(DIE_KIND_ODD);
		check("control: DIL written before the switch, the next frame takes DIL 1", what);
	}

	// 9: DIE written between two commands
	{
		Rig rig;
		rig.reset();
		rig.rgbCharacter(DIE_CHAR_ROWS);
		rig.dieTable();
		std::string what = rig.frame(true, FBCR_DIE);
		if(what.empty()) what = rig.dieScene(DIE_KIND_OFF);
		check("DIE written between two commands: that frame keeps DIE 0", what);
	}

	// 10-11: DIE written after the switch, before the drawing, then the switch that takes it
	{
		Rig rig;
		rig.reset();
		rig.rgbCharacter(DIE_CHAR_ROWS);
		rig.dieTable();
		rig.reg(FBCR, FBCR_DIE);
		std::string what = rig.frame(false, 0);
		if(what.empty()) what = rig.dieScene(DIE_KIND_OFF);
		check("DIE written after the switch, before drawing: that frame keeps DIE 0", what);

		rig.switchBanks();
		what = rig.frame(false, 0);
		if(what.empty()) what = rig.dieScene(DIE_KIND_EVEN);
		check("DIE: the next frame takes DIE 1", what);
	}

	// 12: control, DIE written before the switch
	{
		Rig rig;
		rig.reset();
		rig.rgbCharacter(DIE_CHAR_ROWS);
		rig.dieTable();
		rig.reg(FBCR, FBCR_DIE);
		rig.switchBanks();
		std::string what = rig.frame(false, 0);
		if(what.empty()) what = rig.dieScene(DIE_KIND_EVEN);
		check("control: DIE written before the switch, the next frame takes DIE 1", what);
	}

	// 13-14: FCM 1, the change only on the program's request
	{
		Rig rig;
		rig.reset();
		rig.rgbCharacter(EOS_CHAR_ROWS);
		rig.eosTable();
		rig.reg(FBCR, static_cast<uint16_t>(FBCR_FCM | FBCR_EOS));
		rig.bus->vdp1ChangeManual = false;
		std::string what;
		if(rig.switchBanks()) what = "the banks switched without a request";
		if(what.empty()) what = rig.frame(false, 0);
		if(what.empty()) what = rig.eosScene(EOS_COLS_0);
		check("manual change, no request: no switch, the next frame keeps EOS 0", what);

		rig.bus->vdp1ChangeManual = true;
		what.clear();
		if(!rig.switchBanks()) what = "the banks did not switch when asked";
		if(what.empty()) what = rig.frame(false, 0);
		if(what.empty()) what = rig.eosScene(EOS_COLS_1);
		check("manual change, requested: the switch takes EOS 1", what);
	}

	std::printf("checks: %d of %d pass\n", checks - failed, checks);
	return failed ? 1 : 0;
}
