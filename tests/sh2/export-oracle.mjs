/**
 *    Name:         export-oracle.mjs
 *    Description:  Exports htmlsaturn's SH-2 oracle (diag/sh2-oracle.mjs) as a plain case file
 *                  for the native SH-2: each case is the instruction, the state before, and the
 *                  value the REFERENCE PSEUDOCODE expects after. The expected values come from the
 *                  pseudocode, never from running the JS, so the file can't carry a JS bug.
 *                  Usage: node export-oracle.mjs <htmlsaturn dir> <out file>
 *    Version:      0.1.0
 *    Created:      16-11-2026
 *    Modified:     16-11-2026
 *    Author:       Sebastian Toyos
 */
import { readFileSync, writeFileSync } from "fs";
import { join } from "path";

const [htmlsaturn, outFile] = process.argv.slice(2);
if(!htmlsaturn || !outFile)
{
	console.error("Usage: node export-oracle.mjs <htmlsaturn dir> <out file>");
	process.exit(1);
}

// The JS SH-2 is loaded ONLY to read the power-on state of a fresh CPU (SR), which the oracle's
// cases start from; nothing is executed.
eval(readFileSync(join(htmlsaturn, "sh2.js"), "utf8") + "\nglobalThis.SH2 = SH2;");
const fresh = new SH2({ readByte: () => 0, readWord: () => 0, readLong: () => 0,
	writeByte: () => {}, writeWord: () => {}, writeLong: () => {} }, "probe");
const SR0 = fresh.sr >>> 0;

// The mask of what each case checks: bits 0-15 the registers, then T, MACL, MACH (32 bits) and
// MACH's low 16 bits only (MAC.L with saturation, where the hardware keeps 16).
const T = 1 << 16, MACL = 1 << 17, MACH = 1 << 18, MACH16 = 1 << 19;

const hex = (v) => ((v >>> 0).toString(16).padStart(8, "0"));
const lines = [];

// One case: op, the state before, the memory to preload, what is expected.
function test(name, op, state, expected, mem)
{
	const r = new Array(16).fill(0);
	if(state.r) for(const k of Object.keys(state.r)) r[+k] = state.r[k] | 0;
	const sr = state.sr !== undefined ? state.sr : SR0;
	const e = new Array(16).fill(0);
	let mask = 0, et = 0, emacl = 0, emach = 0;
	for(const k of Object.keys(expected))
	{
		if(k === "t")          { mask |= T;      et = expected.t; }
		else if(k === "macl")  { mask |= MACL;   emacl = expected.macl | 0; }
		else if(k === "mach")  { mask |= MACH;   emach = expected.mach | 0; }
		else if(k === "mach16"){ mask |= MACH16; emach = expected.mach16 & 0xFFFF; }
		else                   { const i = parseInt(k.slice(1)); mask |= 1 << i; e[i] = expected[k] | 0; }
	}
	const m = mem || [[0, 0], [0, 0]];
	lines.push([hex(op), hex(sr), hex(state.macl | 0), hex(state.mach | 0), ...r.map(hex),
		hex(mask), ...e.map(hex), hex(et), hex(emacl), hex(emach),
		hex(m[0][0]), hex(m[0][1]), hex(m[1][0]), hex(m[1][1]), name.replace(/\s+/g, "_")].join(" "));
}

// ---------------------------------------------------------------------------
// The reference pseudocode, as in htmlsaturn's diag/sh2-oracle.mjs.
// ---------------------------------------------------------------------------
const EDGES = [0, 1, -1, 2, -2, 0x7FFFFFFF, -0x80000000, 0x0000FFFF, -0x10000,
                0x00008000, -0x8000, 0x12345678, -0x12345678, 0x80000000 | 0, 0xFFFF0000 | 0];

