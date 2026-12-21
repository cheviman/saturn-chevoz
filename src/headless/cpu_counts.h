/**
 *    Name:         cpu_counts.h
 *    Description:  chevoz_headless --counts <file> (#292): each frame's instructions, cycles and instruction cache
 *                  misses, per SH-2; --profile <frame>:<file> (#229): the cycles each SH-2 spent at each PC in one
 *                  frame. Both are read from the same counters (sh2/sh2_counters.h), which observe: the run is the
 *                  same with them and without them.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "sh2/sh2_counters.h"

#include <cstdint>
#include <fstream>
#include <string>

namespace saturn
{

// A frame is named as --frame-hashes and --save-state name it: frame N is the N-th frame run, the one after which
// the machine has run N frames (a loaded state's frames included).
//
// --counts, two lines per frame, the master's then the slave's:
//     <frame> <master|slave> <instructions> <cycles> <fetch-misses> <uncached-fetches> <idle> <exceptions>
// cycles: every cycle the CPU's counter went forward in the frame (--trace's mc= and sc= are those counters), of
// which idle are the cycles no instruction ran in and exceptions the exception handling's (sh2_counters.h says
// which is which); fetch-misses: the fetches the instruction cache missed; uncached-fetches: the fetches it wasn't
// asked for (the cache off, or outside the cacheable partition).
//
// --profile, one line per CPU and PC that had a cycle in the frame, the master's first, each CPU's by address:
//     <master|slave> <pc, 8 hex digits> <instructions> <cycles> <fetch-misses> <idle> <exceptions>
// and comment lines ("#") with the frame and each CPU's totals, which are its --counts line for that frame. A CPU's
// cycles at all its PCs add up to its cycles in the frame. tools/profile_symbols.py sums them by symbol.
//
// Text, as --sci-out's: a diff, a grep or a script reads it, and one file keeps both CPUs apart.
class CpuCountsWriter
{
public:
	// --counts <file>: false when it can't be written.
	bool openCounts(const std::string& path);
	// --profile <frame>:<file>: false, with the reason in `error`, when the argument isn't that or the file can't be
	// written.
	bool setProfile(const std::string& argument, std::string& error);
	bool counting() const { return _counts.is_open() || _profileFrame >= 0; }
	int64_t profileFrame() const { return _profileFrame; }
	// Connects the counters to both CPUs (Sh2::counters, which outlive the CPUs a reset or a SYSRES builds anew).
	void attach();
	// The frame about to run, by --frame-hashes's number: the profile's table is filled while it runs.
	void beginFrame(int64_t frame);
	// Writes the frame's lines, and the profile when it was the profiled frame.
	void endFrame(int64_t frame);
	// Disconnects the counters and closes the files: false when one couldn't be written, or the profiled frame
	// never ran (`error` says which).
	bool close(std::string& error);

private:
	Sh2Counters _cpu[2];   // the master's, the slave's
	Sh2Counters _before[2];   // their totals as the frame began (only the totals: the table stays empty)
	std::ofstream _counts;
	int64_t _profileFrame = -1;
	std::string _profilePath;
	std::ofstream _profile;
	bool _profileWritten = false;
	void _writeProfile(int64_t frame);
};

}
