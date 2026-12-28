/**
 *    Name:         vdp2_state.cpp
 *    Description:  The VDP2's part of the save state (#91): the frame's buffers, the composition's images, the
 *                  sprite layer's line color and the rotation's latches, walked in one order for saving and loading
 *                  (machine/state_io.h).
 *    Version:      0.2.1
 *    Created:      29-11-2026
 *    Modified:     26-12-2026 (0.2.1: #344), 04-12-2026 (#117: the sprite layer among the VDP2's images)
 *    Author:       Sebastian Toyos
 */

#include "vdp2/vdp2.h"
#include "machine/state_io.h"

// Values a pixel of the offsets, line colours and gradation dots (R, G, B) and bytes a pixel of the frames (RGBA),
// as the constructor and _resize size them.
#define STATE_VDP2_CHANNELS	3
#define STATE_VDP2_RGBA	4
// The screens a composed image's entry names: NBG0-NBG3, RBG0 and RBG1.
#define STATE_VDP2_SCREENS	6
// Rotation parameters A and B (RotationParams::which), and the line colour a coefficient gives: 7 bits, -1 none.
#define STATE_VDP2_ROTATIONS	2
#define STATE_VDP2_COEF_LC_MAX	127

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
		s.io(v.coefInCram);
		s.ioIndex(v.which, STATE_VDP2_ROTATIONS, "VDP2 rotation parameter");
		s.io(v.overPattern);
		s.io(v.klce);
		s.io(v.KAacc);
		s.io(v.lineColorCoef);
		s.require(v.lineColorCoef >= -1 && v.lineColorCoef <= STATE_VDP2_COEF_LC_MAX, "VDP2 rotation line colour");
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

	// #339: a line past the picture's tallest is none of composeOn's.
	static void walkLineRegisters(StateIo& s, Vdp2::LineRegisters& v)
	{
		s.ioIndex(v.line, VDP2_MAX_HEIGHT, "VDP2 registers' line");
		s.io(v.regs);
	}

	void Vdp2::serialize(StateIo& s)
	{
		s.tag("vdp2");
		// The geometry, and every buffer of the frame sized by it: the render indexes them by line and dot (#131).
		s.ioCount(width, VDP2_MAX_WIDTH, "VDP2 width");
		s.ioCount(height, VDP2_MAX_HEIGHT, "VDP2 height");
		s.require(width > 0 && height > 0, "VDP2 size");
		const size_t dots = static_cast<size_t>(width) * height;
		s.ioSized(fb, dots * STATE_VDP2_RGBA, "VDP2 frame buffer");
		s.ioSized(_alpha, dots, "VDP2 alpha");
		s.ioSized(priorities, dots, "VDP2 priorities");
		s.ioSized(shadowOk, dots, "VDP2 shadow mask");
		s.ioSized(_offsetTop, dots * STATE_VDP2_CHANNELS, "VDP2 color offsets");
		s.ioSized(fbBeforeOffset, dots * STATE_VDP2_RGBA, "VDP2 frame before the offset");
		s.ioSized(_images, dots * VDP2_COMPOSE_DEPTH, "VDP2 composed images");
		// _resolveImages takes _layerTab[layer] for an entry that is neither the back screen nor empty.
		for(const auto& e : _images)
			s.require(e.layer < STATE_VDP2_SCREENS || e.layer == VDP2_COMPOSE_BACK || e.layer == VDP2_COMPOSE_EMPTY || e.layer == VDP2_COMPOSE_SPRITE, "VDP2 image's screen");
		s.ioSized(_lncOfPixel, dots * STATE_VDP2_CHANNELS, "VDP2 pixels' line colours");
		// #116's gradation dots and their mask, the frame's buffers as the images are (joined with #91 on 30-11-2026).
		s.ioSized(_gradDots, dots * STATE_VDP2_CHANNELS, "VDP2 gradation dots");
		s.ioSized(_gradOn, dots, "VDP2 gradation mask");
		s.io(_pix);
		s.ioSized(spriteShown, dots, "VDP2 sprite mask");
		s.ioSized(spriteLineColor, static_cast<size_t>(height) * VDP2_SPRITE_LNC_BYTES, "VDP2 sprite line colours");
		// The walk over the lines starts at _fieldStart and steps by _fieldStep (render, _clear): every loop stops at
		// height, so a start below 0 or a step of 0 is what would leave the buffers or never end. render makes them as
		// field + bandStart * step and step * bandStep, a step of 1 or 2: both stay under twice the tallest picture.
		s.ioIndex(_field, 2, "VDP2 field");
		s.ioCount(_fieldStart, 2 * VDP2_MAX_HEIGHT, "VDP2 first line");
		s.ioCount(_fieldStep, 2 * VDP2_MAX_HEIGHT, "VDP2 line step");
		s.require(_fieldStep >= 1, "VDP2 line step");
		s.io(bandStart);
		s.ioCount(bandStep, VDP2_MAX_HEIGHT, "VDP2 band count");
		s.require(bandStep >= 1 && bandStart >= 0 && bandStart < bandStep, "VDP2 band");
		s.io(fieldForced);
		s.require(fieldForced >= -1 && fieldForced <= 1, "VDP2 forced field");
		s.ioMax(_fb32, static_cast<size_t>(VDP2_MAX_WIDTH) * VDP2_MAX_HEIGHT, "VDP2 32-bit view");
		// latchRotationLine grows it to the display line it reads.
		s.ioEachMax(_rotLatch, walkRotationLatch, VDP2_MAX_HEIGHT, "VDP2 rotation latches");
		s.ioEachMax(lineRegisters, walkLineRegisters, VDP2_MAX_HEIGHT, "VDP2 registers by line");
		// #360: the last frame's, for double density's other field
		s.ioEachMax(_rotLatchBefore, walkRotationLatch, VDP2_MAX_HEIGHT, "VDP2 rotation latches before");
		s.ioEachMax(lineRegistersBefore, walkLineRegisters, VDP2_MAX_HEIGHT, "VDP2 registers by line before");
		s.ioIndex(lineField, 2, "VDP2 lines' field");
		// bus: wiring (machine::reset connects the bus again).
		// spriteDots, _spriteLayer: cache (composeFrame publishes the dots from the VDP1's banks and render builds the
		// sprite's config from the registers before every frame, #117).
		// _layerTab, _lnc, _lncPixel: cache (configFromRegisters and render rebuild them from the registers and _images).
		// layersOff, ignorePriority: config (the test scene's settings, not the machine's run).
	}
}
