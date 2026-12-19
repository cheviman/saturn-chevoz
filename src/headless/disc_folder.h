/**
 *    Name:         disc_folder.h
 *    Description:  A disc folder as a disc (#15): the folder the SDK writes before mastering (<name>.cd, A.BIN and the
 *                  rest of the root, with its IP.BIN) becomes, in memory, the ISO 9660 image satdisc would write from
 *                  it, and the CD block reads that image sector by sector as it reads any other.
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include "cd/cd.h"

#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

namespace saturn
{
	// The date the image carries when SOURCE_DATE_EPOCH isn't set: fixed, so two runs of a folder give the same
	// image and the same hash. 820497600 is 1996-01-01 12:00:00 UTC, the date tools/tests/satdisc_test.py masters
	// its discs with; any fixed value would do, since nothing the BIOS boots reads it.
	//? That the BIOS reads no date of the PVD or the directory records is what the emulator's CD block does, not a
	//  measurement on the console.
	constexpr std::time_t DISC_FOLDER_DATE = 820497600;

	// True when `files`, a folder's listing, holds the system area's file (satdisc_iso.h's SATDISC_IP_NAME, exact
	// name): that is what makes it a disc folder.
	bool isDiscFolder(const std::vector<std::string>& files);

	// The folder's image, built by satdisc's own builder (tools/disc/satdisc_iso.c) with nothing above the sector:
	// the IP.BIN in sectors 0-15 and left out of the root's listing, the rest of the files (and folders, as satdisc
	// takes them since cheviman/saturn-fullset#195) as the root. Dated SOURCE_DATE_EPOCH, or DISC_FOLDER_DATE. Null, with satdisc's reason
	// in `error`, when satdisc would refuse the folder. fullNames (cheviman/saturn-fullset#248): the primary volume's names are full ISO 9660
	// names, as satdisc iso --full-names writes them (saturn_add_disc's ISO9660_FULL_NAMES); otherwise Level 1. The
	// folder doesn't say which: it holds the files, and the names are the build's choice, so the run says it too.
	CdBin buildDiscFolderImage(const std::filesystem::path& folder, bool fullNames, std::string& error);
}
