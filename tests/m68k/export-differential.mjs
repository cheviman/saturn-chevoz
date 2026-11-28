/**
 *    Name:         export-differential.mjs
 *    Description:  Differential cases for the native 68000: every 16-bit opcode, run for one step on
 *                  htmlsaturn's 68000 core from N seeded random states, with the state before and after
 *                  and every memory write. The native side rebuilds the same states and compares the
 *                  output against this JS reference.
 *                  Usage: node export-differential.mjs <htmlsaturn dir> <out file> [cases per opcode, default 4] [seed, default 1]
 *    Version:      0.2.0
 *    Created:      17-11-2026
 *    Modified:     28-11-2026
 *    Author:       Sebastian Toyos
 */
import { readFileSync, createWriteStream } from "fs";
import { join } from "path";

const [htmlsaturn, outFile, nStr, seedStr] = process.argv.slice(2);
if(!htmlsaturn || !outFile)
{
	console.error("Usage: node export-differential.mjs <htmlsaturn dir> <out file> [cases per opcode, default 4] [seed, default 1]");
	process.exit(1);
}
const N = nStr ? parseInt(nStr, 10) : 4;
const SEED = seedStr ? (parseInt(seedStr, 10) >>> 0) : 1;

// The JS core's two faults against the 68000, mended in the copy this script runs (#222): htmlsaturn
// stays as it is, and the native core is fixed to the hardware.
// - The address error frame's access address. The 68000 stacks the full 32-bit address, top byte
//   included (docs/decisions.md, #222). ldEA and stEA mask it to 24 bits before exception3, but
//   `ea.a > 0xffffff` is false when ea.a is a negative int: the frame kept the top byte when the address
//   came out negative and lost it otherwise. The copy hands exception3 the address as it was.
// - A bus or address error while taking the trace exception escaped runCode. Only reset, bus error and
//   address error halt when they fail (M68000UM 6.3.9.1 p.6-16, 6.3.10 p.6-19), so it is taken as that
//   exception, and one inside that is a double bus fault: the catch runCode already has for the
//   instruction.
// Each mend checks how many places it changed, so a different htmlsaturn stops here instead of
// writing cases against a core no one read.
function mendOracle(src)
{
	const mend = (re, to, expected, what) =>
	{
		const n = (src.match(re) || []).length;
		if(n !== expected) throw new Error(`export-differential: ${what}: ${n} places in estyjs-processor.js, ${expected} expected`);
		src = src.replace(re, to);
	};
	mend(/if \(ea\.a > 0xffffff\) \{/g, "var accessAddress = ea.a; if (ea.a > 0xffffff) {", 4, "the 24-bit mask in ldEA/stEA");
	mend(/exception3\(ea\.a, 1\);/g, "exception3(accessAddress, 1);", 4, "exception3 in ldEA/stEA");
	mend(/if \(SPCFLAG_DOTRACE\) exception\(9\);/g,
		"if (SPCFLAG_DOTRACE) { try { exception(9); } catch (eTrace) { if (!(eTrace instanceof Exception23)) throw eTrace; " +
		"try { exception(eTrace.num); } catch (e2) { if (e2 instanceof Exception23) throw new Error('double address/bus-error'); throw e2; } } }",
		1, "the trace exception in runCode");
	return src;
}

// Load the JS core
globalThis.EstyJs = {};
eval(mendOracle(readFileSync(join(htmlsaturn, "vendor", "estyjs-processor.js"), "utf8")));

// Minimal sprintf if missing
if(typeof globalThis.sprintf !== "function")
{
	globalThis.sprintf = function(fmt, ...args)
	{
		let i = 0;
		let out = "";
		while(i < fmt.length)
		{
			if(fmt[i] !== '%') { out += fmt[i++]; continue; }
			let j = i + 1;
			let pad = 0;
			if(j < fmt.length && fmt[j] === '0')
			{
				while(j < fmt.length && fmt[j] >= '0' && fmt[j] <= '9') pad = pad * 10 + (fmt[j++] - '0');
			}
			if(j >= fmt.length || "dxsc%".indexOf(fmt[j]) === -1) { out += fmt[i++]; continue; }
			let ty = fmt[j];
			i = j + 1;
			if(ty === '%') { out += '%'; continue; }
			let v = args.shift();
			let s = "";
			if(ty === 'd') s = (v | 0).toString();
			else if(ty === 'x') s = (v >>> 0).toString(16);
			else if(ty === 's') s = String(v);
			else if(ty === 'c') s = String.fromCharCode(v | 0);
			while(s.length < pad) s = "0" + s;
			out += s;
		}
		return out;
	};
}

// PRNG: xorshift32
function prng(seed)
{
	let s = (seed >>> 0) || 1;
	return () =>
	{
		s ^= s << 13; s >>>= 0;
		s ^= s >>> 17;
		s ^= s << 5; s >>>= 0;
		return s;
	};
}

const hex = (v) => ((v >>> 0).toString(16).padStart(8, "0"));

// Test Memory
const memMap = new Map();
let writes = [];

const memory = {
	readByte: (a) =>
	{
		a &= 0xFFFFFF;
		if(memMap.has(a)) return memMap.get(a);
		// Deterministic pseudo-random byte: ((a * 2654435761) >>> 24) & 0xFF
		let p = Math.imul(a, 2654435761);
		return (p >>> 24) & 0xFF;
	},
	readWord: (a) =>
	{
		a &= 0xFFFFFF;
		return (memory.readByte(a) << 8) | memory.readByte(a + 1);
	},
	readLong: (a) =>
	{
		a &= 0xFFFFFF;
		return ((memory.readByte(a) << 24) | (memory.readByte(a + 1) << 16) | (memory.readByte(a + 2) << 8) | memory.readByte(a + 3)) >>> 0;   // unsigned, as m68k.js
	},
	writeByte: (a, v) =>
	{
		a &= 0xFFFFFF;
		v &= 0xFF;
		memMap.set(a, v);
		writes.push("W1:" + a.toString(16).padStart(6, "0") + "=" + v.toString(16).padStart(2, "0"));
	},
	writeWord: (a, v) =>
	{
		a &= 0xFFFFFF;
		v &= 0xFFFF;
		memMap.set(a, v >> 8);
		memMap.set((a + 1) & 0xFFFFFF, v & 0xFF);
		writes.push("W2:" + a.toString(16).padStart(6, "0") + "=" + v.toString(16).padStart(4, "0"));
	},
	writeLong: (a, v) =>
	{
		a &= 0xFFFFFF;
		v >>>= 0;
		memMap.set(a, v >>> 24);
		memMap.set((a + 1) & 0xFFFFFF, (v >>> 16) & 0xFF);
		memMap.set((a + 2) & 0xFFFFFF, (v >>> 8) & 0xFF);
		memMap.set((a + 3) & 0xFFFFFF, v & 0xFF);
		writes.push("W4:" + a.toString(16).padStart(6, "0") + "=" + v.toString(16).padStart(8, "0"));
	}
};

const mfp = {
	doInterrupts: () => 0,
	getInterrupt: () => 30,
	timerCycles: () => {}
};

const bug = {
	say: () => {},
	col: () => {},
	info: () => {}
};

const cpu = EstyJs.Processor({ memory, mfp, bug });
cpu.setup();

const out = createWriteStream(outFile);
out.write("# 68000 differential cases from htmlsaturn: cases=" + N + " seed=" + SEED + "\n");
let count = 0;
const t0 = Date.now();

for(let op = 0; op < 0x10000; op++)
{
	for(let k = 0; k < N; k++)
	{
		// PRNG state
		const next = prng(Math.imul(((op << 8) ^ k ^ SEED) >>> 0, 0x85EBCA6B));
		
		const d = new Array(8);
		const a = new Array(8);
		for(let i = 0; i < 8; i++)
		{
			d[i] = next() | 0;
			a[i] = next() | 0;
		}
		
		// pc random EVEN in 0x001000..0xFFF000
		// Range size: 0xFFF000 - 0x001000 = 0xFFE000
		// Even numbers count: 0x7FF000
		let pc = 0x001000 + (next() % 0x7FF000) * 2;
		
		// sr
		// bit 13 (S) set in half the cases (k % 2 == 0 ? 1 : 0)
		// T bit (15) always 0
		// intmask random 0-7
		// CCR random 5 bits
		let s = (k % 2 === 0) ? 1 : 0;
		let t = 0;
		let intmask = next() & 0x7;
		let ccr = next() & 0x1F;
		let sr = (t << 15) | (s << 13) | (intmask << 8) | ccr;
		
		// othersp random 32-bit even
		let othersp = next() & 0xFFFFFFFE;
		
		// Clear memory map and write log
		memMap.clear();
		writes = [];
		
		// Place opcode at pc (as two written bytes, NOT logged)
		memMap.set(pc & 0xFFFFFF, op >> 8);
		memMap.set((pc + 1) & 0xFFFFFF, op & 0xFF);
		
		// Set snapshot
		cpu.setSnapshotRegs({
			pc: pc,
			sr: sr,
			regs: [...d, ...a],
			othersp: othersp
		});
		
		// Ensure not stopped
		let regs = cpu.getRegs();
		regs.stopped = false;
		
		// Run EXACTLY ONE instruction
		let before = cpu.getRowCycleCount();
		cpu.setRowCycles(before + 1);
		
		let outcome = "OK";
		try
		{
			cpu.runCode();
		}
		catch(e)
		{
			// An Exception23 has no message (its prototype is a bare Error): it is written as the native writes it,
			// "Exception23 <num>", where before it came out as a bare "X:" no native outcome could match.
			const what = (e && e.message) ? e.message : (e && typeof e.num === "number") ? "Exception23 " + e.num : String(e);
			outcome = "X:" + what.replace(/\s+/g, "_");   // one token: the line is split on spaces
		}
		
		let after = cpu.getRowCycleCount();
		// runCode adds the instruction's cycles to tot_cycles (= before) and subtracts before + 1:
		// after = cycles - 1.
		const cycles = after + 1;

		// Read regs
		regs = cpu.getRegs();
		
		// Build output line
		// Input: op, pc, sr, othersp, d0..d7, a0..a7
		// Output: outcome, pc, sr, usp, isp, stopped, d0..d7, a0..a7, cycles, writes
		
		let outSr = (regs.t ? 1 : 0) << 15 | (regs.s ? 1 : 0) << 13 | (regs.intmask << 8) | 
			((regs.x ? 1 : 0) << 4) | ((regs.n ? 1 : 0) << 3) | ((regs.z ? 1 : 0) << 2) | 
			((regs.v ? 1 : 0) << 1) | (regs.c ? 1 : 0);
			
		let stopped = regs.stopped ? 1 : 0;
		
		let parts = [
			op.toString(16).padStart(4, "0"),
			hex(pc),
			hex(sr),
			hex(othersp),
			...d.map(hex),
			...a.map(hex),
			"=>",
			outcome,
			hex(regs.pc),
			hex(outSr),
			hex(regs.usp),
			hex(regs.isp),
			stopped.toString(),
			...Array.from(regs.d, hex),   // typed arrays: .map would turn the strings back into numbers
			...Array.from(regs.a, hex),
			cycles.toString(),
			writes.length > 0 ? writes.join(",") : "-"
		];
		
		out.write(parts.join(" ") + "\n");
		count++;
	}
}

out.end(() => console.log(count + " cases -> " + outFile + " in " + ((Date.now() - t0) / 1000).toFixed(1) + " s"));
