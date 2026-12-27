/**
 *    Name:         vdp1_state.cpp
 *    Description:  The VDP1's part of the save state (#91): the frame buffer, the drawing's invariants and the
 *                  per-pixel state, walked in one order for saving and loading (machine/state_io.h).
 *    Version:      0.2.6
 *    Created:      29-11-2026
 *    Modified:     21-12-2026 (#161: _eraseDue, _eraseField), 12-12-2026 (#212: _changeDue, _changeFbcr)
 *    Author:       Sebastian Toyos
 */

#include "vdp1/vdp1.h"
#include "machine/state_io.h"
#include "vdp2/vdp2.h"
#include "system_bus/system_bus.h"

// A frame buffer bank's 256 Kbytes, and the output's bytes a dot (RGBA).
#define STATE_VDP1_BANK_BYTES	0x40000
#define STATE_VDP1_OUTPUT_BYTES	4
// The widest and tallest character CMDSIZE gives (ST-013-R3, CMDSIZE: 6 bits of 8 dots, 8 bits of lines).
#define STATE_VDP1_CHAR_WIDTH	504
#define STATE_VDP1_CHAR_HEIGHT	255
// The commands a list is cut at without the system clock (_drawCommands). On the clock the walk counts up to the
// tables VDP1 VRAM holds (VDP1_VRAM_TABLES, #172).
#define STATE_VDP1_COMMANDS	4000

namespace saturn
{
	static void walkColorRGB(StateIo& s, Vdp1::ColorRGB& v)
	{
		s.io(v.r);
		s.io(v.g);
		s.io(v.b);
	}

	static void walkSpriteInfo(StateIo& s, Vdp1::SpriteInfo& v)
	{
		s.io(v.index);
		s.io(v.priority);
		s.io(v.calcColor);
		s.io(v.shadowMsb);
		s.io(v.shadowNormal);
	}

	void Vdp1::serialize(StateIo& s)
	{
		s.tag("vdp1");
		// The output's geometry, which the VDP2's TVMD sets, and the buffer of that size (#131).
		s.ioCount(width, VDP2_MAX_WIDTH, "VDP1 output width");
		s.ioCount(height, VDP2_MAX_HEIGHT, "VDP1 output height");
		s.require(width > 0 && height > 0, "VDP1 output size");
		s.ioSized(fb, static_cast<size_t>(width) * height * STATE_VDP1_OUTPUT_BYTES, "VDP1 output buffer");
		s.ioSized(_fbDisplay, STATE_VDP1_BANK_BYTES, "VDP1 display bank");
		s.ioSized(_fbTmp, STATE_VDP1_BANK_BYTES, "VDP1 spare bank");
		s.io(_fbWidth);
		s.io(_fbHeight);
		s.io(_fbBpp);
		// _fbRead takes y * _fbWidth + x unmasked: only TVMR's three banks (ST-013-R3, TVM), each 256 Kbytes.
		s.require((_fbWidth == 512 && _fbHeight == 512 && _fbBpp == 1) || (_fbWidth == 1024 && _fbHeight == 256 && _fbBpp == 1)
			|| (_fbWidth == 512 && _fbHeight == 256 && _fbBpp == 2), "VDP1 bank geometry");
		s.io(_interlaced);
		s.require(_interlaced == 1 || _interlaced == 2, "VDP1 interlace step");
		s.ioIndex(_cramMode, 4, "VDP1 color RAM mode");
		s.io(localX);
		s.io(localY);
		s.io(sysX2);
		s.io(sysY2);
		s.io(userX1);
		s.io(userY1);
		s.io(userX2);
		s.io(userY2);
		s.io(_pixel);
		s.io(_pixOpaque);
		s.ioCount(_charWidth, STATE_VDP1_CHAR_WIDTH, "VDP1 character width");
		s.ioCount(_charHeight, STATE_VDP1_CHAR_HEIGHT, "VDP1 character height");
		walkColorRGB(s, _colLeft);
		s.io(_drawNumLine);
		s.io(_drawStepTex);
		s.io(_drawGrd);
		walkColorRGB(s, _drawGrdFrom);
		walkColorRGB(s, _drawGrdTo);
		s.io(_drawGrdDots);
		s.io(_drawPreviousStep);
		s.io(_drawEnds);
		s.io(_gpIsTextured);
		s.io(_gpSPD);
		s.io(_gpEndsOn);
		s.io(_gpMode);
		s.io(_gpFlip);
		s.io(_gpAddrChar);
		s.io(_gpColorbank);
		s.io(_gpColorlut);
		s.io(_gpMesh);
		s.io(_gpMsbon);
		s.io(_gpSubmode);
		s.io(_gpHss);
		s.io(_gpEos);
		s.io(_drawTexLength);
		for(auto& c : _grd) walkColorRGB(s, c);
		s.io(_xLeft);
		s.io(_yLeft);
		s.io(_xRight);
		s.io(_yRight);
		walkSpriteInfo(s, _spi);
		s.io(_pris);
		s.io(_ccrs);
		s.io(_fbcrSwitch);
		s.io(_fbcrDisplay);
		s.io(weaveFields);
		s.io(_loprPending);
		s.io(lastPlot);
		s.io(lastErase);
		s.io(_eraseDisplayed);
		s.io(_eraseShown.ewdr); s.io(_eraseShown.ewlr); s.io(_eraseShown.ewrr);
		s.io(_changeDue); s.io(_changeFbcr);
		s.io(_eraseDue); s.io(_eraseField);
		s.io(lastSwap);
		s.io(commandsDrawn);
		s.io(_activeDraw);
		s.io(_drawAddr);
		// The walk's own limit: the machine's draws are timed (a rig without the scheduler draws in one go).
		s.ioCount(_drawGuard, bus->plan ? VDP1_VRAM_TABLES : STATE_VDP1_COMMANDS, "VDP1 command count");
		s.io(_drawReturn);
		s.io(pxFrame);
		s.io(_pxSegment);
		// The drawing on the system clock (#146).
		s.io(drawStarted);
		s.io(drawEnded);
		s.io(_drawAt);
		s.io(_drawFrac);   // #157: the cycle's fraction the tables so far left
		s.io(_drawEndAt);
		s.io(_drawUntil);
		s.io(_drawEndCopr);
		// bus: wiring (machine::reset connects the bus again).
		// workerMode: configuration (set once at reset, not part of the run's state).
		// _drawCmd: scratch (a pointer into the command list, rebuilt from the queue on load).
		// _drawCost, _lineOut, _lineIn, _lineState: scratch of one table's drawing (#157), which the walk does at once.
	}
}
