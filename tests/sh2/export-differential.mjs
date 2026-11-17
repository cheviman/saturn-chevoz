/**
 *    Name:         export-differential.mjs
 *    Description:  Differential cases for the native SH-2: every 16-bit opcode, run for one step on
 *                  htmlsaturn's SH-2 from N seeded random states, with the state before and after
 *                  and every memory write. The oracle checks ~30 instructions against their
 *                  pseudocode; this checks the other ~200 against the JS, which is the reference
 *                  until each one has its own oracle.
 *                  Usage: node export-differential.mjs <htmlsaturn dir> <out file> [states, default 4] [seed, default 1]
 *    Version:      0.1.0
 *    Created:      16-11-2026
 *    Modified:     16-11-2026
 *    Author:       Sebastian Toyos
 *
 *    THE NATIVE SIDE REBUILDS THE SAME STATES, so the file doesn't carry 1 MB of RAM per case:
 *      - PRNG: xorshift32. next(): s ^= s << 13; s ^= s >>> 17; s ^= s << 5; return s >>> 0.
 *      - RAM for state n (0..N-1): a PRNG seeded with (seed + n) * 0x9E3779B1 (| 1 if it is 0)
 *        fills the 1 MB byte by byte, from address 0 up: RAM[i] = next() & 0xFF.
 *      - Registers for (opcode, n): a PRNG seeded with ((opcode << 8) ^ n ^ seed) * 0x85EBCA6B
 *        (| 1 if it is 0) gives, in this order: r0..r15, sr, gbr, vbr, pr, macl, mach.
 *        Address-like ones (r, gbr, vbr, pr) are (next() & 0x000FFFFC) | 0x10000, inside RAM;
 *        sr is next() & 0x3F3; macl and mach the raw value.
 *      - pc = 0x1000, the opcode at 0x1000 and NOP (0x0009) at 0x1002.
 *      - After each case the RAM is put back (the writes are undone), so state n's RAM is the
 *        same for every opcode.
 */
import { readFileSync, createWriteStream } from "fs";
import { join } from "path";

const [htmlsaturn, outFile, nStr, seedStr] = process.argv.slice(2);
if(!htmlsaturn || !outFile)
{
	console.error("Usage: node export-differential.mjs <htmlsaturn dir> <out file> [states, default 4] [seed, default 1]");
	process.exit(1);
}
const N = nStr ? parseInt(nStr, 10) : 4;
const SEED = seedStr ? (parseInt(seedStr, 10) >>> 0) : 1;

// Loads htmlsaturn's own sh2.js from the given folder (the same way its diag/ probes do).
eval(readFileSync(join(htmlsaturn, "sh2.js"), "utf8") + "\nglobalThis.SH2 = SH2;");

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

const RAM = new Uint8Array(0x100000);
let undo = [];   // [addr, old byte] to put the RAM back after each case
let writes = [];
const put = (a, v) => { undo.push([a, RAM[a]]); RAM[a] = v & 0xFF; };
const bus = {
	readByte:  (a) => RAM[a & 0xFFFFF],
	readWord:  (a) => ((RAM[a & 0xFFFFF] << 8) | RAM[(a + 1) & 0xFFFFF]) & 0xFFFF,
	readLong:  (a) => (((RAM[a & 0xFFFFF] << 24) | (RAM[(a + 1) & 0xFFFFF] << 16) |
	                    (RAM[(a + 2) & 0xFFFFF] << 8) | RAM[(a + 3) & 0xFFFFF]) >>> 0),
	writeByte: (a, v) => { writes.push([a >>> 0, 1, v & 0xFF]); put(a & 0xFFFFF, v); },
	writeWord: (a, v) => { writes.push([a >>> 0, 2, v & 0xFFFF]); put(a & 0xFFFFF, v >> 8); put((a + 1) & 0xFFFFF, v); },
	writeLong: (a, v) => { writes.push([a >>> 0, 4, v >>> 0]); put(a & 0xFFFFF, v >>> 24); put((a + 1) & 0xFFFFF, v >>> 16);
	                       put((a + 2) & 0xFFFFF, v >>> 8); put((a + 3) & 0xFFFFF, v); },
	markReadTemp: () => {},
	_markReadTemp: () => {},
};

const out = createWriteStream(outFile);
out.write("# SH-2 differential cases from htmlsaturn: states=" + N + " seed=" + SEED + "\n");
let count = 0, skipped = 0;
const t0 = Date.now();

for(let n = 0; n < N; n++)
{
	const fill = prng(Math.imul(SEED + n, 0x9E3779B1));
	for(let i = 0; i < RAM.length; i++) RAM[i] = fill() & 0xFF;
	const op0 = [RAM[0x1000], RAM[0x1001], RAM[0x1002], RAM[0x1003]];

	for(let op = 0; op < 0x10000; op++)
	{
		const next = prng(Math.imul(((op << 8) ^ n ^ SEED) >>> 0, 0x85EBCA6B));
		const cpu = new SH2(bus, "test");
		cpu.pc = 0x1000;
		for(let i = 0; i < 16; i++) cpu.r[i] = (next() & 0x000FFFFC) | 0x10000;
		cpu.sr = next() & 0x3F3;
		cpu.gbr = (next() & 0x000FFFFC) | 0x10000;
		cpu.vbr = (next() & 0x000FFFFC) | 0x10000;
		cpu.pr = (next() & 0x000FFFFC) | 0x10000;
		cpu.macl = next() | 0;
		cpu.mach = next() | 0;
		RAM[0x1000] = op >> 8; RAM[0x1001] = op & 0xFF;
		RAM[0x1002] = 0x00; RAM[0x1003] = 0x09;   // NOP in case there is a delay slot
		const c0 = cpu.cycles;
		undo = []; writes = [];

		let ok = true;
		try { cpu.step(); } catch(e) { ok = false; }
		if(ok && cpu.halted) ok = false;

		if(ok)
		{
			const parts = [hex(op), String(n),
				...[...cpu.r].map(hex), hex(cpu.sr), hex(cpu.gbr), hex(cpu.vbr), hex(cpu.pr),
				hex(cpu.macl), hex(cpu.mach), hex(cpu.pc), String(cpu.cycles - c0), String(writes.length)];
			for(const [a, sz, v] of writes) parts.push(hex(a), String(sz), hex(v));
			out.write(parts.join(" ") + "\n");
			count++;
		}
		else
			skipped++;

		// Put the RAM back: undo the writes newest first, then the opcode area.
		for(let i = undo.length - 1; i >= 0; i--) RAM[undo[i][0]] = undo[i][1];
		RAM[0x1000] = op0[0]; RAM[0x1001] = op0[1]; RAM[0x1002] = op0[2]; RAM[0x1003] = op0[3];
	}
}

out.end(() => console.log(count + " cases (" + skipped + " skipped: illegal or halted) -> " + outFile +
	" in " + ((Date.now() - t0) / 1000).toFixed(1) + " s"));
