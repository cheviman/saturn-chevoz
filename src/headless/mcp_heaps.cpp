/**
 *    Name:         mcp_heaps.cpp
 *    Description:  headless/mcp_heaps.h (#263).
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "headless/mcp_heaps.h"

#include "debug/heaps.h"
#include "debug/symbols.h"
#include "headless/mcp_files.h"
#include "machine/host_text.h"

#include <filesystem>
#include <memory>

namespace saturn
{

const char* const kHeapsToolDescription =
	"The program's heaps (Janus's: high and low work RAM and the RAM cartridge), read without changing the machine: used and "
	"free bytes, the largest free block and the blocks, and each block in use with the function that asked for it. The "
	"first call starts watching: blocks asked for before it have no caller, so call it before running. elf: the program's "
	"ELF, when load's disc was not it. frames: run that many frames first, a row of figures for each. file: also write the "
	"record (every row since watching began, and the blocks) to this new .json file. video: each row also gives the bytes of "
	"VDP1 VRAM, VDP2 VRAM and colour RAM the chips read (vram_map), and of sound RAM written since the write record began "
	"(load's record_writes, or the first call with video: soundRam).";

namespace
{
	std::unique_ptr<debug::HeapTracker> tracker;
	std::string trackerElf;
}

std::string heapsTool(debug::Session& session, const Json& args)
{
	const Json* elfArg = jsonMember(args, "elf");
	const std::string elf = elfArg && elfArg->type == Json::STRING ? elfArg->s : session.loadedProgramFile();
	if(!session.loaded()) throw debug::DebugError("heaps: nothing loaded");
	if(elf.empty()) throw debug::DebugError("heaps: elf is required: the disc loaded was not an ELF");

	if(!tracker || trackerElf != elf)
	{
		tracker.reset();
		const debug::Symbols symbols(std::filesystem::u8path(elf));
		tracker = std::make_unique<debug::HeapTracker>(debug::heapLayout(symbols));
		trackerElf = elf;
	}

	const Json* framesArg = jsonMember(args, "frames");
	const int64_t frames = framesArg && framesArg->type == Json::NUMBER ? static_cast<int64_t>(framesArg->n) : 0;
	if(frames < 0 || frames > 36000) throw debug::DebugError("heaps: frames: 0 to 36000");
	const Json* videoArg = jsonMember(args, "video");
	const bool video = videoArg && videoArg->type == Json::BOOL && videoArg->b;
	if(video) tracker->watchSoundRam();
	const size_t before = tracker->frames().size();
	for(int64_t i = 0; i < frames; i++)
	{
		const debug::Stop stop = session.run(1);
		if(stop.inFrame) break;
		tracker->sample(session.frame(), video);
	}
	if(!session.inFrame()) tracker->sample(session.frame(), video);

	const Json* fileArg = jsonMember(args, "file");
	if(fileArg && fileArg->type == Json::STRING)
	{
		const std::filesystem::path path = std::filesystem::u8path(fileArg->s);
		if(path.extension() != ".json" || std::filesystem::exists(path))
			throw debug::DebugError("heaps: file must end in .json and not exist yet");
		const std::string record = utf8Clean(tracker->json());   // a symbol's bytes may be anything (#356)
		const int written = writeNewFile(path, record.data(), record.size());
		if(written != 0)
			throw debug::DebugError(written > 0 ? "heaps: file must end in .json and not exist yet" : "heaps: can't write " + fileArg->s);
	}

	// The rows this call made, one at least.
	const size_t rows = tracker->frames().size();
	return tracker->json(rows > before ? before : (rows ? rows - 1 : 0));
}

}
