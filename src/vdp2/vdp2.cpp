/**
 *    Name:         vdp2.cpp
 *    Description:  Ported from htmlsaturn (comments kept).
 *    Version:      0.1.20
 *    Created:      17-11-2026
 *    Modified:     31-12-2026 (0.1.20: #194, a cell screen's line scroll wraps at its map), 31-12-2026 (0.1.19: #383, render()'s decoding in functions, for the GPU's composer), 26-12-2026 (0.1.18: #194, a table read per line takes no delta KAx; 0.1.17: #344, the coefficient table in color RAM with CRKTE), 21-12-2026 (0.1.16: #262, patternName split out of _pixelOfName; the back and line screens' table
 *                  addresses kept), 10-12-2026 (#259 asks whether the console's OR is per cell)
 *    Author:       Sebastian Toyos
 */
#include "sh2/sh2.h"
#include "cart/cart.h"
#include "cd/cd.h"
#include "m68k/m68k.h"
#include "m68k_core/m68k_core.h"
#include "scheduler/scheduler.h"
#include "scsp/scsp.h"
#include "scu/scu.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp1_worker/vdp1_worker.h"
#include "vdp2/vdp2.h"
#include "vdp2_worker/vdp2_worker.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cctype>
#include <algorithm>
#include <string>
#include <vector>
#include <array>
#include <tuple>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <memory>
#include <regex>
#include <map>

