/**
 *    Name:         mednafen_debug.h
 *    Description:  saturn_headless --mednafen-debug <file> (#207): every byte the program writes to CS0's
 *                  0x02100001 (libjanus's DBGIO_DEV_MEDNAFEN_DEBUG device), raw, in order.
 *    Version:      0.1.0
 *    Created:      28-11-2026
 *    Modified:     28-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "system_bus/system_bus.h"

#include <cstdint>
#include <fstream>
#include <string>

namespace saturn
{

// The file holds the bytes as they were written, nothing added: a cat or a diff reads the program's text, as the
// device meant it to be shown. Binary, not text mode: no "\r\n" translation on Windows, so the file is the same
// byte for byte on every platform.
class MednafenDebugWriter
{
public:
	bool open(const std::string& path);
	// Connects the bus's debug-port hook to this file.
	void attach(SystemBus& bus);
	// Disconnects the hook (the writer goes out of scope before the bus) and closes the file.
	bool close(SystemBus& bus);

private:
	std::ofstream _file;
};

}
