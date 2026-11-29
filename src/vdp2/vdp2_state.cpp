/**
 *    Name:         vdp2_state.cpp
 *    Description:  The VDP2's part of the save state (#264): the frame's buffers, the composition's images, the
 *                  sprite layer's line color and the rotation's latches, walked in one order for saving and loading
 *                  (machine/state_io.h).
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "vdp2/vdp2.h"
#include "machine/state_io.h"

namespace saturn
{
	void Vdp2::serialize(StateIo& s)
	{
		s.tag("vdp2");
		s.io(width);
		s.io(height);
		s.io(fb);
		s.io(_alpha);
		s.io(priorities);
		s.io(shadowOk);
		s.io(_offsetTop);
		s.io(fbBeforeOffset);
		s.io(_images);
		s.io(_lncOfPixel);
		s.io(_pix);
		s.io(spriteShown);
		s.io(spriteLineColor);
		s.io(_field);
		s.io(_fieldStart);
		s.io(_fieldStep);
		s.io(bandStart);
		s.io(bandStep);
		s.io(fieldForced);
		s.io(_fb32);
		s.io(_rotLatch);
		// bus: wiring (machine::reset connects the bus again).
		// _layerTab, _lnc, _lncPixel: cache (configFromRegisters and render rebuild them from the registers and _images).
		// layersOff, ignorePriority: config (the test scene's settings, not the machine's run).
	}
}
