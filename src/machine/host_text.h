/**
 *    Name:         host_text.h
 *    Description:  The host's paths and texts as UTF-8 (#356). On Windows path::string() throws for a name the
 *                  ANSI code page can't write, and the system's messages come in that code page's bytes; on every
 *                  system a path is shown and listed by utf8Of, and opened from the path itself.
 *    Version:      0.1.1
 *    Created:      27-12-2026
 *    Modified:     27-12-2026 (0.1.1: arguments and paths as UTF-8, #356), 27-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace saturn
{
	bool isUtf8(const std::string& text);

	// `text` as valid UTF-8, for what goes out as UTF-8 whatever it came from: what is UTF-8 stays; a byte that isn't
	// is read in the ANSI code page on Windows (a name of a cue, a message of the system), and is U+FFFD elsewhere.
	std::string utf8Clean(const std::string& text);

	// A path's text, never throwing: UTF-8 on Windows, where an unpaired surrogate becomes U+FFFD; elsewhere the
	// name's own bytes, which open the file again.
	std::string utf8Of(const std::filesystem::path& path);

	// The path a UTF-8 text names, never throwing. A text that isn't UTF-8 is read in the ANSI code page (argv's).
	std::filesystem::path pathFromUtf8(const std::string& text);

	// The program's arguments as UTF-8. On Windows from the wide command line: main()'s argv is in the ANSI code page,
	// where a letter outside it arrives as '?'. Elsewhere argv's own bytes.
	std::vector<std::string> hostArgs(int argc, char** argv);

	// The system's message for an error, in UTF-8.
	std::string systemText(const std::error_code& error);
}
