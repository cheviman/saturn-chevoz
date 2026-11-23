/**
 *    Name:         export-cells.mjs
 *    Description:  Renders VDP2 cell scenes with htmlsaturn and writes them and the frames into a case file
 *                  for tests/vdp2/cells.cpp: 8x8 and 16x16 cells, flipped and not, on NBG0 and RBG0.
 *                  Usage: node export-cells.mjs <htmlsaturn dir> <output file>
 *    Version:      0.1.1
 *    Created:      20-11-2026
 *    Modified:     22-11-2026
 *    Author:       Sebastian Toyos
 */

import { readFileSync, writeFileSync } from "fs";
import { join } from "path";

const dir = process.argv[2];
const out = process.argv[3];
if(!dir || !out)
{
	console.error("Usage: node export-cells.mjs <htmlsaturn dir> <output file>");
	process.exit(1);
}

// bus.js, vdp2.js and vdp1.js are browser scripts (global classes). We load them with eval
// because it is the project's own, trusted code; there is no external input.
eval(readFileSync(join(dir, "bus.js"), "utf8") + "\nglobalThis.Bus=Bus;");
eval(readFileSync(join(dir, "vdp2.js"), "utf8") + "\nglobalThis.VDP2=VDP2;");
eval(readFileSync(join(dir, "vdp1.js"), "utf8") + "\nglobalThis.VDP1=VDP1;");

// VDP2 register offsets (base 0x05F80000 = the chip's 180000H).
const REG = {
	TVMD: 0x00, RAMCTL: 0x0E, BGON: 0x20,
	CYCA0L: 0x10, CYCA0U: 0x12, CYCB0L: 0x18, CYCB0U: 0x1A,
	CHCTLA: 0x28, CHCTLB: 0x2A,
	PNCN0: 0x30, PNCR: 0x38,
	PLSZ: 0x3A, MPOFN: 0x3C, MPOFR: 0x3E,
	MPABN0: 0x40, MPCDN0: 0x42,
	MPABRA: 0x50,
	ZMXIN0: 0x78, ZMYIN0: 0x7C,
	RPMD: 0xB0, KTCTL: 0xB4, RPTAU: 0xBC, RPTAL: 0xBE,
	PRINA: 0xF8, PRIR: 0xFC
};

const VDP2_REGS = 0x05F80000; // the VDP2 registers on the SH-2 bus: the chip's 180000H
const TVMD_DISP_320X224 = 0x8000; // TVMD: DISP bit 15 on, HRESO 0 and VRESO 0: 320x224
const RAMCTL_CRAM_MODE0 = 0x0000; // RAMCTL CRMD 0: CRAM is 1024 RGB555 colours
const CHCTLA_N0CHCN_256 = 0x0010; // CHCTLA bits 6-4 N0CHCN = 1: 256 colours
const CHCTLA_N0CHSZ_2X2 = 0x0001; // CHCTLA bit 0: 2x2 cell size
const CHCTLB_R0CHCN_256 = 0x1000; // CHCTLB bits 14-12 R0CHCN = 1: 256 colours
const CHCTLB_R0CHSZ_2X2 = 0x0100; // CHCTLB bit 8: 2x2 cell size
const PN_TWO_WORDS = 0x0000; // PNCN0 / PNCR bit 15 = 0: 2-word pattern names
const PLSZ_1X1 = 0x0000; // 1x1-page planes, screen-over 0
const MAP_OFFSET_0 = 0x0000; // MPOFN / MPOFR
const ZOOM_1 = 0x0001; // ZMXIN0 / ZMYIN0: integer part 1, the fraction register left at 0
const PRIORITY_7 = 0x0007; // PRINA bits 2-0 for NBG0, PRIR bits 2-0 for RBG0
const BGON_N0 = 0x0101; // N0ON bit 0 + N0TPON bit 8: dot 0 is drawn, not transparent
// NBG0's VRAM reads (#130): VRAM is not split (RAMCTL 0), so the A0 register is VRAM-A's and the B0 register
// VRAM-B's (ST-058-R2 p. 33). The pattern names (0x4000) and the character (0x40) are in VRAM-A: T0 reads the
// pattern name (command 0), T1 and T2 the character (command 4), two for 256 colours at x1 (Tables 3.2, 3.3;
// T1 and T2 are in Table 3.4's range after a T0 read), the rest no access (command 0xF, Table 3.5 p. 40).
// Before #130 the scene left them at 0, every timing a pattern name read: htmlsaturn draws it anyway, the
// native leaves out a screen with no character reads.
const CYC_NBG0_PN_CG_CG = 0x044F; // CYCA0L: T0 N0PN, T1 N0CG, T2 N0CG, T3 none
const CYC_NONE = 0xFFFF; // every timing no access
const BGON_R0 = 0x1010; // R0ON bit 4 + R0TPON bit 12
const RPMD_PARAM_A = 0x0000; // RPMD: parameter A
const KTCTL_NO_COEF = 0x0000; // KTCTL: no coefficient table
const ROT_TABLE = 0x3FF00; // rotation table address
const ROT_ONE = 0x10000; // 1.0 in 16.16
const ROT = { deltaYst: 16, deltaX: 20, A: 28, E: 44, kx: 76, ky: 80 }; // offsets from _readTableRotation, as buildScene
const CHAR_NO = 2; // character number
const CHAR_ADDR = CHAR_NO * 0x20; // a character number counts 32-byte units
const CHAR_BYTES = 256; // a 16x16 cell of 256 colours: four 8x8 sub-cells of 64 bytes
const PN_TABLE = 0x4000; // pattern-name table address
const PN_ENTRIES = 4096; // fills 0x4000-0x7FFF, one 8x8 page of 64x64 two-word entries
const MAP_8X8 = 1; // the map value that puts the table at PN_TABLE: _calcPlaneAddr gives value x 0x4000 for 8x8 cells
const MAP_16X16 = 4; // and x 0x1000 for 16x16 with 2-word pattern names
const MAP_BOTH_BYTES = 0x0101; // a map register names two planes, one per byte (MPABN0: A low, B high): both the same
const CRAM_COLOURS = 256; // number of CRAM entries
const CRAM_BLUE = 0x7C00; // RGB555 blue at its top, ORed with the index: every dot value its own colour, none black
const BLOCK = 32; // bytes per V / K line, the case file's format

