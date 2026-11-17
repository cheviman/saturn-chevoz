/**
 *    Name:         watch.mjs
 *    Description:  Logs every write the htmlsaturn headless does to one address (master PC, size, value, frame),
 *                  to find who writes a byte the native trace reports as different.
 *                  Usage: node watch.mjs <htmlsaturn dir> <game folder or .cue> <frames> <bios file> <address hex>
 *    Version:      0.1.0
 *    Created:      17-11-2026
 *    Modified:     17-11-2026
 *    Author:       Sebastian Toyos
 */

import { pathToFileURL } from "url";
import { readFileSync } from "fs";
import { basename, join } from "path";

const [dir, game, framesArg, biosFile, addrArg] = process.argv.slice(2);
if(!dir || !game || !framesArg || !biosFile || !addrArg)
{
	console.error("Usage: node watch.mjs <htmlsaturn dir> <game folder or .cue> <frames> <bios file> <address hex>");
	process.exit(1);
}
const watch = parseInt(addrArg, 16) >>> 0;
const H = await import(pathToFileURL(join(dir, "headless.mjs")).href);
const hex = (v, w) => "0x" + (v >>> 0).toString(16).padStart(w, "0");

let frame = -1;
// the bus is one object for the whole run: wrap its writes once
const bus = H.bus;
for(const [name, size] of [["writeByte", 1], ["writeWord", 2], ["writeLong", 4]])
{
	const orig = bus[name].bind(bus);
	bus[name] = (a, v) => {
		const lo = (a >>> 0) & 0x0FFFFFFF, w = watch & 0x0FFFFFFF;
		if(w >= lo && w < lo + size)
			console.log("f=" + frame, name, hex(a, 8), "=", hex(v, size * 2), "pc=" + hex(H.cpu.pc, 8), "slavePc=" + hex(H.cpuSlave.pc, 8));
		return orig(a, v);
	};
}

H.applyBios(basename(biosFile), new Uint8Array(readFileSync(biosFile)));
H.loadDiscFromCue(game);
for(frame = 0; frame < parseInt(framesArg, 10); frame++) H.runFrame();
