/**
 *    Name:         sci_out.cpp
 *    Description:  saturn_headless --sci-out <file> (#149): every character the SH-2s' SCI shifts out, with
 *                  the frame, the CPU and the cycle its last stop bit ended, one text line each.
 *    Version:      0.1.0
 *    Created:      22-11-2026
 *    Modified:     22-11-2026
 *    Author:       Sebastian Toyos
 */
#include "headless/sci_out.h"

#include <cstdio>

namespace saturn
{

bool SciOutWriter::open(const std::string& path)
{
	_file.open(path, std::ios::binary | std::ios::trunc);   // binary: "\n" on every platform, so files compare byte for byte
	return _file.is_open();
}

void SciOutWriter::attach(Sh2& master, Sh2& slave)
{
	const auto write = [this](const Sh2& cpu, int64_t cycle, uint8_t byte) {
		char hex[3];
		std::snprintf(hex, sizeof(hex), "%02x", byte);
		_file << _frame << ' ' << cpu.name << ' ' << cycle << ' ' << hex << '\n';
	};
	master.sciOut = write;
	slave.sciOut = write;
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
