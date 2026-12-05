/**
 *    Name:         vdp2_reads.h
 *    Description:  chevoz_headless --vdp2-reads <file> (#130): every frame, each screen the VDP2's cycle patterns
 *                  or ZMCTL leave without the VRAM reads it needs, one text line each.
 *    Version:      0.1.0
 *    Created:      22-11-2026
 *    Modified:     22-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "vdp2/vdp2.h"

#include <fstream>
#include <string>

namespace saturn
{

// One line per fault, in the order Vdp2::_checkCycles finds them:
//     <frame> <screen> <read> <drawn|left-out> <detail>
// frame: the frame just run; screen: nbg0 to nbg3; read: pattern-name, character, vertical-cell-scroll,
// cannot-display, reduction, character-timing, cpu-timing or pattern-name-bank; drawn or left-out: whether the screen is in the frame
// (vdp2.cpp's _checkCycles says which faults leave it out and why); detail: what was needed and what the
// registers give, as "needed 2 reserved 1". A frame with every screen fed writes nothing, nor does one with
// the display off. Text, as --sci-out's: a diff or a grep reads it as well as a test.
class Vdp2ReadsWriter
{
public:
	bool open(const std::string& path);
	// The frame just run: decodes the registers as the frame would be drawn and writes its faults. It reads
	// the VDP2's registers and VRAM only, so the run is the same with or without it (the trace says so, #130).
	void endFrame(int frame, Vdp2& vdp2);
	bool close();

private:
	std::ofstream _file;
};

}