for(const x of EDGES) for(const y of EDGES)
{
	const a = x | 0, b = y | 0;
	{
		const s = (a + b) | 0;
		const ovf = (((a < 0) === (b < 0)) && ((s < 0) !== (a < 0))) ? 1 : 0;
		test("ADDV " + a + "," + b, 0x310F, { r: { 0: b, 1: a } }, { r1: s, t: ovf });
	}
	{
		const s = (a - b) | 0;
		const ovf = (((a < 0) !== (b < 0)) && ((s < 0) !== (a < 0))) ? 1 : 0;
		test("SUBV " + a + "," + b, 0x310B, { r: { 0: b, 1: a } }, { r1: s, t: ovf });
	}
	for(const tin of [0, 1])
	{
		const sum = (a >>> 0) + (b >>> 0) + tin;
		test("ADDC " + a + "," + b + " T=" + tin, 0x310E,
			{ r: { 0: b, 1: a }, sr: tin }, { r1: sum | 0, t: sum > 0xFFFFFFFF ? 1 : 0 });
	}
	for(const tin of [0, 1])
	{
		const diff = (a >>> 0) - (b >>> 0) - tin;
		test("SUBC " + a + "," + b + " T=" + tin, 0x310A,
			{ r: { 0: b, 1: a }, sr: tin }, { r1: diff | 0, t: diff < 0 ? 1 : 0 });
	}
	for(const tin of [0, 1])
	{
		const diff = 0 - (a >>> 0) - tin;
		test("NEGC " + a + " T=" + tin, 0x610A, { r: { 0: a }, sr: tin },
			{ r1: diff | 0, t: diff < 0 ? 1 : 0 });
	}
	test("XTRCT " + a + "," + b, 0x210D, { r: { 0: a, 1: b } },
		{ r1: (((a << 16) & 0xFFFF0000) | ((b >>> 16) & 0xFFFF)) | 0 });
	{
		const p = BigInt(a) * BigInt(b);
		const u = BigInt.asUintN(64, p);
		test("DMULS " + a + "," + b, 0x310D, { r: { 0: b, 1: a } },
			{ macl: Number(BigInt.asIntN(32, u & 0xFFFFFFFFn)), mach: Number(BigInt.asIntN(32, u >> 32n)) });
	}
	{
		const p = BigInt(a >>> 0) * BigInt(b >>> 0);
		test("DMULU " + (a>>>0) + "," + (b>>>0), 0x3105, { r: { 0: b, 1: a } },
			{ macl: Number(BigInt.asIntN(32, p & 0xFFFFFFFFn)), mach: Number(BigInt.asIntN(32, p >> 32n)) });
	}
	test("MUL.L " + a + "," + b, 0x0107, { r: { 0: b, 1: a } },
		{ macl: Number(BigInt.asIntN(32, BigInt(a) * BigInt(b) & 0xFFFFFFFFn)) });
	test("CMP/GT " + a + "," + b, 0x3107, { r: { 0: a, 1: b } }, { t: b > a ? 1 : 0 });
	test("CMP/HI " + a + "," + b, 0x3106, { r: { 0: a, 1: b } }, { t: (b >>> 0) > (a >>> 0) ? 1 : 0 });
	test("CMP/GE " + a + "," + b, 0x3103, { r: { 0: a, 1: b } }, { t: b >= a ? 1 : 0 });
	test("CMP/HS " + a + "," + b, 0x3102, { r: { 0: a, 1: b } }, { t: (b >>> 0) >= (a >>> 0) ? 1 : 0 });
	test("SWAP.B " + a, 0x6108, { r: { 0: a } },
		{ r1: ((a & 0xFFFF0000) | ((a & 0xFF) << 8) | ((a >> 8) & 0xFF)) | 0 });
	test("SWAP.W " + a, 0x6109, { r: { 0: a } },
		{ r1: (((a << 16) | ((a >>> 16) & 0xFFFF)) ) | 0 });
	test("EXTS.B " + a, 0x610E, { r: { 0: a } }, { r1: ((a << 24) >> 24) | 0 });
	test("EXTS.W " + a, 0x610F, { r: { 0: a } }, { r1: ((a << 16) >> 16) | 0 });
	test("EXTU.B " + a, 0x610C, { r: { 0: a } }, { r1: a & 0xFF });
	test("EXTU.W " + a, 0x610D, { r: { 0: a } }, { r1: a & 0xFFFF });
	test("DT " + a, 0x4010, { r: { 0: a } }, { r0: (a - 1) | 0, t: ((a - 1) | 0) === 0 ? 1 : 0 });
	for(const tin of [0, 1])
	{
		test("ROTCL " + a + " T=" + tin, 0x4024, { r: { 0: a }, sr: tin },
			{ r0: ((a << 1) | tin) | 0, t: (a >>> 31) & 1 });
		test("ROTCR " + a + " T=" + tin, 0x4025, { r: { 0: a }, sr: tin },
			{ r0: (((a >>> 1) & 0x7FFFFFFF) | (tin << 31)) | 0, t: a & 1 });
	}
	test("SHAR " + a, 0x4021, { r: { 0: a } }, { r0: (a >> 1) | 0, t: a & 1 });
	test("SHLR " + a, 0x4001, { r: { 0: a } }, { r0: (a >>> 1) | 0, t: a & 1 });
	test("SHAL " + a, 0x4020, { r: { 0: a } }, { r0: (a << 1) | 0, t: (a >>> 31) & 1 });
}

