/**
 *    Name:         export-listing.mjs
 *    Description:  Builds a small ISO 9660 image with a file of size 0 in the root and in a subdirectory, lists it
 *                  with htmlsaturn's CdReader (cd.js) and writes the image and the listing for tests/cd/listing.cpp
 *                  (#14). The listing must be the records the image was built with, or nothing is written.
 *                  Usage: node export-listing.mjs <htmlsaturn dir> <output .txt> (the image goes beside it, .iso)
 *    Version:      0.1.0
 *    Created:      23-11-2026
 *    Modified:     23-11-2026
 *    Author:       Sebastian Toyos
 */

import { createRequire } from "module";
import { join, dirname, basename } from "path";
import { writeFileSync } from "fs";

const require = createRequire(import.meta.url);

// SECTOR: logical sector size for a 2048-byte ISO 9660 image (ECMA-119 6.2)
const SECTOR = 2048;
// SECTORS: total number of sectors in the image
const SECTORS = 22;

// LBA_PVD: Primary Volume Descriptor location (ECMA-119 6.5)
const LBA_PVD = 16;
// LBA_TERMINATOR: Volume Descriptor Set Terminator location (ECMA-119 6.5)
const LBA_TERMINATOR = 17;
// LBA_ROOT: Root directory record location
const LBA_ROOT = 18;
// LBA_SUB: Subdirectory record location
const LBA_SUB = 19;
// LBA_A: File A.BIN location
const LBA_A = 20;
// LBA_C: File C.TXT location
const LBA_C = 21;

// PVD_TYPE: Primary Volume Descriptor type (ECMA-119 6.5)
const PVD_TYPE = 1;
// TERMINATOR_TYPE: Volume Descriptor Set Terminator type (ECMA-119 6.5)
const TERMINATOR_TYPE = 255;
// STANDARD_ID: Standard identifier "CD001" (ECMA-119 6.5)
const STANDARD_ID = "CD001";
// DESCRIPTOR_VERSION: Volume descriptor version (ECMA-119 6.5)
const DESCRIPTOR_VERSION = 1;

// PVD_BLOCK_SIZE_OFFSET: Offset of block size field in PVD (ECMA-119 6.5)
const PVD_BLOCK_SIZE_OFFSET = 128;
// PVD_ROOT_RECORD_OFFSET: Offset of root directory record in PVD (ECMA-119 6.5)
const PVD_ROOT_RECORD_OFFSET = 156;

// REC_LEN: Offset of record length field in directory record (ECMA-119 9.1.12)
const REC_LEN = 0;
// REC_EXTENT: Offset of extent location field in directory record (ECMA-119 9.1.12)
const REC_EXTENT = 2;
// REC_SIZE: Offset of data length field in directory record (ECMA-119 9.1.12)
const REC_SIZE = 10;
// REC_FLAGS: Offset of flags field in directory record (ECMA-119 9.1.12)
const REC_FLAGS = 25;
// REC_ID_LEN: Offset of file identifier length field in directory record (ECMA-119 9.1.12)
const REC_ID_LEN = 32;
// REC_ID: Offset of file identifier field in directory record (ECMA-119 9.1.12)
const REC_ID = 33;
// REC_FIXED: Number of fixed bytes before the file identifier (ECMA-119 9.1.12)
const REC_FIXED = 33;

// FLAG_DIRECTORY: Directory flag bit (ECMA-119 9.1.12)
const FLAG_DIRECTORY = 0x02;

// ID_SELF: File identifier for current directory "." (ECMA-119 9.1.12)
const ID_SELF = 0x00;
// ID_PARENT: File identifier for parent directory ".." (ECMA-119 9.1.12)
const ID_PARENT = 0x01;

// putU16Both writes a 16-bit value in both little-endian and big-endian formats
function putU16Both(buf, off, v)
{
	buf[off] = v & 0xff;
	buf[off + 1] = (v >> 8) & 0xff;
	buf[off + 2] = (v >> 8) & 0xff;
	buf[off + 3] = v & 0xff;
}

// putU32Both writes a 32-bit value in both little-endian and big-endian formats
function putU32Both(buf, off, v)
{
	buf[off] = v & 0xff;
	buf[off + 1] = (v >> 8) & 0xff;
	buf[off + 2] = (v >> 16) & 0xff;
	buf[off + 3] = (v >> 24) & 0xff;
	buf[off + 4] = (v >> 24) & 0xff;
	buf[off + 5] = (v >> 16) & 0xff;
	buf[off + 6] = (v >> 8) & 0xff;
	buf[off + 7] = v & 0xff;
}

// record writes one directory record and returns its length
// id is a string or the number ID_SELF/ID_PARENT (one-byte identifier)
// Length = REC_FIXED + idLen, plus 1 padding byte when idLen is even (ECMA-119 9.1.12)
function record(buf, off, { id, lba, size, dir })
{
	const idBytes = typeof id === "number" ? new Uint8Array([id]) : new TextEncoder().encode(id);
	const idLen = idBytes.length;
	const recLen = REC_FIXED + idLen + (idLen % 2 === 0 ? 1 : 0);
	buf[off + REC_LEN] = recLen; // one byte: a record is at most 255 bytes
	putU32Both(buf, off + REC_EXTENT, lba);
	putU32Both(buf, off + REC_SIZE, size);
	buf[off + REC_FLAGS] = dir ? FLAG_DIRECTORY : 0;
	buf[off + REC_ID_LEN] = idLen;
	buf.set(idBytes, off + REC_ID);
	return recLen;
}

