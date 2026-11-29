/**
 *    Name:         chd_disc.h
 *    Description:  A CD CHD image read as the .cue and .bin files it was made from (#262), for CdReader::loadCue.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include "cd/cd.h"

#include <filesystem>
#include <string>

namespace saturn
{
namespace machine
{
	// A CD CHD as a cue text and its bins, one bin per track holding the track's sectors (its stored pregap first),
	// so CdReader::loadCue mounts it as it mounts any .cue and the CD block gets the sector the .bin gives (#262).
	struct ChdAsCue
	{
		std::string textCue; // the cue, one FILE per track
		CdBinMap bins;       // the cue's FILE names to their bytes
	};

	// Reads every hunk of the CHD at path. Throws DiscError (machine.h) with the reason: a file that can't be opened,
	// not a CHD, not a CD, a track type the cue can't say, a hunk that fails its CRC.
	ChdAsCue readChdAsCue(const std::filesystem::path& path);
}
}
