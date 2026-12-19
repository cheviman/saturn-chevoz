/**
 *    Name:         disc_folder.cpp
 *    Description:  A disc folder's virtual disc against the image satdisc writes from it (#15): the image the headless
 *                  builds in memory, and every sector the CD reader serves from it once mounted, must be byte for byte
 *                  the .iso given (written by satdisc with the same SOURCE_DATE_EPOCH). disc_folder.py runs it on
 *                  folders it makes, with satdisc's images, and with a different date as the control.
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "cd/cd.h"
#include "headless/disc_folder.h"
#include "satdisc_iso.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

int main(int argc, char** argv)
{
	// --full-names (cheviman/saturn-fullset#248): the folder's image with full ISO 9660 names, as satdisc iso --full-names writes it.
	const bool fullNames = argc == 4 && std::string(argv[3]) == "--full-names";
	if(argc != 3 && !fullNames)
	{
		std::cerr << "usage: " << argv[0] << " <disc folder> <image.iso written by satdisc from it> [--full-names]" << std::endl;
		return 2;
	}
	std::ifstream isoFile(argv[2], std::ios::binary);
	if(!isoFile.is_open())
	{
		std::cerr << "can't read " << argv[2] << std::endl;
		return 2;
	}
	const std::vector<uint8_t> iso((std::istreambuf_iterator<char>(isoFile)), std::istreambuf_iterator<char>());

	std::string error;
	const std::filesystem::path folder = std::filesystem::u8path(argv[1]);
	if(!saturn::isDiscFolder({ SATDISC_IP_NAME }))
	{
		std::cerr << "isDiscFolder doesn't take a listing holding " << SATDISC_IP_NAME << std::endl;
		return 1;
	}
	saturn::CdBin image = saturn::buildDiscFolderImage(folder, fullNames, error);
	if(!image)
	{
		std::cerr << "the folder is refused: " << error << std::endl;
		return 1;
	}
	if(*image != iso)
	{
		size_t at = 0;
		while(at < image->size() && at < iso.size() && (*image)[at] == iso[at]) at++;
		std::cerr << "the image in memory (" << image->size() << " bytes) differs from " << argv[2] << " ("
			<< iso.size() << " bytes) at byte " << at << ", sector " << at / SATDISC_SECTOR_SIZE << std::endl;
		return 1;
	}

	// What the CD block reads: the sectors through the reader, as the headless mounts the image.
	saturn::CdReader reader;
	if(!reader.loadImage(image, folder.filename().string()))
	{
		std::cerr << "the reader mounts no track from the image" << std::endl;
		return 1;
	}
	const uint32_t sectors = static_cast<uint32_t>(iso.size() / SATDISC_SECTOR_SIZE);
	for(uint32_t lba = 0; lba < sectors; lba++)
	{
		const auto sector = reader.readSector(lba);
		if(!std::equal(sector.begin(), sector.end(), iso.begin() + static_cast<std::ptrdiff_t>(lba) * SATDISC_SECTOR_SIZE))
		{
			std::cerr << "the reader's sector " << lba << " is not the .iso's" << std::endl;
			return 1;
		}
	}
	std::cout << "ok: " << sectors << " sectors, the reader's and the .iso's identical" << std::endl;
	return 0;
}
