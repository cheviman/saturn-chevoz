/**
 *    Name:         vdp2.h
 *    Description:  Sega Saturn VDP2 background/layer processor and final video composition; a line-for-line port of htmlsaturn's vdp2.js.
 *    Version:      0.1.14
 *    Created:      16-11-2026
 *    Modified:     31-12-2026 (0.1.14: #383, render()'s decoding in functions of its own), 26-12-2026 (0.1.13: #344, CRKTE), 21-12-2026 (0.1.12: #262, patternName out of _pixelOfName, and the back and line screens' table
 *                  addresses, for the video viewers), 04-12-2026 (#117: the sprite layer as one of the images)
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>
#include <array>
#include <vector>
#include <string>
#include <functional>
#include <memory>
#include <set>

namespace saturn {

class StateIo;   // machine/state_io.h: the save state's walk (#91)

class Sh2;
class SystemBus;
class Scheduler;
class ScuDspEngine;
class Vdp1;
class Vdp2;
class ScspEngine;
class CdReader;
class Cartridge;
class M68k;
class M68kCore;

// File-level constants
extern const bool VDP2_LITTLE_ENDIAN;
extern const std::array<int, 8> VDP2_HRESO_WIDTH;
extern const std::array<int, 4> VDP2_VRESO_HEIGHT;
// The widest and tallest picture TVMD gives (ST-058-R2 p. 17): HRESO's 704, and 256 lines doubled by double-density
// interlace. A state's frame buffers are bounded by them (#131).
constexpr int VDP2_MAX_WIDTH = 704;
constexpr int VDP2_MAX_HEIGHT = 512;
// The registers composing reads are the bank's bytes from RAMCTL (0EH) to the end of the color offset registers
// (120H, ST-058-R2): what is under 0EH is TVMD, the picture's geometry, and the counters and status (#339)
constexpr size_t VDP2_LINE_REGS_FIRST = 0x0E;
constexpr size_t VDP2_LINE_REGS_END = 0x120;

// CCCTL (1800ECH, ST-058-R2 p.240): CCMD (bit 8) adds the top image and the second image, CCRTMD (bit 9) takes
// the ratio from the second image's screen (p.235). Vdp2::ccModeOf reads them for the layers and the sprite.
constexpr uint16_t VDP2_CCCTL_CCMD = 0x100;
constexpr uint16_t VDP2_CCCTL_CCRTMD = 0x200;
// The color calculation modes Vdp2::colorCalc takes: the top image's ratio, add, the second image's ratio
constexpr int VDP2_CC_RATIO_TOP = 0;
constexpr int VDP2_CC_ADD = 1;
constexpr int VDP2_CC_RATIO_SECOND = 2;
// A ratio as the compositors carry it (Vdp2::_alphaOfRatio, Vdp1::_readRatiosSprite, Vdp2::_alpha): the top
// image's share in 32nds. The Color Calculation Ratio Register's table (ST-058-R2 pp.243-244) gives ratio n as
// top : second = (31 - n) : (n + 1), from 00000 = 31:1 to 11111 = 1:31, so a ratio never leaves the top image
// whole and its share is 31 - n (1 to 31). VDP2_ALPHA_OPAQUE, 32 of 32, is the share of an image with no color
// calculation; the console agreed with the table, not with an opaque ratio 0, in #50's photos (04-12-2026).
//ok, 04-12-2026
constexpr int VDP2_CC_RATIO_MAX = 0x1F;
constexpr int VDP2_CC_RATIO_SHIFT = 5;
constexpr int VDP2_ALPHA_OPAQUE = 1 << VDP2_CC_RATIO_SHIFT;
// A channel's top value, where the addition saturates (sums above FFH clamp to FFH, p.235)
constexpr int VDP2_CC_CHANNEL_MAX = 0xFF;
// LNCLEN (1800E8H, p.231): SPLCEN, bit 5, inserts the line color screen under the sprite layer (#49)
constexpr uint16_t VDP2_LNCLEN_SPLCEN = 0x20;
// Vdp2::spriteLineColor, one entry per display line (#49): the line color's R, G and B, its ratio as the top
// image's share of _alphaOfRatio, and 1 where SPLCEN inserts it under the sprite layer (0: the second image is the VDP2's)
constexpr size_t VDP2_SPRITE_LNC_BYTES = 5;
constexpr size_t VDP2_SPRITE_LNC_RATIO = 3;
constexpr size_t VDP2_SPRITE_LNC_ON = 4;
// SDCTL (1800E2H, p.259): TPSDSL, bit 8, enables the transparent shadow sprite, whose word is the MSB at 1 and the other
// 15 bits 0 (Figure 14.5, p.259); Vdp1::_composeOutput reads them for the MSB shadow (#115)
constexpr uint32_t VDP2_REG_SDCTL = 0xE2;
constexpr uint16_t VDP2_SDCTL_TPSDSL = 0x100;
constexpr uint16_t VDP2_SPRITE_TRANSPARENT_SHADOW = 0x8000;

// RAMCTL (18000EH, p.45): CRKTE, bit 15, the rotation's coefficient table is in color RAM; CRMD, bits 13-12, the color RAM mode; VRSIZE (180006H, p.296): VRAMSZ, bit 15, 8 Mbits of VRAM.
// configFromRegisters() and _fitLineTables (#51) read them for the back screen and line color screen tables.
constexpr uint32_t VDP2_REG_RAMCTL = 0x0E;
constexpr uint16_t VDP2_RAMCTL_CRKTE = 0x8000;
constexpr int VDP2_RAMCTL_CRMD_SHIFT = 12;
constexpr int VDP2_RAMCTL_CRMD_MASK = 0x3;
constexpr uint32_t VDP2_REG_VRSIZE = 0x06;
constexpr uint16_t VDP2_VRSIZE_VRAMSZ = 0x8000;

// --- The composition (#97) ---
// The images the composition keeps at each pixel, from the top down: the top image, the second, the third and the
// fourth, the most the extended color calculation adds (Figure 12.3, p.237). The back screen is always the lowest.
constexpr int VDP2_COMPOSE_DEPTH = 4;
// What an entry's `layer` holds when it is the back screen, or no image at all (below the back screen)
constexpr uint8_t VDP2_COMPOSE_BACK = 0xFF;
constexpr uint8_t VDP2_COMPOSE_EMPTY = 0xFE;
// ... or when it is the sprite layer (#117): its dots join the images as the scroll screens' do, its config is
// Vdp2::_spriteLayer and each dot brings its own priority number, ratio and color calculation (chapter 9, p.204)
constexpr uint8_t VDP2_COMPOSE_SPRITE = 0xFD;
// The sprite's place among equal priority numbers: in front of every scroll screen, RBG0 (LayerConfig::order 4)
// included (Table 11.1, p.224: sprite -> RBG0 -> NBG0 -> NBG1 -> NBG2 -> NBG3)
constexpr int VDP2_ORDER_SPRITE = 5;
// An entry's rank: its priority number times VDP2_COMPOSE_RANK_STEP plus its screen's place in Table 11.1 (p.224,
// LayerConfig::order) plus 1, so the back screen and an empty slot, rank 0, are under every screen.
constexpr int VDP2_COMPOSE_RANK_STEP = 8;
// An entry's flags: the screen does its color calculation here if it is the top image (its CCCTL bit, the color
// calculation window and the special color calculation, p.245); the color calculation window alone lets it (the
// ratio the sprite takes from it, as before #97); the pixel carries its own line color (RBG's coefficient, #26)
constexpr uint8_t VDP2_COMPOSE_CC = 0x1;
constexpr uint8_t VDP2_COMPOSE_WINCC = 0x2;
constexpr uint8_t VDP2_COMPOSE_LNC_PIXEL = 0x4;
// #117: the image's color format is RGB (Table 12.2, p.238, reads the third and fourth images' formats); its
// screen's color calculation enable as Table 12.2 reads it for the second and third images (a scroll screen's
// CCCTL bit; a sprite dot's SPCCEN with its SPCCCS condition met, p.205); a sprite dot of a sprite shadow, which
// "always uses the shadow function for itself" (p.259)
constexpr uint8_t VDP2_COMPOSE_RGB = 0x8;
constexpr uint8_t VDP2_COMPOSE_CC_BIT = 0x10;
constexpr uint8_t VDP2_COMPOSE_SELF_SHADOW = 0x20;
// CCCTL (p.240): SPCCEN, bit 6, the sprite's color calculation enable; CLOFEN and CLOFSL (pp.251-252) have the
// sprite's bit at the same place (SPCOEN, SPCOSL)
constexpr int VDP2_SPRITE_LAYER_BIT = 0x40;
// CCCTL (p.240): LCCCEN, bit 5, the line color screen's color calculation enable (it decides whether the line color
// screen and the third image are mixed in the extended color calculation, Figure 12.3, p.237); EXCCEN, bit 10, the
// extended color calculation (p.241); BOKEN, bit 15, the gradation calculation, which makes EXCCEN ignored (p.241)
constexpr uint32_t VDP2_REG_CCCTL = 0xEC;
constexpr uint16_t VDP2_CCCTL_LCCCEN = 0x20;
constexpr uint16_t VDP2_CCCTL_EXCCEN = 0x400;
constexpr uint16_t VDP2_CCCTL_BOKEN = 0x8000;
// CCCTL BOKN, bits 14-12 (p.240): the screen the gradation calculation shades, 000 the sprite, 001 RBG0, 010 NBG0 or
// RBG1, 100 NBG1 or EXBG, 101 NBG2, 110 NBG3, 011 and 111 invalid; VDP2_BOKN_LAYER_BIT gives each value the screen's
// bit in CCCTL's order (_configCommon's 'bit'), 0 for the sprite and the invalid values (#116)
constexpr int VDP2_CCCTL_BOKN_SHIFT = 12;
constexpr int VDP2_CCCTL_BOKN_MASK = 0x7;
constexpr std::array<int, 8> VDP2_BOKN_LAYER_BIT = { 0, 0x10, 0x01, 0, 0x02, 0x04, 0x08, 0 };
// The gradation calculation's weights in quarters (12.2, p.238): "(2 dots left display coordinates color data) :
// (1 dot left display coordinates color data) : (display coordinates color data) = 1:1:2"
constexpr int VDP2_GRADATION_LEFT2 = 1;
constexpr int VDP2_GRADATION_LEFT1 = 1;
constexpr int VDP2_GRADATION_SELF = 2;
// TVMD (p.16): HRESO, bits 2-0. The extended color calculation works only in the normal modes, 320 and 352 dots
// (HRESO 0 and 1): not in hi-res nor exclusive monitor (p.241, and the note under Table 12.2, p.238)
constexpr uint16_t VDP2_TVMD_HRESO_MASK = 0x7;
constexpr uint16_t VDP2_TVMD_HRESO_NORMAL_LAST = 1;
// The extended color calculation's weights are quarters: "a value that is 1/4 times the individual RGB data"
// (the note under Table 12.2, p.238), so each image's channel is shifted right by 2 and multiplied by its weight
constexpr int VDP2_EXTENDED_QUARTER_SHIFT = 2;
// SFSEL (180024H, p.221): one bit a screen in CCCTL's order, 0 special function code A, 1 code B. SFCODE (180026H,
// p.222): code A in bits 7-0, B in bits 15-8; bit k is on for the dots whose color code's low 4 bits are 2k or 2k+1
constexpr uint32_t VDP2_REG_SFSEL = 0x24;
constexpr uint32_t VDP2_REG_SFCODE = 0x26;
constexpr int VDP2_SFCODE_B_SHIFT = 8;
constexpr int VDP2_SFCODE_MASK = 0xFF;
constexpr int VDP2_SFCODE_DOT_MASK = 0xF;
// SFPRMD (1800EAH, p.229) and SFCCMD (1800EEH, p.247): two bits a screen, NBG0 in bits 1-0 to NBG3 in 7-6, RBG0 in 9-8
constexpr uint32_t VDP2_REG_SFPRMD = 0xEA;
constexpr uint32_t VDP2_REG_SFCCMD = 0xEE;
constexpr int VDP2_SPECIAL_MODE_BITS = 2;
constexpr int VDP2_SPECIAL_MODE_MASK = 0x3;
constexpr int VDP2_SPECIAL_RBG0_SHIFT = 8;
// The special priority modes (p.229): the priority number's LSB per screen, per character, per dot
constexpr int VDP2_SPRM_SCREEN = 0;
constexpr int VDP2_SPRM_CHARACTER = 1;
constexpr int VDP2_SPRM_DOT = 2;
// The priority number's bits the special priority leaves to the register: the high two (p.227)
constexpr int VDP2_PRIORITY_HIGH_BITS = 0x6;
// The special color calculation modes (p.247): per screen, per character, per dot, by the color data's MSB
constexpr int VDP2_SCCM_SCREEN = 0;
constexpr int VDP2_SCCM_CHARACTER = 1;
constexpr int VDP2_SCCM_DOT = 2;
constexpr int VDP2_SCCM_MSB = 3;
// The special function bits of a pattern name: in a 2-word one, PR bit 29 and CC bit 28 (bits 13 and 12 of its first
// word, Figure 4.7, p.69); in a 1-word one, PNCN's supplement N0SPR bit 9 and N0SCC bit 8 (p.77)
constexpr int VDP2_PN2_SPR = 0x2000;
constexpr int VDP2_PN2_SCC = 0x1000;
constexpr int VDP2_PNCN_SPR = 0x200;
constexpr int VDP2_PNCN_SCC = 0x100;
// The bitmap's special function bits (p.111): BMPNA (18002CH) N0BMPR bit 5 and N0BMCC bit 4, NBG1's eight bits up;
// BMPNB (18002EH) R0BMPR bit 5 and R0BMCC bit 4
constexpr uint32_t VDP2_REG_BMPNA = 0x2C;
constexpr uint32_t VDP2_REG_BMPNB = 0x2E;
constexpr int VDP2_BMP_SPR = 0x20;
constexpr int VDP2_BMP_SCC = 0x10;
constexpr int VDP2_BMP_NBG1_SHIFT = 8;
// The color data's MSB that special color calculation mode 3 reads (p.245): bit 15 of a color RAM word (modes 0
// and 1), bit 31 of a long (mode 2)
constexpr int VDP2_CRAM_WORD_MSB = 0x80;
// The character color counts from which the format is RGB, not palette: 32,768 and 16,770,000 (CHCTLA, p.60)
constexpr int VDP2_COLORNUMBER_RGB_FIRST = 3;

// --- The sprite layer's dots (#117) ---
// SPCTL (1800E0H, p.207): the sprite type in bits 3-0, SPWINEN bit 4, SPCLMD bit 5, SPCCN (the color calculation
// condition number) in bits 10-8 and SPCCCS (the condition) in bits 13-12 (p.208). Without VDP2 registers (a test
// bus) the VDP1 takes SPCLMD 1 and type 0 (VDP2_SPCTL_PERMISSIVE).
constexpr uint32_t VDP2_REG_SPCTL = 0xE0;
constexpr int VDP2_SPCTL_TYPE_MASK = 0xF;
constexpr int VDP2_SPCTL_SPWINEN = 0x10;
constexpr int VDP2_SPCTL_SPCLMD = 0x20;
constexpr int VDP2_SPCTL_SPCCN_SHIFT = 8;
constexpr int VDP2_SPCTL_SPCCN_MASK = 0x7;
constexpr int VDP2_SPCTL_SPCCCS_SHIFT = 12;
constexpr int VDP2_SPCTL_SPCCCS_MASK = 0x3;
constexpr uint16_t VDP2_SPCTL_PERMISSIVE = 0x0020;
// CRAOFB (1800E6H, p.217): SPCAOS, bits 6-4, the sprite's color RAM address offset; its value times 100H is added
// to the dot's color code, so the field shifted left by 4 is the color index's offset
constexpr uint32_t VDP2_REG_CRAOFB = 0xE6;
constexpr uint32_t VDP2_CRAOFB_SPCAOS_MASK = 0x70;
constexpr int VDP2_CRAOFB_SPCAOS_TO_INDEX = 4;
// An RGB sprite dot's 5-bit channel as 8 bits: the 5 bits with three 0 bits below (10.2, p.218)
constexpr int VDP2_RGB555_TO_8 = 3;
// What the VDP2 reads at a screen pixel from the VDP1's frame buffer, through SPCTL's sprite type and color mode
// (chapter 9, pp.200-210), decoded by Vdp1::publishSpriteLayer before the VDP2 renders: no dot (transparent, or a
// transparent shadow with TPSDSL at 0), a dot, or a normal or transparent shadow, which is no image of its own
// and darkens the screens under it (chapter 14, pp.256-259).
constexpr uint8_t VDP2_SPRITE_NONE = 0;
constexpr uint8_t VDP2_SPRITE_DOT = 1;
constexpr uint8_t VDP2_SPRITE_SHADOW = 2;
// A dot's flags: its color calculation condition is met with SPCCEN on (p.205), its data is RGB (10.2, p.218),
// it is a sprite shadow's dot (MSB shadow, p.259)
constexpr uint8_t VDP2_SPRITE_DOT_CC = 0x1;
constexpr uint8_t VDP2_SPRITE_DOT_RGB = 0x2;
constexpr uint8_t VDP2_SPRITE_DOT_SELF_SHADOW = 0x4;
struct Vdp2SpriteDot {
	uint8_t kind{VDP2_SPRITE_NONE};
	uint8_t r{}, g{}, b{};      // its color, before its color calculation and color offset
	uint8_t priority{};         // the number its PR bits pick in PRISA-PRISD (p.209)
	uint8_t ratio{};            // the ratio its CC bits pick in CCRSA-CCRSD (p.210), as the top image's share in 32nds (_alphaOfRatio)
	uint8_t flags{};            // VDP2_SPRITE_DOT_*
};

class Vdp2
{
public:
	// The save state's walk (#91): every member that changes while the machine runs, saved and loaded in one order.
	void serialize(StateIo& s);
    // --- Nested Structures for Layer/Config Data ---
    // Every member starts at zero, false or empty (#35): the JS builds a layer as an object and a
    // field its _configXXX() does not set stays undefined, which the render reads as "off" (no zoom,
    // no line scroll, no mosaic). Left uninitialized here, NBG2 and NBG3 (which have no zoom or line
    // scroll registers) got stack garbage: coordincy 4.9e-324 made every line read row 0 of the map and
    // lineScroll -1976479763 read tables that were never built, so hello's text never reached the frame.
    // What a plane's size (PLSZ, 18003AH) gives: the pages, the plane's dots and the map's limits. A bitmap screen
    // uses only the limits, its bitmap's. A layer is one; a rotation screen that switches parameters has a second
    // for B (sizeB), since RAPLSZ and RBPLSZ are two settings (ST-058-R2 p.80, #379).
    struct PlaneSize {
        int planew{};
        int planew_bits{};
        int planeh{};
        int planeh_bits{};
        int planepixelwidth_bits{};
        int planepixelwidth_mask{};
        int planepixelheight_bits{};
        int planepixelheight_mask{};
        int xmask{};
        int ymask{};
    };

    struct LayerConfig : PlaneSize {
        std::string name;
        std::string type;
        int order{};
        int priority{};
        int colornumber{};
        int offsetCram{};
        bool transparency{};
        int colorMode{};
        bool vramBig{};
        
        // Common fields
        bool ccEnable{};
        bool sdEnable{};
        uint8_t alpha{};
        std::array<int, 3> offsetColor{}; // [r, g, b]; {0, 0, 0} is the JS null (CLOFEN off)
        bool lncEnable{};
        // #97: the special priority and special color calculation modes (SFPRMD, SFCCMD), the special function
        // code the screen uses (SFSEL: false A, true B), a bitmap's special function bits (BMPNA/BMPNB), and its
        // index in the frame's sorted layers (render())
        int sprMode{};
        int sccMode{};
        bool sfCodeB{};
        bool bmSpecPr{};
        bool bmSpecCc{};
        uint8_t id{};
        // #116: the screen CCCTL's BOKEN and BOKN name for the gradation calculation (p.240)
        bool gradation{};
        int wctl{};
        int mosaicX{};
        int mosaicY{};
        
        // Scroll/Zoom
        double scrollX{};   // integer + the 8-bit fraction (SCXDN / 256)
        double scrollY{};
        double coordincx{};
        double coordincy{};
        
        // Line Scroll
        int lineScroll{}; // bitmask
        uint32_t lineScrollTbl{};
        int lineInc{};
        
        // Vertical Cell Scroll
        bool vcsc{};
        uint32_t vcscBase{};
        int vcscStep{};
        int vcscSlot{};
        
        // Plane/Pattern Data (the plane's size is PlaneSize's)
        int patterndatasize{};
        int patterndatasize_bits{};
        int patternwh{};
        int patternwh_bits{};
        int pagewh_bits{};
        int supplementdata{};
        bool auxmode{};
        
        // Bitmap
        bool bitmap{};
        int cellw{};
        int cellh{};
        
        // Tile Layer specifics
        int mapwh{};
        uint32_t charBase{};
        uint32_t paladdr{};
        std::vector<uint32_t> planetbl;
        
        // Rotation specifics
        int rotMode{};
        struct RotationParams {
            // the JS reads the table registers / 65536: fractions, as JS numbers
            double Xst{}, Yst{}, Zst{};
            double deltaXst{}, deltaYst{};
            double deltaX{}, deltaY{};
            double A{}, B{}, C{}, D{}, E{}, F{};
            double Px{}, Py{}, Pz{};
            double Cx{}, Cy{}, Cz{};
            double Mx{}, My{};
            double kx{}, ky{};
            double KAst{};
            double deltaKAst{}, deltaKAx{};
            bool coefenab{};
            int screenover{};
            int coefdatasize{};
            uint32_t coeftbladdr{};
            int coefmode{};
            bool coefInCram{};   // RAMCTL's CRKTE: the table is in color RAM
            // #26: which table (0 = parameter A, 1 = B), the screen-over pattern name (OVPNRA/OVPNRB),
            // whether the coefficient carries the line colour (RxKLCE), the coefficient table advance
            // of this line (the sum of the lines' delta KAst since KAst was last read) and the 7-bit
            // line colour screen data of the last coefficient read (-1: none)
            int which{};
            uint16_t overPattern{};
            bool klce{};
            double KAacc{};
            int lineColorCoef{-1};
            // Precomputed
            double Xp{}, Yp{};
            bool msb{};
        } rot{};
        RotationParams rot2{};
        std::vector<uint32_t> planetbl2;
        PlaneSize sizeB{};   // parameter B's, for planetbl2
        uint32_t charBaseB{};   // parameter B's bitmap, when the screen switches parameters (#381)
    };

    struct WindowClip {
        int xstart{};
        int xend{};
        int ystart{};
        int yend{};
        // ystart/yend are lines of 2^yShift frame lines: 1 in double-density interlace, where the window's
        // vertical coordinates give the field's line (#40, see _readCoordWindow), 0 otherwise.
        int yShift{};
    };

    struct WindowState {
        int lineFlags{};
        uint32_t lineAddr0{};
        uint32_t lineAddr1{};
        WindowClip clips[2]{};
        int wctl{};
        int maskEnable{};
        int maskInOut{};
    };

    struct BackScreen {
        uint32_t address{};                     // #262: its table in VRAM (BKTAU, BKTAL), one entry or one a line
        std::array<int, 3> color{};             // without the color offset: render() adds the top image's (#27)
        std::vector<std::array<int, 3>> lines;
        uint8_t alpha{};
        std::array<int, 3> offset{};            // BKCOEN's offset, {0, 0, 0} when off: the top image's where nothing covers it
    };

    struct LineScreen {
        uint32_t address{};                     // #262: its table in VRAM (LCTAU, LCTAL)
        std::array<int, 3> color{};
        std::vector<std::array<int, 3>> lines;
        uint8_t alpha{};
        // #26: the colour RAM address of each line (one entry with a single colour), already masked,
        // the mask and the colour RAM mode: the coefficient's line colour data replaces its low 7 bits
        std::vector<int> cram;
        int cramMask{};
        int colorMode{};
    };

    // The VRAM cycle pattern registers as the VDP2 obeys them (#25): the access command of each
    // timing of each bank, CYC_NO_ACCESS (vdp2.cpp) where the register is ignored (bank not split, bank taken
    // by a rotation screen, T4-T7 in hi-res). ST-058-R2 pp. 31-41.
    struct PatternsCycle {
        int timings{};                                  // 8, or 4 in hi-res and exclusive monitor (p. 31)
        std::array<std::array<uint8_t, 8>, 4> cmd{};    // [A0, A1, B0, B1][T0..T7], Table 3.5 (p. 40)
        int cpuPerPixel{};
        int illegal{};
    };

    // A screen the cycle patterns or ZMCTL leave without what it needs (#25), one report line:
    // "<screen> <read> <detail>". drawn = false: the screen is left out of the frame.
    struct CycleFault {
        std::string screen;
        std::string read;
        std::string detail;
        bool drawn{};
    };

    struct Vdp2Config {
        BackScreen bs;
        LineScreen lncl;
        int ccMode;
        std::vector<LayerConfig> layers;
        PatternsCycle patternsCycle;
        std::vector<CycleFault> cycleFaults;   // #25: empty when every screen has its reads
        std::vector<LayerConfig> leftOut;      // #262: the screens cycleFaults leave out, for the debugging core's viewers
        bool displayOff{};                     // #86: TVMD DISP at 0, the frame is the blanking's colour
    };

    // --- State ---
    SystemBus* bus;
    int width;
    int height;
    std::vector<uint8_t> fb; // RGBA
    std::vector<uint8_t> _alpha;
    std::vector<uint8_t> priorities;
    std::vector<uint8_t> shadowOk;
    // The color offset of the layer that ended up IN FRONT at each pixel (r, g, b per pixel), added
    // to the finished image at the end of render() (#27).
    std::vector<int16_t> _offsetTop;
    // The VDP2's top image as it is before its color calculation and its offset (RGBA): the second image a sprite
    // that is the top image blends with (#39), since the offset is the top image's and comes after the color
    // calculation, and the color calculation is done between the top image and the second only (p.234, #97).
    std::vector<uint8_t> fbBeforeOffset;

    // #97: the images at each pixel, VDP2_COMPOSE_DEPTH entries a pixel from the top down, as the screens are
    // drawn; render() resolves them into fb once every screen is in.
    struct ComposeEntry {
        uint8_t r{}, g{}, b{};
        uint8_t layer{VDP2_COMPOSE_EMPTY};   // the index in _layerTab, VDP2_COMPOSE_BACK or VDP2_COMPOSE_EMPTY
        uint8_t rank{};                      // priority * VDP2_COMPOSE_RANK_STEP + order + 1; 0 the back screen
        uint8_t flags{};                     // VDP2_COMPOSE_CC, _WINCC, _LNC_PIXEL, _RGB, _CC_BIT, _SELF_SHADOW
        uint8_t ratio{};                     // its ratio as the second image or a top image (#117: a sprite's is the dot's)
    };
    std::vector<ComposeEntry> _images;
    // the line color a rotation pixel took from its coefficient (#26), RGB a pixel, where its entry has LNC_PIXEL
    std::vector<uint8_t> _lncOfPixel;
    // the gradation's screen's own dot at each pixel, RGB, and 1 where it has one (not transparent) on the field's
    // lines: what the gradation calculation reads at a dot and the two to its left (#116)
    std::vector<uint8_t> _gradDots;
    std::vector<uint8_t> _gradOn;
    // the frame's screens, sorted, as render() draws them: what an entry's layer indexes
    std::vector<const LayerConfig*> _layerTab;
    // What the last pixel fetch saw, for the special functions (#97): the dot's color code (palette formats),
    // whether the format is RGB, the color RAM data's MSB, and the special priority and color calculation bits of
    // its pattern name (or of the bitmap)
    struct PixelInfo {
        int dot{};
        bool rgb{};
        bool cramMsb{};
        bool specPr{};
        bool specCc{};
    } _pix;
    // 1 where the sprite layer's transparent process window (WCTLC bits 15-8) lets the sprite show, 0 where it
    // makes it transparent: the VDP1 compositor reads it, so the window is evaluated here only (#41).
    std::vector<uint8_t> spriteShown;
    // The line color screen as the sprite layer's second image, VDP2_SPRITE_LNC_BYTES per display line: the
    // VDP1 compositor blends a sprite that is the top image with it where SPLCEN inserts it (#49).
    std::vector<uint8_t> spriteLineColor;
    // #117: the sprite layer's dots at each screen pixel, width * height, as Vdp1::publishSpriteLayer left them
    // before render(); empty (or another size) is no sprite layer. Not part of the state: composeFrame publishes
    // them again from the VDP1's banks before each render.
    std::vector<Vdp2SpriteDot> spriteDots;
    // the sprite layer as a screen among the images (render() fills it from CCCTL, LNCLEN, CLOFEN and CLOFSL)
    LayerConfig _spriteLayer;

    std::set<std::string> layersOff;
    bool ignorePriority;
    
    int _field;
    int _fieldStart;
    int _fieldStep;
    int bandStart;
    int bandStep;
    int fieldForced;
    
    // Internal state for rendering
    std::vector<uint32_t> _fb32; // View of fb
    Vdp2Config* _lnc; //? JS uses this._lnc in render, but configFromRegisters returns cfg. Maybe _lnc is the current config?
    // #26: the line colour a rotation pixel takes from its coefficient, or null (the line's own)
    const std::array<int, 3>* _lncPixel = nullptr;

    // #26: the rotation parameter tables as the VDP2 read them at each display line, and RPRCTL
    // with them. The frame is drawn at its end, so what the chip read per line is kept here.
    struct RotationLatch {
        bool valid{};
        uint16_t rprctl{};
        LayerConfig::RotationParams p[2];
    };
    std::vector<RotationLatch> _rotLatch;
    // #339: the registers as display line `line` and the lines below it were given them: one entry for line 0 and one
    // for each line where a register differs from the line above's, so a program that writes none during the display
    // has one. The frame is drawn at its end; composeOn() draws each entry's lines with its registers.
    struct LineRegisters {
        int line{};
        std::array<uint8_t, VDP2_LINE_REGS_END - VDP2_LINE_REGS_FIRST> regs{};
    };
    std::vector<LineRegisters> lineRegisters;
    // #360: in double-density interlace a frame's display scans one field, and the picture's lines of the other keep
    // what the frame before had at each of its lines: its registers and rotation tables, here. lineField is the
    // parity (y & 1) of the picture's lines this frame's display scanned, so lineRegisters' and _rotLatch's.
    std::vector<LineRegisters> lineRegistersBefore;
    std::vector<RotationLatch> _rotLatchBefore;
    int lineField = 0;
    // the VDP2 takes its registers for display line `line` (its HBlank-IN)
    void latchRegisterLine(int line);
    // The display lines render() draws, [lineFirst, lineEnd): all of them unless composeOn() draws the frame by
    // the line registers' entries.
    int lineFirst = 0;
    int lineEnd = VDP2_MAX_HEIGHT;
    int _drawEnd() const { return height < lineEnd ? height : lineEnd; }
    // the frame starts: no line read yet (VBlank-IN)
    void rotationFrameStart();
    // the VDP2 reads the rotation parameter tables for display line `line` (its HBlank-IN)
    void latchRotationLine(int line);

    // --- Constructor ---
    Vdp2(SystemBus* bus);

    // The composing thread's copies (#162, vdp2_worker): what composing a frame writes, and what the core writes that
    // composing reads. A member added to either side goes into its function.
    void copyOutput(const Vdp2& from);
    void copyComposeInput(const Vdp2& from);

    // --- Low-level Readers ---
    uint16_t _r(uint32_t o);
    uint32_t _rl(uint32_t o);
    uint16_t _vw(uint32_t a);
    uint32_t _vl(uint32_t a);
    uint32_t _packRgb(const std::array<int, 3>& c);
    static std::array<int, 3> _rgb555(uint16_t w);
    std::array<int, 3> colorFromCram(int index, int mode);
    // The same read over a color RAM given by the caller: the VDP1's compositor takes palette sprites with it (#121)
    static std::array<int, 3> colorOfCram(const std::vector<uint8_t>& cram, int index, int mode);
    static bool cramMsb(const std::vector<uint8_t>& cram, int index, int mode);   // and with it (#342)
    void _fillField(std::vector<uint8_t>& buf, uint8_t value);
    void _putPixel(int i, int j, const std::array<int, 3>& rgb);
    void _putPixelLayer(int i, int j, const std::array<int, 3>& rgb, const LayerConfig& layer, bool makeCC);
    // #97: the special function code test (SFSEL/SFCODE, p.222), the screens' images resolved into the frame
    bool _specialCode(const LayerConfig& layer, int dot);
    bool _cramMsb(int index, int mode);
    void _resolveImages(const Vdp2Config& cfg);
    // #117: an image's screen config (the sprite layer's or a scroll screen's), the sprite's dots among the images,
    // and the shadows the sprite layer casts on the finished frame
    const LayerConfig& _layerOf(const ComposeEntry& e) const;
    int _imageSlot(size_t p, uint8_t rank) const;
    void _placeImage(size_t p, int k, const ComposeEntry& e);
    void _spriteImages();
    void _spriteShadows();
    void _applyColorOffset();
    void _windowSpriteLayer();
    void _lineColorSpriteLayer();
    // The color calculation of a top image with its second image, for the layers and the sprite (#49)
    static int ccModeOf(uint16_t ccctl);
    static void colorCalc(int ccMode, int alphaTop, int alphaSecond, const std::array<int, 3>& second, int& r, int& g, int& b);

    // --- Window Logic ---
    WindowClip _readCoordWindow(int num);
    bool _windowEndInvalid(int num);
    WindowState _prepareWindows(int wctl);
    void _readClipLine(WindowClip& clip, uint32_t addr);
    void _clipOfLine(WindowState& v, int j);
    int _testWindow(int wctl, int maskEnable, int maskInOut, const WindowClip& clip, int x, int y);
    int _testWindowSprite(int wctl, int x, int y);
    bool _spriteWindowObtained();
    int _logicWindow(int wctl, int w0, int w1);
    bool _noWindows(const WindowState& v);
    int _testBothWindows(const WindowState& v, int x, int y);
    
    // --- Configuration ---
    bool configureResolution();
    bool _configureResolution();
    bool _resize(int width, int height);
    void onlyLayer(const std::string& name);
    void showAll();
    
    // --- Rendering ---
    void render(Vdp2Config* cfg);
    Vdp2Config* configFromRegisters();
    // render()'s decoding, in functions so that the GPU's composer (#383, vdp2_gpu/frame_plan.cpp) reads it too
    void _chooseLines();
    LayerConfig _configSpriteLayer();
    std::vector<LayerConfig> _shownLayers(const Vdp2Config& cfg) const;
    struct ImageRules {
        bool extended{};       // the extended color calculation is done
        bool gradation{};      // the gradation calculation is done
        bool lineColorCc{};    // CCCTL's LCCCEN
        bool backShadow{};     // SDCTL's BKSDEN
        int cramMode{};
    };
    ImageRules _imageRules();
    
    // --- Config Helpers ---
    BackScreen _readBackScreen(int colorMode, bool vramBig);
    LineScreen _readLineScreen(int colorMode, bool vramBig);
    void _fitLineTables(Vdp2Config* cfg);
    std::array<int, 3> _readColorOffset(int mask);
    uint8_t _alphaOfRatio(int bitIn, int ratio);
    void _configCommon(LayerConfig& layer, int bit, int ratio, int wctl);
    void _readMosaic(LayerConfig& layer, int bit);
    void _readLineScroll(LayerConfig& layer, int ctl, int tbl);
    void _readVerticalCellScroll(LayerConfig& layer, bool isNbg0);
    PatternsCycle _readPatternsCycle();
    void _checkCycles(Vdp2Config& cfg);   // #25: the reads each NBG needs against what the patterns give
    void _readZoom(LayerConfig& layer, int regX, int regY);
    void _readSizePlane(LayerConfig& layer, int reg);
    void _readPatternData(LayerConfig& layer, int pnc, int chctlwh);
    void _readSizeBitmap(LayerConfig& layer, int bm, int mask);
    uint32_t _calcPlaneAddr(const LayerConfig& layer, int tmp);
    void _prepareLayerTile(LayerConfig& layer);
    std::vector<uint32_t> _planesTable(const LayerConfig& layer, int offset, const std::vector<int>& regs);
    
    // --- Layer Configs ---
    LayerConfig _configNBG0(int colorMode, bool vramBig);
    LayerConfig _configNBG1(int colorMode, bool vramBig);
    LayerConfig _configNBG2(int colorMode, bool vramBig);
    LayerConfig _configNBG3(int colorMode, bool vramBig);
    std::vector<uint32_t> _tablePlanesRot(const LayerConfig& layer, int which);
    LayerConfig _configRBG0(int colorMode, bool vramBig);
    LayerConfig _configRBG1(int colorMode, bool vramBig);
    LayerConfig::RotationParams _readTableRotation(int which);
    
    // --- Rendering Internals ---
    void _renderNBG(const LayerConfig& layer);
    struct LineScrollTables {
        // #63: the scrolls with their 8 fraction bits (ST-058-R2 Figure 5.4, p. 132)
        std::vector<double> x;
        std::vector<double> y;
        std::vector<double> zoom;
    };
    LineScrollTables _tablesLineScroll(const LayerConfig& layer);
    struct ScrollLine { int y{}; double incx{}; int offsetX{}; };
    ScrollLine _scrollLine(const LayerConfig& layer, const LineScrollTables& lsTables, int j) const;
    std::vector<int> _tableVerticalCellScroll(const LayerConfig& layer);
    void _renderRBG(const LayerConfig& layer);
    // What the JS returns as {dX, dY} and {Xsp, Ysp}.
    struct RotationPre { double dX; double dY; };
    struct RotationLine { double Xsp; double Ysp; };
    struct RotationCounters { int hcntShift{}; int vcntShift{}; };
    RotationCounters _rotationCounters();
    RotationPre _preRotation(LayerConfig::RotationParams& p);   // also sets p.Xp, p.Yp
    RotationLine _lineRotation(const LayerConfig::RotationParams& p, int j);
    void _coefOfPixel(LayerConfig::RotationParams& p, int i, int j); // sets p.msb, as the JS
    void _readCoef(LayerConfig::RotationParams& rot, int idx);
    // #26: the parameters of every line, from this frame's latches; false when a line was not read
    bool _rotationRows(std::vector<LayerConfig::RotationParams> rows[2]);
    // the pixel of a pattern name at (lx, ly) of its plane: the decode half of _pixelTile, shared
    // with screen-over 1, whose OVPNR pattern name is always a 1-word one (#26)
    std::array<int, 3> _pixelOfName(const LayerConfig& layer, bool twoWords, int t1, int t2, int lx, int ly);
    // #262: a pattern name decoded (Vdp2PatternAddr): its character's VRAM byte address, its palette's colour RAM
    // address, the flip and the special function bits (Figures 4.7 and 4.8, p. 69 on). _pixelOfName draws with it and
    // the debugging core's VRAM map (debug/video.cpp) reads it, so both take the one decoding.
    struct PatternName {
        uint32_t character{};
        int palette{};
        int flip{};
        bool specPr{};
        bool specCc{};
    };
    PatternName patternName(const LayerConfig& layer, bool twoWords, int t1, int t2) const;
    // the pixel's colour, as the JS: the pixel inside the cell is worked out here, 16x16 sub-cells included (#11)
    std::array<int, 3> _pixelTile(const LayerConfig& layer, const PlaneSize& size, int x, int y,
        const std::vector<uint32_t>& planetbl);
    std::array<int, 3> _fetchPixelCell(const LayerConfig& layer, uint32_t charaddr, int x, int y, uint32_t paladdr, int cellw);
    
    // --- Debug ---
    Vdp2Config sceneOfTest();   // builds the test scene and returns the ready cfg
};

#if defined(VDP2_RENDER_SEEN)
// The vdp2_* tests built again over the GPU's composer (#383, tests/vdp2_gpu/seen.cpp): each render() ends in it.
void vdp2RenderSeen(Vdp2& vdp2, Vdp2::Vdp2Config& cfg);
#endif

} // namespace saturn