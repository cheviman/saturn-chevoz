/**
 *    Name:         vdp1.h
 *    Description:  The Saturn's VDP1: sprite and polygon processor. A line-for-line port of htmlsaturn's vdp1.js.
 *    Version:      0.1.13
 *    Created:      16-11-2026
 *    Modified:     13-12-2026 (#554: the change past V-Blank-OUT, latchChange and changeCycle; VDP1_CHANGE_LINE gone)
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>
#include <array>
#include <vector>
#include <string>
#include <functional>
#include <memory>
#include <limits>
#include <cmath>

#include "bus.h"

namespace saturn {
struct Vdp2SpriteDot;   // vdp2.h: a sprite dot as the VDP2 composes it (#294)
// A vertex coordinate ranges from -1024 to 1023 (ST-013-R3 6.7, p.105). All of a shape's vertices take the same
// local coordinates, so two vertices inside the range are at most this far apart on an axis, and so is every
// line drawn between a quad's edges (#146).
constexpr int32_t VDP1_VERTEX_MIN = -1024;
constexpr int32_t VDP1_VERTEX_MAX = 1023;
constexpr int32_t VDP1_LINE_SPAN_MAX = VDP1_VERTEX_MAX - VDP1_VERTEX_MIN;
constexpr int32_t VDP1_LINE_DOTS_MAX = VDP1_LINE_SPAN_MAX + 1;
// The bits of a vertex word the VDP1 takes: 13, bit 12 the sign. A console drew #419's disc (vdp1_vertex, photo of
// 04-12-2026): a corner moved by 0x2000 or 0x8000 drew the control square, one moved by 0x0400, 0x0800, -0x0800 or
// 0x1000 didn't, so bits 15-13 are dropped and bits 12-10 count, against p.105's 11 bits with 15-11 copies of 10.
constexpr int VDP1_VERTEX_BITS = 13;

// The registers the drawing writes (ST-013-R3 Table 4.1, p. 34): the transfer end status, the last and the current
// operation command addresses.
constexpr uint32_t VDP1_EDSR = 0x10;
constexpr uint32_t VDP1_LOPR = 0x12;
constexpr uint32_t VDP1_COPR = 0x14;
constexpr uint16_t VDP1_EDSR_CEF = 0x2;   // bit 1: the current frame's end bit fetch status (4.6, p. 53)

// THE TIME A DRAWING TAKES (#387, #428). The VDP1 works through the draw commands held in VRAM and paints the parts
// in the frame buffer one pixel at a time (ST-013-R3 1.1, p. 1), on the VDP clock, the system's own (Table 4.2, p. 37):
// one scheduler cycle is one VDP1 clock. The manual gives no figure for a dot or a table; the console's (#428's disc
// sdk/tests/vdp1_timing 0.1.0 on a SAROO console, 06-12-2026: 41 lists timed from the PTMR write to CEF on the
// master's FRT, the figures on #428 and in sdk/tests/vdp1_timing.py's CONSOLE). docs/decisions.md has the arithmetic.
// They are in ten-thousandths of a cycle (VDP1_COST_UNIT): a table is 16.471 cycles, and SKIP_1024 would be off by 482
// cycles at whole ones. The walk keeps the fraction between tables (_drawFrac).
constexpr int64_t VDP1_COST_UNIT = 10000;
// Every table fetched, whatever it holds: SKIP_n and LOCAL_n end together at every n (16, 64, 256, 1024), so a skipped
// table ("reading of the table is terminated", 3.1) costs what a processed local coordinate does; the least squares
// line through their least figures is 16.471 a table (residuals 13, -10, -4 and 2 cycles), about one 16-bit word of
// the table's 16 a cycle (VRAM is accessed in short bursts, 2.2).
constexpr int64_t VDP1_TABLE_COST = 164715;
// A 20H-byte table read besides the command (3.3, Figure 3.2): the colour lookup table of colour mode 1, "read if
// specified" once a command (3.1 step 5). SPR64_M1 is 18 cycles a sprite over SPR64_M0 (92,272 - 91,984 over 16),
// a table's fetch within the 6 cycles a command the case's grain leaves.
constexpr int64_t VDP1_LOOKUP_TABLE_COST = VDP1_TABLE_COST;
// The Gouraud shading table, 8 bytes read once a command (3.1 step 5, Figure 3.2): a quarter of a table's 20H.
constexpr int64_t VDP1_GOURAUD_TABLE_COST = VDP1_TABLE_COST / 4;
// A part (a polygon or a normal sprite, the two the disc drew) on top of its table: what POLY_64, POLY_128 and ENTER_PC1
// leave besides their lines (the three solved together with VDP1_LINE_COST and VDP1_DOT_COST).
constexpr int64_t VDP1_PART_COST = 193462;
// A quad's line, walked from its left edge's dot to its right's: VDP1_LINE_COST + VDP1_DOT_COST a dot walked. From
// POLY_64 (64 lines of 64 dots, 5,724.8 a polygon), POLY_128 (128 of 128, 21,282.8) and ENTER_PC1 (64 lines of 472
// dots with pre-clipping off, every dot walked, 37,129.8): 12.175 a line and 1.2027 a dot. The dots walked count,
// not the dots written: POLY64_MESH (half of them written) and POLY64_HLUM end with POLY_64 (91,888 all three).
constexpr int64_t VDP1_LINE_COST = 121746;
constexpr int64_t VDP1_DOT_COST = 12027;
// Short lines take longer than that: POLY_8 and POLY_16 are 95 and 103 cycles a polygon over it, SPR8_M5 and
// SPR16_M0 137 and 187. A line takes the longer of the two times, the one above and VDP1_*_FRONT_COST +
// VDP1_FRONT_DOT_COST a dot: from the 8 and 16 cases, 29.52 + 0.520 a dot for a polygon's line and 34.77 + 0.520 for
// a sprite's (the same slope from both pairs). At 32 dots the sprite's is the longer (51.4 against 50.7, SPR32_M0
// 51.36 a line) and the polygon's the shorter (46.2, POLY_32 51.17).
//? Why a line has two times is not known (a front end that reads and steps, a back end that writes, the longer
//? deciding?); POLY_32 stays 16 cycles a polygon over the model, 1 %, 261 cycles of the case: no rule found fits it
//? with the 8, 16, 64 and 128 cases.
constexpr int64_t VDP1_POLYGON_FRONT_COST = 295221;
constexpr int64_t VDP1_SPRITE_FRONT_COST = 347721;
constexpr int64_t VDP1_FRONT_DOT_COST = 5199;
// Shadow and half-transparency read the frame buffer's dot before writing it (6.4, p. 94): POLY64_SHAD and
// POLY64_HTRN both take 557,400, 34,819 a polygon, 8.306 a dot walked in place of VDP1_DOT_COST. Half-luminance
// reads nothing and costs nothing (POLY64_HLUM = POLY_64).
//? One size only (64): whether part of it is a line's and not a dot's is not separated.
constexpr int64_t VDP1_READ_DOT_COST = 83059;
// Gouraud shading: POLY64_GOUR is 306 cycles a polygon over POLY_64; less its table (VDP1_GOURAUD_TABLE_COST), 4.717
// a line.
//? One size only: a line's or a dot's (0.074) is not separated; a line's is taken, as the shading's steps are set
//? for each line (5.3, p. 64: the four points' values interpolated along the edges, then along the line).
constexpr int64_t VDP1_GOURAUD_LINE_COST = 47169;
// Clipping against the system clipping area (CMDPMOD Pclp, bit 11, p. 79, Figure 6.6 p. 83: with pre-clipping,
// the calculation that tells whether clipping is needed runs). RIGHT_PC0 and BELOW_PC0 (wholly
// outside, pre-clipping on) take 1,338.8 a polygon: 20.616 a line once the part's is taken. ENTER_PC0's lines, 400
// dots outside then 72 inside, take the 72 dots' time and 5.660 more: the dots before the area aren't walked.
// STRAD_PC0 and STRAD_PC1 (32 dots inside, then 32 outside to the right) end together, the 32 inside's time and
// 3.89 and 3.80 more (3.846 taken): a line that leaves the area is not walked further, pre-clipping on or off. With pre-clipping off a line
// that never enters is walked whole: BELOW_PC1 89.06 a line, the model's 89.15.
//? RIGHT_PC1 (wholly right, pre-clipping off) is 85.96 a line, 3.19 under the model, 3,297 cycles of the case: why a
//? line right of the area costs less than one below it is not known, and one case is no rule: not fitted.
//? Measured on 64-dot lines and the right, left and bottom edges only; user clipping is not timed (the system
//? area is taken), nor whether a part wholly outside is rejected at once or line by line (the time is a line's).
constexpr int64_t VDP1_LINE_OUTSIDE_COST = 206164;
constexpr int64_t VDP1_LINE_ENTER_COST = 56596;
constexpr int64_t VDP1_LINE_EXIT_COST = 38459;
// WHAT THE DISC DIDN'T DRAW COSTS ITS TABLE ONLY (VDP1_TABLE_COST): an unmeasured time may not cut a list or move a
// draw end (03-12-2026, #428). The figures above are charged to a polygon or a normal sprite drawn into a 16-bit frame
// buffer without double interlace, with user clipping and MSB on off, the setting of every case (vdp1_timing's main.c:
// TVMR 0, FBCR 2, CMDPMOD with neither bit 10 nor bit 15); the rest is charged as a skipped table. Charging it the
// polygon's and the sprite's figures cut Daytona USA's attract lists (376 distorted sprites, ~500,000 cycles, past
// every field change: the race's textures load wrong later) and mic3d's last piece in every 8-bit frame buffer mode.
//? Scaled and distorted sprites (types 1-3), lines and polylines (5-7), 8-bit frame buffers (TVMR bit 0), double
//? interlace (FBCR DIE), user clipping (CMDPMOD bit 10) and MSB on (bit 15) have no figure: each waits for a case on
//? the console's disc (#524). Inside what is charged, slanted parts (the disc's were squares), high speed shrink, end codes
//? and transparent dots (every sprite case had ECD and SPD set) are charged by the dots walked, as above.
// The tables VDP1 VRAM holds: they are fetched every 20H bytes and VRAM ends at 7FFFFH (ST-013-R3 5.4). A drawing that
// has fetched more tables than that without its draw end command has gone round a loop (a table that links back): the
// console goes on walking it until the frame change, CEF at 0 (4.6, p. 53). The native stops it here and leaves it
// unfinished until the change or a new start, so a loop of skipped tables isn't walked 27,000 times a field.
//? The tables a loop's parts are drawn again are VDP1_VRAM_TABLES, not the console's count: with half-transparency or
//? a shadow the picture may differ (the console's count is the field's time over the loop's).
constexpr uint32_t VDP1_VRAM_TABLES = 0x80000 / 0x20;

class StateIo;   // machine/state_io.h: the save state's walk (#264)

class SystemBus;

class Vdp1 {
public:
	// The save state's walk (#264): every member that changes while the machine runs, saved and loaded in one order.
	void serialize(StateIo& s);
    // --- Types ---
    // A 32-byte command as _readCommand reads it (the JS object, field for field;
    // "already" is the JS name of the A vertex Y)
    struct Command {
        uint32_t addr;
        uint16_t ctrl;
        uint16_t link;
        uint16_t pmod;
        uint16_t colr;
        uint16_t srca;
        uint16_t size;
        int32_t xa;
        int32_t already;
        int32_t xb;
        int32_t yb;
        int32_t xc;
        int32_t yc;
        int32_t xd;
        int32_t yd;
        uint16_t grda;
    };

    // {r, g, b} as JS numbers; a Gouraud entry is a whole number in them (_colLeft, _drawGrdFrom, _drawGrdTo)
    struct ColorRGB {
        double r;
        double g;
        double b;
    };

    struct SpriteInfo {
        uint32_t index;
        uint32_t priority;
        uint32_t calcColor;
        bool shadowMsb;
        bool shadowNormal;
    };

    // --- Constructor / Destructor ---
    Vdp1(SystemBus* bus);
    ~Vdp1() = default;   // the JS has no destructor and the VDP1 allocates nothing

    // --- State (Public for debugging) ---
    SystemBus* bus;
    uint32_t width;
    uint32_t height;
    std::vector<uint8_t> fb; // RGBA output framebuffer (w * h * 4)

    // --- Real double buffer ---
    std::vector<uint8_t> _fbDisplay; // Private display bank (front)
    bool workerMode;
    std::vector<uint8_t> _fbTmp; // Temporary buffer for swapping

    // Bank geometry
    uint32_t _fbWidth;
    uint32_t _fbHeight;
    uint32_t _fbBpp; // 1 or 2
    uint32_t _interlaced;
    uint32_t _cramMode;

    // Local coordinate
    int32_t localX;
    int32_t localY;

    // Clip windows
    int32_t sysX2;
    int32_t sysY2;
    int32_t userX1;
    int32_t userY1;
    int32_t userX2;
    int32_t userY2;

    // Current pixel state
    uint32_t _pixel;
    // Whether the dot is drawn: decided by the character's code (transparent 0 unless SPD), not by the word it
    // becomes, since a lookup table's word 0000H is written as it is (ST-013-R3 Figure 6.18, p.101; #273)
    bool _pixOpaque;
    uint32_t _charWidth;
    uint32_t _charHeight;

    // The Gouraud table entry of the dot being drawn, per channel (_pixelDraw, #285)
    ColorRGB _colLeft;

    // State of the rasterization hot path
    Command* _drawCmd; //? Pointer to command in VRAM or local copy? JS uses object reference
    int32_t _drawNumLine;
    double _drawStepTex;
    // The Gouraud walk of the line being drawn (#285): its first and last dots' entries over its dots
    bool _drawGrd;
    ColorRGB _drawGrdFrom;
    ColorRGB _drawGrdTo;
    int32_t _drawGrdDots;
    double _drawPreviousStep;
    uint32_t _drawEnds;

    // Invariants of the current command
    bool _gpIsTextured;
    bool _gpSPD;
    bool _gpEndsOn;
    uint32_t _gpMode;
    uint32_t _gpFlip;
    uint32_t _gpAddrChar;
    uint32_t _gpColorbank;
    uint32_t _gpColorlut;
    bool _gpMesh;
    uint32_t _gpMsbon;
    uint32_t _gpSubmode;
    // High-speed shrink (CMDPMOD bit 12) on a scaled or distorted sprite, and FBCR's EOS (#133)
    bool _gpHss;
    uint32_t _gpEos;
    // Pixels in the line being drawn, as _drawQuad measures it (0 for _lineGouraud's lines): the character's
    // dots are picked by it (#165), and high-speed shrink compares it with the character's width to know
    // whether the line is reduced (#133)
    int32_t _drawTexLength;

    // Gouraud table of the current command (4 vertices xBGR555)
    std::array<ColorRGB, 4> _grd;

    // Reusable buffers for the quad edges: an edge of VDP1_LINE_SPAN_MAX has one dot more than it (#146)
    std::array<int32_t, VDP1_LINE_DOTS_MAX> _xLeft;
    std::array<int32_t, VDP1_LINE_DOTS_MAX> _yLeft;
    std::array<int32_t, VDP1_LINE_DOTS_MAX> _xRight;
    std::array<int32_t, VDP1_LINE_DOTS_MAX> _yRight;

    // Reusable object for sprite info
    SpriteInfo _spi;
    std::array<uint8_t, 8> _pris;
    std::array<uint8_t, 8> _ccrs;

    // FBCR's EOS, DIE and DIL as the last frame buffer switch left them (_swapBanks): the drawing takes them
    // from here, not from the register (ST-013-R3 p.35, #166)
    uint16_t _fbcrSwitch;
    // #215: the latch the display bank was drawn with (the one before the last switch), so a double-density
    // capture can tell which field each bank holds
    uint16_t _fbcrDisplay;
    // #215: the headless's capture in double-density interlace sets it while it composes: each VDP2 field takes the
    // bank drawn for it (the display bank or the drawing one), as the TV weaves two frames
    bool weaveFields;

    // Latched LOPR
    uint32_t _loprPending;

    // Diagnostics
    bool lastPlot;
    bool lastErase;
    // The bank displayed since the last change is in a 1-cycle field: it is erased when it is handed back (#421).
    bool _eraseDisplayed;
    // The change V-Blank-OUT took (latchChange), which the display's first H-Blank-IN makes (#554).
    bool _changeDue;
    // FBCR as V-Blank-OUT took it: the change puts its EOS, DIE and DIL in force.
    uint16_t _changeFbcr;
    bool lastSwap;
    uint32_t commandsDrawn;

    // The drawing over the system clock (#387), with the scheduler (machine.cpp); a rig without one draws in plot().
    // drawStarted, drawEnded: the last drawing's start and its draw end, in system cycles; drawEnded is -1 while it
    // runs and when it was cut. _drawAt: the cycle the next table's fetch starts. _drawEndAt: the draw end's cycle,
    // EV_VDP1_END's, -1 when none is due. _drawUntil: the next frame change, where the walk stops.
    int64_t drawStarted;
    int64_t drawEnded;
    int64_t _drawAt;
    int64_t _drawEndAt;
    int64_t _drawUntil;
    uint16_t _drawEndCopr;
    // The PTMR write with PTM 01B starts a drawing at `now` (bus, #387).
    void trigger(int64_t now);
    // ENDR written at `now` (bus, #429): the drawing in progress ends, without its draw end.
    void forceEnd(int64_t now);
    // EV_VDP1_END: the next table's fetch is due, or the draw end command's has ended: CEF, COPR and the interrupt.
    void drawEndEvent();
    // A drawing is in progress that walkTo may take further (the debugging core asks before it reads COPR, #449).
    bool walkPending() const { return this->_activeDraw && this->_drawEndAt < 0; }
    // The drawing catches up with `now`: every table whose fetch starts by then is read and drawn, COPR at the last.
    void walkTo(int64_t now);
    void _beginDrawing(int64_t now);
    void _cutDrawing(int64_t now);
    void _plotWhole();

    // State of the drawing IN PROGRESS
    bool _activeDraw;
    uint32_t _drawAddr;
    uint32_t _drawGuard;
    int32_t _drawReturn;
    uint32_t pxFrame;
    uint32_t _pxSegment;
    // The time of the table being drawn past its fetch, in VDP1_COST_UNIT (#428): its part and its lines. Scratch of
    // one table (the walk reads and draws a table at once).
    int64_t _drawCost;
    // The fraction of a cycle the tables so far left over, in VDP1_COST_UNIT: _drawAt is the whole cycles.
    int64_t _drawFrac;
    // The line being drawn against the system clipping area (#428): the dots walked before it entered the area, the
    // dots walked inside it, and where the walk is (LINE_BEFORE, LINE_INSIDE, LINE_LEFT).
    uint32_t _lineOut;
    uint32_t _lineIn;
    uint8_t _lineState;

    // --- Methods ---

    // VRAM Reads
    uint8_t _r8(uint32_t a);
    uint16_t _r16(uint32_t a);
    int16_t _s16(uint16_t v);
    int16_t _vertex(uint16_t v);
    uint16_t _reg(uint32_t a);
    void _setReg(uint32_t a, uint16_t v);

    // Register Accessors
    uint16_t _tvmr();
    uint16_t _fbcr();
    uint16_t _ptmr();
    uint16_t _ewdr();
    uint16_t _ewlr();
    uint16_t _ewrr();

    // Framebuffer Access
    uint16_t _fbRead(const std::vector<uint8_t>& buf, uint32_t idx);   // the bank is the caller's, as in vdp1.js (#153)
    void _fbWrite(std::vector<uint8_t>& buf, uint32_t idx, uint16_t v);

    // Color Helpers
    ColorRGB _cramColor(uint32_t idx);
    ColorRGB colorCram(uint32_t idx);
    ColorRGB colorOf(uint16_t w);
    uint16_t _color555(uint32_t r, uint32_t g, uint32_t b);
    uint16_t _mix555(uint16_t d, uint16_t s);

    // Command Reading
    Command _readCommand(uint32_t addr);
    void _localCoordinate(const Command& cmd);

    // Main Cycle
    void plot();
    // V-Blank-OUT: what FBCR asks for is taken, for the change of this line (#554).
    void latchChange();
    // The system cycle of this field's frame buffer change: the first H-Blank-IN past V-Blank-OUT (#554).
    int64_t changeCycle();
    // The bank geometry the worker sends along (the JS object {width, height, bpp, interlaced})
    struct GeoBank {
        uint32_t width;
        uint32_t height;
        uint32_t bpp;
        uint32_t interlaced;
    };
    // The VDP2 buffers are per pixel and may be absent (null in the JS): pointers, nullptr = absent
    // The sprite window's source for the VDP2: the MSB of the display bank's word under each screen pixel (#132).
    void publishSpriteWindow();
    // The composing thread's copies (#441, vdp2_worker): what composing a frame writes, what the core writes that
    // composing reads, and the part of composing that changes what the machine can read afterwards.
    void copyOutput(const Vdp1& from);
    void copyComposeInput(const Vdp1& from);
    void configureOutput();
    // #294: the sprite layer's dot under each screen pixel, decoded from the display bank by SPCTL, PRISA-PRISD,
    // CCRSA-CCRSD and SDCTL, for the VDP2 to compose among its images (Vdp2::spriteDots, before Vdp2::render)
    void publishSpriteLayer(std::vector<Vdp2SpriteDot>& dots);

    // Configuration
    void _configureGeometry();
    uint32_t _readModeCram();
    void _configureResolutionTv();
    bool _mustPlot();

    // Framebuffer Ops
    // displayed: the bank a 1-cycle field displayed, erased whatever FBCR now says (#421).
    void _erase(bool displayed = false);
    void _buildEraseVBlank();
    bool _swapBanks();
    void _changeBanks(uint16_t fbcr);
    void _refreshState();

    // Drawing
    // `until`: the cycle the walk stops at, a table whose fetch would start there or later waiting for the next walk
    // (#387); INT64_MAX walks to the end and ends there, as a rig without the system clock does.
    bool _drawCommands(double budget = std::numeric_limits<double>::infinity(), int64_t until = INT64_MAX);
    uint32_t _commandCost(uint32_t type, const Command& cmd);

    // Command Handlers
    void _userClipping(const Command& cmd);
    void _systemClipping(const Command& cmd);
    void _spriteNormal(const Command& cmd);
    void _spriteScaled(const Command& cmd);
    void _spriteDistorted(const Command& cmd);
    void _polygon(const Command& cmd);
    void _polyline(const Command& cmd);
    void _line(const Command& cmd);
    void _loadGouraud(const Command& cmd);
    uint32_t _gouraudAdjust(uint32_t color, int32_t tableValue);
    static int32_t _gouraudEntry(double v);
    static int32_t _gouraudStep(double from, double to, int32_t n, int32_t k);
    void _precomputeCommand(const Command& cmd);
    bool _getpixel(int32_t numLine, int32_t lineIndex);
    int32_t _lineColumn(int32_t i);
    int32_t _hssColumn(int32_t i);
    static int32_t _figureDot(int32_t k, int32_t n, int32_t m);
    uint32_t _readPattern16(uint32_t base, uint32_t offset);
    bool _userClipped(int32_t x, int32_t y);
    bool _sysClipped(int32_t x, int32_t y);
    bool _estaClipped(const Command& cmd, int32_t x, int32_t y);
    bool _checkDil(int32_t y);
    void _putpixel(const Command& cmd, int32_t x, int32_t y);

    // Rasterization Helpers
    uint16_t _gouraudPixel(uint16_t pix);
    void _putpixel8(const Command& cmd, uint32_t idx);
    // cb(x, y, i) != 0 stops the walk; an empty cb is the JS null. Returns the steps (0x7FFFFFFF for a giant shape)
    int32_t _iterateLine(int32_t x1, int32_t y1, int32_t x2, int32_t y2, bool greedy, const std::function<int32_t(int32_t, int32_t, int32_t)>& cb);
    double _interp(double start, double end, double steps);
    void _drawLine(const Command& cmd, int32_t x1, int32_t y1, int32_t x2, int32_t y2, bool greedy, int32_t numLine, double stepTex);
    bool _pixelDraw(int32_t x, int32_t y, int32_t i);
    void _lineGouraud(const Command& cmd, int32_t x1, int32_t y1, int32_t x2, int32_t y2, const ColorRGB& table1, const ColorRGB& table2);
    bool _preClipped(int32_t tlx, int32_t tly, int32_t blx, int32_t bly, int32_t trx, int32_t try_, int32_t brx, int32_t bry);
    void _drawQuad(const Command& cmd, int32_t tlx, int32_t tly, int32_t blx, int32_t bly, int32_t trx, int32_t try_, int32_t brx, int32_t bry);
    // A quad's line's time from what its walk met (#428), in VDP1_COST_UNIT.
    int64_t _lineCost(const Command& cmd, bool textured) const;
    bool _partTimed(const Command& cmd) const;
    void _advanceDraw(int64_t cost);

    // VDP2 Interaction
    // regs2: the VDP2 registers, nullptr where the JS has none (the test bus)
    std::array<uint8_t, 8>& _readPrioritiesSprite(const std::vector<uint8_t>* regs2);
    bool _ccApplies(uint32_t spcccs, uint32_t spccn, uint32_t prio, uint16_t pix);
    std::array<uint8_t, 8>& _readRatiosSprite(const std::vector<uint8_t>* regs2);
    void _infoPixelSprite(uint32_t type, uint16_t pix, SpriteInfo& res);
};

} // namespace saturn