// MAC.L @R1+,@R0+ with and without saturation: what already failed once (Touring Car's black car).
for(const s of [0, 1])
	for(const [va, vb, ml, mh] of [
		[2, 3, 0, 0], [-2, 3, 0, 0], [0x7FFFFFFF, 2, 0, 0], [-0x80000000, -1, 0, 0],
		[1, 1, -1, -1], [0x10000, 0x10000, 0, 0], [3, 5, 0x7FFFFFFF, 0],
		[1, 1, 0, 0xFFFF0000 | 0], [1, 1, 0, 0x00010000], [-1, -1, 0, 0xFFFF8000 | 0]])
	{
		const prod = BigInt(va) * BigInt(vb);
		const state = { r: { 0: 0x2000, 1: 0x3000 }, sr: s ? 2 : 0, macl: ml, mach: mh };
		const mem = [[0x2000, va >>> 0], [0x3000, vb >>> 0]];
		const name = "MAC.L S=" + s + " " + va + "*" + vb + " mh=" + (mh >>> 0) + " ml=" + (ml >>> 0);
		if(!s)
		{
			const acc = ((BigInt(mh | 0) << 32n) | BigInt((ml | 0) >>> 0)) + prod;
			const u = BigInt.asUintN(64, acc);
			test(name, 0x001F, state, { macl: Number(BigInt.asIntN(32, u & 0xFFFFFFFFn)),
				mach: Number(BigInt.asIntN(32, u >> 32n)) }, mem);
		}
		else
		{
			// 48-bit accumulator: MACH's low 16 bits SIGN-EXTENDED from bit 15, not the raw 32.
			const mh48 = BigInt(((mh | 0) << 16) >> 16);
			let acc = ((mh48 << 32n) | BigInt((ml | 0) >>> 0)) + prod;
			const MAX = (1n << 47n) - 1n, MIN = -(1n << 47n);
			if(acc > MAX) acc = MAX; else if(acc < MIN) acc = MIN;
			const u = BigInt.asUintN(48, acc);
			test(name, 0x001F, state, { macl: Number(BigInt.asIntN(32, u & 0xFFFFFFFFn)),
				mach16: Number(u >> 32n) & 0xFFFF }, mem);
		}
	}

writeFileSync(outFile, "# SH-2 oracle cases, exported from htmlsaturn's diag/sh2-oracle.mjs\n" + lines.join("\n") + "\n");
console.log(lines.length + " cases -> " + outFile + " (fresh SR = 0x" + SR0.toString(16) + ")");
