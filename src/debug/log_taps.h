/**
 *    Name:         log_taps.h
 *    Description:  The log sources a run turns on (#92): the MMIO radar, the CD block's commands and the loader. Each
 *                  is off until setLogTap: off, its hook is null and nothing of its line is computed. They only read
 *                  what the machine hands them.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <string>

namespace saturn
{
namespace debug
{
	const char* const LOG_TAPS[] = { "mmio", "cdblock", "loader" };

	// Turns a source on or off. On, the radar forgets the addresses it has said. Throws std::invalid_argument on a
	// name that is none of LOG_TAPS.
	void setLogTap(const std::string& source, bool on);
	bool logTap(const std::string& source);
	// Where the sources' lines go: runLog() without one, which the panel and the MCP read. A face that has its own
	// stream gives it (the headless std::cerr, the window std::clog, which its log file takes).
	void setLogTapWriter(void (*write)(const std::string& line));
}
}
