/**
 *    Name:         cells.cpp
 *    Description:  VDP2 cell rendering against htmlsaturn (the cases come from
 *                  export-cells.mjs): NBG0 and RBG0 with 8x8 and 16x16 cells, each with no flip, H, V and HV
 *                  flip, compared pixel by pixel. Before #64 the native _pixelTile returned only the character
 *                  address and the flip, and its callers worked the pixel out as in an 8x8 cell, so 16x16 cells
 *                  read the wrong sub-cell; htmlsaturn's frame is the reference, 8x8 cells are the control.
 *    Version:      0.1.1
 *    Created:      20-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "system_bus/system_bus.h"
#include "vdp2/vdp2.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace
{
	// the VDP2 register base on the Saturn bus (vdp2.js: bus.writeWord(0x05F80000 + offset, value))
	constexpr uint32_t VDP2_REG_BASE = 0x05F80000u;
	// bytes of a V / K line, the case file's format from export-cells.mjs
	constexpr size_t BLOCK = 32;
	// bytes per pixel in a P row: R, G, B
	constexpr size_t RGB = 3;
	// bytes per pixel in Vdp2::fb
	constexpr size_t RGBA = 4;

	// parses a hex string into a byte vector; returns false on non-hex characters or odd length
	bool parseHex(const std::string& s, std::vector<uint8_t>& out)
	{
		if(s.size() % 2 != 0)
			return false;
		out.clear();
		out.reserve(s.size() / 2);
		for(size_t i = 0; i < s.size(); i += 2)
		{
			auto hexVal = [](char c) -> int {
				if(c >= '0' && c <= '9') return c - '0';
				if(c >= 'a' && c <= 'f') return c - 'a' + 10;
				if(c >= 'A' && c <= 'F') return c - 'A' + 10;
				return -1;
			};
			int hi = hexVal(s[i]);
			int lo = hexVal(s[i + 1]);
			if(hi < 0 || lo < 0)
				return false;
			out.push_back(static_cast<uint8_t>((hi << 4) | lo));
		}
		return true;
	}

	struct CaseData
	{
		std::string name;
		std::vector<uint8_t> expectedFrame; // R, G, B per pixel, row-major
		int width = 0;
		int height = 0;
		bool hasFrame = false;
	};

} // anonymous namespace

int main(int argc, char** argv)
{
	if(argc < 2)
	{
		std::cerr << "Usage: " << argv[0] << " <case file from export-cells.mjs>" << std::endl;
		return 2;
	}
	std::ifstream in(argv[1]);
	if(!in)
	{
		std::cerr << "can't read " << argv[1] << std::endl;
		return 2;
	}

	int totalCases = 0;
	int differCases = 0;
	bool inCase = false;
	CaseData cur;
	std::unique_ptr<saturn::SystemBus> bus;
	std::unique_ptr<saturn::Vdp2> vdp2;
	int lineNum = 0;
	int nextRow = 0;

	auto failLine = [&](int n, const std::string& what) {
		std::cerr << "line " << n << ": " << what << std::endl;
		return 2;
	};

	std::string line;
	while(std::getline(in, line))
	{
		lineNum++;
		if(line.empty() || line[0] == '#') continue;
		std::istringstream s(line);
		char kind;
		s >> kind;

		if(kind == 'C')
		{
			if(inCase)
				return failLine(lineNum, "C inside a case");
			std::string name;
			s >> name;
			if(name.empty() || s.peek() != EOF)
				return failLine(lineNum, "bad C line");
			inCase = true;
			cur = CaseData();
			cur.name = name;
			cur.hasFrame = false;
			nextRow = 0;
			bus = std::make_unique<saturn::SystemBus>();
			vdp2 = std::make_unique<saturn::Vdp2>(bus.get());
		}
		else if(kind == 'R')
		{
			if(!inCase)
				return failLine(lineNum, "R outside a case");
			uint32_t off, value;
			s >> std::hex >> off >> value;
			if(s.fail() || s.peek() != EOF)
				return failLine(lineNum, "bad R line");
			bus->writeWord(VDP2_REG_BASE + off, static_cast<uint16_t>(value));
		}
		else if(kind == 'V')
		{
			if(!inCase)
				return failLine(lineNum, "V outside a case");
			uint32_t addr;
			std::string hex;
			s >> std::hex >> addr >> hex;
			if(s.fail() || s.peek() != EOF)
				return failLine(lineNum, "bad V line");
			if(hex.size() != BLOCK * 2)
				return failLine(lineNum, "V hex not 64 digits");
			std::vector<uint8_t> bytes;
			if(!parseHex(hex, bytes))
				return failLine(lineNum, "V bad hex");
			if(addr + BLOCK > bus->vdp2Vram.size())
				return failLine(lineNum, "V address out of range");
			std::memcpy(&bus->vdp2Vram[addr], bytes.data(), BLOCK);
		}
		else if(kind == 'K')
		{
			if(!inCase)
				return failLine(lineNum, "K outside a case");
			uint32_t addr;
			std::string hex;
			s >> std::hex >> addr >> hex;
			if(s.fail() || s.peek() != EOF)
				return failLine(lineNum, "bad K line");
			if(hex.size() != BLOCK * 2)
				return failLine(lineNum, "K hex not 64 digits");
			std::vector<uint8_t> bytes;
			if(!parseHex(hex, bytes))
				return failLine(lineNum, "K bad hex");
			if(addr + BLOCK > bus->cram.size())
				return failLine(lineNum, "K address out of range");
			std::memcpy(&bus->cram[addr], bytes.data(), BLOCK);
		}
		else if(kind == 'F')
		{
			if(!inCase)
				return failLine(lineNum, "F outside a case");
			int w, h;
			s >> w >> h;
			if(s.fail() || s.peek() != EOF)
				return failLine(lineNum, "bad F line");
			if(w <= 0 || h <= 0)
				return failLine(lineNum, "bad frame size");
			cur.width = w;
			cur.height = h;
			cur.expectedFrame.resize(static_cast<size_t>(w) * h * RGB);
			cur.hasFrame = true;
			nextRow = 0;
		}
		else if(kind == 'P')
		{
			if(!inCase)
				return failLine(lineNum, "P outside a case");
			if(!cur.hasFrame)
				return failLine(lineNum, "P before F");
			int row;
			std::string hex;
			s >> row >> hex;
			if(s.fail() || s.peek() != EOF)
				return failLine(lineNum, "bad P line");
			if(row != nextRow)
				return failLine(lineNum, "P row out of order");
			nextRow++;
			if(nextRow > cur.height)
				return failLine(lineNum, "P row out of range");
			size_t expectedLen = static_cast<size_t>(cur.width) * RGB * 2;
			if(hex.size() != expectedLen)
				return failLine(lineNum, "P row wrong length");
			std::vector<uint8_t> bytes;
			if(!parseHex(hex, bytes))
				return failLine(lineNum, "P bad hex");
			size_t offset = static_cast<size_t>(row) * cur.width * RGB;
			std::memcpy(&cur.expectedFrame[offset], bytes.data(), bytes.size());
		}
		else if(kind == 'E')
		{
			if(!inCase)
				return failLine(lineNum, "E outside a case");
			inCase = false;
			totalCases++;

			if(!cur.hasFrame)
				return failLine(lineNum, "E with no F");
			if(nextRow < cur.height)
				return failLine(lineNum, "the frame has " + std::to_string(nextRow) + " of " + std::to_string(cur.height) + " rows");

			// configFromRegisters() returns a config the caller owns (new), so it goes into a
			// unique_ptr; render() keeps a pointer to it (_lnc), which is never used again because
			// the next case builds a new Vdp2.
			std::unique_ptr<saturn::Vdp2::Vdp2Config> cfg(vdp2->configFromRegisters());
			if(cfg->displayOff)
			{
				std::printf("%s: no picture (DISP off)\n", cur.name.c_str());
				differCases++;
				continue;
			}
			vdp2->render(cfg.get());

			int w = vdp2->width;
			int h = vdp2->height;
			if(w != cur.width || h != cur.height)
			{
				std::printf("%s: frame %dx%d, htmlsaturn's is %dx%d\n", cur.name.c_str(), w, h, cur.width, cur.height);
				differCases++;
				continue;
			}

			int total = w * h;
			int diff = 0;
			int firstX = -1, firstY = -1;
			int firstHtmlR = 0, firstHtmlG = 0, firstHtmlB = 0;
			int firstNativeR = 0, firstNativeG = 0, firstNativeB = 0;

			for(int y = 0; y < h; y++)
			{
				for(int x = 0; x < w; x++)
				{
					size_t pi = static_cast<size_t>(y) * w + x;
					size_t ei = pi * RGB;
					size_t ni = pi * RGBA;
					int er = cur.expectedFrame[ei];
					int eg = cur.expectedFrame[ei + 1];
					int eb = cur.expectedFrame[ei + 2];
					int nr = vdp2->fb[ni];
					int ng = vdp2->fb[ni + 1];
					int nb = vdp2->fb[ni + 2];
					if(er != nr || eg != ng || eb != nb)
					{
						if(diff == 0)
						{
							firstX = x;
							firstY = y;
							firstHtmlR = er;
							firstHtmlG = eg;
							firstHtmlB = eb;
							firstNativeR = nr;
							firstNativeG = ng;
							firstNativeB = nb;
						}
						diff++;
					}
				}
			}

			if(diff == 0)
			{
				std::printf("%s: same frame\n", cur.name.c_str());
			}
			else
			{
				std::printf("%s: %d of %d pixels differ, first at (%d,%d): htmlsaturn %02x%02x%02x, native %02x%02x%02x\n",
					cur.name.c_str(), diff, total, firstX, firstY,
					firstHtmlR, firstHtmlG, firstHtmlB,
					firstNativeR, firstNativeG, firstNativeB);
				differCases++;
			}
		}
		else
		{
			return failLine(lineNum, "unknown record");
		}
	}

	if(inCase)
	{
		std::cerr << "line " << (lineNum + 1) << ": the file ends inside a case" << std::endl;
		return 2;
	}

	std::printf("VDP2 cells against htmlsaturn: %d cases, %d differ\n", totalCases, differCases);
	return (differCases == 0 && totalCases > 0) ? 0 : 1;
}
