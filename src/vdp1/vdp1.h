/**
 *    Name:         vdp1.h
 *    Description:  The Saturn's VDP1: sprite and polygon processor. A line-for-line port of htmlsaturn's vdp1.js.
 *    Version:      0.1.10
 *    Created:      16-11-2026
 *    Modified:     04-12-2026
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

// THE TIME A DRAWING TAKES (#387, #428). ST-013-R3 1.1 (p. 1) has the VDP1 run its draw commands from VRAM,
// putting parts in its frame buffer 1 pixel at a time, on the VDP clock, the system's (Table 4.2, p. 37): one scheduler
// cycle is one VDP1 clock. The manual gives no figure for a dot or a table, so the native charges none until the
// console gives them (#428's disc, sdk/tests/vdp1_timing): a list is drawn whole at its start, its draw end comes on
// the start's cycle, and no frame change can find it unfinished. A figure made up here decided which of a game's or a
// test's parts were drawn (15 a table and 1 a dot cut mic3d's 704-dot modes at the change, 03-12-2026); a list drawn
// at its start loses none of them. docs/decisions.md has what that breaks of the manual: transfer-over, a list too
// long for its field, never happens here.
//? Both 0 until #428's console run: then the figures go here, the walk on the clock (Vdp1::walkTo) already spreads
//? the tables over them.
constexpr int64_t VDP1_DOT_CYCLES = 0;
constexpr int64_t VDP1_FETCH_CYCLES = 0;
// The tables VDP1 VRAM holds: they are fetched every 20H bytes and VRAM ends at 7FFFFH (ST-013-R3 5.4). A drawing that
// has fetched more tables than that without its draw end command has gone round a loop (a table that links back): the
// console goes on walking it until the frame change, CEF at 0 (4.6, p. 53). With no time a table, the walk on the clock
// would never reach that change, so the native stops it here and leaves it unfinished until the change or a new start.
//? The tables a loop's parts are drawn again are VDP1_VRAM_TABLES, not the console's count: with half-transparency or
//? a shadow the picture may differ (the console's count is #428's figure times the field's time).
constexpr uint32_t VDP1_VRAM_TABLES = 0x80000 / 0x20;
// The line of the field, counted from V-Blank-IN's, at whose H-Blank-IN the VDP1 changes its frame buffers: after
// the completion of one line's display that comes after the V-blank IN interrupt (ST-013-R3, System Register Settings
// Switch Timing, p. 35). Vdp1::plot has why it is taken for the change.
constexpr int32_t VDP1_CHANGE_LINE = 1;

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
    // EV_VDP1_END: the next table's fetch is due, or the draw end command's has ended: CEF, COPR and the interrupt.
    void drawEndEvent();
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
    // fbBeforeOffset: the VDP2's image before its color offset (Vdp2::fbBeforeOffset), the second image of a sprite's blend (#157)
    // spriteShown: where the sprite layer's window lets it show (Vdp2::spriteShown, #159)
    // ratioVdp2: the color calculation ratio of the VDP2's top image at each pixel (Vdp2::_alpha), the second image's under CCRTMD (#168)
    // lineColorSprite: the line color SPLCEN inserts under the sprite layer, per line (Vdp2::spriteLineColor, #168)
    std::vector<uint8_t>& compose(const std::vector<uint8_t>* prioVdp2, const std::vector<uint8_t>* fbVdp2, const std::vector<uint8_t>* shadowOk, const std::vector<uint8_t>* fbBeforeOffset = nullptr, const std::vector<uint8_t>* spriteShown = nullptr, const std::vector<uint8_t>* ratioVdp2 = nullptr, const std::vector<uint8_t>* lineColorSprite = nullptr, const GeoBank* geoBank = nullptr);
    std::vector<uint8_t>& render();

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

    // VDP2 Interaction
    // regs2: the VDP2 registers, nullptr where the JS has none (the test bus)
    // the JS returns null (CLOFEN off, no VDP2) or [r, g, b]: ok = false is the null
    struct ColorOffset { bool ok; std::array<int32_t, 3> c; };
    ColorOffset _readColorOffsetSprite(const std::vector<uint8_t>* regs2);
    std::array<uint8_t, 8>& _readPrioritiesSprite(const std::vector<uint8_t>* regs2);
    bool _ccApplies(uint32_t spcccs, uint32_t spccn, uint32_t prio, uint16_t pix);
    void _mixWithVdp2(std::vector<uint8_t>& out, uint32_t o, int ccMode, const std::array<int, 3>& second, int alphaTop, int alphaSecond, int32_t r, int32_t g, int32_t b, const std::array<int32_t, 3>& offset);
    std::array<uint8_t, 8>& _readRatiosSprite(const std::vector<uint8_t>* regs2);
    std::vector<uint8_t>& _composeOutput(const std::vector<uint8_t>* prioVdp2 = nullptr, const std::vector<uint8_t>* fbVdp2 = nullptr, const std::vector<uint8_t>* shadowOk = nullptr, const std::vector<uint8_t>* fbBeforeOffset = nullptr, const std::vector<uint8_t>* spriteShown = nullptr, const std::vector<uint8_t>* ratioVdp2 = nullptr, const std::vector<uint8_t>* lineColorSprite = nullptr);
    void _infoPixelSprite(uint32_t type, uint16_t pix, SpriteInfo& res);
};

} // namespace saturn