// Main function
function main()
{
	const args = process.argv.slice(2);
	if(args.length < 2)
	{
		console.error("Usage: node export-listing.mjs <htmlsaturn dir> <output .txt>");
		process.exit(2);
	}

	const htmlSaturnDir = args[0];
	const outputTxt = args[1];

	// Load cd.js from htmlsaturn directory
	const cdPath = join(htmlSaturnDir, "cd.js");
	let CdReader;
	try
	{
		CdReader = require(cdPath);
	}
	catch(e)
	{
		console.error(`Failed to load cd.js from ${cdPath}: ${e.message}`);
		process.exit(1);
	}

	// Create the image buffer
	const img = new Uint8Array(SECTORS * SECTOR);

	// Define root directory entries
	const rootEntries = [
		{ id: ID_SELF, lba: LBA_ROOT, size: SECTOR, dir: true },
		{ id: ID_PARENT, lba: LBA_ROOT, size: SECTOR, dir: true },
		{ id: "A.BIN;1", lba: LBA_A, size: 5, dir: false },
		{ id: "EMPTY.DAT;1", lba: 0, size: 0, dir: false },
		{ id: "SUB", lba: LBA_SUB, size: SECTOR, dir: true }
	];

	// Define SUB directory entries
	const subEntries = [
		{ id: ID_SELF, lba: LBA_SUB, size: SECTOR, dir: true },
		{ id: ID_PARENT, lba: LBA_ROOT, size: SECTOR, dir: true },
		{ id: "B.TXT;1", lba: 0, size: 0, dir: false },
		{ id: "C.TXT;1", lba: LBA_C, size: 3, dir: false }
	];

	// Write PVD at LBA 16
	const pvdOff = LBA_PVD * SECTOR;
	img[pvdOff] = PVD_TYPE;
	const stdId = new TextEncoder().encode(STANDARD_ID);
	img.set(stdId, pvdOff + 1);
	img[pvdOff + 6] = DESCRIPTOR_VERSION;
	putU16Both(img, pvdOff + PVD_BLOCK_SIZE_OFFSET, SECTOR);
	record(img, pvdOff + PVD_ROOT_RECORD_OFFSET, { id: ID_SELF, lba: LBA_ROOT, size: SECTOR, dir: true });

	// Write terminator at LBA 17
	const termOff = LBA_TERMINATOR * SECTOR;
	img[termOff] = TERMINATOR_TYPE;
	img.set(stdId, termOff + 1);
	img[termOff + 6] = DESCRIPTOR_VERSION;

	// Write root directory at LBA 18
	let rootOff = LBA_ROOT * SECTOR;
	for(const entry of rootEntries)
	{
		const len = record(img, rootOff, entry);
		rootOff += len;
	}

	// Write SUB directory at LBA 19
	let subOff = LBA_SUB * SECTOR;
	for(const entry of subEntries)
	{
		const len = record(img, subOff, entry);
		subOff += len;
	}

	// Write file data
	const aOff = LBA_A * SECTOR;
	img.set(new TextEncoder().encode("HELLO"), aOff);
	const cOff = LBA_C * SECTOR;
	img.set(new TextEncoder().encode("abc"), cOff);

	// Build expected listing from the same data used to write records
	// Strip ";1" from names, skip "." and "..", format as: <path> <name> <lba> <size> <d|f>
	const expectedLines = [];

	// Root entries (path "/")
	for(const entry of rootEntries)
	{
		if(typeof entry.id === "number") continue; // Skip "." and ".."
		const name = entry.id.replace(/;1$/, "");
		const type = entry.dir ? "d" : "f";
		expectedLines.push(`/ ${name} ${entry.lba} ${entry.size} ${type}`);
	}

	// SUB entries (path "/SUB")
	for(const entry of subEntries)
	{
		if(typeof entry.id === "number") continue; // Skip "." and ".."
		const name = entry.id.replace(/;1$/, "");
		const type = entry.dir ? "d" : "f";
		expectedLines.push(`/SUB ${name} ${entry.lba} ${entry.size} ${type}`);
	}

	// Load image with cd.js and get actual listing
	const reader = new CdReader();
	reader.loadImage(img, "listing.iso");

	const actualLines = [];

	// List root directory
	const rootFiles = reader.listFiles("/");
	for(const f of rootFiles)
	{
		const type = f.isDirectory ? "d" : "f";
		actualLines.push(`/ ${f.name} ${f.lba} ${f.size} ${type}`);
	}

	// List SUB directory
	const subFiles = reader.listFiles("/SUB");
	for(const f of subFiles)
	{
		const type = f.isDirectory ? "d" : "f";
		actualLines.push(`/SUB ${f.name} ${f.lba} ${f.size} ${type}`);
	}

	// Compare expected and actual
	if(expectedLines.length !== actualLines.length)
	{
		console.error("Listing mismatch: different number of entries");
		console.error("Expected:");
		for(const line of expectedLines) console.error(line);
		console.error("Actual:");
		for(const line of actualLines) console.error(line);
		process.exit(1);
	}

	for(let i = 0; i < expectedLines.length; i++)
	{
		if(expectedLines[i] !== actualLines[i])
		{
			console.error("Listing mismatch at line " + (i + 1));
			console.error("Expected:");
			for(const line of expectedLines) console.error(line);
			console.error("Actual:");
			for(const line of actualLines) console.error(line);
			process.exit(1);
		}
	}

	// Write outputs
	const outDir = dirname(outputTxt);
	const outBase = basename(outputTxt, ".txt");
	const isoPath = join(outDir, outBase + ".iso");

	writeFileSync(isoPath, img);
	writeFileSync(outputTxt, expectedLines.join("\n") + "\n");

	console.log(`wrote ${expectedLines.length} entries`);
}

main();