namespace saturn
{

// ==== chunk vdp2_00 ====
const bool VDP2_LITTLE_ENDIAN = [] {
    uint8_t b[4] = { 0, 0, 0, 0 };
    uint32_t* p = reinterpret_cast<uint32_t*>(b);
    *p = 1;
    return b[0] == 1;
}();

const std::array<int, 8> VDP2_HRESO_WIDTH = { 320, 352, 640, 704, 320, 352, 640, 704 };
const std::array<int, 4> VDP2_VRESO_HEIGHT = { 224, 240, 256, -1 };

// Values per pixel in _offsetTop: the offset's R, G and B, each a signed 9-bit COxR/COxG/COxB (180114H to
// 18011EH, ST-058-R2 p.253).
constexpr int VDP2_OFFSET_CHANNELS = 3;
// The output framebuffer's bytes per pixel (R, G, B, A) and a channel's top value, where the offset saturates
// (8 bits per channel in fb, as COLOR_ADD in vidsoft.c clamps).
constexpr size_t VDP2_FB_BYTES_PER_PIXEL = 4;
constexpr int VDP2_CHANNEL_MAX = 255;
// TVMD (180000H, ST-058-R2 p.16): HRESO bits 2-1 at 01B are Hi-Res graphic A and B (640 and 704 dots, HRESO
// 010B and 011B), not the exclusive monitor's (11B); LSMD1 (bit 7) is set in single-density (10B) and
// double-density (11B) interlace.
constexpr int VDP2_TVMD_HIRES_SHIFT = 1;
constexpr int VDP2_TVMD_HIRES_MASK = 0x3;
constexpr int VDP2_TVMD_HIRES = 0x1;
constexpr int VDP2_TVMD_LSMD1 = 0x80;
// TVMD LSMD (bits 7-6, p.16) at 11B is double-density interlace; HRESO bit 2 (TVMD bit 2) set is the
// exclusive monitor's modes (HRESO 100B to 111B, p.16).
constexpr int VDP2_TVMD_LSMD_SHIFT = 6;
constexpr int VDP2_TVMD_LSMD_MASK = 0x3;
constexpr int VDP2_TVMD_LSMD_DOUBLE_DENSITY = 0x3;
constexpr int VDP2_TVMD_HRESO_EXCLUSIVE = 0x4;
// TVMD DISP (bit 15): 0 means the picture is not shown on TV screen, 1 means it is (ST-058-R2 p.16;
// the bit configuration map, section 15.3, p.267).
constexpr uint16_t VDP2_REG_TVMD = 0x00;
constexpr uint16_t VDP2_TVMD_DISP = 0x8000;
// THE FRAME WITH THE DISPLAY OFF (#86): the colour the VDP2 outputs over the whole frame while DISP is 0.
// What the manual says, and why black was chosen over the border colour:
//  - With DISP at 0, no picture appears on the TV screen (p.267). It does not say what is output instead.
//  - The border area, the standard display area minus the set display area, shows black or the
//    back screen depending on BDCLMD (TVMD bit 8): 0 black, 1 the back screen
//    (section 2.3, Figure 2.2, p.15, p.267). That area lies inside the vertical display period.
//  - With DISP at 0 the VBLANK bit of TVSTAT always reads 1 (TVSTAT, p.21; system_bus.cpp): the chip has no
//    vertical display period at all, and the video signal in the blanking interval is at blanking level, black.
// So with no display period there is no border for BDCLMD to colour, and the frame is the blanking's black
// whatever BDCLMD and the back screen hold. The other reading, that DISP 0 only blanks the picture and the
// whole screen becomes border (black or the back screen by BDCLMD), was ruled out on the console.
//ok, 04-12-2026: measured on the console (Saturn + SAROO, sdk/tests/dispoff at 916c339, #86): with a red back
// screen and DISP 0 the TV shows black under BDCLMD 1 and under BDCLMD 0 alike, keeping sync; the control
// phases (DISP 1, green and blue back screens) show their colour.
constexpr std::array<int, 3> VDP2_BLANKING_RGB = { 0, 0, 0 };
// In double-density interlace the window's vertical coordinates drop bit 0 (Table 8.2, ST-058-R2 p.183): the
// register's value shifted right by one is the field's line, as a frame line shifted right by one is.
constexpr int VDP2_WINDOW_Y_DOUBLE_DENSITY_SHIFT = 1;
// WPEY0 (1800C6H) and WPEY1 (1800CEH), the normal windows' vertical end (ST-058-R2 p.181), 9 bits, and the
// first of the four values the restriction on them names (see _windowEndInvalid).
constexpr uint32_t VDP2_REG_WPEY0 = 0xC6;
constexpr uint32_t VDP2_REG_WPEY1 = 0xCE;
constexpr int VDP2_WINDOW_Y_MASK = 0x1FF;
constexpr int VDP2_WPEY_INVALID_FROM = 0x1FC;
// SPCTL's bits are in vdp2.h (#117: the VDP1 decodes the sprite dots with them). The sprite window exists for
// sprite types 2 to 7 with every sprite pixel in palette format (p.187).
constexpr int VDP2_SPWIN_TYPE_FIRST = 2;
constexpr int VDP2_SPWIN_TYPE_LAST = 7;
// WCTLC (1800D4H, ST-058-R2 p.193): the sprite's transparent process window is its upper byte, SPW0A (bit 8) to
// SPLOG (bit 15), laid out as each scroll screen's byte (N0W0A bit 0 to N0LOG bit 7).
constexpr uint32_t VDP2_REG_WCTLC = 0xD4;
constexpr int VDP2_WCTL_SPRITE_SHIFT = 8;


Vdp2::Vdp2(SystemBus* bus)
{
    this->bus = bus;
    // Startup values; _configureResolution() overwrites them with what TVMD says on
    // every render(). 320x224 is mode 0 of HRESO/VRESO, i.e. what is left if the
    // register is zero (test bus, synthetic scene, before the first frame).
    this->width = 320;
    this->height = 224;
    this->fb = std::vector<uint8_t>(this->width * this->height * 4);   // output RGBA
    // Color calculation ratio (6 bits) of the layer that ended up on top at each
    // pixel. The CCRTMD mode needs it (blending with the ratio of the layer
    // below), and it is equivalent to the alpha channel that Titan stores per pixel in Yabause.
    this->_alpha = std::vector<uint8_t>(this->width * this->height);
    // Priority (0-7) of the layer that ended up IN FRONT at each pixel, so that the sprite
    // layer knows what to compare against. It is per pixel and not per layer because the
    // sprite priority is ALSO per pixel: the PR bits of the VDP1 word
    // index PRISA-D, so the sprite layer cannot
    // enter the render() sort as one more layer. 0 = backdrop.
    this->priorities = std::vector<uint8_t>(this->width * this->height);
    // Shadow: 1 if the layer that ended up IN FRONT at that pixel accepts having
    // a shadow cast on it (SDCTL). It is separate from priorities[] because they are
    // two different questions: priorities[] says WHICH PRIORITY won, and the sprite
    // layer also needs to know whether that layer enabled shadow. The VDP1 does not
    // know WHICH layer painted each pixel -only with what priority-, so we give it
    // the answer from here.
    this->shadowOk = std::vector<uint8_t>(this->width * this->height);
    // Color offset of the layer that ended up IN FRONT at each pixel, three signed values (r, g, b)
    // per pixel: render() adds it to the finished image, after color calculation (#27).
    this->_offsetTop = std::vector<int16_t>(this->width * this->height * VDP2_OFFSET_CHANNELS);
    // The same image before that offset: what a sprite that ends up in front blends with (#39).
    this->fbBeforeOffset = std::vector<uint8_t>(this->width * this->height * VDP2_FB_BYTES_PER_PIXEL);
    this->_images = std::vector<ComposeEntry>(static_cast<size_t>(this->width) * this->height * VDP2_COMPOSE_DEPTH);
    this->_lncOfPixel = std::vector<uint8_t>(static_cast<size_t>(this->width) * this->height * VDP2_OFFSET_CHANNELS);
    this->_gradDots = std::vector<uint8_t>(static_cast<size_t>(this->width) * this->height * VDP2_OFFSET_CHANNELS);
    this->_gradOn = std::vector<uint8_t>(static_cast<size_t>(this->width) * this->height);
    // Where the sprite layer's window lets it show (#41); with no window, everywhere.
    this->spriteShown = std::vector<uint8_t>(this->width * this->height, 1);
    // The line color under the sprite layer, per line (#49); none inserted until SPLCEN asks.
    this->spriteLineColor = std::vector<uint8_t>(this->height * VDP2_SPRITE_LNC_BYTES);

    // --- Layer isolation (debug) ---
    // Bisection by layers: turn layers off one at a time to see which one draws what, and by
    // elimination which one is MISSING (the one that should paint something and does not show up). It is the only
    // way to know which layer is Rally's "sky" without guessing. Each layer carries
    // its 'name' (nbg0..nbg3, rbg0, rbg1), which is labeled in configFromRegisters.
    this->layersOff = std::set<std::string>();       // layer names that are NOT drawn
    // Also show the layers the priority filter would discard (priority 0):
    // if the sky is on a layer with priority 0, it only shows up with this set to true.
    this->ignorePriority = false;

    // Interlace field for double-density (see render()): it toggles 0/1 per frame and
    // says which half of the lines is rasterized. Outside that mode it is not used: the
    // walk stays at start 0 / step 1, identical to always.
    this->_field = 0;
    this->_fieldStart = 0;
    this->_fieldStep = 1;
    // Band of this rasterizer when the render is split among several threads: this one
    // rasterizes lines bandStart, bandStart+bandStep, ... See render(). With step 1
    // (the default) it does the whole frame, which is the usual behavior.
    this->bandStart = 0;
    this->bandStep = 1;
    // Interlace field imposed from outside; -1 = toggle on its own (see render()).
    this->fieldForced = -1;
}

// --- The composing thread's copies (#162) ---

// The frame's buffers and the state composing leaves: what the save state walks (vdp2_state.cpp) less the inputs and
// the caller's settings. A target of another size keeps it, with the buffers' contents carried over it, as a resize
// after composing in line leaves them.
void Vdp2::copyOutput(const Vdp2& from)
{
	const int keepWidth = this->width, keepHeight = this->height;
	const bool resized = keepWidth != from.width || keepHeight != from.height;
	this->width = from.width;
	this->height = from.height;
	this->fb = from.fb;
	this->_alpha = from._alpha;
	this->priorities = from.priorities;
	this->shadowOk = from.shadowOk;
	this->_offsetTop = from._offsetTop;
	this->fbBeforeOffset = from.fbBeforeOffset;
	this->_images = from._images;
	this->_lncOfPixel = from._lncOfPixel;
	this->_gradDots = from._gradDots;
	this->_gradOn = from._gradOn;
	this->_pix = from._pix;
	this->spriteShown = from.spriteShown;
	this->spriteLineColor = from.spriteLineColor;
	this->_field = from._field;
	this->_fieldStart = from._fieldStart;
	this->_fieldStep = from._fieldStep;
	this->_fb32 = from._fb32;
	if(resized) this->_resize(keepWidth, keepHeight);
}

// The size configureResolution() gave (a VRESO of 11B keeps the height there was), the rotation tables as each line
// read them (#26), and the caller's settings.
void Vdp2::copyComposeInput(const Vdp2& from)
{
	this->_resize(from.width, from.height);
	this->_rotLatch = from._rotLatch;
	this->lineRegisters = from.lineRegisters;
	this->_rotLatchBefore = from._rotLatchBefore;
	this->lineRegistersBefore = from.lineRegistersBefore;
	this->lineField = from.lineField;
	this->layersOff = from.layersOff;
	this->ignorePriority = from.ignorePriority;
	this->bandStart = from.bandStart;
	this->bandStep = from.bandStep;
	this->fieldForced = from.fieldForced;
}

// --- Low-level readers (READ ONLY on the bus) ---

// Reads a 16-bit VDP2 register (big-endian). 'o' is the offset within
// vdp2Regs (0x00..0x1FF), equivalent to address 0x25F800xx.
uint16_t Vdp2::_r(uint32_t o)
{
    return static_cast<uint16_t>((this->bus->vdp2Regs[o] << 8) | this->bus->vdp2Regs[o + 1]);
}

// Reads a pair of 16-bit registers as a 32-bit value (the register at
// 'o' is the high part). That is how LSTA0/LSTA1/VCSTA/LWTA0/LWTA1/RPTA are defined.
uint32_t Vdp2::_rl(uint32_t o)
{
    return static_cast<uint32_t>((static_cast<uint32_t>(this->_r(o)) << 16) | this->_r(o + 2));
}

// Big-endian 16-bit word from VRAM (with wrap at 512 KB).
uint16_t Vdp2::_vw(uint32_t a)
{
    const auto& v = this->bus->vdp2Vram;
    return static_cast<uint16_t>((v[a & 0x7FFFF] << 8) | v[(a + 1) & 0x7FFFF]);
}

// Big-endian 32-bit long from VRAM (with wrap at 512 KB).
uint32_t Vdp2::_vl(uint32_t a)
{
    const auto& v = this->bus->vdp2Vram;
    return static_cast<uint32_t>((static_cast<uint32_t>(v[a & 0x7FFFF]) << 24) | (static_cast<uint32_t>(v[(a + 1) & 0x7FFFF]) << 16) |
             (static_cast<uint32_t>(v[(a + 2) & 0x7FFFF]) << 8) | v[(a + 3) & 0x7FFFF]);
}

// Packs [r,g,b] into the matching uint32 of the RGBA framebuffer (alpha 255).
// The framebuffer byte order is always RGBA, so the uint32 depends
// on the machine's endianness.
uint32_t Vdp2::_packRgb(const std::array<int, 3>& c)
{
    return VDP2_LITTLE_ENDIAN
        ? static_cast<uint32_t>((255 << 24) | (c[2] << 16) | (c[1] << 8) | c[0])
        : static_cast<uint32_t>((c[0] << 24) | (c[1] << 16) | (c[2] << 8) | 255);
}

// Converts a Saturn RGB555 word (0BBBBBGGGGGRRRRR) to [r,g,b] 0-255.
std::array<int, 3> Vdp2::_rgb555(uint16_t w)
{
    return { (w & 0x1F) * 8, ((w >> 5) & 0x1F) * 8, ((w >> 10) & 0x1F) * 8 };
}

// Converts a Color RAM index to [r,g,b]. 'mode' is the CRAM mode
// (RAMCTL CRMD): 0/1 = RGB555 (word), 2 = RGB888 (long).
std::array<int, 3> Vdp2::colorFromCram(int index, int mode)
{
    return Vdp2::colorOfCram(this->bus->cram, index, mode);
}

std::array<int, 3> Vdp2::colorOfCram(const std::vector<uint8_t>& cram, int index, int mode)
{
    if(mode == 2)
    {
        // The CRAM long in mode 2 is 0x00BBGGRR: RED in the LOW bits,
        // same as in RGB555 (R in 0-4, B in 10-14). The Saturn's convention is
        // consistent across all color formats. This used to read R from bits
        // 16-23 citing Yabause, and the channels came out swapped (the FMV
        // Sonic showed up RED): it was another Yabause-ism, the hardware has the last word.
        // In big-endian bytes of the long: o+0=flag, o+1=B, o+2=G, o+3=R.
        int o = (index * 4) & 0xFFF;
        return { cram[o + 3], cram[o + 2], cram[o + 1] };
    }
    int o = (index * 2) & 0xFFF;
    uint16_t w = static_cast<uint16_t>((cram[o] << 8) | cram[o + 1]);
    return Vdp2::_rgb555(w);
}

// Fills a ONE BYTE PER PIXEL buffer only on the lines of the current field. Outside
// double-density the step is 1 and it does exactly the same single-pass fill() as
// before; with step 2 it respects the lines of the other field, which are the previous frame's.
void Vdp2::_fillField(std::vector<uint8_t>& buf, uint8_t value)
{
    if(this->_fieldStep == 1 && this->_fieldStart == 0 && this->_drawEnd() == this->height){ std::fill(buf.begin(), buf.end(), value); return; }
    for(int j = this->_fieldStart; j < this->_drawEnd(); j += this->_fieldStep)
    {
        int o = j * this->width;
        std::fill(buf.begin() + o, buf.begin() + o + this->width, value);
    }
}

// Writes an RGB pixel to the output framebuffer (no windows or blending).
void Vdp2::_putPixel(int i, int j, const std::array<int, 3>& rgb)
{
    int o = (j * this->width + i) * 4;
    auto& fb = this->fb;
    fb[o] = static_cast<uint8_t>(rgb[0]); fb[o + 1] = static_cast<uint8_t>(rgb[1]); fb[o + 2] = static_cast<uint8_t>(rgb[2]); fb[o + 3] = 255;
}

// ---------------------------------------------------------------------------
// A screen's pixel joins the images at (i, j) (#97). Composition is no longer a painting back to front where each
// screen blended with whatever was already in the frame: the VDP2 does color calculation "between the top image and
// the second image" (12.1, p.234), so with three screens a translucent top blended with the second's result and not
// with the second, and the extended color calculation (p.236), which adds the third and fourth images, could not be
// done at all. Each pixel keeps its VDP2_COMPOSE_DEPTH images from the top down (_images), and _resolveImages()
// makes the frame once every screen is in.
//
// The pixel's priority number: the register's, or with the special priority function (11.2, p.227) its LSB from the
// character's special priority bit (mode 1) or, per dot, 1 where that bit is 1 and the dot's color code is in the
// special function code (mode 2), the high two bits the register's. A priority of 0 is transparent (p.224, p.229).
// Its place among equal priorities is Table 11.1's (p.224, LayerConfig::order), so the order the screens are drawn
// in does not decide which is on top: a dot's special priority can put it under a screen drawn before it.
//
// Whether it does its color calculation if it ends up the top image: its CCCTL bit, the color calculation window
// (WCTLD) and the special color calculation (12.3, p.245): mode 1 the character's special color calculation bit,
// mode 2 that bit and the dot's color code in the special function code, mode 3 the color RAM data's MSB (always,
// in an RGB format). Special color calculation only applies when each screen is the top image (p.247): the
// flag is read only for the top image, in _resolveImages().
// ---------------------------------------------------------------------------
//ok, 28-11-2026
void Vdp2::_putPixelLayer(int i, int j, const std::array<int, 3>& rgb, const LayerConfig& layer, bool makeCC)
{
	const size_t p = static_cast<size_t>(j) * this->width + i;

	int prio = layer.priority;
	if(layer.sprMode == VDP2_SPRM_CHARACTER)
		prio = (prio & VDP2_PRIORITY_HIGH_BITS) | (this->_pix.specPr ? 1 : 0);
	else if(layer.sprMode == VDP2_SPRM_DOT)
		prio = (prio & VDP2_PRIORITY_HIGH_BITS) | ((this->_pix.specPr && !this->_pix.rgb && this->_specialCode(layer, this->_pix.dot)) ? 1 : 0);
	//? Mode 3 is "selection not allowed" (p.229) and what the chip does with it is not in the manual: the register's
	//? number is kept, as mode 0. Mode 2 on an RGB screen is not allowed either (p.229): its LSB is read as 0.
	if(prio == 0 && !this->ignorePriority) return;

	bool cc = makeCC && layer.ccEnable;
	if(cc)
	{
		switch(layer.sccMode)
		{
			case VDP2_SCCM_CHARACTER: cc = this->_pix.specCc; break;
			case VDP2_SCCM_DOT: cc = this->_pix.specCc && !this->_pix.rgb && this->_specialCode(layer, this->_pix.dot); break;
			case VDP2_SCCM_MSB: cc = this->_pix.rgb || this->_pix.cramMsb; break;
			default: break;
		}
		//? Mode 2 on an RGB screen is not allowed (p.247): its dots are read as not in the code, so no color
		//? calculation.
	}

	ComposeEntry e;
	e.r = static_cast<uint8_t>(rgb[0]); e.g = static_cast<uint8_t>(rgb[1]); e.b = static_cast<uint8_t>(rgb[2]);
	e.layer = layer.id;
	e.rank = static_cast<uint8_t>(prio * VDP2_COMPOSE_RANK_STEP + layer.order + 1);
	e.flags = static_cast<uint8_t>((cc ? VDP2_COMPOSE_CC : 0) | (makeCC ? VDP2_COMPOSE_WINCC : 0) |
		(layer.ccEnable ? VDP2_COMPOSE_CC_BIT : 0) | (layer.colornumber >= VDP2_COLORNUMBER_RGB_FIRST ? VDP2_COMPOSE_RGB : 0));
	e.ratio = layer.alpha;

	// The gradation's screen keeps its dot whether or not it ends up among the images here: the dots to the right
	// of this one read it (#116)
	if(layer.gradation)
	{
		uint8_t* d = &this->_gradDots[p * VDP2_OFFSET_CHANNELS];
		d[0] = e.r; d[1] = e.g; d[2] = e.b;
		this->_gradOn[p] = 1;
	}

	const int k = this->_imageSlot(p, e.rank);
	if(k < 0) return;                            // under the fourth image: it shows in nothing
	// A rotation pixel's own line color (#26), kept for the pixel in case this screen is the top image
	if(this->_lncPixel)
	{
		e.flags |= VDP2_COMPOSE_LNC_PIXEL;
		uint8_t* l = &this->_lncOfPixel[p * VDP2_OFFSET_CHANNELS];
		l[0] = static_cast<uint8_t>((*this->_lncPixel)[0]);
		l[1] = static_cast<uint8_t>((*this->_lncPixel)[1]);
		l[2] = static_cast<uint8_t>((*this->_lncPixel)[2]);
	}
	//? With RBG0 and RBG1 both displayed and both carrying a coefficient's line color at a pixel, the second one
	//? drawn overwrites the first's in _lncOfPixel: not modelled (#26 notes RBG1's case too).
	this->_placeImage(p, k, e);
}

// Where an image of rank 'rank' goes among pixel p's images, from the top down: under every image of a higher rank,
// over the back screen and an empty slot. -1 when it would be under the fourth image (#97).
//ok, 04-12-2026
int Vdp2::_imageSlot(size_t p, uint8_t rank) const
{
	const ComposeEntry* s = &this->_images[p * VDP2_COMPOSE_DEPTH];
	int k = 0;
	while(k < VDP2_COMPOSE_DEPTH && s[k].layer != VDP2_COMPOSE_BACK && s[k].layer != VDP2_COMPOSE_EMPTY && s[k].rank > rank) k++;
	return k == VDP2_COMPOSE_DEPTH ? -1 : k;
}

// Puts image e at slot k of pixel p's images, the ones under it moved one down (the fourth drops out)
//ok, 04-12-2026
void Vdp2::_placeImage(size_t p, int k, const ComposeEntry& e)
{
	ComposeEntry* s = &this->_images[p * VDP2_COMPOSE_DEPTH];
	for(int m = VDP2_COMPOSE_DEPTH - 1; m > k; m--) s[m] = s[m - 1];
	s[k] = e;
}

// The screen an image belongs to (#117): the sprite layer's config, or the scroll screen's in _layerTab
//ok, 04-12-2026
const Vdp2::LayerConfig& Vdp2::_layerOf(const ComposeEntry& e) const
{
	return e.layer == VDP2_COMPOSE_SPRITE ? this->_spriteLayer : *this->_layerTab[e.layer];
}

// ---------------------------------------------------------------------------
// The sprite layer among the images (#117). The VDP2 reads the sprite data from the VDP1's frame buffer and puts
// it with the scroll screens by priority (ST-058-R2 chapters 9 and 11): a sprite dot is one of the images at its
// pixel, with the priority number its PR bits pick in PRISA-PRISD (p.209), in front of every scroll screen at an
// equal number (Table 11.1, p.224), and so it is the top image, the second, the third or the fourth as any screen
// is. Its color calculation is done "only when the conditions are met" (SPCCCS/SPCCN with SPCCEN, p.205), with
// the ratio its CC bits pick in CCRSA-CCRSD (p.210), the one "the sprite that becomes the top image" uses and the
// one the second image gives under CCRTMD (p.235); its color offset is SPCOEN/SPCOSL's (pp.251-252). So one rule,
// _resolveImages, composes it with the screens: a screen in front of a sprite blends with the sprite, its second
// image, and the extended color calculation takes it as the second, third or fourth image (Figure 12.3, p.237).
// Before #117 the VDP1 compositor put the sprite over the VDP2's finished frame afterwards.
// A dot the sprite window hides (spriteShown, #41) is not an image; a priority number of 0 is not displayed
// (p.224). The normal and transparent shadows are no image: _spriteShadows darkens the frame under them.
//? The color calculation window (WCTLD) is not applied to the sprite: the VDP1 compositor never applied it, and
//? the ticket does not change that. Not measured.
// ---------------------------------------------------------------------------
//ok, 04-12-2026
void Vdp2::_spriteImages()
{
	if(this->spriteDots.size() != static_cast<size_t>(this->width) * this->height) return;
	for(int j = this->_fieldStart; j < this->_drawEnd(); j += this->_fieldStep)
	{
		for(int i = 0; i < this->width; i++)
		{
			const size_t p = static_cast<size_t>(j) * this->width + i;
			const Vdp2SpriteDot& d = this->spriteDots[p];
			if(d.kind != VDP2_SPRITE_DOT || !this->spriteShown[p]) continue;
			if(d.priority == 0 && !this->ignorePriority) continue;
			ComposeEntry e;
			e.r = d.r; e.g = d.g; e.b = d.b;
			e.layer = VDP2_COMPOSE_SPRITE;
			e.rank = static_cast<uint8_t>(d.priority * VDP2_COMPOSE_RANK_STEP + VDP2_ORDER_SPRITE + 1);
			// The sprite's ratio counts as the second image's wherever it is one (the color calculation window
			// is not applied, the //? above)
			const bool cc = (d.flags & VDP2_SPRITE_DOT_CC) != 0;
			e.flags = static_cast<uint8_t>(VDP2_COMPOSE_WINCC | (cc ? (VDP2_COMPOSE_CC | VDP2_COMPOSE_CC_BIT) : 0) |
				((d.flags & VDP2_SPRITE_DOT_RGB) ? VDP2_COMPOSE_RGB : 0) |
				((d.flags & VDP2_SPRITE_DOT_SELF_SHADOW) ? VDP2_COMPOSE_SELF_SHADOW : 0));
			//? Table 12.2 reads the second and third images' "color calculation enable bit": a sprite has SPCCEN
			//? and a condition per dot (p.205), and a dot whose condition is not met is read as enable bit 0.
			e.ratio = d.ratio;
			const int k = this->_imageSlot(p, e.rank);
			if(k >= 0) this->_placeImage(p, k, e);
		}
	}
}

// The shadows the sprite layer casts, on the finished frame (chapter 14, pp.256-259, #115): a normal shadow, and a
// transparent shadow with TPSDSL, halve the frame where the screen under them accepts the shadow (its SDCTL bit, the
// back screen's BKSDEN) and the shadow's priority number is not under the top image's ("shadowing is only used when
// the shadowing sprite has the highest priority", p.256; a tie goes to the sprite, Table 11.1); a sprite shadow's
// dot is darkened for itself (p.259) where it is the top image. Both after the color calculation and the color
// offset, the order the VDP1 compositor had.
//? Chapters 12 to 14 of ST-058-R2 do not order the shadow against the color calculation and the color offset
//? (#39's //?); not measured on a console.
//ok, 04-12-2026
void Vdp2::_spriteShadows()
{
	if(this->spriteDots.size() != static_cast<size_t>(this->width) * this->height) return;
	for(int j = this->_fieldStart; j < this->_drawEnd(); j += this->_fieldStep)
	{
		for(int i = 0; i < this->width; i++)
		{
			const size_t p = static_cast<size_t>(j) * this->width + i;
			const Vdp2SpriteDot& d = this->spriteDots[p];
			if(d.kind == VDP2_SPRITE_NONE || !this->spriteShown[p]) continue;
			bool halve;
			if(d.kind == VDP2_SPRITE_SHADOW)
				halve = d.priority != 0 && this->shadowOk[p] && d.priority >= this->priorities[p];
			else
				halve = (d.flags & VDP2_SPRITE_DOT_SELF_SHADOW) && this->_images[p * VDP2_COMPOSE_DEPTH].layer == VDP2_COMPOSE_SPRITE;
			if(!halve) continue;
			uint8_t* c = &this->fb[p * VDP2_FB_BYTES_PER_PIXEL];
			c[0] >>= 1; c[1] >>= 1; c[2] >>= 1;
		}
	}
}

// The special function code test (10.3, pp.220-222): SFSEL picks code A or B for the screen, and SFCODE's bit k
// stands for the dots whose color code's low 4 bits are 2k or 2k+1 (p.222).
//ok, 28-11-2026
bool Vdp2::_specialCode(const LayerConfig& layer, int dot)
{
	const int codes = (this->_r(VDP2_REG_SFCODE) >> (layer.sfCodeB ? VDP2_SFCODE_B_SHIFT : 0)) & VDP2_SFCODE_MASK;
	return ((codes >> ((dot & VDP2_SFCODE_DOT_MASK) >> 1)) & 1) != 0;
}

// The MSB of a color's data in color RAM, which special color calculation mode 3 reads (p.245): bit 15 of the word
// in modes 0 and 1, bit 31 of the long in mode 2 (both in the first byte, color RAM being big-endian), with the
// index wrapped as colorFromCram() wraps it.
//ok, 28-11-2026
bool Vdp2::_cramMsb(int index, int mode)
{
	return cramMsb(this->bus->cram, index, mode);
}

// The same for whoever has the color RAM: the VDP1's palette sprites (#342).
bool Vdp2::cramMsb(const std::vector<uint8_t>& cram, int index, int mode)
{
	const int o = (mode == 2) ? ((index * 4) & 0xFFF) : ((index * 2) & 0xFFF);
	return (cram[o] & VDP2_CRAM_WORD_MSB) != 0;
}

// The frame from the images at each pixel (#97), on the current field's lines. At each pixel the top image is
// what shows, and it does its color calculation, if its entry says so, with its second image (12.1, pp.234-235):
// the line color screen where the top image's screen has its LNCLEN bit, which is inserted only in the designated
// second image section of the screen (p.231), otherwise the image under it as it is, not blended with what is
// under that one in turn. With EXCCEN, the second image is first Table 12.2's mix (p.238) with the third and
// fourth. The top image also gives the pixel its priority number, its shadow bit (SDCTL), the color offset added
// afterwards (CLOFEN's note, p.251, #27); and fbBeforeOffset gets it as it is. The sprite layer's dots are among
// the images since #117 (_spriteImages), so this one rule composes the sprite with the scroll screens.
//
// The gradation calculation (12.2, pp.238-239, #116): with CCCTL's BOKEN, BOKN's screen is shaded, its dot at x
// blended with its dots at x-1 and x-2, 1:1:2 in quarters of each channel, and "the added results of the area in
// which the designated screen becomes the top or second image is forced to be the second image": where that screen
// is the top image, the second image is its own shaded dot (Figure 12.4, p.239, screen C over the back screen); where
// it is the second, its shaded dot replaces it; elsewhere nothing changes. Only the normal TV modes and color RAM
// mode 0 take it (p.238).
//? What the chip does with BOKEN in hi-res, on the exclusive monitor or in color RAM mode 1 or 2 is not in the
//? manual: no gradation is done there, and EXCCEN stays ignored as BOKEN at 1 makes it (p.241).
//? "It is not possible to insert the line color screen" with it (p.239): where the shaded dot is the second image
//? it wins over the line color screen; elsewhere LNCLEN is still obeyed, which the manual does not settle.
//? Which dots the chip blends at the line's first two dots, and at a transparent dot of the screen to the left
//? ("correct calculation cannot be done by that boundary", p.239), is not in the manual: the nearest dot of the
//? screen on the right of the missing one is taken (at the line's dot 0, the dot itself three times).
//? The sprite (BOKN 000) is not shaded: since #117 it is one of these images, but the gradation of its dots is
//? not done yet (the gradation's dots are kept by _putPixelLayer for the scroll screens only).
//ok, 28-11-2026
void Vdp2::_resolveImages(const Vdp2Config& cfg)
{
	const int ccMode = cfg.ccMode;
	const ImageRules rules = this->_imageRules();
	const bool extended = rules.extended, gradation = rules.gradation, lnclCc = rules.lineColorCc, backShadow = rules.backShadow;
	const int cramMode = rules.cramMode;

	struct Image { std::array<int, 3> rgb; bool cc; bool rgbFormat; bool present; };
	// An image's screen color calculation enable bit and its format, as Table 12.2 reads them. The back screen has
	// no enable bit.
	//? Whether Table 12.2 counts the back screen as an RGB format image is not said; it is taken as one, its table
	//? holding 5-bit RGB data (Figure 7.5, p.176) as an RGB format screen's dots do.
	// A sprite shadow's dot is darkened for itself (p.259) wherever it shows, so as a second, third or fourth image
	// it is mixed in halved (#117).
	//? As the top image it is halved after its color calculation and offset (_spriteShadows), as the VDP1
	//? compositor did; under another image the manual does not say when: it is halved before the mix. Not measured.
	const auto imageOf = [&](const ComposeEntry& e) -> Image {
		if(e.layer == VDP2_COMPOSE_EMPTY) return { { 0, 0, 0 }, false, false, false };
		if(e.layer == VDP2_COMPOSE_BACK) return { { e.r, e.g, e.b }, false, true, true };
		const int half = (e.flags & VDP2_COMPOSE_SELF_SHADOW) ? 1 : 0;
		return { { e.r >> half, e.g >> half, e.b >> half }, (e.flags & VDP2_COMPOSE_CC_BIT) != 0, (e.flags & VDP2_COMPOSE_RGB) != 0, true };
	};
	// The ratio of an image as the second image (CCRTMD): a screen's where its color calculation window lets it,
	// opaque elsewhere, as _alpha held it before #97; a sprite dot's own (#117); the back screen's is CCRLB BKCCRT
	const auto ratioOf = [&](const ComposeEntry& e) -> int {
		if(e.layer == VDP2_COMPOSE_BACK || e.layer == VDP2_COMPOSE_EMPTY) return cfg.bs.alpha;
		return (e.flags & VDP2_COMPOSE_WINCC) ? e.ratio : VDP2_ALPHA_OPAQUE;
	};
	// Whether an image is the gradation's screen
	const auto isGradation = [&](const ComposeEntry& e) -> bool {
		return e.layer != VDP2_COMPOSE_BACK && e.layer != VDP2_COMPOSE_EMPTY && this->_layerOf(e).gradation;
	};
	// The shaded dot at pixel p, column i, where the gradation's screen has a dot (p.238): a missing dot to the left
	// is the nearest one on its right, as the //? above says
	const auto shadedAt = [&](size_t p, int i) -> std::array<int, 3> {
		const uint8_t* d0 = &this->_gradDots[p * VDP2_OFFSET_CHANNELS];
		const uint8_t* d1 = (i >= 1 && this->_gradOn[p - 1]) ? &this->_gradDots[(p - 1) * VDP2_OFFSET_CHANNELS] : d0;
		const uint8_t* d2 = (i >= 2 && this->_gradOn[p - 2]) ? &this->_gradDots[(p - 2) * VDP2_OFFSET_CHANNELS] : d1;
		std::array<int, 3> c;
		for(int k = 0; k < VDP2_OFFSET_CHANNELS; k++)
			c[k] = (d2[k] >> VDP2_EXTENDED_QUARTER_SHIFT) * VDP2_GRADATION_LEFT2 +
				(d1[k] >> VDP2_EXTENDED_QUARTER_SHIFT) * VDP2_GRADATION_LEFT1 +
				(d0[k] >> VDP2_EXTENDED_QUARTER_SHIFT) * VDP2_GRADATION_SELF;
		return c;
	};

	for(int j = this->_fieldStart; j < this->_drawEnd(); j += this->_fieldStep)
	{
		for(int i = 0; i < this->width; i++)
		{
			const size_t p = static_cast<size_t>(j) * this->width + i;
			const ComposeEntry* s = &this->_images[p * VDP2_COMPOSE_DEPTH];
			const ComposeEntry& top = s[0];
			uint8_t* out = &this->fb[p * VDP2_FB_BYTES_PER_PIXEL];
			uint8_t* raw = &this->fbBeforeOffset[p * VDP2_FB_BYTES_PER_PIXEL];
			int16_t* to = &this->_offsetTop[p * VDP2_OFFSET_CHANNELS];
			int r = top.r, g = top.g, b = top.b;
			raw[0] = top.r; raw[1] = top.g; raw[2] = top.b; raw[3] = VDP2_CHANNEL_MAX;

			if(top.layer == VDP2_COMPOSE_BACK || top.layer == VDP2_COMPOSE_EMPTY)
			{
				// The back screen is the top image: it has no color calculation of its own
				this->_alpha[p] = cfg.bs.alpha;
				this->priorities[p] = 0;
				this->shadowOk[p] = backShadow ? 1 : 0;
				to[0] = static_cast<int16_t>(cfg.bs.offset[0]); to[1] = static_cast<int16_t>(cfg.bs.offset[1]); to[2] = static_cast<int16_t>(cfg.bs.offset[2]);
			}
			else
			{
				// a scroll screen or the sprite layer (#117); the top image's ratio is its entry's, a sprite dot's own
				const LayerConfig& l = this->_layerOf(top);
				this->_alpha[p] = (top.flags & VDP2_COMPOSE_WINCC) ? top.ratio : VDP2_ALPHA_OPAQUE;
				this->priorities[p] = static_cast<uint8_t>((top.rank - 1) / VDP2_COMPOSE_RANK_STEP);
				this->shadowOk[p] = l.sdEnable ? 1 : 0;
				to[0] = static_cast<int16_t>(l.offsetColor[0]); to[1] = static_cast<int16_t>(l.offsetColor[1]); to[2] = static_cast<int16_t>(l.offsetColor[2]);

				// The gradation's screen as the top or the second image: its shaded dot is the second image (#116)
				const bool gradTop = gradation && isGradation(top);
				const ComposeEntry* gradImage = gradTop ? &top : ((gradation && isGradation(s[1])) ? &s[1] : nullptr);
				std::array<int, 3> shaded{};
				if(gradImage)
				{
					shaded = shadedAt(p, i);
					// A sprite over this pixel has the gradation's screen as its second image, shaded too
					if(gradTop) { raw[0] = static_cast<uint8_t>(shaded[0]); raw[1] = static_cast<uint8_t>(shaded[1]); raw[2] = static_cast<uint8_t>(shaded[2]); }
				}

				if((top.flags & VDP2_COMPOSE_CC) && gradImage)
				{
					// Under CCRTMD the ratio is the second image's screen's, the gradation's screen (p.241)
					Vdp2::colorCalc(ccMode, top.ratio, ratioOf(*gradImage), shaded, r, g, b);
				}
				else if(top.flags & VDP2_COMPOSE_CC)
				{
					// The second image, and under it the third and the fourth: with the line color screen inserted
					// the line color is the second image and the image under the top the third (Figure 12.3, p.237)
					const bool lnc = l.lncEnable;
					Image im[3];
					int secondRatio;
					if(lnc)
					{
						std::array<int, 3> lc;
						if(top.flags & VDP2_COMPOSE_LNC_PIXEL)
						{
							const uint8_t* lp = &this->_lncOfPixel[p * VDP2_OFFSET_CHANNELS];
							lc = { lp[0], lp[1], lp[2] };
						}
						else lc = cfg.lncl.lines.empty() ? cfg.lncl.color : cfg.lncl.lines[j];
						// "When inserting the line color screen, the color format of the second image becomes the
						// palette format" (the note under Table 12.2, p.238)
						im[0] = { lc, lnclCc, false, true };
						im[1] = imageOf(s[1]);
						im[2] = imageOf(s[2]);
						secondRatio = cfg.lncl.alpha;
					}
					else
					{
						im[0] = imageOf(s[1]);
						im[1] = imageOf(s[2]);
						im[2] = imageOf(s[3]);
						secondRatio = ratioOf(s[1]);
					}

					std::array<int, 3> second = im[0].rgb;
					if(extended)
					{
						// Table 12.2 (p.238): the weights of the second, third and fourth images, in quarters. The
						// enable bits are the second's and the third's screens' (LCCCEN for the line color screen),
						// the formats the third's and the fourth's.
						//? An image that is not there (only the top and the back screen under it) is read as a
						//? palette format one with its enable bit at 0: the table has no row for it.
						int w0 = 4, w1 = 0, w2 = 0;
						if(cramMode == 0)
						{
							if(im[0].cc && im[1].present)
							{
								w0 = 2; w1 = 2;
								//? Table 12.2's color RAM mode 0 row with the line color screen and the third image both
								//? enabled reads 2:1:0 in our copy (the fourth image left out, the weights summing to
								//? 3/4), where the same row of modes 1 and 2 reads 2:1:1; it is taken as written.
								if(lnc && im[1].cc) { w1 = 1; w2 = 0; }
							}
						}
						else if(im[0].cc && im[1].present && im[1].rgbFormat)
						{
							w0 = 2; w1 = 2;
							if(lnc && im[1].cc && im[2].present && im[2].rgbFormat) { w1 = 1; w2 = 1; }
						}
						if(w0 != 4)
						{
							for(int c = 0; c < 3; c++)
								second[c] = (im[0].rgb[c] >> VDP2_EXTENDED_QUARTER_SHIFT) * w0 +
									(im[1].rgb[c] >> VDP2_EXTENDED_QUARTER_SHIFT) * w1 +
									(im[2].rgb[c] >> VDP2_EXTENDED_QUARTER_SHIFT) * w2;
						}
					}
					Vdp2::colorCalc(ccMode, top.ratio, secondRatio, second, r, g, b);
				}
			}
			out[0] = static_cast<uint8_t>(r); out[1] = static_cast<uint8_t>(g); out[2] = static_cast<uint8_t>(b); out[3] = VDP2_CHANNEL_MAX;
		}
	}
}

// The registers that say how the images become a color (_resolveImages; its comments name each rule).
Vdp2::ImageRules Vdp2::_imageRules()
{
	ImageRules rules;
	const uint16_t ccctl = this->_r(VDP2_REG_CCCTL);
	const int hreso = this->_r(0x00) & VDP2_TVMD_HRESO_MASK;
	// BOKEN set to 1 causes this bit to be disregarded; applies only in normal modes (p.241)
	rules.extended = (ccctl & VDP2_CCCTL_EXCCEN) && !(ccctl & VDP2_CCCTL_BOKEN) && hreso <= VDP2_TVMD_HRESO_NORMAL_LAST;
	rules.cramMode = (this->_r(VDP2_REG_RAMCTL) >> VDP2_RAMCTL_CRMD_SHIFT) & VDP2_RAMCTL_CRMD_MASK;
	// The gradation calculation, in the normal modes with color RAM mode 0 only (p.238)
	rules.gradation = (ccctl & VDP2_CCCTL_BOKEN) && hreso <= VDP2_TVMD_HRESO_NORMAL_LAST && rules.cramMode == 0;
	rules.lineColorCc = (ccctl & VDP2_CCCTL_LCCCEN) != 0;
	rules.backShadow = (this->_r(0xE2) & 0x20) != 0;   // SDCTL BKSDEN, bit 5 (p.259)
	return rules;
}

// The color calculation mode CCCTL picks (p.240): CCMD adds, and with it the ratio mode does not count (the add
// takes no ratio); otherwise CCRTMD takes the second image's ratio, and with both at 0 the top image's.
//ok, 23-11-2026
int Vdp2::ccModeOf(uint16_t ccctl)
{
	if(ccctl & VDP2_CCCTL_CCMD) return VDP2_CC_ADD;
	return (ccctl & VDP2_CCCTL_CCRTMD) ? VDP2_CC_RATIO_SECOND : VDP2_CC_RATIO_TOP;
}

// The color calculation of a top image (r, g, b) with its second image, ST-058-R2 chapter 12 (pp.234-235), in
// one place for the scroll screens (_putPixelLayer) and the sprite that is the top image (Vdp1::_composeOutput,
// #49). VDP2_CC_ADD adds the two and saturates each channel at FFH. Otherwise the ratio is the top image's
// (alphaTop) or, with CCRTMD, the second image's screen's (alphaSecond: a scroll screen's, the sprite's, the
// line color's or the back screen's), both as the top image's share in 32nds of _alphaOfRatio, and
// VDP2_ALPHA_OPAQUE leaves the top image as it is.
// The blend is the ratio table's (pp.243-244), top * (31 - n) / 32 + second * (n + 1) / 32: on the console
// (cc_ratio, #50, 04-12-2026) every mid-tone patch, scroll screens and sprites, matched the table's strip and
// not the one of titan.c's 8-bit alpha (alpha6 << 2) + 3, which made ratio 0 opaque and sat one step above.
//? The rounding is not known: a photo can't tell a level of 255 apart. Here the sum is truncated once; a
//? lossless capture of cc_ratio would settle it.
//ok, 04-12-2026
void Vdp2::colorCalc(int ccMode, int alphaTop, int alphaSecond, const std::array<int, 3>& second, int& r, int& g, int& b)
{
	if(ccMode == VDP2_CC_ADD)
	{
		r = std::min(r + second[0], VDP2_CC_CHANNEL_MAX);
		g = std::min(g + second[1], VDP2_CC_CHANNEL_MAX);
		b = std::min(b + second[2], VDP2_CC_CHANNEL_MAX);
		return;
	}
	const int share = (ccMode == VDP2_CC_RATIO_SECOND) ? alphaSecond : alphaTop;
	if(share >= VDP2_ALPHA_OPAQUE) return;
	const int rs = VDP2_ALPHA_OPAQUE - share;
	r = (r * share + second[0] * rs) >> VDP2_CC_RATIO_SHIFT;
	g = (g * share + second[1] * rs) >> VDP2_CC_RATIO_SHIFT;
	b = (b * share + second[2] * rs) >> VDP2_CC_RATIO_SHIFT;
}

// Adds to the finished image the color offset of the top image at each pixel, after every layer's color
// calculation (#27, the comment over _putPixelLayer): signed add per channel and saturation to 0-255
// (COLOR_ADD from vidsoft.c, as the per-layer add did). Only the current field's lines: the other field's
// are the previous frame's, which already have theirs. The top image before its color calculation and this
// offset is already in fbBeforeOffset (_resolveImages, #39, #97).
//ok, 28-11-2026
void Vdp2::_applyColorOffset()
{
	for(int j = this->_fieldStart; j < this->_drawEnd(); j += this->_fieldStep)
	{
		const size_t p0 = static_cast<size_t>(j) * this->width;
		for(int i = 0; i < this->width; i++)
		{
			const size_t p = p0 + i;
			const int16_t* off = &this->_offsetTop[p * VDP2_OFFSET_CHANNELS];
			if(off[0] == 0 && off[1] == 0 && off[2] == 0) continue;
			uint8_t* c = &this->fb[p * VDP2_FB_BYTES_PER_PIXEL];
			for(int k = 0; k < VDP2_OFFSET_CHANNELS; k++)
			{
				const int v = c[k] + off[k];
				c[k] = static_cast<uint8_t>(v < 0 ? 0 : (v > VDP2_CHANNEL_MAX ? VDP2_CHANNEL_MAX : v));
			}
		}
	}
}

// ---------------------------------------------------------------------------
// WINDOWS (window clipping). Port of vidshared.h (ReadWindowCoordinates /
// ReadWindowData / ReadLineWindowData / ReadLineWindowClip) and of vidsoft.c
// (TestWindow / TestSpriteWindow / WindowLogic / TestBothWindow).
//
// Bits of a WCTLx byte (one per layer):
//   0x01 W0 inside(1)/outside(0)   0x02 W0 enabled
//   0x04 W1 inside/outside         0x08 W1 enabled
//   0x10 sprite window inside/outside   0x20 sprite window enabled
//   0x80 logic AND(1) / OR(0)
// ---------------------------------------------------------------------------

// Coordinates of W0 (num=0, WPSX0/WPSY0/WPEX0/WPEY0) or W1 (num=1).
// The horizontal scaling depends on the screen mode (TVMD HRESO).
// ==== chunk vdp2_01 ====
//
// The chip's edge case (#27): when normal windows are used in interlaced high resolution video mode
// and the vertical end coordinate window position registers (WPEY0: 1800C6H, WPEY1: 1800CEH) are set
// between 1FCH and 1FFH, THE WINDOW BECOMES INVALID (the VDP2 restrictions, restriction 5, on the window
// position register of ST-058-R2 p.181). It is not a rule for the programmer only: it says what the chip
// does with those values, so it is behavior, and _prepareWindows() applies it.
// What each word covers, and why:
//   - "Normal windows" are W0 and W1, rectangular or with a line window table: the table holds only
//     horizontal coordinates (Figure 8.4, p.185) and the vertical end is still WPEYx, so both count.
//   - "High resolution" is HRESO 010B and 011B (Hi-Res graphic A and B, 640 and 704 dots, p.16), the case 1
//     of the switch below; the exclusive monitor's hi-res (110B, 111B) has no interlace (Table 8.2, p.183,
//     gives it only V8 to V0).
//   - "Interlaced" is either interlace mode, single-density (LSMD 10B) or double-density (11B): the text
//     does not name one, so both, as it is written.
//   - "Invalid" is read as the window not taking part, as if its enable bit (W0E, W1E) were 0: the manual
//     uses "invalid" for what has no effect (Table 8.2's "Invalid" bit), and so every combination in
//     _testBothWindows() sees the same thing.
//? Not measured on a console: whether single-density interlace is included, and whether the window is
//? ignored (what is done here) or keeps some other area. Only the case named changes: a window outside
//? it is read as always.
//ok, 22-11-2026
bool Vdp2::_windowEndInvalid(int num)
{
	const int tvmd = this->_r(0x00);
	const bool hiRes = ((tvmd >> VDP2_TVMD_HIRES_SHIFT) & VDP2_TVMD_HIRES_MASK) == VDP2_TVMD_HIRES;
	const bool interlaced = (tvmd & VDP2_TVMD_LSMD1) != 0;
	const int yend = this->_r(num == 0 ? VDP2_REG_WPEY0 : VDP2_REG_WPEY1) & VDP2_WINDOW_Y_MASK;
	return hiRes && interlaced && yend >= VDP2_WPEY_INVALID_FROM;
}

Vdp2::WindowClip Vdp2::_readCoordWindow(int num)
{
	WindowClip c;
	if(num == 0)
	{
		c.xstart = this->_r(0xC0); c.ystart = this->_r(0xC2) & 0x1FF;
		c.xend   = this->_r(0xC4); c.yend   = this->_r(0xC6) & 0x1FF;
	}
	else
	{
		c.xstart = this->_r(0xC8); c.ystart = this->_r(0xCA) & 0x1FF;
		c.xend   = this->_r(0xCC); c.yend   = this->_r(0xCE) & 0x1FF;
	}
	switch((this->_r(0x00) >> 1) & 0x3)
	{
		case 0:                                 // normal
			c.xstart = (c.xstart >> 1) & 0x1FF; c.xend = (c.xend >> 1) & 0x1FF;
			break;
		case 1:                                 // hi-res
			c.xstart &= 0x3FF; c.xend &= 0x3FF;
			break;
		case 2:                                 // exclusive normal
			c.xstart &= 0x1FF; c.xend &= 0x1FF;
			break;
		case 3:                                 // exclusive hi-res
			c.xstart = (c.xstart & 0x3FF) >> 1; c.xend = (c.xend & 0x3FF) >> 1;
			break;
	}
	// In double-density interlace of the normal and hi-res modes the lowest bit of the vertical coordinates is
	// invalid and bits 8-1 (V7-V0) give the V counter's value in the field (ST-058-R2 p.183, Table 8.2; the
	// exclusive monitor keeps V8-V0). The frame here has 448 lines, field j & 1 on line j, its line j >> 1:
	// so the coordinates and the y they are tested against are both shifted right by one (_testWindow), and an
	// odd value is the even one below it.
	//? The table says "in various fields" and gives one V7-V0 for both: read as the same field line in the
	//? even and the odd field (frame lines 2L and 2L + 1). Not measured on a console (cheviman/saturn-link#1-cheviman/saturn-link#3), nor whether
	//? the odd field's V counter starts one line apart.
	//ok, 23-11-2026
	const int tvmd = this->_r(0x00);
	const bool doubleDensity = ((tvmd >> VDP2_TVMD_LSMD_SHIFT) & VDP2_TVMD_LSMD_MASK) == VDP2_TVMD_LSMD_DOUBLE_DENSITY;
	if(doubleDensity && !(tvmd & VDP2_TVMD_HRESO_EXCLUSIVE))
	{
		c.yShift = VDP2_WINDOW_Y_DOUBLE_DENSITY_SHIFT;
		c.ystart >>= c.yShift; c.yend >>= c.yShift;
	}
	return c;
}

	// Prepares a layer's window state from its WCTLx byte:
	// W0/W1 coordinates and addresses of the per-line window tables.
Vdp2::WindowState Vdp2::_prepareWindows(int wctl)
{
	wctl = wctl & 0xFF;   // the JS: (wctl || 0) & 0xFF
	// A normal window the chip invalidates (WPEYx in 1FCH-1FFH in interlaced hi-res) takes no part (#27).
	if((wctl & 0x2) && this->_windowEndInvalid(0)) wctl &= ~0x2;
	if((wctl & 0x8) && this->_windowEndInvalid(1)) wctl &= ~0x8;
	WindowState v;
	v.wctl = wctl;
	v.clips[0] = { 0, 0, 0, 0 };
	v.clips[1] = { 0, 0, 0, 0 };
	v.lineFlags = 0; v.lineAddr0 = 0; v.lineAddr1 = 0;
	if(wctl & 0x2) v.clips[0] = this->_readCoordWindow(0);
	if(wctl & 0x8) v.clips[1] = this->_readCoordWindow(1);

	// Per-line window table: only if bit 31 of LWTA0/LWTA1 is set.
	const uint32_t lwta0 = this->_rl(0xD8), lwta1 = this->_rl(0xDC);
	if((wctl & 0x2) && (lwta0 & 0x80000000) != 0)
	{
		v.lineFlags |= 0x1;
		v.lineAddr0 = (lwta0 & 0x7FFFE) << 1;
	}
	if((wctl & 0x8) && (lwta1 & 0x80000000) != 0)
	{
		v.lineFlags |= 0x2;
		v.lineAddr1 = (lwta1 & 0x7FFFE) << 1;
	}
	return v;
}

