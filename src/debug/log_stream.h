/**
 *    Name:         log_stream.h
 *    Description:  The run's one log (#92), which every face reads: the window's "Log" panel and file, the headless's
 *                  stderr, the MCP's `log` and Saturn Explorer's log section. A line has a level, a source and, when it
 *                  says one, its frame. The store only holds lines: who writes them doesn't touch the machine.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace saturn
{
namespace debug
{
	enum class LogLevel { INFO, ERROR };
	struct LogLine
	{
		uint64_t number;      // 1 for the process's first line; it only grows
		int64_t frame;        // the frame the line says ("f=N:"), -1 when it says none
		LogLevel level;
		std::string source;   // one of LOG_SOURCES, from how the line starts
		std::string text;
	};
	// The sources a line can have: the emulator's own lines (alerts among them), SDL's, each SH-2's SCI (#26, a
	// program's own log) and those a run turns on (debug/log_taps.h).
	const char* const LOG_SOURCES[] = { "chevoz", "sdl", "sci master", "sci slave", "mmio", "cdblock", "loader" };
	const size_t LOG_KEPT = 2000;   // lines held

	class LogStream
	{
	public:
		void add(LogLevel level, const std::string& text)
		{
			const char* source = LOG_SOURCES[0];
			if(text.rfind("SDL: ", 0) == 0) source = LOG_SOURCES[1];
			for(const char* named : { LOG_SOURCES[2], LOG_SOURCES[3], LOG_SOURCES[4], LOG_SOURCES[5], LOG_SOURCES[6] })
				if(text.rfind(std::string(named) + " ", 0) == 0) source = named;
			int64_t frame = -1;
			const size_t at = text.find(" f=");
			if(at != std::string::npos && at == std::string(source).size()) frame = std::strtoll(text.c_str() + at + 3, nullptr, 10);
			std::lock_guard<std::mutex> g(lock_);
			kept_.push_back({ ++count_, frame, level, source, text });
			if(kept_.size() > LOG_KEPT) kept_.pop_front();
		}
		// The lines after number `after`, oldest first, of the last LOG_KEPT.
		std::vector<LogLine> linesAfter(uint64_t after) const
		{
			std::lock_guard<std::mutex> g(lock_);
			std::vector<LogLine> out;
			for(const LogLine& line : kept_)
				if(line.number > after) out.push_back(line);
			return out;
		}
		// Forgets the lines held; the numbers go on.
		void clear()
		{
			std::lock_guard<std::mutex> g(lock_);
			kept_.clear();
		}
	private:
		mutable std::mutex lock_;
		std::deque<LogLine> kept_;
		uint64_t count_ = 0;
	};

	// The process's log: one machine per process, one log.
	inline LogStream& runLog()
	{
		static LogStream stream;
		return stream;
	}
}
}
