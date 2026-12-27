/**
 *    Name:         disc_folder.cpp
 *    Description:  A disc folder as a disc (#15): its image in memory, from satdisc's builder through a sink.
 *    Version:      0.2.1
 *    Created:      29-11-2026
 *    Modified:     30-11-2026
 *    Author:       Sebastian Toyos
 */

#include "headless/disc_folder.h"

#include "machine/host_text.h"

#include "satdisc_iso.h"

#include <algorithm>
#include <memory>

namespace saturn
{
	// The sink: the image's bytes appended in order, as satdisc writes them to its file.
	static const char* appendToImage(void* context, const void* data, size_t size)
	{
		auto* image = static_cast<std::vector<uint8_t>*>(context);
		const auto* bytes = static_cast<const uint8_t*>(data);
		image->insert(image->end(), bytes, bytes + size);
		return nullptr;
	}

	bool isDiscFolder(const std::vector<std::string>& files)
	{
		return std::find(files.begin(), files.end(), SATDISC_IP_NAME) != files.end();
	}

	CdBin buildDiscFolderImage(const std::filesystem::path& folder, bool fullNames, std::string& error)
	{
		// satdisc_iso.c takes UTF-8 paths on every system (on Windows it opens them as UTF-16).
		const std::string folderUtf8 = utf8Of(folder);
		const std::string ipUtf8 = utf8Of(folder / SATDISC_IP_NAME);
		auto image = std::make_shared<std::vector<uint8_t>>();
		SatdiscSink sink = { appendToImage, image.get() };
		char message[SATDISC_ERROR_MAX] = {};
		// A SOURCE_DATE_EPOCH that isn't a whole number refuses the folder, as it stops satdisc iso (cheviman/saturn-fullset#336).
		std::time_t date = 0;
		if(satdisc_iso_date(DISC_FOLDER_DATE, &date, message, sizeof message) != 0)
		{
			error = message;
			return nullptr;
		}
		if(satdisc_iso_write(folderUtf8.c_str(), ipUtf8.c_str(), date,
			fullNames ? SATDISC_NAMES_FULL : SATDISC_NAMES_LEVEL1, &sink, message, sizeof message) != 0)
		{
			error = message;
			return nullptr;
		}
		return image;
	}
}
