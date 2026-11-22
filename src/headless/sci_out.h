/**
 *    Name:         sci_out.h
 *    Description:  saturn_headless --sci-out <file> (#149): every character the SH-2s' SCI shifts out, with
 *                  the frame, the CPU and the cycle its last stop bit ended, one text line each.
 *    Version:      0.1.0
 *    Created:      22-11-2026
 *    Modified:     22-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "sh2/sh2.h"

#include <cstdint>
#include <fstream>
#include <string>

namespace saturn
{

// One line per character, in the order the characters are brought up to date:
//     <frame> <master|slave> <cycle> <byte>
// frame: the frame being run when the character ended; cycle: that CPU's own counter, in decimal, the one
// --trace prints as mc= and sc=; byte: two hex digits, what left TxD (with 7-bit data, without TDR's MSB).
// Text and not binary: it is read with a diff or a grep as well as by a test, the CPU is named on the line so
// one file keeps master and slave apart, and the cycle is the same number --trace prints (docs/decisions.md).
class SciOutWriter
{
public:
	bool open(const std::string& path);
	// Connects both CPUs' SCI to this file. After reset(): the headless builds the CPUs anew there.
	void attach(Sh2& master, Sh2& slave);
	// The frame about to run: the lines written until the next call carry it.
	void setFrame(int frame) { _frame = frame; }
	// Brings both transmitters up to their cycles at the end of the frame, so a character nobody polled is
	// in the file with that frame's lines. It changes nothing the program sees (Sh2::sciFlush).
	void endFrame(Sh2& master, Sh2& slave);
	bool close();

private:
	std::ofstream _file;
	int _frame = 0;
};

}
