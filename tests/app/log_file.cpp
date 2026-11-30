/**
 *    Name:         log_file.cpp
 *    Description:  saturn's log file (#264): what std::cerr and std::clog say lands in the file, line by line with
 *                  the time, still reaches the stream, survives two threads writing at once, and the run before's log
 *                  is kept as saturn.previous.log.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "app/log_file.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace saturn::app;

static int failures = 0;

static void expect(bool ok, const std::string& what)
{
	if(ok) return;
	std::cout << "FAIL " << what << std::endl;
	failures++;
}

static std::vector<std::string> lines(const fs::path& p)
{
	std::ifstream in(p, std::ios::binary);
	std::vector<std::string> out;
	std::string l;
	while(std::getline(in, l)) out.push_back(l);
	return out;
}

int main(int argc, char** argv)
{
	const fs::path folder = fs::path(argc > 1 ? argv[1] : ".") / "log-file-test";
	std::error_code ec;
	fs::remove_all(folder, ec);
	const fs::path logPath = folder / LOG_FOLDER / LOG_FILE;
	const fs::path previousPath = folder / LOG_FOLDER / LOG_FILE_PREVIOUS;

	std::string error;
	{
		LogFile empty;
		expect(!empty.open("", error) && !error.empty(), "an empty data folder is an error");
	}

	// std::cerr is caught into a string as well, to see the characters still reach the stream's own buffer.
	std::ostringstream seen;
	std::streambuf* realCerr = std::cerr.rdbuf(seen.rdbuf());
	{
		LogFile log;
		expect(log.open(folder.string(), error), "open: " + error);
		expect(log.path() == logPath.string(), "the log is <data>/logs/saturn.log");
		expect(log.folder() == (folder / LOG_FOLDER).string(), "its folder is <data>/logs");
		std::cerr << "HEADLESS: first line" << std::endl;
		std::cerr << "a line in " << 3 << " pieces\n";
		std::clog << "from clog" << std::endl;
		log.write("from write");
		std::cerr << "no newline at the end";
		// Two threads at once: no line of the file mixes two writers.
		auto writer = [](const char* tag) { for(int i = 0; i < 200; i++) std::cerr << tag << " " << i << " end\n"; };
		std::thread a(writer, "thread-A"), b(writer, "thread-B");
		a.join();
		b.join();
		log.close();
		expect(std::cerr.rdbuf() == seen.rdbuf(), "close puts std::cerr's own buffer back");
	}
	std::cerr.rdbuf(realCerr);

	const std::string passed = seen.str();
	expect(passed.find("HEADLESS: first line\n") != std::string::npos, "the stream still gets its characters");
	expect(passed.find("a line in 3 pieces\n") != std::string::npos, "a line written in pieces reaches the stream");

	const std::vector<std::string> got = lines(logPath);
	const std::regex stamped(R"(^\d\d:\d\d:\d\d\.\d\d\d (.*)$)");
	std::vector<std::string> bodies;
	bool allStamped = true;
	for(const std::string& l : got)
	{
		std::smatch m;
		if(std::regex_match(l, m, stamped)) bodies.push_back(m[1]);
		else allStamped = false;
	}
	expect(allStamped, "every line of the file starts with HH:MM:SS.mmm and a space");
	auto has = [&](const std::string& body) { for(const auto& b : bodies) if(b == body) return true; return false; };
	expect(has("HEADLESS: first line"), "a std::cerr line is in the file");
	expect(has("a line in 3 pieces"), "a line written in pieces is one line of the file");
	expect(has("from clog"), "std::clog is in the file");
	expect(has("from write"), "write() is in the file");
	expect(has("no newline at the end"), "close writes the last line even without its newline");
	int threadLines = 0;
	const std::regex threadLine(R"(^thread-[AB] \d+ end$)");
	for(const auto& b : bodies)
	{
		if(b.rfind("thread-", 0) != 0) continue;
		if(std::regex_match(b, threadLine)) threadLines++;
		else expect(false, "a line mixes two threads: " + b);
	}
	expect(threadLines == 400, "both threads' 400 lines are whole, got " + std::to_string(threadLines));

	// A second run keeps the first one's log as saturn.previous.log.
	{
		LogFile log;
		expect(log.open(folder.string(), error), "open again: " + error);
		std::clog << "second run" << std::endl;
		log.close();
	}
	std::clog.flush();
	const std::vector<std::string> previous = lines(previousPath);
	bool firstKept = false;
	for(const auto& l : previous) if(l.find("HEADLESS: first line") != std::string::npos) firstKept = true;
	expect(firstKept, "the run before's log is saturn.previous.log");
	const std::vector<std::string> second = lines(logPath);
	expect(second.size() == 1 && second[0].find("second run") != std::string::npos, "the new log holds only the new run");

	fs::remove_all(folder, ec);
	if(failures) { std::cout << failures << " failure(s)" << std::endl; return 1; }
	std::cout << "log_file: ok" << std::endl;
	return 0;
}
