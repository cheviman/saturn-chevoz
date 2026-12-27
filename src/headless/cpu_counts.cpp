/**
 *    Name:         cpu_counts.cpp
 *    Description:  chevoz_headless --counts (#292) and --profile (#229): cpu_counts.h has the formats.
 *    Version:      0.1.1
 *    Created:      21-12-2026
 *    Modified:     27-12-2026 (0.1.1: arguments and paths as UTF-8, #356), 21-12-2026
 *    Author:       Sebastian Toyos
 */
#include "headless/cpu_counts.h"
#include "machine/host_text.h"

#include "sh2/sh2.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

namespace saturn
{

namespace
{
	const char* const CPU_NAMES[2] = { "master", "slave" };

	// The totals of a frame: what the counters say now less what they said as it began.
	std::string totalsText(const Sh2Counters& now, const Sh2Counters& before)
	{
		char line[160];
		std::snprintf(line, sizeof(line), "%" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64,
			now.instructions - before.instructions, now.cycles - before.cycles, now.fetchMisses - before.fetchMisses,
			now.fetchesUncached - before.fetchesUncached, now.idle - before.idle, now.exceptions - before.exceptions);
		return line;
	}

	// Only the totals: the table and the switch stay as they are.
	void keepTotals(Sh2Counters& to, const Sh2Counters& from)
	{
		to.instructions = from.instructions;
		to.cycles = from.cycles;
		to.idle = from.idle;
		to.exceptions = from.exceptions;
		to.fetchMisses = from.fetchMisses;
		to.fetchesUncached = from.fetchesUncached;
	}
}

bool CpuCountsWriter::openCounts(const std::string& path)
{
	_counts.open(pathFromUtf8(path), std::ios::binary);
	if(!_counts.is_open()) return false;
	_counts << "# chevoz_headless --counts (cpu_counts.h): <frame> <master|slave> <instructions> <cycles> <fetch-misses> <uncached-fetches> <idle> <exceptions>\n";
	return true;
}

bool CpuCountsWriter::setProfile(const std::string& argument, std::string& error)
{
	const size_t colon = argument.find(':');
	char* end = nullptr;
	const long long frame = colon == std::string::npos ? -1 : std::strtoll(argument.c_str(), &end, 10);
	if(colon == std::string::npos || end != argument.c_str() + colon || frame < 1 || colon + 1 >= argument.size())
	{
		error = argument + ": not <frame>:<file>";
		return false;
	}
	_profileFrame = frame;
	_profilePath = argument.substr(colon + 1);
	_profile.open(pathFromUtf8(_profilePath), std::ios::binary);
	if(!_profile.is_open())
	{
		error = "can't write " + _profilePath;
		return false;
	}
	return true;
}

void CpuCountsWriter::attach()
{
	Sh2::counters[0] = &_cpu[0];
	Sh2::counters[1] = &_cpu[1];
}

void CpuCountsWriter::beginFrame(int64_t frame)
{
	for(int c = 0; c < 2; c++)
	{
		keepTotals(_before[c], _cpu[c]);
		_cpu[c].profiling = frame == _profileFrame;
	}
}

void CpuCountsWriter::endFrame(int64_t frame)
{
	if(_counts.is_open())
		for(int c = 0; c < 2; c++)
			_counts << frame << ' ' << CPU_NAMES[c] << ' ' << totalsText(_cpu[c], _before[c]) << '\n';
	if(frame == _profileFrame && _cpu[0].profiling) _writeProfile(frame);
	for(Sh2Counters& k : _cpu)
	{
		k.profiling = false;
		k.pcs.clear();
	}
}

void CpuCountsWriter::_writeProfile(int64_t frame)
{
	_profile << "# chevoz_headless --profile (cpu_counts.h): frame " << frame
		<< "; <master|slave> <pc> <instructions> <cycles> <fetch-misses> <idle> <exceptions>\n";
	for(int c = 0; c < 2; c++)
		_profile << "# " << CPU_NAMES[c] << " in the frame: " << totalsText(_cpu[c], _before[c])
			<< " (instructions cycles fetch-misses uncached-fetches idle exceptions, as --counts)\n";
	for(int c = 0; c < 2; c++)
	{
		std::vector<std::pair<uint32_t, Sh2Counters::Pc>> rows(_cpu[c].pcs.begin(), _cpu[c].pcs.end());
		std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
		for(const auto& [pc, e] : rows)
		{
			char line[160];
			std::snprintf(line, sizeof(line), "%s %08" PRIX32 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
				CPU_NAMES[c], pc, e.instructions, e.cycles, e.fetchMisses, e.idle, e.exceptions);
			_profile << line;
		}
	}
	_profileWritten = true;
}

bool CpuCountsWriter::close(std::string& error)
{
	Sh2::counters[0] = nullptr;
	Sh2::counters[1] = nullptr;
	bool ok = true;
	if(_counts.is_open())
	{
		_counts.close();
		if(!_counts) { error = "--counts: the file couldn't be written"; ok = false; }
	}
	if(_profileFrame >= 0)
	{
		_profile.close();
		if(!_profileWritten) { error = "--profile: frame " + std::to_string(_profileFrame) + " never ran"; ok = false; }
		else if(!_profile) { error = "--profile: can't write " + _profilePath; ok = false; }
	}
	return ok;
}

}
