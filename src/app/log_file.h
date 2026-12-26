/**
 *    Name:         log_file.h
 *    Description:  chevoz's log file (#91): every run writes what the emulator says on std::cerr and std::clog to
 *                  a file in the data folder as well, so a player's bug report carries the log.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <fstream>
#include <deque>
#include <functional>
#include <vector>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <ostream>
#include <streambuf>
#include <string>
#include <thread>

namespace saturn
{
namespace app
{
	const char* const LOG_FOLDER = "logs";
	const char* const LOG_FILE = "chevoz.log";
	// The run before this one's log, kept beside it: the run that crashed is the one before the report.
	const char* const LOG_FILE_PREVIOUS = "chevoz.previous.log";

	// One line of the run's log as the development layer's panel reads it (#92).
	enum class LogLevel { INFO, ERROR };
	struct LogLine
	{
		uint64_t number;      // 1 for the run's first line; it only grows
		LogLevel level;       // std::cerr's lines are errors
		std::string source;   // one of LOG_SOURCES, from how the line starts
		std::string text;     // as in the file, without the time
	};
	// The sources a line can have: the emulator's own lines, SDL's, and each SH-2's SCI (#26, a program's own log).
	const char* const LOG_SOURCES[] = { "chevoz", "sdl", "sci master", "sci slave" };
	const size_t LOG_KEPT = 2000;   // lines held for the panel; the file has them all

	// A stream buffer that writes each line to the file, prefixed with the wall time "HH:MM:SS.mmm ", and passes
	// every character on to the stream's own buffer unchanged. Lines from several threads don't mix: a line is
	// written to the file whole, under a lock shared by every tee of one LogFile. The stream's own buffer is written
	// under it as well, since it needn't take two threads at once.
	class TeeBuf : public std::streambuf
	{
	public:
		// `wrote` is called with each line written to the file, under `lock`.
		TeeBuf(std::streambuf* original, std::ofstream& file, std::mutex& lock, std::function<void(const std::string&)> wrote)
			: original(original), file(file), lock(lock), wrote(std::move(wrote)) {}
		std::streambuf* passedTo() const { return original; }
		// Writes every thread's pending piece of a line (one with no newline yet): LogFile::close's, so the last
		// words of a run without a newline reach the file.
		void flushPending();
	protected:
		int overflow(int c) override;
		std::streamsize xsputn(const char* s, std::streamsize n) override;
		int sync() override;
	private:
		void putLine(std::string& line);   // called with `lock` held
		std::streambuf* original;
		std::ofstream& file;
		std::mutex& lock;
		std::function<void(const std::string&)> wrote;
		// The characters since the last '\n', one string per thread: a line written in pieces ("a" << 3 << "\n")
		// by two threads at once would otherwise mix their pieces. Guarded by `lock`.
		std::map<std::thread::id, std::string> lines;
	};

	class LogFile
	{
	public:
		~LogFile() { close(); }
		// Creates <dataFolder>/logs, renames an existing chevoz.log to chevoz.previous.log (replacing the older one),
		// opens a new chevoz.log and tees std::cerr and std::clog into it. False with the reason in `error` (an
		// empty dataFolder is an error: there is nowhere to write).
		bool open(const std::string& dataFolder, std::string& error);
		// Writes one line to the file (prefixed like the tees' lines), for what isn't said on a stream: SDL's log.
		void write(const std::string& text);
		// Puts std::cerr's and std::clog's own buffers back and closes the file (what is pending is flushed).
		void close();
		bool isOpen() const { return file.is_open(); }
		const std::string& path() const { return filePath; }
		const std::string& folder() const { return folderPath; }
		// The lines after number `after`, oldest first, of the last LOG_KEPT written since open().
		std::vector<LogLine> linesAfter(uint64_t after);
	private:
		std::ofstream file;
		std::mutex lock;
		void keep(LogLevel level, const std::string& text);   // called with `lock` held
		std::deque<LogLine> kept;                             // guarded by `lock`
		uint64_t count = 0;
		std::unique_ptr<TeeBuf> cerrTee, clogTee;
		std::string filePath, folderPath;
	};

	// "HH:MM:SS.mmm " of the local wall time: the prefix of every line of the file.
	std::string logTimestamp();
}
}
