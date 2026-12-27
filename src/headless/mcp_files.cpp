/**
 *    Name:         mcp_files.cpp
 *    Description:  headless/mcp_files.h (#357).
 *    Version:      0.1.0
 *    Created:      27-12-2026
 *    Modified:     27-12-2026
 *    Author:       Sebastian Toyos
 */
#include "headless/mcp_files.h"

#include "machine/host_text.h"
#include "machine/json.h"

#include <cctype>
#include <cstring>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace saturn
{
	namespace fs = std::filesystem;

	namespace
	{
		bool isSeparator(char c)
		{
#ifdef _WIN32
			if(c == '\\') return true;
#endif
			return c == '/';
		}

		// What is at a path, a link not followed: none, a file, a folder, a link (on Windows any reparse point, a
		// junction too) or something else.
		enum class Kind { NONE, FILE, FOLDER, LINK, OTHER };
		Kind kindOf(const fs::path& path)
		{
#ifdef _WIN32
			const DWORD a = GetFileAttributesW(path.c_str());
			if(a == INVALID_FILE_ATTRIBUTES) return Kind::NONE;
			if(a & FILE_ATTRIBUTE_REPARSE_POINT) return Kind::LINK;
			return (a & FILE_ATTRIBUTE_DIRECTORY) ? Kind::FOLDER : Kind::FILE;
#else
			std::error_code ec;
			switch(fs::symlink_status(path, ec).type())
			{
				case fs::file_type::not_found: case fs::file_type::none: return Kind::NONE;
				case fs::file_type::symlink: return Kind::LINK;
				case fs::file_type::directory: return Kind::FOLDER;
				case fs::file_type::regular: return Kind::FILE;
				default: return Kind::OTHER;
			}
#endif
		}

		// The name of a device on Windows, in any folder and with any extension: NUL.bin is NUL.
		bool isDeviceName(const std::string& name)
		{
			static const char* const NAMES[] = { "CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$" };
			static const char* const NUMBERED[] = { "COM", "LPT" };
			// 0 to 9, and the three digits written high, which Windows takes too.
			static const char* const NUMBERS[] = { "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "\xC2\xB9", "\xC2\xB2", "\xC2\xB3" };
			std::string base = name.substr(0, name.find('.'));
			while(!base.empty() && base.back() == ' ') base.pop_back();
			for(char& c : base) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
			for(const char* device : NAMES)
				if(base == device) return true;
			for(const char* device : NUMBERED)
				for(const char* number : NUMBERS)
					if(base == std::string(device) + number) return true;
			return false;
		}

		// Why a folder's or a file's name isn't taken, or null.
		const char* nameRefused(const std::string& name)
		{
			if(name == "..") return "\"..\" isn't taken in it";
			for(const char c : name)
				if(static_cast<unsigned char>(c) < 0x20 || std::strchr(":\\<>\"|?*", c))
					return "a name in it has a character that isn't taken (a drive, a stream, a wildcard)";
			if(name.back() == '.' || name.back() == ' ') return "a name in it ends in a dot or a space, which Windows leaves out";
			return isDeviceName(name) ? "a name in it is a device's" : nullptr;
		}

		// What of `path` comes after `folder`, or null when it isn't under it. Windows' names are the same in either
		// case; only ASCII's are looked at that way, and another spelling is refused, not let through.
		const char* afterFolder(const std::string& folder, const std::string& path)
		{
			size_t n = folder.size();
			while(n > 0 && isSeparator(folder[n - 1])) n--;
			for(size_t i = 0; i < n; i++)
			{
				const char c = i < path.size() ? path[i] : '\0';
				if(isSeparator(folder[i]) && isSeparator(c)) continue;
#ifdef _WIN32
				if(c != '\0' && std::tolower(static_cast<unsigned char>(folder[i])) == std::tolower(static_cast<unsigned char>(c))) continue;
#endif
				if(folder[i] != c) return nullptr;
			}
			return n < path.size() && isSeparator(path[n]) ? path.c_str() + n + 1 : nullptr;
		}
	}

	bool mcpFilesFolder(const fs::path& given, fs::path& folder)
	{
		std::error_code ec;
		folder.clear();
		if(!given.empty())
		{
			if(!fs::is_directory(given, ec)) return false;
			folder = fs::absolute(given, ec);
		}
		else if(fs::exists("CMakeLists.txt", ec))
			folder = fs::current_path(ec);
		return true;
	}

	fs::path mcpPathWithin(const fs::path& folder, const std::string& path, std::string& why)
	{
		if(folder.empty())
		{
			why = "no files: the server wasn't started in a project's folder, and --files <folder> wasn't given";
			return {};
		}
		const auto refused = [&](const std::string& reason)
		{
			why = path + " isn't taken: " + reason + ". A file has to be inside " + utf8Of(folder);
			return fs::path();
		};
		if(path.size() >= 2 && isSeparator(path[0]) && isSeparator(path[1])) return refused("a network or device path isn't taken");
		std::error_code ec;
		const fs::path real = fs::canonical(folder, ec);
		if(ec) return refused("its folder isn't there");
		const std::string root = utf8Of(real);
		const char* rest = path.c_str();
		if(!path.empty() && (isSeparator(path[0]) || (std::isalpha(static_cast<unsigned char>(path[0])) && path.size() > 1 && path[1] == ':')))
		{
			rest = afterFolder(root, path);
			// The folder as it was written, when a link is on the way to it (macOS's /tmp).
			if(!rest) rest = afterFolder(utf8Of(folder), path);
			if(!rest) return refused("it is outside");
		}
		fs::path out = real;
		Kind kind = Kind::FOLDER;   // the last name's, or the folder's
		size_t names = 0;
		const std::string left = rest;
		for(size_t at = 0; at < left.size();)
		{
			size_t end = at;
			while(end < left.size() && !isSeparator(left[end])) end++;
			const std::string name = left.substr(at, end - at);
			at = end + 1;
			if(name.empty() || name == ".") continue;
			if(const char* bad = nameRefused(name)) return refused(bad);
			if(kind != Kind::FOLDER) return refused("a folder in it isn't there");
			out /= pathFromUtf8(name);
			names++;
			kind = kindOf(out);
			if(kind == Kind::LINK) return refused("a link is on the way");
		}
		if(names == 0) return refused("it names no file");
		return out;
	}

	bool mcpAllows(const fs::path& folder, const fs::path& file, std::string& why)
	{
		if(folder.empty()) return true;
		const std::string text = utf8Of(file);
		// A name UTF-8 can't say (an unpaired surrogate) would be looked at as another one.
		if(pathFromUtf8(text) != file)
		{
			why = text + " isn't taken: its name can't be written in UTF-8";
			return false;
		}
		const fs::path in = mcpPathWithin(folder, text, why);
		if(in.empty()) return false;
		if(kindOf(in) != Kind::OTHER) return true;
		why = text + " isn't a file or a folder";
		return false;
	}

	bool mcpAllowsTree(const fs::path& folder, const fs::path& tree, std::string& why)
	{
		if(folder.empty()) return true;
		if(!mcpAllows(folder, tree, why)) return false;
		// Every entry before the iterator goes into it, so no link is gone through.
		std::error_code ec;
		for(fs::recursive_directory_iterator it(tree, ec), end; !ec && it != end; it.increment(ec))
			if(!mcpAllows(folder, it->path(), why)) return false;
		if(!ec) return true;
		why = utf8Of(tree) + " can't be listed: " + systemText(ec);
		return false;
	}

	bool mcpCheckPaths(const std::string& tool, Json& arguments, const fs::path& folder, std::string& why)
	{
		for(auto& [key, value] : arguments.members)
		{
			const bool named = key == "elf" || (tool == "load" && (key == "bios" || key == "disc" || key == "cdblock_firmware" || key == "ip"))
				|| (key == "file" && (tool == "screenshot" || tool == "save_state" || tool == "load_state" || tool == "heaps"));
			if(!named || value.type != Json::STRING || value.s.empty()) continue;
			fs::path in = mcpPathWithin(folder, value.s, why);
			if(!in.empty() && kindOf(in) == Kind::OTHER)
			{
				why = value.s + " isn't a file or a folder";
				in.clear();
			}
			if(in.empty()) return false;
			value.s = utf8Of(in.make_preferred());
		}
		return true;
	}

	int writeNewFile(const fs::path& path, const void* data, size_t size)
	{
		int result = 0;
#ifdef _WIN32
		// A link that points nowhere is something there too: without the flag the file would be made at its other end.
		const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
			FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if(h == INVALID_HANDLE_VALUE)
		{
			const DWORD why = GetLastError();
			return why == ERROR_FILE_EXISTS || why == ERROR_ALREADY_EXISTS ? 1 : -1;
		}
		DWORD done = 0;
		if(size > 0xFFFFFFFFu || !WriteFile(h, data, static_cast<DWORD>(size), &done, nullptr) || done != size) result = -1;
		if(!CloseHandle(h)) result = -1;
#else
		const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0666);
		if(fd < 0) return errno == EEXIST ? 1 : -1;
		for(size_t done = 0; result == 0 && done < size;)
		{
			const ssize_t n = write(fd, static_cast<const char*>(data) + done, size - done);
			if(n > 0) done += static_cast<size_t>(n);
			else if(n == 0 || errno != EINTR) result = -1;
		}
		if(close(fd) != 0) result = -1;
#endif
		if(result != 0)
		{
			std::error_code ignored;
			fs::remove(path, ignored);
		}
		return result;
	}
}
