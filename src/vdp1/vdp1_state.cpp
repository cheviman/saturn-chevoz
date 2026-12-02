/**
 *    Name:         vdp1_state.cpp
 *    Description:  The VDP1's part of the save state (#264): the frame buffer, the drawing's invariants and the
 *                  per-pixel state, walked in one order for saving and loading (machine/state_io.h).
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "vdp1/vdp1.h"
#include "machine/state_io.h"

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
		s.io(width);
		s.io(height);
		s.io(fb);
		s.io(_fbDisplay);
		s.io(_fbTmp);
		s.io(_fbWidth);
		s.io(_fbHeight);
		s.io(_fbBpp);
		s.io(_interlaced);
		s.io(_cramMode);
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
		s.io(_charWidth);
		s.io(_charHeight);
		walkColorRGB(s, _colLeft);
		s.io(_drawNumLine);
		s.io(_drawStepTex);
		s.io(_drawStepR);
		s.io(_drawStepG);
		s.io(_drawStepB);
		s.io(_drawPreviousStep);
		s.io(_drawEnds);
		s.io(_drawEndsScanned);
		s.io(_drawCutTo);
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
		s.io(lastSwap);
		s.io(commandsDrawn);
		s.io(_activeDraw);
		s.io(_drawAddr);
		s.io(_drawGuard);
		s.io(_drawReturn);
		s.io(pxFrame);
		s.io(_pxSegment);
		// bus: wiring (machine::reset connects the bus again).
		// workerMode: configuration (set once at reset, not part of the run's state).
		// _drawCmd: scratch (a pointer into the command list, rebuilt from the queue on load).
	}
}
