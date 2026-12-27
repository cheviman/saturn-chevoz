/**
 *    Name:         smem_io.cpp
 *    Description:  The SMPC's SMEM out of and into the native headless (#33): --smem's text and the
 *                  --smem-file battery.
 *    Version:      0.1.1
 *    Created:      22-11-2026
 *    Modified:     27-12-2026 (0.1.1: arguments and paths as UTF-8, #356), 22-11-2026
 *    Author:       Sebastian Toyos
 */

#include "headless/smem_io.h"
#include "machine/host_text.h"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <vector>

namespace saturn
{
	static int hexDigit(char c)
	{
		if(c >= '0' && c <= '9') return c - '0';
		const char l = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		if(l >= 'a' && l <= 'f') return l - 'a' + 10;
		return -1;
	}

	bool parseSmem(const std::string& text, Smem& smem)
	{
		if(text.size() != smem.size() * 2) return false;
		Smem bytes{};
		for(size_t i = 0; i < bytes.size(); i++)
		{
			const int hi = hexDigit(text[i * 2]), lo = hexDigit(text[i * 2 + 1]);
			if(hi < 0 || lo < 0) return false;
			bytes[i] = static_cast<uint8_t>((hi << 4) | lo);
		}
		smem = bytes;
		return true;
	}

	std::string smemText(const Smem& smem)
	{
		static const char DIGITS[] = "0123456789abcdef";
		std::string text;
		for(uint8_t b : smem) { text += DIGITS[b >> 4]; text += DIGITS[b & 0xF]; }
		return text;
	}

	Smem readSmemFile(const std::string& path, bool* existed)
	{
		Smem smem{};
		// Only a file that isn't there is an empty battery; one that is there and can't be opened is an error.
		std::error_code ec;
		if(!std::filesystem::exists(pathFromUtf8(path), ec) && !ec)
		{
			if(existed) *existed = false;
			return smem;
		}
		std::ifstream file(pathFromUtf8(path), std::ios::binary);
		if(!file.is_open()) throw std::runtime_error("can't read " + path);
		const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		if(bytes.size() != smem.size())
			throw std::runtime_error(path + " is " + std::to_string(bytes.size()) + " bytes, not SMEM's " + std::to_string(smem.size()));
		for(size_t i = 0; i < smem.size(); i++) smem[i] = static_cast<uint8_t>(bytes[i]);
		if(existed) *existed = true;
		return smem;
	}

	void writeSmemFile(const std::string& path, const Smem& smem)
	{
		std::ofstream file(pathFromUtf8(path), std::ios::binary | std::ios::trunc);
		if(!file.is_open()) throw std::runtime_error("can't write " + path);
		file.write(reinterpret_cast<const char*>(smem.data()), static_cast<std::streamsize>(smem.size()));
		if(!file) throw std::runtime_error("can't write " + path);
	}
}
