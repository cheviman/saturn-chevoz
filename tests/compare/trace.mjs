/**
 *    Name:         trace.mjs
 *    Description:  Per-frame state of htmlsaturn's headless (SH-2 PCs and cycles, hashes of WRAM, VDP2
 *                  VRAM, VDP1 VRAM and sound RAM, RTC clock, the SCSP's output of the frame): the JS side of the frame-by-frame comparison with saturn_headless --trace.
 *                  Usage: node trace.mjs <htmlsaturn dir> <game folder or .cue> <frames> <bios file> [dumpFrame] [--events=F0-F1]
 *    Version:      0.4.0
 *    Created:      17-11-2026
 *    Modified:     22-11-2026
 *    Author:       Sebastian Toyos
 */

import { pathToFileURL } from "url";
import { readFileSync, writeFileSync } from "fs";
import { basename, join } from "path";

const dir = process.argv[2];
const game = process.argv[3];
const frames = parseInt(process.argv[4], 10);
const biosFile = process.argv[5];
const dumpFrame = process.argv[6] !== undefined && !process.argv[6].startsWith("-") ? parseInt(process.argv[6], 10) : -1;   // optional: write the five hashed blocks at that frame
// --events=F0-F1 (#134): inside those frames, one "ev" line per chip register access and per interrupt the
// master takes, with its PC and cycles (saturn_headless --trace --events=F0-F1 prints the same)
const evArg = process.argv.slice(6).map((a) => /^--events=(\d+)-(\d+)$/.exec(a)).find((m) => m);
const eventFrom = evArg ? parseInt(evArg[1], 10) : -1;
const eventTo = evArg ? parseInt(evArg[2], 10) : -1;

if(!dir || !game || !frames || !biosFile)
{
	console.error("Usage: node trace.mjs <htmlsaturn dir> <game folder or .cue> <frames> <bios file>");
	process.exit(1);
}

const H = await import(pathToFileURL(join(dir, "headless.mjs")).href);

function fnv1a(data)
{
	let h = 0x811C9DC5;
	for(let i = 0; i < data.length; i++)
	{
		h ^= data[i];                       // FNV-1a: xor, then multiply
		h = Math.imul(h, 0x01000193);
	}
	return "0x" + (h >>> 0).toString(16).padStart(8, "0");
}

const hex8 = (v) => "0x" + (v >>> 0).toString(16).padStart(8, "0");

// The SCSP's output of the frame (#105): everything the engine's ring holds, drained every frame so the ring never
// overwrites itself, hashed with diag/audio-hash.mjs's mix (FNV-1a over each float's 32 bits, left then right).
// saturn_headless --trace prints the same as an= and au=.
const floatView = new Float32Array(1);
const floatBits = new Uint32Array(floatView.buffer);
function drainAudio(engine)
{
	const n = engine ? engine.count : 0;
	const left = new Float32Array(n), right = new Float32Array(n);
	if(n) engine.readAudio(left, right, n);
	let h = 2166136261 >>> 0;
	const mix = (f) => { floatView[0] = f; h ^= floatBits[0]; h = Math.imul(h, 16777619) >>> 0; };
	for(let i = 0; i < n; i++) { mix(left[i]); mix(right[i]); }
	return `an=${n} au=${hex8(h)}`;
}

const biosBytes = new Uint8Array(readFileSync(biosFile));
H.applyBios(basename(biosFile), biosBytes);
H.loadDiscFromCue(game);

for(let f = 0; f < frames; f++)
{
	H.bus.traceEvents = H.cpu.traceEvents = f >= eventFrom && f <= eventTo;
	H.runFrame();
	const { bus, cpu, cpuSlave } = H;
	const audio = drainAudio(bus.scspEngine);
	console.log(
		`f=${f} m=${hex8(cpu.pc)} mc=${cpu.cycles} s=${hex8(cpuSlave.pc)} sc=${cpuSlave.cycles} sh=${bus.smpcSlaveOn ? 1 : 0} ` +   // sc: the slave's cycles (#118)
		`wl=${fnv1a(bus.wramLow)} wh=${fnv1a(bus.wramHigh)} vr=${fnv1a(bus.vdp2Vram)} v1=${fnv1a(bus.vdp1Vram)} sr=${fnv1a(bus.soundRam)} rt=${String(bus.rtcMs)}` // clock for frame-by-frame comparison (#66)
		+ ` ${audio}`   // the frame's samples and their hash (#105)
	);
	if(f === dumpFrame)
		for(const [n, m] of [["wl", bus.wramLow], ["wh", bus.wramHigh], ["vr", bus.vdp2Vram], ["v1", bus.vdp1Vram], ["sr", bus.soundRam]])
			writeFileSync(n + "_js_" + f + ".bin", m);
}