const lines = ["# VDP2 cell cases, made with htmlsaturn in " + dir];
let nCases = 0;

for(const layer of ["NBG0", "RBG0"])
{
	for(const size of [8, 16])
	{
		for(let flip = 0; flip < 4; flip++)
		{
			const name = layer + "_" + size + "x" + size + "_" + ["none", "H", "V", "HV"][flip];
			const m = size === 8 ? MAP_8X8 : MAP_16X16;

			const bus = new globalThis.Bus();
			bus.connectCpu({ cycles: 0, requestInterrupt() {} });
			const vdp2 = new globalThis.VDP2(bus);
			const regWrites = [];
			const w = (off, v) => { bus.writeWord(VDP2_REGS + off, v); regWrites.push([off, v]); };
			const vram = bus.vdp2Vram, cram = bus.cram;

			// VRAM: the character at 0x40 (character number 2, x 0x20 bytes), 256 bytes, byte p = p.
			// In a 16x16 cell these are its four 8x8 sub-cells; an 8x8 cell reads the first 64.
			for(let p = 0; p < CHAR_BYTES; p++) vram[CHAR_ADDR + p] = p;

			// Pattern-name table, 0x4000 to 0x7FFF: 4096 two-word entries.
			// word0 = flip << 14 (bit 14 H, bit 15 V; palette 0), word1 = 2 (character number), big-endian.
			// The 4 bytes are [flip << 6, 0, 0, 2].
			for(let i = 0; i < PN_ENTRIES; i++)
			{
				const a = PN_TABLE + i * 4;
				vram[a] = (flip << 6) & 0xFF;
				vram[a + 1] = 0;
				vram[a + 2] = 0;
				vram[a + 3] = CHAR_NO;
			}

			// RBG0: identity rotation table at 0x3FF00, big-endian longs, 0x10000 = 1.0 in 16.16.
			if(layer === "RBG0")
			{
				const eL = (a, v) => {
					vram[a] = (v >>> 24) & 0xFF; vram[a + 1] = (v >>> 16) & 0xFF;
					vram[a + 2] = (v >>> 8) & 0xFF; vram[a + 3] = v & 0xFF;
				};
				eL(ROT_TABLE + ROT.deltaYst, ROT_ONE);   // deltaYst = 1
				eL(ROT_TABLE + ROT.deltaX, ROT_ONE);     // deltaX = 1
				eL(ROT_TABLE + ROT.A, ROT_ONE);          // A = 1
				eL(ROT_TABLE + ROT.E, ROT_ONE);          // E = 1
				eL(ROT_TABLE + ROT.kx, ROT_ONE);         // kx = 1
				eL(ROT_TABLE + ROT.ky, ROT_ONE);         // ky = 1
			}

			// CRAM: 256 entries, entry i at bytes 2i (high) and 2i+1 (low), value 0x7C00 | i (RGB555, mode 0).
			// Every dot value its own colour and none black, so dot 0 differs from the black backdrop.
			for(let i = 0; i < CRAM_COLOURS; i++)
			{
				const v = CRAM_BLUE | i;
				cram[i * 2] = (v >> 8) & 0xFF;
				cram[i * 2 + 1] = v & 0xFF;
			}

			// Registers, in the order the scene makes them.
			w(REG.TVMD, TVMD_DISP_320X224);
			w(REG.RAMCTL, RAMCTL_CRAM_MODE0);

			if(layer === "NBG0")
			{
				w(REG.CHCTLA, CHCTLA_N0CHCN_256 | (size === 16 ? CHCTLA_N0CHSZ_2X2 : 0));
				w(REG.PNCN0, PN_TWO_WORDS);
				w(REG.PLSZ, PLSZ_1X1);
				w(REG.MPOFN, MAP_OFFSET_0);
				w(REG.MPABN0, m * MAP_BOTH_BYTES);
				w(REG.MPCDN0, m * MAP_BOTH_BYTES);
				w(REG.ZMXIN0, ZOOM_1);
				w(REG.ZMYIN0, ZOOM_1);
				w(REG.PRINA, PRIORITY_7);
				w(REG.BGON, BGON_N0);
				w(REG.CYCA0L, CYC_NBG0_PN_CG_CG);
				w(REG.CYCA0U, CYC_NONE);
				w(REG.CYCB0L, CYC_NONE);
				w(REG.CYCB0U, CYC_NONE);
			}
			else
			{
				w(REG.CHCTLB, CHCTLB_R0CHCN_256 | (size === 16 ? CHCTLB_R0CHSZ_2X2 : 0));
				w(REG.PNCR, PN_TWO_WORDS);
				w(REG.PLSZ, PLSZ_1X1);
				w(REG.MPOFR, MAP_OFFSET_0);
				for(let k = 0; k < 8; k++)
					w(REG.MPABRA + k * 2, m * MAP_BOTH_BYTES);
				w(REG.RPMD, RPMD_PARAM_A);
				w(REG.KTCTL, KTCTL_NO_COEF);
				w(REG.RPTAU, (ROT_TABLE >> 1) >>> 16);
				w(REG.RPTAL, (ROT_TABLE >> 1) & 0xFFFF);
				w(REG.PRIR, PRIORITY_7);
				w(REG.BGON, BGON_R0);
			}

			// Render and write the case.
			vdp2.render(vdp2.configFromRegisters());
			lines.push("C " + name);
			for(const [off, v] of regWrites)
				lines.push("R " + off.toString(16) + " " + v.toString(16));

			const block = (arr, addr, tag) => {
				let allZero = true;
				for(let b = 0; b < BLOCK; b++) if(arr[addr + b]) { allZero = false; break; }
				if(allZero) return;
				let hex = "";
				for(let b = 0; b < BLOCK; b++) hex += arr[addr + b].toString(16).padStart(2, "0");
				lines.push(tag + " " + addr.toString(16) + " " + hex);
			};
			for(let a = 0; a < vram.length; a += BLOCK) block(vram, a, "V");
			for(let a = 0; a < cram.length; a += BLOCK) block(cram, a, "K");

			lines.push("F " + vdp2.width + " " + vdp2.height);
			for(let y = 0; y < vdp2.height; y++)
			{
				let hex = "";
				for(let x = 0; x < vdp2.width; x++)
				{
					const o = (y * vdp2.width + x) * 4;
					hex += vdp2.fb[o].toString(16).padStart(2, "0");
					hex += vdp2.fb[o + 1].toString(16).padStart(2, "0");
					hex += vdp2.fb[o + 2].toString(16).padStart(2, "0");
				}
				lines.push("P " + y + " " + hex);
			}
			lines.push("E");
			nCases++;
		}
	}
}

writeFileSync(out, lines.join("\n") + "\n");
console.log("wrote " + out + ": " + nCases + " cases");
