/**
 *    Name:         sci_out.h
 *    Description:  chevoz_headless --sci-out <file> (#31): every character the SH-2s' SCI shifts out, with
 *                  the frame, the CPU and the cycle its last stop bit ended, one text line each; --sci-until <line>
 *                  (cheviman/saturn-fullset#621): the frame in which either CPU first sends that line.
 *    Version:      0.2.0
 *    Created:      22-11-2026
 *    Modified:     09-12-2026 (0.2.0: SciLineWatch and --sci-until, cheviman/saturn-fullset#621)
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "sh2/sh2.h"

#include <cstdint>
#include <fstream>
#include <string>

namespace saturn
{

// --sci-until <line> (cheviman/saturn-fullset#621): one CPU's characters watched for a line equal to <line>, as the SDK's tests read the
// SCI's text: a line ends at "\n", and a "\r" just before it is part of its end, not of the line. Only characters,
// nothing of the CPU: the test of the rule (emu/tests/headless/sci_until.cpp) feeds it bytes alone.
class SciLineWatch
{
public:
	SciLineWatch() = default;
	explicit SciLineWatch(std::string line) : _line(std::move(line)) {}
	// One character the CPU sent: true when it ends a line equal to the watched one.
	bool feed(uint8_t byte);

private:
	std::string _line;
	// The line so far, kept up to the watched line's length and one more ("\r"): past that it can't be the line,
	// and _over says so until its "\n", so a long line costs no memory.
	std::string _current;
	bool _over = false;
};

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
	// --sci-until (cheviman/saturn-fullset#621): each CPU's characters are watched for this line from now on (SciLineWatch), each CPU
	// apart, since their characters are two texts. Before attach.
	void watch(const std::string& line);
	// Connects both CPUs' SCI to this file. After reset(): the headless builds the CPUs anew there.
	void attach(Sh2& master, Sh2& slave);
	// The frame about to run: the lines written until the next call carry it.
	void setFrame(int frame) { _frame = frame; }
	// Writes the characters both CPUs had finished by the end of the frame, so one nobody polled is in the file
	// with that frame's lines. It changes nothing of either CPU (Sh2::sciFlush, #144).
	void endFrame(Sh2& master, Sh2& slave);
	// The frame in which the watched line first ended on either CPU, -1 until it has (or with no watch).
	int lineFrame() const { return _lineFrame; }
	bool close();

private:
	std::ofstream _file;
	int _frame = 0;
	bool _watching = false;
	SciLineWatch _watch[2];   // master, slave
	int _lineFrame = -1;
};

}
