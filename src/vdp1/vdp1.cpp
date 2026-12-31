/**
 *    Name:         vdp1.cpp
 *    Description:  Ported from htmlsaturn (comments kept).
 *    Version:      0.1.27
 *    Created:      17-11-2026
 *    Modified:     31-12-2026 (0.1.27: a polyline counts its dots in pxFrame, not 1), 31-12-2026 (0.1.26: #374, what a part's dots share worked out once a part and Figure 6.5's rule without a division a dot), 28-12-2026 (0.1.25: #376, a sprite drawn shorter than its character), 27-12-2026 (0.1.24: #143, the per-dot calls inline; 0.1.23: the 1-cycle erase goes by the EWDR, EWLR and EWRR of the change that displayed the bank); 26-12-2026 (0.1.22: #304, the change on its measured cycle; 0.1.21: #343, the erase at 8 bits a dot: X1 in 16 dots and EWDR's two bytes; 0.1.20: #318, in the rotation and HDTV modes every erase stops at the V blank's dots), 22-12-2026 (0.1.19: #329, the V blank's erase made at the blank's end, on the display bank, and no longer at the next drawing's start; 0.1.18: #329, the V blank's erase goes by VBE as of the first H-Blank-IN after V-Blank-IN; 0.1.17: #315, the V blank's erase reaches the rows the console's does, past Table 4.5's),
 *                  21-12-2026 (0.1.16: #262, the walk's record for the video viewers; #315: the V blank's erase stops where its dots run out; #161: the manual erase, of the display bank in the field after V-Blank-OUT takes it),
 *                  18-12-2026 (#207: every part takes the time the console gives it)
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

// Where a line's walk is against the clipping area (_drawLine, _lineCost; #157): before it entered, inside, or left
// after being inside (a second end code leaves it too, #207).
#define LINE_BEFORE	0
#define LINE_INSIDE	1
#define LINE_LEFT	2
// CMDPMOD (ST-013-R3 6.3, p. 79): Pclp, bit 11, pre-clipping disabled; the colour calculation, bits 2-0, whose
// shadow (001B), half-transparency (011B) and Gouraud + half-transparency (111B) read the frame buffer's dot (6.4).
#define PMOD_PCLP	0x0800
#define PMOD_CC		0x0007
#define CC_SHADOW	0x1
#define CC_HALF_TRANS	0x3
#define CC_GOURAUD_HALF_TRANS	0x7
// The colour mode, CMDPMOD bits 5-3: mode 1 reads a colour lookup table (6.5, p. 89).
#define PMOD_COLOR_MODE_SHIFT	3
#define PMOD_COLOR_MODE_MASK	0x7
#define COLOR_MODE_LOOKUP	1
#define PMOD_GOURAUD	0x0004
#define PMOD_MESH_BIT	0x0100
// CMDCTRL's command, bits 3-0 (7.1): a polygon; 0-3 are sprites; 5-7 polylines and lines.
#define CTRL_COMMAND	0x000F
#define COMMAND_POLYGON	0x4
// CMDPMOD's user clipping, bits 10 and 9 (p. 84): enabled, and drawing inside the window; MSB on, bit 15 (p. 97).
#define PMOD_USER_MODE	0x0600
#define PMOD_USER_INSIDE	0x0400
#define PMOD_MSB_ON	0x8000
// An 8-bit frame buffer's bytes a dot (TVMR bit 0 at 1, 4.1, p. 36).
#define FB_BYTES_8BPP	1
#include <array>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <memory>
#include <regex>
#include <map>

namespace saturn
{

// ==== chunk vdp1_00 ====
Vdp1::Vdp1(SystemBus* bus)
	: bus(bus),
	  width(320),
	  height(224),
	  fb(width * height * 4, 0),
	  _fbDisplay(0x40000, 0),
	  workerMode(false),
	  _fbTmp(0x40000, 0),
	  _fbWidth(512),
	  _fbHeight(256),
	  _fbBpp(2),
	  _interlaced(1),
	  _cramMode(0),
	  localX(0),
	  localY(0),
	  sysX2(512),
	  sysY2(256),
	  userX1(0),
	  userY1(0),
	  userX2(512),
	  userY2(256),
	  _pixel(0),
	  _pixOpaque(false),
	  _charWidth(0),
	  _charHeight(0),
	  _colLeft{0, 0, 0},
	  _drawCmd(nullptr),
	  _drawNumLine(0),
	  _drawStepTex(0.0),
	  _drawGrd(false),
	  _drawGrdFrom{0, 0, 0},
	  _drawGrdTo{0, 0, 0},
	  _drawGrdDots(0),
	  _drawPreviousStep(0.0),
	  _drawEnds(0),
	  _gpIsTextured(false),
	  _gpSPD(false),
	  _gpEndsOn(false),
	  _gpMode(0),
	  _gpFlip(0),
	  _gpAddrChar(0),
	  _gpColorbank(0),
	  _gpColorlut(0),
	  _gpMesh(false),
	  _gpMsbon(0),
	  _gpSubmode(0),
	  _gpHss(false),
	  _gpEos(0),
	  _drawTexLength(0),
	  _grd{{{0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}}},
	  _xLeft{},
	  _yLeft{},
	  _xRight{},
	  _yRight{},
	  _spi{0, 0, 0, false, false},
	  _pris{},
	  _ccrs{},
	  _fbcrSwitch(0),
	  _fbcrDisplay(0),
	  weaveFields(false),
	  _loprPending(0),
	  lastPlot(false),
	  lastErase(false),
	  _eraseDisplayed(false),
	  _eraseShown{0, 0, 0},
	  _changeDue(false),
	  _changeFbcr(0),
	  _eraseDue(false),
	  _eraseField(false),
	  lastSwap(false),
	  commandsDrawn(0),
	  drawStarted(-1),
	  drawEnded(-1),
	  _drawAt(0),
	  _drawEndAt(-1),
	  _drawUntil(0),
	  _drawEndCopr(0),
	  _activeDraw(false),
	  _drawAddr(0),
	  _drawGuard(0),
	  _drawReturn(-1),
	  pxFrame(0),
	  _pxSegment(0),
	  _drawCost(0),
	  _drawFrac(0),
	  _lineOut(0),
	  _lineIn(0),
	  _lineState(0)
{
}

uint8_t Vdp1::_r8(uint32_t a)
{
	return bus->vdp1Vram[a & 0x7FFFF];
}

uint16_t Vdp1::_r16(uint32_t a)
{
	const auto& v = bus->vdp1Vram;
	return static_cast<uint16_t>(((v[a & 0x7FFFF] << 8) | v[(a + 1) & 0x7FFFF]) & 0xFFFF);
}

int16_t Vdp1::_s16(uint16_t x)
{
	return (x & 0x8000) ? static_cast<int16_t>(x - 0x10000) : static_cast<int16_t>(x);
}

// A vertex word as the VDP1 reads it: its low VDP1_VERTEX_BITS bits, sign-extended (#151's console photo).
//? Measured on polyline vertices only; the other commands' coordinate words (sprites, lines, polygons, the clip and
//? local coordinate commands, a scaled sprite's width and height) go through the same decode, not measured.
//ok, 04-12-2026
int16_t Vdp1::_vertex(uint16_t x)
{
	constexpr uint16_t sign = static_cast<uint16_t>(1u << (VDP1_VERTEX_BITS - 1));
	constexpr uint16_t mask = static_cast<uint16_t>((1u << VDP1_VERTEX_BITS) - 1);
	const uint16_t v = static_cast<uint16_t>(x & mask);
	return static_cast<int16_t>((v & sign) ? static_cast<int32_t>(v) - (1 << VDP1_VERTEX_BITS) : static_cast<int32_t>(v));
}

uint16_t Vdp1::_reg(uint32_t off)
{
	const auto& r = bus->vdp1Regs;
	return static_cast<uint16_t>(((r[off] << 8) | r[off + 1]) & 0xFFFF);
}

void Vdp1::_setReg(uint32_t off, uint16_t v)
{
	auto& r = bus->vdp1Regs;
	r[off] = (v >> 8) & 0xFF;
	r[off + 1] = v & 0xFF;
}

uint16_t Vdp1::_tvmr()
{
	return _reg(0x00);
}

uint16_t Vdp1::_fbcr()
{
	return _reg(0x02);
}

uint16_t Vdp1::_ptmr()
{
	return _reg(0x04);
}

uint16_t Vdp1::_ewdr()
{
	return _reg(0x06);
}

uint16_t Vdp1::_ewlr()
{
	return _reg(0x08);
}

uint16_t Vdp1::_ewrr()
{
	return _reg(0x0A);
}

// Inline in the per-dot path: the frame buffer's read and write, and what _drawLine asks of each dot it walks. Out
// of line, as MSVC's /O2 left them, they were five calls a dot (#143).
#if defined(_MSC_VER)
#define VDP1_DOT_INLINE __forceinline
#else
#define VDP1_DOT_INLINE inline __attribute__((always_inline))
#endif

// The bank is the caller's, as in vdp1.js (_fbRead(buf, i)): the pixel writes go to the draw bank
// (bus.vdp1Fb) and the compose reads the display bank (_fbDisplay). The port had dropped the parameter
// and wired both to _fbDisplay, so every sprite was drawn into the bank on screen and the next swap sent
// it to the draw bank, where the erase took it: Sonic 3D Blast's frame 1200 came out black (#35).
VDP1_DOT_INLINE uint16_t Vdp1::_fbRead(const std::vector<uint8_t>& buf, uint32_t i)
{
	const uint32_t o = i * 2;
	return static_cast<uint16_t>(((buf[o] << 8) | buf[o + 1]) & 0xFFFF);
}

// A color RAM entry as 8 bits a channel (0-255). The VDP2 reads palette sprites from the same color RAM as the
// scroll screens (ST-058-R2 3.4, p.42), so there is one read, Vdp2::colorOfCram: modes 0 and 1 give 5 bits with
// three 0 bits below, mode 2 the long's 8 bits whole. The native used to cut mode 2 to 5 bits, so a palette
// sprite's 255 came out 248 beside a scroll screen's 255 (#121).
//ok, 02-12-2026
saturn::Vdp1::ColorRGB Vdp1::_cramColor(uint32_t idx)
{
	const std::array<int, 3> c = Vdp2::colorOfCram(bus->cram, static_cast<int>(idx), static_cast<int>(_cramMode));
	return {static_cast<double>(c[0]), static_cast<double>(c[1]), static_cast<double>(c[2])};
}

// The same entry's MSB, that Vdp2::cramMsb reads for the scroll screens too (#342).
bool Vdp1::_cramMsb(uint32_t idx)
{
	return Vdp2::cramMsb(bus->cram, static_cast<int>(idx), static_cast<int>(_cramMode));
}

saturn::Vdp1::ColorRGB Vdp1::colorCram(uint32_t idx)
{
	return _cramColor(idx);
}

saturn::Vdp1::ColorRGB Vdp1::colorOf(uint16_t w)
{
	if(w & 0x8000) return {static_cast<double>((w & 0x1F) * 8), static_cast<double>(((w >> 5) & 0x1F) * 8), static_cast<double>(((w >> 10) & 0x1F) * 8)};
	return _cramColor(w & 0x7FF);
}

uint16_t Vdp1::_color555(uint32_t r, uint32_t g, uint32_t b)
{
	return static_cast<uint16_t>(((r & 0x1F) | ((g & 0x1F) << 5) | ((b & 0x1F) << 10) | 0x8000) & 0xFFFF);
}

uint16_t Vdp1::_mix555(uint16_t d, uint16_t s)
{
	const uint16_t r = static_cast<uint16_t>(((s & 0x001F) + (d & 0x001F)) >> 1) & 0x001F;
	const uint16_t g = static_cast<uint16_t>(((s & 0x03E0) + (d & 0x03E0)) >> 1) & 0x03E0;
	const uint16_t b = static_cast<uint16_t>(((s & 0x7C00) + (d & 0x7C00)) >> 1) & 0x7C00;
	return r | g | b;
}
// ==== chunk vdp1_01 ====
// Reads a 32-byte command from VRAM (equivalent to Vdp1ReadCommand).
Vdp1::Command Vdp1::_readCommand(uint32_t addr)
{
	Command c;
	c.addr = addr;
	c.ctrl = this->_r16(addr);
	c.link = this->_r16(addr + 0x02);
	c.pmod = this->_r16(addr + 0x04);
	c.colr = this->_r16(addr + 0x06);
	c.srca = this->_r16(addr + 0x08);
	c.size = this->_r16(addr + 0x0A);
	c.xa = this->_vertex(this->_r16(addr + 0x0C)); c.already = this->_vertex(this->_r16(addr + 0x0E));
	c.xb = this->_vertex(this->_r16(addr + 0x10)); c.yb = this->_vertex(this->_r16(addr + 0x12));
	c.xc = this->_vertex(this->_r16(addr + 0x14)); c.yc = this->_vertex(this->_r16(addr + 0x16));
	c.xd = this->_vertex(this->_r16(addr + 0x18)); c.yd = this->_vertex(this->_r16(addr + 0x1A));
	c.grda = this->_r16(addr + 0x1C);
	return c;
}

// --- VDP1 frame cycle ---
// Models in a single pass what the HW splits between VBlankOUT (plot:
// erase + drawing on the back bank) and VBlankIN (bank swap), because
// index.html calls render() once per displayed frame and expects the image already
// done. Compared to Yabause this moves the swap one frame earlier: what is drawn
// is seen in the same frame instead of the next. It is what we want for a
// "give me a frame" function; the semantics of banks, erase and persistence
// stay the same.

// WHEN THE FRAME BUFFERS CHANGE (#212). Measured on the console with sdk/tests/vdp1_change (10-12-2026, 152 trials,
// docs/decisions.md): FCM and FCT written anywhere in the V blank change the frame buffers at that blank's V-Blank-OUT,
// and written in the display, its line 0 included, at the next one (that write came after a read of EDSR, past the
// cycle below). The change is seen before or after the first H-Blank-IN past V-Blank-OUT (O+000 or O+001, TVSTAT's
// HBLANK read just before EDSR).
// Before, it was made one line after V-Blank-IN (#146), the line ST-013-R3 gives for VBE (System Register Settings
// Switch Timing, p. 35), so a write from the blank's third line on waited a field more than on the console.
// FBCR is taken whole: its FCM, and the EOS, DIE and DIL the change puts in force. Janus writes the field's DIL in its
// V-Blank-OUT handler, for the change after this one; read at the H-Blank-IN, that write reached this one, and each
// field of double-density interlace was drawn with the other's lines (mic3d_clear_rows8).
//? The console showed it for FCM and FCT; that the other bits go with them is the register taken once, not measured.
// The cycle (#304), on the console with sdk/tests/vdp1_change_irq (18-12-2026, #297): counted from V-Blank-OUT's
// handler, FBCR written up to 1,744 cycles was that blank's change in 8 of 8, at 1,784 to 1,800 in 7 of 8 and from
// 1,848 on in none; CEF read 0 from 1,824 to 1,904. So FBCR is taken and the change made at one point, some 180
// cycles into line 0 (VDP1_CHANGE_CYCLES). Before, FBCR was taken at line 0's start and the change made at that
// line's H-Blank-IN, some 1,200 cycles late.
void Vdp1::latchChange()   //!wip, 12-12-2026
{
	this->_changeFbcr = static_cast<uint16_t>(this->_fbcr());
	this->_changeDue = (this->_changeFbcr & 0x2) == 0 || this->bus->vdp1ChangeManual;
	this->bus->vdp1ChangeManual = false;
	// The blank that ends here made its erase, before the change (#329).
	this->_eraseVBlank();
	// THE MANUAL ERASE (#161): FCM 1 and FCT 0, "Erase in next field" (ST-013-R3 4.2, p. 38's table), taken here with
	// FCT, "updated at the time of a field change". What it erases is the display frame buffer, in that next field, and
	// it changes nothing (p. 39, Erase (Manual Mode)); Table 4.3(a) (p. 39) has the frame buffer displayed in that
	// field as "Display and erase/write", the other drawn. So the CPU's and the drawing's bank is not touched, and the
	// bank displayed is erased as it is shown: the field shows it as it was, and it holds EWDR when the field ends.
	// Taken as an edge, as FCT's change is: the FBCR write since the last V-Blank-OUT, with FCM 1 and FCT 0 still in it
	// (Table 4.3(a)'s 20 frames/sec rows leave the setting blank in the field between the change and the erase, and
	// that field erases nothing).
	//? A field that finds FCM 1 and FCT 0 left in FBCR from an earlier write is read as not erasing: not measured.
	//? Nor are EWDR, EWLR and EWRR's times: the erase reads them when its field ends (plot), as the 1-cycle mode's does
	//? at its drawing's start.
	this->_eraseDue = (this->_changeFbcr & 0x3) == 0x2 && this->bus->vdp1EraseDisplayManual;
	this->bus->vdp1EraseDisplayManual = false;
}

int64_t Vdp1::changeCycle()
{
	Scheduler* plan = this->bus->plan;
	return plan->cycleOfLine(plan->lines - plan->linesVisible) + VDP1_CHANGE_CYCLES;
}

// One VDP1 frame on the CONSOLE side: geometry, erase, plot of the command
// list and bank swap. It touches the hardware (EDSR, COPR, the framebuffer and the
// Draw End interrupt), so it runs once per Saturn frame and in the emulation
// timing. It CANNOT hang off the canvas painting: tied to it, it plotted at the
// monitor rate (144 Hz against the Saturn's 59.94) and with the tab in the background
// it never plotted, because requestAnimationFrame freezes. Games wait for
// the Draw End to continue, so without plot they spin forever.
void Vdp1::plot()   //!wip, 03-12-2026
{
    this->_configureGeometry();
    this->_cramMode = this->_readModeCram();
    if(!this->bus->plan) { this->_plotWhole(); return; }

    // THE FRAME CHANGE, WITH THE DRAWING ON THE SYSTEM CLOCK (#146). plot() runs some 180 cycles past
    // V-Blank-OUT (machine.cpp's EV_VDP1_CHANGE, VDP1_CHANGE_CYCLES), where the console changes the frame buffers (1-cycle mode, or the
    // change FCT asked for): latchChange() has the measurement (#212).
    // A drawing started by PTMR's write (trigger) or by the change before (PTM 10B) has walked its list up to here, each
    // table at its fetch's cycle (walkTo), and its draw end comes as EV_VDP1_END on its cycle.
    const int64_t now = this->bus->plan->cycleAlive();
    //? The next field is taken as long as this one: a TVMD written in it that changes the field's lines or dots
    //? (machine.cpp latches them at the next frame's start), or an interlaced field, a line off this one (#334), moves where its walk stops by the difference.
    const int64_t nextChange = now + this->bus->plan->cyclesPerFrame;
    const bool change = this->_changeDue;
    this->_changeDue = false;
    // The field that ends here was a manual erase's (latchChange): its display bank is erased before this change hands
    // it to drawing, or goes on being displayed, erased (#161). Before #161 the erase waited for the next drawing's
    // start and fell on the bank drawn.
    const bool erasedDisplay = this->_eraseField;
    if(erasedDisplay) this->_eraseDisplay();
    this->_eraseField = this->_eraseDue;
    this->_eraseDue = false;
    if(change)
    {
        // A drawing that hasn't fetched its draw end command by the change is cut there: the drawing can't always
        // finish within a single frame, which the manual calls transfer-over, and BEF, CEF's value at the change,
        // says so (4.6, p. 52-53); no draw end interrupt. With the change, drawing starts again from the list's top
        // (Step 9, 3.1, p. 29: framing restarts the drawing).
        //? Whether the console stops the drawing at the change or lets it run on into the bank now displayed is not
        //? in the manual in so many words and not measured: the BEF text is read as the drawing ending there.
        this->_cutDrawing(now, true);
        // BEF <- CEF and CEF <- 0 "when the frame buffer is changed", LOPR <- COPR with them (4.6, 4.7, p. 52-54).
        this->_setReg(VDP1_EDSR, this->_reg(VDP1_EDSR) >> 1);
        this->_setReg(VDP1_LOPR, this->_reg(VDP1_COPR));
    }
    // PTM 10B "starts drawing automatically with frame change" (4.3, p. 45, the table), from the top of the list: only
    // when the frame changes. In manual mode with no change asked for, the drawing started at the last change goes on or
    // stays ended, its CEF kept. Before #146 the native started it again at every field, with or without a change;
    // X-Men: Children of the Atom (PTM 10B, FCM and FCT written in its V-Blank-OUT handler once it reads CEF) then read
    // CEF at 0 at every V-Blank-OUT and stopped on a black screen.
    // The request a rig's PTMR write leaves is consumed too, so it can't leak into a later frame (_mustPlot).
    const bool request = this->_mustPlot();
    const bool start = request && (change || (this->_ptmr() & 0x2) == 0);
    this->lastPlot = start;
    // The bank drawn is displayed from this change on, through the field's display lines: the picture machine.cpp's
    // composeFrame makes at the frame's end is the one the console shows in it (before #146 the change came at the
    // frame's end, before the compose, and the native showed each list one frame ahead of the console). The change
    // goes before a drawing it starts: "Erase by V-blank and change in next field" (FBCR, 4.2, p. 39), and the new
    // list is drawn into the bank the change has just handed to drawing. Started before the change (the first #146
    // try), a PTM 10B list was drawn into the bank then displayed and showed one frame ahead of the console.
    // The 1-cycle mode erases the bank it displays, field by field, with or without a drawing: per ST-013-R3, 1, p. 3
    // and FBCR's table, 4.2, p. 39, the frame buffer clears itself each time a frame gets drawn. Measured on the
    // console with sdk/tests/clock_change (#153, 04-12-2026): PTMR at 00B, the bank the CPU sees reads EWDR inside the
    // erase area from the second field of the 1-cycle mode on, and the first field after FCM goes from 1 to 0 hands it
    // a bank not yet erased. A bank displayed in a 1-cycle field is erased by the time it is handed back to drawing,
    // so it is erased here, when it is handed back, whether or not a drawing starts now.
    // With the EWDR, EWLR and EWRR of the change that put it on the screen, whatever the registers and FBCR say by now:
    // the three change "with the switching of the frame buffer" (System Register Settings Switch Timing, p. 35), and
    // that field's erase is made while it is displayed. Daytona USA's race writes EWDR 8000H over 320 dots before one
    // 1-cycle change and EWDR 0 over 352 and FBCR 11B some 100 to 250 cycles after it: taken at the handing back, the
    // bank shown before that change got the black meant for the one after it, and showed it 300 fields later.
    //? Not measured: whether a write made in the display, or in line 0 past the change, reaches the lines still to erase.
    //? Where in the field the console erases (behind the beam, as the manual's figure has it) is not measured: what
    //? the displayed picture shows of it is the composed bank's, not erased while it is shown.
    const bool eraseHanded = this->_eraseDisplayed && change;
    if(change) this->_changeBanks(this->_changeFbcr);
    else this->lastSwap = false;
    if(eraseHanded) this->_erase(true);
    if(change)
    {
        this->_eraseDisplayed = (this->_changeFbcr & 0x2) == 0;
        this->_eraseShown = this->_eraseRegsNow();
    }
    if(start)
    {
        this->_cutDrawing(now);
        // The first field of the 1-cycle mode hands a bank that no field has erased; it is erased at the start, as before.
        if(!eraseHanded) this->_erase();
        this->_beginDrawing(now);
        this->_drawUntil = nextChange;
        this->walkTo(now);
    }
    else
    {
        // No change: the drawing goes on in the next field (manual mode; until a change is asked for, the
        // characters go into the back screen, 4.2, p. 39).
        if(this->_activeDraw && this->_drawEndAt < 0)
        {
            this->_drawUntil = nextChange;
            this->walkTo(now);
        }
    }
    if(erasedDisplay) this->lastErase = true;
    this->_refreshState();
}

// The VDP1's frame without the system clock (a test's rig): the whole list drawn in one go at the frame's end, its
// draw end then, and the bank change after it.
void Vdp1::_plotWhole()
{

    // EDSR: BEF <- CEF (with the CEF <- 0 that goes with it) is triggered by the BANK
    // CHANGE, not by drawing. On hardware BEF receives the CEF value on a frame
    // buffer switch or when drawing begins, and holds it until the next
    // frame buffer change; CEF is reset to 0 when the frame buffers are changed or when
    // drawing is started.
    // Mednafen does it on the frame-change path (md_vdp1.c:972, EDSR >>= 1) and
    // in StartDrawing() it only clears CEF: if the shift also ran at the start of
    // drawing, it would overwrite with 0 the BEF that the bank change had just set.
    // It used to live inside _drawCommands(), reachable only if _mustPlot():
    // with PTMR=0 the EDSR stayed FROZEN FOREVER (measured in Sega Rally: it
    // sticks at 3 from frame 394 on, which is when the game writes PTMR=0).
    // It goes at the START of this frame and not inside _swapBanks() because of the
    // frame model of this file (see the comment above): the swap
    // runs at the END of plot(), one frame earlier than on the HW. Applying the shift
    // there would overwrite the CEF <- 1 that the drawing just set, and the CPU -which runs
    // AFTER plot()- would never see the end of drawing by polling. Running it here,
    // the CPU observes the same as on the HW: CEF=1 from when drawing finishes until
    // the next bank change.
    // LOPR travels with EDSR: the HW updates them TOGETHER on the bank change.
    // When the frame buffer is changed, the value obtained by dividing by 8H the
    // address of the command table that the VDP1 read from VRAM is written to this
    // register, so we can find the address of the last command table processed in
    // the previous frame. Mednafen writes them
    // on the same line of the frame-change path (md_vdp1.c:972-973: "EDSR =
    // EDSR >> 1; LOPR = CurCommandAddr >> 2;", with the comment "On fb swap, copy CEF
    // to BEF, clear CEF, and copy COPR to LOPR").
    // The VALUE is latched on the swap (_swapBanks), but the REGISTER is written
    // here, one frame later, for the same reason as the EDSR shift: our swap runs
    // one frame early. If it were written on the swap, the CPU would see LOPR == COPR
    // ALWAYS and the register would be useless, which is exactly the opposite of what
    // it exists for (the command table address processed at the END OF THE PREVIOUS
    // FRAME). Latching the value also saves it from the COPR <- 0 that the PTMR hook in
    // bus.js does on every trigger write: the CPU runs BETWEEN two plot() calls, so
    // reading COPR here would already find it overwritten with 0.
    if(this->lastSwap)
    {
        this->_setReg(0x10, this->_reg(0x10) >> 1);   // BEF <- CEF, CEF <- 0
        this->_setReg(0x12, this->_loprPending);    // LOPR <- COPR of the previous frame
    }

    // The manual erase of the frame before, on the bank it displayed (#161, latchChange); this frame's is taken at its end.
    if(this->_eraseField) this->_eraseDisplay();
    this->_eraseField = false;

    this->lastPlot = this->_mustPlot();
    this->lastErase = false;
    if(this->lastPlot)
    {
        this->_erase();             // VIDSoftVdp1DrawStartBody -> EraseFrameBuffer
        this->_drawCommands();    // Vdp1DrawCommands on the draw bank
    }

    this->_buildEraseVBlank();     // Vdp2VBlankOUT: VBE arms the erase of the next frame
    this->_swapBanks();     // VIDSoftVdp1SwapFrameBuffer
    this->_eraseField = (this->_fbcr() & 0x3) == 0x2 && this->bus->vdp1EraseDisplayManual;
    this->bus->vdp1EraseDisplayManual = false;
    this->_refreshState();
}

// PTM 01B written: "drawing begins when the register is written", and written again during a drawing, drawing
// starts over from the head of the command table (ST-013-R3 4.3, p. 45). The drawing walks its list up to the next frame
// change, past the next V-Blank-OUT (changeCycle), where the change may cut it (plot). The 1-cycle mode's erase goes
// before it, as plot() did before #146; the V blank's is made by then (_eraseVBlank), and the start doesn't repeat it.
//? In the 1-cycle mode the console erases the bank while it is displayed (4.4, p. 48); the native erases the bank it is
//? about to draw into when the drawing starts, as it always did, so a second start in one field erases again.
void Vdp1::trigger(int64_t now)   //!wip, 03-12-2026
{
	this->_cutDrawing(now);
	this->_configureGeometry();
	this->_cramMode = this->_readModeCram();
	this->lastPlot = true;
	this->_erase();
	this->_beginDrawing(now);
	Scheduler* plan = this->bus->plan;
	// This frame's change, or the next frame's once it has passed (the frame starts at V-Blank-IN).
	//? The next field is taken as long as this one, as in plot().
	int64_t nextChange = this->changeCycle();
	if(nextChange <= now) nextChange += plan->cyclesPerFrame;
	this->_drawUntil = nextChange;
	this->walkTo(now);
}

// A drawing starts at `now`: its list's top, COPR 0 and CEF 0 (_drawCommands' start), and its time from here.
void Vdp1::_beginDrawing(int64_t now)
{
	this->_activeDraw = false;
	this->_drawAt = now;
	this->_drawFrac = 0;
	this->_drawEndAt = -1;
	this->drawStarted = now;
	this->drawEnded = -1;
	// The start's own state (CEF 0, COPR 0, the list's top) with no table read yet: walkTo reads each at its fetch.
	this->_drawCommands(std::numeric_limits<double>::infinity(), now);
}

// The drawing in progress ends at `now` without its draw end: a frame change, a new start or ENDR. COPR keeps the
// table it was at (4.8, p. 55); CEF stays 0 and no interrupt comes.
void Vdp1::_cutDrawing(int64_t now, bool atChange)
{
	if(!this->_activeDraw) return;
	this->walkTo(now);   // the tables fetched before the cut are drawn
	if(atChange && SystemBus::alertHook && this->_activeDraw && (this->_drawEndAt < 0 || this->_drawEndAt > now))
		SystemBus::alertHook("vdp1-overload", 0x05C00000 + this->_drawAddr, 32, "the VDP1's list was not drawn by the frame's change");
	this->bus->plan->cancel(EV_VDP1_END);
	this->_drawEndAt = -1;
	this->_activeDraw = false;
	this->drawEnded = -1;
}

// ENDR (10000CH) written at `now`: the manual has it force the drawing then in progress to stop, and that an interrupted
// drawing cannot be resumed (ST-013-R3 4.5, p. 51). The draw end command isn't fetched, so CEF stays 0 and no draw end
// interrupt comes (4.6, p. 52), and COPR holds the address—scaled by 1/8H—of whichever command table was cut short
// (4.8, p. 55): the table the walk is at. The tables whose fetch starts by the write are drawn; a drawing whose draw end
// command's fetch has ended by then is over, and its EV_VDP1_END raises CEF as usual.
//? The manual says the termination occurs in roughly 30 clock cycles after the data write (p. 51): the
//? native stops at the write, so a table whose fetch would start in those cycles (a table takes 16.471, #157) is not
//? read, and a table whose fetch has started is drawn whole, not to the dot the console was at (walkTo's grain). What
//? data other than 0000H does isn't said either: any write ends it. Neither is measured on a console.
void Vdp1::forceEnd(int64_t now)
{
	if(!this->_activeDraw) return;
	this->walkTo(now);
	if(!this->_activeDraw || (this->_drawEndAt >= 0 && this->_drawEndAt <= now)) return;
	this->_cutDrawing(now);
}

// EV_VDP1_END: either the next table's fetch is due (walkTo's wake) or the draw end command's fetch has ended. "When
// the draw end command is fetched, the VDP1 sets CEF to 1 and generates an interrupt signal" (4.6, p. 52), and COPR
// holds the draw end table's address (4.8, p. 55).
void Vdp1::drawEndEvent()
{
	if(!this->_activeDraw) return;
	if(this->_drawEndAt < 0) { this->walkTo(this->bus->plan->cycle); return; }
	this->_setReg(VDP1_EDSR, this->_reg(VDP1_EDSR) | VDP1_EDSR_CEF);
	this->_setReg(VDP1_COPR, this->_drawEndCopr);
	this->drawEnded = this->_drawEndAt;
	this->_drawEndAt = -1;
	this->_activeDraw = false;
	this->bus->vdp1EndDraw();
}

// THE WALK KEEPS THE CLOCK (#146). The VDP1 reads each table when its fetch starts, so it sees what the CPU and the
// SCU DMA have written by then and nothing later: Sega Rally starts an SCU DMA that writes its list at V-Blank-IN and
// its drawing (PTM 10B) at the change a line later, and a walk of the whole list at the start read the tables before
// the DMA's writes had landed (the car missing at frames 1800 and 2700 of the ten-game A/B). Every table whose fetch
// starts by `now` is read and drawn; the SCU DMA is first brought to `now` (its writes are lazy, #126); the next
// table's fetch is EV_VDP1_END's wake, and COPR stands at the last table fetched ("continually updated during command
// processing", 4.8, p. 55). The walk stops at _drawUntil, the next frame change.
//? A table's dots are put when its fetch starts, not one at a time over its time: a write to VRAM inside one table's
//? drawing reaches it whole or not at all (a host grain, as before #146 for the whole list).
void Vdp1::walkTo(int64_t now)
{
	if(!this->_activeDraw || this->_drawEndAt >= 0) return;
	if(this->_drawAt <= now && this->_drawAt < this->_drawUntil)
	{
		// The SCU DMA's writes up to now. A write of its own that starts a drawing (PTMR) runs that one's walk here,
		// and this walk then goes on from its state.
		this->bus->scuDmaCatchUp(now);
		if(!this->_activeDraw || this->_drawEndAt >= 0) return;
		// A table's fetch is a read of VRAM, and the DMA's burst is writes into it: "accesses are arbitrated, with writes
		// normally given priority over reads", and a DMA's burst runs continuously (ST-013-R3, "access", p. vi), so the
		// fetches in the burst wait for its end. Virtua Cop starts its drawing at the change with its slave's DMA of the
		// list 2,787 cycles in, linked out of order: read beside the burst, the second table was still the last frame's.
		//? The engine writes a unit a cycle (#126, not measured), so the burst leaves no cycle for a read; a slower one
		//? would leave some. The manual gives no time past the burst: the fetch is made at its end. Nor does it set the
		//? reads apart, so a part's pattern and colour reads wait too on the console: here only a table's fetch does, the
		//? table being drawn when the burst starts isn't lengthened, and the CPUs' accesses take nothing from it.
		int64_t from = 0, to = 0;
		const bool burst = this->bus->scuDmaVdp1VramBurst(from, to);
		int64_t until = std::min(now + 1, this->_drawUntil);
		if(burst) until = std::min(until, from);
		if(this->_drawAt < until) this->_drawCommands(std::numeric_limits<double>::infinity(), until);
		if(burst && this->_drawAt >= from && this->_drawAt < to) { this->_drawAt = to; this->_drawFrac = 0; }
	}
	if(this->_activeDraw && this->_drawEndAt < 0 && this->_drawAt < this->_drawUntil)
	{
		this->bus->plan->scheduleIn(EV_VDP1_END, this->_drawAt);
		// The master may be running a segment past it (a PTMR write's walk): it is cut there (stepsBlock).
		this->bus->segmentCut = true;
	}
}


// A table's time, in VDP1_COST_UNIT, past _drawAt: the whole cycles move _drawAt, the fraction is kept for the next
// (#157: a table is 16.471 cycles).
void Vdp1::_advanceDraw(int64_t cost)
{
	this->_drawFrac += cost;
	this->_drawAt += this->_drawFrac / VDP1_COST_UNIT;
	this->_drawFrac %= VDP1_COST_UNIT;
}

// --- The composing thread's copies (#162) ---

// What publishSpriteLayer() leaves in the VDP1: its scratch, which the state holds. The bank's geometry and the colour RAM mode are not
// copied: configureOutput() set them on the machine's VDP1, and the core's drawing may have set them again since.
void Vdp1::copyOutput(const Vdp1& from)
{
	this->_spi = from._spi;
	this->_pris = from._pris;
	this->_ccrs = from._ccrs;
}

// What publishSpriteLayer() and publishSpriteWindow() read of the VDP1 itself: the display bank, FBCR's bits at the switch and
// since, and the output's size (a VRESO of 11B keeps the height there was).
void Vdp1::copyComposeInput(const Vdp1& from)
{
	this->_fbDisplay = from._fbDisplay;
	this->_fbcrSwitch = from._fbcrSwitch;
	this->_fbcrDisplay = from._fbcrDisplay;
	this->workerMode = from.workerMode;
	if(this->width != from.width || this->height != from.height)
	{
		this->width = from.width;
		this->height = from.height;
		this->fb.resize(static_cast<size_t>(this->width) * this->height * 4);
	}
}

void Vdp1::configureOutput()
{
	this->_configureGeometry();
	this->_configureResolutionTv();
	this->_cramMode = this->_readModeCram();
}

// The sprite window's source (#27): the VDP2 takes the sprite window from the most significant bit of the
// sprite data it reads from the VDP1's framebuffer (ST-058-R2 p.187, Figure 8.5), so before the VDP2 renders,
// bus.vdp2SpriteWin gets, per screen pixel, that bit of the display bank's word under it, read as
// _composeOutput() reads it (the same geometry, and the pixel doubled when the screen asks for more than the
// bank has). An 8-bit bank has no such bit for the window (types 8-F, p.187 names 2-7): all 0. Whether the
// window is obtained at all (SPWINEN, SPCLMD, the type) is SPCTL's, a VDP2 register, so the VDP2 decides it
// (Vdp2::_testWindowSprite).
//ok, 22-11-2026
void Vdp1::publishSpriteWindow()
{
	this->_configureGeometry();
	this->_configureResolutionTv();
	auto& mask = this->bus->vdp2SpriteWin;
	mask.assign(static_cast<size_t>(this->width) * this->height, 0);
	if(this->_fbBpp != 2) return;
	const bool dupX = this->width > this->_fbWidth;
	const bool dupY = this->height > this->_fbHeight;
	for(uint32_t y = 0; y < this->height; y++)
	{
		const uint32_t rowFb = (dupY ? (y >> 1) : y) * this->_fbWidth;
		for(uint32_t x = 0; x < this->width; x++)
		{
			const uint16_t pix = this->_fbRead(this->_fbDisplay, rowFb + (dupX ? (x >> 1) : x));
			mask[static_cast<size_t>(y) * this->width + x] = static_cast<uint8_t>(pix >> 15);
		}
	}
}

// FBCR's bits that vary when the frame buffer is switched (ST-013-R3 p.35): EOS (bit 4, p.44), DIE
// (bit 3) and DIL (bit 2). _swapBanks latches them; the drawing reads the latch (#48).
namespace
{
	constexpr uint16_t FBCR_EOS = 0x0010;
	constexpr uint16_t FBCR_DIE = 0x0008;
	constexpr uint16_t FBCR_DIL = 0x0004;
	constexpr uint16_t FBCR_AT_SWITCH = FBCR_EOS | FBCR_DIE | FBCR_DIL;
}

// TVMR sets the size and depth of the bank (VIDSoftVdp1DrawStartBody).
// DIE is the one the last switch latched (#48), as the bank being drawn uses it.
void Vdp1::_configureGeometry()
{
    const uint16_t tvmr = this->_tvmr();
    this->_interlaced = (this->_fbcrSwitch & FBCR_DIE) ? 2 : 1;   // DIE: double interlace
    if(tvmr & 0x1)   // TVM0: 8 bits per pixel framebuffer
    {
        if(tvmr & 0x2) { this->_fbWidth = 512;  this->_fbHeight = 512; }   // TVM1: rotation
        else           { this->_fbWidth = 1024; this->_fbHeight = 256; }   // normal high resolution
        this->_fbBpp = 1;
    }
    else             // 16 bits per pixel: RGB555 with MSB or palette index
    {
        this->_fbWidth = 512; this->_fbHeight = 256; this->_fbBpp = 2;
    }
}

// VDP2 Color RAM mode (RAMCTL bits 12-13). Only used for the output.
uint32_t Vdp1::_readModeCram()
{
    const auto& r = this->bus->vdp2Regs;
    if(r.empty()) return 0;   // the JS: no VDP2 registers (null)
    return (((static_cast<uint16_t>(r[0x0E]) << 8) | static_cast<uint16_t>(r[0x0F])) >> 12) & 0x3;
}

// OUTPUT geometry (this.width/this.height): it is NOT set by the VDP1, it is set by the
// VDP2's TVMD (180000H), because on the HW the one that reads the VDP1 framebuffer and puts
// it on screen is the VDP2. It is decoded here, against bus.vdp2Regs, for the same reason that
// _readModeCram() and _composeOutput() read RAMCTL and SPCTL: the VDP1 output depends
// on the VDP2 config and this file already reads it straight from the bus.
// The HRESO/VRESO tables and the reason for the hi-res crop are in vdp2.js
// (_configureResolution).
// It MUST match vdp2.width/vdp2.height: index.html composes the two
// outputs pixel by pixel onto the SAME ImageData (drawTv()), so if the widths
// do not match the sprites come out shifted diagonally.
//ok, 16-07-2026
void Vdp1::_configureResolutionTv()
{
    // The geometry comes from the BUS (bus.tvGeometry), which is the only source: the VDP2 uses
    // exactly the same one. Having it copied here was the bug of 25-07-2026 — the hi-res
    // debt was paid off in vdp2.js and this file was left with the crop to half,
    // so the VDP2 rasterized 640 and the VDP1 320 onto the same image.
    const auto g = this->bus->tvGeometry();
    if(!g) return;
    const uint32_t width = g.width;
    const int32_t height = g.height;
    if(width == this->width && (height < 0 || static_cast<uint32_t>(height) == this->height)) return;
    this->width = width;
    if(height >= 0) this->height = static_cast<uint32_t>(height);
    this->fb.resize(this->width * this->height * 4);
}

// PTMR: 00B = idle, 01B = plot on write, 10B = plot on every frame change.
// The two modes are NOT sampled the same way:
//   - PTM=10B: a drawing starts by itself when the frame begins. It is a
//     LEVEL and it is sampled here, once per frame. We look at BIT 1 and not "== 2"
//     to also cover the forbidden 11B, same as Mednafen (md_vdp1.c:988,
//     if(PTMR & 0x2) StartDrawing() on the frame-change path).
//   - PTM=01B: a drawing starts when the register is WRITTEN. It is an EDGE: one
//     drawing per write. The one that sees the write is the bus, so the edge is
//     detected by the PTMR hook in bus.js -same pattern as FBCR- and here the
//     request is only consumed. Sampling the level was the bug: a game that writes
//     PTMR=1 and then PTMR=0 lost the drawing forever.
// The request is ALWAYS consumed, even if PTM is 10B, so that it does not leak into a
// later frame and trigger an extra drawing.
bool Vdp1::_mustPlot()
{
    const bool request = this->bus->vdp1PlotRequest;
    this->bus->vdp1PlotRequest = false;
    return (this->_ptmr() & 0x2) != 0 || request;
}

// THE ERASE IN THE V BLANK (#315). The erase and change with VBE, FBCR 11B ("Erase by V-blank and change in next
// field", ST-013-R3 4.2, p. 39; VBE only with FCM 1 and FCT 1, 4.1, p. 36), erases in the V blank, which has time for so
// many dots. An area takes (X3 - X1 + 1) x (Y3 - Y1 + 1) x 8 of them, X1 and X3 the registers' values (p. 49), and past
// them p. 49 has the program fill what is left with polygons at the drawing's start. So the erase goes row by row from the
// area's top, each from X1 on, until its dots run out, and what is below keeps what was drawn there.
// How many dots: the console's, not the manual's. The manual has (the raster's dots - 200) x (the field's rasters - the
// rasters displayed) (Table 4.4, p. 49; Table 4.5's figures, p. 50), the time it guarantees. The console goes on for some
// ten rows more at 224 lines and four at 240: (the raster's dots - 60) x (the field's rasters - those displayed - 1).
// Measured with saturn-fullset's mic3d_clear_erase0, 6 and 9 on a US console, 08-12-2026 (its docs/decisions.md, #381):
//                 the first rows kept    this rule    Table 4.5
//   320 x 224     191                    190.9        179.3
//   352 x 224     186, the row above it from dot 268 (+-15) on    185.8 (280 dots of row 185)    175.5
//   352 x 240     108, the same from dots 168 to 176 on    107.6 (200 dots of row 107)    103.5
// and #111's batch there: 111.05 at 320 x 240 (110.5 here), and 640 and 704 as 320 and 352. OutRunners Saturn at
// 320 x 224 (US Model 2, 21-12-2026) kept the bottom ~15 % of the screen: 33 rows of 224 by this rule, 45 by the table.
// The erase made in the display, the 1-cycle mode's (FBCR 000B) and the manual erase's (010B, #161), both with VBE 0,
// runs while the frame buffer is displayed in the normal and high-resolution modes (4.4, p. 48) and reaches the whole
// area, as before.
//? PAL isn't measured: the rule is taken with its 313 rasters. Every mode's whole screen fits there, by the table too.
//? Interlace: the console's pictures fit one raster less in NTSC's 262 raster fields (#111's batch), and mode 7's 186 the
//? whole 263. Which field each picture caught isn't known: the 263 rasters are kept.
//? The exclusive monitor's two modes (31KC 320 x 480, HDTV 352 x 480) aren't measured: Table 4.5's figures, at either
//? width of HRESO's.
//? NTSC with 256 lines (VRESO 10B is PAL's, ST-058-R2 p. 17) and VRESO 11B have no row: the whole area is erased.
// In the rotation and HDTV modes (TVMR's TVM bits 1 and 2, Table 4.2, p. 37) there is no erase in the display: "erase/write
// cannot be performed on the frame buffer during display" there (p. 48), so the 1-cycle and the manual erases are the
// blank's too and stop at the same dots (#318). p. 48 also names the enlarged or reduced frame buffer: it is read so by
// the VDP2's rotation data, which only the rotation modes take (p. 15), so the rotation bit has it.
//? The console's figures above are VBE's erase in non-rotated modes; that rotation and the 1-cycle and manual erases
//? share them isn't measured.
//? Where in the blank the erase runs isn't modelled: it is made whole at the blank's end (_eraseVBlank). The bank is the
//? displayed one until the change, so neither the CPU nor a drawing can see it half erased.
namespace
{
	// The raster's dots at 320 and 352 (Table 4.4, ST-013-R3 4.4, p. 49), which 640 and 704 share.
	constexpr uint32_t ERASE_RASTER_DOTS_320 = 1708;
	constexpr uint32_t ERASE_RASTER_DOTS_352 = 1820;
	// What the console's erase loses: dots of each raster (the manual's formula has 200) and rasters of the blank.
	constexpr uint32_t ERASE_LOST_DOTS = 60;
	constexpr uint32_t ERASE_LOST_RASTERS = 1;
	// Table 4.5, "dots usable for the V blank erase, when non-interlaced" (p. 50), the exclusive monitor's two.
	constexpr uint32_t ERASE_VBLANK_31KC_320_480 = 29340;
	constexpr uint32_t ERASE_VBLANK_HDTV_352_480 = 53136;
	// The rasters displayed by VRESO 00B, 01B and 10B (ST-058-R2 p. 17).
	constexpr uint32_t ERASE_DISPLAYED[] = { 224, 240, 256 };
	// TVMR's rotation and HDTV bits (Table 4.2, p. 37): the modes with no erase in the display.
	constexpr uint16_t TVMR_BLANK_ERASE_ONLY = 0x6;
	// No limit: the erase made in the display, and the modes Table 4.5 has no row for.
	constexpr uint32_t ERASE_WHOLE_AREA = 0;
	// The dots an area's row takes per unit of X3 - X1 + 1 (p. 49).
	constexpr uint32_t ERASE_ROW_UNIT = 8;
}

// EraseFrameBuffer: paints with EWDR the rectangle (EWLR)-(EWRR) of the draw
// bank. Literal port of VIDSoftVdp1EraseFrameBuffer (vidsoft.c):
//    if(((regs->FBCR & 2) == 0) || manualerase) { ...erase...; manualerase = 0; }
// FCM=0 is "1-cycle mode" and erases on every plot. With FCM=1 the erase is on the
// EDGE and only happens if someone asked for it: on the system clock nobody does, the V
// blank having made its own on the display bank (_eraseVBlank, #329). What asks is the VBE at
// the close of a rig's frame (see _buildEraseVBlank), and the VDP1 worker's message.
void Vdp1::_erase(bool displayed)
{
    if(!displayed && (this->_fbcr() & 0x2) != 0 && !this->bus->vdp1EraseManual) return;

    // With FCM 1 the erase here is the one VBE asked for, made in the V blank, and it reaches the dots the blank has
    // time for (#315); the 1-cycle mode's, and the bank it displayed handed back, are made in the display, but for the
    // rotation and HDTV modes (#318).
    const bool vblank = !displayed && (this->_fbcr() & 0x2) != 0;
    // In worker mode the actual fill is done by the worker on ITS banks; here only
    // the request is consumed and the trace is left (lastErase), as always.
    if(!this->workerMode) this->_eraseFill(this->bus->vdp1Fb, vblank ? this->_eraseVBlankDots() : this->_eraseDisplayDots(),
                                           displayed ? this->_eraseShown : this->_eraseRegsNow());
    this->bus->vdp1EraseManual = false;
    this->lastErase = true;
}

// The manual erase's (#161): the display bank, which the CPU can't reach (Figure 2.1's note 2, p. 18). It is made in the
// field's display (FBCR 010B, VBE 0: 4.4, p. 48), so it reaches the whole area, but for the rotation and HDTV modes.
void Vdp1::_eraseDisplay()
{
    if(!this->workerMode) this->_eraseFill(this->_fbDisplay, this->_eraseDisplayDots(), this->_eraseRegsNow());
}

// The dots of an erase that the normal and high-resolution modes make in the display (#318).
uint32_t Vdp1::_eraseDisplayDots()
{
    return (this->_tvmr() & TVMR_BLANK_ERASE_ONLY) ? this->_eraseVBlankDots() : ERASE_WHOLE_AREA;
}

// The dots the V blank's erase has time for in the display mode TVMD asks for, or ERASE_WHOLE_AREA in the modes with no
// figure.
uint32_t Vdp1::_eraseVBlankDots()   //ok, 22-12-2026
{
    const auto& r = this->bus->vdp2Regs;
    if(r.size() < 2) return ERASE_WHOLE_AREA;
    const uint32_t tvmd = (static_cast<uint32_t>(r[0x00]) << 8) | r[0x01];
    // TVMD (ST-058-R2 pp. 16-17): HRESO in bits 2-0, its bit 0 the 352 and 704 dots' clock; VRESO in bits 5-4.
    const uint32_t hreso = tvmd & 0x7, vreso = (tvmd >> 4) & 0x3;
    const bool wide = (hreso & 0x1) != 0, pal = this->bus->isPal();
    // HRESO 1xxB: the exclusive monitor, which ignores VRESO (p. 17): 31KC at 320 and 640, HDTV at 352 and 704.
    if(hreso & 0x4) return wide ? ERASE_VBLANK_HDTV_352_480 : ERASE_VBLANK_31KC_320_480;
    if(vreso > (pal ? 2u : 1u)) return ERASE_WHOLE_AREA;
    const uint32_t rasters = pal ? SystemBus::FIELD_LINES_PAL : SystemBus::FIELD_LINES_NTSC;
    return ((wide ? ERASE_RASTER_DOTS_352 : ERASE_RASTER_DOTS_320) - ERASE_LOST_DOTS)
        * (rasters - ERASE_DISPLAYED[vreso] - ERASE_LOST_RASTERS);
}

Vdp1::EraseRegs Vdp1::_eraseRegsNow()
{
    return {this->_ewdr(), this->_ewlr(), this->_ewrr()};
}

void Vdp1::_eraseFill(std::vector<uint8_t>& fb, uint32_t dots, const EraseRegs& regs)
{
    {
        const uint16_t ewdr = regs.ewdr, ewlr = regs.ewlr, ewrr = regs.ewrr;
        // X1 counts in 8 dots at 16 bits a dot and in 16 at 8 (ST-013-R3 pp. 46-47), as X3 does below (#343).
        const uint32_t x1 = ((ewlr >> 9) & 0x3F) * (this->_fbBpp == 2 ? 8 : 16);
        const uint32_t y1 = ewlr & 0x1FF;
        uint32_t h = (ewrr & 0x1FF) + 1;
        if(h > this->_fbHeight) h = this->_fbHeight;
        // The V blank's erase (#315): the rows its dots reach, from the area's top, each taking (X3 - X1 + 1) x 8 of
        // them with the registers' X1 and X3 (p. 49), and what is left of them in the row after the last whole one.
        uint32_t rest = 0;
        if(dots != ERASE_WHOLE_AREA)
        {
            const uint32_t regX1 = (ewlr >> 9) & 0x3F, regX3 = (ewrr >> 9) & 0x7F;
            //? With X1 at or past X3 the manual has the erase cover one dot (p. 47), which _eraseFill doesn't write
            //? either: a row is taken to cost one unit then.
            const uint32_t perRow = (regX3 >= regX1 ? regX3 - regX1 + 1 : 1) * ERASE_ROW_UNIT;
            if(h > y1 && dots / perRow < h - y1)
            {
                h = y1 + dots / perRow;
                rest = dots % perRow;
            }
        }

        // The rectangle is painted with ONE repeated value over contiguous rows, so
        // the first row is written and the rest are block-copied with copyWithin.
        // It used to be one call to _fbWrite PER PIXEL: at 352x224 that is 78,848
        // calls per erase, and since the VBE fix (27-07-2026) SF Alpha erases
        // on EVERY frame, not once in a while. Bit-identical by construction: the
        // exact same bytes are written in the same memory order.
        // EWDR's two bytes: a word's at 16 bits a dot; at 8, the upper byte is the even X dots' and the lower the odd
        // ones' (the register's figure, ST-013-R3 4.4) (#343). X1 is even either way, so a pair starts at its dot.
        const uint8_t hi = (ewdr >> 8) & 0xFF, lo = ewdr & 0xFF;
        const auto paint = [&fb, hi, lo](uint32_t from, uint32_t bytes)
        {
            if(hi == lo) std::fill(fb.begin() + from, fb.begin() + from + bytes, hi);
            else for(uint32_t o = from; o < from + bytes; o += 2){ fb[o] = hi; fb[o + 1] = lo; }
        };
        if(this->_fbBpp == 2)
        {
            // The lower right's X3 is defined in ST-013-R3, 4.4, p. 47 as the register setting multiplied by 8,
            // minus 1: the area ends before dot X3 * 8. Yabause's + 8 erased eight dots more; the console's erase
            // of X1 1, X3 20 (dots 8 to 159) over 104 lines writes 15,808 words (sdk/tests/clock_change, #153).
            uint32_t w = ((ewrr >> 6) & 0x3F8);       // ((EWRR >> 9) & 0x7F) * 8
            if(w > this->_fbWidth) w = this->_fbWidth;
            if(w > x1)
            {
                const uint32_t o0 = (y1 * this->_fbWidth + x1) * 2;
                const uint32_t bytesWidth = (w - x1) * 2;
                const uint32_t step = this->_fbWidth * 2;
                if(h > y1)
                {
                    paint(o0, bytesWidth);
                    for(uint32_t y = y1 + 1; y < h; y++)
                    {
                        // copyWithin(target, start, end)
                        // In JS: array.copyWithin(target, start, end)
                        // In C++: std::copy_n(array.begin() + start, end - start, array.begin() + target)
                        uint32_t target = o0 + (y - y1) * step;
                        std::copy_n(fb.begin() + o0, bytesWidth, fb.begin() + target);
                    }
                }
                // The V blank's dots left past the last whole row (#315), a word each.
                if(rest) paint(o0 + (h - y1) * step, std::min(rest * 2, bytesWidth));
            }
        }
        else
        {
            //? In 8bpp Yabause recomputes the width as (EWRR >> 9) * 16 and does not
            //? clamp it again (it gets away with a per-pixel range check). Here we
            //? clamp it to the bank width, which is equivalent and does not overflow rows.
            uint32_t w = (ewrr >> 9) * 16;
            if(w > this->_fbWidth) w = this->_fbWidth;
            for(uint32_t y = y1; y < h; y++)
                if(w > x1) paint(y * this->_fbWidth + x1, w - x1);
            // The V blank's dots left past the last whole row (#315): in 8 bits a write erases two dots (p. 47).
            if(rest && w > x1)
            {
                paint(h * this->_fbWidth + x1, std::min(rest * 2, w - x1));
            }
        }
    }
}

// VBE (TVMR bit 3): with manual bank change, the erase is requested by the VBlank.
// Port of Vdp2VBlankOUT (vdp2.c), which evaluates it AFTER the frame's plot:
//    if((Vdp1Regs->FBCR & 2) && (Vdp1Regs->TVMR & 8)) manualerase = 1;
// That is: it arms the erase of the NEXT frame, not the current one. Only for a rig with no system clock (_plotWhole),
// whose frame has no blank to make it in: on the clock it is _eraseVBlank's.
// ==== chunk vdp1_02 ====
void Vdp1::_buildEraseVBlank()
{
	if((this->_fbcr() & 0x2) && (this->_tvmr() & 0x8)) this->bus->vdp1EraseManual = true;
}

// THE V BLANK'S ERASE, ON THE SYSTEM CLOCK (#329), at the blank's end (latchChange). It falls on the bank displayed until
// then, and the change that follows hands that bank over erased (ST-013-R3 4.2, p. 39, the erase and change), so whoever
// reads it from the change on finds EWDR in it, the CPU, a DMA or a save state, whether or not a drawing starts. Until
// this, the blank only asked for it and the next drawing's start erased the bank drawn: saturn-fullset's vdp1_vbe_sweep,
// which starts none, read every dot kept with VBE set on time (cheviman/saturn-fullset#977), and a drawing started
// later wiped what the CPU had written into the bank since the change.
// With no change to follow it is still the display bank's, and the next field shows it erased: the console's (saturn-
// fullset's docs/decisions.md, #46 and #593, 08-12-2026: VBE left set at a blank with no change blanked the area on the
// screen, and VBE 0 there left it). The old way left the display bank whole and erased the one being drawn.
// VBE's level is the one it had at the first H-Blank-IN after V-Blank-IN: the one the bus kept when TVMR was written past
// it, or the register's when it wasn't. FCM is FBCR's as V-Blank-OUT takes it, written anywhere in the blank (#212).
// EWDR, EWLR and EWRR are the registers' at V-Blank-OUT, so a write from line 0 on is the next blank's.
//? The manual gives the three the switch of the frame buffers as their time (System Register Settings Switch Timing,
//? p. 35), which may mean a write in the blank waits for the erase after this one: not measured.
//? The manual has VBE only with FCM 1 and FCT 1 (4.1, p. 36). The console's blanks with no change had FCT 1 still in
//? FBCR, used up by the change before; VBE with FCT 0 isn't measured, and erases here as it did.
void Vdp1::_eraseVBlank()   //!wip, 22-12-2026
{
	this->lastErase = false;
	const bool vbe = this->bus->vdp1VbeTaken ? this->bus->vdp1VbeKept : (this->_tvmr() & 0x8) != 0;
	if((this->_changeFbcr & 0x2) == 0 || !vbe) return;
	// In worker mode the banks are the worker's, and its frame has no blank either: it is asked for as before, for the
	// message to carry (vdp1_worker's eraseManual) and the worker's next drawing to make.
	//? The worker isn't in the build (#146): there the bank would still come back whole until a drawing starts.
	if(this->workerMode) { this->bus->vdp1EraseManual = true; return; }
	this->_configureGeometry();   // TVMR as the blank leaves it: _eraseFill goes by the bank's width and depth
	this->_eraseFill(this->_fbDisplay, this->_eraseVBlankDots(), this->_eraseRegsNow());
	this->lastErase = true;
}

// SwapFrameBuffer: literal port of VIDSoftVdp1SwapFrameBuffer (vidsoft.c):
//    if(((Vdp1Regs->FBCR & 2) == 0) || manualchange) { swap; manualchange = 0; }
// FCM=0 swaps on every frame. With FCM=1 the change is on the EDGE: only if the
// FBCR write asked for it (bus.vdp1ChangeManual, see the hook in bus.js), and the
// request is consumed. Sampling the level here was the ghosting bug: with FBCR=3
// held, it swapped on every frame instead of only once.
// Swaps CONTENTS, not references (see the constructor comment).
bool Vdp1::_swapBanks()
{
	if((this->_fbcr() & 0x2) != 0 && !this->bus->vdp1ChangeManual) { this->lastSwap = false; return false; }
	this->bus->vdp1ChangeManual = false;
	this->_changeBanks(static_cast<uint16_t>(this->_fbcr()));
	return true;
}

// The change itself: the banks, and the settings of the FBCR it took that change with them.
void Vdp1::_changeBanks(uint16_t fbcr)
{
	// In worker mode the copies do not run: the banks with real content live in the
	// worker (which does this same swap on its own) and _fbDisplay is overwritten by its
	// reply. The latches and flags below do run, since they are what the CPU observes.
	if(!this->workerMode)
	{
		std::copy(this->bus->vdp1Fb.begin(), this->bus->vdp1Fb.end(), this->_fbTmp.begin());
		std::copy(this->_fbDisplay.begin(), this->_fbDisplay.end(), this->bus->vdp1Fb.begin());
		std::copy(this->_fbTmp.begin(), this->_fbTmp.end(), this->_fbDisplay.begin());
	}
	this->lastSwap = true;
	// EOS, DIE and DIL take effect here, at the switch, automatic (FCM 0) or asked for (FCM 1): the frame buffer
	// switching settings (p.35). The drawing after it reads them from the latch, so
	// a write between two commands or after the switch waits for the next one (#48).
	// The bank now displayed was drawn with the latch before this one (#68)
	this->_fbcrDisplay = this->_fbcrSwitch;
	this->_fbcrSwitch = fbcr & FBCR_AT_SWITCH;
	// LOPR: the bank change LATCHES COPR (the address of the last command
	// processed in this frame). The register is written in the next plot();
	// see the long comment up above.
	this->_loprPending = this->_reg(0x14);
}

// Status registers maintained by the VDP1 itself (the rest are written by the CPU).
// MODR = version 1 + PTM1 + FBCR(bits 4-1) + TVMR(bits 3-0), see Vdp1ReadWord.
void Vdp1::_refreshState()
{
	this->_setReg(0x16, 0x1000 | ((this->_ptmr() & 0x2) << 7) | ((this->_fbcr() & 0x1E) << 3) | (this->_tvmr() & 0xF));
}

// Walks the VDP1 command table and draws (see Vdp1DrawCommands in vdp1.c).
// ★ REENTRANT WITH A BUDGET (29-07-2026). Walks the list consuming up to
// `budget` commands and, if it did not reach END, SAVES THE STATE and returns false so that
// the caller resumes it. With `budget = Infinity` -the default- it behaves EXACTLY
// as before: a single pass from start to end.
//
// WHY THIS IS THE BASE OF THREE DEBTS AT ONCE. All three ask for the same thing -that the VDP1
// consume the list SPREAD OUT and not in one go- and that is why "they get paid off together or not at all":
//   1. COPR advancing during drawing. On hardware the address value keeps being updated throughout
//      command processing. Today it is set in one go on the last command.
//   2. ENDR (0x10000C). It aborts the drawing operation that is in progress (forceEnd, #158).
//   3. The pseudo draw continuation: splitting a large drawing over two frames.
//
// What 29-07-2026 left for later, the start at the trigger and the time over the console's clock, is #146 below;
// ENDR is forceEnd (#158). The pseudo draw continuation still waits.
//
// SINCE #146 the walk runs on the system clock: each table's fetch starts at _drawAt, the cycle the tables before it
// took (#157's figures: VDP1_TABLE_COST a table and what _drawQuad charges its lines, vdp1.h), and the walk stops at
// `until`, the next frame change,
// so what a change cuts is never drawn, and walkTo calls it with `until` just past the clock: a table is read when its
// fetch starts. The dots of a table are put then, ahead of the clock by its own time at most (a host grain: the
// console puts them one at a time); COPR moves with each fetch, and CEF and the draw end interrupt come on the end's
// cycle (EV_VDP1_END).
//!wip, 09-12-2026
bool Vdp1::_drawCommands(double budget, int64_t until)
{
	const bool timed = until != INT64_MAX;
	// If there is a drawing IN PROGRESS, it is resumed where it left off instead of restarting.
	if(!this->_activeDraw)
	{
		// Start of drawing: CEF is reset to '0'
		// when the frame buffers are changed or when drawing is started. ONLY the
		// CEF <- 0 goes here: the BEF <- CEF is triggered by the BANK CHANGE and lives in plot().
		// Mednafen does exactly this in StartDrawing() (md_vdp1.c:848, EDSR &= ~0x2).
		this->_setReg(0x10, this->_reg(0x10) & ~0x2);
		this->_setReg(0x14, 0);

		// localX/localY are NOT reset: like the clipping, they are register state and
		// persist between frames (Vdp1Draw() only resets addr, EDSR and COPR). In
		// practice every list starts with a Local Coordinate command anyway.
		this->commandsDrawn = 0;
		this->_drawAddr = 0; this->_drawGuard = 0; this->_drawReturn = -1;
		this->pxFrame = 0;
		this->_activeDraw = true;
	}

	uint32_t addr = this->_drawAddr;
	uint32_t guard = this->_drawGuard;
	int32_t addrReturn = this->_drawReturn;
	this->_pxSegment = 0;   // pixels put in THIS segment (charged by _drawLine)
	//? Yabause cuts at 2000 commands and marks it as "fix me"; we keep the
	//? 4000 limit this file already had so as not to truncate long lists.
	// On the system clock there is no such limit: a list that links to itself is walked until a change cuts it, its
	// end never fetched and CEF left at 0 (4.6, p. 53), each table taking its fetch's time.
	while(timed || guard++ < 4000)
	{
		if(timed && this->_drawAt >= until)
		{
			this->_drawAddr = addr; this->_drawGuard = guard; this->_drawReturn = addrReturn;
			return false;
		}
		// A loop (vdp1.h's VDP1_VRAM_TABLES): the drawing waits, unfinished, for the change or a new start. The count
		// stays at the limit, which the state's check reads (vdp1_state.cpp): counted on at each resume, a loop in manual
		// mode left it past any limit (#172).
		if(timed && guard >= VDP1_VRAM_TABLES)
		{
			if(SystemBus::alertHook) SystemBus::alertHook("vdp1-bad-command", 0x05C00000 + addr, 32, "a VDP1 command list that loops");
			this->_drawAddr = addr; this->_drawGuard = guard; this->_drawReturn = addrReturn;
			this->_drawAt = this->_drawUntil;
			return false;
		}
		if(timed) guard++;
		if(timed) this->_setReg(VDP1_COPR, static_cast<uint16_t>((addr >> 3) & 0xFFFF));   // its fetch starts now
		this->_drawCost = 0;
		// Budget exhausted and the list did NOT finish: the state is saved and we exit WITHOUT
		// raising CEF and WITHOUT Draw End, which is correct — CEF is set when
		// the walk has FETCHED the draw end command, and it has not got that far yet.
		// The budget is measured in PIXELS ACTUALLY PUT (_pxSegment, which _drawLine
		// increments). It is checked BETWEEN commands, so a segment can overshoot by what
		// the last one costs — which is what the hardware does: it does not split a command in half.
		//
		// ⚠ AND IN WORKER MODE THIS CHARGING CANNOT WORK, which is the architectural
		// limitation of the spreading: there the draw commands do NOT rasterize on this thread
		// (the pixels are put by the worker), so _drawLine is not called and _pxSegment stays
		// at 0. With a finite budget the walk would never cut.
		// It is not papered over with the area estimate: it was measured and it underestimates the peaks at 14-40%
		// (see _commandCost). A budget that underestimates is worse than none.
		// For the spreading to exist on the browser path, the WORKER has to
		// spread too -that is, reply in segments-, and that is redesigning the
		// VDP1<->worker coupling, not adding a line here.
		if(this->_pxSegment >= budget)
		{
			this->_drawAddr = addr; this->_drawGuard = guard - 1; this->_drawReturn = addrReturn;
			this->_setReg(0x14, (addr >> 3) & 0xFFFF);   // COPR: where it really stopped
			return false;
		}
		uint16_t ctrl = this->_r16(addr);
		if(ctrl & 0x8000) break;                 // END bit: end of the list
		const uint32_t tableAt = addr;   // #262: the table the viewers' record names
		if(!(ctrl & 0x4000))                     // SKIP bit: if it is not set, it is drawn
		{
			uint32_t type = ctrl & 0x000F;
			Command cmd = this->_readCommand(addr);
			if(this->viewOff)
			{
				if(this->viewOff & VIEW_NO_GOURAUD) cmd.pmod &= static_cast<uint16_t>(~PMOD_GOURAUD);
				if(this->viewOff & VIEW_NO_MESH) cmd.pmod &= static_cast<uint16_t>(~PMOD_MESH_BIT);
				if((this->viewOff & VIEW_NO_HALF) && (cmd.pmod & 3) == 3) cmd.pmod &= static_cast<uint16_t>(~3);
			}
			// pxFrame keeps the area estimate: it serves as an order of magnitude for the
			// probes, and in worker mode it is the only thing available. It does NOT drive the budget.
			this->pxFrame += this->_commandCost(type, cmd);
			// In worker mode the DRAW commands (0x0-0x7) do not rasterize here: the
			// pixels are put by the worker with this same state. The system ones
			// (clipping/local coords) DO run, because they are register state that
			// persists between frames; and the whole walk runs anyway, because out of it
			// come COPR, CEF and the Draw End that the CPU waits for in console time.
			switch(type)
			{
				case 0x0: if(!this->workerMode) this->_spriteNormal(cmd); break;
				case 0x1: if(!this->workerMode) this->_spriteScaled(cmd); break;
				case 0x2:
				case 0x3: if(!this->workerMode) this->_spriteDistorted(cmd); break;   // 3 = undocumented mirror of 2
				case 0x4: if(!this->workerMode) this->_polygon(cmd); break;
				case 0x5:
				case 0x7: if(!this->workerMode) this->_polyline(cmd); break;             // 7 = undocumented mirror of 5
				case 0x6: if(!this->workerMode) this->_line(cmd); break;
				case 0x8:
				case 0xB: this->_userClipping(cmd); break;          // B = undocumented mirror of 8
				case 0x9: this->_systemClipping(cmd); break;
				case 0xA: this->_localCoordinate(cmd); break;
				// Invalid command (0xC-0xF): aborts the list WITHOUT CEF and WITHOUT interrupt.
				// HERE THE HARDWARE PROVES YABAUSE WRONG. When the draw end command is
				// fetched, the VDP1 sets CEF to '1' and generates an interrupt
				// signal -the trigger is THE FETCH OF THE END COMMAND, not
				// "the list ran out"- and, even more explicitly: when no draw end
				// command sits in VRAM, or when one does and the jump mode makes it
				// impossible to fetch, CEF REMAINS '0'. An
				// invalid command cuts the list before reaching END: END is never
				// fetched, so CEF stays at 0 and there is no Draw End.
				// Yabause fires EDSR |= 2 + Vdp1DrawEnd() unconditionally here
				// (vdp1.c:507-510). Mednafen follows the hardware: on (CommandData[0] & 0xF)
				// >= 0xC it does "DrawingActive = false; goto Breakout;", without CEF and without IRQ,
				// and keeps the EDSR |= 0x2 + SCU_SetInt() for the END bit path
				// (md_vdp1.c:770-776). We go with the hardware.
				// LOPR does not go here either (it was another Yabause-ism): it is written
				// when the frame buffer is changed, and plot() takes care of that.
				default:
					this->_setReg(0x14, (addr >> 3) & 0xFFFF);      // COPR: when a draw run is
					// cut short, this holds the address of the command table
					// that ended abnormally, divided by 8H.
					// The drawing FINISHED (badly): without CEF and without Draw End, but finished — if
					// it stayed active, the next segment would resume it and walk it again.
					// On the clock its COPR was set at its fetch, and drawEnded stays -1.
					if(SystemBus::alertHook) SystemBus::alertHook("vdp1-bad-command", 0x05C00000 + tableAt, 32, "a VDP1 command of an undefined type ends its list");
					if(this->dotRecord) this->_recordTable(tableAt);
					this->_activeDraw = false;
					return true;
			}
			this->commandsDrawn++;
		}

		// Jump (JP, bits 12-13): 0=NEXT, 1=ASSIGN(CMDLINK), 2=CALL, 3=RETURN.
		switch((ctrl >> 12) & 0x3)
		{
			case 0: addr = (addr + 0x20); break;
			case 1: addr = (this->_r16(addr + 2) * 8); break;
			case 2:
				if(addrReturn == -1) addrReturn = (addr + 0x20);
				addr = (this->_r16(addr + 2) * 8);
				break;
			case 3:
				if(addrReturn != -1) { addr = addrReturn; addrReturn = -1; }
				else addr = (addr + 0x20);
				break;
		}
		if(this->dotRecord) this->_recordTable(tableAt);
		// The table's fetch and what it drew (#157): the next fetch starts then.
		if(timed) this->_advanceDraw(VDP1_TABLE_COST + this->_drawCost);
	}

	// On the system clock the draw end command is fetched at _drawAt, and CEF, COPR and the interrupt come at the end
	// of its fetch, by EV_VDP1_END (drawEndEvent). The drawing stays in progress until then: a change before it cuts it.
	if(timed)
	{
		this->_drawAddr = addr; this->_drawReturn = addrReturn;
		this->_drawEndAt = this->_drawAt + (this->_drawFrac + VDP1_TABLE_COST) / VDP1_COST_UNIT;
		this->_drawEndCopr = static_cast<uint16_t>((addr >> 3) & 0xFFFF);
		this->bus->plan->scheduleIn(EV_VDP1_END, this->_drawEndAt);
		// The master may be running a segment past it (a PTMR write's walk): it is cut there (stepsBlock).
		this->bus->segmentCut = true;
		return true;
	}

	// End of drawing without the system clock (a rig): CEF <- 1 and COPR at the draw end table, in one go. On the
	// clock (above) COPR advances with each fetch and the end comes on its cycle (#146).
	this->_setReg(0x10, this->_reg(0x10) | 2);
	this->_setReg(0x14, (addr >> 3) & 0xFFFF);
	// Sprite Draw End: the hardware signals through the SCU that it finished the list. The
	// games' engines write a flag, start the plot and wait for the
	// handler to clear it; without this interrupt they spin forever.
	// Yabause sends it at the same point (vdp1.c, Vdp1Draw: EDSR |= 2 -> ScuSendDrawEnd).
	// Here at the same instant as the drawing: only a rig without the clock comes here (see bus.vdp1EndDraw).
	this->bus->vdp1EndDraw();
	this->_activeDraw = false;
	return true;
}
// #262: a table the walk fetched, with the dots it wrote since the one before and its time past the fetch.
void Vdp1::_recordTable(uint32_t addr)
{
	this->dotRecord->tables.push_back(addr);
	this->dotRecord->ends.push_back(this->dotRecord->dots.size());
	this->dotRecord->costs.push_back(this->_drawCost);
}

// ==== chunk vdp1_03 ====
uint32_t Vdp1::_commandCost(uint32_t type, const Command& cmd)
{
	// CMDSIZE (offset 0x0A): bits 13-8 = width/8, bits 7-0 = height. From the COMMAND, not from the
	// scanline state.
	uint32_t charWidth = ((cmd.size >> 8) & 0x3F) * 8;
	uint32_t charHeight = cmd.size & 0xFF;
	switch(type)
	{
		case 0x0:   // normal sprite: drawn at the char's size
			{ const auto v_ = std::abs(static_cast<int64_t>(charWidth) * static_cast<int64_t>(charHeight)); return v_ ? v_ : 1; }   // the JS: x || 1
		case 0x1:   // SCALED sprite: the on-screen size comes from the coordinates, and
		{           // it can be several times the char's (that is why CMDSIZE is not enough).
			int64_t w = std::abs(static_cast<int64_t>(cmd.xc) - static_cast<int64_t>(cmd.xa)) + 1;
			int64_t h = std::abs(static_cast<int64_t>(cmd.yc) - static_cast<int64_t>(cmd.already)) + 1;
			// The LARGER of the two is taken: with the zoom point mode the rectangle can
			// come in (xb,yb) instead of (xa,xc), and underestimating is the error we cannot
			// afford.
			{ const auto v_ = std::max(std::abs(static_cast<int64_t>(w) * static_cast<int64_t>(h)), std::abs(static_cast<int64_t>(charWidth) * static_cast<int64_t>(charHeight))); return v_ ? v_ : 1; }   // the JS: x || 1
		}
		case 0x2:
		case 0x3:   // distorted sprite: bounding box of the quad (A,B,C,D)
		case 0x4:   // polygon: same
		{
			int32_t xs[4] = { static_cast<int32_t>(cmd.xa), static_cast<int32_t>(cmd.xb), static_cast<int32_t>(cmd.xc), static_cast<int32_t>(cmd.xd) };
			int32_t ys[4] = { static_cast<int32_t>(cmd.already), static_cast<int32_t>(cmd.yb), static_cast<int32_t>(cmd.yc), static_cast<int32_t>(cmd.yd) };
			int32_t minX = *std::min_element(xs, xs + 4);
			int32_t maxX = *std::max_element(xs, xs + 4);
			int32_t minY = *std::min_element(ys, ys + 4);
			int32_t maxY = *std::max_element(ys, ys + 4);
			int64_t w = static_cast<int64_t>(maxX) - static_cast<int64_t>(minX);
			int64_t h = static_cast<int64_t>(maxY) - static_cast<int64_t>(minY);
			{ const auto v_ = std::abs(w * h); return v_ ? v_ : 1; }   // the JS: x || 1
		}
		case 0x5:
		case 0x7:   // polyline: the four sides
		case 0x6:   // line: one side. Chebyshev, which is what Bresenham walks.
		{
			auto sec = [](int32_t x1, int32_t y1, int32_t x2, int32_t y2) -> int64_t {
				return std::max(std::abs(static_cast<int64_t>(x2) - static_cast<int64_t>(x1)), std::abs(static_cast<int64_t>(y2) - static_cast<int64_t>(y1)));
			};
			if(type == 0x6) { const auto v_ = sec(static_cast<int32_t>(cmd.xa), static_cast<int32_t>(cmd.already), static_cast<int32_t>(cmd.xb), static_cast<int32_t>(cmd.yb)); return v_ ? v_ : 1; }   // the JS: x || 1
			const int64_t v_ = (sec(static_cast<int32_t>(cmd.xa), static_cast<int32_t>(cmd.already), static_cast<int32_t>(cmd.xb), static_cast<int32_t>(cmd.yb))
				+ sec(static_cast<int32_t>(cmd.xb), static_cast<int32_t>(cmd.yb), static_cast<int32_t>(cmd.xc), static_cast<int32_t>(cmd.yc))
				+ sec(static_cast<int32_t>(cmd.xc), static_cast<int32_t>(cmd.yc), static_cast<int32_t>(cmd.xd), static_cast<int32_t>(cmd.yd))
				+ sec(static_cast<int32_t>(cmd.xd), static_cast<int32_t>(cmd.yd), static_cast<int32_t>(cmd.xa), static_cast<int32_t>(cmd.already)));
			return static_cast<uint32_t>(v_ ? v_ : 1);   // the JS: x || 1, which in C++ is always 1
		}
		default:    // clipping and local coords paint nothing, but they cost their fetch
			return 1;
	}
}

// --- System commands ---

void Vdp1::_localCoordinate(const Command& cmd) { this->localX = static_cast<int32_t>(cmd.xa); this->localY = static_cast<int32_t>(cmd.already); }

// User clipping: rectangle (XA,YA)-(XC,YC).
void Vdp1::_userClipping(const Command& cmd)
{
	this->userX1 = static_cast<int32_t>(cmd.xa); this->userY1 = static_cast<int32_t>(cmd.already);
	this->userX2 = static_cast<int32_t>(cmd.xc); this->userY2 = static_cast<int32_t>(cmd.yc);
}

// System clipping (command type 0x9): sets ONLY the lower-right corner (XC,YC).
// The upper-left one is not set because the HW has it FIXED at (0,0) and the command
// does not even carry fields for it. The clipping window's
// lower-right corner is set by CMDXC and CMDYC, while the upper-left
// corner is pinned to (0,0); so the clip is described by writing the
// lower-right pair (XC, YC) into the command table, the UPPER-LEFT
// corner being FIXED at (0,0).
//? Here lived a sysX1 and a sysY1 that were written with 0 and read by NOBODY (they
//? were caught by orphans.mjs). They were not a lost clip: they were a copy of Yabause, which
//? has the same dead pair (vdp1.h:48-49; written in vidsoft.c:2384-2385 and
//? 3431-3432 and NEVER read, because its IsSystemClipped compares against the literal
//? 0 just like _partSetup, vidsoft.c:2691-2696). Mednafen simply
//? does not have them: only VDP1_SysClipX/SysClipY, which are the lower-right corner
//? (md_vdp1.c:291-294). Deleted: connecting them to the clip would have encoded a model
//? of false HW (that the corner can move) to silence the detector. //ok, 16-07-2026
void Vdp1::_systemClipping(const Command& cmd)
{
	this->sysX2 = static_cast<int32_t>(cmd.xc); this->sysY2 = static_cast<int32_t>(cmd.yc);
}

// --- Sprite draw commands ---

void Vdp1::_spriteNormal(const Command& cmd)
{
	uint32_t w = ((cmd.size >> 8) & 0x3F) * 8;
	uint32_t h = cmd.size & 0xFF;
	int32_t tlx = static_cast<int32_t>(cmd.xa) + this->localX;
	int32_t tly = static_cast<int32_t>(cmd.already) + this->localY;
	int32_t trx = tlx + static_cast<int32_t>(w - 1);
	int32_t try_ = tly;
	int32_t brx = tlx + static_cast<int32_t>(w - 1);
	int32_t bry = tly + static_cast<int32_t>(h - 1);
	int32_t blx = tlx;
	int32_t bly = tly + static_cast<int32_t>(h - 1);
	this->_drawQuad(cmd, tlx, tly, blx, bly, trx, try_, brx, bry);
}

// Scaled sprite: uses the zoom point (CMDCTRL bits 8-11) or two coordinates. Figure 6.2 (p.75): a centred side
// goes from XA - XB/2 to XA + (XB + 1)/2, rounding off what the manual calls the digits left of the point, read as the
// fraction dropped, which keeps every zoom point XB + 1 dots wide (#96, docs/decisions.md).
void Vdp1::_spriteScaled(const Command& cmd)
{
	int32_t x0 = static_cast<int32_t>(cmd.xa) + this->localX;
	int32_t y0 = static_cast<int32_t>(cmd.already) + this->localY;
	int32_t x1, y1;
	switch((cmd.ctrl >> 8) & 0xF)
	{
		case 0x0: default:                         // only two coordinates (A and C)
			x1 = static_cast<int32_t>(cmd.xc) - x0 + this->localX + 1;
			y1 = static_cast<int32_t>(cmd.yc) - y0 + this->localY + 1;
			break;
		case 0x5: x1 = static_cast<int32_t>(cmd.xb) + 1; y1 = static_cast<int32_t>(cmd.yb) + 1; break;                       // top-left
		case 0x6: x1 = static_cast<int32_t>(cmd.xb); y1 = static_cast<int32_t>(cmd.yb); x0 -= static_cast<int32_t>(x1 / 2); x1++; y1++; break;   // top-center
		case 0x7: x1 = static_cast<int32_t>(cmd.xb); y1 = static_cast<int32_t>(cmd.yb); x0 -= x1; x1++; y1++; break;             // top-right
		case 0x9: x1 = static_cast<int32_t>(cmd.xb); y1 = static_cast<int32_t>(cmd.yb); y0 -= static_cast<int32_t>(y1 / 2); x1++; y1++; break;   // center-left
		case 0xA: x1 = static_cast<int32_t>(cmd.xb); y1 = static_cast<int32_t>(cmd.yb); x0 -= static_cast<int32_t>(x1 / 2); y0 -= static_cast<int32_t>(y1 / 2); x1++; y1++; break;  // center
		case 0xB: x1 = static_cast<int32_t>(cmd.xb); y1 = static_cast<int32_t>(cmd.yb); x0 -= x1; y0 -= static_cast<int32_t>(y1 / 2); x1++; y1++; break;   // center-right
		case 0xD: x1 = static_cast<int32_t>(cmd.xb); y1 = static_cast<int32_t>(cmd.yb); y0 -= y1; x1++; y1++; break;             // bottom-left
		case 0xE: x1 = static_cast<int32_t>(cmd.xb); y1 = static_cast<int32_t>(cmd.yb); x0 -= static_cast<int32_t>(x1 / 2); y0 -= y1; x1++; y1++; break;   // bottom-center
		case 0xF: x1 = static_cast<int32_t>(cmd.xb); y1 = static_cast<int32_t>(cmd.yb); x0 -= x1; y0 -= y1; x1++; y1++; break;   // bottom-right
	}
	int32_t tlx = x0;
	int32_t tly = y0;
	int32_t trx = x1 + x0 - 1;
	int32_t try_ = tly;
	int32_t brx = x1 + x0 - 1;
	int32_t bry = y1 + y0 - 1;
	int32_t blx = tlx;
	int32_t bly = y1 + y0 - 1;
	this->_drawQuad(cmd, tlx, tly, blx, bly, trx, try_, brx, bry);
}

// Distorted sprite: arbitrary quad A,B,C,D. drawQuad(A, D, B, C).
void Vdp1::_spriteDistorted(const Command& cmd)
{
	int32_t xa = static_cast<int32_t>(cmd.xa) + this->localX;
	int32_t ya = static_cast<int32_t>(cmd.already) + this->localY;
	int32_t xb = static_cast<int32_t>(cmd.xb) + this->localX;
	int32_t yb = static_cast<int32_t>(cmd.yb) + this->localY;
	int32_t xc = static_cast<int32_t>(cmd.xc) + this->localX;
	int32_t yc = static_cast<int32_t>(cmd.yc) + this->localY;
	int32_t xd = static_cast<int32_t>(cmd.xd) + this->localX;
	int32_t yd = static_cast<int32_t>(cmd.yd) + this->localY;
	this->_drawQuad(cmd, xa, ya, xd, yd, xb, yb, xc, yc);
}

// Polygon: 4-vertex quad, untextured, flat color from CMDCOLR (+optional gouraud).
void Vdp1::_polygon(const Command& cmd)
{
	int32_t xa = static_cast<int32_t>(cmd.xa) + this->localX;
	int32_t ya = static_cast<int32_t>(cmd.already) + this->localY;
	int32_t xb = static_cast<int32_t>(cmd.xb) + this->localX;
	int32_t yb = static_cast<int32_t>(cmd.yb) + this->localY;
	int32_t xc = static_cast<int32_t>(cmd.xc) + this->localX;
	int32_t yc = static_cast<int32_t>(cmd.yc) + this->localY;
	int32_t xd = static_cast<int32_t>(cmd.xd) + this->localX;
	int32_t yd = static_cast<int32_t>(cmd.yd) + this->localY;
	this->_drawQuad(cmd, xa, ya, xd, yd, xb, yb, xc, yc);
}

// Polyline: four lines A-B, B-C, C-D, D-A with per-vertex gouraud.
void Vdp1::_polyline(const Command& cmd)
{
	int32_t X[4] = {
		static_cast<int32_t>(cmd.xa) + this->localX,
		static_cast<int32_t>(cmd.xb) + this->localX,
		static_cast<int32_t>(cmd.xc) + this->localX,
		static_cast<int32_t>(cmd.xd) + this->localX
	};
	int32_t Y[4] = {
		static_cast<int32_t>(cmd.already) + this->localY,
		static_cast<int32_t>(cmd.yb) + this->localY,
		static_cast<int32_t>(cmd.yc) + this->localY,
		static_cast<int32_t>(cmd.yd) + this->localY
	};
	this->_drawCost += this->_partCost(cmd);
	this->_loadGouraud(cmd);
	this->_lineGouraud(cmd, X[0], Y[0], X[1], Y[1], this->_grd[0], this->_grd[1]);
	this->_lineGouraud(cmd, X[1], Y[1], X[2], Y[2], this->_grd[1], this->_grd[2]);
	this->_lineGouraud(cmd, X[3], Y[3], X[2], Y[2], this->_grd[3], this->_grd[2]);
	this->_lineGouraud(cmd, X[0], Y[0], X[3], Y[3], this->_grd[0], this->_grd[3]);
}

// Simple line A-B with gouraud A->B.
void Vdp1::_line(const Command& cmd)
{
	int32_t x1 = static_cast<int32_t>(cmd.xa) + this->localX;
	int32_t y1 = static_cast<int32_t>(cmd.already) + this->localY;
	int32_t x2 = static_cast<int32_t>(cmd.xb) + this->localX;
	int32_t y2 = static_cast<int32_t>(cmd.yb) + this->localY;
	this->_drawCost += this->_partCost(cmd);
	this->_loadGouraud(cmd);
	this->_lineGouraud(cmd, x1, y1, x2, y2, this->_grd[0], this->_grd[1]);
}

// --- Gouraud ---

void Vdp1::_loadGouraud(const Command& cmd)
{
	uint32_t base = static_cast<uint32_t>(cmd.grda << 3);
	for(int i = 0; i < 4; i++)
	{
		uint16_t w = this->_r16(base + i * 2);
		this->_grd[i].r = w & 0x1F;
		this->_grd[i].g = (w >> 5) & 0x1F;
		this->_grd[i].b = (w >> 10) & 0x1F;
	}
}

uint32_t Vdp1::_gouraudAdjust(uint32_t colorIn, int32_t tableValue)
{
	int32_t color = static_cast<int32_t>(colorIn);   // a JS number: it can go below 0
	color += (tableValue - 0x10);
	if(color < 0) color = 0;
	if(color > 0x1F) color = 0x1F;
	return color;
}

// Precomputes everything that depends ONLY on the command (not on the pixel): type, color mode,
// SPD, end codes, flip, texture address, bank and LUT, mesh, MSBON, blend
// sub-mode. It is called ONCE per part from _partSetup (every line of it before #374), instead of being
// recomputed a million times per pixel inside _getpixel/_putpixel. It is the hoisting of the hot path's invariants.
// High-speed shrink (#28), VDP1 User's Manual ST-013-R3. HSS is bit 12 of CMDPMOD (p.79, described on p.81)
// and is valid only for the scaled and distorted sprite commands (p.81: the other drawing commands must
// write 0); FBCR's EOS, bit 4 (p.44), picks the even or the odd coordinates.
namespace
{
	constexpr uint32_t CMDPMOD_HSS = 0x1000;         // CMDPMOD bit 12, p.79
	constexpr uint32_t CMDCTRL_SCALED = 0x1;         // command selection bits, p.70
	constexpr uint32_t CMDCTRL_DISTORTED = 0x2;
	constexpr uint32_t CMDCTRL_DISTORTED_MIRROR = 0x3;   // undocumented, drawn as 2 (_drawCommands)
	// The end code of the 8-bit colour modes 2-4, the whole byte (the ECD rows, p.145-147; #106)
	constexpr uint32_t END_CODE_8BPP = 0xFF;
	// _drawPreviousStep before a line's first end code: no column
	constexpr double NO_STEP = 123456789;
	// Mode 5's words that are transparent with SPD 0: those with bits 15 and 14 both 0, i.e. below 4000H. Measured on
	// the console (#105, sdk/tests/vdp1_transp, 04-12-2026): 0000H, 0001H and 1234H were left, 4210H, 7FFEH, 8000H,
	// FC00H and 801FH drawn as they are.
	constexpr uint32_t RGB_OPAQUE_BITS = 0xC000;
}

void Vdp1::_precomputeCommand(const Command& cmd)
{
	uint32_t ctrl = cmd.ctrl;
	uint32_t pmod = cmd.pmod;
	uint32_t colr = cmd.colr;
	uint32_t type = ctrl & 0x7;
	this->_gpIsTextured = !(type == 4 || type == 5 || type == 6);
	this->_gpSPD = (pmod & 0x40) != 0;
	this->_gpEndsOn = (pmod & 0x80) == 0;
	this->_gpMode = (pmod >> 3) & 0x7;
	this->_gpFlip = (ctrl >> 4) & 0x3;
	this->_gpAddrChar = static_cast<uint32_t>(cmd.srca << 3);
	this->_gpColorbank = colr;
	this->_gpColorlut = static_cast<uint32_t>(colr << 3);
	this->_gpMesh = (pmod & 0x0100) != 0;
	this->_gpMsbon = pmod & 0x8000;
	this->_gpSubmode = pmod & 0x7;
	// HSS on another command is a setting the manual forbids (p.81) and doesn't describe: it is read as off.
	//? What the console draws with it, untested (cheviman/saturn-link#1-cheviman/saturn-link#3).
	this->_gpHss = (pmod & CMDPMOD_HSS) != 0 && (type == CMDCTRL_SCALED || type == CMDCTRL_DISTORTED || type == CMDCTRL_DISTORTED_MIRROR);
	// EOS changes when the frame buffers switch (p.35): the one the last switch latched (#48).
	this->_gpEos = (this->_fbcrSwitch & FBCR_EOS) ? 1 : 0;
	// Selecting 1 makes the source picture's end code be ignored, whether the sprite is
	// scaled up or down (p.81); the command notes repeat it (p.158). The end code table on
	// p.145 disagrees in one row: HSS 1 with ECD 0 on an enlarged sprite keeps the end code. The two texts
	// win over the one row; ignored is read as ECD 1, "the color of the code is expressed" (p.145).
	//? An enlarged HSS sprite with end codes on the console says which one is right (cheviman/saturn-link#1-cheviman/saturn-link#3).
	if(this->_gpHss) this->_gpEndsOn = false;
}

// The column of the character a reduced line samples with high-speed shrink on (#28). For lines to be reduced,
// the sampling uses only pixels whose coordinates are even or odd in the original picture data (p.81), and
// Figure 6.5 (p.82) shows how, for an 8-dot character drawn 3 to 10 dots wide: the line keeps the W/2 dots
// of EOS's parity and draws them as a line of W/2 dots drawn n wide. The figure's dots, with and without
// HSS, follow two rules, which emu/tests/vdp1/hss.py checks against every row of it: reduced (n < m dots),
// pixel k takes dot floor((2k + 1) * m / (2n)), the centre of its share; enlarged (n > m), the dot nearest
// k * (m - 1) / (n - 1), a half going to the lower one, so the first and last dots are both drawn.
// Lines HSS doesn't reduce take the same rules over the whole character (_figureDot, #47).
//? The figure has only an 8-dot character and X; other widths follow the same rules, and the rows a sprite
//? reduced vertically samples are left as without HSS: the console with the link (cheviman/saturn-link#1-cheviman/saturn-link#3).
// Parity is the character's own (the original picture's coordinates): with horizontal flip, which
// _getpixel applies after this, the column handed over is the mirror's, so the dot read keeps EOS's parity.
//? Whether flip keeps the parity of the character or of the drawing order, untested (cheviman/saturn-link#1-cheviman/saturn-link#3).
// The column is twice the figure's dot over the character's half, plus this parity (_drawLine).
int32_t Vdp1::_hssParity() const
{
	return static_cast<int32_t>((this->_gpFlip & 1) ? (this->_gpEos ^ 1) : this->_gpEos);
}

// Figure 6.5's two rules (ST-013-R3 p.82), the dot k of an m-dot line drawn n dots wide takes: reduced (n <= m),
// floor((2k + 1) * m / (2n)), the centre of its share; enlarged (n > m), the dot nearest k * (m - 1) / (n - 1),
// a half going to the lower one, so the first and last dots are both drawn. Every row of the figure, with HSS
// off and on, follows them (emu/tests/vdp1/hss.py checks it). The result is kept inside the line: k runs past
// n - 1 only if _drawLine's count and _drawQuad's length disagree, and an empty character gives dot 0.
//ok, 23-11-2026
int32_t Vdp1::_figureDot(int32_t k, int32_t n, int32_t m)
{
	if(m <= 0 || n <= 0) return 0;
	int32_t s;
	if(n <= m) s = ((2 * k + 1) * m) / (2 * n);
	else
	{
		// The nearest dot with a half going down: ceil((2k(m - 1) - (n - 1)) / (2(n - 1))); a negative
		// numerator lies between -den and 0, where the ceiling is 0
		const int32_t num = 2 * k * (m - 1) - (n - 1);
		const int32_t den = 2 * (n - 1);
		s = (num >= 0) ? (num + den - 1) / den : -((-num) / den);
	}
	return std::min(std::max(s, 0), m - 1);
}

// Figure 6.5's rule (_figureDot) along a line, dot after dot with no division (#374): the value of the dot the walk is at and
// what is left of its division, to which each dot adds the same. Also counted from the line's end (`from` the last dot, `step`
// -1), as a Gouraud channel that falls is (_gouraudStep). Between two dots the figure's numerator grows by the same amount, so
// this is the same division with its remainder kept, never an approximation.
struct Vdp1::FigureWalk
{
	int32_t value = 0, rest = 0, whole = 0, part = 0, den = 1;

	FigureWalk() = default;

	// Over an m-dot line drawn n dots wide. `base` is added to every value.
	FigureWalk(int32_t base, int32_t from, int32_t step, int32_t n, int32_t m) : value(base)
	{
		if(m <= 1 || n <= 0) return;   // one dot, or none: always dot 0
		int32_t num, add;
		if(n <= m) { num = (2 * from + 1) * m; add = 2 * m * step; this->den = 2 * n; }
		else { num = 2 * from * (m - 1) + n - 2; add = 2 * (m - 1) * step; this->den = 2 * (n - 1); }
		this->value += num / this->den;
		this->rest = num % this->den;
		this->whole = add / this->den;
		this->part = add % this->den;
		if(this->part < 0) { this->part += this->den; this->whole--; }
	}

	VDP1_DOT_INLINE void next()
	{
		this->value += this->whole;
		this->rest += this->part;
		if(this->rest >= this->den) { this->rest -= this->den; this->value++; }
	}
};

// What a part's dots share, worked out once a part (_partSetup), and what a line's do (#374). It is a local on purpose: the dots
// are written through a byte pointer, which may be to any member as far as the compiler knows, so a member used by each dot was
// read again for each.
struct Vdp1::LineDraw
{
	// The chip's memories, and the viewers' record of the dots written (#262)
	const uint8_t* vram;
	uint8_t* fb;
	DotRecord* record;

	// The command (_precomputeCommand)
	bool textured, spd, endsOn, mesh, msbOn, mirrored;
	uint32_t mode, colorbank, colorlut, submode;
	uint32_t rowBytes;        // a row of the character
	uint32_t row;             // the address of the one this line reads
	int32_t lastColumn;       // charWidth - 1, what a mirrored line's columns are counted from

	// The area where the line's time counts its dots as inside: the system's clipping and the user's window when the part draws
	// inside it (#157, #207). Both ends are in it.
	int32_t areaX1, areaY1, areaX2, areaY2;
	// The user's window when the part draws outside it (Cmod 1)
	bool outsideWindow;
	int32_t userX1, userY1, userX2, userY2;

	// The bank
	bool bytes;               // 8 bits a dot
	int32_t fbWidth, fbHeight;
	uint32_t rowShift;        // 1 in double interlace: two lines of the picture for one of the bank
	int32_t skipLine;         // the parity of the lines the other field draws, -1 with no double interlace

	// The dot being drawn: its word, whether it is there, and its Gouraud entries
	uint32_t pixel;
	bool opaque;
	FigureWalk red, green, blue;

	VDP1_DOT_INLINE uint8_t r8(uint32_t a) const { return this->vram[a & 0x7FFFF]; }
	VDP1_DOT_INLINE uint16_t r16(uint32_t a) const { return static_cast<uint16_t>((this->r8(a) << 8) | this->r8(a + 1)); }
	VDP1_DOT_INLINE uint8_t pattern16(uint32_t offset) const
	{
		const uint8_t dot = this->r8(this->row + (offset >> 1));
		return (offset & 1) ? (dot & 0xF) : (dot >> 4);
	}
	VDP1_DOT_INLINE uint16_t read(uint32_t i) const { return static_cast<uint16_t>((this->fb[i * 2] << 8) | this->fb[i * 2 + 1]); }
	VDP1_DOT_INLINE void write(uint32_t i, uint32_t v)
	{
		this->fb[i * 2] = static_cast<uint8_t>(v >> 8);
		this->fb[i * 2 + 1] = static_cast<uint8_t>(v);
		if(this->record) this->record->dots.push_back(i);   // #262: the viewers' redraw
	}
};

// --- Texture sampling and color format (equivalent to getpixel) ---
// Leaves the RAW 16-bit value in line.pixel and whether the dot is drawn
// in line.opaque. It does NOT resolve the color against CRAM: that happens only at
// the output, same as on the HW. The command's invariants come already precomputed
// in _precomputeCommand and the line's in LineDraw; here only what depends on the pixel.
// Returns true if it detected an END CODE (the pixel is not drawn and the line is cut).
VDP1_DOT_INLINE bool Vdp1::_getpixel(LineDraw& line, int32_t column)
{
	// Polygon / polyline / line: the colour comes flat from CMDCOLR and no texture is read, and every dot is drawn,
	// whatever CMDCOLR holds and whatever SPD says. The transparent pixel and SPD belong to the character pattern
	// (CMDPMOD bit 6, p.79, decides whether the character pattern's transparent pixel gets turned off;
	// Table 8.4's SPD row, p.145-147), and the colour mode bits are "only valid for sprites", to be 000B for
	// non-textured parts (p.89): there is no transparent code to compare CMDCOLR with. The native used to skip a
	// part whose CMDCOLR had 0 in the colour mode's bits with SPD 0, as Yabause does, so colour mode 000 lost 8000H
	// (RGB black) and FC00H (RGB blue); the comment kept with it said games expect it, naming none (#105).
	// The console agrees (#105's disc, sdk/tests/vdp1_transp, 04-12-2026): CMDCOLR 8000H, FC00H and 0000H in colour
	// mode 000 are written as they are with SPD 0 and with SPD 1.
	if(!line.textured)
	{
		line.pixel = line.colorbank;
		line.opaque = true;
		return false;
	}

	const bool SPD = line.spd;
	const bool endsOn = line.endsOn;
	// Horizontal inversion: the dot at drawing column `column` is the character's from its right end, and the end
	// codes are met in the line's order, the character's right end first (_drawLine, measured on the console, #106).
	const uint32_t li = static_cast<uint32_t>(line.mirrored ? line.lastColumn - column : column);
	const uint32_t colorbank = line.colorbank;
	uint32_t raw;

	switch(line.mode)
	{
		case 0x0:  // 16 colors, color bank (4 bpp)
			raw = line.pattern16(li);
			if(endsOn && raw == 0xF) return true;
			line.opaque = SPD || raw != 0;
			if(line.opaque) raw = (colorbank & 0xFFF0) | raw;
			line.pixel = raw;
			return false;

		case 0x1:  // 16 colors, lookup table in VRAM (4 bpp)
			raw = line.pattern16(li);
			if(endsOn && raw == 0xF) return true;
			// The code decides the transparent pixel; the table's word, 0000H too, is written as it is (Figure 6.18,
			// p.101): the palette bank code and the RGB code are not treated differently (#96)
			line.opaque = SPD || raw != 0;
			if(line.opaque) raw = line.r16(raw * 2 + line.colorlut);
			line.pixel = raw;
			return false;

		case 0x2:  // 64 colors (8 bpp), bank
			// The end code of the three 8-bit modes is the byte FFH, compared before the dot's upper bits are
			// ignored: Mode 2-4, p.91 states that in mode 2 the top two bits and in mode 3 the top one bit
			// of the palette code the dot gives are discarded. Measured on the console (#106's disc, 04-12-2026):
			// in 64 colours 3FH, 7FH and BFH draw colour 3FH with ECD 0 and FFH ends the line; with ECD 1 FFH draws
			// 3FH. The native compared the masked dot, as Yabause does, which made all four end codes (and
			// Yabause's workaround turned code 63 transparent).
			raw = line.r8(line.row + li);
			if(endsOn && raw == END_CODE_8BPP) return true;
			raw &= 0x3F;
			line.opaque = SPD || raw != 0;
			if(line.opaque) raw = (colorbank & 0xFFC0) | raw;
			line.pixel = raw;
			return false;

		case 0x3:  // 128 colors (8 bpp), bank
			// The end code is the byte FFH before the upper bit is ignored, as in 64 colours: on the console 3FH,
			// 7FH and BFH draw 3FH, 7FH and 3FH and FFH ends the line with ECD 0 (#106's disc). The native compared
			// the 7-bit dot with FFH and never found one.
			raw = line.r8(line.row + li);
			if(endsOn && raw == END_CODE_8BPP) return true;
			raw &= 0x7F;
			line.opaque = SPD || raw != 0;
			if(line.opaque) raw = (colorbank & 0xFF80) | raw;   // Dead or Alive needs the masking
			line.pixel = raw;
			return false;

		case 0x4:  // 256 colors (8 bpp), bank
			raw = line.r8(line.row + li);
			if(endsOn && raw == END_CODE_8BPP) return true;
			line.opaque = SPD || raw != 0;
			if(line.opaque) raw = (colorbank & 0xFF00) | raw;
			line.pixel = raw;
			return false;

		case 0x5:  // Direct 16-bit RGB
		case 0x6:  // forbidden, behaves like 0x5 (used by Beach de Reach)
			raw = line.r16(line.row + li * 2);
			if(endsOn && raw == 0x7FFF) return true;
			// With SPD 0, a word with bits 15 and 14 both 0 is transparent: not 0000H alone, as p.147 reads, and not
			// every word without the MSB, as Yabause and the native took it. The console left 0000H, 0001H and 1234H
			// and drew 4210H and 7FFEH as they are (#105's disc, sdk/tests/vdp1_transp, 04-12-2026; decisions.md).
			// With SPD 1 every word is written as it is, on the console too.
			//? The disc had no word with bit 13 set and bit 14 clear (2000H-3FFFH): whether those are drawn, i.e.
			//? whether the console tests bits 15-14 or bits 15-13, is not measured (#177).
			line.opaque = SPD || (raw & RGB_OPAQUE_BITS) != 0;
			line.pixel = raw;
			return false;
	}

	line.pixel = 0;
	line.opaque = SPD;
	return false;
}
// ==== chunk vdp1_04 ====
// --- What a part's dots share ---
void Vdp1::_partSetup(LineDraw& line, const Command& cmd)
{
	this->_drawCmd = const_cast<Command*>(&cmd);
	this->_precomputeCommand(cmd);   // hoists the command's invariants out of the pixel loop
	line.vram = this->bus->vdp1Vram.data();
	line.fb = this->bus->vdp1Fb.data();   // the draw bank, as vdp1.js:1144: the VDP1 draws where the CPU sees, never into the bank on screen (#35)
	line.record = this->dotRecord;
	line.textured = this->_gpIsTextured;
	line.spd = this->_gpSPD;
	line.endsOn = this->_gpEndsOn;
	line.mesh = this->_gpMesh;
	line.msbOn = this->_gpMsbon != 0;
	line.mode = this->_gpMode;
	line.colorbank = this->_gpColorbank;
	line.colorlut = this->_gpColorlut;
	line.submode = this->_gpSubmode;
	line.pixel = this->_pixel;
	line.opaque = this->_pixOpaque;
	line.rowBytes = line.mode <= 1 ? this->_charWidth >> 1 : line.mode <= 4 ? this->_charWidth : this->_charWidth * 2;
	line.mirrored = (this->_gpFlip & 1) != 0;
	line.lastColumn = static_cast<int32_t>(this->_charWidth) - 1;

	// System clipping: its upper-left corner is FIXED at (0,0) by HW (see _systemClipping), hence the literal 0.
	// Coordinates that lie on the clip boundary count as inside and get rendered. User clipping DOES have both corners
	// (CMDXA/YA and CMDXC/YC).
	line.areaX1 = 0; line.areaY1 = 0; line.areaX2 = this->sysX2; line.areaY2 = this->sysY2;
	line.userX1 = this->userX1; line.userY1 = this->userY1; line.userX2 = this->userX2; line.userY2 = this->userY2;
	if((cmd.pmod & PMOD_USER_MODE) == PMOD_USER_INSIDE)
	{
		line.areaX1 = std::max(line.areaX1, line.userX1); line.areaY1 = std::max(line.areaY1, line.userY1);
		line.areaX2 = std::min(line.areaX2, line.userX2); line.areaY2 = std::min(line.areaY2, line.userY2);
	}
	// Outside mode (Cmod 1, p.84): the rectangle's lines are not drawn. p.84's own text says the opposite of
	// both modes (with Cmod = 0 the area leaves the lines out), against 7.2, which says the lines appear in the
	// inside drawing mode and are omitted in the outside drawing mode (p.113), which Figure 7.3 and the system
	// clipping's rule (p.111) agree with: p.113 is taken (#96, docs/decisions.md)
	line.outsideWindow = (cmd.pmod & PMOD_USER_MODE) == PMOD_USER_MODE;

	line.bytes = this->_fbBpp == 1;
	line.fbWidth = static_cast<int32_t>(this->_fbWidth);
	line.fbHeight = static_cast<int32_t>(this->_fbHeight);
	// In double interlace (FBCR bit 3 = DIE) only every other line is drawn (one field); DIL (bit 2) picks which, as
	// the last switch latched it (#48).
	line.rowShift = this->_interlaced == 2 ? 1 : 0;
	line.skipLine = this->_interlaced != 2 ? -1 : (this->_fbcrSwitch & FBCR_DIL) ? 0 : 1;

	// A part with no Gouraud of its own keeps the last entries
	line.red.value = static_cast<int32_t>(this->_colLeft.r);
	line.green.value = static_cast<int32_t>(this->_colLeft.g);
	line.blue.value = static_cast<int32_t>(this->_colLeft.b);
}

// --- Pixel write to the draw bank (equivalent to putpixel) ---
VDP1_DOT_INLINE void Vdp1::_putpixel(LineDraw& line, int32_t x, int32_t y)
{
	if(!line.opaque) return;
	if((y & 1) == line.skipLine) return;   // the other field's

	//? Yabause only checks the buffer's upper limit and lets an out-of-range x
	//? spill into the next row. Here we bound it to the bank
	//? geometry: it is equivalent when clipping is set up right and it avoids garbage.
	const int32_t row = y >> line.rowShift;   // never below 0: the dot is inside the system's area
	if(x >= line.fbWidth || row >= line.fbHeight) return;
	if(line.mesh && ((x ^ row) & 1)) return;    // mesh (checkerboard pattern)
	if(line.outsideWindow && x >= line.userX1 && x <= line.userX2 && y >= line.userY1 && y <= line.userY2) return;

	const uint32_t idx = static_cast<uint32_t>(row) * static_cast<uint32_t>(line.fbWidth) + static_cast<uint32_t>(x);

	// 8-bit framebuffer (TVMR TVM0=1): the lower 8 bits are written (Figure 6.17, p.99), of every opaque dot (#96)
	//? Yabause resolves every blend mode as "replace" in 8bpp: there is no
	//? MSB to build shadow or half-transparency on.
	if(line.bytes)
	{
		line.fb[idx] = static_cast<uint8_t>(line.pixel & 0xFF);
		if(line.record) line.record->dots.push_back(idx);   // #262: the viewers' redraw
		return;
	}

	const uint16_t pix = static_cast<uint16_t>(line.pixel);

	// MSBON (CMDPMOD bit 15): writes no color, only sets the MSB of the pixel that
	// was already in the framebuffer. That MSB is what later enables shadow and
	// half-transparency, and what the VDP2 reads as "sprite shadow" in sprite types
	// 2-7. It is the first stage of the VDP1->VDP2 shadow pipeline.
	if(line.msbOn)
	{
		// a textured part's dot is there unless it is transparent or an end code (p.97), its word 0000H too (#96);
		// a non-textured part's every dot is there (_getpixel), since per p.97 the drawing ignores the
		// non-textured color: its CMDCOLR, 0000H too, doesn't decide where the MSB is set (#105).
		// The console agrees (#105's disc, 04-12-2026): MSB on with colour 0000H turned the fill 0123H into 8123H.
		line.write(idx, line.read(idx) | 0x8000);
		return;
	}

	// THE FRAMEBUFFER PIXEL (dst) IS READ ONLY WHERE IT IS USED. Three of the
	// eight sub-modes use it —shadow (1), half-transparent (3) and gouraud+half-transparent
	// (7)— and it used to be read in ALL of them, i.e. one VRAM read plus one function
	// call per pixel thrown away in 100% of the Sonic video: measured,
	// 28,253,344 pixels in 300 frames, of which 76.1% replace and 23.9% gouraud
	// and ZERO needing dst (diag/vdp1-bench.mjs).
	switch(line.submode)   // blend sub-mode
	{
		case 0:  // replace: an opaque dot is written as it is, a lookup table's 0000H too (#96)
			line.write(idx, pix);
			break;

		case 1:  // shadow: darkens by half the pixel already in the
		         // framebuffer, and ONLY if it has the MSB set (that is, if it is
		         // an RGB color and not a palette index).
		{
			const uint16_t dst = line.read(idx);
			if(dst & 0x8000) line.write(idx, _mix555(dst, 0) | 0x8000);
			break;
		}

		case 2:  // half luminance: half the brightness of the source color. The mask
		         // ~0x8421 drops the low bit of each component before the shift
		         // so that it does not leak into the neighboring component.
			line.write(idx, ((pix & ~0x8421) >> 1) | 0x8000);
			break;

		case 3:  // half transparent: 50% blend with what is already in the bank,
		         // only if that pixel has the MSB. Since the bank persists between
		         // frames, it now really blends against the previous frame.
		{
			const uint16_t dst = line.read(idx);
			if(dst & 0x8000) line.write(idx, _mix555(dst, pix) | 0x8000);
			else line.write(idx, pix);
			break;
		}

		case 4:  // gouraud
			line.write(idx, _gouraudPixel(line, pix));
			break;

		//? 5 is FORBIDDEN (the combination does not exist among the encodings of
		//? bits 2-0) and there is no HW data: the closest DEFINED one is gouraud alone.
		case 5:
			line.write(idx, _gouraudPixel(line, pix));
			break;

		case 6:  // gouraud + half-luminance: FIRST the gouraud on the texture
		         // pixel, THEN half the brightness. This used to
		         // blend 50% the FLAT gouraud color against the texture — something else:
		         // the hardware chains the two operations on the same pixel.
			line.write(idx, ((_gouraudPixel(line, pix) & ~0x8421) >> 1) | 0x8000);
			break;

		default:  // 7: gouraud + half-transparent: the gouraud on the pixel and
		          // THEN the average against the framebuffer ONLY if the destination has
		          // the MSB (same rule as the pure half-transparent of case 3).
		{
			const uint16_t g = _gouraudPixel(line, pix);
			const uint16_t dst = line.read(idx);
			if(dst & 0x8000) line.write(idx, _mix555(dst, g) | 0x8000);
			else line.write(idx, g);
			break;
		}
	}
}

// Applies the current column's gouraud to an RGB555 pixel. Shared by
// sub-modes 4, 5 (forbidden, it falls here), 6 and 7.
VDP1_DOT_INLINE uint16_t Vdp1::_gouraudPixel(const LineDraw& line, uint16_t pix)
{
	// Special case of the SGL "chrome" demo: in color bank modes, if green
	// and blue are left unused the INDEX is adjusted and not the RGB.
	const uint32_t colorMode = line.mode;
	if(colorMode != 5 && colorMode != 1 && line.green.value == 16 && line.blue.value == 16)
	{
		int32_t c = line.red.value - 0x10;
		if(c < 0) c = 0;
		return (pix + c) & 0xFFFF;
	}
	return _color555(
		_gouraudAdjust(pix & 0x001F, line.red.value),
		_gouraudAdjust((pix & 0x03E0) >> 5, line.green.value),
		_gouraudAdjust((pix & 0x7C00) >> 10, line.blue.value));
}

// The entry dot k of an n-dot walk takes between two entries, measured on the console (#108, sdk/tests/vdp1_gouraud,
// 04-12-2026): the u = |to - from| + 1 values from the lower entry to the higher are taken as a character u dots
// wide drawn n dots long, by Figure 6.5's rules (_figureDot, p.82), read from the walk's start when the channel
// rises and from its end when it falls. So a vertex takes its own entry only when the walk is at least as long as
// the values (enlarged): 00H to 1FH over 16 dots is 01H, 03H ... 1FH and 1FH to 00H is 1FH, 1DH ... 01H; over 64,
// 00H 00H 01H 01H ... 1FH 1FH. The manual says only "interpolated" (p.64). Every dot of ten of the disc's eleven
// parts (lines of 16, 32 and 64 dots both ways, polygons and a distorted sprite of 16 x 16 and 32 x 64, with 00H,
// 1FH, 10H and flat tables) gave the console's box sums; the eleventh is a slanted line, whose dots sit in other
// rows (#175), its values the same.
//? A tie in the enlarged rule (a half going down, _figureDot) never came up in the disc's walks, and neither did a
//? slanted quad's row, whose greedy dots (_drawLine) are counted here as the texture counts them (cheviman/saturn-link#1-cheviman/saturn-link#3).
int32_t Vdp1::_gouraudStep(double from, double to, int32_t n, int32_t k)
{
	const int32_t a = static_cast<int32_t>(from), b = static_cast<int32_t>(to);
	const int32_t u = std::abs(b - a) + 1;
	if(b >= a) return a + _figureDot(k, n, u);
	return b + _figureDot(n - 1 - k, n, u);
}

// _gouraudStep over the whole line, dot after dot.
Vdp1::FigureWalk Vdp1::_gouraudWalk(double from, double to, int32_t n)
{
	const int32_t a = static_cast<int32_t>(from), b = static_cast<int32_t>(to);
	if(b >= a) return FigureWalk(a, 0, 1, n, b - a + 1);
	return FigureWalk(b, n - 1, -1, n, a - b + 1);
}

// Whether a line is longer than any between two vertices inside their range (VDP1_LINE_SPAN_MAX): it isn't
// drawn. A console draws a quad with a 1043-dot edge (cheviman/saturn-fullset#145's disc mic3d_ortho1, #30); the native used to cut at
// 999, htmlsaturn's guard.
// A vertex takes 13 bits (VDP1_VERTEX_BITS, #151's console photo), so a vertex outside -1024..1023 is a real place.
//? How the VDP1 draws a line longer than this the photo doesn't settle: it draws one (a polyline with a corner
//? 0x0800 dots away left pieces of both its edges in the cell), and pieces show where the dot positions seem to
//? wrap at 2048, but the pieces near the far corner and the near one don't follow one rule. The native still cuts
//? them, which also keeps a garbage list from hanging the emulator (Burning Rangers): #168 measures it.
//ok, 04-12-2026
static inline bool lineTooLong(int32_t dx, int32_t dy)
{
	return std::abs(dx) > VDP1_LINE_SPAN_MAX || std::abs(dy) > VDP1_LINE_SPAN_MAX;
}

// The dots of a line's walk, 0x7FFFFFFF for one that isn't drawn: one a step of its longer side and its first, and in a greedy
// walk one more for each step of the shorter side, all of which are taken by the time the longer one ends (_drawLine).
static inline int32_t lineDots(int32_t x1, int32_t y1, int32_t x2, int32_t y2, bool greedy)
{
	const int32_t dx = std::abs(x2 - x1), dy = std::abs(y2 - y1);
	if(lineTooLong(dx, dy)) return 0x7FFFFFFF;
	return std::max(dx, dy) + 1 + (greedy ? std::min(dx, dy) : 0);
}

// --- Line rasterizing (Bresenham, equivalent to iterateOverLine) ---
// A quad's edge: the coordinates of each of its dots, up to VDP1_LINE_DOTS_MAX of them. Returns how many they are (lineDots,
// the walk that isn't greedy).
static int32_t edgeDots(int32_t x1, int32_t y1, int32_t x2, int32_t y2, std::array<int32_t, VDP1_LINE_DOTS_MAX>& xs, std::array<int32_t, VDP1_LINE_DOTS_MAX>& ys)
{
	const int32_t dots = lineDots(x1, y1, x2, y2, false);
	if(dots == 0x7FFFFFFF) return dots;
	const int32_t dx = x2 - x1, dy = y2 - y1;
	const int32_t ax = (dx >= 0) ? 1 : -1, ay = (dy >= 0) ? 1 : -1;
	const bool wide = std::abs(dx) > std::abs(dy);
	const int32_t longer = wide ? std::abs(dx) : std::abs(dy), shorter = wide ? std::abs(dy) : std::abs(dx);
	int32_t x = x1, y = y1, owed = 0;
	for(int32_t i = 0; i < std::min(dots, VDP1_LINE_DOTS_MAX); i++)
	{
		xs[i] = x; ys[i] = y;
		owed += shorter;
		const bool both = owed >= longer;
		if(both) owed -= longer;
		if(wide || both) x += ax;
		if(!wide || both) y += ay;
	}
	return dots;
}

double Vdp1::_interp(double start, double end, double steps)
{
	if(steps == 0) return 1;
	return (end - start) / steps;
}
// ==== chunk vdp1_05 ====
void Vdp1::_drawLine(LineDraw& line, int32_t x1, int32_t y1, int32_t x2, int32_t y2, bool greedy, int32_t numLine, double stepTex)
{
	this->_drawNumLine = static_cast<int32_t>(numLine); this->_drawStepTex = stepTex;
	this->_drawPreviousStep = NO_STEP; this->_drawEnds = 0;
	// The end codes are met in the order the line is walked, from its first vertex: with horizontal inversion the
	// character is read from its right end (_getpixel), so the first end code from the character's right is the
	// transparent one and the second stops the line. Measured on the console (#106's disc, 04-12-2026): a normal
	// sprite with the codes 1 2 V 3 4 V 5...E drawn inverted keeps the character's dots 3, 4 and 6-F and drops 0 and
	// 1, in 16, 64, 128 and 256 colours; Figure 6.10's picture text (p.87), read as the character's order, was wrong.
	//? The disc drew normal sprites only: a scaled or distorted sprite whose vertices are mirrored walks from the
	//? other end of the screen line, and whether the console then meets the codes in that order is unmeasured.
	const int32_t dots = lineDots(x1, y1, x2, y2, greedy);
	if(dots == 0x7FFFFFFF) return;
	// The character's row, vertical inversion counted from its last one
	const int32_t ln = (this->_gpFlip & 2) ? static_cast<int32_t>(this->_charHeight) - numLine - 1 : numLine;
	line.row = this->_gpAddrChar + static_cast<uint32_t>(ln) * line.rowBytes;
	// Gouraud: each channel's walk over the line's dots (_gouraudStep, #108)
	if(this->_drawGrd)
	{
		line.red = _gouraudWalk(this->_drawGrdFrom.r, this->_drawGrdTo.r, this->_drawGrdDots);
		line.green = _gouraudWalk(this->_drawGrdFrom.g, this->_drawGrdTo.g, this->_drawGrdDots);
		line.blue = _gouraudWalk(this->_drawGrdFrom.b, this->_drawGrdTo.b, this->_drawGrdDots);
	}

	// The character's column each dot takes, before inversion (_getpixel mirrors it): a quad's line takes its
	// character's dots by Figure 6.5's rules (p.82), high-speed shrink changes only lines to be reduced (p.81), and a
	// line or polyline (_lineGouraud) has no character.
	//? Only X: the rows a sprite drawn taller or shorter than its character shows are still floor(i * H / total)
	//? (_drawQuad), which the figure doesn't show: the console with the link (cheviman/saturn-link#1-cheviman/saturn-link#3).
	const int32_t charDots = static_cast<int32_t>(this->_charWidth);
	const bool shrink = this->_gpHss && this->_drawTexLength > 0 && this->_drawTexLength < charDots;
	const int32_t parity = this->_hssParity();
	FigureWalk column(0, 0, 1, line.textured ? this->_drawTexLength : 0, shrink ? charDots >> 1 : charDots);

	// The walk: a step of the longer side for each dot, and one of the shorter side each time what it owes reaches the longer
	// one. A greedy walk (a quad's rows) then draws the corner too, so that two rows leave no hole between them: past the
	// longer side's step when the two go the same way, past the shorter's when they don't.
	const int32_t dx = x2 - x1, dy = y2 - y1;
	const int32_t ax = (dx >= 0) ? 1 : -1, ay = (dy >= 0) ? 1 : -1;
	const bool wide = std::abs(dx) > std::abs(dy);
	const int32_t longer = wide ? std::abs(dx) : std::abs(dy), shorter = wide ? std::abs(dy) : std::abs(dx);
	const int32_t longX = wide ? ax : 0, longY = wide ? 0 : ay, shortX = wide ? 0 : ax, shortY = wide ? ay : 0;
	// from the dot before a corner to it, and from the corner to the dot after
	const int32_t toX = ax == ay ? ax : 0, toY = ax == ay ? 0 : ay;
	const int32_t onX = ax - toX, onY = ay - toY;
	int32_t x = x1, y = y1, owed = 0;
	bool corner = false;
	uint32_t put = 0, before = this->_lineOut, within = this->_lineIn;
	uint8_t state = this->_lineState;

	for(int32_t i = 0; ; )
	{
		// The line's walk against the clipping area, for its time (_lineCost, #157): the system's, and the user's window
		// when the part draws inside it (#207).
		const bool inside = x >= line.areaX1 && x <= line.areaX2 && y >= line.areaY1 && y <= line.areaY2;
		if(state == LINE_INSIDE)
		{
			if(inside) within++;
			else state = LINE_LEFT;
		}
		else if(state == LINE_BEFORE)
		{
			if(inside) { state = LINE_INSIDE; within = 1; }
			else before++;
		}

		if(_getpixel(line, shrink ? 2 * column.value + parity : column.value))
		{
			// an end code: the first the line meets is transparent, the second stops it
			const int32_t currentStep = shrink ? 2 * column.value + parity : column.value;
			if(currentStep != this->_drawPreviousStep)
			{
				this->_drawPreviousStep = currentStep;
				if(++this->_drawEnds == 2)
				{
					if(state == LINE_INSIDE) state = LINE_LEFT;   // stopped, as at the area's edge (#207)
					break;
				}
			}
		}
		else
		{
			put++;
			if(inside) _putpixel(line, x, y);
		}

		if(++i == dots) break;
		column.next();
		if(this->_drawGrd) { line.red.next(); line.green.next(); line.blue.next(); }
		if(corner) { corner = false; x += onX; y += onY; continue; }
		owed += shorter;
		if(owed < longer) { x += longX; y += longY; continue; }
		owed -= longer;
		if(greedy) { corner = true; x += toX; y += toY; }
		else { x += longX + shortX; y += longY + shortY; }
	}

	// What the line leaves: the dots put, which are the list's budget (_drawCommands), its walk for _lineCost, and the last dot
	this->_pxSegment += put;
	this->_lineOut = before; this->_lineIn = within; this->_lineState = state;
	this->_pixel = line.pixel; this->_pixOpaque = line.opaque;
	if(this->_drawGrd)
		this->_colLeft = { static_cast<double>(line.red.value), static_cast<double>(line.green.value), static_cast<double>(line.blue.value) };
}

// Line with gouraud between two vertices of the table (for polyline/line): "two points in the case of lines" (p.64),
// walked from the first vertex to the second over the line's dots as _drawLine draws it (not greedy), each dot's
// entry by the console's rule (_gouraudStep, #108). The native divided by the greedy walk's count and then stepped
// a double, so it neither reached the console's first dots nor its last.
void Vdp1::_lineGouraud(const Command& cmd, int32_t x1, int32_t y1, int32_t x2, int32_t y2, const ColorRGB& table1, const ColorRGB& table2)
{
	this->_drawGrd = true;
	this->_drawGrdFrom = table1; this->_drawGrdTo = table2;
	this->_drawGrdDots = lineDots(x1, y1, x2, y2, false);
	this->_drawTexLength = 0;   // no character: every dot takes column 0, not the last quad's line (#47)
	this->_lineOut = 0; this->_lineIn = 0; this->_lineState = LINE_BEFORE;
	LineDraw line;
	this->_partSetup(line, cmd);
	this->_drawLine(line, x1, y1, x2, y2, false, 0, 0);
	this->_drawCost += this->_lineCost(cmd);
}

// Discards objects completely outside the system clipping.
bool Vdp1::_preClipped(int32_t tlx, int32_t tly, int32_t blx, int32_t bly, int32_t trx, int32_t try_, int32_t brx, int32_t bry)
{
	const int32_t yv = this->sysY2;
	if(tlx < 0 && blx < 0 && trx < 0 && brx < 0) return true;
	if(tlx > this->sysX2 && blx > this->sysX2 && trx > this->sysX2 && brx > this->sysX2) return true;
	if(tly < 0 && bly < 0 && try_ < 0 && bry < 0) return true;
	if(tly > yv && bly > yv && try_ > yv && bry > yv) return true;
	return false;
}

// A part's time on top of its table's and its lines' (#157, #207, vdp1.h's figures), with the tables it reads.
int64_t Vdp1::_partCost(const Command& cmd) const
{
	const uint32_t kind = cmd.ctrl & CTRL_COMMAND;
	int64_t cost = kind < COMMAND_POLYGON ? VDP1_SPRITE_PART_COST : kind == COMMAND_POLYGON ? VDP1_POLYGON_PART_COST : VDP1_LINE_PART_COST;
	if(kind < COMMAND_POLYGON && ((cmd.pmod >> PMOD_COLOR_MODE_SHIFT) & PMOD_COLOR_MODE_MASK) == COLOR_MODE_LOOKUP)
		cost += VDP1_LOOKUP_TABLE_COST;
	if(cmd.pmod & PMOD_GOURAUD) cost += VDP1_GOURAUD_PART_COST;
	return cost;
}

// What a sprite's line takes for the character's dots it passes over (#207, vdp1.h), from its walk: `dots` drawn from
// its dot `first`. The character is read up to the last dot the line takes, from its start or, when the line came in
// from outside the clipping area, from the first dot it takes there.
//? No shrunk sprite was measured across the area's edge.
int64_t Vdp1::_shrinkCost(int32_t first, int32_t dots) const
{
	const int32_t length = this->_drawTexLength;
	int32_t width = static_cast<int32_t>(this->_charWidth);
	if(this->_gpHss && length < width) width >>= 1;   // high-speed shrink reads every other dot (_drawLine)
	if(dots <= 0 || length >= width) return 0;
	const int32_t start = first > 0 ? _figureDot(first, length, width) : 0;
	const int32_t skipped = _figureDot(first + dots - 1, length, width) - start + 1 - dots;
	if(skipped <= 0) return 0;
	int64_t steps = VDP1_SHRINK_STEP_COST * std::min(dots, skipped);
	if(length < VDP1_SHRINK_SHORT_DOTS) steps -= VDP1_SHRINK_SHORT_COST * (VDP1_SHRINK_SHORT_DOTS - length);
	return VDP1_SHRINK_SKIP_COST * skipped + std::max<int64_t>(steps, 0);
}

// What a quad's short line takes over a long one's time (#207, vdp1.h), from its figures at 8 and 16 dots.
static int64_t shortLineCost(int64_t dots, int64_t at8, int64_t at16)
{
	if(dots >= VDP1_SHORT_DOTS) return 0;
	if(dots >= VDP1_SHORT_DOTS_16) return at16 * (VDP1_SHORT_DOTS - dots) / (VDP1_SHORT_DOTS - VDP1_SHORT_DOTS_16);
	if(dots <= VDP1_SHORT_DOTS_8) return at8;
	return at8 + (at16 - at8) * (dots - VDP1_SHORT_DOTS_8) / (VDP1_SHORT_DOTS_16 - VDP1_SHORT_DOTS_8);
}

// A line's time (#157, #207, vdp1.h's figures), from what _drawLine met on its walk: the dots walked, and what a short
// or a shrunk line takes besides; with pre-clipping on (Pclp 0) the dots before the area aren't walked and a line that
// never enters costs its outside time; a line that left the area, or that a second end code stopped, is not walked
// further.
int64_t Vdp1::_lineCost(const Command& cmd) const
{
	const uint32_t kind = cmd.ctrl & CTRL_COMMAND;
	const bool preClip = (cmd.pmod & PMOD_PCLP) == 0;
	const int64_t gouraud = (cmd.pmod & PMOD_GOURAUD) ? VDP1_GOURAUD_LINE_COST : 0;
	if(this->_lineState == LINE_BEFORE && preClip)
		return (kind > COMMAND_POLYGON ? VDP1_LINE_PART_OUTSIDE_COST : VDP1_LINE_OUTSIDE_COST) + gouraud;
	const uint32_t cc = cmd.pmod & PMOD_CC;
	const bool readsDot = cc == CC_SHADOW || cc == CC_HALF_TRANS || cc == CC_GOURAUD_HALF_TRANS || (cmd.pmod & PMOD_MSB_ON);
	const int64_t dot = this->_fbBpp == FB_BYTES_8BPP ? VDP1_DOT_8BPP_COST : VDP1_DOT_COST;
	const int64_t inside = (readsDot && this->_fbBpp != FB_BYTES_8BPP) ? VDP1_READ_DOT_COST : dot;
	const int64_t outside = this->_lineState == LINE_BEFORE ? dot : std::min(dot, VDP1_DOT_OUTSIDE_COST);
	const int64_t in = this->_lineIn, out = preClip ? 0 : static_cast<int64_t>(this->_lineOut);
	int64_t cost = VDP1_LINE_COST + in * inside + out * outside + gouraud;
	if(kind == COMMAND_POLYGON) cost += shortLineCost(in + out, VDP1_POLYGON_SHORT_8_COST, VDP1_POLYGON_SHORT_16_COST);
	else if(kind < COMMAND_POLYGON)
		cost += std::max(shortLineCost(in + out, VDP1_SPRITE_SHORT_8_COST, VDP1_SPRITE_SHORT_16_COST),
			this->_shrinkCost(preClip ? static_cast<int32_t>(this->_lineOut) : 0, static_cast<int32_t>(in + out)));
	const bool window = (cmd.pmod & PMOD_USER_MODE) == PMOD_USER_INSIDE;
	if(preClip && this->_lineOut > 0) cost += window ? VDP1_LINE_USER_EDGE_COST : VDP1_LINE_ENTER_COST;
	if(this->_lineState == LINE_LEFT)
		cost += this->_drawEnds >= 2 ? VDP1_LINE_END_CODE_COST : window ? VDP1_LINE_USER_EDGE_COST : VDP1_LINE_EXIT_COST;
	return cost;
}

// Rasterizes the quad (tl, bl, tr, br) sampling the texture per scanline with
// affine interpolation (edge-walking), plus gouraud. Ported from drawQuad().
// Its time goes to _drawCost (#157, #207): the part's with its tables' (_partCost) and each line's (_lineCost).
void Vdp1::_drawQuad(const Command& cmd, int32_t tlx, int32_t tly, int32_t blx, int32_t bly, int32_t trx, int32_t try_, int32_t brx, int32_t bry)
{
	this->_drawCost += this->_partCost(cmd);

	// The viewer's wireframe: the part's edges as lines in white, under its own user clipping.
	if(this->viewOff & VIEW_NO_TEXTURE)
	{
		Command line = cmd;
		line.ctrl = static_cast<uint16_t>((cmd.ctrl & ~0x000F) | 0x0006);
		line.pmod = static_cast<uint16_t>((cmd.pmod & PMOD_USER_MODE) | 0x00C0);     // SPD and end codes off
		line.colr = 0xFFFF;
		const ColorRGB none{ 16, 16, 16 };
		this->_lineGouraud(line, tlx, tly, trx, try_, none, none);
		this->_lineGouraud(line, trx, try_, brx, bry, none, none);
		this->_lineGouraud(line, blx, bly, brx, bry, none, none);
		this->_lineGouraud(line, tlx, tly, blx, bly, none, none);
		return;
	}

	// Wholly outside the system clipping area: nothing is drawn. With pre-clipping on, each of its lines costs
	// VDP1_LINE_OUTSIDE_COST; with it off the lines are walked dot by dot (below), drawing nothing.
	if(!(cmd.pmod & PMOD_PCLP) && this->_preClipped(tlx, tly, blx, bly, trx, try_, brx, bry))
	{
		const int32_t left = lineDots(tlx, tly, blx, bly, false);
		const int32_t right = lineDots(trx, try_, brx, bry, false);
		if(left != 0x7FFFFFFF && right != 0x7FFFFFFF)
			this->_drawCost += static_cast<int64_t>(std::max(left, right)) * (VDP1_LINE_OUTSIDE_COST + ((cmd.pmod & PMOD_GOURAUD) ? VDP1_GOURAUD_LINE_COST : 0));
		return;
	}

	this->_charWidth = ((cmd.size >> 8) & 0x3F) * 8;
	this->_charHeight = cmd.size & 0xFF;

	// Walks and stores the coordinates of the left and right edges.
	const int32_t totalLeft = edgeDots(tlx, tly, blx, bly, this->_xLeft, this->_yLeft);
	const int32_t totalRight = edgeDots(trx, try_, brx, bry, this->_xRight, this->_yRight);
	if(totalLeft == 0x7FFFFFFF || totalRight == 0x7FFFFFFF) return;

	const int32_t total = std::max(totalLeft, totalRight);
	if(total <= 0) return;
	if((cmd.ctrl & CTRL_COMMAND) < COMMAND_POLYGON && total < static_cast<int32_t>(this->_charHeight))
		this->_drawCost += VDP1_SHRINK_ROWS_PART_COST;

	// Gouraud: A->D (left) and B->C (right) over "total" scanlines, then each row from its left to its right.
	const bool gouraud = (cmd.pmod & 0x4) != 0;
	ColorRGB colA{0, 0, 0}, colB{0, 0, 0}, colC{0, 0, 0}, colD{0, 0, 0};
	if(gouraud)
	{
		this->_loadGouraud(cmd);
		// _grd[0..3] are the vertices A,B,C,D of the table, in that order (gouraudTable
		// of vidsoft.c). The quad arrives as TL=A, BL=D, TR=B, BR=C (see the call in
		// _spriteDistorted/_polygon), so the LEFT edge goes A->D and the
		// RIGHT one goes B->C. It is the "colors[0]=A; colors[1]=D; colors[2]=B; colors[3]=C"
		// of drawQuad(). Careful with the indices: D is _grd[3] and B is _grd[1], NOT the other way around.
		colA = this->_grd[0]; colD = this->_grd[3]; colB = this->_grd[1]; colC = this->_grd[2];
		// Row i's left entry is A->D's dot i of the rows and its right entry B->C's, and the row walks from the one to
		// the other over its dots, each by the console's rule (_gouraudStep): a 16 x 16 polygon from 00H at A and D to
		// 1FH at B and C reads 01H at its left column and 1FH at its right, as the console drew it (#108).
	}
	this->_drawGrd = gouraud;
	this->_drawGrdDots = 0;

	// The shorter side advances less than a pixel per scanline (it stretches the texture).
	double stepLeftLine = 1, stepRightLine = 1;
	if(total == totalLeft && totalLeft != totalRight) stepRightLine = static_cast<double>(totalRight) / totalLeft;
	else if(totalLeft != totalRight) stepLeftLine = static_cast<double>(totalLeft) / totalRight;

	LineDraw line;
	this->_partSetup(line, cmd);
	for(int32_t i = 0; i < total; i++)
	{
		const int32_t iLeft = std::min(VDP1_LINE_DOTS_MAX - 1, static_cast<int32_t>(i * stepLeftLine));
		const int32_t iRight = std::min(VDP1_LINE_DOTS_MAX - 1, static_cast<int32_t>(i * stepRightLine));
		const int32_t xL = this->_xLeft[iLeft], yL = this->_yLeft[iLeft];
		const int32_t xR = this->_xRight[iRight], yR = this->_yRight[iRight];

		// Scanline length and texture steps.
		const int32_t length = lineDots(xL, yL, xR, yR, true);
		const double stepTexX = this->_interp(0, this->_charWidth, length);
		const double stepTexY = this->_interp(0, this->_charHeight, total);

		if(gouraud)
		{
			this->_drawGrdFrom = { static_cast<double>(_gouraudStep(colA.r, colD.r, total, i)),
				static_cast<double>(_gouraudStep(colA.g, colD.g, total, i)), static_cast<double>(_gouraudStep(colA.b, colD.b, total, i)) };
			this->_drawGrdTo = { static_cast<double>(_gouraudStep(colB.r, colC.r, total, i)),
				static_cast<double>(_gouraudStep(colB.g, colC.g, total, i)), static_cast<double>(_gouraudStep(colB.b, colC.b, total, i)) };
			this->_drawGrdDots = length;
		}

		this->_drawTexLength = length;
		this->_lineOut = 0; this->_lineIn = 0; this->_lineState = LINE_BEFORE;
		this->_drawLine(line, xL, yL, xR, yR, true, static_cast<int32_t>(stepTexY * i), stepTexX);
		this->_drawCost += this->_lineCost(cmd);
	}
}

// --- Output: display bank -> RGBA ---
// The framebuffer holds raw values; the one that interprets them on the HW is the
// VDP2 with SPCTL: bits 0-3 give the SPRITE TYPE (how the word is split into
// priority / color calculation / color index and where the shadow
// bit lands) and bit 5 (SPCLMD) says whether an MSB of 1 means "direct RGB".
// We do that decoding here to return RGBA without touching vdp2.js.

// PRISA-D: the EIGHT priority registers of the sprite layer:
// PRISA=1800F0H, PRISB=1800F2H,
// PRISC=1800F4H, PRISD=1800F6H, each with two 3-bit fields (bits 2-0 the
// even index, bits 10-8 the odd one). It is the same layout as PRINA/PRINB, which vdp2.js
// already reads that way in _configNBG0/_configNBG1.
// THE IMPORTANT PART: the PR bits of the framebuffer word are NOT the priority, they are an
// INDEX into these eight registers. PR=5 -> the priority that register 5 says.
//ok, 17-07-2026
std::array<uint8_t, 8>& Vdp1::_readPrioritiesSprite(const std::vector<uint8_t>* regs2)
{
	auto& p = this->_pris;
	for(int i = 0; i < 8; i++)
	{
		const uint32_t off = 0xF0 + ((i >> 1) << 1);
		const uint32_t w = regs2 ? ((((*regs2)[off] << 8) | (*regs2)[off + 1]) & 0xFFFF) : 0;
		p[i] = ((i & 1) ? (w >> 8) : w) & 0x7;
	}
	return p;
}

// CCRSA-D: the EIGHT color calculation ratio registers of the sprite layer.
// Sprite register 0 is 180100H bits 4 to 0
// ... sprite register 7 is 180106H bits 12 to 8. So
// CCRSA=180100H, CCRSB=102H, CCRSC=104H, CCRSD=106H, with two fields per register
// (bits 4-0 the even index, bits 12-8 the odd one). Same pattern as PRISA-D but the
// fields are FIVE bits wide, not three.
// Same as with priority: the CC bits of the word are an INDEX into these eight.
// Returns the top image's share in 32nds with the SAME formula that
// vdp2._alphaOfRatio() uses for the NBGs (ratio 0 = 31:1, 31 = 1:31, pp.243-244, #50).
// It is not re-derived here on purpose: two alpha conventions in the same compositor
// is how the bugs that nobody finds get in.
//ok, 17-07-2026
// The four SPCCCS conditions, exactly:
//   0: only when the priority number is less than or equal to the color calculation condition number
//   1: only when the priority number matches the color calculation condition number
//   2: only when the priority number is greater than or equal to the color calculation condition number
//   3: only when the top bit of color data equals 1: colorMsb, the color RAM's for a palette dot, whose most
//      significant bit is the enable bit of the color calculation (ST-058-R2 3.4), and always 1 for an RGB dot (the
//      SPCCCS table's note). It was the frame buffer word's in both, a priority or shadow bit in a palette dot (#342).
// CAREFUL: what is compared is the priority ALREADY RESOLVED by PRISA-D, not the raw PR
// bits of the word. The PR bits are an index; the priority is what is returned by the
// register they index.
//ok, 17-07-2026
bool Vdp1::_ccApplies(uint32_t spcccs, uint32_t spccn, uint32_t prio, bool colorMsb)
{
	if(spcccs == 0) return prio <= spccn;
	if(spcccs == 1) return prio == spccn;
	if(spcccs == 2) return prio >= spccn;
	return colorMsb;
}


std::array<uint8_t, 8>& Vdp1::_readRatiosSprite(const std::vector<uint8_t>* regs2)
{
	auto& p = this->_ccrs;
	for(int i = 0; i < 8; i++)
	{
		const uint32_t off = 0x100 + ((i >> 1) << 1);
		const uint32_t w = regs2 ? ((((*regs2)[off] << 8) | (*regs2)[off + 1]) & 0xFFFF) : 0;
		const uint32_t ratio = ((i & 1) ? (w >> 8) : w) & 0x1F;
		p[i] = static_cast<uint8_t>(VDP2_CC_RATIO_MAX - ratio);
	}
	return p;
}
// ---------------------------------------------------------------------------
// The sprite layer's dots for the VDP2 (#117). The VDP2 reads the sprite data from the VDP1's frame buffer and
// interprets each word with SPCTL's sprite type and color mode (ST-058-R2 chapter 9, pp.200-210): which bits are
// the priority, the color calculation ratio and the color, and where the shadow bit lands. This decodes, per screen
// pixel, the display bank's word under it into what the VDP2 composes (Vdp2SpriteDot): no dot, a dot with its
// color, priority number (PRISA-PRISD), ratio (CCRSA-CCRSD) and color calculation condition (SPCCEN with SPCCCS and
// SPCCN), or a normal or transparent shadow. The VDP2 puts the dots among its images and composes them with its
// screens in one rule (Vdp2::_spriteImages, _resolveImages, _spriteShadows). Before #117 this was a compositor that
// put the sprite over the VDP2's finished frame, so a screen over a sprite never blended with it.
//
// THE BANK READOUT WHEN THE SCREEN DOES NOT MEASURE THE SAME AS THE FRAMEBUFFER. The VDP1 draws into a bank of FIXED
// size according to its mode: 512x256 (16 bpp, the normal one), 1024x256 (8 bpp) or 512x512 (rotation). The screen,
// on the other hand, is set by the VDP2's TVMD and can ask for 640/704 wide and 448 high (double-density). When the
// screen asks for MORE than the bank has, the hardware DOUBLES the pixel; reading it 1:1 would run past the end of
// the row and bring in the next row, which is how sprites come out "diagonal". The rule covers the four VDP1/VDP2
// combinations at once: a 512 bank with a 704 screen doubles, a 1024 bank with a 704 screen goes 1:1, and the
// normal modes (320/352 x 224/240) touch nothing because they never exceed the bank. Sebas saw it missing in Sega
// Touring Car (translated): "the broken pixels showing 3d".
// #68: a capture in double-density interlace whose two banks were each drawn with DIE takes, for each VDP2 line,
// the bank whose DIL is the line's field (DIL 1 draws the odd lines, _partSetup); the drawing bank is whole by then,
// its frame drawn. Otherwise the display bank, as always.
//? Without VDP2 registers (a test bus) SPCLMD=1 and type 0 are taken, the most permissive: RGB sprites show
//? without depending on the VDP2 config.
// ---------------------------------------------------------------------------
//ok, 04-12-2026
void Vdp1::publishSpriteLayer(std::vector<Vdp2SpriteDot>& dots, int first, int end)
{
	this->_configureGeometry();
	this->_cramMode = this->_readModeCram();
	this->_configureResolutionTv();
	const size_t all = static_cast<size_t>(this->width) * this->height;
	const uint32_t stop = std::min<uint32_t>(this->height, static_cast<uint32_t>(end));
	if(first == 0 || dots.size() != all) dots.assign(all, Vdp2SpriteDot());
	else std::fill(dots.begin() + static_cast<std::ptrdiff_t>(first) * this->width, dots.begin() + static_cast<std::ptrdiff_t>(stop) * this->width, Vdp2SpriteDot());
	const auto& src = this->_fbDisplay;
	const std::vector<uint8_t>* regs2 = this->bus->vdp2Regs.empty() ? nullptr : &this->bus->vdp2Regs;
	const auto rw = [regs2](uint32_t a, uint16_t none) -> uint16_t {
		return regs2 ? static_cast<uint16_t>((((*regs2)[a] << 8) | (*regs2)[a + 1]) & 0xFFFF) : none;
	};
	const uint16_t spctl = rw(VDP2_REG_SPCTL, VDP2_SPCTL_PERMISSIVE);
	const uint16_t craofb = rw(VDP2_REG_CRAOFB, 0);
	// SDCTL: its TPSDSL decides the transparent shadow (#115)
	const uint16_t sdctl = rw(VDP2_REG_SDCTL, 0);
	// SPCCEN (CCCTL bit 6, p.240): the sprite's color calculation is done only with it on, and then only where the
	// SPCCCS condition holds (p.205)
	const bool spccen = (rw(VDP2_REG_CCCTL, 0) & VDP2_SPRITE_LAYER_BIT) != 0;
	const uint32_t type = spctl & VDP2_SPCTL_TYPE_MASK;
	const bool rgbMode = (spctl & VDP2_SPCTL_SPCLMD) != 0;
	const bool windowSprite = (spctl & VDP2_SPCTL_SPWINEN) != 0;
	const uint32_t spccn = (spctl >> VDP2_SPCTL_SPCCN_SHIFT) & VDP2_SPCTL_SPCCN_MASK;
	const uint32_t spcccs = (spctl >> VDP2_SPCTL_SPCCCS_SHIFT) & VDP2_SPCTL_SPCCCS_MASK;
	// CRAOFB SPCAOS (bits 6-4, p.217): the sprite's color RAM address offset, in steps of 100H colors
	const uint32_t offColor = (craofb & VDP2_CRAOFB_SPCAOS_MASK) << VDP2_CRAOFB_SPCAOS_TO_INDEX;
	const bool bpp16 = this->_fbBpp == 2;
	SpriteInfo& spi = this->_spi;
	const auto& pris = this->_readPrioritiesSprite(regs2);
	const auto& ccrs = this->_readRatiosSprite(regs2);

	const bool dupX = this->width > this->_fbWidth;
	const bool dupY = this->height > this->_fbHeight;
	const bool weave = this->weaveFields && dupY && !this->workerMode && ((this->_fbcrDisplay & FBCR_DIE) != 0) &&
		((this->_fbcrSwitch & FBCR_DIE) != 0) && (this->bus->vdp1Fb.size() == src.size());
	const uint32_t displayField = ((this->_fbcrDisplay & FBCR_DIL) != 0) ? 1 : 0;

	for(uint32_t y = static_cast<uint32_t>(first); y < stop; y++)
	{
		const uint32_t rowFb = (dupY ? (y >> 1) : y) * this->_fbWidth;
		const std::vector<uint8_t>& bank = (weave && ((y & 1) != displayField)) ? this->bus->vdp1Fb : src;
		for(uint32_t x = 0; x < this->width; x++)
		{
			Vdp2SpriteDot& d = dots[static_cast<size_t>(y) * this->width + x];
			const uint32_t sx = dupX ? (x >> 1) : x;
			const uint16_t pix = bpp16 ? this->_fbRead(bank, rowFb + sx) : bank[rowFb + sx];

			if(pix == 0) continue;   // 0 is always transparent

			if(bpp16 && (pix & 0x8000) && rgbMode)
			{
				// Direct RGB. 0x8000 (RGB black) is only drawn for types 0-1 or for types 2-7 without sprite window;
				// types 8-F always treat it as transparent.
				if(!(pix != 0x8000 || type < 2 || (type < 8 && !windowSprite))) continue;
				// With RGB data the priority bit, color calculation ratio bit and shadow bit are taken as 0 (p.203):
				// the PR and CC indexes are 0, so the priority and the ratio come from sprite register 0.
				d.kind = VDP2_SPRITE_DOT;
				d.r = static_cast<uint8_t>((pix & 0x1F) << VDP2_RGB555_TO_8);
				d.g = static_cast<uint8_t>(((pix >> 5) & 0x1F) << VDP2_RGB555_TO_8);
				d.b = static_cast<uint8_t>(((pix >> 10) & 0x1F) << VDP2_RGB555_TO_8);
				d.priority = pris[0];
				d.ratio = ccrs[0];
				d.flags = static_cast<uint8_t>(VDP2_SPRITE_DOT_RGB | ((spccen && this->_ccApplies(spcccs, spccn, pris[0], true)) ? VDP2_SPRITE_DOT_CC : 0));
				continue;
			}

			// Color bank: the sprite type splits the word and marks the shadows.
			this->_infoPixelSprite(type, pix, spi);

			// THE SHADOWS (ST-058-R2 chapter 14, pp.256-259, #115). Three, and the word decides which:
			//   - the NORMAL shadow: the type's dot color data all 1 but its lowest bit (Figure 14.3, p.257: 0x7FE for
			//     types 0-3 and 5, 0x3FE for 4 and 6, 0x1FE for 7, 0x7E for 8, 0x3E for 9-B, 0xFE for C-F). It is
			//     checked FIRST: the remaining bits of the sprite shadow belong to the sprite itself, provided the
			//     dot color data of the chosen sprite type does not satisfy the Normal Shadow conditions (Figure 14.5,
			//     p.259), so a word with MSB 1 meeting them is a normal shadow;
			//   - the TRANSPARENT shadow: types 2-7, the word exactly 8000H (Figure 14.5). It darkens the screens
			//     under it like the normal shadow, the screens whose SDCTL bit is on (sprites under the Normal and
			//     transparent shadow, p.259), and only with TPSDSL (SDCTL bit 8, p.259) at 1; at 0 it is a
			//     transparent dot;
			//   - the SPRITE shadow: types 2-7, the MSB (their SD bit, Figure 9.1, p.201) at 1 and any other word. It
			//     is drawn as its sprite dot, and darkened: a sprite shadow sprite always applies the shadow function
			//     to itself (p.259), whatever SDCTL holds.
			// The MSB is the shadow bit only with palette data alone: with palette and RGB mixed (SPCLMD 1) a word
			// with its MSB at 1 is an RGB dot, and a palette dot's type MSB, "priority bit or shadow bit", is
			// processed as 0 (p.203) — the RGB path above takes them, so no MSB shadow reaches here in that mode.
			// With the sprite window on (SPWINEN, types 2-7) the MSB is the window's bit (p.187), and here it is
			// only that: no shadow, the way SPCLMD 1 makes it the RGB flag and nothing else (p.203).
			//? The manual doesn't say whether the window's bit still makes a sprite or transparent shadow; one bit
			//? read two ways would darken every window sprite (#41's frames), so it is read one way. Not measured.
			//? The word 8000H under the window stays a transparent dot, as before #115; not measured either.
			const bool msbShadow = spi.shadowMsb && !windowSprite;
			if(spi.shadowMsb && windowSprite && pix == VDP2_SPRITE_TRANSPARENT_SHADOW) continue;
			const bool transparentShadow = msbShadow && pix == VDP2_SPRITE_TRANSPARENT_SHADOW;
			if(spi.shadowNormal || transparentShadow)
			{
				// The NORMAL shadow is always transparent itself and darkens what is under it (Vdp2::_spriteShadows
				// decides where: the priority and the screen's SDCTL bit). The TRANSPARENT shadow does the same with
				// TPSDSL at 1; its PR bits are 0, so its priority is sprite register 0's, as any dot whose PR bits are 0.
				//? The normal shadow's two conditions are taken for the transparent shadow as they are (p.259 names
				//? the two together for SDCTL); p.258's picture, Figure 14.4, is lost in our copy. Not measured.
				if(spi.shadowNormal || (sdctl & VDP2_SDCTL_TPSDSL) != 0)
				{
					d.kind = VDP2_SPRITE_SHADOW;
					d.priority = pris[spi.priority];
				}
				continue;
			}

			// Priority: spi.priority holds the PR bits, which are an INDEX into PRISA-D, not the priority (p.204).
			const uint8_t prio = pris[spi.priority];
			const ColorRGB cram = this->_cramColor(offColor + spi.index);
			d.kind = VDP2_SPRITE_DOT;
			d.r = static_cast<uint8_t>(cram.r);
			d.g = static_cast<uint8_t>(cram.g);
			d.b = static_cast<uint8_t>(cram.b);
			d.priority = prio;
			// Color calculation: spi.calcColor holds the CC bits, an INDEX into CCRSA-D just as the PR bits are into
			// PRISA-D (p.206). It applies only if SPCCEN is set AND the condition chosen by SPCCCS holds (p.205).
			d.ratio = ccrs[spi.calcColor];
			d.flags = static_cast<uint8_t>(((spccen && this->_ccApplies(spcccs, spccn, prio, this->_cramMsb(offColor + spi.index))) ? VDP2_SPRITE_DOT_CC : 0) |
				(msbShadow ? VDP2_SPRITE_DOT_SELF_SHADOW : 0));
		}
	}
}

// Vdp1GetSpritePixelInfo: the VDP2's 16 sprite types (SPCTL bits 0-3).
// Each type splits the framebuffer word differently between shadow bit,
// priority, color calculation and color index. It writes into "res" so as not to
// allocate an object per pixel.
// An RGB dot reads no colour RAM, nor does a shadow (publishSpriteLayer's rules, without the window's cases: a
// dot the window hides still counts). The caller puts the chip back: the geometry is configured here.
void Vdp1::spriteColorEntries(std::vector<bool>& used)
{
	this->_configureGeometry();
	this->_configureResolutionTv();
	const std::vector<uint8_t>& regs = this->bus->vdp2Regs;
	if(regs.empty()) return;
	const auto rw = [&regs](uint32_t a) { return static_cast<uint16_t>((regs[a] << 8) | regs[a + 1]); };
	const uint16_t spctl = rw(VDP2_REG_SPCTL);
	const uint32_t type = spctl & VDP2_SPCTL_TYPE_MASK;
	const bool rgbMode = (spctl & VDP2_SPCTL_SPCLMD) != 0;
	const uint32_t offColor = (rw(VDP2_REG_CRAOFB) & VDP2_CRAOFB_SPCAOS_MASK) << VDP2_CRAOFB_SPCAOS_TO_INDEX;
	const bool bpp16 = this->_fbBpp == 2;
	const uint32_t columns = std::min<uint32_t>(this->width, this->_fbWidth);
	const uint32_t rows = std::min<uint32_t>(this->height, this->_fbHeight);
	SpriteInfo spi{};
	for(uint32_t y = 0; y < rows; y++)
		for(uint32_t x = 0; x < columns; x++)
		{
			const uint32_t at = y * this->_fbWidth + x;
			const uint16_t pix = bpp16 ? this->_fbRead(this->_fbDisplay, at) : this->_fbDisplay[at];
			if(pix == 0 || (bpp16 && (pix & 0x8000) && rgbMode)) continue;
			this->_infoPixelSprite(type, pix, spi);
			if(spi.shadowNormal) continue;
			used[(offColor + spi.index) & (used.size() - 1)] = true;
		}
}

void Vdp1::_infoPixelSprite(uint32_t type, uint16_t pix, SpriteInfo& res)
{
	res.priority = 0; res.calcColor = 0; res.shadowMsb = false; res.shadowNormal = false;
	switch(type)
	{
		case 0x0:  // 2 bits priority, 3 color calc, 11 color
			res.priority = pix >> 14; res.calcColor = (pix >> 11) & 0x7; res.index = pix & 0x7FF;
			res.shadowNormal = res.index == 0x7FE; break;
		case 0x1:  // 3 bits priority, 2 color calc, 11 color
			res.priority = pix >> 13; res.calcColor = (pix >> 11) & 0x3; res.index = pix & 0x7FF;
			res.shadowNormal = res.index == 0x7FE; break;
		case 0x2:  // 1 shadow, 1 priority, 3 color calc, 11 color
			res.shadowMsb = (pix >> 15) != 0; res.priority = (pix >> 14) & 0x1;
			res.calcColor = (pix >> 11) & 0x7; res.index = pix & 0x7FF;
			res.shadowNormal = res.index == 0x7FE; break;
		case 0x3:  // 1 shadow, 2 priority, 2 color calc, 11 color
			res.shadowMsb = (pix >> 15) != 0; res.priority = (pix >> 13) & 0x3;
			res.calcColor = (pix >> 11) & 0x3; res.index = pix & 0x7FF;
			res.shadowNormal = res.index == 0x7FE; break;
		case 0x4:  // 1 shadow, 2 priority, 3 color calc, 10 color
			res.shadowMsb = (pix >> 15) != 0; res.priority = (pix >> 13) & 0x3;
			res.calcColor = (pix >> 10) & 0x7; res.index = pix & 0x3FF;
			res.shadowNormal = res.index == 0x3FE; break;
		case 0x5:  // 1 shadow, 3 priority, 1 color calc, 11 color
			res.shadowMsb = (pix >> 15) != 0; res.priority = (pix >> 12) & 0x7;
			res.calcColor = (pix >> 11) & 0x1; res.index = pix & 0x7FF;
			res.shadowNormal = res.index == 0x7FE; break;
		case 0x6:  // 1 shadow, 3 priority, 2 color calc, 10 color
			res.shadowMsb = (pix >> 15) != 0; res.priority = (pix >> 12) & 0x7;
			res.calcColor = (pix >> 10) & 0x3; res.index = pix & 0x3FF;
			res.shadowNormal = res.index == 0x3FE; break;
		case 0x7:  // 1 shadow, 3 priority, 3 color calc, 9 color
			res.shadowMsb = (pix >> 15) != 0; res.priority = (pix >> 12) & 0x7;
			res.calcColor = (pix >> 9) & 0x7; res.index = pix & 0x1FF;
			res.shadowNormal = res.index == 0x1FE; break;
		case 0x8:  // 1 priority, 7 color
			res.priority = (pix >> 7) & 0x1; res.index = pix & 0x7F;
			res.shadowNormal = res.index == 0x7E; break;
		case 0x9:  // 1 priority, 1 color calc, 6 color
			res.priority = (pix >> 7) & 0x1; res.calcColor = (pix >> 6) & 0x1; res.index = pix & 0x3F;
			res.shadowNormal = res.index == 0x3E; break;
		case 0xA:  // 2 priority, 6 color
			res.priority = (pix >> 6) & 0x3; res.index = pix & 0x3F;
			res.shadowNormal = res.index == 0x3E; break;
		case 0xB:  // 2 color calc, 6 color
			res.calcColor = (pix >> 6) & 0x3; res.index = pix & 0x3F;
			res.shadowNormal = res.index == 0x3E; break;
		case 0xC:  // 1 special priority, 8 color (bit 7 is shared)
			res.priority = (pix >> 7) & 0x1; res.index = pix;
			res.shadowNormal = pix == 0xFE; break;
		case 0xD:  // 1 special priority, 1 special color calc, 8 color (bits 6-7 shared)
			res.priority = (pix >> 7) & 0x1; res.calcColor = (pix >> 6) & 0x1; res.index = pix;
			res.shadowNormal = pix == 0xFE; break;
		case 0xE:  // 2 special priority, 8 color (bits 6-7 shared)
			res.priority = (pix >> 6) & 0x3; res.index = pix;
			res.shadowNormal = pix == 0xFE; break;
		case 0xF:  // 2 special color calc, 8 color (bits 6-7 shared)
			res.calcColor = (pix >> 6) & 0x3; res.index = pix;
			res.shadowNormal = pix == 0xFE; break;
		default: res.index = pix; break;
	}
}

}
