/**
 *    Name:         start_report.cpp
 *    Description:  A program that crashes on purpose, for start_failures.py (#374): the log gets what the window's
 *                  program would (start_report.h).
 *    Version:      0.1.0
 *    Created:      28-12-2026
 *    Modified:     28-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/log_file.h"
#include "app/start_report.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

int main(int argc, char** argv)
{
	if(argc != 3) { std::fprintf(stderr, "usage: %s <data folder> <throw|abort|illegal>\n", argv[0]); return 2; }
	saturn::app::LogFile log;
	std::string error;
	if(!log.open(argv[1], error)) { std::fprintf(stderr, "%s\n", error.c_str()); return 2; }
	saturn::app::reportTo(&log, false);
	saturn::app::catchCrashes();
	const char* kind = argv[2];
	// On a thread of its own, as the core's and the library's: nothing is installed there.
	if(std::strcmp(kind, "throw") == 0) std::thread([] { throw std::runtime_error("a thread's exception"); }).join();
	else if(std::strcmp(kind, "abort") == 0) std::abort();
#ifdef _WIN32
	// What a processor raises on an instruction it lacks.
	else if(std::strcmp(kind, "illegal") == 0) RaiseException(EXCEPTION_ILLEGAL_INSTRUCTION, EXCEPTION_NONCONTINUABLE, 0, nullptr);
#endif
	return 0;
}
