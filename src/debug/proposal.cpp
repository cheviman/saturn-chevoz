/**
 *    Name:         proposal.cpp
 *    Description:  The proposal of what is missing and its filing (proposal.h, #7).
 *    Version:      0.1.0
 *    Created:      09-12-2026
 *    Modified:     09-12-2026
 *    Author:       Sebastian Toyos
 */
#include "debug/proposal.h"
#include "machine/host_text.h"

#include "machine/json.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace saturn
{
namespace debug
{
namespace
{
	// GitHub's longest issue title.
	constexpr size_t TITLE_MAX = 256;
	// A proposal's dumps: enough for the ranges of one gap, and a body a person can read.
	constexpr size_t DUMPS_MAX = 8;
	// The longest dump: what one MCP read gives (64 KiB).
	constexpr size_t DUMP_MAX = 0x10000;
	// A dump's bytes shown in the body (the file holds them all), 16 to a line.
	constexpr size_t PREVIEW_BYTES = 256;
	constexpr size_t LINE_BYTES = 16;
	// The folder's name: the title's first letters; "-2", "-3"... when taken.
	constexpr size_t SLUG_MAX = 48;
	constexpr int FOLDER_TRIES = 1000;

	struct Dump
	{
		DumpRange range;
		std::vector<uint8_t> bytes;
	};

	std::string hex8(uint32_t value)
	{
		char text[9];
		std::snprintf(text, sizeof text, "%08X", value);
		return text;
	}

	bool blank(const std::string& text)
	{
		return text.find_first_not_of(" \t\r\n") == std::string::npos;
	}

	void checkLine(const std::string& text, const char* what)
	{
		if(blank(text)) throw DebugError(std::string("proposal: ") + what + " is empty");
		if(text.find_first_of("\r\n") != std::string::npos) throw DebugError(std::string("proposal: ") + what + " is more than one line");
	}

	std::string slugOf(const std::string& title)
	{
		std::string slug;
		for(char c : title)
		{
			if(c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
			const bool kept = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
			if(kept) slug += c;
			else if(!slug.empty() && slug.back() != '-') slug += '-';
			if(slug.size() >= SLUG_MAX) break;
		}
		while(!slug.empty() && slug.back() == '-') slug.pop_back();
		return slug.empty() ? "proposal" : slug;
	}

	std::filesystem::path newFolder(const std::filesystem::path& into, const std::string& slug)
	{
		std::error_code error;
		std::filesystem::create_directories(into, error);
		if(error) throw DebugError("proposal: can't make " + into.u8string() + ": " + systemText(error));
		for(int i = 1; i <= FOLDER_TRIES; i++)
		{
			const std::filesystem::path folder = into / (i == 1 ? slug : slug + "-" + std::to_string(i));
			if(std::filesystem::exists(folder, error)) continue;
			// False when another one made it first.
			if(std::filesystem::create_directory(folder, error)) return folder;
			if(error) throw DebugError("proposal: can't make " + folder.u8string() + ": " + systemText(error));
		}
		throw DebugError("proposal: no free folder for " + slug + " in " + into.u8string());
	}

	void writeFile(WrittenProposal& written, const std::string& name, const char* data, size_t size)
	{
		std::ofstream out(written.folder / name, std::ios::binary);
		out.write(data, static_cast<std::streamsize>(size));
		out.flush();
		if(!out) throw DebugError("proposal: can't write " + (written.folder / name).u8string());
		written.files.push_back(name);
	}

	void writeText(WrittenProposal& written, const std::string& name, const std::string& text)
	{
		writeFile(written, name, text.data(), text.size());
	}

	std::string registersText(const Registers& reg, const char* cpuName)
	{
		std::string out = std::string(cpuName) + (reg.running ? "" : " (off)") + (reg.halted ? " (halted)" : "") + (reg.sleeping ? " (sleeping)" : "") + "\n";
		out += "  PC=" + hex8(reg.pc) + " PR=" + hex8(reg.pr) + " SR=" + hex8(reg.sr) + " GBR=" + hex8(reg.gbr)
			+ " VBR=" + hex8(reg.vbr) + " MACH=" + hex8(reg.mach) + " MACL=" + hex8(reg.macl) + " cycles=" + std::to_string(reg.cycles) + "\n";
		for(int i = 0; i < 16; i++)
		{
			out += (i % 8 == 0) ? "  " : " ";
			out += "R" + std::to_string(i) + "=" + hex8(reg.r[i]);
			if(i % 8 == 7) out += "\n";
		}
		return out;
	}

	std::string historyText(Cpu cpu, const char* cpuName)
	{
		std::string out = cpuName;
		out += ":";
		for(const uint32_t pc : pcHistory(cpu)) out += " " + hex8(pc);
		return out + "\n";
	}

	std::string hexDump(const Dump& dump, size_t bytes)
	{
		std::string out;
		for(size_t i = 0; i < bytes; i++)
		{
			if(i % LINE_BYTES == 0) out += hex8(dump.range.address + static_cast<uint32_t>(i)) + " ";
			char text[4];
			std::snprintf(text, sizeof text, " %02x", dump.bytes[i]);
			out += text;
			if(i % LINE_BYTES == LINE_BYTES - 1 || i + 1 == bytes) out += "\n";
		}
		return out;
	}

	std::string dumpName(const Dump& dump)
	{
		return "dump-" + hex8(dump.range.address) + "-" + std::to_string(dump.range.length) + ".bin";
	}

#ifdef _WIN32
	// An argument as the C runtime and CommandLineToArgvW read it back: quoted, a quote and the backslashes before it
	// escaped.
	std::wstring quoted(const std::wstring& argument)
	{
		std::wstring out = L"\"";
		size_t slashes = 0;
		for(const wchar_t c : argument)
		{
			if(c == L'\\') slashes++;
			else
			{
				if(c == L'"') out.append(slashes + 1, L'\\');
				slashes = 0;
			}
			out += c;
		}
		out.append(slashes, L'\\');
		return out + L"\"";
	}

	// CreateProcessW runs a .bat or .cmd through cmd.exe, which reads that quoting its own way: a text of the proposal
	// would be run as a command. Windows drops a name's trailing dots and spaces, so they don't hide the extension.
	bool isBatchFile(std::wstring name)
	{
		while(!name.empty() && (name.back() == L'.' || name.back() == L' ')) name.pop_back();
		if(name.size() < 4) return false;
		const wchar_t* extension = name.c_str() + name.size() - 4;
		return _wcsicmp(extension, L".bat") == 0 || _wcsicmp(extension, L".cmd") == 0;
	}

	// Runs argv[0] with no shell, its input empty, and waits; `output` is its stdout and stderr. argv[0] is a full path
	// (fileProposal), to which CreateProcessW appends nothing: the extension seen is the one run.
	int runProgram(const std::vector<std::filesystem::path::string_type>& argv, std::string& output)
	{
		if(isBatchFile(argv[0]))
			throw DebugError("proposal: " + std::filesystem::path(argv[0]).u8string() + " is a batch file, which Windows runs "
				"through cmd.exe: give the program itself (gh.exe)");
		std::wstring line;
		for(const auto& argument : argv) line += (line.empty() ? L"" : L" ") + quoted(argument);
		SECURITY_ATTRIBUTES inherited{ sizeof inherited, nullptr, TRUE };
		HANDLE read = nullptr, write = nullptr;
		if(!CreatePipe(&read, &write, &inherited, 0)) throw DebugError("proposal: no pipe for the program");
		SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
		const HANDLE nothing = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited, OPEN_EXISTING, 0, nullptr);
		STARTUPINFOW startup{};
		startup.cb = sizeof startup;
		startup.dwFlags = STARTF_USESTDHANDLES;
		startup.hStdInput = nothing;
		startup.hStdOutput = write;
		startup.hStdError = write;
		PROCESS_INFORMATION process{};
		const BOOL started = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
		const DWORD failure = started ? 0 : GetLastError();
		CloseHandle(write);
		if(nothing != INVALID_HANDLE_VALUE) CloseHandle(nothing);
		if(!started)
		{
			CloseHandle(read);
			throw DebugError("proposal: can't run " + std::filesystem::path(argv[0]).u8string() + " (error " + std::to_string(failure) + ")");
		}
		char buffer[4096];
		DWORD got = 0;
		while(ReadFile(read, buffer, sizeof buffer, &got, nullptr) && got) output.append(buffer, got);
		CloseHandle(read);
		WaitForSingleObject(process.hProcess, INFINITE);
		DWORD code = 1;
		GetExitCodeProcess(process.hProcess, &code);
		CloseHandle(process.hThread);
		CloseHandle(process.hProcess);
		return static_cast<int>(code);
	}
#else
	// Runs argv[0] with no shell, its input empty, and waits; `output` is its stdout and stderr.
	int runProgram(const std::vector<std::filesystem::path::string_type>& argv, std::string& output)
	{
		int ends[2];
		if(pipe(ends) != 0) throw DebugError("proposal: no pipe for the program");
		posix_spawn_file_actions_t actions;
		posix_spawn_file_actions_init(&actions);
		posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
		posix_spawn_file_actions_adddup2(&actions, ends[1], 1);
		posix_spawn_file_actions_adddup2(&actions, ends[1], 2);
		posix_spawn_file_actions_addclose(&actions, ends[0]);
		posix_spawn_file_actions_addclose(&actions, ends[1]);
		std::vector<std::string> copy(argv.begin(), argv.end());
		std::vector<char*> pointers;
		for(auto& argument : copy) pointers.push_back(argument.data());
		pointers.push_back(nullptr);
		pid_t child = 0;
		const int failure = posix_spawnp(&child, pointers[0], &actions, nullptr, pointers.data(), environ);
		posix_spawn_file_actions_destroy(&actions);
		close(ends[1]);
		if(failure != 0)
		{
			close(ends[0]);
			throw DebugError("proposal: can't run " + copy[0] + " (error " + std::to_string(failure) + ")");
		}
		char buffer[4096];
		for(;;)
		{
			const ssize_t got = read(ends[0], buffer, sizeof buffer);
			if(got > 0) output.append(buffer, static_cast<size_t>(got));
			else if(got == 0 || errno != EINTR) break;
		}
		close(ends[0]);
		int status = 0;
		while(waitpid(child, &status, 0) < 0)
		{
			if(errno != EINTR) return -1;
		}
		return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	}
#endif
}

	WrittenProposal writeProposal(const Proposal& proposal, const Session& session, const std::filesystem::path& into)
	{
		checkLine(proposal.title, "title");
		checkLine(proposal.milestone, "milestone");
		if(proposal.title.size() > TITLE_MAX) throw DebugError("proposal: the title is longer than " + std::to_string(TITLE_MAX) + " bytes");
		if(blank(proposal.needed)) throw DebugError("proposal: what was needed is empty");
		if(blank(proposal.where)) throw DebugError("proposal: where it came up is empty");
		if(blank(proposal.doneWhen)) throw DebugError("proposal: Done when is empty");
		if(proposal.dumps.size() > DUMPS_MAX) throw DebugError("proposal: more than " + std::to_string(DUMPS_MAX) + " dumps");
		if(!proposal.dumps.empty() && !session.loaded()) throw DebugError("proposal: nothing is loaded to dump");

		// All the evidence first: a range that can't be read leaves no half folder.
		std::vector<Dump> dumps;
		for(const DumpRange& range : proposal.dumps)
		{
			if(range.length < 1 || range.length > DUMP_MAX) throw DebugError("proposal: a dump's length is 1 to " + std::to_string(DUMP_MAX));
			dumps.push_back({ range, readMemory(range.address, range.length, proposal.cpu) });
		}
		std::string registers, history, noShot;
		Screenshot shot;
		if(session.loaded())
		{
			registers = registersText(readRegisters(Cpu::Master), "master") + registersText(readRegisters(Cpu::Slave), "slave");
			history = historyText(Cpu::Master, "master") + historyText(Cpu::Slave, "slave");
			try { shot = screenshot(); }
			catch(const DebugError& e) { noShot = e.what(); }
		}

		WrittenProposal written;
		written.folder = newFolder(into, slugOf(proposal.title));
		written.body = written.folder / "body.md";

		std::string body = "## What was needed\n\n" + proposal.needed + "\n\n## Where it came up\n\n" + proposal.where + "\n";
		if(session.loaded())
		{
			const DiscInfo& disc = session.disc();
			body += "\nThe emulator when this was proposed: frame " + std::to_string(session.frame()) + ", ";
			body += disc.title.empty() ? "no disc" : "disc \"" + disc.title + "\" (" + disc.product + ")";
			body += ", cartridge " + (disc.cartridge.empty() ? std::string("none") : disc.cartridge) + ", "
				+ std::to_string(writesMade()) + " memory writes made by the debugger.\n";
			if(!session.fault().empty()) body += "\nIt had stopped: " + session.fault() + "\n";
		}
		body += "\n## Done when\n\n" + proposal.doneWhen + "\n\n## Evidence\n\n";
		if(!session.loaded()) body += "No machine was loaded: no dump, trace or screenshot.\n";
		else
		{
			body += "The last 16 PCs, oldest first:\n\n```\n" + history + "```\n\nRegisters:\n\n```\n" + registers + "```\n";
			writeText(written, "trace.txt", history);
			writeText(written, "registers.txt", registers);
			for(const Dump& dump : dumps)
			{
				const size_t shown = std::min(PREVIEW_BYTES, dump.bytes.size());
				body += "\nMemory " + hex8(dump.range.address) + ", " + std::to_string(dump.bytes.size()) + " bytes";
				if(shown < dump.bytes.size()) body += ", the first " + std::to_string(shown);
				body += " (`" + dumpName(dump) + "`):\n\n```\n" + hexDump(dump, shown) + "```\n";
				writeFile(written, dumpName(dump), reinterpret_cast<const char*>(dump.bytes.data()), dump.bytes.size());
			}
			if(noShot.empty())
			{
				body += "\nScreenshot of the frame: `screenshot.png` in the proposal's folder.\n";
				writeFile(written, "screenshot.png", reinterpret_cast<const char*>(shot.png.data()), shot.png.size());
			}
			else body += "\nNo screenshot: " + noShot + "\n";
		}
		writeText(written, "body.md", body);

		std::vector<Json> files;
		for(const std::string& name : written.files) files.push_back(jsonString(name));
		const Json summary = jsonObject({
			{ "title", jsonString(proposal.title) },
			{ "milestone", jsonString(proposal.milestone) },
			{ "frame", jsonNumber(static_cast<double>(session.frame())) },
			{ "files", jsonArray(files) }
		});
		writeText(written, "proposal.json", writeJson(summary) + "\n");
		return written;
	}

	std::string fileProposal(const Proposal& proposal, const WrittenProposal& written, const std::filesystem::path& gh,
		const std::filesystem::path& repo)
	{
		// Windows looks for a bare name in the current folder before PATH: a gh.exe lying in the project would be run.
		if(!gh.is_absolute())
			throw DebugError("proposal: --gh takes the program's full path, not " + gh.u8string());
		const auto text = [](const std::string& utf8) { return std::filesystem::u8path(utf8).native(); };
		const std::vector<std::filesystem::path::string_type> argv = {
			gh.native(), text("issue"), text("create"), text("--repo"), repo.native(), text("--title"), text(proposal.title),
			text("--milestone"), text(proposal.milestone), text("--body-file"), written.body.native()
		};
		std::string output;
		const int code = runProgram(argv, output);
		while(!output.empty() && (output.back() == '\n' || output.back() == '\r')) output.pop_back();
		if(code != 0) throw DebugError("proposal: " + gh.u8string() + " failed (" + std::to_string(code) + "): " + output);
		return output;
	}
}
}
