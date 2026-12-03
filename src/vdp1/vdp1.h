/**
 *    Name:         vdp1.h
 *    Description:  The Saturn's VDP1: sprite and polygon processor. A line-for-line port of htmlsaturn's vdp1.js.
 *    Version:      0.1.8
 *    Created:      16-11-2026
 *    Modified:     03-12-2026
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

// The registers the drawing writes (ST-013-R3 Table 4.1, p. 34): the transfer end status, the last and the current
// operation command addresses.
constexpr uint32_t VDP1_EDSR = 0x10;
constexpr uint32_t VDP1_LOPR = 0x12;
constexpr uint32_t VDP1_COPR = 0x14;
constexpr uint16_t VDP1_EDSR_CEF = 0x2;   // bit 1: the current frame's end bit fetch status (4.6, p. 53)

// THE TIME A DRAWING TAKES (#387). ST-013-R3 1.1, p. 1 has the VDP1 taking its draw commands out of VRAM, and
// painting the parts into the frame buffer one pixel per step, on the VDP clock, which is the system's own
// (Table 4.2, p. 37: 26.8426 or 28.6364 MHz in NTSC, as CKCHG320/352 set the SH-2's): one VDP1 clock per cycle
//? One clock a dot is the manual's "1 pixel at a time" taken as the best case: what a textured dot's character read,
//? a Gouraud dot or a half-transparent dot's read of the frame buffer add is not in the manual and not measured on
//? the console (#387 names the disc that can: perf_meter_times_console). The dots are the ones the rasterizer walks
//? (Vdp1::_putpixel), clipped ones and the overdraw of a quad's lines among them.
constexpr int64_t VDP1_DOT_CYCLES = 1;
//? A command table is 1EH (30) bytes on a 20H boundary (p. 25): its fetch is taken as its 15 words over VRAM's 16-bit
//? port, one a clock.
//? The manual gives no time for it, the console hasn't measured one, and it is charged to every table fetched:
//? drawn, skipped, a system command and the draw end command alike.
constexpr int64_t VDP1_FETCH_CYCLES = 15;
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

    // {r, g, b} as JS numbers: the gouraud walk adds fractional steps to it (_colLeft)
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

    // Interpolated gouraud color of the current scanline's left column
    ColorRGB _colLeft;

    // State of the rasterization hot path
    Command* _drawCmd; //? Pointer to command in VRAM or local copy? JS uses object reference
    int32_t _drawNumLine;
    double _drawStepTex;
    double _drawStepR;
    double _drawStepG;
    double _drawStepB;
    double _drawPreviousStep;
    uint32_t _drawEnds;
    // A line drawn with horizontal inversion has its end codes found before it is drawn, in the character's order
    // (_drawLine, #283): _drawEndsScanned says so, and the dots up to _drawCutTo (-1 none) lie past the second one
    bool _drawEndsScanned;
    int32_t _drawCutTo;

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
    void _erase();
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
    void _drawLine(const Command& cmd, int32_t x1, int32_t y1, int32_t x2, int32_t y2, bool greedy, int32_t numLine, double stepTex, double stepR, double stepG, double stepB);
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