	// Reads from VRAM the xstart/xend of one line of the window table.
void Vdp2::_readClipLine(WindowClip& clip, uint32_t addr)
{
	int xs = this->_vw(addr);
	int xe = this->_vw(addr + 2);

	// 3D Baseball and Panzer Dragoon Saga set xend=0xFFFF to invalidate the
	// window on those lines (case documented in Yabause).
	if(xe == 0xFFFF) { clip.xstart = 0; clip.xend = 0; return; }

	xs &= 0x3FF; xe &= 0x3FF;
	switch((this->_r(0x00) >> 1) & 0x3)
	{
		case 0: clip.xstart = (xs >> 1) & 0x1FF; clip.xend = (xe >> 1) & 0x1FF; break;
		case 1: clip.xstart = xs & 0x3FF;        clip.xend = xe & 0x3FF;        break;
		case 2: clip.xstart = xs & 0x1FF;        clip.xend = xe & 0x1FF;        break;
		case 3: clip.xstart = (xs & 0x3FF) >> 1; clip.xend = (xe & 0x3FF) >> 1; break;
	}
}

	// Adjusts the clips of 'v' with the per-line window table for line 'j'.
	// Each line takes 4 bytes (xstart, xend) per window.
void Vdp2::_clipOfLine(WindowState& v, int j)
{
	if(v.lineFlags & 0x1) this->_readClipLine(v.clips[0], v.lineAddr0 + j * 4);
	if(v.lineFlags & 0x2) this->_readClipLine(v.clips[1], v.lineAddr1 + j * 4);
}

	// TestWindow: 0 = pixel clipped, 1 = active and does not clip, 3 = disabled.
int Vdp2::_testWindow(int wctl, int maskEnable, int maskInOut, const WindowClip& clip, int x, int y)
{
	if(wctl & maskEnable)
	{
		// The frame's line and line count in the coordinates' units: the field's in double-density (#40).
		y >>= clip.yShift;
		const int lines = this->height >> clip.yShift;
		if(wctl & maskInOut)
		{
			// Draw inside the window.
			if(x < clip.xstart || x > clip.xend || y < clip.ystart || y > clip.yend)
				return 0;
		}
		else
		{
			// Draw outside the window.
			if(x >= clip.xstart && x <= clip.xend && y >= clip.ystart && y <= clip.yend)
				return 0;
			// On hardware the window overflows vertically (Yabause note).
			if(clip.yend > lines && x >= clip.xstart && x <= clip.xend)
				return 0;
		}
		return 1;
	}
	return 3;
}

// Whether SPCTL gives a sprite window: SPWINEN on, all palette data, a type from 2 to 7 (_testWindowSprite).
bool Vdp2::_spriteWindowObtained()
{
	const int spctl = this->_r(VDP2_REG_SPCTL);
	const int type = spctl & VDP2_SPCTL_TYPE_MASK;
	return (spctl & VDP2_SPCTL_SPWINEN) && !(spctl & VDP2_SPCTL_SPCLMD)
		&& type >= VDP2_SPWIN_TYPE_FIRST && type <= VDP2_SPWIN_TYPE_LAST;
}

	// Sprite window (#27): the window is derived from the most significant bit of the pixel data, taken
	// only when the sprite's frame buffer words are all palette format data and its type is 2 through 7;
	// where that bit is set the pixel counts as inside, and the rest of the area counts as outside (ST-058-R2 p.187,
	// Figure 8.5). The VDP1 publishes, per screen pixel, the MSB of the display bank's word the VDP2 reads
	// there (bus.vdp2SpriteWin, Vdp1::publishSpriteWindow); the conditions on it are SPCTL's, which is a VDP2
	// register, so they are read here: SPWINEN on (the note on WCTLA-D, p.194: when using the sprite window,
	// set SPWINEN to 1), SPCLMD at 0 (all palette format) and the type in 2-7.
	//? Without those conditions, or with no mask published (a bus without a VDP1, the tests), no pixel is
	//? inside: the window is all outside. The manual says when the window is obtained, not what an
	//? enabled sprite window is when it is not; not measured on a console.
int Vdp2::_testWindowSprite(int wctl, int x, int y)
{
	if(!(wctl & 0x20)) return 3;
	const bool obtained = this->_spriteWindowObtained();
	const std::vector<uint8_t>& m = this->bus->vdp2SpriteWin;
	const size_t k = static_cast<size_t>(y) * this->width + x;
	const int mask = (obtained && m.size() > k) ? m[k] : 0;
	if(wctl & 0x10)
	{
		if(mask == 0) return 0;                // inside the window
	}
	else if(mask)
	{
		return 0;                               // outside the window
	}
	return 1;
}

	// The sprite layer's transparent process window (#41): SPW0E/SPW0A, SPW1E/SPW1A, SPSWE/SPSWA and SPLOG
	// in WCTLC's upper byte (ST-058-R2 p.193) show or hide the sprite as each scroll screen's byte does its
	// screen. The answer is left per pixel in spriteShown (_spriteImages and _spriteShadows read it, #117), from
	// the same _prepareWindows/_testBothWindows the scroll screens use:
	// the window is evaluated in one place. Only the current field's lines, as the other per-pixel buffers.
	//ok, 23-11-2026
void Vdp2::_windowSpriteLayer()
{
	WindowState win = this->_prepareWindows(this->_r(VDP2_REG_WCTLC) >> VDP2_WCTL_SPRITE_SHIFT);
	if(this->_noWindows(win))
	{
		this->_fillField(this->spriteShown, this->_testBothWindows(win, 0, 0) ? 1 : 0);
		return;
	}
	for(int j = this->_fieldStart; j < this->_drawEnd(); j += this->_fieldStep)
	{
		if(win.lineFlags) this->_clipOfLine(win, j);
		uint8_t* row = this->spriteShown.data() + static_cast<size_t>(j) * this->width;
		for(int i = 0; i < this->width; i++)
			row[i] = this->_testBothWindows(win, i, j) ? 1 : 0;
	}
}

	// The line color screen under the sprite layer (#49). It is placed only within the second
	// image section of a screen chosen for insertion, and sprites can only be designated in their
	// entirety (LNCLEN's note, ST-058-R2 p.231): with SPLCEN set, a sprite that is the top image takes the line
	// color of its line as its second image, and under CCRTMD its ratio (CCRLB LCCCRT, p.235), as a scroll screen
	// bit does in _putPixelLayer. Since #117 _resolveImages inserts it for the sprite as for any screen
	// (_spriteLayer.lncEnable); the line's color and ratio are still left per line in spriteLineColor, the
	// record line_tables.cpp checks; only the current field's lines.
	//ok, 23-11-2026
void Vdp2::_lineColorSpriteLayer()
{
	const bool on = this->_lnc && (this->_r(0xE8) & VDP2_LNCLEN_SPLCEN);
	for(int j = this->_fieldStart; j < this->_drawEnd(); j += this->_fieldStep)
	{
		uint8_t* e = this->spriteLineColor.data() + static_cast<size_t>(j) * VDP2_SPRITE_LNC_BYTES;
		const LineScreen* lsp = on ? &this->_lnc->lncl : nullptr;
		e[VDP2_SPRITE_LNC_ON] = lsp ? 1 : 0;
		if(!lsp) continue;
		const LineScreen& ls = *lsp;
		const std::array<int, 3>& c = ls.lines.empty() ? ls.color : ls.lines[j];
		e[0] = static_cast<uint8_t>(c[0]);
		e[1] = static_cast<uint8_t>(c[1]);
		e[2] = static_cast<uint8_t>(c[2]);
		e[VDP2_SPRITE_LNC_RATIO] = ls.alpha;
	}
}

	// WindowLogic: combines the result of two windows according to the logic bit.
int Vdp2::_logicWindow(int wctl, int w0, int w1)
{
	// AND: it only clips if both windows clip. OR: it clips with just one.
	if((wctl & 0x80) == 0x80) return (w0 || w1) ? 1 : 0;
	return (w0 && w1) ? 1 : 0;
}

	// Tells whether a WCTLx byte enables no window at all. In that case the
	// result of _testBothWindows is constant and can be hoisted out of the pixel
	// loop (0 with AND logic, 1 with OR logic).
bool Vdp2::_noWindows(const WindowState& v)
{
	return (v.wctl & 0x2A) == 0;
}

	// TestBothWindow: combines W0, W1 and the sprite window. 0 = pixel clipped.
int Vdp2::_testBothWindows(const WindowState& v, int x, int y)
{
	const int wctl = v.wctl;
	const int w0 = this->_testWindow(wctl, 0x2, 0x1, v.clips[0], x, y);
	const int w1 = this->_testWindow(wctl, 0x8, 0x4, v.clips[1], x, y);
	const int spr = this->_testWindowSprite(wctl, x, y);

	// No window enabled.
	if((wctl & 0x2A) == 0)
		return ((wctl & 0x80) == 0x80) ? 0 : 1;

	if((w1 & 2) && (spr & 2)) return w0 & 1;    // W0 only
	if((w0 & 2) && (spr & 2)) return w1 & 1;    // W1 only
	if(spr & 2) return this->_logicWindow(wctl, w0, w1);   // W0 and W1
	if((w1 & 2) && (w0 & 2)) return spr & 1;    // sprite window only
	if((wctl & 0x2A) == 0x22) return this->_logicWindow(wctl, w0, spr);
	if((wctl & 0x2A) == 0x28) return this->_logicWindow(wctl, w1, spr);
	if((wctl & 0x2A) == 0x2A)
	{
		if((wctl & 0x80) == 0x80) return (w0 || w1 || spr) ? 1 : 0;
		return (w0 && w1 && spr) ? 1 : 0;
	}
	return 1;
}

	// ---------------------------------------------------------------------------
	// Screen resolution: it is set by TVMD (180000H) and until today it was HARDCODED
	// at 320x224. HRESO (bits 2-0) gives the
	// width and VRESO (bits 5-4) the height. MEASURED: SF Alpha sets TVMD=0x8011 -> HRESO=1
	// -> 352 px, and we gave it 320: it lost 32 columns on the right.
	// Returns true if the geometry changed (useful for the tests).
	// CONSOLE side of the resolution: TVMD sets it and it has to be known BEFORE the
	// VDP1 plots, because the VDP1 follows the VDP2 (otherwise index.html composes with a different
	// stride and the sprites come out diagonal). runFrame() calls it once per
	// Saturn frame. It also runs inside render(), but render() lives on the
	// canvas path: hanging only from there, a frame without painting left the VDP1
	// rasterizing with the previous frame's resolution. Games change
	// resolution live (SF Alpha goes from 320x224 on the license screen to 352x240 in the
	// intro), so the moment of the change is exactly the worst one to have it stale.
	//!wip, 16-07-2026
	bool Vdp2::configureResolution() { return this->_configureResolution(); }

	//ok, 16-07-2026
	bool Vdp2::_configureResolution()
	{
		// The geometry comes from the BUS (bus.tvGeometry), which is the only source: the VDP1 uses
		// exactly the same one to put its framebuffer over this image. See the
		// comment on Bus.tvGeometry about why it CANNOT be duplicated.
		const auto g = this->bus->tvGeometry();
		if(g) { return this->_resize(g.width, g.height < 0 ? this->height : g.height); }

		// Fallback path for a bus without tvGeometry (the test mocks).
		const int tvmd = this->_r(0x00);
		int width = VDP2_HRESO_WIDTH[tvmd & 0x7];

		// HI-RES (640/704, HRESO=010/011/110/111): rasterized at the REAL width since
		// 25-07-2026. Until then it was rasterized at half (320/352) as a debt
		// bounded on purpose, because asking _composeOutput() in vdp1.js for 640 columns
		// without scaling the read made it read PAST the end of the bank's 512 row and
		// the sprites came out shifted diagonally. That is already solved over there: the read
		// step is computed against the bank size (the HW doubles the pixel when the
		// screen asks for more than the bank has).
		// Sebas reported it on 25-07 in Sega Touring Car and Daytona CCE, which ask for
		// 704x448 and got 352x224 — a QUARTER of the image, stretched. Measured with
		// diag/resolution.mjs: Touring spends 2255 of 3000 frames in that mode.
		//? Point 2 of the old debt is still pending: the hi-res VDP2 has its own
		//? paths on the HW (Yabause: Rbg0PutHiresPixel, and the vertical scroll "seems to be
		//? ignored in hi res", vidsoft.c:958). It is rasterized with the normal path at the real
		//? width, which is much closer than giving a quarter of the screen.
		// The rotation screen's own dot count, half the width here, is _renderRBG's (#199).

		int height = VDP2_VRESO_HEIGHT[(tvmd >> 4) & 0x3];
		// LSMD (bits 7-6) = interlace mode. In DOUBLE-DENSITY (11B) the frame has
		// TWICE the lines: 224 -> 448. It is the mode of AM2's
		// racing games (Touring Car and Daytona CCE ask for 704x448) and without this the height
		// came out halved.
		// The 448 lines are rasterized as a progressive frame: it is not really interlaced
		// (even/odd fields are not alternated), which is fidelity still missing, but the
		// GEOMETRY ends up right and that is what was breaking the image.
		const int lsmd = (tvmd >> 6) & 0x3;
		if(lsmd == 3 && height > 0) height *= 2;

		// VRESO=11B is "Not Allowed": what the HW does there is not documented, so the previous height
		// is kept instead of inventing one (Yabause does the same: "default: break").
		return this->_resize(width, height < 0 ? this->height : height);
	}

	// Changes the output geometry. The buffers are reallocated ONLY if something changed: they are
	// ~280 KB and this runs on every frame.
	bool Vdp2::_resize(int width, int height)
	{
		if(width == this->width && height == this->height) return false;
		this->width = width;
		this->height = height;
		this->fb.resize(width * height * 4);
		this->_alpha.resize(width * height);
		this->priorities.resize(width * height);
		this->shadowOk.resize(width * height);
		this->_offsetTop.resize(static_cast<size_t>(width) * height * VDP2_OFFSET_CHANNELS);
		this->fbBeforeOffset.resize(static_cast<size_t>(width) * height * VDP2_FB_BYTES_PER_PIXEL);
	this->_images.assign(static_cast<size_t>(width) * height * VDP2_COMPOSE_DEPTH, ComposeEntry());
	this->_lncOfPixel.resize(static_cast<size_t>(width) * height * VDP2_OFFSET_CHANNELS);
	this->_gradDots.resize(static_cast<size_t>(width) * height * VDP2_OFFSET_CHANNELS);
	this->_gradOn.resize(static_cast<size_t>(width) * height);
		this->spriteShown.resize(static_cast<size_t>(width) * height);
		this->spriteLineColor.resize(static_cast<size_t>(height) * VDP2_SPRITE_LNC_BYTES);
		this->_fb32.clear();   // the 32-bit view was hanging off the old buffer
		return true;
	}

