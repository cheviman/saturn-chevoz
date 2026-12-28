/**
 *    Name:         start_report.cpp
 *    Description:  The failures the window says in a message box and its log (#374, start_report.h).
 *    Version:      0.1.0
 *    Created:      28-12-2026
 *    Modified:     28-12-2026
 *    Author:       Sebastian Toyos
 */

#include "app/start_report.h"
#include "app/log_file.h"

#include <SDL3/SDL.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iostream>

#ifdef _WIN32
#include <windows.h>
#endif

namespace saturn
{
namespace app
{
	static const LogFile* reportLog = nullptr;
	static bool reportUnattended = false;

	void reportTo(const LogFile* log, bool unattended)
	{
		reportLog = log;
		reportUnattended = unattended;
	}

	void reportFailure(const std::string& what)
	{
		std::cerr << "chevoz: " << what << std::endl;
		const char* quiet = SDL_getenv(NO_MESSAGE_BOX_ENV);
		if(reportUnattended || (quiet && std::strcmp(quiet, "0") != 0))
		{
			std::cerr << "chevoz: message box not shown (nobody at the screen)" << std::endl;
			return;
		}
		std::string text = what;
		if(reportLog && reportLog->isOpen()) text += "\n\nThe log: " + reportLog->path();
		// Works before SDL_Init and when it failed (SDL_messagebox.h).
		if(!SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "chevoz", text.c_str(), nullptr))
			std::cerr << "chevoz: the message box couldn't be shown: " << SDL_GetError() << std::endl;
	}

	// std::terminate ends in abort(), and each thread has its own terminate handler on MSVC, so the one place every
	// thread's uncaught exception passes is SIGABRT, which abort() raises on the thread that calls it.
	static void onAbort(int)
	{
		std::signal(SIGABRT, SIG_DFL);
		std::string what = "chevoz stopped on an internal error";
		if(const std::exception_ptr error = std::current_exception())
		{
			try { std::rethrow_exception(error); }
			catch(const std::exception& e) { what += std::string(": ") + e.what(); }
			catch(...) {}
		}
		reportFailure(what);
		std::_Exit(EXIT_CRASHED);
	}

#ifdef _WIN32
	static LONG WINAPI onException(EXCEPTION_POINTERS* info)
	{
		SetUnhandledExceptionFilter(nullptr);   // a crash inside the report ends the program
		const DWORD code = info->ExceptionRecord->ExceptionCode;
		const char* address = static_cast<const char*>(info->ExceptionRecord->ExceptionAddress);
		HMODULE module = nullptr;
		char path[MAX_PATH] = "an unknown module";
		if(GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, address, &module))
			GetModuleFileNameA(module, path, sizeof path);
		const char* name = std::strrchr(path, '\\');
		char text[512];
		std::snprintf(text, sizeof text, "chevoz crashed: exception 0x%08lX%s at %s+0x%llX", code,
			code == EXCEPTION_ILLEGAL_INSTRUCTION ? " (an instruction this processor doesn't have)" : "",
			name ? name + 1 : path, (unsigned long long)(module ? address - reinterpret_cast<const char*>(module) : 0));
		reportFailure(text);
		TerminateProcess(GetCurrentProcess(), EXIT_CRASHED);
		return EXCEPTION_EXECUTE_HANDLER;
	}
#endif

	void catchCrashes()
	{
		std::signal(SIGABRT, onAbort);
#ifdef _WIN32
		// Without this abort() shows its own dialog or hands the process to Windows' error reporting.
		_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
		SetUnhandledExceptionFilter(onException);
#endif
	}

	std::string machineLine()
	{
		std::string line = std::string(SDL_GetPlatform()) + ", " + std::to_string(SDL_GetNumLogicalCPUCores()) + " logical processors, " +
			std::to_string(SDL_GetSystemRAM()) + " MB, SSE4.2 " + (SDL_HasSSE42() ? "yes" : "no") + ", AVX2 " + (SDL_HasAVX2() ? "yes" : "no");
		return line;
	}
}
}
