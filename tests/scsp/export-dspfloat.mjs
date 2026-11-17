/**
 *    Name:         export-dspfloat.mjs
 *    Description:  The SCSP DSP's float conversions as htmlsaturn computes them, for tests/scsp/dspfloat.cpp:
 *                  dspFloatAInteger for all 65,536 inputs, and integerADspFloat for all 2^24 inputs as one
 *                  FNV-1a hash per block of 65,536 (the whole table would be 32 MB).
 *                  Usage: node export-dspfloat.mjs <htmlsaturn dir> <output file>
 *    Version:      0.1.0
 *    Created:      17-11-2026
 *    Modified:     17-11-2026
 *    Author:       Sebastian Toyos
 */

import { readFileSync, writeFileSync } from "fs";
import { join } from "path";

const dir = process.argv[2];
const out = process.argv[3];
if(!dir || !out)
{
	console.error("Usage: node export-dspfloat.mjs <htmlsaturn dir> <output file>");
	process.exit(1);
}

// scsp.js is a plain script: its two module-level functions, taken as they are, not copied
const src = readFileSync(join(dir, "scsp.js"), "utf8");
const { dspFloatAInteger, integerADspFloat } = new Function(src + "\nreturn { dspFloatAInteger, integerADspFloat };")();

const lines = ["# dspFloatAInteger: input output (hex)"];
for(let v = 0; v < 0x10000; v++)
	lines.push("F " + v.toString(16) + " " + (dspFloatAInteger(v) >>> 0).toString(16));

// the same FNV-1a 32 as tests/scsp/dspfloat.cpp, over the 16-bit results in order
lines.push("# integerADspFloat: block (inputs block*65536 ..) and the hash of its results");
for(let b = 0; b < 256; b++)
{
	let h = 0x811C9DC5;
	for(let i = 0; i < 0x10000; i++)
	{
		const r = integerADspFloat(b * 0x10000 + i) & 0xFFFF;
		h = Math.imul(h ^ (r & 0xFF), 0x01000193) >>> 0;
		h = Math.imul(h ^ (r >>> 8), 0x01000193) >>> 0;
	}
	lines.push("I " + b.toString(16) + " " + h.toString(16));
}
writeFileSync(out, lines.join("\n") + "\n");
console.log("wrote " + out);
