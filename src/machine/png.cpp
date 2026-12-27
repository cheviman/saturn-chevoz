/**
 *    Name:         png.cpp
 *    Description:  The frame as a PNG, moved from the headless (#35) so chevoz's gallery (#90) writes a game's last
 *                  frame with the same writer; its CRC-32 is also the one the Redump DAT's crc field is.
 *    Version:      0.2.1
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.2.1: paths taken as UTF-8, #356), 04-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/png.h"
#include "machine/host_text.h"

#include <algorithm>
#include <fstream>

namespace saturn
{
namespace machine
{
	// ============================================================================
	//   THE FRAME AS A PNG (#35): what sdk/tests/frame.mjs writes from htmlsaturn.
	// ============================================================================
	// PNG (ISO/IEC 15948, W3C PNG 2nd ed.): the 8-byte signature, chunks of length, type, data and the
	// CRC-32 of type and data (polynomial 0xEDB88320, reflected), IHDR at 8 bits per channel colour type
	// 6 (RGBA), each row led by filter type 0. The IDAT stream is zlib (RFC 1950) holding deflate
	// (RFC 1951) stored blocks: the emulator links no zlib, and the test compares the decoded pixels,
	// not the file's bytes, so an uncompressed stream is the same picture.
	#define PNG_CRC_POLY       0xEDB88320u   // PNG spec, annex D
	#define PNG_BIT_DEPTH      8
	#define PNG_COLOUR_RGBA    6             // PNG spec, IHDR: truecolour with alpha
	#define PNG_FILTER_NONE    0
	#define ZLIB_CMF           0x78          // RFC 1950: deflate, 32 KiB window
	#define ZLIB_FLG           0x01          // RFC 1950: FCHECK so that (CMF*256 + FLG) % 31 == 0, no dictionary
	#define ADLER_MOD          65521u        // RFC 1950: the largest prime below 65536
	#define DEFLATE_STORED_MAX 65535u        // RFC 1951: a stored block's LEN is 16 bits

	uint32_t pngCrc(const uint8_t* data, size_t len, uint32_t crc)
	{
		for(size_t i = 0; i < len; i++)
		{
			crc ^= data[i];
			for(int k = 0; k < 8; k++) crc = (crc >> 1) ^ (PNG_CRC_POLY & (0u - (crc & 1u)));
		}
		return crc;
	}

	static void putBe32(std::vector<uint8_t>& v, uint32_t x)
	{
		v.push_back(static_cast<uint8_t>(x >> 24)); v.push_back(static_cast<uint8_t>(x >> 16));
		v.push_back(static_cast<uint8_t>(x >> 8)); v.push_back(static_cast<uint8_t>(x));
	}

	static void pngChunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data)
	{
		putBe32(out, static_cast<uint32_t>(data.size()));
		const size_t at = out.size();
		out.insert(out.end(), type, type + 4);
		out.insert(out.end(), data.begin(), data.end());
		putBe32(out, pngCrc(out.data() + at, out.size() - at) ^ 0xFFFFFFFFu);
	}

	// w x h pixels, RGBA, row after row: the layout of Vdp2::fb.
	std::vector<uint8_t> encodePng(int w, int h, const std::vector<uint8_t>& rgba)
	{
		const size_t row = static_cast<size_t>(w) * 4;
		std::vector<uint8_t> raw;
		raw.reserve((row + 1) * h);
		for(int y = 0; y < h; y++)
		{
			raw.push_back(PNG_FILTER_NONE);
			raw.insert(raw.end(), rgba.begin() + y * row, rgba.begin() + (y + 1) * row);
		}

		std::vector<uint8_t> z = { ZLIB_CMF, ZLIB_FLG };
		for(size_t p = 0; p < raw.size() || p == 0; )
		{
			const size_t n = std::min<size_t>(DEFLATE_STORED_MAX, raw.size() - p);
			const bool last = p + n == raw.size();
			z.push_back(last ? 1 : 0);   // BFINAL, BTYPE 00 (stored)
			z.push_back(static_cast<uint8_t>(n)); z.push_back(static_cast<uint8_t>(n >> 8));
			z.push_back(static_cast<uint8_t>(~n)); z.push_back(static_cast<uint8_t>(~n >> 8));
			z.insert(z.end(), raw.begin() + p, raw.begin() + p + n);
			p += n;
			if(last) break;
		}
		uint32_t a = 1, b = 0;
		for(uint8_t c : raw) { a = (a + c) % ADLER_MOD; b = (b + a) % ADLER_MOD; }
		putBe32(z, (b << 16) | a);

		std::vector<uint8_t> ihdr;
		putBe32(ihdr, static_cast<uint32_t>(w)); putBe32(ihdr, static_cast<uint32_t>(h));
		ihdr.push_back(PNG_BIT_DEPTH); ihdr.push_back(PNG_COLOUR_RGBA);
		ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);   // compression, filter method, no interlace

		std::vector<uint8_t> file = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
		pngChunk(file, "IHDR", ihdr);
		pngChunk(file, "IDAT", z);
		pngChunk(file, "IEND", {});
		return file;
	}

	bool writePng(const std::string& path, int w, int h, const std::vector<uint8_t>& rgba)
	{
		const std::vector<uint8_t> file = encodePng(w, h, rgba);
		std::ofstream f(pathFromUtf8(path), std::ios::binary);
		f.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
		return static_cast<bool>(f);
	}
}
}
