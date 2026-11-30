/**
 *    Name:         vdp2_state.cpp
 *    Description:  The VDP2's part of the save state (#264): the frame's buffers, the composition's images, the
 *                  sprite layer's line color and the rotation's latches, walked in one order for saving and loading
 *                  (machine/state_io.h).
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     30-11-2026
 *    Author:       Sebastian Toyos
 */

#include "vdp2/vdp2.h"
#include "machine/state_io.h"

namespace saturn
{
	// The header's members in its order: its ints and bools leave padding between the doubles.
	static void walkRotationParams(StateIo& s, Vdp2::LayerConfig::RotationParams& v)
	{
		s.io(v.Xst);
		s.io(v.Yst);
		s.io(v.Zst);
		s.io(v.deltaXst);
		s.io(v.deltaYst);
		s.io(v.deltaX);
		s.io(v.deltaY);
		s.io(v.A);
		s.io(v.B);
		s.io(v.C);
		s.io(v.D);
		s.io(v.E);
		s.io(v.F);
		s.io(v.Px);
		s.io(v.Py);
		s.io(v.Pz);
		s.io(v.Cx);
		s.io(v.Cy);
		s.io(v.Cz);
		s.io(v.Mx);
		s.io(v.My);
		s.io(v.kx);
		s.io(v.ky);
		s.io(v.KAst);
		s.io(v.deltaKAst);
		s.io(v.deltaKAx);
		s.io(v.coefenab);
		s.io(v.screenover);
		s.io(v.coefdatasize);
		s.io(v.coeftbladdr);
		s.io(v.coefmode);
		s.io(v.which);
		s.io(v.overPattern);
		s.io(v.klce);
		s.io(v.KAacc);
		s.io(v.lineColorCoef);
		s.io(v.Xp);
		s.io(v.Yp);
		s.io(v.msb);
	}

	static void walkRotationLatch(StateIo& s, Vdp2::RotationLatch& v)
	{
		s.io(v.valid);
		s.io(v.rprctl);
		for(auto& p : v.p) walkRotationParams(s, p);
	}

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
		// #293's gradation dots and their mask, the frame's buffers as the images are (joined with #264 on 30-11-2026).
		s.io(_gradDots);
		s.io(_gradOn);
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
		s.ioEach(_rotLatch, walkRotationLatch);
		// bus: wiring (machine::reset connects the bus again).
		// _layerTab, _lnc, _lncPixel: cache (configFromRegisters and render rebuild them from the registers and _images).
		// layersOff, ignorePriority: config (the test scene's settings, not the machine's run).
	}
}
