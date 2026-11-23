/**
 *    Name:         listing.cpp
 *    Description:  The native CD reader's directory listing against htmlsaturn's (the image and its listing come
 *                  from export-listing.mjs, which writes them only when cd.js lists the records the image was
 *                  built with): files of size 0 in the root and in a subdirectory stay in the listing (#67),
 *                  and the files with data, the subdirectory and the end of a sector's records are the control.
 *    Version:      0.1.0
 *    Created:      23-11-2026
 *    Modified:     23-11-2026
 *    Author:       Sebastian Toyos
 */
#include "cd/cd.h"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace
{
	// the directories export-listing.mjs lists, in the order it writes them
	const char* const PATHS[] = { "/", "/SUB" };

	// one line as export-listing.mjs writes it: <path> <name> <lba> <size> <d|f>
	std::string line(const std::string& path, const saturn::CdReader::DirRecord& r)
	{
		std::ostringstream s;
		s << path << ' ' << r.name << ' ' << r.lba << ' ' << r.size << ' ' << (r.isDirectory ? 'd' : 'f');
		return s.str();
	}
}

int main(int argc, char** argv)
{
	if(argc != 2)
	{
		std::cerr << "usage: test_cd_listing <listing .txt from export-listing.mjs>" << std::endl;
		return 2;
	}
	const std::string txtPath = argv[1];
	const std::string isoPath = txtPath.substr(0, txtPath.size() - 4) + ".iso";

	std::ifstream txt(txtPath);
	std::ifstream iso(isoPath, std::ios::binary);
	if(!txt || !iso)
	{
		std::cerr << "can't read " << txtPath << " or " << isoPath << std::endl;
		return 2;
	}
	std::vector<std::string> expected;
	for(std::string l; std::getline(txt, l);) if(!l.empty()) expected.push_back(l);
	auto image = std::make_shared<const std::vector<uint8_t>>((std::istreambuf_iterator<char>(iso)), std::istreambuf_iterator<char>());

	saturn::CdReader reader;
	if(!reader.loadImage(image, isoPath))
	{
		std::cerr << "the native reader didn't load " << isoPath << std::endl;
		return 1;
	}
	std::vector<std::string> got;
	for(const char* path : PATHS)
		for(const auto& r : reader.listFiles(path)) got.push_back(line(path, r));

	int failed = 0;
	const size_t n = expected.size() > got.size() ? expected.size() : got.size();
	for(size_t i = 0; i < n; i++)
	{
		const std::string e = i < expected.size() ? expected[i] : "(none)";
		const std::string g = i < got.size() ? got[i] : "(none)";
		const bool ok = e == g;
		if(!ok) failed++;
		std::cout << (ok ? "ok   " : "FAIL ") << g << (ok ? "" : "   expected: " + e) << std::endl;
	}
	std::cout << (n - failed) << " / " << n << std::endl;
	return failed ? 1 : 0;
}
