/**
 *    Name:         mcp_files.h
 *    Description:  The files an MCP client names (#357): the client is an agent that may have read text that isn't the
 *                  user's, so every one of them is inside one folder, the project's or --files', and what is written is
 *                  a new file. saturn-fullset's path_within() and write_new_file() (tools/janus/host.c, 751b4ef1f,
 *                  cheviman/saturn-fullset#900), so both servers behave alike; a change there is made here.
 *    Version:      0.1.0
 *    Created:      27-12-2026
 *    Modified:     27-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

namespace saturn
{
	struct Json;

	// The folder a server's clients' files are in: `given` (--files) when not empty, else the current folder when it is
	// a project's (it holds a CMakeLists.txt); else none, "" (started anywhere else, as in a home folder, the current
	// folder isn't the client's to read). False with `given` not a folder.
	bool mcpFilesFolder(const std::filesystem::path& given, std::filesystem::path& folder);

	// The path of a file inside `folder` for the UTF-8 `path` a client gave: relative to the folder, or absolute and
	// under it. Empty with the reason in `why` for one that leaves the folder, one with "..", a link on the way or at
	// its end, a network or device path, and a name Windows reads as something else (a device's, a file's stream, one
	// that ends in a dot or a space), the same on every platform. The file may not be there; its folder must be.
	std::filesystem::path mcpPathWithin(const std::filesystem::path& folder, const std::string& path, std::string& why);

	// What a load opens because of a path the client named (a cue's FILE, a folder's image, a file beside a program) is
	// held to the same rule, asked just before each open. An empty `folder` holds nothing back: the user's own loads.
	// False with the reason, which names the file.
	bool mcpAllows(const std::filesystem::path& folder, const std::filesystem::path& file, std::string& why);
	// The same for a folder that is read or copied whole, and everything in it.
	bool mcpAllowsTree(const std::filesystem::path& folder, const std::filesystem::path& tree, std::string& why);

	// Every path in a tool call's arguments (load's bios, disc, cdblock_firmware and ip; elf; the file of screenshot,
	// save_state, load_state and heaps), replaced by the one inside `folder`. False with the reason when one isn't
	// taken, or isn't a file or a folder (a pipe or a device never ends). An empty string names no file and stays.
	bool mcpCheckPaths(const std::string& tool, Json& arguments, const std::filesystem::path& folder, std::string& why);

	// A new file, never one that is there nor through a link: 0, 1 when something has that name, -1 when it can't be
	// written, and then nothing is left.
	int writeNewFile(const std::filesystem::path& path, const void* data, size_t size);
}
