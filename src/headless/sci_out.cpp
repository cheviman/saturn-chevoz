/**
 *    Name:         sci_out.cpp
 *    Description:  chevoz_headless --sci-out <file> (#31): every character the SH-2s' SCI shifts out, with
 *                  the frame, the CPU and the cycle its last stop bit ended, one text line each; --sci-until <line>
 *                  (cheviman/saturn-fullset#621): the frame in which either CPU first sends that line.
 *    Version:      0.2.0
 *    Created:      22-11-2026
 *    Modified:     09-12-2026 (0.2.0: SciLineWatch and --sci-until, cheviman/saturn-fullset#621)
 *    Author:       Sebastian Toyos
 */
#include "headless/sci_out.h"

#include <cstdio>

namespace saturn
{

bool SciLineWatch::feed(uint8_t byte)
{
	if(byte == '\n')
	{
		// "\r\n" ends a line as "\n" does: the "\r" was kept as the one character past the line's length.
		const bool same = !_over && (_current == _line || _current == _line + '\r');
		_current.clear();
		_over = false;
		return same;
	}
	if(_over) return false;
	if(_current.size() > _line.size()) _over = true;
	else _current.push_back(static_cast<char>(byte));
	return false;
}

bool SciOutWriter::open(const std::string& path)
{
	_file.open(path, std::ios::binary | std::ios::trunc);   // binary: "\n" on every platform, so files compare byte for byte
	return _file.is_open();
}

void SciOutWriter::watch(const std::string& line)
{
	_watching = true;
	_watch[0] = SciLineWatch(line);
	_watch[1] = SciLineWatch(line);
}

void SciOutWriter::attach(Sh2& master, Sh2& slave)
{
	const auto write = [this](int which, const Sh2& cpu, int64_t cycle, uint8_t byte) {
		char hex[3];
		std::snprintf(hex, sizeof(hex), "%02x", byte);
		_file << _frame << ' ' << cpu.name << ' ' << cycle << ' ' << hex << '\n';
		// The first frame the line ended in: the run stops at that frame's end (headless.cpp), with every character
		// of the frame in the file, the ones after the line's too.
		if(_watching && _lineFrame < 0 && _watch[which].feed(byte)) _lineFrame = _frame;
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
