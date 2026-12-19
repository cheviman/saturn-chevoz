/**
 *    Name:         export-dma.mjs
 *    Description:  Runs small SCU DSP programs with htmlsaturn's ScuDspEngine and writes them and the results
 *                  (bus accesses, Data RAM, registers) into a case file for tests/scu/dma.cpp: the hold DMAs
 *                  (DMA05-08, #10), and the non-hold DMAs (DMA01-04) and a program with no DMA as the control.
 *                  Usage: node export-dma.mjs <htmlsaturn dir> <output file>
 *    Version:      0.1.0
 *    Created:      20-11-2026
 *    Modified:     20-11-2026
 *    Author:       Sebastian Toyos
 */

import { readFileSync, writeFileSync } from "fs";
import { join } from "path";

const dir = process.argv[2];
const out = process.argv[3];
if(!dir || !out)
{
	console.error("Usage: node export-dma.mjs <htmlsaturn dir> <output file>");
	process.exit(1);
}

// scu.js is a plain script that defines a global class. We load it with eval
// because it is the project's own, trusted code; there is no external input.
eval(readFileSync(join(dir, "scu.js"), "utf8") + "\nglobalThis.ScuDspEngine=ScuDspEngine;");

// Instruction fields, from scu.js _executeDma, _addDma, _readCounterMd and _executeOthers.
const DMA_OP = 0xC0000000; // bits 31-28 = 0xC, a DMA command
const DMA_HOLD = 1 << 14; // bit 14, hold: RA0 / WA0 put back when done
const DMA_INDIRECT = 1 << 13; // bit 13, the count comes from Data RAM, not the immediate
const DMA_TO_BUS = 1 << 12; // bit 12, Data RAM -> D0 bus (0: D0 bus -> Data RAM)
const DMA_ADD_SHIFT = 15; // bits 17-15, the address step mode (_addDma)
const DMA_RAM_SHIFT = 8; // bits 9-8, the Data RAM bank
const END = 0xF0000000; // bits 31-28 = 0xF, END (bit 27 clear: no interrupt)
const COUNT_MC3 = 7; // an indirect count from MC3: reads the bank 3 word at CT3, then CT3 + 1
const COUNT_M3 = 3; // an indirect count from M3: reads the bank 3 word at CT3, CT3 stays
const BUS_PATTERN = 0x5A5A5A5A; // format.md: a read of a returns (a ^ BUS_PATTERN) >>> 0
const PCP = 0x80; // the Program Control Port offset
const PCP_EX = 0x10000; // the EX bit 16: starts the program at PC 0
const MAX_STEPS = 16; // format.md: the longest program is 3 instructions
const ABUS_BASE = 0x02000000; // the A-Bus CS0 area, where _isABus is true
const WRAMH_BASE = 0x06000000; // WRAM-H, not A-Bus
const WA0_OFFSET = 0x1000; // the writes go 4 KB above the reads, so the two never share an address in the log
const FIRST_COUNT = 4; // the immediate count of the first DMA (and the indirect count in bank 3 word 0)
const NEXT_COUNT = 3; // the immediate count of the second DMA (and the indirect count in bank 3 word 1)
const SRC_TAG = 0xC0DE0000; // bank 2 word i is SRC_TAG | i, what the DMAs to the bus write
const BANKS = 4; // Data RAM banks (scu.js: md[0..3], CT0..CT3)
const BANK_WORDS = 64; // 32-bit words per bank (scu.js: Uint32Array(64))
const FROM_BUS_BANK = 0; // the first DMA from the bus fills bank 0
const NEXT_FROM_BUS_BANK = 1; // the second one fills bank 1, so the two transfers stay apart
const TO_BUS_BANK = 2; // both DMAs to the bus read bank 2 (the second goes on where the first left CT2)
const COUNT_BANK = 3; // the indirect counts (COUNT_MC3, COUNT_M3 name bank 3)

const lines = ["# SCU DSP DMA cases, made with htmlsaturn in " + dir];
let nCases = 0;

