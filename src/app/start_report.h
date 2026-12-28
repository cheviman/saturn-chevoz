/**
 *    Name:         start_report.h
 *    Description:  What chevoz's window says when it can't start or can't go on (#374): the window's program has no
 *                  console, so a line on stderr alone is silence to whoever opened it. A failure goes to the log and to
 *                  a message box; a crash does too.
 *    Version:      0.1.0
 *    Created:      28-12-2026
 *    Modified:     28-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <string>

namespace saturn
{
namespace app
{
	class LogFile;

	// Set (to anything but "0"), no message box is shown: for the tests and other runs with nobody at the screen.
	const char* const NO_MESSAGE_BOX_ENV = "CHEVOZ_NO_MESSAGE_BOX";
	// The exit code of a crash that was caught and said (catchCrashes).
	constexpr int EXIT_CRASHED = 4;

	// Whose log the message box names, and whether the run has nobody to answer one (--pad-script, --mcp).
	void reportTo(const LogFile* log, bool unattended);
	// "chevoz: <what>" on std::cerr (the log's too, once open), then the message box. The line after says whether the
	// box was shown.
	void reportFailure(const std::string& what);
	// From here a crash is reported as a failure before the program ends: std::terminate and abort on any thread, and on
	// Windows the exceptions of the processor (an instruction it lacks, an access violation).
	void catchCrashes();
	// The system and the processor, one line: the first thing a report from another machine needs.
	std::string machineLine();
}
}
