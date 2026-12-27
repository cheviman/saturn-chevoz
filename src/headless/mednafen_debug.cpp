/**
 *    Name:         mednafen_debug.cpp
 *    Description:  chevoz_headless --mednafen-debug <file> (#62): every byte the program writes to CS0's
 *                  0x02100001 (libjanus's DBGIO_DEV_MEDNAFEN_DEBUG device), raw, in order.
 *    Version:      0.1.1
 *    Created:      28-11-2026
 *    Modified:     27-12-2026 (0.1.1: arguments and paths as UTF-8, #356), 28-11-2026
 *    Author:       Sebastian Toyos
 */
#include "headless/mednafen_debug.h"
#include "machine/host_text.h"

namespace saturn
{

bool MednafenDebugWriter::open(const std::string& path)
{
	_file.open(pathFromUtf8(path), std::ios::binary | std::ios::trunc);   // binary: the bytes as written, on every platform
	return _file.is_open();
}

void MednafenDebugWriter::attach(SystemBus& bus)
{
	bus.mednafenDebugOut = [this](uint8_t byte) { _file.put(static_cast<char>(byte)); };
}

bool MednafenDebugWriter::close(SystemBus& bus)
{
	bus.mednafenDebugOut = nullptr;
	if(!_file.is_open()) return true;
	_file.close();
	return !_file.fail();
}

}
