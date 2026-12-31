#define BROKEN_RULE 1
/**
 *    Name:         compose_layout.h
 *    Description:  What the processor writes for the GPU's composer (#383) and where: the records in the parameters'
 *                  buffer, in 32-bit words. Only #defines: compose.hlsl is compiled with this text before it, and
 *                  frame_plan.cpp writes with the same names.
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#ifndef CHEVOZ_COMPOSE_LAYOUT_H
#define CHEVOZ_COMPOSE_LAYOUT_H

// The threads of one group, across and down
#define GROUP_W 8
#define GROUP_H 8

// The screens a frame can show at once: NBG0 or RBG1, NBG1, NBG2, NBG3, RBG0 (BGON, ST-058-R2 p.48)
#define SCREENS_MAX 5

// --- A run of lines: what its registers say for all of them ---
#define RUN_CRAM 0              // word where its colour RAM starts
#define RUN_CRAM_MODE 1         // RAMCTL's CRMD
#define RUN_FLAGS 2             // RUNF_*
#define RUN_CC_MODE 3           // VDP2_CC_*
#define RUN_BACK_RATIO 4        // the back screen's share in 32nds as a second image
#define RUN_LNC_RATIO 5         // the line color screen's
#define RUN_BACK_OFFSET 6       // its color offset: R, G, B, signed
#define RUN_SFCODE 9
#define RUN_SPCTL 10
#define RUN_SPRITE_COLOR 11     // CRAOFB's SPCAOS as a color index
#define RUN_SPRITE_OFFSET 12    // the sprite's color offset: R, G, B, signed
#define RUN_PRIORITIES 15       // PRISA-PRISD: 8 of 4 bits, register 0 the lowest
#define RUN_RATIOS 16           // CCRSA-CCRSD as shares in 32nds: 8 of 8 bits in two words
#define RUN_WCTL_SPRITE 18      // the windows of the sprite, its byte of WCTLC
#define RUN_WCTL_CC 19          // of the color calculation, WCTLD's upper byte
#define RUN_LNC_MASK 20         // the line color screen's color RAM address mask
#define RUN_BANK_WIDTH 21       // the VDP1's frame buffer: dots a row
#define RUN_SCREENS 22          // how many screens
#define RUN_SCREEN_AT 23        // and the word each one's record starts at, in the order they are drawn
#define RUN_WORDS 28

#define RUNF_DISPLAY_OFF 0x1
#define RUNF_EXTENDED 0x2       // the extended color calculation is done
#define RUNF_GRADATION 0x4      // the gradation calculation is done
#define RUNF_LNC_CC 0x8         // CCCTL's LCCCEN
#define RUNF_BACK_SHADOW 0x10   // SDCTL's BKSDEN
#define RUNF_NO_SPRITE 0x20     // the sprite layer switched off (the debugging layers' switch)
#define RUNF_ANY_PRIORITY 0x40  // priority 0 shows too (the same switch)
#define RUNF_SPRITE_CC 0x80     // CCCTL's SPCCEN
#define RUNF_SPRITE_LNC 0x100   // LNCLEN's SPLCEN
#define RUNF_TPSDSL 0x200       // SDCTL's TPSDSL
#define RUNF_SPRITE_WINDOW 0x400 // the sprite window is obtained (SPWINEN, SPCLMD 0, types 2 to 7)
#define RUNF_BANK16 0x800       // the VDP1's frame buffer holds 16-bit dots
#define RUNF_BANK_DUP_X 0x1000  // each of its dots is shown twice across
#define RUNF_BANK_DUP_Y 0x2000  // and down
#define RUNF_WEAVE 0x4000       // double density: the lines of the other field come from the other bank
#define RUNF_BANK_FIELD 0x8000  // the display bank's field (FBCR's DIL)
#define RUNF_HCNT_HALF 0x10000  // the rotation screens count one dot for two of the picture's

// --- A screen in a run ---
#define SCR_FLAGS 0             // SCRF_*
#define SCR_PRIORITY 1
#define SCR_ORDER 2             // its place among equal priority numbers (Table 11.1, p.224)
#define SCR_COLORS 3            // CHCTLA/CHCTLB's color count code
#define SCR_SPECIAL_PRIORITY 4  // SFPRMD's mode
#define SCR_SPECIAL_CC 5        // SFCCMD's mode
#define SCR_CRAM_OFFSET 6
#define SCR_RATIO 7             // its share in 32nds
#define SCR_OFFSET 8            // its color offset: R, G, B, signed
#define SCR_WCTL 11             // its windows
#define SCR_MOSAIC 12           // the mosaic's width in dots
#define SCR_SUPPLEMENT 13       // PNCN's supplement bits
#define SCR_PALETTE 14          // a bitmap's palette
#define SCR_CELL_WIDTH 15       // a bitmap's width in dots
#define SCR_CHARACTERS 16       // a bitmap's VRAM address; for parameter B in the next word
#define SCR_MAP_WIDTH 18        // planes across the map
#define SCR_SIZE 19             // the plane's size for parameter A: SIZE_WORDS words, then for B
#define SCR_PLANES 27           // the map's plane addresses for parameter A: 16 words, then for B
#define SCR_VCELL 59            // word where the vertical cell scroll of each column starts; 0, none
#define SCR_ROTATION_MODE 60    // 0 one parameter, 1 the coefficient's MSB picks, 2 the rotation parameter window
#define SCR_WCTL_ROTATION 61    // that window, WCTLD's lower byte
#define SCR_WORDS 62

#define SIZE_BITS 0             // the plane's pages across, 1 or 2 (0 or 1), and its width and height in dots (bits 4 and 8 up)
#define SIZE_XMASK 1
#define SIZE_YMASK 2
#define SIZE_WORDS 4
#define SIZE_PLANE_SHIFT_X 4
#define SIZE_PLANE_SHIFT_Y 8
#define PLANES_MAX 16

#define SCRF_ROTATION 0x1
#define SCRF_BITMAP 0x2
#define SCRF_CODE0_CLEAR 0x4    // the transparent code is transparent
#define SCRF_CC 0x8             // its CCCTL bit
#define SCRF_SHADOW 0x10        // its SDCTL bit
#define SCRF_LNC 0x20           // its LNCLEN bit
#define SCRF_CODE_B 0x40        // its SFSEL bit
#define SCRF_BITMAP_PR 0x80     // a bitmap's special priority bit
#define SCRF_BITMAP_CC 0x100    // and special color calculation bit
#define SCRF_GRADATION 0x200    // the screen BOKN names
#define SCRF_VRAM_BIG 0x400     // VRSIZE's VRAMSZ
#define SCRF_NAME2 0x800        // 2-word pattern names
#define SCRF_CHAR16 0x1000      // 16x16 characters
#define SCRF_AUX 0x2000         // PNCN's CNSM

// --- A line of the picture ---
#define LINE_RUN 0              // word where its run starts; 0, a line nothing draws
#define LINE_BACK 1             // the back screen's color, R in the low byte
#define LINE_LNC 2              // the line color screen's
#define LINE_LNC_CRAM 3         // and its color RAM address
#define LINE_WINDOW 4           // W0 and W1 on this line, a word each
#define LINE_SCREEN 6           // LSCR_WORDS words a screen, in the run's order
#define LSCR_WORDS 4
#define LINE_WORDS 26

// A window's word: its first and last dot, and whether the line is inside it, or its end is past the picture
#define WIN_X_MASK 0x3FF
#define WIN_XEND_SHIFT 10
#define WIN_Y_IN 0x100000
#define WIN_Y_OVER 0x200000

// A scroll screen's words on a line
#define LSCR_X 0                // the horizontal scroll, 1/256 of a dot
#define LSCR_STEP 1             // and its increment a dot
#define LSCR_X_TABLE 2          // the line scroll table's horizontal scroll, whole dots
#define LSCR_Y 3                // the line of the map
// A rotation screen's: the words where parameter A's record and B's (0, none) start
#define LSCR_ROT_A 0
#define LSCR_ROT_B 1

// --- A rotation parameter on a line. 64-bit values are two words, the low one first, in 2^-20 of a dot ---
#define ROT_XSP 0
#define ROT_YSP 2
#define ROT_XP 4
#define ROT_YP 6
#define ROT_DX 8                // 2^-20
#define ROT_DY 9
#define ROT_KX 10               // 2^-16
#define ROT_KY 11
#define ROT_FLAGS 12            // ROTF_*
#define ROT_COEF 13             // the coefficient table's address at KAst
#define ROT_KA 14               // its advance on this line, 2^-10 of an entry
#define ROT_DKA 15              // and a dot's
#define ROT_OVER 16             // the screen-over pattern name
#define ROT_WORDS 17

#define ROTF_COEF 0x1           // the coefficient table is on
#define ROTF_COEF_WORD 0x2      // its entries are one word
#define ROTF_COEF_CRAM 0x4      // and are in color RAM
#define ROTF_LNC 0x8            // RxKLCE: they carry the line color
#define ROTF_MODE_SHIFT 4       // the coefficient's mode, 2 bits
#define ROTF_OVER_SHIFT 6       // the screen-over process, 2 bits

#endif
/**
 *    Name:         compose.hlsl
 *    Description:  The VDP2's composition on the GPU (#383): one dot of the picture a thread. The processor's
 *                  Vdp2::render (vdp2.cpp) is the reference and names each rule's page of ST-058-R2; here is its
 *                  work of each dot, in integers, over what frame_plan.cpp decoded of the registers and the
 *                  tables of each line. One text for the three: HLSL for Direct3D 12 (fxc) and Vulkan (glslang),
 *                  and MSL for Metal, where the functions are a struct's members so that they see the buffers.
 *                  tools/gpu_shaders.py compiles it with compose_layout.h before it.
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#ifdef __METAL_VERSION__
#include <metal_stdlib>
using namespace metal;
#define LOOP
#define HIGH_BIT(v) (31u - clz(v))
struct Push { uint firstRow; uint endRow; uint columns; uint linesAt; };
struct Composer
{
device const uint* vramData;
device const uint* bankData;
device const uint* paramData;
constant Push& push;
uint vram32(uint at) { return vramData[at]; }
uint bank32(uint at) { return bankData[at]; }
uint param(uint at) { return paramData[at]; }
#else
#define LOOP [loop]
#define HIGH_BIT(v) firstbithigh(v)
ByteAddressBuffer vramData : register(t0, space0);
ByteAddressBuffer bankData : register(t1, space0);
ByteAddressBuffer paramData : register(t2, space0);
RWTexture2D<unorm float4> picture : register(u0, space1);
cbuffer Push : register(b0, space2) { uint firstRow; uint endRow; uint columns; uint linesAt; };
uint vram32(uint at) { return vramData.Load(at * 4u); }
uint bank32(uint at) { return bankData.Load(at * 4u); }
uint param(uint at) { return paramData.Load(at * 4u); }
#endif

// An image of a dot, as Vdp2::ComposeEntry. `owner` is the screen's place in the run, or one of these.
#define OWNER_BACK 0xFFu
#define OWNER_EMPTY 0xFEu
#define OWNER_SPRITE 0xFDu
#define IMG_CC 0x1u
#define IMG_WINDOW_CC 0x2u
#define IMG_LNC 0x4u
#define IMG_RGB 0x8u
#define IMG_CC_BIT 0x10u
#define IMG_SELF_SHADOW 0x20u
#define SHARE_WHOLE 32

struct Img { uint color; uint owner; uint rank; uint flags; int ratio; uint lnc; };
// A dot of a screen before its priority: `on` 0, transparent
struct Dot { uint on; uint color; uint code; uint rgb; uint msb; uint pr; uint cc; };
struct Coef { uint msb; int kx; int ky; uint2 xp; uint lineColor; };
struct SpriteWord { uint priority; uint ratio; uint index; uint shadowMsb; uint shadowNormal; };
#define SPRITE_NONE 0u
#define SPRITE_DOT 1u
#define SPRITE_SHADOW 2u
struct SpriteDot { uint kind; uint color; uint priority; int ratio; uint flags; };

// ---- 64-bit integers in two words (x the low one): the rotation's products pass 32 bits, and not every GPU has more ----
uint2 add64(uint2 a, uint2 b)
{
	uint low = a.x + b.x;
	return uint2(low, a.y + b.y + (low < a.x ? 1u : 0u));
}
uint2 neg64(uint2 a)
{
	return add64(uint2(~a.x, ~a.y), uint2(1u, 0u));
}
uint2 wide(int v)
{
	return uint2(uint(v), v < 0 ? 0xFFFFFFFFu : 0u);
}
uint2 mul32(uint a, uint b)
{
	uint a0 = a & 0xFFFFu, a1 = a >> 16;
	uint b0 = b & 0xFFFFu, b1 = b >> 16;
	uint p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0;
	uint mid = (p00 >> 16) + (p01 & 0xFFFFu) + (p10 & 0xFFFFu);
	return uint2((p00 & 0xFFFFu) | (mid << 16), a1 * b1 + (p01 >> 16) + (p10 >> 16) + (mid >> 16));
}
uint2 mul64(int a, uint2 b)
{
	bool minus = (a < 0) != ((b.y >> 31) != 0u);
	uint ma = a < 0 ? uint(-a) : uint(a);
	uint2 mb = b;
	if((b.y >> 31) != 0u) mb = neg64(b);
	uint2 p = mul32(ma, mb.x);
	p.y += ma * mb.y;
	if(minus) p = neg64(p);
	return p;
}
// The processor multiplies and adds these as doubles: past 53 bits a result is rounded to the nearest, a tie to the even
// one. Only a coordinate over 2^17 dots away gets there; it is done so that such a dot is the same too.
uint2 round53(uint2 v)
{
	bool minus = (v.y >> 31) != 0u;
	uint2 m = v;
	if(minus) m = neg64(v);
	if(m.y < 0x200000u) return v;
	uint drop = HIGH_BIT(m.y) - 20u;
	uint rest = m.x & ((1u << drop) - 1u);
	uint middle = 1u << (drop - 1u);
	m.x -= rest;
	if(rest > middle || (rest == middle && ((m.x >> drop) & 1u) != 0u)) m = add64(m, uint2(1u << drop, 0u));
	if(minus) m = neg64(m);
	return m;
}

// ---- Memory: the console's bytes in their order, so a word's first byte is the lowest of the 32 bits ----
uint swap32(uint w)
{
	return (w << 24) | ((w << 8) & 0xFF0000u) | ((w >> 8) & 0xFF00u) | (w >> 24);
}
uint half16(uint w, uint at)
{
	uint h = (at & 2u) != 0u ? (w >> 16) : (w & 0xFFFFu);
	return ((h & 0xFFu) << 8) | (h >> 8);
}
uint vram8(uint at)
{
	return (vram32((at & 0x7FFFFu) >> 2) >> ((at & 3u) * 8u)) & 0xFFu;
}
uint vram16(uint at)
{
	return half16(vram32((at & 0x7FFFFu) >> 2), at);
}
uint cram16(uint run, uint at)
{
	return half16(param(param(run + RUN_CRAM) + ((at & 0xFFFu) >> 2)), at);
}

uint pack(uint r, uint g, uint b)
{
	return r | (g << 8) | (b << 16);
}
uint channel(uint c, uint k)
{
	return (c >> (k * 8u)) & 0xFFu;
}
uint rgb555(uint w)
{
	return pack((w & 0x1Fu) << 3, ((w >> 5) & 0x1Fu) << 3, ((w >> 10) & 0x1Fu) << 3);
}
// Vdp2::colorOfCram; and cramMsb's bit in bit 31
uint cramColor(uint run, uint index)
{
	if(param(run + RUN_CRAM_MODE) == 2u)
	{
		uint w = swap32(param(param(run + RUN_CRAM) + (index & 0x3FFu)));
		return w & 0x80FFFFFFu;
	}
	uint h = cram16(run, index * 2u);
	return rgb555(h) | ((h & 0x8000u) << 16);
}

// ---- Windows (_testBothWindows) ----
// One normal window: 0 cuts the dot, 1 lets it, 3 is off. `on` and `inside` are its bits in the screen's byte.
uint testWindow(uint wctl, uint on, uint inside, uint win, uint x)
{
	if((wctl & on) == 0u) return 3u;
	bool inX = x >= (win & WIN_X_MASK) && x <= ((win >> WIN_XEND_SHIFT) & WIN_X_MASK);
	bool inY = (win & WIN_Y_IN) != 0u;
	if((wctl & inside) != 0u) return (inX && inY) ? 1u : 0u;
	return (inX && (inY || (win & WIN_Y_OVER) != 0u)) ? 0u : 1u;
}
uint testSpriteWindow(uint wctl, uint mask)
{
	if((wctl & 0x20u) == 0u) return 3u;
	if((wctl & 0x10u) != 0u) return mask;
	return mask ^ 1u;
}
bool shows(uint wctl, uint row, uint x, uint mask)
{
	bool all = (wctl & 0x80u) != 0u;
	if((wctl & 0x2Au) == 0u) return !all;
	uint w0 = testWindow(wctl, 0x2u, 0x1u, param(row + LINE_WINDOW), x);
	uint w1 = testWindow(wctl, 0x8u, 0x4u, param(row + LINE_WINDOW + 1), x);
	uint ws = testSpriteWindow(wctl, mask);
	// AND cuts where every window that is on cuts, OR where one does; a window that is off has no say
	if(all) return w0 == 1u || w1 == 1u || ws == 1u;
	return w0 != 0u && w1 != 0u && ws != 0u;
}

// ---- The sprite layer (Vdp1::publishSpriteWindow, publishSpriteLayer, _infoPixelSprite) ----
uint bankWord(uint run, uint x, uint y, bool woven)
{
	uint flags = param(run + RUN_FLAGS);
	uint bx = (flags & RUNF_BANK_DUP_X) != 0u ? (x >> 1) : x;
	uint by = (flags & RUNF_BANK_DUP_Y) != 0u ? (y >> 1) : y;
	uint at = by * param(run + RUN_BANK_WIDTH) + bx;
	uint base = 0u;
	if(woven && (flags & RUNF_WEAVE) != 0u && (y & 1u) != ((flags & RUNF_BANK_FIELD) != 0u ? 1u : 0u)) base = 0x10000u;
	if((flags & RUNF_BANK16) != 0u) return half16(bank32(base + (at >> 1)), at * 2u);
	return (bank32(base + (at >> 2)) >> ((at & 3u) * 8u)) & 0xFFu;
}

SpriteWord spriteWord(uint type, uint w)
{
	SpriteWord s;
	s.priority = 0u; s.ratio = 0u; s.index = w; s.shadowMsb = 0u; s.shadowNormal = 0u;
	if(type >= 2u && type <= 7u) s.shadowMsb = w >> 15;
	if(type == 0u) { s.priority = w >> 14; s.ratio = (w >> 11) & 7u; s.index = w & 0x7FFu; }
	else if(type == 1u) { s.priority = w >> 13; s.ratio = (w >> 11) & 3u; s.index = w & 0x7FFu; }
	else if(type == 2u) { s.priority = (w >> 14) & 1u; s.ratio = (w >> 11) & 7u; s.index = w & 0x7FFu; }
	else if(type == 3u) { s.priority = (w >> 13) & 3u; s.ratio = (w >> 11) & 3u; s.index = w & 0x7FFu; }
	else if(type == 4u) { s.priority = (w >> 13) & 3u; s.ratio = (w >> 10) & 7u; s.index = w & 0x3FFu; }
	else if(type == 5u) { s.priority = (w >> 12) & 7u; s.ratio = (w >> 11) & 1u; s.index = w & 0x7FFu; }
	else if(type == 6u) { s.priority = (w >> 12) & 7u; s.ratio = (w >> 10) & 3u; s.index = w & 0x3FFu; }
	else if(type == 7u) { s.priority = (w >> 12) & 7u; s.ratio = (w >> 9) & 7u; s.index = w & 0x1FFu; }
	else if(type == 8u) { s.priority = (w >> 7) & 1u; s.index = w & 0x7Fu; }
	else if(type == 9u) { s.priority = (w >> 7) & 1u; s.ratio = (w >> 6) & 1u; s.index = w & 0x3Fu; }
	else if(type == 10u) { s.priority = (w >> 6) & 3u; s.index = w & 0x3Fu; }
	else if(type == 11u) { s.ratio = (w >> 6) & 3u; s.index = w & 0x3Fu; }
	else if(type == 12u) { s.priority = (w >> 7) & 1u; }
	else if(type == 13u) { s.priority = (w >> 7) & 1u; s.ratio = (w >> 6) & 1u; }
	else if(type == 14u) { s.priority = (w >> 6) & 3u; }
	else { s.ratio = (w >> 6) & 3u; }
	// The normal shadow: the color data all 1 but its lowest bit (Figure 14.3, p.257)
	uint shadow = 0xFEu;
	if(type <= 3u || type == 5u) shadow = 0x7FEu;
	else if(type == 4u || type == 6u) shadow = 0x3FEu;
	else if(type == 7u) shadow = 0x1FEu;
	else if(type == 8u) shadow = 0x7Eu;
	else if(type <= 11u) shadow = 0x3Eu;
	s.shadowNormal = s.index == shadow ? 1u : 0u;
	return s;
}

bool spriteCondition(uint spctl, uint priority, bool msb)
{
	uint number = (spctl >> 8) & 7u;
	uint kind = (spctl >> 12) & 3u;
	if(kind == 0u) return priority <= number;
	if(kind == 1u) return priority == number;
	if(kind == 2u) return priority >= number;
	return msb;
}
uint spritePriority(uint run, uint index)
{
	return (param(run + RUN_PRIORITIES) >> (index * 4u)) & 7u;
}
int spriteRatio(uint run, uint index)
{
	return int((param(run + RUN_RATIOS + (index >> 2)) >> ((index & 3u) * 8u)) & 0xFFu);
}

SpriteDot spriteAt(uint run, uint x, uint y)
{
	SpriteDot d;
	d.kind = SPRITE_NONE; d.color = 0u; d.priority = 0u; d.ratio = 0; d.flags = 0u;
	uint w = bankWord(run, x, y, true);
	if(w == 0u) return d;
	uint flags = param(run + RUN_FLAGS);
	uint spctl = param(run + RUN_SPCTL);
	uint type = spctl & 0xFu;
	bool windowOn = (spctl & 0x10u) != 0u;
	bool spccen = (flags & RUNF_SPRITE_CC) != 0u;
	if((flags & RUNF_BANK16) != 0u && (w & 0x8000u) != 0u && (spctl & 0x20u) != 0u)
	{
		if(!(w != 0x8000u || type < 2u || (type < 8u && !windowOn))) return d;
		d.kind = SPRITE_DOT;
		d.color = rgb555(w);
		d.priority = spritePriority(run, 0u);
		d.ratio = spriteRatio(run, 0u);
		d.flags = IMG_RGB | ((spccen && spriteCondition(spctl, d.priority, true)) ? (IMG_CC | IMG_CC_BIT) : 0u);
		return d;
	}
	SpriteWord s = spriteWord(type, w);
	bool msbShadow = s.shadowMsb != 0u && !windowOn;
	if(s.shadowMsb != 0u && windowOn && w == 0x8000u) return d;
	if(s.shadowNormal != 0u || (msbShadow && w == 0x8000u))
	{
		if(s.shadowNormal != 0u || (flags & RUNF_TPSDSL) != 0u)
		{
			d.kind = SPRITE_SHADOW;
			d.priority = spritePriority(run, s.priority);
		}
		return d;
	}
	uint c = cramColor(run, param(run + RUN_SPRITE_COLOR) + s.index);
	d.kind = SPRITE_DOT;
	d.color = c & 0xFFFFFFu;
	d.priority = spritePriority(run, s.priority);
	d.ratio = spriteRatio(run, s.ratio);
	d.flags = ((spccen && spriteCondition(spctl, d.priority, (c >> 31) != 0u)) ? (IMG_CC | IMG_CC_BIT) : 0u) |
		(msbShadow ? IMG_SELF_SHADOW : 0u);
	return d;
}

// ---- A screen's dot ----
// _fetchPixelCell: the dot (x, y) of a character or a bitmap `width` dots wide at `chars`
Dot fetchDot(uint run, uint scr, uint chars, uint x, uint y, uint palette, uint width)
{
	Dot d;
	d.on = 0u; d.color = 0u; d.code = 0u; d.rgb = 0u; d.msb = 0u; d.pr = 0u; d.cc = 0u;
	uint colors = param(scr + SCR_COLORS);
	bool clear = (param(scr + SCR_FLAGS) & SCRF_CODE0_CLEAR) != 0u;
	uint at = y * width + x;
	if(colors <= 2u)
	{
		uint index;
		if(colors == 0u)
		{
			d.code = vram8(chars + (at >> 1));
			if((x & 1u) == 0u) d.code >>= 4;
			d.code &= 0xFu;
			index = palette | d.code;
		}
		else if(colors == 1u)
		{
			d.code = vram8(chars + at);
			index = palette | d.code;
		}
		else
		{
			d.code = vram16(chars + at * 2u);
			index = d.code;
		}
		if(d.code == 0u && clear) return d;
		uint c = cramColor(run, param(scr + SCR_CRAM_OFFSET) + index);
		d.color = c & 0xFFFFFFu;
		d.msb = c >> 31;
		d.on = 1u;
	}
	else if(colors == 3u)
	{
		d.code = vram16(chars + at * 2u);
		if((d.code & 0x8000u) == 0u && clear) return d;
		d.color = rgb555(d.code);
		d.rgb = 1u;
		d.on = 1u;
	}
	else if(colors == 4u)
	{
		uint w = swap32(vram32(((chars + at * 4u) & 0x7FFFFu) >> 2));
		if((w & 0x80000000u) == 0u && clear) return d;
		d.code = w & 0xFFFFu;
		d.color = w & 0xFFFFFFu;
		d.rgb = 1u;
		d.on = 1u;
	}
	return d;
}

// patternName and _pixelOfName: the dot (lx, ly) of its plane under the pattern name t1 (and t2 with two words)
Dot nameDot(uint run, uint scr, bool twoWords, uint t1, uint t2, uint lx, uint ly)
{
	uint flags = param(scr + SCR_FLAGS);
	uint sup = param(scr + SCR_SUPPLEMENT);
	bool sixteen = param(scr + SCR_COLORS) == 0u;
	bool big = (flags & SCRF_CHAR16) != 0u;
	uint chars, palette, flip, pr, cc;
	if(twoWords)
	{
		chars = t2 & 0x7FFFu;
		flip = (t1 >> 14) & 3u;
		pr = (t1 >> 13) & 1u;
		cc = (t1 >> 12) & 1u;
		palette = sixteen ? ((t1 & 0x7Fu) << 4) : ((t1 & 0x70u) << 4);
	}
	else
	{
		pr = (sup >> 9) & 1u;
		cc = (sup >> 8) & 1u;
		palette = sixteen ? (((t1 & 0xF000u) >> 8) | ((sup & 0xE0u) << 3)) : ((t1 & 0x7000u) >> 4);
		if((flags & SCRF_AUX) == 0u)
		{
			flip = (t1 & 0xC00u) >> 10;
			chars = big ? (((t1 & 0x3FFu) << 2) | (sup & 3u) | ((sup & 0x1Cu) << 10)) : ((t1 & 0x3FFu) | ((sup & 0x1Fu) << 10));
		}
		else
		{
			flip = 0u;
			chars = big ? (((t1 & 0xFFFu) << 2) | (sup & 3u) | ((sup & 0x10u) << 10)) : ((t1 & 0xFFFu) | ((sup & 0x1Cu) << 10));
		}
	}
	if((flags & SCRF_VRAM_BIG) == 0u) chars &= 0x3FFFu;
	chars *= 0x20u;

	uint px = lx & 7u;
	uint py = ly & 7u;
	if((flip & 1u) != 0u) px = 7u - px;
	if((flip & 2u) != 0u) py = 7u - py;
	if(big)
	{
		// Four 8x8 cells one after another, left to right and down; the flip changes which one too
		uint cellX = ((lx >> 3) ^ flip) & 1u;
		uint cellY = ((ly >> 3) ^ (flip >> 1)) & 1u;
		py += cellY * 16u + cellX * 8u;
	}
	Dot d = fetchDot(run, scr, chars, px, py, palette, 8u);
	d.pr = pr;
	d.cc = cc;
	return d;
}

// _pixelTile: the dot (x, y) of the map whose plane size is at `size` and planes at `planes`
Dot mapDot(uint run, uint scr, uint size, uint planes, uint x, uint y)
{
	uint flags = param(scr + SCR_FLAGS);
	uint bits = param(size + SIZE_BITS);
	uint shiftX = (bits >> SIZE_PLANE_SHIFT_X) & 0xFu;
	uint shiftY = (bits >> SIZE_PLANE_SHIFT_Y) & 0xFu;
	uint cell = (flags & SCRF_CHAR16) != 0u ? 4u : 3u;
	uint page = 9u - cell;
	uint two = (flags & SCRF_NAME2) != 0u ? 1u : 0u;
	uint plane = (y >> shiftY) * param(scr + SCR_MAP_WIDTH) + (x >> shiftX);
	uint lx = x & ((1u << shiftX) - 1u);
	uint ly = y & ((1u << shiftY) - 1u);
	uint at = param(planes + (plane & (PLANES_MAX - 1u)));
	at += ((((ly >> 9) << (page * 2u)) << (bits & 1u)) + ((lx >> 9) << (page * 2u)) + (((ly & 511u) >> cell) << page) +
		((lx & 511u) >> cell)) << (two + 1u);
	uint t1 = vram16(at);
	uint t2 = 0u;
	if(two != 0u) t2 = vram16(at + 2u);
	return nameDot(run, scr, two != 0u, t1, t2, lx, ly);
}

Dot scrollDot(uint run, uint scr, uint lscr, uint x)
{
	uint mosaic = param(scr + SCR_MOSAIC);
	uint column = mosaic > 1u ? (x / mosaic) * mosaic : x;
	uint sx = uint(int(param(lscr + LSCR_X) + column * param(lscr + LSCR_STEP)) >> 8) & param(scr + SCR_SIZE + SIZE_XMASK);
	uint flags = param(scr + SCR_FLAGS);
	uint table = param(lscr + LSCR_X_TABLE);
	// A cell screen's sum wraps at its map, a bit map's at 1024 (#194; _renderNBG)
	if(table != 0u) sx = (sx + table) & ((flags & SCRF_BITMAP) != 0u ? 0x3FFu : param(scr + SCR_SIZE + SIZE_XMASK));
	uint sy = param(lscr + LSCR_Y);
	uint cells = param(scr + SCR_VCELL);
	if(cells != 0u) sy = (sy + param(cells + (x >> 3))) & 0x1FFu;
	if((flags & SCRF_BITMAP) == 0u) return mapDot(run, scr, scr + SCR_SIZE, scr + SCR_PLANES, sx, sy);
	Dot d = fetchDot(run, scr, param(scr + SCR_CHARACTERS), sx, sy, param(scr + SCR_PALETTE), param(scr + SCR_CELL_WIDTH));
	d.pr = (flags & SCRF_BITMAP_PR) != 0u ? 1u : 0u;
	d.cc = (flags & SCRF_BITMAP_CC) != 0u ? 1u : 0u;
	return d;
}

// ---- Rotation ----
uint coefWord(uint run, uint flags, uint at)
{
	if((flags & ROTF_COEF_CRAM) != 0u) return cram16(run, 0x800u | (at & 0x7FFu));
	return vram16(at);
}
// _coefOfPixel and _readCoef: the parameter's kx, ky and Xp (here in 2^-36 of a dot) at the dot `hcnt`
Coef coefAt(uint run, uint rot, int hcnt)
{
	Coef c;
	uint flags = param(rot + ROT_FLAGS);
	c.msb = 0u;
	c.kx = int(param(rot + ROT_KX));
	c.ky = int(param(rot + ROT_KY));
	uint low = param(rot + ROT_XP);
	c.xp = uint2(low << 16, (param(rot + ROT_XP + 1) << 16) | (low >> 16));
	c.lineColor = 0xFFFFFFFFu;
	if((flags & ROTF_COEF) == 0u) return c;
	int entry = (int(param(rot + ROT_KA)) + int(param(rot + ROT_DKA)) * hcnt) >> 10;
	bool oneWord = (flags & ROTF_COEF_WORD) != 0u;
	uint at = param(rot + ROT_COEF) + uint(entry) * (oneWord ? 2u : 4u);
	uint mode = (flags >> ROTF_MODE_SHIFT) & 3u;
	int v;
	if(oneWord)
	{
		uint w = coefWord(run, flags, at & 0x7FFFEu);
		c.msb = w >> 15;
		v = int(w << 17) >> 17;
		if(mode == 3u) { c.xp = uint2(0u, uint(v) << 2); return c; }     // v / 4
		v = v * 64;                                                      // v / 1024
	}
	else
	{
		at &= 0x7FFFCu;
		uint w = (coefWord(run, flags, at) << 16) | coefWord(run, flags, at + 2u);
		c.msb = w >> 31;
		c.lineColor = (w >> 24) & 0x7Fu;
		if(mode == 3u)
		{
			uint u = w & 0x7FFFFFu;                                      // v / 256, with no sign, as _readCoef has it
			c.xp = uint2(u << 28, u >> 4);
			return c;
		}
		v = int(w << 8) >> 8;                                            // v / 65536
	}
	if(mode != 2u) c.kx = v;
	if(mode != 1u) c.ky = v;
	return c;
}
// floor(k * (sp + d * hcnt) + p): sp in 2^-20, k in 2^-16, p in 2^-36
int rotated(int k, uint2 sp, int d, int hcnt, uint2 p)
{
	uint2 v = round53(mul64(k, add64(sp, mul64(d, wide(hcnt)))));
	return int(round53(add64(v, p)).y) >> 4;
}

struct Turned { Dot dot; uint lnc; uint hasLnc; };
Turned rotationDot(uint run, uint row, uint scr, uint lscr, uint x, uint mask)
{
	Turned t;
	t.dot.on = 0u; t.dot.color = 0u; t.dot.code = 0u; t.dot.rgb = 0u; t.dot.msb = 0u; t.dot.pr = 0u; t.dot.cc = 0u;
	t.lnc = 0u; t.hasLnc = 0u;
	int hcnt = int((param(run + RUN_FLAGS) & RUNF_HCNT_HALF) != 0u ? (x >> 1) : x);
	uint rot = param(lscr + LSCR_ROT_A);
	uint rotB = param(lscr + LSCR_ROT_B);
	Coef c = coefAt(run, rot, hcnt);
	uint useB = c.msb;
	if(param(scr + SCR_ROTATION_MODE) == 2u) useB = shows(param(scr + SCR_WCTL_ROTATION), row, x, mask) ? 0u : 1u;
	if(useB != 0u)
	{
		if(rotB == 0u) return t;
		rot = rotB;
		c = coefAt(run, rot, hcnt);
	}
	if(c.msb != 0u) return t;

	uint flags = param(scr + SCR_FLAGS);
	uint rflags = param(rot + ROT_FLAGS);
	bool bitmap = (flags & SCRF_BITMAP) != 0u;
	uint size = scr + SCR_SIZE + ((useB != 0u && !bitmap) ? uint(SIZE_WORDS) : 0u);
	int xmask = int(param(size + SIZE_XMASK));
	int ymask = int(param(size + SIZE_YMASK));
	uint2 yp = uint2(param(rot + ROT_YP), param(rot + ROT_YP + 1));
	yp = uint2(yp.x << 16, (yp.y << 16) | (yp.x >> 16));
	int px = rotated(c.kx, uint2(param(rot + ROT_XSP), param(rot + ROT_XSP + 1)), int(param(rot + ROT_DX)), hcnt, c.xp);
	int py = rotated(c.ky, uint2(param(rot + ROT_YSP), param(rot + ROT_YSP + 1)), int(param(rot + ROT_DY)), hcnt, yp);

	uint process = (rflags >> ROTF_OVER_SHIFT) & 3u;
	bool outside = px < 0 || px > xmask || py < 0 || py > ymask;
	bool over = false;
	if(process == 0u || (process == 1u && bitmap)) { px &= xmask; py &= ymask; }
	else if(process == 1u) over = outside;
	else if(process == 2u) { if(outside) return t; }
	else if(px < 0 || px > 512 || py < 0 || py > 512) return t;

	if(bitmap)
	{
		t.dot = fetchDot(run, scr, param(scr + SCR_CHARACTERS + (useB != 0u ? 1u : 0u)), uint(px), uint(py),
			param(scr + SCR_PALETTE), param(scr + SCR_CELL_WIDTH));
		t.dot.pr = (flags & SCRF_BITMAP_PR) != 0u ? 1u : 0u;
		t.dot.cc = (flags & SCRF_BITMAP_CC) != 0u ? 1u : 0u;
	}
	else if(over)
	{
		uint bits = param(size + SIZE_BITS);
		t.dot = nameDot(run, scr, false, param(rot + ROT_OVER), 0u,
			uint(px) & ((1u << ((bits >> SIZE_PLANE_SHIFT_X) & 0xFu)) - 1u), uint(py) & ((1u << ((bits >> SIZE_PLANE_SHIFT_Y) & 0xFu)) - 1u));
	}
	else
		t.dot = mapDot(run, scr, size, scr + SCR_PLANES + (useB != 0u ? uint(PLANES_MAX) : 0u), uint(px), uint(py));

	// The line color of the coefficient (#26)
	if((flags & SCRF_LNC) != 0u && (rflags & ROTF_LNC) != 0u && c.lineColor != 0xFFFFFFFFu)
	{
		t.hasLnc = 1u;
		t.lnc = cramColor(run, ((param(row + LINE_LNC_CRAM) & 0x780u) | c.lineColor) & param(run + RUN_LNC_MASK)) & 0xFFFFFFu;
	}
	return t;
}

// A screen's image at a dot, by its window, its priority and its color calculation (_putPixelLayer); owner
// OWNER_EMPTY where it has none
Img screenImage(uint run, uint row, uint n, uint x, uint mask)
{
	Img e;
	e.color = 0u; e.owner = OWNER_EMPTY; e.rank = 0u; e.flags = 0u; e.ratio = 0; e.lnc = 0u;
	uint scr = param(run + RUN_SCREEN_AT + n);
	uint lscr = row + LINE_SCREEN + n * LSCR_WORDS;
	if(!shows(param(scr + SCR_WCTL), row, x, mask)) return e;
	uint flags = param(scr + SCR_FLAGS);
	Turned t;
	if((flags & SCRF_ROTATION) != 0u) t = rotationDot(run, row, scr, lscr, x, mask);
	else { t.dot = scrollDot(run, scr, lscr, x); t.lnc = 0u; t.hasLnc = 0u; }
	if(t.dot.on == 0u) return e;

	uint codes = param(run + RUN_SFCODE) >> ((flags & SCRF_CODE_B) != 0u ? 8u : 0u);
	bool inCode = t.dot.rgb == 0u && ((codes >> ((t.dot.code & 0xFu) >> 1)) & 1u) != 0u;
	uint priority = param(scr + SCR_PRIORITY);
	uint mode = param(scr + SCR_SPECIAL_PRIORITY);
	if(mode == 1u) priority = (priority & 6u) | t.dot.pr;
	else if(mode == 2u) priority = (priority & 6u) | ((t.dot.pr != 0u && inCode) ? 1u : 0u);
	if(priority == 0u && (param(run + RUN_FLAGS) & RUNF_ANY_PRIORITY) == 0u) return e;

	bool windowCc = shows(param(run + RUN_WCTL_CC), row, x, mask);
	bool cc = windowCc && (flags & SCRF_CC) != 0u;
	uint special = param(scr + SCR_SPECIAL_CC);
	if(special == 1u) cc = cc && t.dot.cc != 0u;
	else if(special == 2u) cc = cc && t.dot.cc != 0u && inCode;
	else if(special == 3u) cc = cc && (t.dot.rgb != 0u || t.dot.msb != 0u);

	e.color = t.dot.color;
	e.owner = n;
	e.rank = priority * 8u + param(scr + SCR_ORDER) + 1u;
	e.flags = (cc ? IMG_CC : 0u) | (windowCc ? IMG_WINDOW_CC : 0u) | ((flags & SCRF_CC) != 0u ? IMG_CC_BIT : 0u) |
		(param(scr + SCR_COLORS) >= 3u ? IMG_RGB : 0u) | (t.hasLnc != 0u ? IMG_LNC : 0u);
	e.ratio = int(param(scr + SCR_RATIO));
	e.lnc = t.lnc;
	return e;
}

// ---- The images of a dot into its color (_resolveImages) ----
uint shown(Img e)
{
	if(e.owner == OWNER_EMPTY) return 0u;
	if((e.flags & IMG_SELF_SHADOW) != 0u) return (e.color >> 1) & 0x7F7F7Fu;
	return e.color;
}
int secondRatio(uint run, Img e)
{
	if(e.owner == OWNER_BACK || e.owner == OWNER_EMPTY) return int(param(run + RUN_BACK_RATIO));
	return (e.flags & IMG_WINDOW_CC) != 0u ? e.ratio : SHARE_WHOLE;
}
// Quarters of three colors by their weights
uint quarters(uint a, uint wa, uint b, uint wb, uint c, uint wc)
{
	return ((a >> 2) & 0x3F3F3Fu) * wa + ((b >> 2) & 0x3F3F3Fu) * wb + ((c >> 2) & 0x3F3F3Fu) * wc;
}
uint colorCalc(uint mode, int topRatio, int otherRatio, uint second, uint top)
{
	uint r = 0u;
	int share = mode == 2u ? otherRatio : topRatio;
	if(mode != 1u && share >= SHARE_WHOLE) return top;
#ifdef BROKEN_RULE
	share += 1;                                    // the bench's control: one step off in the color calculation's ratio
#endif
	LOOP for(uint k = 0u; k < 3u; k++)
	{
		int a = int(channel(top, k)), b = int(channel(second, k));
		int v = mode == 1u ? min(a + b, 255) : ((a * share + b * (SHARE_WHOLE - share)) >> 5);
		r |= (uint(v) & 0xFFu) << (k * 8u);
	}
	return r;
}
bool isGradation(uint run, Img e)
{
	if(e.owner >= OWNER_SPRITE) return false;
	return (param(param(run + RUN_SCREEN_AT + e.owner) + SCR_FLAGS) & SCRF_GRADATION) != 0u;
}

// The picture's color at (x, y), R in the low byte
uint composeDot(uint linesFrom, uint x, uint y)
{
	uint row = linesFrom + y * LINE_WORDS;
	uint run = param(row + LINE_RUN);
	if(run == 0u) return 0u;
	uint rflags = param(run + RUN_FLAGS);
	uint mask = 0u;
	if((rflags & RUNF_SPRITE_WINDOW) != 0u && (rflags & RUNF_BANK16) != 0u) mask = bankWord(run, x, y, false) >> 15;

	Img s0, s1, s2, s3;
	s1.color = 0u; s1.owner = OWNER_EMPTY; s1.rank = 0u; s1.flags = 0u; s1.ratio = 0; s1.lnc = 0u;
	s2 = s1; s3 = s1; s0 = s1;
	s0.owner = OWNER_BACK;
	s0.color = param(row + LINE_BACK);
	uint lncOfDot = 0u;

	SpriteDot sprite;
	sprite.kind = SPRITE_NONE; sprite.color = 0u; sprite.priority = 0u; sprite.ratio = 0; sprite.flags = 0u;
	if((rflags & (RUNF_NO_SPRITE | RUNF_DISPLAY_OFF)) == 0u && shows(param(run + RUN_WCTL_SPRITE), row, x, mask))
		sprite = spriteAt(run, x, y);

	// The screens, then the sprite: each goes over the images of its rank or under
	uint screens = param(run + RUN_SCREENS);
	LOOP for(uint n = 0u; n <= screens; n++)
	{
		Img e;
		if(n < screens) e = screenImage(run, row, n, x, mask);
		else
		{
			e = s1;
			e.owner = OWNER_EMPTY;
			if(sprite.kind == SPRITE_DOT && (sprite.priority != 0u || (rflags & RUNF_ANY_PRIORITY) != 0u))
			{
				e.color = sprite.color;
				e.owner = OWNER_SPRITE;
				e.rank = sprite.priority * 8u + 6u;
				e.flags = IMG_WINDOW_CC | sprite.flags;
				e.ratio = sprite.ratio;
				e.lnc = 0u;
			}
		}
		if(e.owner == OWNER_EMPTY) continue;
		// The back screen and an empty place have rank 0, under every screen's
		if(e.rank >= s0.rank) { s3 = s2; s2 = s1; s1 = s0; s0 = e; }
		else if(e.rank >= s1.rank) { s3 = s2; s2 = s1; s1 = e; }
		else if(e.rank >= s2.rank) { s3 = s2; s2 = e; }
		else if(e.rank >= s3.rank) s3 = e;
		else continue;
		if((e.flags & IMG_LNC) != 0u) lncOfDot = e.lnc;
	}

	uint color = s0.color;
	uint priority = 0u;
	bool takesShadow = (rflags & RUNF_BACK_SHADOW) != 0u;
	uint offsetAt = run + RUN_BACK_OFFSET;
	if(s0.owner != OWNER_BACK)
	{
		bool lnc;
		priority = (s0.rank - 1u) >> 3;
		if(s0.owner == OWNER_SPRITE)
		{
			takesShadow = false;
			lnc = (rflags & RUNF_SPRITE_LNC) != 0u;
			offsetAt = run + RUN_SPRITE_OFFSET;
		}
		else
		{
			uint scr = param(run + RUN_SCREEN_AT + s0.owner);
			uint flags = param(scr + SCR_FLAGS);
			takesShadow = (flags & SCRF_SHADOW) != 0u;
			lnc = (flags & SCRF_LNC) != 0u;
			offsetAt = scr + SCR_OFFSET;
		}
		if((s0.flags & IMG_CC) != 0u)
		{
			uint mode = param(run + RUN_CC_MODE);
			uint second;
			int ratio;
			bool gradation = (rflags & RUNF_GRADATION) != 0u;
			bool gradTop = gradation && isGradation(run, s0);
			if(gradTop || (gradation && isGradation(run, s1)))
			{
				// The shaded dot (12.2, p.238): a missing one to the left is the nearest on its right
				uint owner = gradTop ? s0.owner : s1.owner;
				uint d0 = gradTop ? s0.color : s1.color;
				uint d1 = d0, d2 = d0;
				bool on1 = false, on2 = false;
				LOOP for(uint back = 1u; back <= 2u; back++)
				{
					if(x < back) break;
					uint maskLeft = 0u;
					if((rflags & RUNF_SPRITE_WINDOW) != 0u && (rflags & RUNF_BANK16) != 0u) maskLeft = bankWord(run, x - back, y, false) >> 15;
					Img left = screenImage(run, row, owner, x - back, maskLeft);
					if(left.owner == OWNER_EMPTY) continue;
					if(back == 1u) { d1 = left.color; on1 = true; }
					else { d2 = left.color; on2 = true; }
				}
				if(!on2) d2 = d1;
				second = quarters(d2, 1u, d1, 1u, d0, 2u);
				ratio = secondRatio(run, s1);
				if(gradTop) ratio = secondRatio(run, s0);
			}
			else
			{
				uint c0, c1, c2;
				bool cc0, cc1, has1, has2, rgb1, rgb2;
				Img a = s1;
				Img b = s2;
				if(lnc)
				{
					c0 = (s0.flags & IMG_LNC) != 0u ? lncOfDot : param(row + LINE_LNC);
					cc0 = (rflags & RUNF_LNC_CC) != 0u;
					ratio = int(param(run + RUN_LNC_RATIO));
				}
				else
				{
					c0 = shown(s1);
					cc0 = s1.owner < OWNER_EMPTY && (s1.flags & IMG_CC_BIT) != 0u;
					ratio = secondRatio(run, s1);
					a = s2;
					b = s3;
				}
				c1 = shown(a);
				c2 = shown(b);
				has1 = a.owner != OWNER_EMPTY;
				has2 = b.owner != OWNER_EMPTY;
				rgb1 = a.owner == OWNER_BACK || (a.flags & IMG_RGB) != 0u;
				rgb2 = b.owner == OWNER_BACK || (b.flags & IMG_RGB) != 0u;
				cc1 = a.owner < OWNER_EMPTY && (a.flags & IMG_CC_BIT) != 0u;
				second = c0;
				if((rflags & RUNF_EXTENDED) != 0u && cc0 && has1)
				{
					// Table 12.2 (p.238)
					if(param(run + RUN_CRAM_MODE) == 0u) second = quarters(c0, 2u, c1, (lnc && cc1) ? 1u : 2u, 0u, 0u);
					else if(rgb1)
					{
						bool fourth = lnc && cc1 && has2 && rgb2;
						second = quarters(c0, 2u, c1, fourth ? 1u : 2u, c2, fourth ? 1u : 0u);
					}
				}
			}
			color = colorCalc(mode, s0.ratio, ratio, second, color);
		}
	}

	// The color offset (_applyColorOffset), then the shadows (_spriteShadows)
	uint result = 0u;
	bool halve = false;
	if(sprite.kind == SPRITE_SHADOW) halve = sprite.priority != 0u && takesShadow && sprite.priority >= priority;
	else if(sprite.kind == SPRITE_DOT) halve = (sprite.flags & IMG_SELF_SHADOW) != 0u && s0.owner == OWNER_SPRITE;
	LOOP for(uint k = 0u; k < 3u; k++)
	{
		int v = clamp(int(channel(color, k)) + int(param(offsetAt + k)), 0, 255);
		if(halve) v >>= 1;
		result |= uint(v) << (k * 8u);
	}
	return result;
}

#ifdef __METAL_VERSION__
};

kernel void compose(uint3 id [[thread_position_in_grid]], constant Push& push [[buffer(0)]],
	device const uint* vramData [[buffer(1)]], device const uint* bankData [[buffer(2)]],
	device const uint* paramData [[buffer(3)]], texture2d<float, access::write> picture [[texture(0)]])
{
	uint y = push.firstRow + id.y;
	if(id.x >= push.columns || y >= push.endRow) return;
	// A line of another dispatch (frame_plan.cpp, finish)
	if(paramData[push.linesAt + y * LINE_WORDS + LINE_RUN] == 0u) return;
	Composer composer = { vramData, bankData, paramData, push };
	uint c = composer.composeDot(push.linesAt, id.x, y);
	picture.write(float4(float(c & 0xFFu), float((c >> 8) & 0xFFu), float((c >> 16) & 0xFFu), 255.0) / 255.0, uint2(id.x, y));
}
#else
[numthreads(GROUP_W, GROUP_H, 1)]
void compose(uint3 id : SV_DispatchThreadID)
{
	uint y = firstRow + id.y;
	if(id.x >= columns || y >= endRow) return;
	if(param(linesAt + y * LINE_WORDS + LINE_RUN) == 0u) return;   // a line of another dispatch
	uint c = composeDot(linesAt, id.x, y);
	picture[uint2(id.x, y)] = float4(float(c & 0xFFu), float((c >> 8) & 0xFFu), float((c >> 16) & 0xFFu), 255.0) / 255.0;
}
#endif
