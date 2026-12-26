/**
 *    Name:         log_file.cpp
 *    Description:  chevoz's log file (#91): what std::cerr and std::clog say is written to a file with a time
 *                  prefix, line by line, without mixing lines from several threads.
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "app/log_file.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

namespace saturn
{
namespace app
{
std::string logTimestamp()
{
	using namespace std::chrono;
	const auto now = system_clock::now();
	const auto tt = system_clock::to_time_t(now);
	const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
	std::tm tm {};
#ifdef _WIN32
	localtime_s(&tm, &tt);
#else
	localtime_r(&tt, &tm);
#endif
	char buf[16];
	std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03d ", tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<int>(ms.count()));
	return buf;
}

int TeeBuf::overflow(int c)
{
	if(c == traits_type::eof()) return traits_type::not_eof(c);
	// The stream's own buffer too: it may be one that two threads can't write at once (a string's). Outside the
	// lock, app_log_file's two writers corrupted the heap in 15 of 60 runs.
	std::lock_guard<std::mutex> g(lock);
	original->sputc(traits_type::to_char_type(c));
	auto& line = lines[std::this_thread::get_id()];
	line += static_cast<char>(c);
	if(c == '\n') putLine(line);
	return c;
}

std::streamsize TeeBuf::xsputn(const char* s, std::streamsize n)
{
	std::lock_guard<std::mutex> g(lock);
	original->sputn(s, n);
	auto& line = lines[std::this_thread::get_id()];
	for(std::streamsize i = 0; i < n; i++)
	{
		line += s[i];
		if(s[i] == '\n') putLine(line);
	}
	return n;
}

// std::cerr is unit-buffered: it syncs after every insertion, so a sync only passes on. The pending pieces of a
// line are written when its newline comes, or by flushPending when the log closes.
int TeeBuf::sync()
{
	std::lock_guard<std::mutex> g(lock);
	original->pubsync();
	return 0;
}

void TeeBuf::flushPending()
{
	std::lock_guard<std::mutex> g(lock);
	for(auto& [id, line] : lines)
		if(!line.empty()) putLine(line);
}

void TeeBuf::putLine(std::string& line)
{
	// A line may end with "\r\n" (a terminal or a redirected stream); the file gets a single "\n".
	if(!line.empty() && line.back() == '\n') line.pop_back();
	if(!line.empty() && line.back() == '\r') line.pop_back();
	file << logTimestamp() << line << '\n';
	file.flush();
	wrote(line);
	line.clear();
}

bool LogFile::open(const std::string& dataFolder, std::string& error)
{
	if(dataFolder.empty())
	{
		error = "no data folder to write the log in";
		return false;
	}
	folderPath = (fs::path(dataFolder) / LOG_FOLDER).string();
	std::error_code ec;
	fs::create_directories(folderPath, ec);
	if(ec)
	{
		error = "cannot create the log folder: " + ec.message();
		return false;
	}
	filePath = (fs::path(folderPath) / LOG_FILE).string();
	if(fs::exists(filePath, ec))
	{
		const fs::path previous = fs::path(folderPath) / LOG_FILE_PREVIOUS;
		fs::remove(previous, ec);
		fs::rename(filePath, previous, ec);
	}
	file.open(filePath, std::ios::binary | std::ios::trunc);
	if(!file.is_open())
	{
		error = "cannot open the log file: " + filePath;
		return false;
	}
	kept.clear();
	cerrTee = std::make_unique<TeeBuf>(std::cerr.rdbuf(), file, lock, [this](const std::string& line) { keep(LogLevel::ERROR, line); });
	std::cerr.rdbuf(cerrTee.get());
	clogTee = std::make_unique<TeeBuf>(std::clog.rdbuf(), file, lock, [this](const std::string& line) { keep(LogLevel::INFO, line); });
	std::clog.rdbuf(clogTee.get());
	return true;
}

void LogFile::write(const std::string& text)
{
	if(!file.is_open()) return;
	std::lock_guard<std::mutex> g(lock);
	file << logTimestamp() << text << '\n';
	file.flush();
	keep(LogLevel::INFO, text);
}

void LogFile::keep(LogLevel level, const std::string& text)
{
	const char* source = LOG_SOURCES[0];
	if(text.rfind("SDL: ", 0) == 0) source = LOG_SOURCES[1];
	for(const char* named : { LOG_SOURCES[2], LOG_SOURCES[3] })
		if(text.rfind(named, 0) == 0) source = named;
	kept.push_back({ ++count, level, source, text });
	if(kept.size() > LOG_KEPT) kept.pop_front();
}

std::vector<LogLine> LogFile::linesAfter(uint64_t after)
{
	std::lock_guard<std::mutex> g(lock);
	std::vector<LogLine> out;
	for(const LogLine& line : kept)
		if(line.number > after) out.push_back(line);
	return out;
}

void LogFile::close()
{
	if(cerrTee)
	{
		std::cerr.flush();
		cerrTee->flushPending();
		if(std::cerr.rdbuf() == cerrTee.get())
			std::cerr.rdbuf(cerrTee->passedTo());
	}
	if(clogTee)
	{
		std::clog.flush();
		clogTee->flushPending();
		if(std::clog.rdbuf() == clogTee.get())
			std::clog.rdbuf(clogTee->passedTo());
	}
	cerrTee.reset();
	clogTee.reset();
	file.close();
}
}
}
