/**
 *    Name:         heaps_out.cpp
 *    Description:  headless/heaps_out.h (#263).
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "headless/heaps_out.h"
#include "machine/host_text.h"

#include "debug/symbols.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace saturn
{

bool HeapsWriter::open(const std::string& path, const std::string& elf, bool video, std::string& error)
{
	this->_path = path;
	this->_video = video;
	try
	{
		const debug::Symbols symbols(pathFromUtf8(elf));
		this->_tracker = std::make_unique<debug::HeapTracker>(debug::heapLayout(symbols));
		if(video) this->_tracker->watchSoundRam();
	}
	catch(const std::exception& e) { error = e.what(); return false; }
	return true;
}

void HeapsWriter::endFrame(int64_t frame)
{
	if(this->_tracker) this->_tracker->sample(frame, this->_video);
}

bool HeapsWriter::close(std::string& error)
{
	if(!this->_tracker) return true;
	const auto& frames = this->_tracker->frames();
	const bool seen = std::any_of(frames.begin(), frames.end(), [](const debug::HeapTracker::Frame& f)
		{ return std::find(f.present.begin(), f.present.end(), true) != f.present.end(); });
	std::ofstream file(pathFromUtf8(this->_path), std::ios::binary | std::ios::trunc);
	file << this->_tracker->json();
	file.close();
	if(file.fail()) { error = "can't write " + this->_path; return false; }
	this->_summary = std::to_string(frames.size()) + " frames, " + std::to_string(this->_tracker->live().size())
		+ " blocks in use at the end -> " + this->_path;
	this->_tracker.reset();
	if(!seen) { error = "no heap was in memory in any frame: the ELF isn't the program that ran, or it didn't get to run"; return false; }
	return true;
}

}