const writeCase = (name, program, region) => {
	const base = region === "abus" ? ABUS_BASE : WRAMH_BASE;
	const ra0 = base >>> 2;
	const wa0 = (base + WA0_OFFSET) >>> 2;

	const d = new globalThis.ScuDspEngine();
	const log = [];
	d.connectBus(
		(a) => { const v = (a ^ BUS_PATTERN) >>> 0; log.push(["R", a >>> 0, v]); return v; },
		(a, v) => { log.push(["W", a >>> 0, v >>> 0]); }
	);

	// Set the initial registers.
	d.ra0 = ra0;
	d.wa0 = wa0;
	d.ct[0] = 0;
	d.ct[1] = 0;
	d.ct[2] = 0;
	d.ct[3] = 0;

	// Set the Data RAM banks: what goes to the bus, and the indirect counts. Banks 0 and 1 stay zero (reset).
	for(let i = 0; i < BANK_WORDS; i++)
		d.md[TO_BUS_BANK][i] = (SRC_TAG | i) >>> 0;
	d.md[COUNT_BANK][0] = FIRST_COUNT;
	d.md[COUNT_BANK][1] = NEXT_COUNT;

	// Set the program.
	for(let i = 0; i < program.length; i++)
		d.programRam[i] = program[i];

	// The inputs, written as they were set, before running: the M lines are the banks that are not all zero.
	const bankHex = (b) => {
		let hex = "";
		for(let i = 0; i < BANK_WORDS; i++)
			hex += d.md[b][i].toString(16).padStart(8, "0");
		return hex;
	};
	lines.push("C " + name);
	lines.push("I ra0 " + ra0.toString(16));
	lines.push("I wa0 " + wa0.toString(16));
	lines.push("I ct0 0");
	lines.push("I ct1 0");
	lines.push("I ct2 0");
	lines.push("I ct3 0");
	lines.push("M " + TO_BUS_BANK + " " + bankHex(TO_BUS_BANK));
	lines.push("M " + COUNT_BANK + " " + bankHex(COUNT_BANK));

	// Run the DSP.
	d.writeRegister(PCP, PCP_EX);
	d.execute(MAX_STEPS);

	// P lines: every word of the program, in address order.
	for(let i = 0; i < program.length; i++)
		lines.push("P " + i.toString(16) + " " + program[i].toString(16).padStart(8, "0"));

	// B lines: the bus accesses in order.
	for(const [op, addr, val] of log)
		lines.push("B " + op + " " + addr.toString(16) + " " + val.toString(16));

	// D lines: the final Data RAM banks, 0 to 3.
	for(let b = 0; b < BANKS; b++)
		lines.push("D " + b + " " + bankHex(b));

	// G lines: the final registers, the 24 of the case file's format, in its order.
	lines.push("G pcp " + (d.pcp >>> 0).toString(16));
	lines.push("G pc " + (d.pc >>> 0).toString(16));
	lines.push("G top " + (d.top >>> 0).toString(16));
	lines.push("G lop " + (d.lop >>> 0).toString(16));
	lines.push("G jmpaddr " + (d.jmpaddr >>> 0).toString(16));
	lines.push("G delayed " + (d.delayed ? "1" : "0"));
	lines.push("G dataRamPage " + (d.dataRamPage >>> 0).toString(16));
	lines.push("G dataRamReadAddress " + (d.dataRamReadAddress >>> 0).toString(16));
	lines.push("G ct0 " + (d.ct[0] >>> 0).toString(16));
	lines.push("G ct1 " + (d.ct[1] >>> 0).toString(16));
	lines.push("G ct2 " + (d.ct[2] >>> 0).toString(16));
	lines.push("G ct3 " + (d.ct[3] >>> 0).toString(16));
	lines.push("G rx " + (d.rx >>> 0).toString(16));
	lines.push("G ry " + (d.ry >>> 0).toString(16));
	lines.push("G ac " + BigInt.asUintN(48, d.ac).toString(16));
	lines.push("G p " + BigInt.asUintN(48, d.p).toString(16));
	lines.push("G alu " + BigInt.asUintN(48, d.alu).toString(16));
	lines.push("G mul " + BigInt.asUintN(48, d.mul).toString(16));
	lines.push("G incflg0 " + (d.incFlg[0] ? "1" : "0"));
	lines.push("G incflg1 " + (d.incFlg[1] ? "1" : "0"));
	lines.push("G incflg2 " + (d.incFlg[2] ? "1" : "0"));
	lines.push("G incflg3 " + (d.incFlg[3] ? "1" : "0"));
	lines.push("G ra0 " + (d.ra0 >>> 0).toString(16));
	lines.push("G wa0 " + (d.wa0 >>> 0).toString(16));

	lines.push("E");
	nCases++;
};

// Case 1: none, the control that runs nothing.
writeCase("none", [END], "wramh");

// Cases 2-33: for type 1..8, for region abus/wramh, for add 1/2.
for(let type = 1; type <= 8; type++)
{
	for(const region of ["abus", "wramh"])
	{
		for(const add of [1, 2])
		{
			const name = "DMA0" + type + "_" + region + "_add" + add;
			const toBus = (type === 2 || type === 4 || type === 6 || type === 8);
			const indirect = (type === 3 || type === 4 || type === 7 || type === 8);
			const hold = (type >= 5);

			// Word 0: the case's DMA.
			const w0 = (DMA_OP | (hold ? DMA_HOLD : 0) | (indirect ? DMA_INDIRECT : 0) | (toBus ? DMA_TO_BUS : 0)
				| (add << DMA_ADD_SHIFT) | ((toBus ? TO_BUS_BANK : FROM_BUS_BANK) << DMA_RAM_SHIFT)
				| (indirect ? COUNT_MC3 : FIRST_COUNT)) >>> 0;

			// Word 1: the same DMA without hold, which shows where the first one left RA0 / WA0.
			const w1 = (DMA_OP | (indirect ? DMA_INDIRECT : 0) | (toBus ? DMA_TO_BUS : 0)
				| (add << DMA_ADD_SHIFT) | ((toBus ? TO_BUS_BANK : NEXT_FROM_BUS_BANK) << DMA_RAM_SHIFT)
				| (indirect ? COUNT_M3 : NEXT_COUNT)) >>> 0;

			// Word 2: END.
			const program = [w0, w1, END];

			writeCase(name, program, region);
		}
	}
}

writeFileSync(out, lines.join("\n") + "\n");
console.log("wrote " + out + ": " + nCases + " cases");
