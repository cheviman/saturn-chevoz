/**
 *    Name:         vdp1.cpp
 *    Description:  Ported from htmlsaturn (comments kept).
 *    Version:      0.1.10
 *    Created:      17-11-2026
 *    Modified:     04-12-2026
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

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cctype>
#include <algorithm>
#include <string>
#include <vector>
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
	  _drawStepR(0.0),
	  _drawStepG(0.0),
	  _drawStepB(0.0),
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
	  _pxSegment(0)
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

// A vertex word as the VDP1 reads it: its low VDP1_VERTEX_BITS bits, sign-extended (#419's console photo).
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

// The bank is the caller's, as in vdp1.js (_fbRead(buf, i)): the pixel writes go to the draw bank
// (bus.vdp1Fb) and the compose reads the display bank (_fbDisplay). The port had dropped the parameter
// and wired both to _fbDisplay, so every sprite was drawn into the bank on screen and the next swap sent
// it to the draw bank, where the erase took it: Sonic 3D Blast's frame 1200 came out black (#153).
uint16_t Vdp1::_fbRead(const std::vector<uint8_t>& buf, uint32_t i)
{
	const uint32_t o = i * 2;
	return static_cast<uint16_t>(((buf[o] << 8) | buf[o + 1]) & 0xFFFF);
}

void Vdp1::_fbWrite(std::vector<uint8_t>& buf, uint32_t i, uint16_t v)
{
	const uint32_t o = i * 2;
	buf[o] = (v >> 8) & 0xFF;
	buf[o + 1] = v & 0xFF;
}

// A color RAM entry as 8 bits a channel (0-255). The VDP2 reads palette sprites from the same color RAM as the
// scroll screens (ST-058-R2 3.4, p.42), so there is one read, Vdp2::colorOfCram: modes 0 and 1 give 5 bits with
// three 0 bits below, mode 2 the long's 8 bits whole. The native used to cut mode 2 to 5 bits, so a palette
// sprite's 255 came out 248 beside a scroll screen's 255 (#316).
//ok, 02-12-2026
saturn::Vdp1::ColorRGB Vdp1::_cramColor(uint32_t idx)
{
	const std::array<int, 3> c = Vdp2::colorOfCram(bus->cram, static_cast<int>(idx), static_cast<int>(_cramMode));
	return {static_cast<double>(c[0]), static_cast<double>(c[1]), static_cast<double>(c[2])};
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

    // THE FRAME CHANGE, WITH THE DRAWING ON THE SYSTEM CLOCK (#387). plot() runs at the H-Blank-IN one line after
    // V-Blank-IN (machine.cpp's dispatchEvent, VDP1_CHANGE_LINE), where the console changes the frame buffers (1-cycle
    // mode, or the change FCT asked for). ST-013-R3 gives the blanking's switch as happening after display of a line
    // ends, which is the line following the V-blank IN interrupt (System Register Settings Switch Timing, p. 35, said
    // of VBE), and FCM and FCT as taking effect "at the time of a field change" (4.2, p. 38).
    //? The manual names that line for VBE, not in so many words for the change; it is taken for both because the
    //? programs bound it from both sides: Janus's sync reads CEF in its V-Blank-IN handler, about 500 cycles after the
    //? interrupt, and needs the change not done yet (with it at V-Blank-IN its variable mode stops: perf_meter's disc
    //? never writes its record); X-Men: Children of the Atom reads CEF in its V-Blank-OUT handler and needs the change
    //? done and the next list drawn by then (with it at V-Blank-OUT it reads BEF alone and stops on a black screen).
    // A drawing started by PTMR's write (trigger) or by the change before (PTM 10B) has walked its list up to here, each
    // table at its fetch's cycle (walkTo), and its draw end comes as EV_VDP1_END on its cycle.
    const int64_t now = this->bus->plan->cycleAlive();
    //? The next field is taken as long as this one: a TVMD written in it that changes the field's lines or dots
    //? (machine.cpp latches them at the next frame's start) moves where its walk stops by the difference.
    const int64_t nextChange = now + this->bus->plan->cyclesPerFrame;
    const bool change = (this->_fbcr() & 0x2) == 0 || this->bus->vdp1ChangeManual;
    if(change)
    {
        // A drawing that hasn't fetched its draw end command by the change is cut there: the drawing can't always
        // finish within a single frame, which the manual calls transfer-over, and BEF, CEF's value at the change,
        // says so (4.6, p. 52-53); no draw end interrupt. With the change, drawing starts again from the list's top
        // (Step 9, 3.1, p. 29: framing restarts the drawing).
        //? Whether the console stops the drawing at the change or lets it run on into the bank now displayed is not
        //? in the manual in so many words and not measured: the BEF text is read as the drawing ending there.
        this->_cutDrawing(now);
        // BEF <- CEF and CEF <- 0 "when the frame buffer is changed", LOPR <- COPR with them (4.6, 4.7, p. 52-54).
        this->_setReg(VDP1_EDSR, this->_reg(VDP1_EDSR) >> 1);
        this->_setReg(VDP1_LOPR, this->_reg(VDP1_COPR));
    }
    // PTM 10B "starts drawing automatically with frame change" (4.3, p. 45, the table), from the top of the list: only
    // when the frame changes. In manual mode with no change asked for, the drawing started at the last change goes on or
    // stays ended, its CEF kept. Before #387 the native started it again at every field, with or without a change;
    // X-Men: Children of the Atom (PTM 10B, FCM and FCT written in its V-Blank-OUT handler once it reads CEF) then read
    // CEF at 0 at every V-Blank-OUT and stopped on a black screen.
    // The request a rig's PTMR write leaves is consumed too, so it can't leak into a later frame (_mustPlot).
    const bool request = this->_mustPlot();
    const bool start = request && (change || (this->_ptmr() & 0x2) == 0);
    this->lastPlot = start;
    // The bank drawn is displayed from this change on, through the field's display lines: the picture machine.cpp's
    // composeFrame makes at the frame's end is the one the console shows in it (before #387 the change came at the
    // frame's end, before the compose, and the native showed each list one frame ahead of the console). The change
    // goes before a drawing it starts: "Erase by V-blank and change in next field" (FBCR, 4.2, p. 39), and the new
    // list is drawn into the bank the change has just handed to drawing. Started before the change (the first #387
    // try), a PTM 10B list was drawn into the bank then displayed and showed one frame ahead of the console.
    // The 1-cycle mode erases the bank it displays, field by field, with or without a drawing: per ST-013-R3, 1, p. 3
    // and FBCR's table, 4.2, p. 39, the frame buffer clears itself each time a frame gets drawn. Measured on the
    // console with sdk/tests/clock_change (#421, 04-12-2026): PTMR at 00B, the bank the CPU sees reads EWDR inside the
    // erase area from the second field of the 1-cycle mode on, and the first field after FCM goes from 1 to 0 hands it
    // a bank not yet erased. A bank displayed in a 1-cycle field is erased by the time it is handed back to drawing,
    // so it is erased here, when it is handed back; a drawing started now erases it as it always did (_erase below).
    //? Where in the field the console erases (behind the beam, as the manual's figure has it) is not measured: what
    //? the displayed picture shows of it is the composed bank's, not erased while it is shown.
    const bool eraseHanded = this->_eraseDisplayed && change && !start;
    this->_swapBanks();
    if(change) this->_eraseDisplayed = (this->_fbcr() & 0x2) == 0;
    if(start)
    {
        this->_cutDrawing(now);
        this->_erase();
        this->_beginDrawing(now);
        this->_drawUntil = nextChange;
        this->walkTo(now);
    }
    else
    {
        this->lastErase = false;
        if(eraseHanded) this->_erase(true);
        // No change: the drawing goes on in the next field (manual mode; until a change is asked for, the
        // characters go into the back screen, 4.2, p. 39).
        if(this->_activeDraw && this->_drawEndAt < 0)
        {
            this->_drawUntil = nextChange;
            this->walkTo(now);
        }
    }
    // VBE arms the next field's erase after this field's (as before #387: _erase consumes the request first).
    this->_buildEraseVBlank();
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

    this->lastPlot = this->_mustPlot();
    if(this->lastPlot)
    {
        this->_erase();             // VIDSoftVdp1DrawStartBody -> EraseFrameBuffer
        this->_drawCommands();    // Vdp1DrawCommands on the draw bank
    }
    else this->lastErase = false;

    this->_buildEraseVBlank();     // Vdp2VBlankOUT: VBE arms the erase of the next frame
    this->_swapBanks();     // VIDSoftVdp1SwapFrameBuffer
    this->_refreshState();
}

// PTM 01B written: "drawing begins when the register is written", and written again during a drawing, drawing
// starts over from the head of the command table (ST-013-R3 4.3, p. 45). The drawing walks its list up to the next frame
// change, one line into the next blanking (VDP1_CHANGE_LINE), where the change may cut it (plot). The erase goes before it, as plot() did before #387.
//? The console erases the bank at the change (4.4); the native erases the bank it is about to draw into when the
//? drawing starts, as it always did, so a second start in one field erases again.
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
	int64_t nextChange = plan->cycleOfLine(VDP1_CHANGE_LINE);
	if(nextChange <= now) nextChange += plan->cyclesPerFrame;
	this->_drawUntil = nextChange;
	this->walkTo(now);
}

// A drawing starts at `now`: its list's top, COPR 0 and CEF 0 (_drawCommands' start), and its time from here.
void Vdp1::_beginDrawing(int64_t now)
{
	this->_activeDraw = false;
	this->_drawAt = now;
	this->_drawEndAt = -1;
	this->drawStarted = now;
	this->drawEnded = -1;
	// The start's own state (CEF 0, COPR 0, the list's top) with no table read yet: walkTo reads each at its fetch.
	this->_drawCommands(std::numeric_limits<double>::infinity(), now);
}

// The drawing in progress ends at `now` without its draw end: a frame change or a new start. COPR keeps the table
// it was at (4.8, p. 55); CEF stays 0 and no interrupt comes.
void Vdp1::_cutDrawing(int64_t now)
{
	if(!this->_activeDraw) return;
	this->walkTo(now);   // the tables fetched before the cut are drawn
	this->bus->plan->cancel(EV_VDP1_END);
	this->_drawEndAt = -1;
	this->_activeDraw = false;
	this->drawEnded = -1;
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

// THE WALK KEEPS THE CLOCK (#387). The VDP1 reads each table when its fetch starts, so it sees what the CPU and the
// SCU DMA have written by then and nothing later: Sega Rally starts an SCU DMA that writes its list at V-Blank-IN and
// its drawing (PTM 10B) at the change a line later, and a walk of the whole list at the start read the tables before
// the DMA's writes had landed (the car missing at frames 1800 and 2700 of the ten-game A/B). Every table whose fetch
// starts by `now` is read and drawn; the SCU DMA is first brought to `now` (its writes are lazy, #326); the next
// table's fetch is EV_VDP1_END's wake, and COPR stands at the last table fetched ("continually updated during command
// processing", 4.8, p. 55). The walk stops at _drawUntil, the next frame change.
//? A table's dots are put when its fetch starts, not one at a time over its time: a write to VRAM inside one table's
//? drawing reaches it whole or not at all (a host grain, as before #387 for the whole list).
void Vdp1::walkTo(int64_t now)
{
	if(!this->_activeDraw || this->_drawEndAt >= 0) return;
	if(this->_drawAt <= now && this->_drawAt < this->_drawUntil)
	{
		// The SCU DMA's writes up to now. A write of its own that starts a drawing (PTMR) runs that one's walk here,
		// and this walk then goes on from its state.
		this->bus->scuDmaCatchUp(now);
		if(!this->_activeDraw || this->_drawEndAt >= 0) return;
		const int64_t until = std::min(now + 1, this->_drawUntil);
		if(this->_drawAt < until) this->_drawCommands(std::numeric_limits<double>::infinity(), until);
	}
	if(this->_activeDraw && this->_drawEndAt < 0 && this->_drawAt < this->_drawUntil)
	{
		this->bus->plan->scheduleIn(EV_VDP1_END, this->_drawAt);
		// The master may be running a segment past it (a PTMR write's walk): it is cut there (stepsBlock).
		this->bus->segmentCut = true;
	}
}

// SCREEN side: converts the display bank to RGBA. It does not touch the hardware, so it
// can be called at the monitor rate, twice, or not at all, without moving the emulation.
// It rereads the geometry because it composes against the registers as they are now.
// 'prioVdp2' is the VDP2's per-pixel priority buffer (vdp2.priorities): without
// it there is nothing to resolve sprite priority against and it composes permissively.
// 'fbVdp2' is the VDP2's RGBA framebuffer (vdp2.fb): color calculation needs it,
// since it blends the sprite AGAINST the background. Without background there is no blend and it composes opaque.
// 'shadowOk' (vdp2.shadowOk) says, per pixel, whether the layer left in front ACCEPTS
// shadow (its bit in SDCTL). The VDP1 does not know WHICH layer painted each pixel -only with what
// priority-, so without this buffer it cannot decide whether to darken.
// 'fbBeforeOffset' (vdp2.fbBeforeOffset) is the VDP2's image before its color offset: a sprite that is the top
// image blends with it, and adds its own offset after the blend (#157). Without it the blend takes fbVdp2.
// 'spriteShown' (vdp2.spriteShown) is the sprite layer's window, per pixel: 0 where it makes the sprite
// transparent (#159). Without it no window reaches the sprite.
// 'geoBank' ({width, height, bpp}) is the geometry the bank about to be read WAS RASTERIZED
// WITH, and it is mandatory in worker mode. Without it TVMR is reread from the bus, i.e. the
// state of NOW, while the bank that came from the worker was drawn with the TVMR of
// one or two frames ago: if the game changed framebuffer mode in between (512x256 ↔
// 1024x256 ↔ 512x512), the bank is read with the wrong width and the image comes out split,
// shifted or with pieces of another part of the bank.
// And it is ERRATIC by nature: it depends on whether the mode change fell between the snapshot and
// the worker's reply, so it appears and disappears with no pattern. It is the race that
// SF Alpha uncovers by switching from 352x240 to 320x224 to 352x224 (Sebas, 26/27-07-2026,
// translated: "with the worker it ran badly, it's erratic"). In synchronous mode it does not exist:
// there it rasterizes and composes in the same instant, and that is why no 1-to-1 probe could see it.
std::vector<uint8_t>& Vdp1::compose(const std::vector<uint8_t>* prioVdp2, const std::vector<uint8_t>* fbVdp2, const std::vector<uint8_t>* shadowOk, const std::vector<uint8_t>* fbBeforeOffset, const std::vector<uint8_t>* spriteShown, const std::vector<uint8_t>* ratioVdp2, const std::vector<uint8_t>* lineColorSprite, const GeoBank* geoBank)   //!wip, 16-07-2026
{
    if(geoBank)
    {
        this->_fbWidth = geoBank->width; this->_fbHeight = geoBank->height; this->_fbBpp = geoBank->bpp;
        this->_interlaced = geoBank->interlaced || 1;
    }
    else this->_configureGeometry();
    this->_cramMode = this->_readModeCram();
    return this->_composeOutput(prioVdp2, fbVdp2, shadowOk, fbBeforeOffset, spriteShown, ratioVdp2, lineColorSprite);  // display bank -> RGBA
}

// The sprite window's source (#132): the VDP2 takes the sprite window from the most significant bit of the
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

// Whole frame (console + screen). The emulator calls the two halves
// separately; this stays for the tests and for anyone who wants them together.
std::vector<uint8_t>& Vdp1::render()
{
    this->plot();
    return this->_composeOutput();
}

// FBCR's bits that vary when the frame buffer is switched (ST-013-R3 p.35): EOS (bit 4, p.44), DIE
// (bit 3) and DIL (bit 2). _swapBanks latches them; the drawing reads the latch (#166).
namespace
{
	constexpr uint16_t FBCR_EOS = 0x0010;
	constexpr uint16_t FBCR_DIE = 0x0008;
	constexpr uint16_t FBCR_DIL = 0x0004;
	constexpr uint16_t FBCR_AT_SWITCH = FBCR_EOS | FBCR_DIE | FBCR_DIL;
}

// TVMR sets the size and depth of the bank (VIDSoftVdp1DrawStartBody).
// DIE is the one the last switch latched (#166), as the bank being drawn uses it.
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

// EraseFrameBuffer: paints with EWDR the rectangle (EWLR)-(EWRR) of the draw
// bank. Literal port of VIDSoftVdp1EraseFrameBuffer (vidsoft.c):
//    if(((regs->FBCR & 2) == 0) || manualerase) { ...erase...; manualerase = 0; }
// FCM=0 is "1-cycle mode" and erases on every plot. With FCM=1 the erase is on the
// EDGE and only happens if someone asked for it: the FBCR write with (val&3)==2,
// or the VBE at the close of the previous frame (see _buildEraseVBlank).
void Vdp1::_erase(bool displayed)
{
    if(!displayed && (this->_fbcr() & 0x2) != 0 && !this->bus->vdp1EraseManual) { this->lastErase = false; return; }

    // In worker mode the actual fill is done by the worker on ITS banks; here only
    // the request is consumed and the trace is left (lastErase), as always.
    if(!this->workerMode)
    {
        auto& fb = this->bus->vdp1Fb;
        const uint16_t ewdr = this->_ewdr(), ewlr = this->_ewlr(), ewrr = this->_ewrr();
        const uint32_t x1 = (ewlr >> 6) & 0x1F8;      // ((EWLR >> 9) & 0x3F) * 8
        const uint32_t y1 = ewlr & 0x1FF;
        uint32_t h = (ewrr & 0x1FF) + 1;
        if(h > this->_fbHeight) h = this->_fbHeight;

        // The rectangle is painted with ONE repeated value over contiguous rows, so
        // the first row is written and the rest are block-copied with copyWithin.
        // It used to be one call to _fbWrite PER PIXEL: at 352x224 that is 78,848
        // calls per erase, and since the VBE fix (27-07-2026) SF Alpha erases
        // on EVERY frame, not once in a while. Bit-identical by construction: the
        // exact same bytes are written in the same memory order.
        if(this->_fbBpp == 2)
        {
            // The lower right's X3 is defined in ST-013-R3, 4.4, p. 47 as the register setting multiplied by 8,
            // minus 1: the area ends before dot X3 * 8. Yabause's + 8 erased eight dots more; the console's erase
            // of X1 1, X3 20 (dots 8 to 159) over 104 lines writes 15,808 words (sdk/tests/clock_change, #421).
            uint32_t w = ((ewrr >> 6) & 0x3F8);       // ((EWRR >> 9) & 0x7F) * 8
            if(w > this->_fbWidth) w = this->_fbWidth;
            if(w > x1 && h > y1)
            {
                const uint8_t hi = (ewdr >> 8) & 0xFF, lo = ewdr & 0xFF;
                const uint32_t o0 = (y1 * this->_fbWidth + x1) * 2;
                const uint32_t bytesWidth = (w - x1) * 2;
                if(hi == lo) std::fill(fb.begin() + o0, fb.begin() + o0 + bytesWidth, hi);
                else for(uint32_t o = o0; o < o0 + bytesWidth; o += 2){ fb[o] = hi; fb[o + 1] = lo; }
                const uint32_t step = this->_fbWidth * 2;
                for(uint32_t y = y1 + 1; y < h; y++)
                {
                    // copyWithin(target, start, end)
                    // In JS: array.copyWithin(target, start, end)
                    // In C++: std::copy_n(array.begin() + start, end - start, array.begin() + target)
                    uint32_t target = o0 + (y - y1) * step;
                    std::copy_n(fb.begin() + o0, bytesWidth, fb.begin() + target);
                }
            }
        }
        else
        {
            //? In 8bpp Yabause recomputes the width as (EWRR >> 9) * 16 and does not
            //? clamp it again (it gets away with a per-pixel range check). Here we
            //? clamp it to the bank width, which is equivalent and does not overflow rows.
            uint32_t w = (ewrr >> 9) * 16;
            if(w > this->_fbWidth) w = this->_fbWidth;
            const uint8_t v = ewdr & 0xFF;
            for(uint32_t y = y1; y < h; y++)
            {
                const uint32_t o = y * this->_fbWidth;
                if(w > x1) std::fill(fb.begin() + o + x1, fb.begin() + o + w, v);
            }
        }
    }
    this->bus->vdp1EraseManual = false;
    this->lastErase = true;
}

// VBE (TVMR bit 3): with manual bank change, the erase is requested by the VBlank.
// Port of Vdp2VBlankOUT (vdp2.c), which evaluates it AFTER the frame's plot:
//    if((Vdp1Regs->FBCR & 2) && (Vdp1Regs->TVMR & 8)) manualerase = 1;
// That is: it arms the erase of the NEXT frame, not the current one.
// ==== chunk vdp1_02 ====
void Vdp1::_buildEraseVBlank()
{
	if((this->_fbcr() & 0x2) && (this->_tvmr() & 0x8)) this->bus->vdp1EraseManual = true;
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

	// In worker mode the copies do not run: the banks with real content live in the
	// worker (which does this same swap on its own) and _fbDisplay is overwritten by its
	// reply. The latches and flags below do run, since they are what the CPU observes.
	if(!this->workerMode)
	{
		std::copy(this->bus->vdp1Fb.begin(), this->bus->vdp1Fb.end(), this->_fbTmp.begin());
		std::copy(this->_fbDisplay.begin(), this->_fbDisplay.end(), this->bus->vdp1Fb.begin());
		std::copy(this->_fbTmp.begin(), this->_fbTmp.end(), this->_fbDisplay.begin());
	}
	this->bus->vdp1ChangeManual = false;
	this->lastSwap = true;
	// EOS, DIE and DIL take effect here, at the switch, automatic (FCM 0) or asked for (FCM 1): the frame buffer
	// switching settings (p.35). The drawing after it reads them from the latch, so a write between two
	// commands or after the switch waits for the next one (#166).
	//? The native switches at the end of plot(), after the frame's drawing and one frame before the console
	//? (see plot()): a write in the V blank is latched here before the next drawing, as at the console's
	//? switch; a write during the display, before the console's switch, reaches the drawing one frame later
	//? here. Not measured on a console (#1-#3).
	// The bank now displayed was drawn with the latch before this one (#215)
	this->_fbcrDisplay = this->_fbcrSwitch;
	this->_fbcrSwitch = this->_fbcr() & FBCR_AT_SWITCH;
	// LOPR: the bank change LATCHES COPR (the address of the last command
	// processed in this frame). The register is written in the next plot();
	// see the long comment up above.
	this->_loprPending = this->_reg(0x14);
	return true;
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
//   1. COPR advancing during drawing. On hardware the address value keeps changing
//      while commands are being processed. Today it is set in one go on the last command.
//   2. ENDR (0x10000C). It ends the drawing in progress by force.
//      Today it can do nothing because at the instant the game writes it there is
//      NEVER a drawing in progress: the frame's has already finished and the next one's has not started.
//   3. The pseudo draw continuation: splitting a large drawing over two frames.
//
// What 29-07-2026 left for later, the start at the trigger and the time over the console's clock, is #387 below;
// ENDR and the pseudo draw continuation still wait (the paragraph below).
//
// SINCE #387 the walk runs on the system clock: each table's fetch starts at _drawAt, the cycle the tables before it
// took (VDP1_FETCH_CYCLES a table, VDP1_DOT_CYCLES a dot walked), and the walk stops at `until`, the next frame change,
// so what a change cuts is never drawn, and walkTo calls it with `until` just past the clock: a table is read when its
// fetch starts. The dots of a table are put then, ahead of the clock by its own time at most (a host grain: the
// console puts them one at a time); COPR moves with each fetch, and CEF and the draw end interrupt come on the end's
// cycle (EV_VDP1_END). ENDR still does nothing (an issue of its own).
//!wip, 03-12-2026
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
	this->_pxSegment = 0;   // pixels put in THIS segment (charged by _putpixel)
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
		// A loop (vdp1.h's VDP1_VRAM_TABLES): the drawing waits, unfinished, for the change or a new start.
		if(timed && guard++ >= VDP1_VRAM_TABLES)
		{
			this->_drawAddr = addr; this->_drawGuard = guard; this->_drawReturn = addrReturn;
			this->_drawAt = this->_drawUntil;
			return false;
		}
		if(timed) this->_setReg(VDP1_COPR, static_cast<uint16_t>((addr >> 3) & 0xFFFF));   // its fetch starts now
		const uint32_t dotsBefore = this->_pxSegment;
		// Budget exhausted and the list did NOT finish: the state is saved and we exit WITHOUT
		// raising CEF and WITHOUT Draw End, which is correct — CEF is set when
		// the draw-end command has been FETCHED, and it has not been fetched yet.
		// The budget is measured in PIXELS ACTUALLY PUT (_pxSegment, which _putpixel
		// increments). It is checked BETWEEN commands, so a segment can overshoot by what
		// the last one costs — which is what the hardware does: it does not split a command in half.
		//
		// ⚠ AND IN WORKER MODE THIS CHARGING CANNOT WORK, which is the architectural
		// limitation of the spreading: there the draw commands do NOT rasterize on this thread
		// (the pixels are put by the worker), so _putpixel is not called and _pxSegment stays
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
		if(!(ctrl & 0x4000))                     // SKIP bit: if it is not set, it is drawn
		{
			uint32_t type = ctrl & 0x000F;
			Command cmd = this->_readCommand(addr);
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
		if(timed) this->_drawAt += VDP1_FETCH_CYCLES + static_cast<int64_t>(this->_pxSegment - dotsBefore) * VDP1_DOT_CYCLES;
	}

	// On the system clock the draw end command is fetched at _drawAt, and CEF, COPR and the interrupt come at the end
	// of its fetch, by EV_VDP1_END (drawEndEvent). The drawing stays in progress until then: a change before it cuts it.
	if(timed)
	{
		this->_drawAddr = addr; this->_drawReturn = addrReturn;
		this->_drawEndAt = this->_drawAt + VDP1_FETCH_CYCLES;
		this->_drawEndCopr = static_cast<uint16_t>((addr >> 3) & 0xFFFF);
		this->bus->plan->scheduleIn(EV_VDP1_END, this->_drawEndAt);
		// The master may be running a segment past it (a PTMR write's walk): it is cut there (stepsBlock).
		this->bus->segmentCut = true;
		return true;
	}

	// End of drawing without the system clock (a rig): CEF <- 1 and COPR at the draw end table, in one go. On the
	// clock (above) COPR advances with each fetch and the end comes on its cycle (#387).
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
			return (sec(static_cast<int32_t>(cmd.xa), static_cast<int32_t>(cmd.already), static_cast<int32_t>(cmd.xb), static_cast<int32_t>(cmd.yb))
				+ sec(static_cast<int32_t>(cmd.xb), static_cast<int32_t>(cmd.yb), static_cast<int32_t>(cmd.xc), static_cast<int32_t>(cmd.yc))
				+ sec(static_cast<int32_t>(cmd.xc), static_cast<int32_t>(cmd.yc), static_cast<int32_t>(cmd.xd), static_cast<int32_t>(cmd.yd))
				+ sec(static_cast<int32_t>(cmd.xd), static_cast<int32_t>(cmd.yd), static_cast<int32_t>(cmd.xa), static_cast<int32_t>(cmd.already))) || 1;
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
//? 0 just like our _sysClipped, vidsoft.c:2691-2696). Mednafen simply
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
// fraction dropped, which keeps every zoom point XB + 1 dots wide (#273, docs/decisions.md).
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
// sub-mode. It is called ONCE per scanline from _drawLine -the only entry point to
// per-pixel drawing-, instead of being recomputed a million times per pixel inside
// _getpixel/_putpixel. It is the hoisting of the hot path's invariants.
// High-speed shrink (#133), VDP1 User's Manual ST-013-R3. HSS is bit 12 of CMDPMOD (p.79, described on p.81)
// and is valid only for the scaled and distorted sprite commands (p.81: the other drawing commands must
// write 0); FBCR's EOS, bit 4 (p.44), picks the even or the odd coordinates.
namespace
{
	constexpr uint32_t CMDPMOD_HSS = 0x1000;         // CMDPMOD bit 12, p.79
	constexpr uint32_t CMDCTRL_SCALED = 0x1;         // command selection bits, p.70
	constexpr uint32_t CMDCTRL_DISTORTED = 0x2;
	constexpr uint32_t CMDCTRL_DISTORTED_MIRROR = 0x3;   // undocumented, drawn as 2 (_drawCommands)
	// The end code of the 8-bit colour modes 2-4, the whole byte (the ECD rows, p.145-147; #283)
	constexpr uint32_t END_CODE_8BPP = 0xFF;
	// _drawPreviousStep before a line's first end code: no column
	constexpr double NO_STEP = 123456789;
	// The Gouraud walk's rounding error taken back before a table value is truncated (_gouraudEntry, #285)
	constexpr double GOURAUD_SNAP = 1e-6;
	// Mode 5's words that are transparent with SPD 0: those with bits 15 and 14 both 0, i.e. below 4000H. Measured on
	// the console (#282, sdk/tests/vdp1_transp, 04-12-2026): 0000H, 0001H and 1234H were left, 4210H, 7FFEH, 8000H,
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
	//? What the console draws with it, untested (#1-#3).
	this->_gpHss = (pmod & CMDPMOD_HSS) != 0 && (type == CMDCTRL_SCALED || type == CMDCTRL_DISTORTED || type == CMDCTRL_DISTORTED_MIRROR);
	// EOS changes when the frame buffers switch (p.35): the one the last switch latched (#166).
	this->_gpEos = (this->_fbcrSwitch & FBCR_EOS) ? 1 : 0;
	// Selecting 1 makes the source picture's end code be ignored, whether the sprite is
	// scaled up or down (p.81); the command notes repeat it (p.158). The end code table on
	// p.145 disagrees in one row: HSS 1 with ECD 0 on an enlarged sprite keeps the end code. The two texts
	// win over the one row; ignored is read as ECD 1, "the color of the code is expressed" (p.145).
	//? An enlarged HSS sprite with end codes on the console says which one is right (#1-#3).
	if(this->_gpHss) this->_gpEndsOn = false;
}

// The column of the character a reduced line samples with high-speed shrink on (#133). For lines to be reduced,
// the sampling uses only pixels whose coordinates are even or odd in the original picture data (p.81), and
// Figure 6.5 (p.82) shows how, for an 8-dot character drawn 3 to 10 dots wide: the line keeps the W/2 dots
// of EOS's parity and draws them as a line of W/2 dots drawn n wide. The figure's dots, with and without
// HSS, follow two rules, which emu/tests/vdp1/hss.py checks against every row of it: reduced (n < m dots),
// pixel k takes dot floor((2k + 1) * m / (2n)), the centre of its share; enlarged (n > m), the dot nearest
// k * (m - 1) / (n - 1), a half going to the lower one, so the first and last dots are both drawn.
// Lines HSS doesn't reduce take the same rules over the whole character (_figureDot, #165).
//? The figure has only an 8-dot character and X; other widths follow the same rules, and the rows a sprite
//? reduced vertically samples are left as without HSS: the console with the link (#1-#3).
// Parity is the character's own (the original picture's coordinates): with horizontal flip, which
// _getpixel applies after this, the column handed over is the mirror's, so the dot read keeps EOS's parity.
//? Whether flip keeps the parity of the character or of the drawing order, untested (#1-#3).
int32_t Vdp1::_hssColumn(int32_t i)
{
	const int32_t m = static_cast<int32_t>(this->_charWidth >> 1);
	const int32_t s = _figureDot(i, this->_drawTexLength, m);
	const uint32_t parity = (this->_gpFlip & 1) ? (this->_gpEos ^ 1) : this->_gpEos;
	return 2 * s + static_cast<int32_t>(parity);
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

// --- Texture sampling and color format (equivalent to getpixel) ---
// Leaves the RAW 16-bit value in this._pixel and whether the dot is drawn
// in this._pixOpaque. It does NOT resolve the color against CRAM: that happens only at
// the output, same as on the HW. The command's invariants come already precomputed
// in _precomputeCommand (this._gpXxx); here only what depends on the pixel.
// Returns true if it detected an END CODE (the pixel is not drawn and the line is cut).
bool Vdp1::_getpixel(int32_t numLine, int32_t lineIndex)
{
	uint32_t mode = this->_gpMode;

	// Polygon / polyline / line: the colour comes flat from CMDCOLR and no texture is read, and every dot is drawn,
	// whatever CMDCOLR holds and whatever SPD says. The transparent pixel and SPD belong to the character pattern
	// (CMDPMOD bit 6, p.79, decides whether the character pattern's transparent pixel gets turned off;
	// Table 8.4's SPD row, p.145-147), and the colour mode bits are "only valid for sprites", to be 000B for
	// non-textured parts (p.89): there is no transparent code to compare CMDCOLR with. The native used to skip a
	// part whose CMDCOLR had 0 in the colour mode's bits with SPD 0, as Yabause does, so colour mode 000 lost 8000H
	// (RGB black) and FC00H (RGB blue); the comment kept with it said games expect it, naming none (#282).
	// The console agrees (#282's disc, sdk/tests/vdp1_transp, 04-12-2026): CMDCOLR 8000H, FC00H and 0000H in colour
	// mode 000 are written as they are with SPD 0 and with SPD 1.
	if(!this->_gpIsTextured)
	{
		this->_pixel = this->_gpColorbank;
		this->_pixOpaque = true;
		return false;
	}

	bool SPD = this->_gpSPD;
	bool endsOn = this->_gpEndsOn;
	int32_t li = lineIndex;
	int32_t ln = numLine;
	uint32_t flip = this->_gpFlip;
	// Horizontal inversion: the dot at drawing column li is the character's li-th from its right end, and the end
	// codes are met in the line's order, the character's right end first (_drawLine, measured on the console, #283).
	if(flip == 1) li = static_cast<int32_t>(this->_charWidth) - li - 1;
	else if(flip == 2) ln = static_cast<int32_t>(this->_charHeight) - ln - 1;
	else if(flip == 3) { ln = static_cast<int32_t>(this->_charHeight) - ln - 1; li = static_cast<int32_t>(this->_charWidth) - li - 1; }

	uint32_t addrChar = this->_gpAddrChar;
	uint32_t colorbank = this->_gpColorbank;
	uint32_t colorlut = this->_gpColorlut;
	uint32_t raw;

	switch(mode)
	{
		case 0x0:  // 16 colors, color bank (4 bpp)
			raw = this->_readPattern16(addrChar + static_cast<uint32_t>(ln) * (this->_charWidth >> 1), static_cast<uint32_t>(li));
			if(endsOn && raw == 0xF) return true;
			this->_pixOpaque = SPD || raw != 0;
			if(this->_pixOpaque) raw = (colorbank & 0xFFF0) | raw;
			this->_pixel = raw;
			return false;

		case 0x1:  // 16 colors, lookup table in VRAM (4 bpp)
			raw = this->_readPattern16(addrChar + static_cast<uint32_t>(ln) * (this->_charWidth >> 1), static_cast<uint32_t>(li));
			if(endsOn && raw == 0xF) return true;
			// The code decides the transparent pixel; the table's word, 0000H too, is written as it is (Figure 6.18,
			// p.101): the palette bank code and the RGB code are not treated differently (#273)
			this->_pixOpaque = SPD || raw != 0;
			if(this->_pixOpaque) raw = this->_r16((raw * 2 + colorlut) & 0x7FFFF);
			this->_pixel = raw;
			return false;

		case 0x2:  // 64 colors (8 bpp), bank
			// The end code of the three 8-bit modes is the byte FFH, compared before the dot's upper bits are
			// ignored: Mode 2-4, p.91 states that in mode 2 the top two bits and in mode 3 the top one bit
			// of the palette code the dot gives are discarded. Measured on the console (#283's disc, 04-12-2026):
			// in 64 colours 3FH, 7FH and BFH draw colour 3FH with ECD 0 and FFH ends the line; with ECD 1 FFH draws
			// 3FH. The native compared the masked dot, as Yabause does, which made all four end codes (and
			// Yabause's workaround turned code 63 transparent).
			raw = this->_r8(addrChar + static_cast<uint32_t>(ln) * this->_charWidth + static_cast<uint32_t>(li));
			if(endsOn && raw == END_CODE_8BPP) return true;
			raw &= 0x3F;
			this->_pixOpaque = SPD || raw != 0;
			if(this->_pixOpaque) raw = (colorbank & 0xFFC0) | raw;
			this->_pixel = raw;
			return false;

		case 0x3:  // 128 colors (8 bpp), bank
			// The end code is the byte FFH before the upper bit is ignored, as in 64 colours: on the console 3FH,
			// 7FH and BFH draw 3FH, 7FH and 3FH and FFH ends the line with ECD 0 (#283's disc). The native compared
			// the 7-bit dot with FFH and never found one.
			raw = this->_r8(addrChar + static_cast<uint32_t>(ln) * this->_charWidth + static_cast<uint32_t>(li));
			if(endsOn && raw == END_CODE_8BPP) return true;
			raw &= 0x7F;
			this->_pixOpaque = SPD || raw != 0;
			if(this->_pixOpaque) raw = (colorbank & 0xFF80) | raw;   // Dead or Alive needs the masking
			this->_pixel = raw;
			return false;

		case 0x4:  // 256 colors (8 bpp), bank
			raw = this->_r8(addrChar + static_cast<uint32_t>(ln) * this->_charWidth + static_cast<uint32_t>(li)) & 0xFF;
			if(endsOn && raw == END_CODE_8BPP) return true;
			this->_pixOpaque = SPD || raw != 0;
			if(this->_pixOpaque) raw = (colorbank & 0xFF00) | raw;
			this->_pixel = raw;
			return false;

		case 0x5:  // Direct 16-bit RGB
		case 0x6:  // forbidden, behaves like 0x5 (used by Beach de Reach)
			raw = this->_r16(addrChar + static_cast<uint32_t>(ln) * this->_charWidth * 2 + static_cast<uint32_t>(li) * 2);
			if(endsOn && raw == 0x7FFF) return true;
			// With SPD 0, a word with bits 15 and 14 both 0 is transparent: not 0000H alone, as p.147 reads, and not
			// every word without the MSB, as Yabause and the native took it. The console left 0000H, 0001H and 1234H
			// and drew 4210H and 7FFEH as they are (#282's disc, sdk/tests/vdp1_transp, 04-12-2026; decisions.md).
			// With SPD 1 every word is written as it is, on the console too.
			//? The disc had no word with bit 13 set and bit 14 clear (2000H-3FFFH): whether those are drawn, i.e.
			//? whether the console tests bits 15-14 or bits 15-13, is not measured (#460).
			this->_pixOpaque = SPD || (raw & RGB_OPAQUE_BITS) != 0;
			this->_pixel = raw;
			return false;
	}

	this->_pixel = 0;
	this->_pixOpaque = SPD;
	return false;
}
// ==== chunk vdp1_04 ====
uint32_t Vdp1::_readPattern16(uint32_t base, uint32_t offset)
{
	uint8_t dot = this->_r8(base + (offset >> 1));
	return (offset & 1) ? (dot & 0xF) : (dot >> 4);
}

// --- Clipping ---

// User clipping DOES have both corners (CMDXA/YA and CMDXC/YC).
bool Vdp1::_userClipped(int32_t x, int32_t y) { return !(x >= this->userX1 && x <= this->userX2 && y >= this->userY1 && y <= this->userY2); }
// System clipping does NOT: its upper-left corner is FIXED at (0,0) by HW
// (see _systemClipping), hence the literal 0. Coordinates that lie on the clip
// boundary count as inside and get rendered:
bool Vdp1::_sysClipped(int32_t x, int32_t y)  { return !(x >= 0 && x <= this->sysX2 && y >= 0 && y <= this->sysY2); }

bool Vdp1::_estaClipped(const Command& cmd, int32_t x, int32_t y)
{
	if(cmd.pmod & 0x0400)   // user clipping enabled
	{
		bool uc = this->_userClipped(x, y);
		// Outside mode (Cmod 1, p.84): the rectangle's lines are not drawn. p.84's own text says the opposite of
		// both modes (with Cmod = 0 the area leaves the lines out), against 7.2, which says the lines appear in the
		// inside drawing mode and are omitted in the outside drawing mode (p.113), which Figure 7.3 and the system
		// clipping's rule (p.111) agree with: p.113 is taken (#273, docs/decisions.md)
		if(((cmd.pmod >> 9) & 0x3) == 0x3) uc = !uc;
		return uc || this->_sysClipped(x, y);
	}
	return this->_sysClipped(x, y);
}

// CheckDil: in double interlace (FBCR bit 3 = DIE) only every other line is drawn
// (one field); DIL (bit 2) picks which, as the last switch latched it (#166).
bool Vdp1::_checkDil(int32_t y)
{
	if(this->_interlaced != 2) return false;
	const uint32_t dil = (this->_fbcrSwitch & FBCR_DIL) ? 1 : 0;
	return dil ? ((y & 1) == 0) : ((y & 1) != 0);
}

// --- Pixel write to the draw bank (equivalent to putpixel) ---
void Vdp1::_putpixel(const Command& cmd, int32_t x, int32_t y)
{
	// EXACT BUDGET CHARGING. The hardware does not estimate the list's cost in advance:
	// it draws 1 pixel at a time and stops when it runs out of time. So the
	// budget is charged HERE, per pixel actually put — which also includes the
	// OVERDRAW of the rasterizing by quad scanlines, which the hardware also pays and which
	// an area estimate cannot see (measured: it underestimated the peaks at 14-40%).
	//? This is on the hot path and its cost is NOT MEASURABLE on this machine: the A/B gives
	//? 11.48 against 10.72 ms minimum (7%), but runs of the SAME branch spread apart
	//? 15-25%, i.e. much more than the effect. And the repo rule says the criterion is the
	//? counterbalanced rep-by-rep SIGN, not the difference of minimums. What IS
	//? verified is that it does not change behavior: the bench-video hash stays identical
	//? (6b95c45d). It is an integer increment with no allocation; if some day the VDP1 becomes
	//? the measurable bottleneck, it is a candidate to revisit.
	this->_pxSegment++;
	const int32_t yOrig = y;
	if(this->_checkDil(y)) return;
	y = (y / this->_interlaced) | 0;

	//? Yabause only checks the buffer's upper limit and lets an out-of-range x
	//? spill into the next row. Here we bound it to the bank
	//? geometry: it is equivalent when clipping is set up right and it avoids garbage.
	if(x < 0 || y < 0 || x >= static_cast<int32_t>(this->_fbWidth) || y >= static_cast<int32_t>(this->_fbHeight)) return;
	if(this->_gpMesh && ((x ^ y) & 1)) return;    // mesh (checkerboard pattern)
	if(this->_estaClipped(cmd, x, yOrig)) return;

	const uint32_t idx = static_cast<uint32_t>(y) * this->_fbWidth + static_cast<uint32_t>(x);
	if(this->_fbBpp == 1) { this->_putpixel8(cmd, idx); return; }

	// The draw bank, as vdp1.js:1144: the VDP1 draws where the CPU sees, never into the bank on screen (#153)
	auto& fb = this->bus->vdp1Fb;

	const uint16_t pix = this->_pixel;

	// MSBON (CMDPMOD bit 15): writes no color, only sets the MSB of the pixel that
	// was already in the framebuffer. That MSB is what later enables shadow and
	// half-transparency, and what the VDP2 reads as "sprite shadow" in sprite types
	// 2-7. It is the first stage of the VDP1->VDP2 shadow pipeline.
	if(this->_gpMsbon)
	{
		// a textured part's dot is there unless it is transparent or an end code (p.97), its word 0000H too (#273);
		// a non-textured part's every dot is there (_getpixel), since per p.97 the drawing ignores the
		// non-textured color: its CMDCOLR, 0000H too, doesn't decide where the MSB is set (#282).
		// The console agrees (#282's disc, 04-12-2026): MSB on with colour 0000H turned the fill 0123H into 8123H.
		if(this->_pixOpaque) this->_fbWrite(fb, idx, this->_fbRead(fb, idx) | 0x8000);
		return;
	}

	if(!this->_pixOpaque) return;

	// THE FRAMEBUFFER PIXEL (dst) IS READ ONLY WHERE IT IS USED. Three of the
	// eight sub-modes use it —shadow (1), half-transparent (3) and gouraud+half-transparent
	// (7)— and it used to be read in ALL of them, i.e. one VRAM read plus one function
	// call per pixel thrown away in 100% of the Sonic video: measured,
	// 28,253,344 pixels in 300 frames, of which 76.1% replace and 23.9% gouraud
	// and ZERO needing dst (diag/vdp1-bench.mjs).
	switch(this->_gpSubmode)   // blend sub-mode
	{
		case 0:  // replace: an opaque dot is written as it is, a lookup table's 0000H too (#273)
			this->_fbWrite(fb, idx, pix);
			break;

		case 1:  // shadow: darkens by half the pixel already in the
		         // framebuffer, and ONLY if it has the MSB set (that is, if it is
		         // an RGB color and not a palette index).
		{
			const uint16_t dst = this->_fbRead(fb, idx);
			if(dst & 0x8000) this->_fbWrite(fb, idx, this->_mix555(dst, 0) | 0x8000);
			break;
		}

		case 2:  // half luminance: half the brightness of the source color. The mask
		         // ~0x8421 drops the low bit of each component before the shift
		         // so that it does not leak into the neighboring component.
			this->_fbWrite(fb, idx, ((pix & ~0x8421) >> 1) | 0x8000);
			break;

		case 3:  // half transparent: 50% blend with what is already in the bank,
		         // only if that pixel has the MSB. Since the bank persists between
		         // frames, it now really blends against the previous frame.
		{
			const uint16_t dst = this->_fbRead(fb, idx);
			if(dst & 0x8000) this->_fbWrite(fb, idx, this->_mix555(dst, pix) | 0x8000);
			else this->_fbWrite(fb, idx, pix);
			break;
		}

		case 4:  // gouraud
			this->_fbWrite(fb, idx, this->_gouraudPixel(pix));
			break;

		//? 5 is FORBIDDEN (the combination does not exist among the encodings of
		//? bits 2-0) and there is no HW data: the closest DEFINED one is gouraud alone.
		case 5:
			this->_fbWrite(fb, idx, this->_gouraudPixel(pix));
			break;

		case 6:  // gouraud + half-luminance: FIRST the gouraud on the texture
		         // pixel, THEN half the brightness. This used to
		         // blend 50% the FLAT gouraud color against the texture — something else:
		         // the hardware chains the two operations on the same pixel.
			this->_fbWrite(fb, idx, ((this->_gouraudPixel(pix) & ~0x8421) >> 1) | 0x8000);
			break;

		default:  // 7: gouraud + half-transparent: the gouraud on the pixel and
		          // THEN the average against the framebuffer ONLY if the destination has
		          // the MSB (same rule as the pure half-transparent of case 3).
		{
			const uint16_t g = this->_gouraudPixel(pix);
			const uint16_t dst = this->_fbRead(fb, idx);
			if(dst & 0x8000) this->_fbWrite(fb, idx, this->_mix555(dst, g) | 0x8000);
			else this->_fbWrite(fb, idx, g);
			break;
		}
	}
}

// Applies the current column's gouraud to an RGB555 pixel. Shared by
// sub-modes 4, 5 (forbidden, it falls here), 6 and 7.
uint16_t Vdp1::_gouraudPixel(uint16_t pix)
{
	// Special case of the SGL "chrome" demo: in color bank modes, if green
	// and blue are left unused the INDEX is adjusted and not the RGB.
	const uint32_t colorMode = this->_gpMode;
	if(colorMode != 5 && colorMode != 1 && (static_cast<int32_t>(this->_colLeft.g)) == 16 && (static_cast<int32_t>(this->_colLeft.b)) == 16)
	{
		int32_t c = _gouraudEntry(this->_colLeft.r) - 0x10;
		if(c < 0) c = 0;
		return (pix + c) & 0xFFFF;
	}
	return this->_color555(
		this->_gouraudAdjust(pix & 0x001F, _gouraudEntry(this->_colLeft.r)),
		this->_gouraudAdjust((pix & 0x03E0) >> 5, _gouraudEntry(this->_colLeft.g)),
		this->_gouraudAdjust((pix & 0x7C00) >> 10, _gouraudEntry(this->_colLeft.b)));
}

// The table value the walk has reached, truncated. The walk adds a double step per dot, which misses an integer it
// should land on by a few ulps (16/15 added fifteen times is 15.999...): GOURAUD_SNAP takes that back before the
// truncation. A value the walk really reaches between two integers is at least 1/2047 from both (the steps are
// differences of integers over at most VDP1_LINE_SPAN_MAX dots, _iterateLine's cut, #146), far above the snap (#285).
int32_t Vdp1::_gouraudEntry(double v)
{
	return static_cast<int32_t>(std::floor(v + GOURAUD_SNAP));
}

// 8-bit framebuffer (TVMR TVM0=1).
//? Yabause resolves every blend mode as "replace" in 8bpp: there is no
//? MSB to build shadow or half-transparency on.
void Vdp1::_putpixel8(const Command& cmd, uint32_t idx)
{
	// with 8 bits a dot the lower 8 bits are written (Figure 6.17, p.99), of every opaque dot (#273)
	if(!this->_pixOpaque) return;
	this->bus->vdp1Fb[idx] = static_cast<uint8_t>(this->_pixel & 0xFF);
}

// Whether a line is longer than any between two vertices inside their range (VDP1_LINE_SPAN_MAX): it isn't
// drawn. A console draws a quad with a 1043-dot edge (#145's disc mic3d_ortho1, #146); the native used to cut at
// 999, htmlsaturn's guard.
// A vertex takes 13 bits (VDP1_VERTEX_BITS, #419's console photo), so a vertex outside -1024..1023 is a real place.
//? How the VDP1 draws a line longer than this the photo doesn't settle: it draws one (a polyline with a corner
//? 0x0800 dots away left pieces of both its edges in the cell), and pieces show where the dot positions seem to
//? wrap at 2048, but the pieces near the far corner and the near one don't follow one rule. The native still cuts
//? them, which also keeps a garbage list from hanging the emulator (Burning Rangers): #451 measures it.
//ok, 04-12-2026
static inline bool lineTooLong(int32_t dx, int32_t dy)
{
	return std::abs(dx) > VDP1_LINE_SPAN_MAX || std::abs(dy) > VDP1_LINE_SPAN_MAX;
}

// --- Line rasterizing (Bresenham, equivalent to iterateOverLine) ---
// If cb is null, it only counts pixels and returns the length. greedy fills gaps.
int32_t Vdp1::_iterateLine(int32_t x1, int32_t y1, int32_t x2, int32_t y2, bool greedy, const std::function<int32_t(int32_t, int32_t, int32_t)>& cb)
{
	int32_t i = 0, a = 0;
	int32_t dx = x2 - x1, dy = y2 - y1;
	const int32_t ax = (dx >= 0) ? 1 : -1;
	const int32_t ay = (dy >= 0) ? 1 : -1;

	if(lineTooLong(dx, dy)) return 0x7FFFFFFF;

	if(std::abs(dx) > std::abs(dy))
	{
		if(ax != ay) dx = -dx;
		for(; x1 != x2; x1 += ax, i++)
		{
			if(cb && cb(x1, y1, i) != 0) return i + 1;
			a += dy;
			if(std::abs(a) >= std::abs(dx))
			{
				a -= dx; y1 += ay;
				if(greedy)
				{
					i++;
					if(ax == ay) { if(cb && cb(x1 + ax, y1 - ay, i) != 0) return i + 1; }
					else { if(cb && cb(x1, y1, i) != 0) return i + 1; }
				}
			}
		}
		if(cb) cb(x2, y2, i);
		i++;
	}
	else
	{
		if(ax != ay) dy = -dy;
		for(; y1 != y2; y1 += ay, i++)
		{
			if(cb && cb(x1, y1, i) != 0) return i + 1;
			a += dx;
			if(std::abs(a) >= std::abs(dy))
			{
				a -= dy; x1 += ax;
				if(greedy)
				{
					i++;
					if(ay == ax) { if(cb && cb(x1, y1, i) != 0) return i + 1; }
					else { if(cb && cb(x1 - ax, y1 + ay, i) != 0) return i + 1; }
				}
			}
		}
		if(cb) cb(x2, y2, i);
		i++;
	}
	return i;
}

double Vdp1::_interp(double start, double end, double steps)
{
	if(steps == 0) return 1;
	return (end - start) / steps;
}
// ==== chunk vdp1_05 ====
void Vdp1::_drawLine(const Command& cmd, int32_t x1, int32_t y1, int32_t x2, int32_t y2, bool greedy, int32_t numLine, double stepTex, double stepR, double stepG, double stepB)
{
	this->_drawCmd = const_cast<Command*>(&cmd); this->_drawNumLine = static_cast<int32_t>(numLine); this->_drawStepTex = stepTex;
	this->_drawStepR = stepR; this->_drawStepG = stepG; this->_drawStepB = stepB;
	this->_drawPreviousStep = NO_STEP; this->_drawEnds = 0;
	this->_precomputeCommand(cmd);   // hoists the command's invariants out of the pixel loop
	// The end codes are met in the order the line is walked, from its first vertex: with horizontal inversion the
	// character is read from its right end (_getpixel), so the first end code from the character's right is the
	// transparent one and the second stops the line. Measured on the console (#283's disc, 04-12-2026): a normal
	// sprite with the codes 1 2 V 3 4 V 5...E drawn inverted keeps the character's dots 3, 4 and 6-F and drops 0 and
	// 1, in 16, 64, 128 and 256 colours; Figure 6.10's picture text (p.87), read as the character's order, was wrong.
	//? The disc drew normal sprites only: a scaled or distorted sprite whose vertices are mirrored walks from the
	//? other end of the screen line, and whether the console then meets the codes in that order is unmeasured.
	int32_t i = 0, a = 0;
	int32_t dx = x2 - x1, dy = y2 - y1;
	const int32_t ax = (dx >= 0) ? 1 : -1, ay = (dy >= 0) ? 1 : -1;
	if(lineTooLong(dx, dy)) return;
	if(std::abs(dx) > std::abs(dy))
	{
		if(ax != ay) dx = -dx;
		for(; x1 != x2; x1 += ax, i++)
		{
			if(this->_pixelDraw(x1, y1, i)) return;
			a += dy;
			if(std::abs(a) >= std::abs(dx))
			{
				a -= dx; y1 += ay;
				if(greedy) { i++; if(ax == ay) { if(this->_pixelDraw(x1 + ax, y1 - ay, i)) return; } else { if(this->_pixelDraw(x1, y1, i)) return; } }
			}
		}
		this->_pixelDraw(x2, y2, i);
	}
	else
	{
		if(ax != ay) dy = -dy;
		for(; y1 != y2; y1 += ay, i++)
		{
			if(this->_pixelDraw(x1, y1, i)) return;
			a += dx;
			if(std::abs(a) >= std::abs(dy))
			{
				a -= dy; x1 += ax;
				if(greedy) { i++; if(ay == ax) { if(this->_pixelDraw(x1, y1, i)) return; } else { if(this->_pixelDraw(x1 - ax, y1 + ay, i)) return; } }
			}
		}
		this->_pixelDraw(x2, y2, i);
	}
}

// Per-pixel draw body (FIXED method -> monomorphic -> V8 inlines it). Advances the
// column's gouraud, samples the texture and writes the pixel. Returns true to
// cut the line when the texture's 2 end-codes were detected.
bool Vdp1::_pixelDraw(int32_t x, int32_t y, int32_t i)
{
	// The dot's character column is _lineColumn's.
	//? Only X: the rows a sprite drawn taller or shorter than its character shows are still floor(i * H / total)
	//? (_drawQuad), which the figure doesn't show: the console with the link (#1-#3).
	const int32_t currentStep = this->_lineColumn(i);
	if(this->_getpixel(this->_drawNumLine, currentStep))
	{
		// an end code: the first the line meets is transparent, the second stops it (_drawLine)
		if(currentStep != this->_drawPreviousStep) { this->_drawPreviousStep = currentStep; if(++this->_drawEnds == 2) return true; }
	}
	else this->_putpixel(*this->_drawCmd, x, y);
	// Gouraud: the dot just drawn took the value the walk had reached, its vertex's at the line's first dot; the
	// next takes one step more (#285). It used to step before the dot, so a line's first dot took a step from its
	// vertex.
	this->_colLeft.r += this->_drawStepR; this->_colLeft.g += this->_drawStepG; this->_colLeft.b += this->_drawStepB;
	return false;
}

// The character's column the line's dot i takes, before inversion (_getpixel mirrors it): a quad's line takes its
// character's dots by Figure 6.5's rules (p.82), high-speed shrink changes only lines to be reduced (p.81), and a
// line or polyline (_lineGouraud) has no character and keeps its step, 0.
int32_t Vdp1::_lineColumn(int32_t i)
{
	if(this->_drawTexLength <= 0) return static_cast<int32_t>(i * this->_drawStepTex);
	if(this->_gpHss && this->_drawTexLength < static_cast<int32_t>(this->_charWidth)) return this->_hssColumn(i);
	return _figureDot(i, this->_drawTexLength, static_cast<int32_t>(this->_charWidth));
}

// Line with gouraud between two vertices of the table (for polyline/line). The R, G, B values
// interpolated across the four points (two for lines) are added to the colour (p.64, Table 5.3
// p.65): the first dot takes the first vertex's value and the last the second's, so the steps are the line's dots
// less one, counted as _drawLine walks it (not greedy). The native divided by the greedy walk's count, so the last
// dot stopped short of its vertex (#285).
//? How the console steps between the vertices (its precision, its rounding) the manual doesn't say: here a double
//? per channel, truncated by _gouraudAdjust. Unmeasured on the console (#1-#3): #285's disc.
void Vdp1::_lineGouraud(const Command& cmd, int32_t x1, int32_t y1, int32_t x2, int32_t y2, const ColorRGB& table1, const ColorRGB& table2)
{
	const int32_t len = this->_iterateLine(x1, y1, x2, y2, false, nullptr);
	const double stepR = this->_interp(table1.r, table2.r, len - 1);
	const double stepG = this->_interp(table1.g, table2.g, len - 1);
	const double stepB = this->_interp(table1.b, table2.b, len - 1);
	this->_colLeft.r = table1.r; this->_colLeft.g = table1.g; this->_colLeft.b = table1.b;
	this->_drawTexLength = 0;   // no character: _pixelDraw keeps the step, not the last quad's line (#165)
	this->_drawLine(cmd, x1, y1, x2, y2, false, 0, 0, stepR, stepG, stepB);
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

// Rasterizes the quad (tl, bl, tr, br) sampling the texture per scanline with
// affine interpolation (edge-walking), plus gouraud. Ported from drawQuad().
void Vdp1::_drawQuad(const Command& cmd, int32_t tlx, int32_t tly, int32_t blx, int32_t bly, int32_t trx, int32_t try_, int32_t brx, int32_t bry)
{
	if(this->_preClipped(tlx, tly, blx, bly, trx, try_, brx, bry)) return;

	this->_charWidth = ((cmd.size >> 8) & 0x3F) * 8;
	this->_charHeight = cmd.size & 0xFF;

	// Walks and stores the coordinates of the left and right edges.
	int32_t ni = 0, nd = 0;
	const int32_t totalLeft = this->_iterateLine(tlx, tly, blx, bly, false, [this, &ni](int32_t x, int32_t y, int32_t i) -> int32_t
	{
		if(i < VDP1_LINE_DOTS_MAX) { this->_xLeft[i] = x; this->_yLeft[i] = y; } ni = i; return 0;
	});
	const int32_t totalRight = this->_iterateLine(trx, try_, brx, bry, false, [this, &nd](int32_t x, int32_t y, int32_t i) -> int32_t
	{
		if(i < VDP1_LINE_DOTS_MAX) { this->_xRight[i] = x; this->_yRight[i] = y; } nd = i; return 0;
	});
	if(totalLeft == 0x7FFFFFFF || totalRight == 0x7FFFFFFF) return;

	const int32_t total = std::max(totalLeft, totalRight);
	if(total <= 0) return;

	// Gouraud: interpolates A->D (left) and B->C (right) over "total" scanlines.
	const bool gouraud = (cmd.pmod & 0x4) != 0;
	ColorRGB colA, colB;
	double stepLeftR = 0, stepLeftG = 0, stepLeftB = 0, stepRightR = 0, stepRightG = 0, stepRightB = 0;
	if(gouraud)
	{
		this->_loadGouraud(cmd);
		// _grd[0..3] are the vertices A,B,C,D of the table, in that order (gouraudTable
		// of vidsoft.c). The quad arrives as TL=A, BL=D, TR=B, BR=C (see the call in
		// _spriteDistorted/_polygon), so the LEFT edge goes A->D and the
		// RIGHT one goes B->C. It is the "colors[0]=A; colors[1]=D; colors[2]=B; colors[3]=C"
		// of drawQuad(). Careful with the indices: D is _grd[3] and B is _grd[1], NOT the other way around.
		colA = this->_grd[0]; const ColorRGB colD = this->_grd[3]; colB = this->_grd[1]; const ColorRGB colC = this->_grd[2];
		// The first row takes A and B, the last D and C, and each row's first dot its left edge's value and its last
		// dot its right edge's (below): rows - 1 and dots - 1 steps, so every vertex takes its own entry (p.64,
		// Table 5.3 p.65). The native divided by the rows and the dots, so the last row and column stopped a step
		// short of C and D (#285).
		//? The console's stepping between them (precision, rounding) is unknown, as in _lineGouraud (#1-#3).
		const double rowSteps = total - 1;
		stepLeftR = this->_interp(colA.r, colD.r, rowSteps); stepLeftG = this->_interp(colA.g, colD.g, rowSteps); stepLeftB = this->_interp(colA.b, colD.b, rowSteps);
		stepRightR = this->_interp(colB.r, colC.r, rowSteps); stepRightG = this->_interp(colB.g, colC.g, rowSteps); stepRightB = this->_interp(colB.b, colC.b, rowSteps);
	}

	// The shorter side advances less than a pixel per scanline (it stretches the texture).
	double stepLeftLine = 1, stepRightLine = 1;
	if(total == totalLeft && totalLeft != totalRight) stepRightLine = static_cast<double>(totalRight) / totalLeft;
	else if(totalLeft != totalRight) stepLeftLine = static_cast<double>(totalLeft) / totalRight;

	for(int32_t i = 0; i < total; i++)
	{
		const int32_t iLeft = std::min(VDP1_LINE_DOTS_MAX - 1, static_cast<int32_t>(i * stepLeftLine));
		const int32_t iRight = std::min(VDP1_LINE_DOTS_MAX - 1, static_cast<int32_t>(i * stepRightLine));
		const int32_t xL = this->_xLeft[iLeft], yL = this->_yLeft[iLeft];
		const int32_t xR = this->_xRight[iRight], yR = this->_yRight[iRight];

		// Scanline length and texture steps.
		const int32_t length = this->_iterateLine(xL, yL, xR, yR, true, [](int32_t, int32_t, int32_t) -> int32_t { return 0; });
		const double stepTexX = this->_interp(0, this->_charWidth, length);
		const double stepTexY = this->_interp(0, this->_charHeight, total);

		double stepLRr = 0, stepLRg = 0, stepLRb = 0;
		if(gouraud)
		{
			const double leftR = colA.r + stepLeftR * i, leftG = colA.g + stepLeftG * i, leftB = colA.b + stepLeftB * i;
			const double rightR = colB.r + stepRightR * i, rightG = colB.g + stepRightG * i, rightB = colB.b + stepRightB * i;
			stepLRr = this->_interp(leftR, rightR, length - 1);
			stepLRg = this->_interp(leftG, rightG, length - 1);
			stepLRb = this->_interp(leftB, rightB, length - 1);
			this->_colLeft.r = leftR; this->_colLeft.g = leftG; this->_colLeft.b = leftB;
		}

		this->_drawTexLength = length;
		this->_drawLine(cmd, xL, yL, xR, yR, true, static_cast<int32_t>(stepTexY * i), stepTexX, stepLRr, stepLRg, stepLRb);
	}
}

// --- Output: display bank -> RGBA ---
// The framebuffer holds raw values; the one that interprets them on the HW is the
// VDP2 with SPCTL: bits 0-3 give the SPRITE TYPE (how the word is split into
// priority / color calculation / color index and where the shadow
// bit lands) and bit 5 (SPCLMD) says whether an MSB of 1 means "direct RGB".
// We do that decoding here to return RGBA without touching vdp2.js.
// Color offset that the VDP2 applies to the sprite layer. Exact port of
// ReadVdp2ColorOffset(regs, info, 0x40, 0x40) from vidsoft.c: bit 6 of CLOFEN
// enables the offset for sprites and bit 6 of CLOFSL picks register set
// A (COAR/COAG/COAB) or B (COBR/COBG/COBB). Each COxx is a signed 9-bit
// value. Returns [r,g,b] or null if it is disabled. It is added where the sprite is the top image,
// after its color calculation (_mixWithVdp2, #157).
//ok, 16-07-2026
Vdp1::ColorOffset Vdp1::_readColorOffsetSprite(const std::vector<uint8_t>* regs2)
{
	if(!regs2) return {false, {0, 0, 0}};
	const auto rw = [regs2](uint32_t a) -> uint32_t { return (((*regs2)[a] << 8) | (*regs2)[a + 1]) & 0xFFFF; };
	if(!(rw(0x110) & 0x40)) return {false, {0, 0, 0}};                     // CLOFEN
	const auto s9 = [](uint32_t v) -> int32_t { v &= 0x1FF; return (v & 0x100) ? static_cast<int32_t>(v) - 0x200 : static_cast<int32_t>(v); };
	if(rw(0x112) & 0x40)                                            // CLOFSL: 1 = set B
		return {true, { s9(rw(0x11A)), s9(rw(0x11C)), s9(rw(0x11E)) }};      // COBR/COBG/COBB
	return {true, { s9(rw(0x114)), s9(rw(0x116)), s9(rw(0x118)) }};         // COAR/COAG/COAB
}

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
// vdp2._alphaOfRatio() uses for the NBGs (ratio 0 = 31:1, 31 = 1:31, pp.243-244, #169).
// It is not re-derived here on purpose: two alpha conventions in the same compositor
// is how the bugs that nobody finds get in.
//ok, 17-07-2026
// The four SPCCCS conditions, exactly:
//   0: only when the priority number is less than or equal to the color calculation condition number
//   1: only when the priority number matches the color calculation condition number
//   2: only when the priority number is greater than or equal to the color calculation condition number
//   3: only when the top bit of color data equals 1
// CAREFUL: what is compared is the priority ALREADY RESOLVED by PRISA-D, not the raw PR
// bits of the word. The PR bits are an index; the priority is what is returned by the
// register they index.
//ok, 17-07-2026
bool Vdp1::_ccApplies(uint32_t spcccs, uint32_t spccn, uint32_t prio, uint16_t pix)
{
	if(spcccs == 0) return prio <= spccn;
	if(spcccs == 1) return prio == spccn;
	if(spcccs == 2) return prio >= spccn;
	return (pix & 0x8000) != 0;
}

// The color calculation of a sprite that is the top image with its second image: the rule is the VDP2's, in
// one place (Vdp2::colorCalc, #168), so CCCTL's CCMD adds the two saturating at FFH and CCRTMD takes the second
// image's screen's ratio, as for the scroll screens (ST-058-R2 pp.234-235). Before, the sprite was always
// blended by its own ratio, whatever the mode.
//ok, 23-11-2026
// THE COLOR OFFSET GOES AFTER THE BLEND (#157): the color offset function is processed after the color
// calculation function, and the color calculation result is the top image screen, so the enable bit that
// counts is the top image's (CLOFEN's note, ST-058-R2 p.251), the rule #132 applied to the VDP2's layers. So
// 'second' is the VDP2's image BEFORE its offset (vdp2.fbBeforeOffset), and 'offset' is the sprite's own
// (SPCOEN/SPCOSL, {0, 0, 0} when off), added to the blend's result and then saturated. Before, the sprite's
// offset went in before the blend and the second image carried the layer's offset.
//ok, 23-11-2026
// The JS writes into a Uint8ClampedArray: below 0 -> 0, above 255 -> 255
static inline uint8_t clamp8(int32_t v)
{
	return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

void Vdp1::_mixWithVdp2(std::vector<uint8_t>& out, uint32_t o, int ccMode, const std::array<int, 3>& second, int alphaTop, int alphaSecond, int32_t r, int32_t g, int32_t b, const std::array<int32_t, 3>& offset)
{
	int rr = r, gg = g, bb = b;
	Vdp2::colorCalc(ccMode, alphaTop, alphaSecond, second, rr, gg, bb);
	out[o]     = clamp8(rr + offset[0]);
	out[o + 1] = clamp8(gg + offset[1]);
	out[o + 2] = clamp8(bb + offset[2]);
	out[o + 3] = 255;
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
// ==== chunk vdp1_06 ====
std::vector<uint8_t>& Vdp1::_composeOutput(const std::vector<uint8_t>* prioVdp2, const std::vector<uint8_t>* fbVdp2, const std::vector<uint8_t>* shadowOk, const std::vector<uint8_t>* fbBeforeOffset, const std::vector<uint8_t>* spriteShown, const std::vector<uint8_t>* ratioVdp2, const std::vector<uint8_t>* lineColorSprite)
{
	this->_configureResolutionTv();   // this.fb can change size: it goes FIRST
	auto& out = this->fb;
	const auto& src = this->_fbDisplay;
	const std::vector<uint8_t>* regs2 = this->bus->vdp2Regs.empty() ? nullptr : &this->bus->vdp2Regs;
	//? Without VDP2 (test bus) we assume SPCLMD=1 and type 0, which is the most
	//? permissive: it lets RGB sprites show without depending on the VDP2 config.
	uint16_t spctl = regs2 ? ((((*regs2)[0xE0] << 8) | (*regs2)[0xE1]) & 0xFFFF) : 0x0020;
	uint16_t craofb = regs2 ? ((((*regs2)[0xE6] << 8) | (*regs2)[0xE7]) & 0xFFFF) : 0;
	// SDCTL: its TPSDSL decides the transparent shadow (#292); the screens' bits come per pixel in shadowOk
	uint16_t sdctl = regs2 ? ((((*regs2)[VDP2_REG_SDCTL] << 8) | (*regs2)[VDP2_REG_SDCTL + 1]) & 0xFFFF) : 0;
	uint32_t type = spctl & 0xF;
	bool rgbMode = (spctl & 0x20) != 0;         // SPCLMD
	bool windowSprite = (spctl & 0x10) != 0;   // SPWINEN
	// The sprite layer's window (WCTLC's upper byte, ST-058-R2 p.193) is the VDP2's: it leaves the answer per
	// pixel in spriteShown, and a pixel it hides is transparent here, before anything else (#159).
	uint32_t offColor = (craofb & 0x70) << 4;
	// Signed sum per channel (COLOR_ADD from vidsoft.c), after the color calculation (#157, the comment over
	// _mixWithVdp2). The clamp to 0-255 is done on its own by the Uint8ClampedArray of this.fb, same as COLOR_ADDt.
	auto colorOffset = this->_readColorOffsetSprite(regs2);
	const std::array<int32_t, 3> offset = colorOffset.ok ? colorOffset.c : std::array<int32_t, 3>{ 0, 0, 0 };
	bool bpp16 = this->_fbBpp == 2;
	SpriteInfo& spi = this->_spi;
	auto& pris = this->_readPrioritiesSprite(regs2);
	//? Without the VDP2 priority buffer there is nothing to resolve against: standalone render()
	//? and the tests compose this way. It draws permissively, in line with the //? from
	//? above about SPCTL. Applying "priority 0 = not displayed" without VDP2 would leave EVERYTHING
	//? transparent with the registers at zero -which is exactly the test bus-: it would be
	//? trading a permissive default for a black screen.
	bool resolvePrio = prioVdp2 != nullptr;

	auto& ccrs = this->_readRatiosSprite(regs2);
	uint32_t spccn  = (spctl >> 8) & 0x7;     // SPCCN: condition number
	uint32_t spcccs = (spctl >> 12) & 0x3;    // SPCCCS: which of the four conditions
	// SPCCEN, the master enable of sprite color calculation. It lives in CCCTL
	// (the conditions are valid only when the SPCCEN bit in the
	// color calculation control register is 1) but its bit is not documented. It comes from two
	// places in the project itself, which agree: vdp2._configCommon documents that the
	// bit of each layer "is the same in CCCTL, CLOFEN, CLOFSL and MZCTL", and
	// _readColorOffsetSprite (up above) uses 0x40 for the sprite in CLOFEN.
	uint16_t ccctl = regs2 ? ((((*regs2)[0xEC] << 8) | (*regs2)[0xED]) & 0xFFFF) : 0;
	// Without the VDP2 framebuffer there is nothing to blend with: it composes opaque.
	bool makeCC = ((ccctl & 0x40) != 0) && fbVdp2 != nullptr;
	// The second image of the blend: the VDP2's image before its color offset (#157); without it, fbVdp2.
	const std::vector<uint8_t>* second = fbBeforeOffset ? fbBeforeOffset : fbVdp2;
	// CCMD and CCRTMD, read as the VDP2 reads them for its layers (#168)
	const int ccMode = Vdp2::ccModeOf(ccctl);
	// The second image and its ratio at a pixel (#168): the line color of the line where SPLCEN inserts it under
	// the sprite layer (Vdp2::spriteLineColor), otherwise the VDP2's top image, whose ratio is Vdp2::_alpha's: a
	// scroll screen's, or the back screen's (CCRLB BKCCRT) where none covers it.
	//? Without ratioVdp2 (a caller that doesn't pass it) the second image's ratio is taken as opaque, as the VDP2
	//? takes the back screen's when it has none.
	const auto secondImage = [&](uint32_t y, uint32_t o, uint32_t k, std::array<int, 3>& rgb) -> int
	{
		const size_t e = static_cast<size_t>(y) * VDP2_SPRITE_LNC_BYTES;
		if(lineColorSprite && e + VDP2_SPRITE_LNC_BYTES <= lineColorSprite->size() && (*lineColorSprite)[e + VDP2_SPRITE_LNC_ON])
		{
			rgb = { (*lineColorSprite)[e], (*lineColorSprite)[e + 1], (*lineColorSprite)[e + 2] };
			return (*lineColorSprite)[e + VDP2_SPRITE_LNC_RATIO];
		}
		rgb = { (*second)[o], (*second)[o + 1], (*second)[o + 2] };
		return ratioVdp2 ? (*ratioVdp2)[k] : VDP2_ALPHA_OPAQUE;
	};
	std::array<int, 3> secondRgb{};
	// The shadow needs both things: the background to darken, and shadowOk to
	// know whether that layer accepts it. Without either of the two it is left transparent, which is
	// how it used to behave.
	bool makeShadow = fbVdp2 != nullptr && shadowOk != nullptr;

	// --- BANK READOUT WHEN THE SCREEN DOES NOT MEASURE THE SAME AS THE FRAMEBUFFER ---
	//
	// The VDP1 draws into a bank of FIXED size according to its mode: 512x256 (16 bpp, the
	// normal one), 1024x256 (8 bpp) or 512x512 (rotation). The screen, on the other hand, is set by
	// the VDP2's TVMD and can ask for 640/704 wide and 448 high (double-density).
	// When the screen asks for MORE than the bank has, the hardware DOUBLES the
	// pixel; reading it 1:1 would run past the end of the row and bring in the next row, which
	// is how sprites come out "diagonal".
	//
	// The rule covers the four VDP1/VDP2 combinations at once: a 512 bank with a
	// 704 screen doubles, a 1024 bank with a 704 screen goes 1:1, and the normal
	// modes (320/352 x 224/240) touch nothing because they never exceed the bank.
	//
	// It is the missing half of hi-res: without this, putting the real width in the VDP2
	// ruins the output instead of fixing it. Sebas saw it in Sega Touring Car (translated):
	// "the broken pixels showing 3d" — the HUD reading pieces of the framebuffer that did not
	// belong to it.
	bool dupX = this->width > this->_fbWidth;
	bool dupY = this->height  > this->_fbHeight;
	// #215: a capture in double-density interlace whose two banks were each drawn with DIE takes, for each VDP2
	// line, the bank whose DIL is the line's field (DIL 1 draws the odd lines, _checkDil); the drawing bank is
	// whole by then, its frame drawn. Otherwise the display bank, as always.
	const bool weave = this->weaveFields && dupY && !this->workerMode && ((this->_fbcrDisplay & FBCR_DIE) != 0) &&
		((this->_fbcrSwitch & FBCR_DIE) != 0) && (this->bus->vdp1Fb.size() == src.size());
	const uint32_t displayField = ((this->_fbcrDisplay & FBCR_DIL) != 0) ? 1 : 0;

	for(uint32_t y = 0; y < this->height; y++)
	{
		uint32_t rowFb = (dupY ? (y >> 1) : y) * this->_fbWidth;
		const std::vector<uint8_t>& bank = (weave && ((y & 1) != displayField)) ? this->bus->vdp1Fb : src;
		for(uint32_t x = 0; x < this->width; x++)
		{
			uint32_t k = y * this->width + x;
			uint32_t o = k * 4;
			uint32_t sx = dupX ? (x >> 1) : x;
			uint16_t pix = bpp16 ? this->_fbRead(bank, rowFb + sx) : bank[rowFb + sx];

			if(pix == 0) { out[o + 3] = 0; continue; }   // 0 is always transparent
			//? A shadow sprite the window hides casts no shadow: the window makes the sprite transparent and the
			//? manual says nothing of shadows under it; not measured on a console.
			if(spriteShown && !(*spriteShown)[k]) { out[o + 3] = 0; continue; }   // the sprite layer's window (#159)

			if(bpp16 && (pix & 0x8000) && rgbMode)
			{
				// Direct RGB. 0x8000 (RGB black) is only drawn for types
				// 0-1 or for types 2-7 without sprite window; types 8-F
				// always treat it as transparent.
				if(!(pix != 0x8000 || type < 2 || (type < 8 && !windowSprite))) { out[o + 3] = 0; continue; }
				// With RGB data the priority bit, color calculation ratio
				// bit and shadow bit are taken as 0. So the PR index is 0
				// and the priority ALWAYS comes from sprite register 0.
				if(resolvePrio && (pris[0] == 0 || pris[0] < (*prioVdp2)[k])) { out[o + 3] = 0; continue; }
				// Same rule: the CC index is also 0, so the ratio
				// comes from sprite register 0 no matter what those bits hold (which in
				// RGB are color, not CC).
				int32_t rD = static_cast<int32_t>((pix & 0x1F) * 8);
				int32_t gD = static_cast<int32_t>(((pix >> 5) & 0x1F) * 8);
				int32_t bD = static_cast<int32_t>(((pix >> 10) & 0x1F) * 8);
				if(makeCC && this->_ccApplies(spcccs, spccn, pris[0], pix))
				{
					const int alphaSecond = secondImage(y, o, k, secondRgb);
					this->_mixWithVdp2(out, o, ccMode, secondRgb, ccrs[0], alphaSecond, rD, gD, bD, offset);
				}
				else { out[o] = clamp8(rD + offset[0]); out[o + 1] = clamp8(gD + offset[1]); out[o + 2] = clamp8(bD + offset[2]); out[o + 3] = 255; }
				continue;
			}

			// Color bank: the sprite type splits the word and marks the shadows.
			this->_infoPixelSprite(type, pix, spi);

			// THE SHADOWS (ST-058-R2 chapter 14, pp.256-259, #292). Three, and the word decides which:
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
			//? read two ways would darken every window sprite (#159's frames), so it is read one way. Not measured.
			//? The word 8000H under the window stays a transparent dot, as before #292; not measured either.
			const bool msbShadow = spi.shadowMsb && !windowSprite;
			// NORMAL SHADOW. The sprite ALWAYS becomes transparent
			// -it is forcibly made transparent- and it also halves the brightness
			// of what was left underneath, but only if BOTH hold:
			//   1. Shadowing is only used when the shadowing sprite has the highest
			//      priority: it has to beat the VDP2 (a tie goes to the sprite),
			//      and priority 0 is not displayed.
			//   2. The layer underneath has to ACCEPT the shadow (its bit in SDCTL). The
			//      VDP1 does not know that -it does not know WHICH layer painted-, that is why vdp2.js passes
			//      shadowOk[], sibling of priorities[].
			// If they do not hold, transparent: the VDP2 shows without shadow. It is what it did
			// before and it is still preferable to painting a black that does not belong.
			// SDCTL is cleared to 0 on reset, so a game that does not ask for it sees
			// EXACTLY what it saw before.
			//? The shadow halves the VDP2's finished image, its color offset included, as before #157: chapters 13
			//? and 14 of ST-058-R2 (color offset, shadow) do not order one against the other; not measured on a console.
			// THE TRANSPARENT SHADOW does the same with TPSDSL at 1. Its PR bits are 0, so its priority is sprite
			// register 0's, as any dot whose PR bits are 0.
			//? The normal shadow's two conditions are taken for the transparent shadow as they are (p.259 names the
			//? two together for SDCTL); p.258's picture, Figure 14.4, is lost in our copy. Not measured.
			if(spi.shadowMsb && windowSprite && pix == VDP2_SPRITE_TRANSPARENT_SHADOW) { out[o + 3] = 0; continue; }
			const bool transparentShadow = msbShadow && pix == VDP2_SPRITE_TRANSPARENT_SHADOW;
			if(spi.shadowNormal || transparentShadow)
			{
				uint32_t prioS = pris[spi.priority];
				if(makeShadow && (*shadowOk)[k] && prioS != 0
					&& (spi.shadowNormal || (sdctl & VDP2_SDCTL_TPSDSL) != 0)
					&& !(resolvePrio && prioS < (*prioVdp2)[k]))
				{
					out[o]     = (*fbVdp2)[o]     >> 1;
					out[o + 1] = (*fbVdp2)[o + 1] >> 1;
					out[o + 2] = (*fbVdp2)[o + 2] >> 1;
					out[o + 3] = 255;
				}
				else out[o + 3] = 0;
				continue;
			}

			// Priority: spi.priority holds the PR bits, which are an INDEX into PRISA-D, not
			// the priority. A tie against the VDP2 goes to the sprite (the
			// order is sprite -> RBG0 -> NBG0 -> NBG1 -> NBG2 -> NBG3), so
			// the VDP2 only covers it if its priority is STRICTLY higher.
			uint32_t prio = pris[spi.priority];
			if(resolvePrio && (prio == 0 || prio < (*prioVdp2)[k])) { out[o + 3] = 0; continue; }

			const ColorRGB cram = this->_cramColor(offColor + spi.index);
			const int32_t rC = static_cast<int32_t>(cram.r);
			const int32_t gC = static_cast<int32_t>(cram.g);
			const int32_t bC = static_cast<int32_t>(cram.b);
			// Color calculation: spi.calcColor holds the CC bits, which are an INDEX into
			// CCRSA-D just as the PR bits are into PRISA-D. It only applies if SPCCEN is
			// set AND the condition chosen by SPCCCS holds. The mode decides whether its ratio counts (#168).
			if(makeCC && this->_ccApplies(spcccs, spccn, prio, pix))
			{
				const int alphaSecond = secondImage(y, o, k, secondRgb);
				this->_mixWithVdp2(out, o, ccMode, secondRgb, ccrs[spi.calcColor], alphaSecond, rC, gC, bC, offset);
			}
			else { out[o] = clamp8(rC + offset[0]); out[o + 1] = clamp8(gC + offset[1]); out[o + 2] = clamp8(bC + offset[2]); out[o + 3] = 255; }
			// THE SPRITE SHADOW (#292): the dot drawn, then darkened by half as the normal shadow darkens a screen.
			//? Halved after its color calculation and color offset, the order the normal shadow has (it halves the
			//? VDP2's finished image): chapters 12 to 14 of ST-058-R2 don't order the shadow against either (#157's
			//? //?). Not measured on a console.
			if(msbShadow)
			{
				out[o]     >>= 1;
				out[o + 1] >>= 1;
				out[o + 2] >>= 1;
			}
		}
	}
	return out;
}

// Vdp1GetSpritePixelInfo: the VDP2's 16 sprite types (SPCTL bits 0-3).
// Each type splits the framebuffer word differently between shadow bit,
// priority, color calculation and color index. It writes into "res" so as not to
// allocate an object per pixel.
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
