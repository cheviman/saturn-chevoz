/**
 *    Name:         host_text.cpp
 *    Description:  machine/host_text.h (#356).
 *    Version:      0.1.1
 *    Created:      27-12-2026
 *    Modified:     27-12-2026 (0.1.1: arguments and paths as UTF-8, #356), 27-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/host_text.h"

#include <cstdint>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#endif

namespace saturn
{
	namespace
	{
		const char* const REPLACEMENT = "\xEF\xBF\xBD";   // U+FFFD

		// The bytes of the UTF-8 sequence that starts at `at`, 0 when none does (RFC 3629, 4: no overlong forms, no
		// surrogates, nothing past U+10FFFF).
		size_t sequenceAt(const std::string& text, size_t at)
		{
			const auto byte = [&](size_t i) { return i < text.size() ? static_cast<uint8_t>(text[i]) : 0; };
			const uint8_t first = byte(at);
			if(first < 0x80) return 1;
			if(first < 0xC2 || first > 0xF4) return 0;
			const size_t length = first < 0xE0 ? 2 : first < 0xF0 ? 3 : 4;
			const uint8_t low = first == 0xE0 ? 0xA0 : first == 0xF0 ? 0x90 : 0x80;
			const uint8_t high = first == 0xED ? 0x9F : first == 0xF4 ? 0x8F : 0xBF;
			if(byte(at + 1) < low || byte(at + 1) > high) return 0;
			for(size_t i = 2; i < length; i++)
				if(byte(at + i) < 0x80 || byte(at + i) > 0xBF) return 0;
			return length;
		}

#ifdef _WIN32
		std::string narrowed(const wchar_t* wide, int units)
		{
			if(units <= 0) return {};
			const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide, units, nullptr, 0, nullptr, nullptr);
			std::string out(static_cast<size_t>(bytes), '\0');
			WideCharToMultiByte(CP_UTF8, 0, wide, units, out.data(), bytes, nullptr, nullptr);
			return out;
		}

		std::string fromAnsi(const char* bytes, size_t size)
		{
			if(size == 0) return {};
			const int units = MultiByteToWideChar(CP_ACP, 0, bytes, static_cast<int>(size), nullptr, 0);
			if(units <= 0) return REPLACEMENT;
			std::wstring wide(static_cast<size_t>(units), L'\0');
			MultiByteToWideChar(CP_ACP, 0, bytes, static_cast<int>(size), wide.data(), units);
			return narrowed(wide.data(), units);
		}
#endif
	}

	bool isUtf8(const std::string& text)
	{
		for(size_t at = 0; at < text.size();)
		{
			const size_t length = sequenceAt(text, at);
			if(!length) return false;
			at += length;
		}
		return true;
	}

	std::string utf8Clean(const std::string& text)
	{
		if(isUtf8(text)) return text;
		std::string out;
		for(size_t at = 0; at < text.size();)
		{
			const size_t length = sequenceAt(text, at);
			if(length)
			{
				out.append(text, at, length);
				at += length;
				continue;
			}
#ifdef _WIN32
			const size_t taken = IsDBCSLeadByte(static_cast<BYTE>(text[at])) && at + 1 < text.size() ? 2 : 1;
			out += fromAnsi(text.data() + at, taken);
			at += taken;
#else
			out += REPLACEMENT;
			at++;
#endif
		}
		return out;
	}

	std::string utf8Of(const std::filesystem::path& path)
	{
#ifdef _WIN32
		return narrowed(path.native().data(), static_cast<int>(path.native().size()));
#else
		return path.native();
#endif
	}

	std::filesystem::path pathFromUtf8(const std::string& text)
	{
#ifdef _WIN32
		if(isUtf8(text)) return std::filesystem::u8path(text);
		// The code page's own conversion throws for bytes it has no character for (a double-byte one's).
		try { return std::filesystem::path(text); }
		catch(const std::exception&) { return std::filesystem::u8path(utf8Clean(text)); }
#else
		return std::filesystem::path(text);
#endif
	}

	std::vector<std::string> hostArgs(int argc, char** argv)
	{
#ifdef _WIN32
		int count = 0;
		if(wchar_t** wide = CommandLineToArgvW(GetCommandLineW(), &count))
		{
			std::vector<std::string> args;
			for(int i = 0; i < count; i++) args.push_back(utf8Of(std::filesystem::path(wide[i])));
			LocalFree(wide);
			return args;
		}
#endif
		return std::vector<std::string>(argv, argv + argc);
	}

	std::string systemText(const std::error_code& error)
	{
		const std::string message = error.message();
#ifdef _WIN32
		return fromAnsi(message.data(), message.size());
#else
		return utf8Clean(message);
#endif
	}
}
