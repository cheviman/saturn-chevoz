/**
 *    Name:         proposal.h
 *    Description:  What is missing, written as an issue (#11): the title, the milestone, what was needed, where it came
 *                  up and its Done when, with the emulator's evidence as it stands (memory dumps, registers, the last
 *                  PCs, a screenshot), in a folder of its own. Filing it is a second, separate call.
 *    Version:      0.1.0
 *    Created:      09-12-2026
 *    Modified:     09-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "debug/debugger.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace saturn
{
namespace debug
{
	struct DumpRange
	{
		uint32_t address;
		size_t length;
	};

	// The texts are UTF-8; title and milestone are one line each.
	struct Proposal
	{
		std::string title, milestone;
		std::string needed, where, doneWhen;
		std::vector<DumpRange> dumps;
		Cpu cpu = Cpu::Master;          // whose own areas a dump reads
	};

	struct WrittenProposal
	{
		std::filesystem::path folder, body;
		std::vector<std::string> files;  // the names in the folder
	};

	// Writes the proposal into a new folder under `into`, named after the title; nothing there is replaced. The evidence
	// is that of the machine as it stands, read without changing it; with no machine loaded there is none. Throws
	// DebugError, with nothing written, when a field is empty or a dump can't be read.
	WrittenProposal writeProposal(const Proposal& proposal, const Session& session, const std::filesystem::path& into);

	// Files a written proposal with GitHub's CLI: `gh` issue create in `repo` (owner/name), its body the folder's
	// body.md. The program is run directly, with no shell, so no text of the proposal is read as a command; on Windows a
	// .bat or .cmd, which goes through cmd.exe, is refused. `gh` is a full path, never looked for. Returns what it printed (the issue's URL). Throws DebugError
	// when it can't be run or fails. gh attaches no files: the dumps and the screenshot stay in the folder, and the body
	// carries the registers, the PCs and each dump's first bytes.
	std::string fileProposal(const Proposal& proposal, const WrittenProposal& written, const std::filesystem::path& gh,
		const std::filesystem::path& repo);
}
}
