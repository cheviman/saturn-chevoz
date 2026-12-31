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
