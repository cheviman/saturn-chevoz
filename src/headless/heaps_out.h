/**
 *    Name:         heaps_out.h
 *    Description:  chevoz_headless --heaps <file> --heaps-elf <elf> (#263): the program's heaps after every frame,
 *                  and at the run's end the live blocks with their callers, as JSON (debug/heaps.h).
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "debug/heaps.h"

#include <cstdint>
#include <memory>
#include <string>

namespace saturn
{

class HeapsWriter
{
public:
	// Reads the ELF and watches the machine from now on. False, with `error`: the ELF has no heaps to read, or the
	// file can't be written.
	// `video`: the video memories' bytes too, every frame (--heaps-video).
	bool open(const std::string& path, const std::string& elf, bool video, std::string& error);
	void endFrame(int64_t frame);
	// Writes the record. False, with `error`: it can't be written, or no heap was ever in memory (the ELF isn't
	// the program that ran, or it was never loaded).
	bool close(std::string& error);
	// "frames, blocks in use at the end" for the run's line.
	const std::string& summary() const { return _summary; }

private:
	std::string _path, _summary;
	bool _video = false;
	std::unique_ptr<debug::HeapTracker> _tracker;
};

}