	// Debug: shows ONLY 'name' (nbg0..nbg3, rbg0, rbg1) and ignores the priority
	// filter, so the layer shows up even if the game gave it priority 0. It is the
	// bisection by layers to find out which one is the "sky": you isolate each one and see which one
	// paints it (or, if none does, the problem is that the game does not enable it).
	// showAll() reverts. Meant for the console (vdp2.onlyLayer("nbg1")) and the harness.
// ==== chunk vdp2_02 ====
void Vdp2::onlyLayer(const std::string& name)
{
	this->layersOff = { "nbg0", "nbg1", "nbg2", "nbg3", "rbg0", "rbg1", "sprite" };
	this->layersOff.erase(name);
	this->ignorePriority = true;
}

void Vdp2::showAll()
{
	this->layersOff.clear();
	this->ignorePriority = false;
}

// ---------------------------------------------------------------------------
// RENDER: composes the back screen and all the layers according to their priority.
// cfg = { backdrop:[r,g,b], backdropLines:[[r,g,b],...]|null, ccMode:0-2,
//         alphaBack:0-63, lineColor:{color,lines,alpha}|null,
//         layers:[ {type, priority, order, ...}, ... ] }.
// Public signature: fills this.fb (do not change). The new fields are optional: without
// them (render({}) or an old cfg) the result is identical to before.
// ---------------------------------------------------------------------------
void Vdp2::render(Vdp2Config* cfg)
{
	// The geometry is reread HERE, before rasterizing: this.fb can change
	// size and all the loops below go against this.width/this.height.
	// index.html already reads vdp2.width/vdp2.height AFTER render() and rebuilds its
	// ImageData only when they change (see imageDataTv()), so it follows the change.
	this->_configureResolution();
	if(!cfg) cfg = new Vdp2Config();
	// A cfg read before TVMD changed the height has its per-line tables for the other height (#51).
	this->_fitLineTables(cfg);
	const std::array<int, 3> bd = cfg->bs.color;

	// --- DOUBLE-DENSITY: ONE FIELD PER FRAME (what the hardware does) ---
	//
	// With LSMD=3 (TVMD bits 7-6) the screen has 448 lines, but the Saturn does NOT
	// show them all on every frame: it shows one FIELD -the even or the odd lines- every
	// 1/60 s, and the CRT weaves the two. Rasterizing all 448 on every frame was doing
	// TWICE the work of the console, and it is what put Sega Touring Car and
	// Daytona CCE at 31 ms of video against the 16.68 budget (measured with
	// diag/bench-video.mjs; the ceiling of this optimization was measured before writing it
	// and gave exactly 2x: 30.89 -> 15.16 ms).
	//
	// The weaving comes for free: this.fb, priorities, shadowOk and _alpha PERSIST between
	// frames, so by writing only the current field's lines the other field's lines
	// stay as the previous frame's. Same as the CRT.
	//
	// Outside double-density -the other 7 games of the bench- start=0 and step=1, i.e.
	// exactly the usual walk: their output stays bit-identical.
	// THE FIELD CAN BE FORCED FROM OUTSIDE (fieldForced >= 0) and then it is NOT toggled.
	// It is needed when the render is split among several threads: each one has its own
	// instance, and if each toggled its _field on its own, a single frame
	// missed by one of them would be enough for them to rasterize OPPOSITE fields and the frame would come out
	// mixed. The one that knows how many frames went by is the main thread, so the field
	// is decided by it and travels in the message.
	// With -1 (the default) it toggles on its own, exactly as always.
	this->_chooseLines();

	// The back screen is the lowest image at every pixel of the field's lines (#97): one color, or one per line
	// (BKTAU bit 15, p.176). The other field's lines keep the previous frame's, as the CRT does.
	for(int j = this->_fieldStart; j < this->_drawEnd(); j += this->_fieldStep)
	{
		const std::array<int, 3>& c = cfg->bs.lines.empty() ? bd : cfg->bs.lines[j];
		ComposeEntry back;
		back.r = static_cast<uint8_t>(c[0]); back.g = static_cast<uint8_t>(c[1]); back.b = static_cast<uint8_t>(c[2]);
		back.layer = VDP2_COMPOSE_BACK;
		ComposeEntry* s = &this->_images[static_cast<size_t>(j) * this->width * VDP2_COMPOSE_DEPTH];
		for(int i = 0; i < this->width; i++, s += VDP2_COMPOSE_DEPTH)
		{
			s[0] = back;
			for(int k = 1; k < VDP2_COMPOSE_DEPTH; k++) s[k] = ComposeEntry();
		}
		// the gradation's screen has no dot on the line until it is drawn (#116)
		std::fill_n(this->_gradOn.begin() + static_cast<std::ptrdiff_t>(j) * this->width, this->width, uint8_t(0));
	}
	// Line screen: color per line (or a single one) + its ratio, the second image of the top image whose screen has
	// its bit in LNCLEN (_resolveImages).
	this->_lnc = cfg;

	// The sprite layer's window (#41).
	this->_windowSpriteLayer();
	// #86: with the display off no picture goes out, the sprite layer's included: a 0 in spriteShown is a sprite
	// the VDP2 does not show, so the frame stays the blanking's colour.
	if(cfg->displayOff) this->_fillField(this->spriteShown, 0);
	// The line color under the sprite layer, per line (#49).
	this->_lineColorSpriteLayer();
	// #117: the sprite layer as one of the screens: its color calculation enable (SPCCEN, CCCTL bit 6, p.240), the
	// line color screen inserted under it (SPLCEN, p.231) and its color offset (SPCOEN/SPCOSL, pp.251-252); its
	// priority numbers and ratios are per dot (spriteDots)
	this->_spriteLayer = this->_configSpriteLayer();


	// The screens, each pixel put among the images at its place by its priority number and, at equal numbers, by
	// 'order', Table 11.1's fixed order (p.224): from front to back sprite -> RBG0 -> NBG0 -> NBG1 -> NBG2 -> NBG3,
	// hence RBG0=4, NBG0=3, NBG1=2, NBG2=1, NBG3=0, and the sprite 5 (VDP2_ORDER_SPRITE), whose dots join the images
	// in _spriteImages with their own priority numbers (#117). The other three configurations of that order do not
	// reorder anything: they replace who occupies each rank (RBG1 replaces NBG0, EXBG replaces NBG1).
	// 17-07-2026: NBG0 and RBG0 were swapped. 'order' is a transcription of the TITAN_* constants of Yabause
	// (titan.h: SPRITE=5, RBG0=4, NBG0=3, NBG1=2, NBG2=1, NBG3=0), which this time match the hardware.
	// A screen whose priority register is 0 is not displayed (p.224), unless the special priority function can give
	// its pixels an LSB of 1 (p.227, #97): _putPixelLayer() leaves out each pixel whose number is 0.
	// The screens are still drawn sorted, so most pixels go on top of what is there; the order no longer decides it.
	std::vector<LayerConfig> layers = this->_shownLayers(*cfg);
	this->_layerTab.clear();
	for(size_t k = 0; k < layers.size(); k++)
	{
		layers[k].id = static_cast<uint8_t>(k);
		this->_layerTab.push_back(&layers[k]);
	}

	for(const auto& layer : layers)
	{
		if(layer.type == "rbg")
			this->_renderRBG(layer);
		else
			this->_renderNBG(layer);
	}
	// The sprite layer's dots among the screens' images (#117)
	// The sprite layer off (layersOff, the debugging layers' switch, #92): none of its dots, shadows included.
	const bool spritesOff = this->layersOff.count("sprite") != 0;
	if(!spritesOff) this->_spriteImages();
	// The frame from the images: the top image's color calculation with the images under it (#97)
	this->_resolveImages(*cfg);
	this->_layerTab.clear();
	// After every layer's color calculation, the top image's color offset (#27).
	this->_applyColorOffset();
	// The sprite layer's shadows over the finished frame (#115, #117)
	if(!spritesOff) this->_spriteShadows();
#if defined(VDP2_RENDER_SEEN)
	vdp2RenderSeen(*this, *cfg);
#endif
}

// The lines this render() draws, _fieldStart on by _fieldStep: the field's in double-density interlace, this thread's
// band of them, from lineFirst (render()'s comments say why each).
void Vdp2::_chooseLines()
{
	const bool interlaced = ((this->_r(0x00) >> 6) & 0x3) == 3;
	int fieldStart;
	if(interlaced) {
		if(this->fieldForced >= 0) {
			fieldStart = this->fieldForced;
		} else {
			this->_field ^= 1;
			fieldStart = this->_field;
		}
	} else {
		fieldStart = 0;
	}
	const int fieldStep = interlaced ? 2 : 1;

	// --- BAND: THE SAME MECHANISM, TO SPLIT THE RENDER AMONG SEVERAL THREADS ---
	//
	// The walk above already knows how to rasterize a SUBSET of lines (it is what
	// interlacing does). Splitting the render among N threads is exactly the same thing with another
	// step: thread k does lines k, k+N, k+2N... It COMPOSES with the field, it does not
	// replace it — an interlaced game split across 2 threads ends up with step 4.
        //
	// Interleaved and not contiguous bands on purpose: lines do not all cost the same
	// (one with three layers costs much more than one of sky), so splitting into contiguous
	// halves would unbalance the threads. Alternating, each thread gets an even
	// sample of the frame without having to measure anything.
	//
	// bandStep = 1 (the default value) is the usual walk: bit-identical output.
	this->_fieldStart = fieldStart + this->bandStart * fieldStep;
	this->_fieldStep = fieldStep * this->bandStep;
	while(this->_fieldStart < this->lineFirst) this->_fieldStart += this->_fieldStep;   // #339
}

// The sprite layer as one of the screens (#117; render() says which registers).
Vdp2::LayerConfig Vdp2::_configSpriteLayer()
{
	LayerConfig layer;
	layer.name = "sprite";
	layer.order = VDP2_ORDER_SPRITE;
	layer.ccEnable = (this->_r(VDP2_REG_CCCTL) & VDP2_SPRITE_LAYER_BIT) != 0;
	layer.lncEnable = (this->_r(0xE8) & VDP2_LNCLEN_SPLCEN) != 0;
	layer.offsetColor = this->_readColorOffset(VDP2_SPRITE_LAYER_BIT);
	return layer;
}

// The screens a frame shows, in the order they are drawn (render()).
std::vector<Vdp2::LayerConfig> Vdp2::_shownLayers(const Vdp2Config& cfg) const
{
	std::vector<LayerConfig> layers;
	for(const auto& l : cfg.layers) {
		if(this->ignorePriority || l.priority > 0 || l.sprMode == VDP2_SPRM_CHARACTER || l.sprMode == VDP2_SPRM_DOT) {
			if(this->layersOff.find(l.name) == this->layersOff.end()) {
				layers.push_back(l);
			}
		}
	}

	std::sort(layers.begin(), layers.end(), [](const LayerConfig& a, const LayerConfig& b) {
		if(a.priority != b.priority) return a.priority < b.priority;
		return a.order < b.order;
	});
	return layers;
}

// ---------------------------------------------------------------------------
// configFromRegisters(): decodes the real registers and builds the cfg.
// With the display off (TVMD DISP=0) it is the blanking frame (#86): displayOff set, the back screen the
// blanking's colour and no screens. Never null. Public signature.
// ---------------------------------------------------------------------------
Vdp2::Vdp2Config* Vdp2::configFromRegisters()
{
	const uint16_t tvmd = this->_r(VDP2_REG_TVMD);

	// #51: the back screen and line color screen tables hold one entry per line of the frame (Figures 7.2 and
	// 7.4, ST-058-R2 pp.173-175; in double-density interlace both fields' lines, stored together), and they are
	// read below for this->height lines. So the resolution TVMD gives now is configured first, as render() does
	// before it draws: read with the previous frame's height, the frame where VRESO or LSMD grows it read the
	// lines past the old height out of the tables' end.
	this->_configureResolution();

	// #86: with DISP at 0 the VDP2 still sends a frame of the size TVMD's other bits give (the TV keeps its sync;
	// only the picture goes) and the blanking colour over all of it (VDP2_BLANKING_RGB says why black), opaque and
	// with no offset; no screen is read, so there are no cycle faults either. render() draws it as any other frame.
	//? That the size follows HRESO, VRESO and LSMD with DISP at 0 is not in the manual: a frame with no picture
	//? has no visible size, so the frame image keeps the one the program set, which is what the TV's sync shows.
	if(!(tvmd & VDP2_TVMD_DISP))
	{
		auto off = new Vdp2Config();
		off->displayOff = true;
		off->bs.color = VDP2_BLANKING_RGB;
		off->bs.alpha = VDP2_ALPHA_OPAQUE;
		return off;
	}

	const uint16_t ramctl = this->_r(VDP2_REG_RAMCTL);
	const int colorMode = (ramctl >> VDP2_RAMCTL_CRMD_SHIFT) & VDP2_RAMCTL_CRMD_MASK;    // CRMD: Color RAM mode
	const bool vramBig = (this->_r(VDP2_REG_VRSIZE) & VDP2_VRSIZE_VRAMSZ) != 0;   // VRSIZE VRAMSZ

	// ★ THE VRAM CYCLE PATTERN REGISTERS, decoded (29-07-2026).
	// `CYCA0L/U` `CYCA1L/U` `CYCB0L/U` `CYCB1L/U` — 180010H to 18001EH. They were the only 8
	// gaps left from the register sweep.
	//
	// Layout: each register carries FOUR 4-bit fields, one per
	// pixel "timing", from most significant to least:
	//     CYCxxL: T0 (bits 15-12), T1 (11-8), T2 (7-4), T3 (3-0)
	//     CYCxxU: T4, T5, T6, T7
	// and there is a pair for each VRAM bank: A0, A1, B0, B1.
	//
	// What each value means:
	//   0-3   pattern name data of NBG0-NBG3
	//   4-7   character pattern data (or bitmap) of NBG0-NBG3
	//   8-11  illegal value
	//   12-13 vertical cell scroll table of NBG0 / NBG1
	//   14    CPU data (the CPU is allowed to read from or write to VRAM)
	//   15    no one can access VRAM
	//
	// And the reason this matters: the hardware runs EIGHT MEMORY CYCLES for each pixel (four in
	// hi-res mode), with VRAM split into up to 4 banks, i.e. up to 32 accesses per pixel.
	//? WHAT IS NOT DONE WITH THIS YET, and why:
	//? 1. ✖ CHARGING THE SH-2 THE VDP2 VRAM WAIT — **the model does NOT explain what was measured**,
	//?    so it is not implemented. These registers set the degree to which
	//?    the SH-2 can reach VDP2 VRAM while the screen is on display (the SH-2 can reach
	//?    VRAM without restriction during the vertical blanking interval), and value 14 is the
	//?    only one that says "CPU data". From that it follows that a game with cpuPerPixel = 0
	//?    should not be able to touch the VDP2 VRAM during display.
	//?    THAT PREDICTION WAS TESTED AND IT FAILS (diag/vdp2-cycles.mjs crossed with
	//?    diag/bbus-when.mjs, accesses per frame to the VDP2 VRAM during display):
	//?        game      cpuPerPixel   in display   in vblank
	//?        sfa           0.0          3,036         66
	//?        touring       0.0            886        270
	//?        rally         0.0            317         28
	//?        xmen          0.0             20          6
	//?        vc            5.5            114          8
	//?        sonic         3.7            243         58
	//?    The four with ZERO reserved cycles touch it anyway, and SF Alpha 3,036 times per
	//?    frame. If the hardware blocked the CPU, that would be impossible.
	//?    The reading that would close it: the cycle patterns RESERVE accesses for the VDP2's
	//?    consumers and the CPU uses the gaps left over -i.e. 15 ("nobody can access
	//?    VRAM") means "no VDP2 consumer", not "not the CPU either"-. With 8 cycles x
	//?    320 x 224 there are 573,440 memory cycles per frame, and SFA's 3,036 are 0.5%:
	//?    it slips in easily. But THAT IS NOT IN ANY SOURCE, so it is a hypothesis.
	//?    → Charging a wait on a model that does not explain what is observed would be inventing the
	//?    number, which is the same thing that already killed the Mednafen rates hypothesis.
	//? See PENDING.md section 2.2.
	// 2. Validating the configuration: since #25, _checkCycles() (below _readPatternsCycle) counts the
	//    reads each NBG needs against what these registers and ZMCTL give it, reports the shortfalls in
	//    cfg->cycleFaults and leaves out of the frame a screen the chip cannot draw.

	const BackScreen bs = this->_readBackScreen(colorMode, vramBig);
	auto cfg = new Vdp2Config();
	cfg->bs = bs;
	cfg->patternsCycle = this->_readPatternsCycle();   // see the block above

	// Line screen (LNCLEN 1800E8H). The table is only built if some VDP2 layer
	// asks for it: it is up to 'height' VRAM + CRAM reads per frame and the register starts at
	// 0 (power-on and reset both zero it).
	// SPLCEN (LNCLEN bit 5, "for sprites") asks for it too (#49): the sprite takes it as its second image in
	// _resolveImages (#117).
	const uint16_t lnclen = this->_r(0xE8);
	if(lnclen & 0x3F) {
		cfg->lncl = this->_readLineScreen(colorMode, vramBig);
	}

	// Global color calculation mode (CCCTL CCMD, CCRTMD), the same for the sprite (#49)
	const uint16_t ccctl = this->_r(0xEC);
	cfg->ccMode = Vdp2::ccModeOf(ccctl);

	const uint16_t bgon = this->_r(0x20);

	// Labels each layer with its name (for debug layer isolation) and
	// adds it. The name travels in the layer object to render(), which skips the ones
	// that are in this.layersOff.
	auto add = [&](const std::string& name, LayerConfig layer) {
		layer.name = name;
		cfg->layers.push_back(layer);
	};

	// NBG0 and RBG1 share registers: if BGON bit5 is set RBG1 is drawn
	// (rotated with parameter B) instead of NBG0.
	if(bgon & 0x20)
		add("rbg1", this->_configRBG1(colorMode, vramBig));
	else if(bgon & 0x01)
		add("nbg0", this->_configNBG0(colorMode, vramBig));

	if(bgon & 0x02) add("nbg1", this->_configNBG1(colorMode, vramBig));
	if(bgon & 0x04) add("nbg2", this->_configNBG2(colorMode, vramBig));
	if(bgon & 0x08) add("nbg3", this->_configNBG3(colorMode, vramBig));
	if(bgon & 0x10) add("rbg0", this->_configRBG0(colorMode, vramBig));

	this->_checkCycles(*cfg);   // #25: the screens without their VRAM reads, reported and left out
	return cfg;
}

// Back screen (BKTAU/BKTAL). Returns { color:[r,g,b], lines:[[r,g,b],...] }.
// With BKTAU bit15 the color is per line; otherwise, uniform (lines = null).
// ==== chunk vdp2_03 ====

// --- Register decoding helpers (ported from vidshared.h) ---

// ReadVdp2ColorOffset: returns [cor,cog,cob] (signed 9 bits, -256..255) or
// null if the layer has no color offset. 'mask' is the layer's bit in
// CLOFEN; the same bit in CLOFSL picks register set A or B.
std::array<int, 3> Vdp2::_readColorOffset(int mask)
{
	if(!(this->_r(0x110) & mask)) { // CLOFEN
		return {0, 0, 0};
	}
	const auto s9 = [](int v) -> int { 
		v &= 0x1FF; 
		return (v & 0x100) ? v - 0x200 : v; 
	};
	if(this->_r(0x112) & mask) // CLOFSL: 1 = offset B
		return { s9(this->_r(0x11A)), s9(this->_r(0x11C)), s9(this->_r(0x11E)) }; // COBR/COBG/COBB
	return { s9(this->_r(0x114)), s9(this->_r(0x116)), s9(this->_r(0x118)) }; // COAR/COAG/COAB
}

// Color calculation ratio of a layer as the top image's share in 32nds (31 - ratio, the table of pp.243-244,
// #50), VDP2_ALPHA_OPAQUE without color calculation. 'bitIn' is the layer's bit in CCCTL and 'ratio' the
// 5-bit field of the CCRxx register.
// Yabause takes the ratio also when CCRTMD (bit9) is active, because in
// that mode any layer can contribute its own as "second image".
uint8_t Vdp2::_alphaOfRatio(int bitIn, int ratio)
{
	const int ccctl = this->_r(0xEC);
	if((ccctl & bitIn) || (ccctl & 0x200))
		return static_cast<uint8_t>(VDP2_CC_RATIO_MAX - (ratio & VDP2_CC_RATIO_MAX));
	return VDP2_ALPHA_OPAQUE;
}

// Fills in the color calculation / color offset / window / mosaic fields
// common to all layers. 'bit' is the layer's bit (0x1 NBG0 ... 0x10 RBG0),
// which is the same in CCCTL, CLOFEN, CLOFSL and MZCTL.
void Vdp2::_configCommon(LayerConfig& layer, int bit, int ratio, int wctl)
{
	layer.ccEnable = (this->_r(0xEC) & bit) != 0; // CCCTL xxCCEN
	// SDCTL (1800E2H) lays out the bits THE SAME as CCCTL/CLOFEN/LNCLEN: N0SDEN bit0,
	// N1SDEN bit1, N2SDEN bit2, N3SDEN bit3, R0SDEN bit4 (the
	// "Shadow enable bits"), so 'bit' works as is. It says whether THIS layer accepts
	// a shadow sprite halving its brightness. The register is cleared to 0
	// on reset (the game has to set it), i.e. by default NOBODY accepts shadow.
	layer.sdEnable = (this->_r(0xE2) & bit) != 0; // SDCTL xxSDEN
	layer.alpha = this->_alphaOfRatio(bit, ratio);
	layer.offsetColor = this->_readColorOffset(bit);
	// LNCLEN (1800E8H) uses EXACTLY the same bit layout as CCCTL/CLOFEN for
	// the 5 layers: N0LCEN bit0, N1LCEN bit1, N2LCEN bit2, N3LCEN bit3, R0LCEN bit4,
	// so 'bit' works as is. RBG1 goes in through bit0
	// because N0LCEN (1800E8H bit 0) is for NBG0 (or for RBG1).
	layer.lncEnable = (this->_r(0xE8) & bit) != 0; // LNCLEN xxLCEN
	// #97: the special priority and special color calculation modes, two bits a screen (SFPRMD p.229, SFCCMD
	// p.247: NBG0 bits 1-0 ... NBG3 bits 7-6, RBG0 bits 9-8), and SFSEL's bit, in CCCTL's order (p.221)
	int idx = 0;
	while(idx < 5 && !(bit & (1 << idx))) idx++;
	const int shift = (idx == 4) ? VDP2_SPECIAL_RBG0_SHIFT : idx * VDP2_SPECIAL_MODE_BITS;
	layer.sprMode = (this->_r(VDP2_REG_SFPRMD) >> shift) & VDP2_SPECIAL_MODE_MASK;
	layer.sccMode = (this->_r(VDP2_REG_SFCCMD) >> shift) & VDP2_SPECIAL_MODE_MASK;
	layer.sfCodeB = (this->_r(VDP2_REG_SFSEL) & bit) != 0;
	// #116: BOKN names the screen by a code of its own (p.240), RBG1 by NBG0's as its CCCTL bit is NBG0's
	const uint16_t ccctl = this->_r(VDP2_REG_CCCTL);
	layer.gradation = (ccctl & VDP2_CCCTL_BOKEN) &&
		VDP2_BOKN_LAYER_BIT[(ccctl >> VDP2_CCCTL_BOKN_SHIFT) & VDP2_CCCTL_BOKN_MASK] == bit;
	layer.wctl = wctl & 0xFF;
	this->_readMosaic(layer, bit);
}

// ReadMosaicData: mosaic size (MZCTL). Bits 0-4 enable the layer,
// bits 8-11 give the width and 12-15 the height (minus 1).
void Vdp2::_readMosaic(LayerConfig& layer, int bit)
{
	const int mz = this->_r(0x22);
	if(mz & bit)
	{
		layer.mosaicX = ((mz >> 8) & 0xF) + 1;
		layer.mosaicY = ((mz >> 12) & 0xF) + 1;
	}
	else
	{
		layer.mosaicX = 1;
		layer.mosaicY = 1;
	}
}

// TVMD LSMD (180000H bits 7-6, p. 16): 2 = single-density interlace (#64)
#define VDP2_TVMD_LSMD_SHIFT 6
#define VDP2_TVMD_LSMD_MASK 0x3
#define VDP2_TVMD_LSMD_SINGLE 2
// A line scroll table's scroll (Figure 5.4, p. 132): 11 integer bits and 8 of fraction, bits 26-8 (#63)
#define VDP2_LS_SCROLL_SHIFT 8
#define VDP2_LS_SCROLL_MASK 0x7FFFF
#define VDP2_LS_FRACTION 256.0
// The horizontal scroll taken whole, bits 26-16, and the wrap the native has always given a bit map's sum (#63, //?)
#define VDP2_LS_X_SHIFT 16
#define VDP2_LS_X_MASK 0x7FF
#define VDP2_LS_X_WRAP 0x3FF

// ReadLineScrollData: line scroll of NBG0/NBG1. 'ctl' is the layer's SCRCTL byte
// and 'tbl' the value of LSTA0/LSTA1.
//   bit1 = X scroll per line, bit2 = Y scroll per line, bit3 = zoom per line
//   bits 4-5 = line interval per table entry: 1, 2, 4 or 8 lines, and 2, 4, 8 or 16 in single-density
//   interlace (NxLSS, ST-058-R2 p. 137; #64)
//ok, 26-11-2026
void Vdp2::_readLineScroll(LayerConfig& layer, int ctl, int tbl)
{
	if(ctl & 0xE)
	{
		const int lsmd = (this->_r(0x00) >> VDP2_TVMD_LSMD_SHIFT) & VDP2_TVMD_LSMD_MASK;
		layer.lineScroll = (ctl >> 1) & 0x7;
		layer.lineScrollTbl = (tbl & 0x7FFFE) << 1;
		layer.lineInc = ((lsmd == VDP2_TVMD_LSMD_SINGLE) ? 2 : 1) << ((ctl >> 4) & 0x3);
	}
	else
	{
		layer.lineScroll = 0;
		layer.lineInc = 0;
	}
}

// Vertical cell scroll (SCRCTL bit0 = NBG0, bit8 = NBG1). The table VCSTA points to
// has one long per cell column (8 px) and per enabled layer, with
// the layers interleaved (NBG0 first).
void Vdp2::_readVerticalCellScroll(LayerConfig& layer, bool isNbg0)
{
	const int scrctl = this->_r(0x9A);
	const bool in0 = (scrctl & 0x1) != 0;
	const bool in1 = (scrctl & 0x100) != 0;
	if(isNbg0 ? !in0 : !in1) { layer.vcsc = false; return; }

	layer.vcsc = true;
	layer.vcscBase = (this->_rl(0x9C) & 0x7FFFE) << 1;
	layer.vcscStep = ((in0 ? 1 : 0) + (in1 ? 1 : 0)) * 4; // bytes per column
	layer.vcscSlot = (isNbg0 || !in0) ? 0 : 4; // offset within the column
}

// Layer zoom (ZMXNx/ZMYNx): 3 integer bits + 8 fraction bits. It is the increment
// in background pixels per screen pixel (1 = 1:1, 0.5 = double size).
// ---- The VRAM cycle patterns and ZMCTL (#25). Every value from ST-058-R2. ----
// Registers, as offsets from 180000H
#define CYC_REG_TVMD		0x00	// TVMD, HRESO2-0 in bits 2-0 (p. 16; the modes: Table 2.1, p. 12)
#define CYC_REG_RAMCTL		0x0E	// RAMCTL (p. 29; p. 45)
#define CYC_REG_CYCA0L		0x10	// CYCA0L, VRAM-A0's T0-T3 (pp. 39-41)
#define CYC_REG_U		2	// CYCxxU, T4-T7, follows its CYCxxL
#define CYC_REG_BANK_STRIDE	4	// the pairs of A1, B0 and B1 follow A0's (180014H, 180018H, 18001CH)
#define CYC_REG_BGON		0x20	// BGON, screen display enable (p. 48)
#define CYC_REG_ZMCTL		0x98	// ZMCTL, Reduction Enable Register (p. 129)
// TVMD
#define CYC_HRESO_MASK		0x7	// HRESO2-0
#define CYC_HRESO_HIRES		2	// HRESO 2 and up: hi-res and exclusive monitor, 4 accesses a cycle (p. 31)
// RAMCTL
#define CYC_RAMCTL_VRAMD	0x100	// bit 8: VRAM-A split in A0 and A1 (p. 29)
#define CYC_RAMCTL_VRBMD	0x200	// bit 9: VRAM-B split in B0 and B1 (p. 29)
#define CYC_RAMCTL_RDBS_BITS	2	// RDBSxx: 2 bits a bank, A0 in bits 1-0, A1 3-2, B0 5-4, B1 7-6 (p. 149)
#define CYC_RAMCTL_RDBS_MASK	0x3	// 00: not RBG0 RAM; 01, 10, 11: RBG0's coefficients, pattern names, characters (p. 149)
#define VDP2_RDBS_COEFFICIENT	0x1
// BGON
#define CYC_BGON_R0ON		0x10	// bit 4: RBG0 displayed (p. 48)
#define CYC_BGON_R1ON		0x20	// bit 5: RBG1 displayed, in NBG0's place (p. 48)
// ZMCTL: NBG0 in bits 1-0, NBG1 in bits 9-8 (p. 129)
#define CYC_ZMCTL_NBG1_SHIFT	8
#define CYC_ZMCTL_ZMHF		0x1	// NxZMHF: up to 1/2
#define CYC_ZMCTL_ZMQT		0x2	// NxZMQT: up to 1/4 (with or without ZMHF)
// The banks, in the order of the registers: VRAM-A0 (or VRAM-A), A1, B0 (or VRAM-B), B1
#define CYC_BANKS		4
#define CYC_BANK_A0		0
#define CYC_BANK_A1		1
#define CYC_BANK_B0		2
#define CYC_BANK_B1		3
static const char* const CYC_BANK_NAME[CYC_BANKS] = { "a0", "a1", "b0", "b1" };	// the report's names (#136)
// Pattern names are read from two banks at most, one of A0 and B0 and one of A1 and B1 (ST-058-R2 p. 33,
// Figure 3.3): the pairs are an A bank and the B bank this far after it (A0 with B0, A1 with B1).
#define CYC_PN_PAIR_STRIDE	(CYC_BANK_B0 - CYC_BANK_A0)
#define CYC_PN_PAIRS		2
#define CYC_TIMINGS_NORMAL	8	// T0-T7 in the normal modes (p. 31)
#define CYC_TIMINGS_HIRES	4	// T0-T3 in hi-res and exclusive monitor (p. 31)
#define CYC_FIELD_BITS		4	// one access command a timing, T0 in bits 15-12 of the L register (p. 39)
#define CYC_FIELDS_PER_REG	4	// T0-T3 in CYCxxL, T4-T7 in CYCxxU
#define CYC_FIELD_MASK		0xF
// Access commands, Table 3.5 (p. 40; the same in the register list, p. 337)
#define CYC_PN_NBG0		0x0	// 0-3: NBG0-NBG3 pattern name data read
#define CYC_CG_NBG0		0x4	// 4-7: NBG0-NBG3 character pattern data read (or bitmap pattern data)
#define CYC_ILLEGAL_FIRST	0x8	// 8-11: setting not allowed
#define CYC_ILLEGAL_LAST	0xB
#define CYC_VCS_NBG0		0xC	// NBG0 vertical cell scroll table data read
#define CYC_VCS_NBG1		0xD	// NBG1 vertical cell scroll table data read
#define CYC_CPU			0xE	// CPU read/write
#define CYC_NO_ACCESS		0xF	// no access
#define CYC_NBGS		4	// NBG0-NBG3
// Reduction steps: the ZMCTL designation, x1, up to 1/2, up to 1/4 (p. 129), as the column of Tables 3.2 and 3.3
#define CYC_STEPS		3
#define CYC_STEP_X1		0
#define CYC_STEP_HALF		1
#define CYC_STEP_QUARTER	2
// Character colour counts, the CHCTLA/CHCTLB NxCHCN code: 16, 256, 2048, 32,768, 16,770,000 (p. 60)
#define CYC_COLOURS		5
#define CYC_COLOURS_16		0
#define CYC_COLOURS_256		1
#define CYC_COLOURS_2048	2
#define CYC_COLOURS_32768	3
#define CYC_COLOURS_16M		4	// only NBG0's N0CHCN reaches it: NBG1's N1CHCN has two bits (p. 60)
#define CYC_NBG0		0	// the screen whose 16,770,000 colours take NBG1 to NBG3 off (p. 61)
// NBG0 and NBG1 are the screens with zoom (ZMCTL, p. 129) and vertical cell scroll (p. 35)
#define CYC_NBGS_ZOOM		2

// Table 3.2 (p. 33): pattern name data reads a cycle, by reduction step.
static const int CYC_PN_READS[CYC_STEPS] = { 1, 2, 4 };
// Table 3.3 (p. 34): character (or bitmap) pattern data reads a cycle, by colour count and reduction step;
// 0 where the table has no column (that reduction is not allowed with those colours: ZMCTL, p. 129).
static const int CYC_CG_READS[CYC_COLOURS][CYC_STEPS] = {
	{ 1, 2, 4 },	// 16 colours
	{ 2, 4, 0 },	// 256 colours
	{ 4, 0, 0 },	// 2048 colours
	{ 4, 0, 0 },	// 32,768 colours
	{ 8, 0, 0 },	// 16,770,000 colours
};
// Table 3.4's limits bind at x1 only from this many character reads: when the character pattern data read
// access count is two or more (p. 34)
#define CYC_CG_LIMITED_FROM	2
static const char* const CYC_STEP_NAME[CYC_STEPS] = { "x1", "1/2", "1/4" };
static const char* const CYC_COLOURS_NAME[CYC_COLOURS] = { "16", "256", "2048", "32768", "16770000" };

// Decodes the 8 cycle pattern registers into the access command of each timing of each bank AS THE VDP2
// OBEYS THEM, plus the old summary: how many accesses the CPU gets (command 14) and whether an illegal
// command (8-11) is used. A register the chip ignores becomes CYC_NO_ACCESS, so _checkCycles() counts
// only the reads that happen:
//  - VRAM-A1 or VRAM-B1 when that VRAM is not split (RAMCTL VRAMD, VRBMD): the register's value is ignored
//    when VRAM is not partitioned in two (p. 40, said of the A1 and the B1 registers); the
//    A0 register then serves VRAM-A and the B0 register VRAM-B (p. 33);
//  - a bank RAMCTL's RDBSxx gives to RBG0 while RBG0 is displayed: the bank VRAM cycle pattern register
//    that selects (6) through (8) VRAM access has no effect (p. 31; p. 149: the cycle pattern register of
//    the VRAM bank chosen in RAM for the rotational scroll is ignored). Without split the A0 bits name all
//    of VRAM-A and the B0 bits VRAM-B (p. 149);
//  - VRAM-B0 and VRAM-B1 while RBG1 is displayed: its reads are fixed in B1 and B0 and the cycle pattern
//    registers for VRAM-B0 and VRAM-B1 have no effect (p. 31);
//  - T4 to T7 in hi-res and exclusive monitor modes: one cycle is four accesses there (p. 31, Figure 3.3).
// cpuPerPixel and illegal keep counting the split banks' T0-T7 as before #25 (diag/vdp2-cycles.mjs's
// figures); nothing in the frame reads them.
//ok, 22-11-2026
Vdp2::PatternsCycle Vdp2::_readPatternsCycle()
{
	const int ramctl = this->_r(CYC_REG_RAMCTL);
	const int bgon = this->_r(CYC_REG_BGON);
	const bool splitA = (ramctl & CYC_RAMCTL_VRAMD) != 0;
	const bool splitB = (ramctl & CYC_RAMCTL_VRBMD) != 0;
	const bool hires = (this->_r(CYC_REG_TVMD) & CYC_HRESO_MASK) >= CYC_HRESO_HIRES;
	const bool rbg0 = (bgon & CYC_BGON_R0ON) != 0;
	const bool rbg1 = (bgon & CYC_BGON_R1ON) != 0;

	PatternsCycle pc;
	pc.timings = hires ? CYC_TIMINGS_HIRES : CYC_TIMINGS_NORMAL;
	for(auto& bank : pc.cmd) bank.fill(CYC_NO_ACCESS);

	for(int b = 0; b < CYC_BANKS; b++)
	{
		const bool split = (b == CYC_BANK_A0 || b == CYC_BANK_A1) ? splitA : splitB;
		const bool second = b == CYC_BANK_A1 || b == CYC_BANK_B1;
		if(second && !split) continue;   // the A1 / B1 register is ignored (p. 40)

		// RBG0's banks: without split, the A0 (B0) bits name the whole VRAM-A (VRAM-B) (p. 149)
		const int rdbs = (ramctl >> (b * CYC_RAMCTL_RDBS_BITS)) & CYC_RAMCTL_RDBS_MASK;
		const bool takenByRbg = (rbg0 && rdbs != 0) || (rbg1 && (b == CYC_BANK_B0 || b == CYC_BANK_B1));

		const int lo = this->_r(CYC_REG_CYCA0L + b * CYC_REG_BANK_STRIDE);
		const int hi = this->_r(CYC_REG_CYCA0L + b * CYC_REG_BANK_STRIDE + CYC_REG_U);
		for(int k = 0; k < CYC_TIMINGS_NORMAL; k++)
		{
			// T0 is in the MOST significant bits of the low register; T4 in those of the high one.
			const int reg = (k < CYC_FIELDS_PER_REG) ? lo : hi;
			const int shift = (CYC_FIELDS_PER_REG - 1 - k % CYC_FIELDS_PER_REG) * CYC_FIELD_BITS;
			const int v = (reg >> shift) & CYC_FIELD_MASK;
			// the old summary, over the timings it counted (8, or 4 in hi-res)
			if(k < pc.timings)
			{
				if(v == CYC_CPU) pc.cpuPerPixel++;
				if(v >= CYC_ILLEGAL_FIRST && v <= CYC_ILLEGAL_LAST) pc.illegal++;
			}
			if(k < pc.timings && !takenByRbg) pc.cmd[b][k] = static_cast<uint8_t>(v);
		}
	}
	return pc;
}

// Table 3.4 (p. 34): the timings a character pattern data read may take, given the timing of the screen's
// pattern name data read, one bit a timing (bit k = Tk).
static const uint8_t CYC_CG_RANGE_NORMAL[CYC_TIMINGS_NORMAL] = {
	0xF7,	// PN in T0: T0-T2, T4-T7
	0xEF,	// PN in T1: T0-T3, T5-T7
	0xCF,	// PN in T2: T0-T3, T6-T7
	0x8F,	// PN in T3: T0-T3, T7
	0x0F,	// PN in T4: T0-T3
	0x0E,	// PN in T5: T1-T3
	0x0C,	// PN in T6: T2, T3
	0x08,	// PN in T7: T3
};
static const uint8_t CYC_CG_RANGE_HIRES[CYC_TIMINGS_HIRES] = {
	0x07,	// PN in T0: T0-T2
	0x0E,	// PN in T1: T1-T3
	0x0D,	// PN in T2: T0, T2, T3
	0x0B,	// PN in T3: T0, T1, T3
};
// Figure 3.5 (p. 35): the timings a vertical cell scroll table read may take: NBG0 T0 or T1, NBG1 T0 to T2.
static const uint8_t CYC_VCS_RANGE[CYC_NBGS_ZOOM] = { 0x03, 0x07 };

// Checks each displayed NBG against what the cycle patterns and ZMCTL give it, fills cfg.cycleFaults and
// leaves out of cfg.layers the screens the VDP2 cannot draw. The rules, all from ST-058-R2:
//  - READS A CYCLE (Tables 3.2 and 3.3, pp. 33-34; p. 35 for the vertical cell scroll): a cell screen
//    needs 1, 2 or 4 pattern name reads (x1, up to 1/2, up to 1/4); a cell or bitmap screen 1 to 8
//    character (bitmap) reads by colours and reduction; NBG0 and NBG1 with vertical cell scroll one
//    table read. The reduction is ZMCTL's designation (p. 129), not the zoom register: it is what tells
//    the chip how many reads to make (the zoom is not meant to go past the range those bits set).
//    A SHORT COUNT LEAVES THE SCREEN OUT of the frame (drawn = false): the data it would draw cannot
//    reach the chip in the cycle.
//    //? What the console shows instead (nothing, garbage, the last data read, half the dots) is not in the
//    //? manual and has not been measured on the console (cheviman/saturn-link#1-cheviman/saturn-link#3); leaving the screen out is the choice
//    //? because the image the program asked for cannot be drawn and the emulator, as the SDK's judge,
//    //? must not draw it anyway. Measure it when the link allows (the issue's last Done when).
//    The reads are counted over all the banks the chip obeys, not bank by bank: the manual's tables
//    count "VRAM accesses required during 1 cycle", and its own example (Figure 3.8, p. 38) feeds
//    NBG3's 256 colours (2 reads) with one read in VRAM-A1 and one in VRAM-B0, which a per-bank rule
//    would call short.
//    //? Whether a read reserved in a bank that does not hold the screen's data is of any use is not said;
//    //? the count does not look at where the data is.
//  - SCREENS THAT CANNOT DISPLAY (Table 5.2, p. 130): NBG0 at 16 colours up to 1/4, or 256 colours up to
//    1/2, takes NBG2 off the screen; NBG1 the same with NBG3. And the colour counts (p. 61, under the
//    CHCTLA/CHCTLB tables, #55): NBG0 at 2048 or 32,768 colours takes NBG2 off, at 16,770,000 colours
//    NBG1 to NBG3; NBG1 at 2048 or 32,768 colours takes NBG3 off. p. 61 names no reduction and no cell or
//    bitmap format, so the colour count alone takes the screen off. Left out of the frame (drawn = false).
//    One cause a screen is reported, NBG0's before NBG1's: with NBG0 at 16,770,000 colours NBG1 is off too,
//    and whatever NBG1's own setting would take is already taken.
//    //? Taken only while NBG0 (NBG1) is displayed: the table and p. 61 name the setting, not the screen
//    //? being on. What the console shows instead (nothing, garbage) is not in the manual and has not been
//    //? measured, as for the short counts above.
//  - REPORTED, DRAWN AS BEFORE (what the console does is not in the manual):
//    - a reduction ZMCTL does not allow with those colours (p. 129: up to 1/2 only at 16 or 256 colours,
//      up to 1/4 only at 16), where Table 3.3 has no count;
//    - a zoom increment past ZMCTL's range (p. 129);
//      //? The per-line increment of the line scroll table (p. 131: it must not be given a value
//      //? above what the reduction enable register is set to) is not checked: it is VRAM data.
//    - too few character reads in the range Table 3.4 (p. 34) allows after each pattern name read: the
//      x1 count (Table 3.3) must fall in it, when it is 2 or more or the screen is reduced. The text says
//      every character pattern data read must respect the selection limits; it is read as all
//      the reads the screen needs, as Figure 3.4's note counts them ("must be selected twice in each
//      selectable range"), because Sonic 3D Blast feeds its 256-colour NBG2 six character reads, two in
//      the range of its pattern name read (T4) and four outside, and draws on the console;
//      //? Yabause (vidsoft.c) shifts such a screen by a cell; that is an emulator, not the console.
//    - a vertical cell scroll read outside Figure 3.5's timings (p. 35).
//  - A TIMING THE OTHER HALF GIVES THE CPU IS NOT READ (the console, #136, docs/decisions.md): in a VRAM
//    divided in two, a "CPU read/write" command in one half at timing T takes that timing from the other
//    half, and a screen's read set there at T is not made; the screen left short is left out of the frame
//    as above. Measured on the US Model 2 with NBG3's reads at T3 and T7 of VRAM-B1: VRAM-B0 at CPU in
//    those timings leaves NBG3 off the screen, B0 at CPU in the other timings, at no access or at another
//    screen's command does not, and VRAM-A0 and A1 at CPU in T3 and T7 take nothing from B1. That is
//    Figure 3.7 (p. 37) read as the chip does: the CPU timing drawn in the same T of both halves of a divided
//    bank is one timing of the bank. The report's line is "cpu-timing" (drawn), then the short count.
//    //? B1 taking from B0, VRAM-A's halves and an undivided VRAM are not measured; the rule is applied to
//    //? every divided VRAM both ways. Banks RBG0 takes are no access in pc.cmd (_readPatternsCycle), so
//    //? their CPU timings take nothing, as cheviman/saturn-fullset#16's 18 discs show on the console; not measured apart.
//  - PATTERN NAMES IN TWO BANKS AT MOST (p. 33, Figure 3.3: one of VRAM-A0 and B0, one of A1 and B1). The
//    console breaks the rule only at a timing: when both banks of a pair hold pattern name reads of displayed
//    screens AT THE SAME TIMING, THE A BANK'S READ AT THAT TIMING IS NOT MADE (the console, #133 and #249,
//    docs/decisions.md); reads at different timings of the pair are all made. The screen that reads its
//    pattern names there is left short, and out of the frame as above. THE B BANK'S READ IS MADE, BUT AT THE
//    OR OF THE TWO SCREENS' ADDRESSES: the B screen draws the pattern names at its own address ORed with the
//    A screen's, in its own bank. Measured on the US Model 2:
//    - #133, cc_ratio's scene, each NBG's pattern name read at T0 and character read at T1 of one bank, each
//      page at offset 0 of its bank (so the OR is the B screen's own page): NBG k in bank k lost NBG0 (A0) and
//      NBG1 (A1) and kept NBG2 (B0) and NBG3 (B1) (#50, 29-11-2026); VRAM-A and VRAM-B swapped lost NBG2 (A0)
//      and NBG3 (A1) and kept NBG0 (B0) and NBG1 (B1) (04-12-2026). So it is the bank, not the screen.
//    - #249, pn_timing 0.1.0 (photos of 10-12-2026), 256 colours, VRAM divided: the Japanese boot ROM 1.003's
//      logo layout (NBG3's pattern names at T2 of A1, NBG2's at T0 of B1) draws both screens, alone and with
//      NBG0 at T3 of A1 and NBG1 at T1 of B1; so do T0 of A1 against T2 of B1, T2 of A0 against T0 of B0 and
//      T4 of A1 against T0 of B1. The control at the same timings (NBG3 at T0 of A1 against NBG2 at T0 of B1,
//      NBG0 at T1 of A1 against NBG1 at T1 of B1) drew only NBG2's block.
//    - #249, pn_timing 0.2.0 (photos of 10-12-2026), the same layout: NBG k's page at (k + 1) x 4000H of the
//      bank of its pattern name read, its block in column k. NBG0 at 4000H of A1 against NBG1 at 8000H of B1
//      draws NBG2's block, the page at C000H of B1, at T0, T1 and T2 (NBG2 off at T0 and T1), and so does the
//      swapped pair (NBG1 at 8000H of A1, NBG0 at 4000H of B1), not NBG0's page that B1 held at 4000H. NBG3
//      at 10000H of A1 against NBG2 at C000H of B1, at T0, T1, T2 and T3, draws grey stripes, the colour the
//      disc gives every code no character holds: 1C000H of B1, which the disc never writes. On the pages with
//      both pairs the stripes stop at the cyan block's edge: NBG1, in front of NBG2, drew it. NBG0 at 4000H of
//      A0 against NBG1 at 8000H of B0 draws nothing: C000H of B0 is never written either, and A0 held NBG2's
//      page at C000H, so the read is not in A0. Adjacent timings (NBG3 at T1 of A1 against NBG2 at T0 of B1)
//      draw both. So the first disc's control drew NBG2's page through NBG1, and NBG2 drew 1C000H's in black,
//      that disc's colour for those codes. Page 1 (NBG0 at 4000H of A1 against NBG1 at 8000H of B1, at T1) on
//      the disc's first pass (Sebas, 10-12-2026, no photo) drew lines of the character at VRAM address 0 over
//      the screen and no block: A0 already held NBG2's page at C000H, and B1 not yet (the disc's last page
//      writes it there); the photo, on the second pass, has the block. So the A1/B1 pair reads B1, the B
//      screen's own bank.
//    - #249, pn_timing 0.3.0 (photos of 10-12-2026): slots 1 to 6 (4000H each) of every bank hold a tag page
//      whose one block names its bank and slot. NBG0 and NBG1 at T1 of A1 and B1 with slots 1 and 3, 3 and 1,
//      2 and 3, 2 and 2, 1 and 5, 3 and 3 drew B1's slot 3, 3, 3, 2, 5 and 3: the OR, not the sum (4, 4, 5, 4,
//      6, 6), and neither screen's own slot alone (1 and 3 against 3 and 1). At T1 of A0 and B0, slots 1 and
//      2, then 1 and 3, drew B0's slot 3 both times: the A0/B0 pair reads B0 too. NBG3 at T0 of A1 against
//      NBG2 at T1 of B1 (adjacent the other way) drew both. No page drew anything of the A screen's, and the
//      four controls drew as the earlier discs did.
//    Here the A screen's read is not counted and the B screen's plane addresses are ORed with the A screen's.
//    The report's lines are "pattern-name-bank" (drawn) and the short count for the A screen, and
//    "pattern-name-or" (drawn) for the B screen when the OR moves an address.
//    //? The console ORs two fetch addresses, cell by cell; ORing the plane addresses gives the same when the
//    //? two screens have the same plane, page and pattern name sizes and the same scroll, as measured, and
//    //? differs otherwise: not measured (#259).
//    //? What the A screen draws is not known. On the second disc's pages 3, 7 and 8 (a pair's read at T0
//    //? of A1 lost) lines of the character at VRAM address 0, its top row, crossed the whole screen and the
//    //? cyan block: page 3 has only NBG0 and NBG1 on, so NBG0, the A screen, drew them. Pages 1 and 9 (T1
//    //? alone) show nothing of the A screen's, nor do the third disc's eight T1 pairs, and the first disc's
//    //? control, page 7's words, drew no such lines. Nothing is drawn here.
//    //? An undivided VRAM (the A0 and B0 registers then name all of VRAM-A and B) and a screen with reads in
//    //? both banks of a pair are taken the same way, not measured apart. A pattern name command for a screen
//    //? that is off is not counted as a read: not measured either.
//    //? What the losing screen draws is not fully known: in the 29-11 photos NBG0 drew stripes, 00200200H
//    //? (the blank pattern name at VRAM address 0, its character 0) as 16-colour dots, as if its pattern
//    //? names read as 0; in the 04-12 photos NBG2, with the same word at address 0 and its character reads
//    //? in A0 too, drew nothing. Nothing is drawn here: the 04-12 photos and NBG1's and NBG3's, not NBG0's.
// RBG0 and RBG1 are not checked here: their reads are the RDBSxx banks (p. 31), not the cycle patterns.
//ok, 10-12-2026
void Vdp2::_checkCycles(Vdp2Config& cfg)
{
	const PatternsCycle& pc = cfg.patternsCycle;
	const int zmctl = this->_r(CYC_REG_ZMCTL);

	// the reads each NBG gets: counts, and the timings they fall on (bit k = Tk) over the obeyed banks
	int pnCount[CYC_NBGS] = {}, cgCount[CYC_NBGS] = {}, vcsCount[CYC_NBGS_ZOOM] = {};
	uint8_t pnTimings[CYC_NBGS] = {}, vcsTimings[CYC_NBGS_ZOOM] = {};
	int cgAt[CYC_NBGS][CYC_TIMINGS_NORMAL] = {};
	// the reads the CPU timing of the other half takes (#136): one line a read, for the screen's report
	std::vector<std::tuple<int, std::string, std::string>> taken;   // screen, read, detail

	// p. 33's pairs (#133, #249): the timings at which each bank holds a pattern name read of a displayed
	// screen (bit k = Tk), and those of an A bank whose B bank holds one at the same timing, whose reads there
	// are not made
	bool displayed[CYC_NBGS] = {};
	for(const LayerConfig& layer : cfg.layers)
	{
		const int n = layer.name.back() - '0';
		if(layer.type == "nbg" && n >= 0 && n < CYC_NBGS) displayed[n] = true;
	}
	const auto pnOfDisplayed = [&](int v) {
		return v >= CYC_PN_NBG0 && v < CYC_PN_NBG0 + CYC_NBGS && displayed[v - CYC_PN_NBG0];
	};
	uint8_t pnAt[CYC_BANKS] = {}, pnLostAt[CYC_BANKS] = {};
	for(int b = 0; b < CYC_BANKS; b++)
		for(int k = 0; k < pc.timings; k++)
			if(pnOfDisplayed(pc.cmd[b][k]) && pc.cmd[b ^ 1][k] != CYC_CPU) pnAt[b] |= 1 << k;
	for(int a = CYC_BANK_A0; a < CYC_BANK_A0 + CYC_PN_PAIRS; a++)
		pnLostAt[a] = pnAt[a] & pnAt[a + CYC_PN_PAIR_STRIDE];

	// #249: at those timings the B bank's read is made at the OR of the two screens' addresses, so the B
	// screen's plane addresses take the A screen's bits (the A screen keeps its own: it is left out below)
	const auto layerOf = [&cfg](int n) -> LayerConfig* {
		for(LayerConfig& layer : cfg.layers)
			if(layer.type == "nbg" && layer.name.back() - '0' == n) return &layer;
		return nullptr;
	};
	for(int a = CYC_BANK_A0; a < CYC_BANK_A0 + CYC_PN_PAIRS; a++)
		for(int k = 0; k < pc.timings; k++)
		{
			if(!((pnLostAt[a] >> k) & 1)) continue;
			const int b = a + CYC_PN_PAIR_STRIDE;
			const int screenA = pc.cmd[a][k] - CYC_PN_NBG0, screenB = pc.cmd[b][k] - CYC_PN_NBG0;
			const LayerConfig* layerA = layerOf(screenA);
			LayerConfig* layerB = layerOf(screenB);
			if(layerA == nullptr || layerB == nullptr || layerA == layerB) continue;
			bool moved = false;
			for(size_t i = 0; i < layerB->planetbl.size() && i < layerA->planetbl.size(); i++)
			{
				const uint32_t ored = layerB->planetbl[i] | layerA->planetbl[i];
				if(ored != layerB->planetbl[i]) { layerB->planetbl[i] = ored; moved = true; }
			}
			if(moved)
				taken.push_back({ screenB, "pattern-name-or", "t" + std::to_string(k) + " of vram-" + CYC_BANK_NAME[b]
					+ " read at the or of its address and nbg" + std::to_string(screenA) + "'s" });
		}

	for(int b = 0; b < CYC_BANKS; b++)
		for(int k = 0; k < pc.timings; k++)
		{
			const int v = pc.cmd[b][k];
			// The other half of this VRAM at CPU read/write in this timing takes it (the console, #136): the
			// read is not made. An undivided VRAM's second register and a bank RBG0 takes are no access in
			// pc.cmd already, so they take nothing.
			if(v != CYC_NO_ACCESS && v != CYC_CPU && pc.cmd[b ^ 1][k] == CYC_CPU)
			{
				const int screen = (v >= CYC_PN_NBG0 && v < CYC_PN_NBG0 + CYC_NBGS) ? v - CYC_PN_NBG0
					: (v >= CYC_CG_NBG0 && v < CYC_CG_NBG0 + CYC_NBGS) ? v - CYC_CG_NBG0
					: (v == CYC_VCS_NBG0 || v == CYC_VCS_NBG1) ? v - CYC_VCS_NBG0 : -1;
				if(screen >= 0)
					taken.push_back({ screen, "cpu-timing", "t" + std::to_string(k) + " of vram-" + CYC_BANK_NAME[b]
						+ " taken by cpu read/write in vram-" + CYC_BANK_NAME[b ^ 1] });
				continue;
			}
			// p. 33: the A bank of a pair whose B bank reads pattern names at the same timing loses its own
			// there (the console, #133, #249)
			if(((pnLostAt[b] >> k) & 1) && pnOfDisplayed(v))
			{
				taken.push_back({ v - CYC_PN_NBG0, "pattern-name-bank", "t" + std::to_string(k) + " of vram-" + CYC_BANK_NAME[b]
					+ " lost to pattern names in vram-" + CYC_BANK_NAME[b + CYC_PN_PAIR_STRIDE] });
				continue;
			}
			if(v >= CYC_PN_NBG0 && v < CYC_PN_NBG0 + CYC_NBGS) { pnCount[v - CYC_PN_NBG0]++; pnTimings[v - CYC_PN_NBG0] |= 1 << k; }
			else if(v >= CYC_CG_NBG0 && v < CYC_CG_NBG0 + CYC_NBGS) { cgCount[v - CYC_CG_NBG0]++; cgAt[v - CYC_CG_NBG0][k]++; }
			else if(v == CYC_VCS_NBG0 || v == CYC_VCS_NBG1) { vcsCount[v - CYC_VCS_NBG0]++; vcsTimings[v - CYC_VCS_NBG0] |= 1 << k; }
		}
	const uint8_t* cgRange = (pc.timings == CYC_TIMINGS_HIRES) ? CYC_CG_RANGE_HIRES : CYC_CG_RANGE_NORMAL;

	const auto fault = [&cfg](const std::string& screen, const std::string& read, const std::string& detail, bool drawn) {
		CycleFault f;
		f.screen = screen; f.read = read; f.detail = detail; f.drawn = drawn;
		cfg.cycleFaults.push_back(f);
	};
	const auto counts = [](int needed, int reserved) {
		return "needed " + std::to_string(needed) + " reserved " + std::to_string(reserved);
	};

	// the reduction step and colours of each displayed NBG, for Table 5.2 and p. 61
	int stepOf[CYC_NBGS] = {}, coloursOf[CYC_NBGS] = {};
	bool shown[CYC_NBGS] = {};

	for(const LayerConfig& layer : cfg.layers)
	{
		if(layer.type != "nbg") continue;
		const int n = layer.name.back() - '0';
		if(n < 0 || n >= CYC_NBGS) continue;
		shown[n] = true;

		// the reads the other half's CPU timing (#136) or p. 33's pair (#133) took from this screen, before the counts they leave short
		for(const auto& tk : taken)
			if(std::get<0>(tk) == n) fault(layer.name, std::get<1>(tk), std::get<2>(tk), true);

		// ZMCTL: only NBG0 and NBG1 reduce (p. 129); QT wins over HF ("1 1: up to 1/4")
		int step = CYC_STEP_X1;
		if(n < CYC_NBGS_ZOOM)
		{
			const int z = zmctl >> (n * CYC_ZMCTL_NBG1_SHIFT);
			step = (z & CYC_ZMCTL_ZMQT) ? CYC_STEP_QUARTER : ((z & CYC_ZMCTL_ZMHF) ? CYC_STEP_HALF : CYC_STEP_X1);
		}
		const int colours = (layer.colornumber >= 0 && layer.colornumber < CYC_COLOURS) ? layer.colornumber : 0;
		stepOf[n] = step; coloursOf[n] = colours;

		// the zoom increment against ZMCTL's range (p. 129): x1 allows 1, up to 1/2 allows 2, up to 1/4 allows 4
		const double range = static_cast<double>(CYC_PN_READS[step]);
		if(n < CYC_NBGS_ZOOM && layer.coordincx > range)
		{
			std::ostringstream os;
			os << "increment " << layer.coordincx << " past zmctl " << CYC_STEP_NAME[step];
			fault(layer.name, "reduction", os.str(), true);
		}

		const int cgNeeded = CYC_CG_READS[colours][step];
		if(cgNeeded == 0)
		{
			fault(layer.name, "reduction", std::string("zmctl ") + CYC_STEP_NAME[step] + " not allowed at "
				+ CYC_COLOURS_NAME[colours] + " colours", true);
		}
		else if(cgCount[n] < cgNeeded)
			fault(layer.name, "character", counts(cgNeeded, cgCount[n]), false);

		if(!layer.bitmap && pnCount[n] < CYC_PN_READS[step])
			fault(layer.name, "pattern-name", counts(CYC_PN_READS[step], pnCount[n]), false);

		if(n < CYC_NBGS_ZOOM && layer.vcsc)
		{
			if(vcsCount[n] < 1)
				fault(layer.name, "vertical-cell-scroll", counts(1, vcsCount[n]), false);
			else if(vcsTimings[n] & ~CYC_VCS_RANGE[n])
				fault(layer.name, "vertical-cell-scroll", "timing outside figure 3.5", true);
		}

		// Table 3.4: the character reads against the range of each pattern name read. Only once the counts
		// are met: a screen already short of reads is left out, and one cause a screen keeps the report readable.
		if(!layer.bitmap && cgNeeded > 0 && cgCount[n] >= cgNeeded && pnCount[n] >= CYC_PN_READS[step])
		{
			const int perPn = CYC_CG_READS[colours][CYC_STEP_X1];
			const bool limited = step != CYC_STEP_X1 || perPn >= CYC_CG_LIMITED_FROM;
			for(int k = 0; limited && k < pc.timings; k++)
			{
				if(!(pnTimings[n] & (1 << k))) continue;
				int inRange = 0;
				for(int t = 0; t < pc.timings; t++)
					if(cgRange[k] & (1 << t)) inRange += cgAt[n][t];
				// the x1 count in the range of each pattern name read (Figure 3.4)
				const int want = perPn;
				if(inRange < want)
				{
					fault(layer.name, "character-timing", "pattern name at t" + std::to_string(k) + ": "
						+ std::to_string(inRange) + " of " + std::to_string(want) + " in table 3.4's range", true);
					break;
				}
			}
		}
	}

	// The screens NBG0's and NBG1's settings take off, NBG0's first, one cause a screen
	const auto takeOff = [&](int screen, const std::string& cause) {
		const std::string name = "nbg" + std::to_string(screen);
		if(!shown[screen]) return;
		for(const CycleFault& f : cfg.cycleFaults)
			if(f.screen == name && f.read == "cannot-display") return;
		fault(name, "cannot-display", cause, false);
	};
	for(int n = 0; n < CYC_NBGS_ZOOM; n++)
	{
		if(!shown[n]) continue;
		const int other = n + CYC_NBGS_ZOOM;   // NBG0 takes NBG2, NBG1 takes NBG3
		const std::string by = "nbg" + std::to_string(n) + " at " + CYC_COLOURS_NAME[coloursOf[n]] + " colours";
		// Table 5.2: reduced at 16 colours up to 1/4 or at 256 colours up to 1/2
		if((coloursOf[n] == CYC_COLOURS_16 && stepOf[n] == CYC_STEP_QUARTER)
			|| (coloursOf[n] == CYC_COLOURS_256 && stepOf[n] >= CYC_STEP_HALF))
			takeOff(other, by + " up to " + CYC_STEP_NAME[stepOf[n]]);
		// p. 61: 2048 or 32,768 colours
		else if(coloursOf[n] == CYC_COLOURS_2048 || coloursOf[n] == CYC_COLOURS_32768)
			takeOff(other, by);
		// p. 61: NBG0 at 16,770,000 colours takes NBG1 to NBG3
		else if(n == CYC_NBG0 && coloursOf[n] == CYC_COLOURS_16M)
			for(int s = CYC_NBG0 + 1; s < CYC_NBGS; s++) takeOff(s, by);
	}

	// the screens left out of the frame, kept apart for the debugging core's viewers (#262)
	const auto isLeftOut = [&cfg](const LayerConfig& l) {
		for(const CycleFault& f : cfg.cycleFaults)
			if(!f.drawn && f.screen == l.name) return true;
		return false;
	};
	for(const LayerConfig& l : cfg.layers)
		if(isLeftOut(l)) cfg.leftOut.push_back(l);
	cfg.layers.erase(std::remove_if(cfg.layers.begin(), cfg.layers.end(), isLeftOut), cfg.layers.end());
}

Vdp2::BackScreen Vdp2::_readBackScreen(int colorMode, bool vramBig)
{
	const int bktau = this->_r(0xAC);
	const int bktal = this->_r(0xAE);
	// VRSIZE widens the BKTAU range from 2 to 3 bits (vidsoft.c).
	const uint32_t addr = (((bktau & (vramBig ? 0x7 : 0x3)) << 16) | bktal) * 2;
	// The back screen uses CLOFEN bit 5 (BKCOEN). Its offset is not added to the color here: it goes with the
	// screen (bs.offset) and render() adds it only where the back screen is the top image, after color
	// calculation; as the second image under a translucent layer it does not count (#27, see _putPixelLayer).
	const std::array<int, 3> off = this->_readColorOffset(1 << 5);

	const auto conv = [&](int dot) -> std::array<int, 3> {
		return this->_rgb555(static_cast<uint16_t>(dot));
	};

	if(bktau & 0x8000)
	{
		std::vector<std::array<int, 3>> lines;
		for(int j = 0; j < this->height; j++) lines.push_back(conv(this->_vw(addr + j * 2)));
		BackScreen bs;
		bs.address = addr;
		bs.color = lines[0];
		bs.lines = lines;
		bs.alpha = this->_alphaOfRatio(0, (this->_r(0x10E) >> 8) & 0x1F); // CCRLB BKCCRT
		bs.offset = off;
		return bs;
	}
	BackScreen bs;
	bs.address = addr;
	bs.color = conv(this->_vw(addr));
	bs.lines = {}; // null in JS
	bs.alpha = this->_alphaOfRatio(0, (this->_r(0x10E) >> 8) & 0x1F);   // CCRLB BKCCRT
	bs.offset = off;
	return bs;
}

// ---------------------------------------------------------------------------
// LINE COLOR SCREEN (LNCL). Returns { color:[r,g,b], lines:[[r,g,b],...]|null, alpha }.
// configFromRegisters() calls it ONLY if some layer asks for it in LNCLEN.
// It is the relative of the back screen, but with two differences:
//
// 1) The table stores a COLOR RAM ADDRESS, not an RGB color: each entry is the
//    color RAM address of the color used in
//    that line, and its format is
//    an 11-bit color RAM address (bits 15-11 are ignored). The back screen, on the
//    other hand, stores direct RGB (BLUE data 5 bits / GREEN data 5 bits /
//    RED data 5 bits).
// 2) Additionally, when operating in CRAM mode 0 or mode 2, the topmost
//    address bit is disregarded. That fits the CRAM modes: modes 0 and 2
//    have 1024 colors (10-bit index) and mode 1 has 2048 (11 bits).
//
// LCCLMD (LCTAU bit15) picks a single color or one per line: 0 = make it monochrome /
// 1 = specify for each line, and in monochrome the data at the beginning of the table
// is used for the entire screen.
//!wip, 17-07-2026
Vdp2::LineScreen Vdp2::_readLineScreen(int colorMode, bool vramBig)
{
	const int lctau = this->_r(0xA8);
	const int lctal = this->_r(0xAA);
	// (Line color screen table start address) = (line color screen table address
	// register value, 19 bits) x 2H (LCTA18-16 in 1800A8H bits 2-0 and LCTA15-0
	// in 1800AAH). When VRAM holds 4 Mbits, the top address bit is disregarded:
	// same criterion as BKTAU in _readBackScreen().
	const uint32_t addr = (((lctau & (vramBig ? 0x7 : 0x3)) << 16) | lctal) * 2;
	const int mask = (colorMode == 1) ? 0x7FF : 0x3FF;
	// Ratio of the LNCL as second image (CCRLB LCCCRT, bits 4-0). Its bit in CCCTL is
	// LCCCEN (bit 5), same as the rest of the layers in _configCommon().
	const uint8_t alpha = this->_alphaOfRatio(0x20, this->_r(0x10E) & 0x1F);

	// The coefficient data of RBG0/RBG1 can carry its own line colour per pixel (RxKLCE): the
	// colour RAM addresses are kept with the colours, and _renderRBG() puts the coefficient's 7
	// bits in them (#26).
	if(lctau & 0x8000)                          // LCCLMD: one color per line
	{
		std::vector<std::array<int, 3>> lines;
		std::vector<int> cram;
		for(int j = 0; j < this->height; j++)
		{
			cram.push_back(this->_vw(addr + j * 2) & mask);
			lines.push_back(this->colorFromCram(cram.back(), colorMode));
		}
		LineScreen ls;
		ls.address = addr;
		ls.color = lines[0];
		ls.lines = lines;
		ls.alpha = alpha;
		ls.cram = cram;
		ls.cramMask = mask;
		ls.colorMode = colorMode;
		return ls;
	}
	LineScreen ls;
	ls.address = addr;
	ls.color = this->colorFromCram(this->_vw(addr) & mask, colorMode);
	ls.lines = {}; // null in JS
	ls.alpha = alpha;
	ls.cram = { this->_vw(addr) & mask };
	ls.cramMask = mask;
	ls.colorMode = colorMode;
	return ls;
}

// #51: render() draws this->height lines and reads lines[j] of the back screen and line color screen tables for
// each of them, so a table must hold one entry per line drawn (Figures 7.2 and 7.4, pp.173-175). configFromRegisters()
// configures the resolution before it reads them; a cfg whose table has another length was read before TVMD changed
// the height (TVMD written between that read and this draw): the table is read again from VRAM and the registers as
// they are now, the same read for the height drawn, rather than drawing lines that have no entry. A single colour
// table (no lines) has nothing per line and stays.
//ok, 28-11-2026
void Vdp2::_fitLineTables(Vdp2Config* cfg)
{
	const size_t lines = static_cast<size_t>(this->height);
	const bool backStale = !cfg->bs.lines.empty() && cfg->bs.lines.size() != lines;
	const bool lineColorStale = !cfg->lncl.lines.empty() && cfg->lncl.lines.size() != lines;
	if(!backStale && !lineColorStale) return;
	const int colorMode = (this->_r(VDP2_REG_RAMCTL) >> VDP2_RAMCTL_CRMD_SHIFT) & VDP2_RAMCTL_CRMD_MASK;
	const bool vramBig = (this->_r(VDP2_REG_VRSIZE) & VDP2_VRSIZE_VRAMSZ) != 0;
	if(backStale) cfg->bs = this->_readBackScreen(colorMode, vramBig);
	if(lineColorStale) cfg->lncl = this->_readLineScreen(colorMode, vramBig);
}
// ==== chunk vdp2_04 ====
void Vdp2::_readZoom(LayerConfig& layer, int regX, int regY)
{
	layer.coordincx = (this->_rl(regX) & 0x7FF00) / 65536.0;
	layer.coordincy = (this->_rl(regY) & 0x7FF00) / 65536.0;
}

// ReadPlaneSize: plane size (in pages) according to the 2 PLSZ bits.
void Vdp2::_readSizePlane(LayerConfig& layer, int reg)
{
	switch(reg & 0x3)
	{
		case 1:
			layer.planew = 2; layer.planew_bits = 1;
			layer.planeh = 1; layer.planeh_bits = 0;
			break;
		case 3:
			layer.planew = layer.planeh = 2;
			layer.planew_bits = layer.planeh_bits = 1;
			break;
		default:                                // 0 and 2
			layer.planew = layer.planeh = 1;
			layer.planew_bits = layer.planeh_bits = 0;
			break;
	}
}

// ReadPatternData: format of the pattern-name table (PNCNx).
void Vdp2::_readPatternData(LayerConfig& layer, int pnc, int chctlwh)
{
	layer.patterndatasize = (pnc & 0x8000) ? 1 : 2;          // 1 or 2 words per cell
	layer.patterndatasize_bits = (pnc & 0x8000) ? 0 : 1;
	layer.patternwh = chctlwh ? 2 : 1;                        // 16x16 or 8x8 cell
	layer.patternwh_bits = chctlwh ? 1 : 0;
	layer.pagewh_bits = 6 - layer.patternwh_bits;              // 6 (8x8) or 5 (16x16)
	layer.supplementdata = pnc & 0x3FF;
	layer.auxmode = (pnc & 0x4000) >> 14;
}

// ReadBitmapSize: bitmap dimensions according to bits of CHCTLA/B.
void Vdp2::_readSizeBitmap(LayerConfig& layer, int bm, int mask)
{
	switch(bm & mask)
	{
		case 0: layer.cellw = 512;  layer.cellh = 256;  break;
		case 1: layer.cellw = 512;  layer.cellh = 512;  break;
		case 2: layer.cellw = 1024; layer.cellh = 256;  break;
		case 3: layer.cellw = 1024; layer.cellh = 512;  break;
	}
	// SetupScreenVars uses the bitmap dimensions as screen masks.
	layer.xmask = layer.cellw - 1;
	layer.ymask = layer.cellh - 1;
}

// CalcPlaneAddr: base address (in VRAM bytes) of a plane from the
// value of its map register. Yabause always uses the large VRSIZE branch.
uint32_t Vdp2::_calcPlaneAddr(const LayerConfig& layer, int tmp)
{
	const int deca = layer.planeh + layer.planew - 2;
	const int multi = layer.planeh * layer.planew;
	if(layer.patterndatasize == 1)
	{
		if(layer.patternwh == 1)
			return ((tmp & 0x3F) >> deca) * (multi * 0x2000);
		return (tmp >> deca) * (multi * 0x800);
	}
	if(layer.patternwh == 1)
		return ((tmp & 0x1F) >> deca) * (multi * 0x4000);
	return ((tmp & 0x7F) >> deca) * (multi * 0x1000);
}

// Computes the derived screen variables (SetupScreenVars) for a tile
// layer: plane/screen masks used when mapping coordinates.
void Vdp2::_prepareLayerTile(LayerConfig& layer)
{
	layer.planepixelwidth_bits = 8 + layer.planew;            // 9 (1 page) or 10 (2)
	layer.planepixelwidth_mask = (1 << layer.planepixelwidth_bits) - 1;
	layer.planepixelheight_bits = 8 + layer.planeh;
	layer.planepixelheight_mask = (1 << layer.planepixelheight_bits) - 1;
	const int screenwidth = layer.mapwh * layer.planew * 512;
	const int screenheight = layer.mapwh * layer.planeh * 512;
	layer.xmask = screenwidth - 1;
	layer.ymask = screenheight - 1;
}

// Builds the plane address table (GeneratePlaneAddrTable). 'regs'
// is the list of map register values (MPABNx/MPCDNx or the 8 for
// rotation), each one contributes 2 entries (low and high byte). 'offset' comes from
// MPOFN/MPOFR.
std::vector<uint32_t> Vdp2::_planesTable(const LayerConfig& layer, int offset, const std::vector<int>& regs)
{
	std::vector<uint32_t> tbl;
	const int total = layer.mapwh * layer.mapwh;
	for(int i = 0; i < total; i++)
	{
		const int w = regs[i >> 1];
		const int tmp = offset | ((i & 1) ? (w >> 8) : (w & 0xFF));
		tbl.push_back(this->_calcPlaneAddr(layer, tmp));
	}
	return tbl;
}

// --- Configuration of each scroll layer (NBG0-3) ---

Vdp2::LayerConfig Vdp2::_configNBG0(int colorMode, bool vramBig)
{
	const int chctla = this->_r(0x28);
	LayerConfig layer;
	layer.type = "nbg"; layer.order = 3;
	layer.priority = this->_r(0xF8) & 0x7;                     // PRINA bits 0-2
	layer.colornumber = (chctla & 0x70) >> 4;                  // CHCTLA N0CHCN
	layer.offsetCram = (this->_r(0xE4) & 0x7) << 8;            // CRAOFA
	layer.transparency = !(this->_r(0x20) & 0x100);            // BGON N0TPON
	layer.colorMode = colorMode; layer.vramBig = vramBig;
	// SCROLL WITH ITS FRACTIONAL PART (sub-pixel). The hardware splits the value across
	// TWO registers: SCXIN0 (0x70) carries the integer in bits
	// 10-0 and SCXDN0 (0x72) the fraction in bits 15-8 -8 bits, i.e. 1/256 of a
	// pixel-; bits 7-0 of that second register do not exist.
	// We read ONLY the integer, which is like having the sub-pixel always at 0.
	//
	// ⚠ Where it DOES show and where it does NOT, so as not to over-read it: with increment 1 (no
	// zoom) not a single pixel changes, because sampling does floor(scroll + x) and adding
	// a fraction smaller than 1 to an integer does not move the floor. What changes is the
	// PHASE when the layer is ZOOMED (ZMXN != 1) or with line scroll, which is
	// exactly where the hardware shows the smooth movement. That is why the zoom was already
	// fractional (_readZoom) and this was not: half of the math was missing.
	layer.scrollX = (this->_r(0x70) & 0x7FF) + ((this->_r(0x72) >> 8) & 0xFF) / 256.0;   // SCXIN0 + SCXDN0
	layer.scrollY = (this->_r(0x74) & 0x7FF) + ((this->_r(0x76) >> 8) & 0xFF) / 256.0;    // SCYIN0 + SCYDN0

	if(chctla & 0x2)                                        // N0BMEN: bitmap
	{
		layer.bitmap = true;
		this->_readSizeBitmap(layer, chctla >> 2, 0x3);        // N0BMSZ
		layer.charBase = (this->_r(0x3C) & 0x7) * 0x20000;    // MPOFN
		layer.paladdr = (this->_r(0x2C) & 0x7) << 8;          // BMPNA
		layer.bmSpecPr = (this->_r(VDP2_REG_BMPNA) & VDP2_BMP_SPR) != 0;   // N0BMPR, N0BMCC (p.111, #97)
		layer.bmSpecCc = (this->_r(VDP2_REG_BMPNA) & VDP2_BMP_SCC) != 0;
	}
	else
	{
		layer.bitmap = false;
		layer.mapwh = 2;
		this->_readSizePlane(layer, this->_r(0x3A));            // PLSZ N0PLSZ
		this->_readPatternData(layer, this->_r(0x30), chctla & 0x1);   // PNCN0, N0CHSZ
		this->_prepareLayerTile(layer);
		const int offset = (this->_r(0x3C) & 0x7) << 6;          // MPOFN N0MP
		layer.planetbl = this->_planesTable(layer, offset,
			{ this->_r(0x40), this->_r(0x42) });              // MPABN0, MPCDN0
	}

	this->_configCommon(layer, 0x1, this->_r(0x108) & 0x1F, this->_r(0xD0));   // CCRNA, WCTLA
	this->_readZoom(layer, 0x78, 0x7C);                       // ZMXN0, ZMYN0
	this->_readLineScroll(layer, this->_r(0x9A) & 0xFF, this->_rl(0xA0));     // SCRCTL, LSTA0
	this->_readVerticalCellScroll(layer, true);
	return layer;
}

Vdp2::LayerConfig Vdp2::_configNBG1(int colorMode, bool vramBig)
{
	const int chctla = this->_r(0x28);
	LayerConfig layer;
	layer.type = "nbg"; layer.order = 2;
	layer.priority = (this->_r(0xF8) >> 8) & 0x7;              // PRINA bits 8-10
	layer.colornumber = (chctla & 0x3000) >> 12;               // N1CHCN
	layer.offsetCram = (this->_r(0xE4) & 0x70) << 4;           // CRAOFA
	layer.transparency = !(this->_r(0x20) & 0x200);            // N1TPON
	layer.colorMode = colorMode; layer.vramBig = vramBig;
	// Same as NBG0: integer + 8-bit fraction. See the note in _configNBG0.
	layer.scrollX = (this->_r(0x80) & 0x7FF) + ((this->_r(0x82) >> 8) & 0xFF) / 256.0;   // SCXIN1 + SCXDN1
	layer.scrollY = (this->_r(0x84) & 0x7FF) + ((this->_r(0x86) >> 8) & 0xFF) / 256.0;    // SCYIN1 + SCYDN1

	if(chctla & 0x200)                                      // N1BMEN
	{
		layer.bitmap = true;
		this->_readSizeBitmap(layer, chctla >> 10, 0x3);       // N1BMSZ
		layer.charBase = ((this->_r(0x3C) & 0x70) >> 4) * 0x20000;
		layer.paladdr = this->_r(0x2C) & 0x700;               // BMPNA
		layer.bmSpecPr = ((this->_r(VDP2_REG_BMPNA) >> VDP2_BMP_NBG1_SHIFT) & VDP2_BMP_SPR) != 0;   // N1BMPR, N1BMCC (p.111, #97)
		layer.bmSpecCc = ((this->_r(VDP2_REG_BMPNA) >> VDP2_BMP_NBG1_SHIFT) & VDP2_BMP_SCC) != 0;
	}
	else
	{
		layer.bitmap = false;
		layer.mapwh = 2;
		this->_readSizePlane(layer, this->_r(0x3A) >> 2);       // PLSZ N1PLSZ
		this->_readPatternData(layer, this->_r(0x32), chctla & 0x100);  // PNCN1, N1CHSZ
		this->_prepareLayerTile(layer);
		const int offset = (this->_r(0x3C) & 0x70) << 2;         // MPOFN N1MP
		layer.planetbl = this->_planesTable(layer, offset,
			{ this->_r(0x44), this->_r(0x46) });              // MPABN1, MPCDN1
	}

	this->_configCommon(layer, 0x2, (this->_r(0x108) >> 8) & 0x1F, this->_r(0xD0) >> 8);
	this->_readZoom(layer, 0x88, 0x8C);                       // ZMXN1, ZMYN1
	this->_readLineScroll(layer, this->_r(0x9A) >> 8, this->_rl(0xA4));       // SCRCTL, LSTA1
	this->_readVerticalCellScroll(layer, false);
	return layer;
}

Vdp2::LayerConfig Vdp2::_configNBG2(int colorMode, bool vramBig)
{
	const int chctlb = this->_r(0x2A);
	LayerConfig layer;
	layer.type = "nbg"; layer.order = 1; layer.bitmap = false;
	layer.priority = this->_r(0xFA) & 0x7;                     // PRINB bits 0-2
	layer.colornumber = (chctlb & 0x2) >> 1;                   // N2CHCN (16/256 only)
	layer.offsetCram = this->_r(0xE4) & 0x700;                 // CRAOFA
	layer.transparency = !(this->_r(0x20) & 0x400);            // N2TPON
	layer.colorMode = colorMode; layer.vramBig = vramBig;
	layer.mapwh = 2;
	layer.scrollX = this->_r(0x90) & 0x7FF;                     // SCXN2
	layer.scrollY = this->_r(0x92) & 0x7FF;                     // SCYN2
	this->_readSizePlane(layer, this->_r(0x3A) >> 4);           // PLSZ N2PLSZ
	this->_readPatternData(layer, this->_r(0x34), chctlb & 0x1);   // PNCN2, N2CHSZ
	this->_prepareLayerTile(layer);
	const int offset = (this->_r(0x3C) & 0x700) >> 2;            // MPOFN N2MP
	layer.planetbl = this->_planesTable(layer, offset,
		{ this->_r(0x48), this->_r(0x4A) });                  // MPABN2, MPCDN2

	this->_configCommon(layer, 0x4, this->_r(0x10A) & 0x1F, this->_r(0xD2));   // CCRNB, WCTLB
	return layer;                                            // NBG2/NBG3 have no zoom
}

Vdp2::LayerConfig Vdp2::_configNBG3(int colorMode, bool vramBig)
{
	const int chctlb = this->_r(0x2A);
	LayerConfig layer;
	layer.type = "nbg"; layer.order = 0; layer.bitmap = false;
	layer.priority = (this->_r(0xFA) >> 8) & 0x7;              // PRINB bits 8-10
	layer.colornumber = (chctlb & 0x20) >> 5;                  // N3CHCN (16/256 only)
	layer.offsetCram = (this->_r(0xE4) & 0x7000) >> 4;         // CRAOFA
	layer.transparency = !(this->_r(0x20) & 0x800);            // N3TPON
	layer.colorMode = colorMode; layer.vramBig = vramBig;
	layer.mapwh = 2;
	layer.scrollX = this->_r(0x94) & 0x7FF;                     // SCXN3
	layer.scrollY = this->_r(0x96) & 0x7FF;                     // SCYN3
	this->_readSizePlane(layer, this->_r(0x3A) >> 6);           // PLSZ N3PLSZ
	this->_readPatternData(layer, this->_r(0x36), chctlb & 0x10);  // PNCN3, N3CHSZ
	this->_prepareLayerTile(layer);
	const int offset = (this->_r(0x3C) & 0x7000) >> 6;           // MPOFN N3MP
	layer.planetbl = this->_planesTable(layer, offset,
		{ this->_r(0x4C), this->_r(0x4E) });                  // MPABN3, MPCDN3

	this->_configCommon(layer, 0x8, (this->_r(0x10A) >> 8) & 0x1F, this->_r(0xD2) >> 8);
	return layer;
}

// Plane table of a rotated background. 'which' = 0 (parameter A: MPOFR bits 0-2
// and MPABRA..MPOPRA) or 1 (parameter B: MPOFR bits 4-6 and MPABRB..MPOPRB).
// ==== chunk vdp2_05 ====
std::vector<uint32_t> Vdp2::_tablePlanesRot(const LayerConfig& layer, int which)
{
	const uint16_t mpofr = this->_r(0x3E);
	const int offset = (which == 0) ? ((mpofr & 0x7) << 6) : ((mpofr & 0x70) << 2);
	const int baseReg = (which == 0) ? 0x50 : 0x60;
	std::vector<int> regs;
	for(int k = 0; k < 8; k++) regs.push_back(this->_r(baseReg + k * 2));
	return this->_planesTable(layer, offset, regs);
}

Vdp2::LayerConfig Vdp2::_configRBG0(int colorMode, bool vramBig)
{
	const uint16_t chctlb = this->_r(0x2A);
	LayerConfig layer;
	layer.type = "rbg"; layer.order = 4;
	layer.priority = this->_r(0xFC) & 0x7;                     // PRIR
	layer.colornumber = (chctlb & 0x7000) >> 12;               // R0CHCN
	layer.offsetCram = (this->_r(0xE6) & 0x7) << 8;            // CRAOFB
	layer.transparency = !(this->_r(0x20) & 0x1000);           // R0TPON
	layer.colorMode = colorMode; layer.vramBig = vramBig;

	// RPMD: 0 = parameter A, 1 = parameter B, 2 = A/B according to the msb of the
	// coefficient, 3 = A/B according to the rotation parameter window.
	const int rpmd = this->_r(0xB0) & 0x3;
	const int which = (rpmd == 1) ? 1 : 0;
	layer.rotMode = (rpmd < 2) ? 0 : (rpmd - 1);             // 0 = simple, 1 = coef, 2 = window
	layer.rot = this->_readTableRotation(which);
	if(layer.rotMode) layer.rot2 = this->_readTableRotation(1 - which);

	if(chctlb & 0x200)                                      // R0BMEN
	{
		layer.bitmap = true;
		this->_readSizeBitmap(layer, chctlb >> 10, 0x1);       // R0BMSZ
		// MPOFR (18003EH): each parameter's bitmap has its own address, RAMP8-6 in bits 2-0 and RBMP8-6 in bits 6-4, in
		// units of 20000H (ST-058-R2, map offset register). RPMD 2 and 3 take A's and hold B's beside it (#381).
		//? Not measured on a console with the two different, in RPMD 2 or 3.
		const uint32_t addressA = (this->_r(0x3E) & 0x7) * 0x20000, addressB = (this->_r(0x3E) & 0x70) * 0x2000;
		layer.charBase = (which == 0) ? addressA : addressB;
		layer.charBaseB = addressB;
		layer.paladdr = (this->_r(0x2E) & 0x7) << 8;          // BMPNB
		layer.bmSpecPr = (this->_r(VDP2_REG_BMPNB) & VDP2_BMP_SPR) != 0;   // R0BMPR, R0BMCC (p.111, #97)
		layer.bmSpecCc = (this->_r(VDP2_REG_BMPNB) & VDP2_BMP_SCC) != 0;
	}
	else
	{
		layer.bitmap = false;
		layer.mapwh = 4;
		// PLSZ (18003AH): RAPLSZ is bits 9-8 and RBPLSZ bits 13-12, each parameter's own plane size (ST-058-R2 p.80),
		// which its plane addresses, its map's limits and so its screen-over go by (#379).
		//? Not measured on a console with the two different, in RPMD 2 or 3.
		this->_readSizePlane(layer, this->_r(0x3A) >> (which == 0 ? 8 : 12));
		this->_readPatternData(layer, this->_r(0x38), chctlb & 0x100);   // PNCR, R0CHSZ
		this->_prepareLayerTile(layer);
		layer.planetbl = this->_tablePlanesRot(layer, which);
		if(layer.rotMode)
		{
			// RPMD 2 and 3 take A first, so the other parameter is B
			LayerConfig b = layer;
			this->_readSizePlane(b, this->_r(0x3A) >> 12);
			this->_prepareLayerTile(b);
			layer.sizeB = b;
			layer.planetbl2 = this->_tablePlanesRot(b, 1 - which);
		}
	}

	this->_configCommon(layer, 0x10, this->_r(0x10C) & 0x1F, this->_r(0xD4));  // CCRR, WCTLC
	return layer;
}

Vdp2::LayerConfig Vdp2::_configRBG1(int colorMode, bool vramBig)
{
	const uint16_t chctla = this->_r(0x28);
	LayerConfig layer;
	layer.type = "rbg"; layer.order = 3; layer.rotMode = 0;
	layer.priority = this->_r(0xF8) & 0x7;                     // PRINA bits 0-2
	layer.colornumber = (chctla & 0x70) >> 4;                  // N0CHCN
	layer.offsetCram = (this->_r(0xE4) & 0x7) << 8;            // CRAOFA
	layer.transparency = !(this->_r(0x20) & 0x100);            // N0TPON
	layer.colorMode = colorMode; layer.vramBig = vramBig;

	layer.rot = this->_readTableRotation(1);                  // always parameter B

	if(chctla & 0x2)                                        // N0BMEN
	{
		layer.bitmap = true;
		this->_readSizeBitmap(layer, chctla >> 2, 0x3);        // N0BMSZ
		layer.charBase = (this->_r(0x3E) & 0x70) * 0x2000;    // MPOFR parameter B
		layer.paladdr = (this->_r(0x2C) & 0x7) << 8;          // BMPNA
		layer.bmSpecPr = (this->_r(VDP2_REG_BMPNA) & VDP2_BMP_SPR) != 0;   // N0BMPR, N0BMCC (p.111, #97)
		layer.bmSpecCc = (this->_r(VDP2_REG_BMPNA) & VDP2_BMP_SCC) != 0;
	}
	else
	{
		layer.bitmap = false;
		layer.mapwh = 4;
		this->_readSizePlane(layer, this->_r(0x3A) >> 12);      // PLSZ parameter B
		this->_readPatternData(layer, this->_r(0x30), chctla & 0x1);   // PNCN0, N0CHSZ
		this->_prepareLayerTile(layer);
		layer.planetbl = this->_tablePlanesRot(layer, 1);
	}

	this->_configCommon(layer, 0x1, this->_r(0x108) & 0x1F, this->_r(0xD0));   // CCRNA, WCTLA
	return layer;
}

// #26, from the VDP2 User's Manual ST-058-R2.
// RPRCTL (1800B2H; section 6.3, p.157): whether Xst, Yst and KAst are read again on a line, bits 0, 1
// and 2 for rotation parameter A and the same bits 8 up for parameter B.
#define VDP2_REG_RPRCTL 0xB2
#define VDP2_RPRCTL_XSTRE 0x1
#define VDP2_RPRCTL_YSTRE 0x2
#define VDP2_RPRCTL_KASTRE 0x4
#define VDP2_RPRCTL_B_SHIFT 8
// KTCTL (1800B4H; section 6.4, p.168): RAKLCE bit 4, RBKLCE bit 12, the line colour screen data in
// the coefficient data is used
#define VDP2_KTCTL_KLCE 0x10
#define VDP2_KTCTL_B_SHIFT 8
// the coefficient table's place in color RAM with CRKTE: the latter half, 100800H-100FFFH (6.4, p.163)
#define VDP2_CRAM_COEF_BASE 0x800
#define VDP2_CRAM_COEF_MASK 0x7FF
// the screen-over pattern names OVPNRA (1800B8H) and OVPNRB (1800BAH) (section 4.10, p.115)
#define VDP2_REG_OVPNRA 0xB8
#define VDP2_REG_OVPNRB 0xBA
// PLSZ RxOVR (18003AH bits 11-10 for A, 15-14 for B; p.81 and section 4.10, p.115): 1 = past the display area, the
// screen-over pattern name register's character repeats, in cell format only
#define VDP2_OVER_PATTERN 1
// a 2-word coefficient carries a 7-bit line colour screen data in bits 30-24, in every coefficient
// data mode; a 1-word one has none (Figure 6.7, p.165)
#define VDP2_COEF_LC_SHIFT 24
#define VDP2_COEF_LC_MASK 0x7F
// the line colour table holds an 11-bit colour RAM address (Figure 7.3, p.173); the coefficient's 7
// bits take its low 7 and the table keeps bits 10-7 (see _renderRBG for where that comes from)
#define VDP2_LNCL_HIGH_MASK 0x780
// BGON (180020H; section 4.1, p.48): R0ON bit 4, R1ON bit 5
#define VDP2_BGON_ROTATION 0x30
// TVMD LSMD (180000H bits 7-6, TV screen mode register; p.16): 3 = double-density interlace, as render() tests it
#define VDP2_TVMD_LSMD_DOUBLE 3
// TVSTAT (180004H) ODD, bit 1: the field being scanned is the odd one (p.22)
#define VDP2_TVSTAT_ODD 0x0002

Vdp2::LayerConfig::RotationParams Vdp2::_readTableRotation(int which)
{
	const uint32_t resp = this->_rl(0xBC);
	uint32_t addr = (resp << 1);
	const uint16_t ktctl = this->_r(0xB4);
	const uint16_t plsz = this->_r(0x3A);
	LayerConfig::RotationParams rot;
	rot.msb = 0;
	rot.which = which;
	if(which == 0)
	{
		addr &= 0x000FFF7C;
		rot.coefenab = (ktctl & 0x1) != 0;
		rot.screenover = (plsz >> 10) & 0x3;
		rot.overPattern = this->_r(VDP2_REG_OVPNRA);
		rot.klce = (ktctl & VDP2_KTCTL_KLCE) != 0;
	}
	else
	{
		addr = (addr & 0x000FFFFC) | 0x00000080;
		rot.coefenab = (ktctl & 0x100) != 0;
		rot.screenover = (plsz >> 14) & 0x3;
		rot.overPattern = this->_r(VDP2_REG_OVPNRB);
		rot.klce = (ktctl & (VDP2_KTCTL_KLCE << VDP2_KTCTL_B_SHIFT)) != 0;
	}

	// Sign extension of a value with mask 'mask' and sign bit 'sb'.
	auto sx = [](int32_t i, uint32_t mask, uint32_t sb) -> int32_t {
		int32_t v = i & static_cast<int32_t>(mask);
		if(i & static_cast<int32_t>(sb)) v |= static_cast<int32_t>(~(mask | (mask - 1)) & 0xFFFFFFFF);   // high bits to 1
		return v;                                        // interpret as int32
	};

	// The VDP2 reads this table on every line (section 6.1, p.146-147: it fetches per line every parameter
	// from the rotation parameter table in VRAM; section 6.3, p.151). latchRotationLine() calls
	// this at each display line's HBlank-IN and _renderRBG() uses what each line read, with RPRCTL
	// (Xst, Yst, KAst) applied there. Called from configFromRegisters() it is the frame-end read, which
	// is what the lines get when none was latched (#26).
	uint32_t i;
	i = this->_vl(addr); rot.Xst = sx(static_cast<int32_t>(i), 0x1FFFFFC0, 0x10000000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.Yst = sx(static_cast<int32_t>(i), 0x1FFFFFC0, 0x10000000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.Zst = sx(static_cast<int32_t>(i), 0x1FFFFFC0, 0x10000000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.deltaXst = sx(static_cast<int32_t>(i), 0x0007FFC0, 0x00040000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.deltaYst = sx(static_cast<int32_t>(i), 0x0007FFC0, 0x00040000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.deltaX = sx(static_cast<int32_t>(i), 0x0007FFC0, 0x00040000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.deltaY = sx(static_cast<int32_t>(i), 0x0007FFC0, 0x00040000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.A = sx(static_cast<int32_t>(i), 0x000FFFC0, 0x00080000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.B = sx(static_cast<int32_t>(i), 0x000FFFC0, 0x00080000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.C = sx(static_cast<int32_t>(i), 0x000FFFC0, 0x00080000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.D = sx(static_cast<int32_t>(i), 0x000FFFC0, 0x00080000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.E = sx(static_cast<int32_t>(i), 0x000FFFC0, 0x00080000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.F = sx(static_cast<int32_t>(i), 0x000FFFC0, 0x00080000) / 65536.0; addr += 4;

	// Px/Py/Pz, Cx/Cy/Cz are signed 14-bit integers (unscaled).
	auto sxw = [](uint16_t w) -> int32_t { int32_t v = w & 0x3FFF; if(w & 0x2000) v |= 0xFFFFC000; return v; };
	i = this->_vw(addr); rot.Px = sxw(static_cast<uint16_t>(i)); addr += 2;
	i = this->_vw(addr); rot.Py = sxw(static_cast<uint16_t>(i)); addr += 2;
	i = this->_vw(addr); rot.Pz = sxw(static_cast<uint16_t>(i)); addr += 4;
	i = this->_vw(addr); rot.Cx = sxw(static_cast<uint16_t>(i)); addr += 2;
	i = this->_vw(addr); rot.Cy = sxw(static_cast<uint16_t>(i)); addr += 2;
	i = this->_vw(addr); rot.Cz = sxw(static_cast<uint16_t>(i)); addr += 4;

	i = this->_vl(addr); rot.Mx = sx(static_cast<int32_t>(i), 0x3FFFFFC0, 0x20000000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.My = sx(static_cast<int32_t>(i), 0x3FFFFFC0, 0x20000000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.kx = sx(static_cast<int32_t>(i), 0x00FFFFFF, 0x00800000) / 65536.0; addr += 4;
	i = this->_vl(addr); rot.ky = sx(static_cast<int32_t>(i), 0x00FFFFFF, 0x00800000) / 65536.0; addr += 4;

	if(rot.coefenab)
	{
		i = this->_vl(addr); rot.KAst = static_cast<uint32_t>(i & 0xFFFFFFC0); rot.KAst /= 65536; addr += 4;
		i = this->_vl(addr); rot.deltaKAst = sx(static_cast<int32_t>(i), 0x03FFFFC0, 0x02000000) / 65536.0; addr += 4;
		i = this->_vl(addr); rot.deltaKAx = sx(static_cast<int32_t>(i), 0x03FFFFC0, 0x02000000) / 65536.0; addr += 4;
		const uint16_t ktaof = this->_r(0xB6);
		const uint16_t ramctl = this->_r(VDP2_REG_RAMCTL);
		rot.coefInCram = (ramctl & VDP2_RAMCTL_CRKTE) != 0;
		// A table read per dot is in colour RAM or in a bank RDBS gives to the coefficients (ST-058-R2 6.4, p.163:
		// "at least 1 bank" must be selected; p.149: with no dot reads there is no need to). With neither it is read
		// per line, and delta KAx moves nothing: Sonic R leaves -410 there with no coefficient bank (#194).
		//? The manual doesn't say in words what such a delta KAx does; not measured on a console.
		bool coefBank = false;
		for(int b = 0; b < CYC_BANKS; b++)
		{
			const bool second = b == CYC_BANK_A1 || b == CYC_BANK_B1;
			const int split = (b == CYC_BANK_A0 || b == CYC_BANK_A1) ? CYC_RAMCTL_VRAMD : CYC_RAMCTL_VRBMD;
			if(second && !(ramctl & split)) continue;   // the A1 / B1 bits are ignored (p. 40)
			coefBank |= ((ramctl >> (b * CYC_RAMCTL_RDBS_BITS)) & CYC_RAMCTL_RDBS_MASK) == VDP2_RDBS_COEFFICIENT;
		}
		if(!coefBank && !rot.coefInCram) rot.deltaKAx = 0;
		if(which == 0)
		{
			rot.coefdatasize = (ktctl & 0x2) ? 2 : 4;
			rot.coeftbladdr = ((ktaof & 0x7) * 0x10000 + static_cast<int32_t>(rot.KAst)) * rot.coefdatasize;
			rot.coefmode = (ktctl >> 2) & 0x3;
		}
		else
		{
			rot.coefdatasize = (ktctl & 0x200) ? 2 : 4;
			rot.coeftbladdr = (((ktaof >> 8) & 0x7) * 0x10000 + static_cast<int32_t>(rot.KAst)) * rot.coefdatasize;
			rot.coefmode = (ktctl >> 10) & 0x3;
		}
	}
	return rot;
}

// #26. The frame starts (VBlank-IN): no line of it has read the rotation tables yet. What the last frame's lines read
// is kept for the other field of double-density interlace (#360).
//ok, 22-11-2026
void Vdp2::rotationFrameStart()
{
	this->_rotLatchBefore.swap(this->_rotLatch);
	for(RotationLatch& lt : this->_rotLatch) lt.valid = false;
	this->lineRegistersBefore.swap(this->lineRegisters);
	this->lineRegisters.clear();
}

// #339. The registers display line `line` is drawn with: the bank as it is at that line's HBlank-IN, the point the
// rotation tables are read at too, so what a program writes from timer 0 or an HBlank-IN interrupt shows from the
// next line. Kept only when it differs from the line above's.
//? When the chip takes each register isn't in ST-058-R2 one by one, nor measured: some may be taken only at the V
//? blank, or later in the line than here. All of them are taken line by line, TVMD apart (the frame's end).
// VRAM and colour RAM are taken at the same point (SystemBus::beamLineBegins, #359).
void Vdp2::latchRegisterLine(int line)
{
	if(line < 0 || (line > 0 && this->lineRegisters.empty())) return;
	const uint8_t* now = this->bus->vdp2Regs.data() + VDP2_LINE_REGS_FIRST;
	if(line == 0)
	{
		this->lineRegisters.clear();
		// #360: in double density the V counter's line is 2 x V + VCT0, and VCT0 is 0 in the odd field (ST-058-R2,
		// VCNT), which TVSTAT's ODD names (p.22): the odd field scans the picture's lines 0, 2, 4...
		//? Not measured on a console, nor which field comes first (SystemBus::vblankOut).
		this->lineField = (this->bus->tvstat & VDP2_TVSTAT_ODD) ? 0 : 1;
	}
	else if(!std::memcmp(this->lineRegisters.back().regs.data(), now, VDP2_LINE_REGS_END - VDP2_LINE_REGS_FIRST)) return;
	this->lineRegisters.push_back({line, {}});
	std::memcpy(this->lineRegisters.back().regs.data(), now, VDP2_LINE_REGS_END - VDP2_LINE_REGS_FIRST);
}

// #26. The VDP2 reads the rotation parameter tables for display line `line`: both tables and RPRCTL,
// as they are in VRAM and the registers now. The headless calls it at that line's HBlank-IN, so a
// table the program changes between lines reaches the lines below the change, as the manual's
// per-line read does (p.146-147, p.151).
//? The exact point of the line where the chip reads the table is not in the manual; HBlank-IN,
//? before the line's pixels, is the choice, and something an HBlank-IN interrupt or DMA writes
//? lands on the next line. The console can settle it.
//ok, 22-11-2026
void Vdp2::latchRotationLine(int line)
{
	if(line < 0) return;
	// only with RBG0 or RBG1 on: the frame of a game without rotation pays nothing
	if(!(this->_r(0x20) & VDP2_BGON_ROTATION)) return;
	if(static_cast<int>(this->_rotLatch.size()) <= line) this->_rotLatch.resize(line + 1);
	RotationLatch& lt = this->_rotLatch[line];
	lt.rprctl = this->_r(VDP2_REG_RPRCTL);
	lt.p[0] = this->_readTableRotation(0);
	lt.p[1] = this->_readTableRotation(1);
	lt.valid = true;
}

// #26. The parameters of every display line, from what each line read (latchRotationLine). Every
// field is the line's own read, except the three RPRCTL governs: Xst, Yst and KAst are where the
// screen and the coefficient table start, the lines below add delta Xst, delta Yst and delta KAst
// to them (Xsp's formula, p.146: Xst + delta Xst x Vcnt), and a line whose RxXSTRE, RxYSTRE or
// RxKASTRE is 1 reads that start again and the lines below add from there (p.157: "Selected
// parameters are read for that line"). The first line always reads them: it is the screen's start.
// With the table unchanged and RPRCTL 0 the sums are the frame-end read's Xst + delta Xst x j, bit for
// bit: both are multiples of 2^-10 far inside a double's 53 bits.
//? The manual gives RPRCTL as a setting that holds until rewritten ("cleared to 0" only at power on
//? or reset, p.157), so it is read on every line here. Mednafen (ss/vdp2.c, FetchRotParams) instead
//? clears it after each line's read, so a write reaches one line only, and reloads the three at line 0
//? the same way; until the console says which, the manual's reading is the one taken.
// In double-density interlace a latch is a field's line, two of the picture's: the field this render() draws takes
// this frame's latches when the display scanned it, and the last frame's otherwise (#360), indexed by the field's line
// as Vcnt is (_renderRBG).
//ok, 22-11-2026
bool Vdp2::_rotationRows(std::vector<LayerConfig::RotationParams> rows[2])
{
	const int tvmd = this->_r(0x00);
	const bool doubleDensity = !(tvmd & VDP2_TVMD_HRESO_EXCLUSIVE) && ((tvmd >> 6) & 0x3) == VDP2_TVMD_LSMD_DOUBLE;
	const int lines = this->height >> (doubleDensity ? 1 : 0);
	const std::vector<RotationLatch>& latch =
		(doubleDensity && (this->_fieldStart & 1) != this->lineField) ? this->_rotLatchBefore : this->_rotLatch;
	if(static_cast<int>(latch.size()) < lines) return false;
	for(int j = 0; j < lines; j++)
		if(!latch[j].valid) return false;

	double accX[2] = {}, accY[2] = {}, kaSum[2] = {};
	uint32_t kaBase[2] = {};
	rows[0].resize(lines);
	rows[1].resize(lines);
	for(int j = 0; j < lines; j++)
	{
		const RotationLatch& lt = latch[j];
		for(int k = 0; k < 2; k++)
		{
			LayerConfig::RotationParams r = lt.p[k];
			const int bits = (lt.rprctl >> (k * VDP2_RPRCTL_B_SHIFT)) & 0x7;
			if(j == 0 || (bits & VDP2_RPRCTL_XSTRE)) accX[k] = r.Xst; else accX[k] += r.deltaXst;
			if(j == 0 || (bits & VDP2_RPRCTL_YSTRE)) accY[k] = r.Yst; else accY[k] += r.deltaYst;
			if(j == 0 || (bits & VDP2_RPRCTL_KASTRE)) { kaBase[k] = r.coeftbladdr; kaSum[k] = 0; }
			else kaSum[k] += r.deltaKAst;
			// _lineRotation() and _coefOfPixel() take the line's start from here, with j's term at 0
			r.Xst = accX[k]; r.deltaXst = 0;
			r.Yst = accY[k]; r.deltaYst = 0;
			r.coeftbladdr = kaBase[k]; r.KAacc = kaSum[k];
			rows[k][j] = r;
		}
	}
	return true;
}

void Vdp2::_renderNBG(const LayerConfig& layer)
{
	WindowState win = this->_prepareWindows(layer.wctl);
	WindowState winCC = this->_prepareWindows(this->_r(0xD6) >> 8);   // WCTLD: color calc window
	LineScrollTables lsTables;
	if(layer.lineScroll) lsTables = this->_tablesLineScroll(layer);
	std::vector<int> vcs = this->_tableVerticalCellScroll(layer);
	const int mzx = layer.mosaicX ? layer.mosaicX : 1;
	// With no windows configured the test always gives the same result: it is evaluated once.
	const int winFixed = this->_noWindows(win) ? this->_testBothWindows(win, 0, 0) : -1;
	const bool ccFixed = this->_noWindows(winCC) ? (this->_testBothWindows(winCC, 0, 0) != 0) : false;
	if(winFixed == 0) return;                   // the whole layer is clipped
	// The table's 11-bit scroll is added to the screen's (Figure 5.4, p. 132; p. 131), and past the display area the
	// screen repeats (p. 114): a cell screen's sum wraps at its map, 1024 dots or 2048 (#194). A bit map's: _scrollLine.
	const int xWrap = layer.bitmap ? VDP2_LS_X_WRAP : layer.xmask;

	for(int j = this->_fieldStart; j < this->_drawEnd(); j += this->_fieldStep)
	{
		const ScrollLine at = this->_scrollLine(layer, lsTables, j);
		const int y = at.y, offsetX = at.offsetX;
		const double incx = at.incx;

		if(win.lineFlags) this->_clipOfLine(win, j);
		if(winCC.lineFlags) this->_clipOfLine(winCC, j);

		for(int i = 0; i < this->width; i++)
		{
			// Layer windows: if they clip, the pixel is not drawn.
			if(winFixed < 0 && !this->_testBothWindows(win, i, j)) continue;

			const int im = (mzx > 1) ? (static_cast<int>(std::floor(static_cast<double>(i) / mzx)) * mzx) : i;
			int x = static_cast<int>(std::floor(static_cast<double>(layer.scrollX) + im * incx)) & layer.xmask;
			if(offsetX) x = (x + offsetX) & xWrap;

			// Vertical cell scroll: one offset per cell column.
			int yy = y;
			if(!vcs.empty()) yy = (yy + vcs[i >> 3]) & 0x1FF;

			std::array<int, 3> color;
			if(layer.bitmap)
			{
				this->_pix.specPr = layer.bmSpecPr; this->_pix.specCc = layer.bmSpecCc;   // BMPNA (p.111, #97)
				color = this->_fetchPixelCell(layer, layer.charBase, x, yy, layer.paladdr, layer.cellw);
			}
			else
				color = this->_pixelTile(layer, layer, x, yy, layer.planetbl);   // vdp2.js:1577
			if(color[0] < 0) continue;

			// Color calculation window: where the window test passes the pixel is
			// blended, where it clips the pixel stays opaque. The "inside/outside" bit
			// of WCTLD is what picks which side gets blended (vidsoft.c).
			const bool makeCC = this->_noWindows(winCC) ? ccFixed : (this->_testBothWindows(winCC, i, j) != 0);
			this->_putPixelLayer(i, j, color, layer, makeCC);
		}
	}
}

// What a line of a scroll screen reads: its line of the map, its horizontal increment and the table's scroll.
Vdp2::ScrollLine Vdp2::_scrollLine(const LayerConfig& layer, const LineScrollTables& lsTables, int j) const
{
	ScrollLine at;
	const int mzy = layer.mosaicY ? layer.mosaicY : 1;
	const double incx0 = (layer.coordincx != 0) ? layer.coordincx : 1.0;
	const double incy = (layer.coordincy != 0) ? layer.coordincy : 1.0;
	const int jm = (mzy > 1) ? (static_cast<int>(std::floor(static_cast<double>(j) / mzy)) * mzy) : j;

	// Vertical scroll: per line (table) or the layer's fixed one, with zoom. Every line of a mosaic block
	// takes its top line's (jm) table entries, so the block is the top-left dot's colour (4.11, p. 117; #66).
	double yf = (layer.lineScroll & 0x2) ? lsTables.y[jm] : (layer.scrollY + incy * jm);
	at.y = static_cast<int>(std::floor(yf)) & layer.ymask;

	at.incx = (layer.lineScroll & 0x4) ? lsTables.zoom[jm] : incx0;
	// The table's horizontal scroll, a whole number added after the plane's mask; a bit map's sum wraps at 1024.
	//? Figure 5.4 (p. 132) gives the table 8 fraction bits and the display area wraps a bit map at its
	//? width (Table 4.12, p. 114), but Street Fighter Alpha's CAPCOM logo (frame 1200, a 512-wide bit map of
	//? 16,770,000 colours, offsets of 64 k) is drawn whole only this way, the reading the native had before
	//? (from Yabause): taking the manual's broke 2,964 of its dots (#63). The console can say.
	at.offsetX = (layer.lineScroll & 0x1) ? static_cast<int>(lsTables.x[jm]) : 0;
	return at;
}

// ==== chunk vdp2_06 ====
Vdp2::LineScrollTables Vdp2::_tablesLineScroll(const LayerConfig& layer)
{
	const int n = ((layer.lineScroll & 1) ? 1 : 0) + ((layer.lineScroll & 2) ? 1 : 0) +
		          ((layer.lineScroll & 4) ? 1 : 0);
	const int size = n * 4;                                  // bytes per entry
	LineScrollTables t;
	t.x.resize(this->height);
	t.y.resize(this->height);
	t.zoom.resize(this->height);

	// The vertical increment, as _renderNBG takes it.
	const double incy = (layer.coordincy != 0) ? layer.coordincy : 1.0;
	for(int j = 0; j < this->height; j++)
	{
		const int k = j / layer.lineInc;
		int32_t a = layer.lineScrollTbl + k * size;
		// The scrolls are 11 integer bits + 8 of fraction (bits 26-8), the increment 3 + 8 (Figure 5.4, p. 132):
		// the vertical one's fraction counts (#63); the horizontal one is taken whole (see _renderNBG).
		if(layer.lineScroll & 0x1)
		{
			t.x[j] = (static_cast<uint32_t>(this->_vl(a)) >> VDP2_LS_X_SHIFT) & VDP2_LS_X_MASK;
			a += 4;
		}
		// A line between two read lines goes on from the read line's vertical scroll by the vertical
		// coordinate increment (p. 137's note; Figure 5.5's, p. 133; #63).
		if(layer.lineScroll & 0x2)
		{
			t.y[j] = ((static_cast<uint32_t>(this->_vl(a)) >> VDP2_LS_SCROLL_SHIFT) & VDP2_LS_SCROLL_MASK) / VDP2_LS_FRACTION +
				layer.scrollY + incy * (j - k * layer.lineInc);
			a += 4;
		}
		if(layer.lineScroll & 0x4) { t.zoom[j] = (static_cast<uint32_t>(this->_vl(a)) & 0x7FF00) / 65536.0; a += 4; }
	}
	return t;
}

// Vertical cell scroll table: one value per cell column of the screen.
// Returns null if the layer does not use it.
// //? on hardware the table is reread at every HBlank; here it is read once per
// //  frame, so if a game rewrites it mid-frame, the change is not seen.
std::vector<int> Vdp2::_tableVerticalCellScroll(const LayerConfig& layer)
{
	if(!layer.vcsc) return {};
	const int n = (this->width >> 3) + 1;
	std::vector<int> t(n);
	for(int c = 0; c < n; c++)
		t[c] = (static_cast<uint32_t>(this->_vl(layer.vcscBase + c * layer.vcscStep + layer.vcscSlot)) >> 16) & 0x7FF;
	return t;
}

// ---------------------------------------------------------------------------
// Render of RBG0/RBG1 (affine rotation). For each screen pixel it computes the
// coordinate in the rotation plane with the A-F matrix (and kx/ky, optionally
// via the coefficient table) and looks up the resulting tile/bitmap.
// With RPMD 2/3 it switches between parameter A and B per pixel.
// ---------------------------------------------------------------------------
void Vdp2::_renderRBG(const LayerConfig& layer)
{
	LayerConfig::RotationParams p = layer.rot;
	LayerConfig::RotationParams p2 = layer.rot2;
	const bool hasP2 = layer.rotMode != 0;
	const int mode = layer.rotMode;             // 0 = simple, 1 = by msb, 2 = by window
	WindowState win = this->_prepareWindows(layer.wctl);
	WindowState winCC = this->_prepareWindows(this->_r(0xD6) >> 8);
	// RPMD 3: the rotation parameter window is the low byte of WCTLD.
	WindowState winRP;
	bool hasWinRP = false;
	if (mode == 2) {
		winRP = this->_prepareWindows(this->_r(0xD6) & 0xFF);
		hasWinRP = true;
	}

	RotationPre pre = this->_preRotation(p);
	RotationPre pre2;
	if(hasP2) pre2 = this->_preRotation(p2);
	const int winFixed = this->_noWindows(win) ? this->_testBothWindows(win, 0, 0) : -1;
	bool ccFixed = false;
	bool ccFixedValid = false;
	if(this->_noWindows(winCC)) { ccFixed = (this->_testBothWindows(winCC, 0, 0) != 0); ccFixedValid = true; }
	if(winFixed == 0) return;

	// #26: the tables as each line read them; without this frame's latches (a test's bare render(),
	// interlace) every line takes the frame-end read, as before
	std::vector<LayerConfig::RotationParams> rows[2];
	const bool perLine = this->_rotationRows(rows);
	// The Hcnt and Vcnt of the rotation coordinates and of the coefficient table's address (p.146: X = kx (Xsp + dX x
	// Hcnt) + Xp, Xsp = A (Xst + delta Xst x Vcnt ...)): at 640 and 704 dots one Hcnt covers two dots, each shown twice,
	// and in double-density interlace Vcnt is the field's line, the same coordinates in both fields.
	//? ST-058-R2 calls them "HV counter value" (p.146) and no more. The rule is what Mednafen 1.29 records of Jo
	//? Engine's "demo - fighters" at 704x480 (#199): every dot of RBG0 doubled across, the engine writing dX and delta
	//? Yst as 2.0 for it. Not measured on a console (cheviman/saturn-chevoz#258), nor the exclusive monitor's hi-res
	//? modes, left at one count per dot.
	const RotationCounters counters = this->_rotationCounters();
	const int hcntShift = counters.hcntShift, vcntShift = counters.vcntShift;
	// the line colour a pixel takes from its coefficient (#26), alive across _putPixelLayer()
	std::array<int, 3> lcPixel;

	for(int j = this->_fieldStart; j < this->_drawEnd(); j += this->_fieldStep)
	{
		if(perLine)
		{
			p = rows[layer.rot.which][j >> vcntShift];
			pre = this->_preRotation(p);
			if(hasP2) { p2 = rows[layer.rot2.which][j >> vcntShift]; pre2 = this->_preRotation(p2); }
		}
		else
		{
			// the coefficient table's advance down to line j (_coefOfPixel), the frame-end read's
			p.KAacc = p.deltaKAst * (j >> vcntShift);
			p2.KAacc = p2.deltaKAst * (j >> vcntShift);
		}
		RotationLine lin = this->_lineRotation(p, j >> vcntShift);
		RotationLine lin2;
		if(hasP2) lin2 = this->_lineRotation(p2, j >> vcntShift);

		if(win.lineFlags) this->_clipOfLine(win, j);
		if(winCC.lineFlags) this->_clipOfLine(winCC, j);
		if(hasWinRP && winRP.lineFlags) this->_clipOfLine(winRP, j);

		for(int i = 0; i < this->width; i++)
		{
			if(winFixed < 0 && !this->_testBothWindows(win, i, j)) continue;

			// Read each parameter's coefficients for this pixel (leaves the
			// msb in rot.msb, which is what decides the A/B switch with RPMD 2).
			const int hcnt = i >> hcntShift;
			this->_coefOfPixel(p, hcnt, j);
			if(hasP2) this->_coefOfPixel(p2, hcnt, j);

			// Pick the parameter. With RPMD 0/1 and RPMD 2 the msb of A's
			// coefficient decides; with RPMD 3, the rotation parameter window.
			bool useB = (mode == 2)
				? (this->_testBothWindows(winRP, i, j) == 0)
				: (p.msb != 0);

			LayerConfig::RotationParams* cur;
			const RotationPre* curPre;
			const RotationLine* curLin;
			const std::vector<uint32_t>* tbl;
			if(useB)
			{
				// Without parameter B (RPMD 0/1) the msb marks the pixel transparent.
				if(!hasP2 || (p2.coefenab && p2.msb)) continue;
				cur = &p2; curPre = &pre2; curLin = &lin2; tbl = layer.planetbl2.empty() ? &layer.planetbl : &layer.planetbl2;
			}
			else
			{
				if(p.msb) continue;
				cur = &p; curPre = &pre; curLin = &lin; tbl = &layer.planetbl;
			}

			// the plane the parameter's table maps; a bitmap has one size for both (R0BMSZ)
			const PlaneSize& size = (useB && !layer.bitmap) ? layer.sizeB : static_cast<const PlaneSize&>(layer);

			int x = static_cast<int>(std::floor(cur->kx * (curLin->Xsp + curPre->dX * hcnt) + cur->Xp));
			int y = static_cast<int>(std::floor(cur->ky * (curLin->Ysp + curPre->dY * hcnt) + cur->Yp));

			// screen-over (PLSZ RxOVR, p.81 and p.115): 0 = repeat (mask), 1 = outside the plane the
			// character pattern of OVPNRA/OVPNRB is repeated, 2/3 = transparent outside.
			// Mode 1's pattern name is handled as a 1-word one with PNCR's supplement bits, its
			// character size and colours the plane's (p.115), whatever the plane's pattern name size
			// is. Outside is beyond the plane's map (xmask/ymask), as for mode 2.
			//? In bitmap format the manual says only that mode 1 cannot be used (p.115), not what the
			//? chip then draws; it repeats the bitmap as mode 0 does, as before #26.
			bool over = false;
			if(cur->screenover == 0 || (cur->screenover == VDP2_OVER_PATTERN && layer.bitmap))
			{
				x &= size.xmask; y &= size.ymask;
			}
			else if(cur->screenover == VDP2_OVER_PATTERN)
			{
				over = (x < 0 || x > size.xmask || y < 0 || y > size.ymask);
			}
			else if(cur->screenover == 2)
			{
				if(x < 0 || x > size.xmask || y < 0 || y > size.ymask) continue;
			}
			else
			{
				if(x < 0 || x > 512 || y < 0 || y > 512) continue;
			}

			std::array<int, 3> color;
			if(layer.bitmap)
			{
				this->_pix.specPr = layer.bmSpecPr; this->_pix.specCc = layer.bmSpecCc;   // BMPNB (p.111, #97)
				color = this->_fetchPixelCell(layer, useB ? layer.charBaseB : layer.charBase, x, y, layer.paladdr, layer.cellw);
			}
			else if(over)
				color = this->_pixelOfName(layer, false, cur->overPattern, 0,
					x & size.planepixelwidth_mask, y & size.planepixelheight_mask);
			else
				color = this->_pixelTile(layer, size, x, y, *tbl);   // vdp2.js:1707
			if(color == std::array<int, 3>{-1, -1, -1}) continue;

			// Line colour from the coefficient (RxKLCE, p.168): a 2-word coefficient's 7-bit line
			// colour screen data (Figure 6.7, p.165) replaces the low 7 bits of the line's colour RAM
			// address, so each pixel can take its own line colour.
			//? Page 164 of our copy of the manual ("Line Color Screen Data", Figure 6.6), which says
			//? how the 7 bits make the address, is missing. Bits 10-7 from the line colour table and
			//? 6-0 from the coefficient is Mednafen's (ss/vdp2_render.c: ColorCache[CurLCColor &~0x7F]
			//? indexed by (coefficient >> 24) & 0x7F), and it fits the two figures we have: an 11-bit
			//? address and a 7-bit field. A 1-word coefficient has no field (Figure 6.7) and leaves the
			//? line's colour; Mednafen reads it as 0. Mednafen also notes that with RBG1 on, the line
			//? colour uses parameter A's coefficients; that case is not modelled.
			this->_lncPixel = nullptr;
			if(layer.lncEnable && this->_lnc && cur->klce && cur->coefenab && cur->lineColorCoef >= 0 &&
			   !this->_lnc->lncl.cram.empty())
			{
				const LineScreen& ls = this->_lnc->lncl;
				const int base = (ls.cram.size() > 1) ? ls.cram[j] : ls.cram[0];
				lcPixel = this->colorFromCram(((base & VDP2_LNCL_HIGH_MASK) | cur->lineColorCoef) & ls.cramMask,
					ls.colorMode);
				this->_lncPixel = &lcPixel;
			}

			bool makeCC = ccFixedValid ? ccFixed : (this->_testBothWindows(winCC, i, j) != 0);
			this->_putPixelLayer(i, j, color, layer, makeCC);
			this->_lncPixel = nullptr;
		}
	}
}

// How far TVMD shifts the picture's dot and line to give the rotation's Hcnt and Vcnt (_renderRBG says why).
Vdp2::RotationCounters Vdp2::_rotationCounters()
{
	const int tvmd = this->_r(0x00);
	const bool exclusive = (tvmd & VDP2_TVMD_HRESO_EXCLUSIVE) != 0;
	RotationCounters counters;
	counters.hcntShift = (!exclusive && (tvmd & VDP2_TVMD_HRESO_MASK) > VDP2_TVMD_HRESO_NORMAL_LAST) ? 1 : 0;
	counters.vcntShift = (!exclusive && ((tvmd >> VDP2_TVMD_LSMD_SHIFT) & VDP2_TVMD_LSMD_MASK) == VDP2_TVMD_LSMD_DOUBLE_DENSITY) ? 1 : 0;
	return counters;
}

// CalculateRotationValues: precomputes Xp/Yp and the dX/dY increments of a
// rotation parameter. Xp/Yp are stored in the parameter itself because the
// coefficient in mode 3 rewrites them per pixel.
Vdp2::RotationPre Vdp2::_preRotation(LayerConfig::RotationParams& p)
{
	p.Xp = p.A * (p.Px - p.Cx) + p.B * (p.Py - p.Cy) + p.C * (p.Pz - p.Cz) + p.Cx + p.Mx;
	p.Yp = p.D * (p.Px - p.Cx) + p.E * (p.Py - p.Cy) + p.F * (p.Pz - p.Cz) + p.Cy + p.My;
	return {
		p.A * p.deltaX + p.B * p.deltaY,
		p.D * p.deltaX + p.E * p.deltaY
	};
}

// Per-line term (GenerateRotatedVar + the fixed part of X/YPos).
Vdp2::RotationLine Vdp2::_lineRotation(const LayerConfig::RotationParams& p, int j)
{
	const double xmul = (p.Xst + p.deltaXst * j) - p.Px;
	const double ymul = (p.Yst + p.deltaYst * j) - p.Py;
	return {
		p.A * xmul + p.B * ymul + p.C * (p.Zst - p.Pz),
		p.D * xmul + p.E * ymul + p.F * (p.Zst - p.Pz)
	};
}

// Reads the coefficient for pixel (i,j) and applies it to the parameter.
// Without a coefficient table it does nothing (kx/ky stay as the rotation table
// left them) and the msb is cleared.
void Vdp2::_coefOfPixel(LayerConfig::RotationParams& p, int i, int j)
{
	if(!p.coefenab) { p.msb = 0; return; }
	// Yabause accumulates the integer and fractional parts separately; in floating
	// point that is equivalent to truncating the total advance per line and per column.
	// KAacc is the advance down to line j: delta KAst x j, or the lines' sum since KAst was last
	// read when RxKASTRE reads it again (#26; set by _renderRBG). j stays in the signature for
	// the callers that pass it.
	(void)j;
	const int idx = static_cast<int>(std::floor(p.KAacc + p.deltaKAx * i));
	this->_readCoef(p, idx);
}

// Reads a coefficient from the rotation table (Vdp2ReadCoefficient) and applies it
// according to coefmode. Leaves the msb in rot.msb (1 = pixel outside the plane), which
// is what the compositing of rotated layers further up consumes.
// There was also a this._msbCoef with the same value "for compatibility" that NOBODY read
// (orphans.mjs flagged it, 27-07-2026): it duplicated the state and could only drift apart.
void Vdp2::_readCoef(LayerConfig::RotationParams& rot, int idx)
{
	int32_t addr = rot.coeftbladdr + idx * rot.coefdatasize;
	int msb;
	double val;   // the coefficient, a fraction (v / 4 ... v / 65536)

	// CRKTE (RAMCTL bit 15): the table is in the latter half of color RAM, 100800H-100FFFH, and of the address
	// that KAst, delta KAst and delta KAx make only the integer part's lower 10 bits count (ST-058-R2 6.4, p.163),
	// so KTAOF, which adds multiples of 10000H, places nothing there. A 1-word entry is then one of the half's
	// 1,024 words. Color RAM is read at the frame's end, as for the colors (#339).
	//? 1,024 entries of 2 words don't fit in the half: entry n is taken at (n x 4) within it, so entries
	//? 512-1023 read 0-511 again.
	//? The manual asks for color RAM mode 1 (p.149); in modes 0 and 2 the same bytes of the CPU's view are read.
	//? It also says a table read per line must be in VRAM (p.163): with CRKTE at 1 one is read from color RAM too.
	const auto word = [this, &rot](uint32_t a) -> uint16_t {
		if(!rot.coefInCram) return this->_vw(a);
		const uint8_t* b = this->bus->cram.data() + (VDP2_CRAM_COEF_BASE | (a & VDP2_CRAM_COEF_MASK));
		return static_cast<uint16_t>(b[0] << 8 | b[1]);
	};
	const auto longword = [&word](uint32_t a) -> int32_t {
		return static_cast<int32_t>(static_cast<uint32_t>(word(a)) << 16 | word(a + 2));
	};

	if(rot.coefmode == 3)
	{
		// Mode 3: the coefficient offsets Xp instead of scaling kx/ky.
		if(rot.coefdatasize == 2)
		{
			addr &= 0x7FFFE;
			const int i = word(addr);
			msb = (i >> 15) & 0x1;
			int v = i & 0x7FFF; if(v & 0x4000) v -= 0x8000;
			val = v / 4.0;
		}
		else
		{
			addr &= 0x7FFFC;
			const int i = longword(addr);
			msb = (static_cast<uint32_t>(i) >> 31) & 0x1;
			int v = i & 0x007FFFFF; if(v & 0x00800000) v -= 0x01000000;
			val = v / 256.0;
			rot.lineColorCoef = (static_cast<uint32_t>(i) >> VDP2_COEF_LC_SHIFT) & VDP2_COEF_LC_MASK;   // #26
		}
		rot.msb = msb;
		rot.Xp = val;
		return;
	}

	if(rot.coefdatasize == 2)
	{
		addr &= 0x7FFFE;
		const int i = word(addr);
		msb = (i >> 15) & 0x1;
		int v = i & 0x7FFF; if(v & 0x4000) v -= 0x8000;
		val = v / 1024.0;
	}
	else
	{
		addr &= 0x7FFFC;
		const int i = longword(addr);
		msb = (static_cast<uint32_t>(i) >> 31) & 0x1;
		int v = i & 0x00FFFFFF; if(v & 0x00800000) v -= 0x01000000;
		val = v / 65536.0;
		// bits 30-24: the 7-bit line colour screen data (Figure 6.7, p.165), used with RxKLCE (#26)
		rot.lineColorCoef = (static_cast<uint32_t>(i) >> VDP2_COEF_LC_SHIFT) & VDP2_COEF_LC_MASK;
	}

	rot.msb = msb;
	switch(rot.coefmode)
	{
		case 0: rot.kx = rot.ky = val; break;   // coefficient for kx and ky
		case 1: rot.kx = val; break;            // coefficient for kx only
		case 2: rot.ky = val; break;            // coefficient for ky only
	}
}

// ---------------------------------------------------------------------------
// Looks up the pixel of a tile layer at coordinate (x,y) of the background
// (already masked to the screen size). Implements Vdp2MapCalcXY +
// Vdp2PatternAddr + Vdp2FetchPixel. 'planetbl' lets the caller pass parameter
// B's table for rotated backgrounds with RPMD 2/3.
// Returns [r,g,b] or null (transparent).
// ---------------------------------------------------------------------------
std::array<int, 3> Vdp2::_pixelTile(const LayerConfig& layer, const PlaneSize& size, int x, int y,
	const std::vector<uint32_t>& planetbl)
{
	const std::vector<uint32_t>& tbl = planetbl.empty() ? layer.planetbl : planetbl;

	// --- Vdp2MapCalcXY: locate plane, page and cell ---
	const int cellwh = 2 + layer.patternwh;                      // 3 (8x8) or 4 (16x16)
	const int pagesize_bits = layer.pagewh_bits * 2;
	const int planenum = ((y >> size.planepixelheight_bits) * layer.mapwh) +
	                 (x >> size.planepixelwidth_bits);
	const int lx = x & size.planepixelwidth_mask;
	const int ly = y & size.planepixelheight_mask;

	int32_t addr = tbl[planenum] | 0;
	addr += ((((ly >> 9) << pagesize_bits) << size.planew_bits) +
	         ((lx >> 9) << pagesize_bits) +
	         (((ly & 511) >> cellwh) << layer.pagewh_bits) +
	         ((lx & 511) >> cellwh)) << (layer.patterndatasize_bits + 1);

	if(layer.patterndatasize == 2)
		return this->_pixelOfName(layer, true, this->_vw(addr), this->_vw(addr + 2), lx, ly);
	return this->_pixelOfName(layer, false, this->_vw(addr), 0, lx, ly);
}

// Vdp2PatternAddr: the pattern name decoded (#262: split out of _pixelOfName, unchanged).
Vdp2::PatternName Vdp2::patternName(const LayerConfig& layer, bool twoWords, int t1, int t2) const
{
	PatternName name;
	int32_t charaddr, paladdr, flip;
	if(twoWords)
	{
		charaddr = t2 & 0x7FFF;
		flip = (t1 >> 14) & 0x3;
		// the special function bits, PR and CC (Figure 4.7, p.69; #97)
		name.specPr = (t1 & VDP2_PN2_SPR) != 0;
		name.specCc = (t1 & VDP2_PN2_SCC) != 0;
		paladdr = (layer.colornumber == 0) ? ((t1 & 0x7F) << 4) : ((t1 & 0x70) << 4);
	}
	else
	{
		const int t = t1;
		const int sup = layer.supplementdata;
		// a 1-word name's special function bits are PNCN's supplement, N0SPR and N0SCC (p.77; #97)
		name.specPr = (sup & VDP2_PNCN_SPR) != 0;
		name.specCc = (sup & VDP2_PNCN_SCC) != 0;
		if(layer.colornumber == 0)
			paladdr = ((t & 0xF000) >> 8) | ((sup & 0xE0) << 3);
		else
			paladdr = (t & 0x7000) >> 4;

		if(layer.auxmode == 0)
		{
			flip = (t & 0xC00) >> 10;
			if(layer.patternwh == 1)
				charaddr = (t & 0x3FF) | ((sup & 0x1F) << 10);
			else
				charaddr = ((t & 0x3FF) << 2) | (sup & 0x3) | ((sup & 0x1C) << 10);
		}
		else
		{
			flip = 0;
			if(layer.patternwh == 1)
				charaddr = (t & 0xFFF) | ((sup & 0x1C) << 10);
			else
				charaddr = ((t & 0xFFF) << 2) | (sup & 0x3) | ((sup & 0x10) << 10);
		}
	}

	if(!layer.vramBig) charaddr &= 0x3FFF;
	charaddr *= 0x20;

	name.character = static_cast<uint32_t>(charaddr);
	name.palette = paladdr;
	name.flip = flip;
	return name;
}

// The pixel of a pattern name: t1 (and t2 for 2-word ones) at (lx, ly) of its plane. Split out of
// _pixelTile so screen-over 1 decodes OVPNRA/OVPNRB the same way, as a 1-word name (#26).
std::array<int, 3> Vdp2::_pixelOfName(const LayerConfig& layer, bool twoWords, int t1, int t2, int lx, int ly)
{
	const PatternName name = this->patternName(layer, twoWords, t1, t2);
	this->_pix.specPr = name.specPr;
	this->_pix.specCc = name.specCc;
	const int flip = name.flip;

	// --- pixel within the cell (with flip) ---
	int px, py;
	if(layer.patternwh == 1)
	{
		px = lx & 7; py = ly & 7;
		if(flip & 1) px = 7 - px;
		if(flip & 2) py = 7 - py;
	}
	else
	{
		// 16x16 cell = 4 consecutive 8x8 sub-cells; the flip moves between them.
		px = lx; py = ly & 15;
		if(flip)
		{
			if(flip & 2)
			{
				if(!(py & 8)) py = 8 - 1 - py + 16;
				else py = 16 - 1 - py;
			}
			else if(py & 8) py += 8;

			if(flip & 1)
			{
				if(!(px & 8)) py += 8;
				px &= 7; px = 7 - px;
			}
			else if(px & 8) { py += 8; px &= 7; }
			else px &= 7;
		}
		else
		{
			if(py & 8) py += 8;
			if(px & 8) py += 8;
			px &= 7;
		}
	}

	// vdp2.js:1915. It used to return only the addresses and the flip, and its callers redid the
	// pixel as 8x8 (x & 7): 16x16 cells read the wrong sub-cell (#11)
	return this->_fetchPixelCell(layer, name.character, px, py, static_cast<uint32_t>(name.palette), 8);
}
// ==== chunk vdp2_07 ====
std::array<int, 3> Vdp2::_fetchPixelCell(const LayerConfig& layer, uint32_t charaddr, int x, int y, uint32_t paladdr, int cellw)
{
	const std::vector<uint8_t>& vram = this->bus->vdp2Vram;
	switch(layer.colornumber)
	{
		case 0:                                             // 16 colors (4 bpp)
		{
			uint8_t dot = vram[(charaddr + (((y * cellw) + x) >> 1)) & 0x7FFFF];
			if(!(x & 1)) dot >>= 4;
			dot &= 0xF;
			if(dot == 0 && layer.transparency) return { -1, -1, -1 };
			this->_pix.dot = dot; this->_pix.rgb = false;
			this->_pix.cramMsb = this->_cramMsb(layer.offsetCram + (paladdr | dot), layer.colorMode);
			return this->colorFromCram(layer.offsetCram + (paladdr | dot), layer.colorMode);
		}
		case 1:                                             // 256 colors (8 bpp)
		{
			const uint8_t dot = vram[(charaddr + (y * cellw) + x) & 0x7FFFF];
			if(dot == 0 && layer.transparency) return { -1, -1, -1 };
			this->_pix.dot = dot; this->_pix.rgb = false;
			this->_pix.cramMsb = this->_cramMsb(layer.offsetCram + (paladdr | dot), layer.colorMode);
			return this->colorFromCram(layer.offsetCram + (paladdr | dot), layer.colorMode);
		}
		case 2:                                             // 2048 colors (16 bpp palette)
		{
			const uint16_t dot = this->_vw(charaddr + ((y * cellw) + x) * 2);
			if(dot == 0 && layer.transparency) return { -1, -1, -1 };
			this->_pix.dot = dot; this->_pix.rgb = false;
			this->_pix.cramMsb = this->_cramMsb(layer.offsetCram + dot, layer.colorMode);
			return this->colorFromCram(layer.offsetCram + dot, layer.colorMode);
		}
		case 3:                                             // RGB555 (16 bpp direct)
		{
			const uint16_t dot = this->_vw(charaddr + ((y * cellw) + x) * 2);
			if(!(dot & 0x8000) && layer.transparency) return { -1, -1, -1 };
			this->_pix.dot = dot; this->_pix.rgb = true; this->_pix.cramMsb = false;
			return this->_rgb555(dot);
		}
		case 4:                                             // RGB888 (32 bpp direct)
		{
			const uint32_t dot = this->_vl(charaddr + ((y * cellw) + x) * 4);
			if(!(dot & 0x80000000) && layer.transparency) return { -1, -1, -1 };
			this->_pix.dot = static_cast<int>(dot & 0xFFFF); this->_pix.rgb = true; this->_pix.cramMsb = false;
			// 0x00BBGGRR: red in the low bits, as in RGB555. Read the other way round,
			// the Sonic FMV showed Sonic red with a blue face. dot is uint32_t: narrowing it to int inside
			// braces is an error in clang (gcc only warns), so each channel (0-255) is cast.
			return { static_cast<int>(dot & 0xFF), static_cast<int>((dot >> 8) & 0xFF), static_cast<int>((dot >> 16) & 0xFF) };
		}
		default:
			return { -1, -1, -1 };
	}
}

// ---------------------------------------------------------------------------
// Test scene: builds synthetic VRAM/CRAM with several layers (NBG0 256c,
// NBG1 16c and an RBG0 rotated 30°) to verify tiles, palette, scroll,
// priority and rotation without depending on a ROM. Returns the ready cfg.
// ---------------------------------------------------------------------------
Vdp2::Vdp2Config Vdp2::sceneOfTest()
{
	std::vector<uint8_t>& vram = this->bus->vdp2Vram;
	std::vector<uint8_t>& cram = this->bus->cram;
	std::fill(vram.begin(), vram.end(), 0);

	// Palette (CRAM RGB555). Bank 0 (indices 0-15) for NBG1's 16 colors and as
	// the first indices of NBG0; RBG0 uses the same bank.
	auto putColor = [&](int i, int r, int g, int b) {
		const uint16_t w = ((b >> 3) << 10) | ((g >> 3) << 5) | (r >> 3);
		cram[i * 2] = (w >> 8) & 0xFF; cram[i * 2 + 1] = w & 0xFF;
	};
	putColor(0, 0, 0, 0);
	putColor(1, 92, 140, 255);    // accent blue
	putColor(2, 87, 194, 107);    // green
	putColor(3, 226, 179, 64);    // yellow
	putColor(4, 224, 85, 97);     // red
	putColor(5, 230, 232, 236);   // white

	// --- NBG0: 256-color tiles (8x8), 2-word pattern-name ---
	const uint32_t nbg0Char = 0x00000;       // character data
	const uint32_t nbg0Name = 0x40000;       // pattern-name table
	// Cell A: fill color 1. Cell B: border color 3, center color 2.
	// Each 256c cell takes 64 bytes (2 units of 0x20 -> even charNo).
	for(int p = 0; p < 64; p++) vram[nbg0Char + 0x40 + p] = 1;            // charNo 2 -> cell A
	for(int ty = 0; ty < 8; ty++) for(int tx = 0; tx < 8; tx++)
	{
		const bool border = (tx == 0 || ty == 0 || tx == 7 || ty == 7);
		vram[nbg0Char + 0x80 + ty * 8 + tx] = border ? 3 : 2;             // charNo 4 -> cell B
	}
	// Pattern-name (2 BE words): word0 = palette/flip, word1 = charNo.
	auto write2w = [&](uint32_t base, int cellX, int cellY, int charNo, int palette) {
		const uint32_t a = base + (cellY * 64 + cellX) * 4;
		const uint16_t w0 = (palette & 0x70) << 4;               // 256c: (t1&0x70)<<4
		vram[a] = (w0 >> 8) & 0xFF; vram[a + 1] = w0 & 0xFF;
		vram[a + 2] = (charNo >> 8) & 0xFF; vram[a + 3] = charNo & 0xFF;
	};
	for(int cy = 0; cy < 64; cy++) for(int cx = 0; cx < 64; cx++)
		write2w(nbg0Name, cx, cy, ((cx + cy) & 1) ? 2 : 4, 0);        // A/B checkerboard

	LayerConfig layerN0;
	layerN0.type = "nbg"; layerN0.order = 3; layerN0.priority = 5; layerN0.bitmap = false;
	layerN0.colornumber = 1; layerN0.offsetCram = 0; layerN0.transparency = true;
	layerN0.colorMode = 0; layerN0.vramBig = false; layerN0.mapwh = 2;
	layerN0.patterndatasize = 2; layerN0.patterndatasize_bits = 1;
	layerN0.patternwh = 1; layerN0.patternwh_bits = 0; layerN0.pagewh_bits = 6;
	layerN0.supplementdata = 0; layerN0.auxmode = 0;
	layerN0.planew = 1; layerN0.planeh = 1; layerN0.planew_bits = 0; layerN0.planeh_bits = 0;
	layerN0.scrollX = 0; layerN0.scrollY = 0;
	this->_prepareLayerTile(layerN0);
	// 4 planes pointing to the same page (nbg0Name). With datasize=2,wh=1 the
	// plane step is 0x4000; nbg0Name/0x4000 = 0x10.
	layerN0.planetbl = this->_planesTable(layerN0, 0, { 0x1010, 0x1010 });

	// --- NBG1: 16-color tiles, 1 word, diagonal stripe ---
	const uint32_t nbg1Char = 0x10000;
	const uint32_t nbg1Name = 0x50000;
	// 16c cell (32 bytes): diagonal gradient using colors 1..5.
	for(int ty = 0; ty < 8; ty++) for(int tx = 0; tx < 8; tx++)
	{
		const int c = 1 + ((tx + ty) % 5);
		const uint32_t o = nbg1Char + 0x20 + (ty * 8 + tx >> 1);     // charNo 1 -> +0x20
		if((tx & 1) == 0) vram[o] = (vram[o] & 0x0F) | (c << 4);
		else vram[o] = (vram[o] & 0xF0) | c;
	}
	// 1-word pattern-name: low charNo, palette in supplement. We use charNo=1.
	for(int cy = 0; cy < 64; cy++) for(int cx = 0; cx < 64; cx++)
	{
		const uint32_t a = nbg1Name + (cy * 64 + cx) * 2;
		const uint16_t w = 0x0001;                                    // charNo 1, no flip
		vram[a] = (w >> 8) & 0xFF; vram[a + 1] = w & 0xFF;
	}
	LayerConfig layerN1;
	layerN1.type = "nbg"; layerN1.order = 2; layerN1.priority = 3; layerN1.bitmap = false;
	layerN1.colornumber = 0; layerN1.offsetCram = 0; layerN1.transparency = true;
	layerN1.colorMode = 0; layerN1.vramBig = false; layerN1.mapwh = 2;
	layerN1.patterndatasize = 1; layerN1.patterndatasize_bits = 0;
	layerN1.patternwh = 1; layerN1.patternwh_bits = 0; layerN1.pagewh_bits = 6;
	layerN1.supplementdata = (nbg1Char >> 15) & 0x1F;            // char base (bits 10-14) via supplement
	layerN1.auxmode = 0;
	layerN1.planew = 1; layerN1.planeh = 1; layerN1.planew_bits = 0; layerN1.planeh_bits = 0;
	layerN1.scrollX = 0; layerN1.scrollY = 0;
	this->_prepareLayerTile(layerN1);
	// datasize=1,wh=1 -> plane step 0x2000; nbg1Name/0x2000 = 0x28.
	layerN1.planetbl = this->_planesTable(layerN1, 0, { 0x2828, 0x2828 });

	// --- RBG0: tile plane rotated 30° (affine matrix, no coefficients) ---
	const uint32_t rbg0Char = 0x20000;
	const uint32_t rbg0Name = 0x60000;
	// 16c cell, checkered in colors 4/5.
	for(int ty = 0; ty < 8; ty++) for(int tx = 0; tx < 8; tx++)
	{
		const int c = ((tx ^ ty) & 1) ? 4 : 5;
		const uint32_t o = rbg0Char + 0x20 + (ty * 8 + tx >> 1);
		if((tx & 1) == 0) vram[o] = (vram[o] & 0x0F) | (c << 4);
		else vram[o] = (vram[o] & 0xF0) | c;
	}
	for(int cy = 0; cy < 128; cy++) for(int cx = 0; cx < 128; cx++)
	{
		const uint32_t a = rbg0Name + (cy * 64 + cx) * 2;            // mapwh=4 but we write page 0
		const uint16_t w = 0x0001;
		vram[a] = (w >> 8) & 0xFF; vram[a + 1] = w & 0xFF;
	}
	const double ang = 3.14159265358979323846 / 6;                   // 30°
	LayerConfig layerR0;
	layerR0.type = "rbg"; layerR0.order = 4; layerR0.priority = 2; layerR0.bitmap = false; layerR0.rotMode = 0;
	layerR0.colornumber = 0; layerR0.offsetCram = 0; layerR0.transparency = true;
	layerR0.colorMode = 0; layerR0.vramBig = false; layerR0.mapwh = 4;
	layerR0.patterndatasize = 1; layerR0.patterndatasize_bits = 0;
	layerR0.patternwh = 1; layerR0.patternwh_bits = 0; layerR0.pagewh_bits = 6;
	layerR0.supplementdata = (rbg0Char >> 15) & 0x1F; layerR0.auxmode = 0;
	layerR0.planew = 1; layerR0.planeh = 1; layerR0.planew_bits = 0; layerR0.planeh_bits = 0;
	layerR0.rot.A = cos(ang); layerR0.rot.B = -sin(ang); layerR0.rot.C = 0;
	layerR0.rot.D = sin(ang); layerR0.rot.E = cos(ang); layerR0.rot.F = 0;
	layerR0.rot.Xst = 0; layerR0.rot.Yst = 0; layerR0.rot.Zst = 0;
	layerR0.rot.deltaXst = 0; layerR0.rot.deltaYst = 1; layerR0.rot.deltaX = 1; layerR0.rot.deltaY = 0;
	layerR0.rot.Px = this->width / 2; layerR0.rot.Py = this->height / 2; layerR0.rot.Pz = 0;
	layerR0.rot.Cx = this->width / 2; layerR0.rot.Cy = this->height / 2; layerR0.rot.Cz = 0;
	layerR0.rot.Mx = 0; layerR0.rot.My = 0; layerR0.rot.kx = 1; layerR0.rot.ky = 1;
	layerR0.rot.coefenab = false; layerR0.rot.screenover = 0; layerR0.rot.msb = false;
	this->_prepareLayerTile(layerR0);
	// datasize=1,wh=1 -> step 0x2000; rbg0Name/0x2000 = 0x30. 16 planes -> page 0.
	layerR0.planetbl = this->_planesTable(layerR0, 0, { 0x3030, 0x3030, 0x3030, 0x3030, 0x3030, 0x3030, 0x3030, 0x3030 });

	Vdp2Config cfg;
	cfg.bs.color = { 22, 24, 29 };
	cfg.bs.lines.clear();
	cfg.ccMode = 0;
	cfg.layers = { layerN0, layerN1, layerR0 };
	return cfg;
}

}
