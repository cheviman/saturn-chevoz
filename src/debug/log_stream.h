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

#include <cctype>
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
	// The chips the log is filtered by: a line is a chip's when it names it.
	const char* const LOG_CHIPS[] = { "master", "slave", "68000", "SCU", "VDP1", "VDP2", "SCSP", "SMPC", "CD block" };

	// A line's source and frame, from how it starts.
	inline LogLine logLineOf(LogLevel level, const std::string& text)
	{
		const char* source = LOG_SOURCES[0];
		if(text.rfind("SDL: ", 0) == 0) source = LOG_SOURCES[1];
		for(const char* named : { LOG_SOURCES[2], LOG_SOURCES[3], LOG_SOURCES[4], LOG_SOURCES[5], LOG_SOURCES[6] })
			if(text.rfind(std::string(named) + " ", 0) == 0) source = named;
		int64_t frame = -1;
		const size_t at = text.find(" f=");
		if(at != std::string::npos && at == std::string(source).size()) frame = std::strtoll(text.c_str() + at + 3, nullptr, 10);
		return { 0, frame, level, source, text };
	}

	// Does the line name the chip, as a word, in either case? The CD block's own source is all its.
	inline bool lineNamesChip(const LogLine& line, const std::string& chip)
	{
		if(chip == "CD block" && line.source == "cdblock") return true;
		const auto lower = [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };
		const auto part = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
		const std::string& text = line.text;
		for(size_t i = 0; i + chip.size() <= text.size(); i++)
		{
			size_t k = 0;
			while(k < chip.size() && lower(text[i + k]) == lower(chip[k])) k++;
			if(k == chip.size() && (i == 0 || !part(text[i - 1])) && (i + k == text.size() || !part(text[i + k]))) return true;
		}
		return false;
	}

	// The lines of a chip and of a range of frames; empty and -1: any. A range leaves out the lines that say no frame.
	struct LogFilter
	{
		std::string chip;
		int64_t from = -1, to = -1;
		bool passes(const LogLine& line) const
		{
			if(from >= 0 && line.frame < from) return false;
			if(to >= 0 && (line.frame < 0 || line.frame > to)) return false;
			return chip.empty() || lineNamesChip(line, chip);
		}
	};

	class LogStream
	{
	public:
		void add(LogLevel level, const std::string& text)
		{
			LogLine line = logLineOf(level, text);
			std::lock_guard<std::mutex> g(lock_);
			line.number = ++count_;
			kept_.push_back(std::move(line));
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
