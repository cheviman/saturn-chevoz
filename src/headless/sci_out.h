/**
 *    Name:         sci_out.h
 *    Description:  chevoz_headless --sci-out <file> (#31): every character the SH-2s' SCI shifts out, with
 *                  the frame, the CPU and the cycle its last stop bit ended, one text line each; --sci-until <line>
 *                  (cheviman/saturn-fullset#621) and its kin (#257): the frame in which the program's last lines came.
 *    Version:      0.3.0
 *    Created:      22-11-2026
 *    Modified:     21-12-2026 (0.3.0: a line's start, several waits and lines in a row, #257),
 *                  09-12-2026 (0.2.0: SciLineWatch and --sci-until, cheviman/saturn-fullset#621)
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "sh2/sh2.h"

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace saturn
{

// One line a wait looks for: equal to text, or, with prefix, beginning with it (#257: a program's last line that
// holds what it measured is known only up to its values).
struct SciLine
{
	std::string text;
	bool prefix = false;
};

// --sci-until <line> (cheviman/saturn-fullset#621) and its kin (#257): one CPU's characters watched for a wait, one line or
// several in a row, as the SDK's tests read the SCI's text: a line ends at "\n", and a "\r" just before it is part
// of its end, not of the line. The wait has come when the CPU's last lines are its lines, in order and nothing
// between them (#257: Unity's summary line and then its "OK", which each case of some tests also prints alone).
// Only characters, nothing of the CPU: the test of the rule (tests/headless/sci_until.cpp) feeds it bytes alone.
class SciLineWatch
{
public:
	SciLineWatch() = default;
	explicit SciLineWatch(std::vector<SciLine> lines);
	explicit SciLineWatch(std::string line) : SciLineWatch(std::vector<SciLine>{SciLine{std::move(line), false}}) {}
	// One character the CPU sent: true when it ends a line that completes the wait.
	bool feed(uint8_t byte);

private:
	// Whether the line just ended (_current, without its "\r") is the wait's line `index`.
	bool matches(size_t index) const;

	std::vector<SciLine> _lines;
	// The line so far, kept up to the longest of the wait's lines and one more ("\r"): past that it can't be an
	// exact one and a start is already in it, and _over says so until its "\n", so a long line costs no memory.
	std::string _current;
	size_t _keep = 0;
	bool _over = false;
	// _partial[k]: the CPU's last k lines were the wait's first k. _partial[0] is always true: every line may
	// start the wait. Several k can hold at once, so a wait whose lines repeat (A, A, B, in a text A, A, A, B) is
	// found wherever its lines begin.
	std::vector<bool> _partial;
};

// --sci-until's waits (cheviman/saturn-fullset#621, #257): each a SciLineWatch per CPU, either CPU's text bringing it, and
// the frame the last of them came in, where the run stops. Characters, CPUs by number and frames only, so the test
// of the rule feeds it bytes alone as it does SciLineWatch.
class SciWaits
{
public:
	// One more wait, for a line on either CPU (--sci-until, --sci-until-prefix).
	void add(const SciLine& line);
	// The last wait needs this line next, on the same CPU (--sci-until-then). False with no wait yet.
	bool addThen(const SciLine& line);
	// One character a CPU (0: master, 1: slave) sent in that frame. One line completes one wait at most, the
	// first given that it completes, so a wait given twice (both CPUs end on the same line) needs that line twice.
	void feed(int cpu, uint8_t byte, int frame);
	// The frame in which the last of the waits came (each wait the first time it came), -1 until every one has
	// (or with no wait).
	int lastFrame() const;
	size_t size() const { return _waits.size(); }
	const std::vector<SciLine>& lines(size_t wait) const { return _waits[wait].lines; }
	// The frame the wait came in, -1: not yet.
	int frame(size_t wait) const { return _waits[wait].frame; }

private:
	struct Wait
	{
		std::vector<SciLine> lines;
		SciLineWatch watch[2];   // master, slave
		int frame = -1;
	};
	std::vector<Wait> _waits;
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
	// --sci-until (cheviman/saturn-fullset#621) and its kin (#257): the waits each CPU's characters are watched for from now
	// on, each CPU's apart since they are two texts (SciWaits). Before attach.
	SciWaits& waits() { return _waits; }
	const SciWaits& waits() const { return _waits; }
	// Connects both CPUs' SCI to this file. After reset(): the headless builds the CPUs anew there.
	void attach(Sh2& master, Sh2& slave);
	// The frame about to run: the lines written until the next call carry it.
	void setFrame(int frame) { _frame = frame; }
	// Writes the characters both CPUs had finished by the end of the frame, so one nobody polled is in the file
	// with that frame's lines. It changes nothing of either CPU (Sh2::sciFlush, #144).
	void endFrame(Sh2& master, Sh2& slave);
	// The frame in which the last of the waits came, -1 until every one has (or with no wait).
	int lineFrame() const { return _waits.lastFrame(); }
	bool close();

private:
	std::ofstream _file;
	int _frame = 0;
	SciWaits _waits;
};

}
