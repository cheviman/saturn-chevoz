/**
 *    Name:         sci_out.cpp
 *    Description:  chevoz_headless --sci-out <file> (#31): every character the SH-2s' SCI shifts out, with
 *                  the frame, the CPU and the cycle its last stop bit ended, one text line each; --sci-until <line>
 *                  (cheviman/saturn-fullset#621) and its kin (#257): the frame in which the program's last lines came.
 *    Version:      0.3.1
 *    Created:      22-11-2026
 *    Modified:     27-12-2026 (0.3.1: arguments and paths as UTF-8, #356), 21-12-2026 (0.3.0: a line's start, several waits and lines in a row, #257),
 *                  09-12-2026 (0.2.0: SciLineWatch and --sci-until, cheviman/saturn-fullset#621)
 *    Author:       Sebastian Toyos
 */
#include "headless/sci_out.h"
#include "machine/host_text.h"

#include <cstdio>

namespace saturn
{

SciLineWatch::SciLineWatch(std::vector<SciLine> lines) : _lines(std::move(lines)), _partial(_lines.size() + 1, false)
{
	for(const SciLine& line : _lines)
		if(line.text.size() + 1 > _keep) _keep = line.text.size() + 1;
	_partial[0] = true;
}

bool SciLineWatch::matches(size_t index) const
{
	const SciLine& want = _lines[index];
	if(_over)
	{
		// Longer than any exact line, so only a start can match, and the characters kept are all the line's:
		// the "\r" of its end, if any, came past them.
		return want.prefix && _current.compare(0, want.text.size(), want.text) == 0;
	}
	// "\r\n" ends a line as "\n" does: a "\r" kept last is the end's, not the line's.
	const size_t size = (!_current.empty() && _current.back() == '\r') ? _current.size() - 1 : _current.size();
	if(want.prefix) return size >= want.text.size() && _current.compare(0, want.text.size(), want.text) == 0;
	return size == want.text.size() && _current.compare(0, size, want.text) == 0;
}

bool SciLineWatch::feed(uint8_t byte)
{
	if(_lines.empty()) return false;
	if(byte != '\n')
	{
		if(_over) return false;
		if(_current.size() >= _keep) _over = true;
		else _current.push_back(static_cast<char>(byte));
		return false;
	}
	// The line ended: each partial run of the wait's lines goes one line further if this line is its next one,
	// the longest first so no run is moved twice.
	const size_t count = _lines.size();
	for(size_t k = count; k-- > 0;)
		_partial[k + 1] = _partial[k] && matches(k);
	_partial[0] = true;
	const bool came = _partial[count];
	_partial[count] = false;
	_current.clear();
	_over = false;
	return came;
}

bool SciOutWriter::open(const std::string& path)
{
	_file.open(pathFromUtf8(path), std::ios::binary | std::ios::trunc);   // binary: "\n" on every platform, so files compare byte for byte
	return _file.is_open();
}

void SciWaits::add(const SciLine& line)
{
	Wait wait;
	wait.lines.push_back(line);
	wait.watch[0] = wait.watch[1] = SciLineWatch(wait.lines);
	_waits.push_back(std::move(wait));
}

bool SciWaits::addThen(const SciLine& line)
{
	if(_waits.empty()) return false;
	Wait& wait = _waits.back();
	wait.lines.push_back(line);
	wait.watch[0] = wait.watch[1] = SciLineWatch(wait.lines);
	return true;
}

void SciWaits::feed(int cpu, uint8_t byte, int frame)
{
	// Every wait still to come sees the character, so each keeps its own runs of lines; only the first one the
	// line completes takes it.
	bool used = false;
	for(Wait& wait : _waits)
	{
		if(wait.frame >= 0) continue;
		if(wait.watch[cpu].feed(byte) && !used)
		{
			wait.frame = frame;
			used = true;
		}
	}
}

int SciWaits::lastFrame() const
{
	if(_waits.empty()) return -1;
	int last = -1;
	for(const Wait& wait : _waits)
	{
		if(wait.frame < 0) return -1;
		if(wait.frame > last) last = wait.frame;
	}
	return last;
}

void SciOutWriter::attach(Sh2& master, Sh2& slave)
{
	const auto write = [this](int which, const Sh2& cpu, int64_t cycle, uint8_t byte) {
		char hex[3];
		std::snprintf(hex, sizeof(hex), "%02x", byte);
		_file << _frame << ' ' << cpu.name << ' ' << cycle << ' ' << hex << '\n';
		// The run stops at the end of the frame the last wait came in (headless.cpp), with every character of that
		// frame in the file, the ones after the lines' too.
		_waits.feed(which, byte, _frame);
	};
	master.sciOut = [write](const Sh2& cpu, int64_t cycle, uint8_t byte) { write(0, cpu, cycle, byte); };
	slave.sciOut = [write](const Sh2& cpu, int64_t cycle, uint8_t byte) { write(1, cpu, cycle, byte); };
}

void SciOutWriter::endFrame(Sh2& master, Sh2& slave)
{
	master.sciFlush();
	slave.sciFlush();
}

bool SciOutWriter::close()
{
	if(!_file.is_open()) return true;
	_file.close();
	return !_file.fail();
}

}
