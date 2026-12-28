/**
 *    Name:         vdp1.h
 *    Description:  The Saturn's VDP1: sprite and polygon processor. A line-for-line port of htmlsaturn's vdp1.js.
 *    Version:      0.1.22
 *    Created:      16-11-2026
 *    Modified:     28-12-2026 (0.1.22: #376, VDP1_SHRINK_ROWS_PART_COST), 27-12-2026 (0.1.21: _eraseShown, the erase registers of the last change), 26-12-2026 (0.1.20: #304, VDP1_CHANGE_CYCLES; 0.1.19: #318, in the rotation and HDTV modes every erase stops at the V blank's dots), 22-12-2026 (0.1.18: #329, _eraseVBlank, the V blank's erase on the display bank; 0.1.17: #315, the V blank's erase reaches the rows the console's does),
 *                  21-12-2026 (0.1.16: #262, dotRecord, what a walk drew table by table; #315: the V blank's erase stops where its dots run out; #161: the manual erase, of the display bank in the next field),
 *                  18-12-2026 (#207: the time of every part, from the second disc the console timed)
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
struct Vdp2SpriteDot;   // vdp2.h: a sprite dot as the VDP2 composes it (#117)
// A vertex coordinate ranges from -1024 to 1023 (ST-013-R3 6.7, p.105). All of a shape's vertices take the same
// local coordinates, so two vertices inside the range are at most this far apart on an axis, and so is every
// line drawn between a quad's edges (#30).
constexpr int32_t VDP1_VERTEX_MIN = -1024;
constexpr int32_t VDP1_VERTEX_MAX = 1023;
constexpr int32_t VDP1_LINE_SPAN_MAX = VDP1_VERTEX_MAX - VDP1_VERTEX_MIN;
constexpr int32_t VDP1_LINE_DOTS_MAX = VDP1_LINE_SPAN_MAX + 1;
// The bits of a vertex word the VDP1 takes: 13, bit 12 the sign. A console drew #151's disc (vdp1_vertex, photo of
// 04-12-2026): a corner moved by 0x2000 or 0x8000 drew the control square, one moved by 0x0400, 0x0800, -0x0800 or
// 0x1000 didn't, so bits 15-13 are dropped and bits 12-10 count, against p.105's 11 bits with 15-11 copies of 10.
constexpr int VDP1_VERTEX_BITS = 13;

// The registers the drawing writes (ST-013-R3 Table 4.1, p. 34): the transfer end status, the last and the current
// operation command addresses.
constexpr uint32_t VDP1_EDSR = 0x10;
constexpr uint32_t VDP1_LOPR = 0x12;
constexpr uint32_t VDP1_COPR = 0x14;
constexpr uint16_t VDP1_EDSR_CEF = 0x2;   // bit 1: the current frame's end bit fetch status (4.6, p. 53)

// THE TIME A DRAWING TAKES (#146, #157, #207). The VDP1 works through the draw commands held in VRAM and paints the
// parts in the frame buffer one pixel at a time (ST-013-R3 1.1, p. 1), on the VDP clock, the system's own (Table 4.2,
// p. 37): one scheduler cycle is one VDP1 clock. The manual gives no figure for a dot or a table; the console's, timed
// on a SAROO console from the PTMR write to CEF on the master's FRT: 41 lists of #157's disc (sdk/tests/vdp1_timing
// 0.1.0, 06-12-2026) and 72 of #207's (vdp1_timing_parts 0.1.0, 18-12-2026), the figures in
// sdk/tests/vdp1_timing.py's CONSOLE and PARTS_CONSOLE. The constants are the fit over both discs together that keeps
// the worst case's miss smallest; docs/decisions.md (#207) has the arithmetic. Five of the 113 are outside the
// console's grain (a pass of the poll loop, about 100 cycles, for the case and for SKIP_16), each a "//?" below. The
// case names are the discs'.
// They are in ten-thousandths of a cycle (VDP1_COST_UNIT): a table is 16.471 cycles, and SKIP_1024 would be off by 482
// cycles at whole ones. The walk keeps the fraction between tables (_drawFrac).
constexpr int64_t VDP1_COST_UNIT = 10000;
// Every table fetched, whatever it holds: SKIP_n and LOCAL_n end together at every n (16, 64, 256, 1024), so a skipped
// table ("reading of the table is terminated", 3.1) costs what a processed local coordinate does; the least squares
// line through their least figures is 16.471 a table (residuals 13, -10, -4 and 2 cycles), about one 16-bit word of
// the table's 16 a cycle (VRAM is accessed in short bursts, 2.2).
constexpr int64_t VDP1_TABLE_COST = 164715;
// A 20H-byte table read besides the command (3.3, Figure 3.2): the colour lookup table of colour mode 1, "read if
// specified" once a command (3.1 step 5). SPR64_M1 is 18 cycles a sprite over SPR64_M0 (92,272 - 91,984 over 16) and
// SCL_W16_M1 12.5 over SCL_W16, a table's fetch within the 6 cycles a command the cases' grain leaves.
constexpr int64_t VDP1_LOOKUP_TABLE_COST = VDP1_TABLE_COST;
// A part on top of its table and its lines: a polygon; a sprite, normal, scaled (two corners or a zoom point) and
// distorted alike (SPR64_M0, SCL_64, SCL_ZP32 and DST_64 end with each other); a line or a polyline, once for its four
// lines (LINE_H16, LINE_H64, LINE_H256 and PLINE_64).
constexpr int64_t VDP1_POLYGON_PART_COST = 560000;
constexpr int64_t VDP1_SPRITE_PART_COST = 645000;
constexpr int64_t VDP1_LINE_PART_COST = 419600;
// A line walked, of a quad (from its left edge's dot to its right's) or of a line command: VDP1_LINE_COST +
// VDP1_DOT_COST a dot walked. The dots walked count, not the dots written: POLY64_MESH (half of them written),
// SPR64_TRANS (none), POLY64_DI0 and POLY64_DI1 (double interlace writes every other line) end with POLY_64. A slanted
// quad's lines count the dots of the greedy walk (POLY_SHY, 96 a line; POLY_DIAM, 127; _drawLine).
//? POLY_SHX and DST_SHX, the square leaning to the side, are 13 and 15 cycles a part under the model (0.2 %), 216 and
//? 241 cycles of the cases: why is not known.
constexpr int64_t VDP1_LINE_COST = 112500;
constexpr int64_t VDP1_DOT_COST = 12072;
// A dot walked outside the clipping area, with pre-clipping off, by a line that then enters it: ENTER_PC1 and
// SCL_ENTER1, 400 of their 472 dots a line. A line that never enters costs VDP1_DOT_COST a dot (BELOW_PC1).
//? The 400 dots are 1.7 cycles a line under VDP1_DOT_COST's: one length only, so a dot's or a line's isn't separated.
constexpr int64_t VDP1_DOT_OUTSIDE_COST = 12030;
// A dot in an 8-bit frame buffer (TVMR bit 0), normal (POLY64_8B, POLY128_8B, SPR64_8B, DST_64_8B) or of rotation
// (POLY64_R8); a 16-bit one of rotation costs the normal one's (POLY64_R16).
constexpr int64_t VDP1_DOT_8BPP_COST = 11120;
// A dot whose frame buffer dot is read before it is written: shadow and half-transparency (6.4, p. 94: POLY64_SHAD,
// POLY64_HTRN, SPR64_SHAD) and MSB on, which keeps the dot's other bits (p. 97: POLY64_MON, SPR64_MON). Half-luminance
// reads nothing and costs nothing (POLY64_HLUM = POLY_64).
//? 16-bit frame buffers only: in an 8-bit one, where the manual allows none of these, the 8-bit dot is charged.
constexpr int64_t VDP1_READ_DOT_COST = 83127;
// A quad's lines shorter than VDP1_SHORT_DOTS take longer than that: by these at 8 dots (POLY_8, SPR8_M5) and 16
// (POLY_16, SPR16_M0, SCL_S16, DST_16), and by nothing at 32 (POLY_32, SPR32_M0, SCL_W32_HS).
//? The three lengths are the console's; between them it is a straight line and under 8 dots the 8 dots' figure, which
//? nothing measured says. Two straight times a line takes the longer of, the model #157 had, leave the sprite's 8, 16
//? and 32 dots off by more than the grain. Why short lines cost more is not known, nor what a line command's under 16
//? dots takes (LINE_H16 has nothing more).
constexpr int32_t VDP1_SHORT_DOTS_8 = 8;
constexpr int32_t VDP1_SHORT_DOTS_16 = 16;
constexpr int32_t VDP1_SHORT_DOTS = 32;
constexpr int64_t VDP1_POLYGON_SHORT_8_COST = 80600;
constexpr int64_t VDP1_POLYGON_SHORT_16_COST = 49100;
constexpr int64_t VDP1_SPRITE_SHORT_8_COST = 124000;
constexpr int64_t VDP1_SPRITE_SHORT_16_COST = 97000;
// A CHARACTER DRAWN NARROWER THAN IT IS costs more than drawn whole: SCL_W32 (64 dots drawn 32 wide) takes 152,336
// cycles, SPR64_M0 91,968. On top of the line's time, VDP1_SHRINK_SKIP_COST for each of the character's dots passed
// over up to the last one drawn (Figure 6.5's rule, _figureDot; the dots past it aren't read: counting them too leaves
// SCL_W16 and SCL_W8 430 cycles off) and VDP1_SHRINK_STEP_COST for each drawn dot that has any before it. A drawn line
// shorter than VDP1_SHRINK_SHORT_DOTS takes VDP1_SHRINK_SHORT_COST less for each dot it is short (SCL_W8, SCL_W8_HS).
// With high-speed shrink (6.2, p. 81) the line reads every other dot, so the character is half as wide: 64 drawn 32
// wide isn't shrunk at all (SCL_W32_HS, 52,552). Drawing it larger costs the dots drawn and nothing else
// (SCL_W128, SCL_H128, SCL_128, SCL_96_48: the last one was kept out of the fit and came within it).
//? Measured drawn at 1/2, 1/4 and 1/8 of the width only: between those and the whole width (64 drawn 60 wide) the
//? "drawn dots with a dot passed over before them" is the reading that joins the two ends, not a measurement, and so is
//? the straight line between the 8 and 16 dots' figures (#296).
//? SCL_W8_M5 and SCL_W8_M5HS (RGB characters drawn 8 wide) are 0.33 a line over the model, 346 and 349 cycles of the
//? cases (0.4 and 0.6 %): no other case tells colour modes apart.
constexpr int64_t VDP1_SHRINK_SKIP_COST = 10152;
constexpr int64_t VDP1_SHRINK_STEP_COST = 20345;
constexpr int64_t VDP1_SHRINK_SHORT_COST = 5209;
constexpr int32_t VDP1_SHRINK_SHORT_DOTS = 16;
// A sprite drawn with fewer lines than its character has takes this more, once a part (#376). A case's draw end lies
// between its longest run less a pass of the poll loop and its shortest, and in SCL_64, SCL_H32 and SCL_32 those two are
// 12, 4 and 4 cycles apart (in the first two they cross, by the runs' own jitter). So SCL_H32 takes 45,220 to 45,236
// cycles less than SCL_64 and SCL_32 15,032 to 15,048, where the lines and dots alone give 45,317 and 15,130: 81 to 98
// too many over 16 parts. SCL_ZP32 and SCL_96_48, whose figures are looser, allow it too; no sprite drawn at its
// character's height or taller asks for it.
//? Both tight cases leave out 32 of 64 rows, so a part's cost isn't separated from a row's (0.17 each); SCL_96_48,
//? 16 rows left out, allows either. No distorted sprite drawn shorter was measured: it is taken as a scaled one.
constexpr int64_t VDP1_SHRINK_ROWS_PART_COST = 53500;
// Gouraud shading: the part's (its 8-byte table, 3.1 step 5, and what it sets up) and each line's, from a polygon of 64
// lines (POLY64_GOUR, 306 cycles over POLY_64) and a line command (LINE_GOUR, 23.4 over LINE_H64).
//? A line's or a dot's (0.07) is not separated, both cases' lines having 64 dots; a line's is taken, as the shading's
//? steps are set for each line (5.3, p. 64: the four points' values interpolated along the edges, then along the line).
constexpr int64_t VDP1_GOURAUD_PART_COST = 189000;
constexpr int64_t VDP1_GOURAUD_LINE_COST = 45350;
// Clipping (CMDPMOD Pclp, bit 11, p. 79, Figure 6.6 p. 83: with pre-clipping, the calculation that tells whether
// clipping is needed runs). The area is the system's, and the user's window too when the part draws inside it (6.2,
// p. 84). With pre-clipping on, a quad's line wholly outside costs VDP1_LINE_OUTSIDE_COST (RIGHT_PC0, BELOW_PC0, UC_FAR)
// and a line command's VDP1_LINE_PART_OUTSIDE_COST (LINE_OUT), and the dots before the area aren't walked: the line
// costs its dots inside and VDP1_LINE_ENTER_COST (ENTER_PC0, SCL_ENTER0). A line that leaves the area isn't walked
// further, pre-clipping on or off, and costs VDP1_LINE_EXIT_COST (STRAD_PC0, STRAD_PC1, SCL_STRAD, SPR_STRAD); one a
// second end code stops costs the dots up to that code, it included, and VDP1_LINE_END_CODE_COST (SPR64_END, 16 dots of
// 64). At the user window's edges both are VDP1_LINE_USER_EDGE_COST (UC_LEFT,
// UC_RIGHT, UC_LEFT_PC1). Drawing outside the window walks the whole line (UC_LEFT_OUT = UC_ALL = POLY_64 and the
// window's table).
//? RIGHT_PC1 (wholly right, pre-clipping off) is 3.2 a line under the model, about 3,300 cycles of the case: why a line
//? right of the area costs less than one below it is not known, and one case is no rule: not fitted.
//? Not measured: a part with the window on whose line meets the system area's edge instead (the window's figure is
//? taken), and whether a part wholly outside is rejected at once or line by line (the time is a line's).
constexpr int64_t VDP1_LINE_OUTSIDE_COST = 200390;
constexpr int64_t VDP1_LINE_PART_OUTSIDE_COST = 53050;
constexpr int64_t VDP1_LINE_ENTER_COST = 57000;
constexpr int64_t VDP1_LINE_EXIT_COST = 40500;
constexpr int64_t VDP1_LINE_END_CODE_COST = 35000;
constexpr int64_t VDP1_LINE_USER_EDGE_COST = 60800;
// The tables VDP1 VRAM holds: they are fetched every 20H bytes and VRAM ends at 7FFFFH (ST-013-R3 5.4). A drawing that
// has fetched more tables than that without its draw end command has gone round a loop (a table that links back): the
// console goes on walking it until the frame change, CEF at 0 (4.6, p. 53). The native stops it here and leaves it
// unfinished until the change or a new start, so a loop of skipped tables isn't walked 27,000 times a field.
//? The tables a loop's parts are drawn again are VDP1_VRAM_TABLES, not the console's count: with half-transparency or
//? a shadow the picture may differ (the console's count is the field's time over the loop's).
constexpr uint32_t VDP1_VRAM_TABLES = 0x80000 / 0x20;

class StateIo;   // machine/state_io.h: the save state's walk (#91)

class SystemBus;

class Vdp1 {
public:
	// The save state's walk (#91): every member that changes while the machine runs, saved and loaded in one order.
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

    // #262: what a walk of the list drew, table by table, for the debugging core's video viewers (debug/video.cpp),
    // which redraw the list with it set and the machine put back after. Each table the walk fetches, in the walk's
    // order (CALL and RETURN followed, SKIP tables too, the draw end left out): its address, the end of its dots in
    // `dots` and its time past the fetch (_drawCost). `dots`: the frame buffer dots written (_fbWrite of the draw bank,
    // _putpixel8), as indices of the bank's dots, in the order written. A dot the table read and left as it was (a
    // shadow on a dot without its MSB) is not written. Null in a run: then nothing is kept and nothing changes.
    struct DotRecord {
        std::vector<uint32_t> tables;
        std::vector<size_t> ends;
        std::vector<int64_t> costs;
        std::vector<uint32_t> dots;
    };
    DotRecord* dotRecord = nullptr;
    // What a viewer's redraw leaves out (#92, docs/debug-contract.md section 8; debug::withVdp1Off sets it around its
    // own walk and nothing else does): texture and fill, so that sprites and polygons are their four edges in white;
    // Gouraud (CMDPMOD bit 2); the mesh (bit 8); and half transparency (colour calculation 3 and 7). 0 in a run.
    static constexpr unsigned VIEW_NO_TEXTURE = 1, VIEW_NO_GOURAUD = 2, VIEW_NO_MESH = 4, VIEW_NO_HALF = 8;
    unsigned viewOff = 0;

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
    // becomes, since a lookup table's word 0000H is written as it is (ST-013-R3 Figure 6.18, p.101; #96)
    bool _pixOpaque;
    uint32_t _charWidth;
    uint32_t _charHeight;

    // The Gouraud table entry of the dot being drawn, per channel (_pixelDraw, #108)
    ColorRGB _colLeft;

    // State of the rasterization hot path
    Command* _drawCmd; //? Pointer to command in VRAM or local copy? JS uses object reference
    int32_t _drawNumLine;
    double _drawStepTex;
    // The Gouraud walk of the line being drawn (#108): its first and last dots' entries over its dots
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
    // High-speed shrink (CMDPMOD bit 12) on a scaled or distorted sprite, and FBCR's EOS (#28)
    bool _gpHss;
    uint32_t _gpEos;
    // Pixels in the line being drawn, as _drawQuad measures it (0 for _lineGouraud's lines): the character's
    // dots are picked by it (#47), and high-speed shrink compares it with the character's width to know
    // whether the line is reduced (#28)
    int32_t _drawTexLength;

    // Gouraud table of the current command (4 vertices xBGR555)
    std::array<ColorRGB, 4> _grd;

    // Reusable buffers for the quad edges: an edge of VDP1_LINE_SPAN_MAX has one dot more than it (#30)
    std::array<int32_t, VDP1_LINE_DOTS_MAX> _xLeft;
    std::array<int32_t, VDP1_LINE_DOTS_MAX> _yLeft;
    std::array<int32_t, VDP1_LINE_DOTS_MAX> _xRight;
    std::array<int32_t, VDP1_LINE_DOTS_MAX> _yRight;

    // Reusable object for sprite info
    SpriteInfo _spi;
    std::array<uint8_t, 8> _pris;
    std::array<uint8_t, 8> _ccrs;

    // FBCR's EOS, DIE and DIL as the last frame buffer switch left them (_swapBanks): the drawing takes them
    // from here, not from the register (ST-013-R3 p.35, #48)
    uint16_t _fbcrSwitch;
    // #68: the latch the display bank was drawn with (the one before the last switch), so a double-density
    // capture can tell which field each bank holds
    uint16_t _fbcrDisplay;
    // #68: the headless's capture in double-density interlace sets it while it composes: each VDP2 field takes the
    // bank drawn for it (the display bank or the drawing one), as the TV weaves two frames
    bool weaveFields;

    // Latched LOPR
    uint32_t _loprPending;

    // Diagnostics
    bool lastPlot;
    // An erase was made since the last V-Blank-OUT, its own blank's among them (_eraseVBlank); in a rig, this frame's.
    bool lastErase;
    // The bank displayed since the last change is in a 1-cycle field: it is erased when it is handed back (#153).
    bool _eraseDisplayed;
    // EWDR, EWLR and EWRR as they were at the last change: what the 1-cycle erase of the bank it displayed goes by.
    struct EraseRegs
    {
        uint16_t ewdr, ewlr, ewrr;
    };
    EraseRegs _eraseShown;
    // The change latchChange took, which plot makes (#212).
    bool _changeDue;
    // FBCR as V-Blank-OUT took it: the change puts its EOS, DIE and DIL in force.
    uint16_t _changeFbcr;
    // The manual erase (FCM 1, FCT 0) V-Blank-OUT took (latchChange), for the field this change begins (#161).
    bool _eraseDue;
    // The field now displayed erases its display bank: done when it ends, at the next change (plot).
    bool _eraseField;
    bool lastSwap;
    uint32_t commandsDrawn;

    // The drawing over the system clock (#146), with the scheduler (machine.cpp); a rig without one draws in plot().
    // drawStarted, drawEnded: the last drawing's start and its draw end, in system cycles; drawEnded is -1 while it
    // runs and when it was cut. _drawAt: the cycle the next table's fetch starts. _drawEndAt: the draw end's cycle,
    // EV_VDP1_END's, -1 when none is due. _drawUntil: the next frame change, where the walk stops.
    int64_t drawStarted;
    int64_t drawEnded;
    int64_t _drawAt;
    int64_t _drawEndAt;
    int64_t _drawUntil;
    uint16_t _drawEndCopr;
    // The PTMR write with PTM 01B starts a drawing at `now` (bus, #146).
    void trigger(int64_t now);
    // ENDR written at `now` (bus, #158): the drawing in progress ends, without its draw end.
    void forceEnd(int64_t now);
    // EV_VDP1_END: the next table's fetch is due, or the draw end command's has ended: CEF, COPR and the interrupt.
    void drawEndEvent();
    // A drawing is in progress that walkTo may take further (the debugging core asks before it reads COPR, #166).
    bool walkPending() const { return this->_activeDraw && this->_drawEndAt < 0; }
    // The drawing catches up with `now`: every table whose fetch starts by then is read and drawn, COPR at the last.
    void walkTo(int64_t now);
    void _beginDrawing(int64_t now);
    void _cutDrawing(int64_t now, bool atChange = false);
    void _plotWhole();

    // State of the drawing IN PROGRESS
    bool _activeDraw;
    uint32_t _drawAddr;
    uint32_t _drawGuard;
    int32_t _drawReturn;
    uint32_t pxFrame;
    uint32_t _pxSegment;
    // The time of the table being drawn past its fetch, in VDP1_COST_UNIT (#157): its part and its lines. Scratch of
    // one table (the walk reads and draws a table at once).
    int64_t _drawCost;
    // The fraction of a cycle the tables so far left over, in VDP1_COST_UNIT: _drawAt is the whole cycles.
    int64_t _drawFrac;
    // The line being drawn against the clipping area, the system's and the user's window (#157, #207): the dots walked
    // before it entered the area, the dots walked inside it, and where the walk is (LINE_BEFORE, LINE_INSIDE, LINE_LEFT).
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
    uint16_t _fbRead(const std::vector<uint8_t>& buf, uint32_t idx);   // the bank is the caller's, as in vdp1.js (#35)
    void _fbWrite(std::vector<uint8_t>& buf, uint32_t idx, uint16_t v);

    // Color Helpers
    ColorRGB _cramColor(uint32_t idx);
    bool _cramMsb(uint32_t idx);
    ColorRGB colorCram(uint32_t idx);
    ColorRGB colorOf(uint16_t w);
    uint16_t _color555(uint32_t r, uint32_t g, uint32_t b);
    uint16_t _mix555(uint16_t d, uint16_t s);

    // Command Reading
    Command _readCommand(uint32_t addr);
    void _localCoordinate(const Command& cmd);

    // Main Cycle
    void plot();
    // What FBCR asks for is taken, right before the change (#212, #304).
    void latchChange();
    // The system cycle of this field's frame buffer change (#212), and how far it is into the display's line 0: what
    // makes sdk/tests/vdp1_change_irq's page the console's (#304; latchChange has the figures).
    //? Measured with lines of 320 dots; that a line of 352 has it at the same cycle isn't.
    static constexpr int64_t VDP1_CHANGE_CYCLES = 180;
    int64_t changeCycle();
    // The bank geometry the worker sends along (the JS object {width, height, bpp, interlaced})
    struct GeoBank {
        uint32_t width;
        uint32_t height;
        uint32_t bpp;
        uint32_t interlaced;
    };
    // The VDP2 buffers are per pixel and may be absent (null in the JS): pointers, nullptr = absent
    // The sprite window's source for the VDP2: the MSB of the display bank's word under each screen pixel (#27).
    void publishSpriteWindow();
    // The composing thread's copies (#162, vdp2_worker): what composing a frame writes, what the core writes that
    // composing reads, and the part of composing that changes what the machine can read afterwards.
    void copyOutput(const Vdp1& from);
    void copyComposeInput(const Vdp1& from);
    void configureOutput();
    // #117: the sprite layer's dot under each screen pixel, decoded from the display bank by SPCTL, PRISA-PRISD,
    // CCRSA-CCRSD and SDCTL, for the VDP2 to compose among its images (Vdp2::spriteDots, before Vdp2::render)
    // The lines [first, end): a frame composed by parts (#339) has the other lines' dots left as they are.
    void publishSpriteLayer(std::vector<Vdp2SpriteDot>& dots, int first = 0, int end = 1 << 30);
    // #322, for the debugger's colour RAM map: sets used[i] for each colour RAM entry i the display bank's palette
    // dots under the screen read, decoded as publishSpriteLayer decodes them. used.size() is a power of two.
    void spriteColorEntries(std::vector<bool>& used);

    // Configuration
    void _configureGeometry();
    uint32_t _readModeCram();
    void _configureResolutionTv();
    bool _mustPlot();

    // Framebuffer Ops
    // displayed: the bank a 1-cycle field displayed, erased whatever FBCR now says (#153).
    void _erase(bool displayed = false);
    // The manual erase of the field that ends here, on the display bank (#161).
    void _eraseDisplay();
    // EWDR into the erase area (EWLR, EWRR) of one bank.
    // dots: how many the erase has time for (_eraseVBlankDots, #315), 0 for the whole area.
    void _eraseFill(std::vector<uint8_t>& fb, uint32_t dots, const EraseRegs& regs);
    EraseRegs _eraseRegsNow();
    uint32_t _eraseVBlankDots();
    // The same for the 1-cycle and manual erases: the whole area unless TVMR's mode has none in the display (#318).
    uint32_t _eraseDisplayDots();
    // VBE's erase: a rig's, asked for at its frame's end, and the system clock's, made at V-Blank-OUT on the display bank
    // (#329).
    void _buildEraseVBlank();
    void _eraseVBlank();
    bool _swapBanks();
    void _changeBanks(uint16_t fbcr);
    void _refreshState();

    // Drawing
    // `until`: the cycle the walk stops at, a table whose fetch would start there or later waiting for the next walk
    // (#146); INT64_MAX walks to the end and ends there, as a rig without the system clock does.
    bool _drawCommands(double budget = std::numeric_limits<double>::infinity(), int64_t until = INT64_MAX);
    uint32_t _commandCost(uint32_t type, const Command& cmd);
    // #262: dotRecord's entry of the table at `addr`, which the walk has just drawn.
    void _recordTable(uint32_t addr);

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
    // A line's time from what its walk met (#157, #207), in VDP1_COST_UNIT.
    int64_t _lineCost(const Command& cmd) const;
    int64_t _shrinkCost(int32_t first, int32_t dots) const;
    int64_t _partCost(const Command& cmd) const;
    void _advanceDraw(int64_t cost);

    // VDP2 Interaction
    // regs2: the VDP2 registers, nullptr where the JS has none (the test bus)
    std::array<uint8_t, 8>& _readPrioritiesSprite(const std::vector<uint8_t>* regs2);
    bool _ccApplies(uint32_t spcccs, uint32_t spccn, uint32_t prio, bool colorMsb);
    std::array<uint8_t, 8>& _readRatiosSprite(const std::vector<uint8_t>* regs2);
    void _infoPixelSprite(uint32_t type, uint16_t pix, SpriteInfo& res);
};

} // namespace saturn