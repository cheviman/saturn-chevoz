/**
 *    Name:         audio_out.h
 *    Description:  The SCSP's output out of the native headless (#105): each frame's samples taken from the
 *                  engine's ring, their FNV-1a hash as htmlsaturn's diag/audio-hash.mjs mixes it, and the
 *                  --audio file (a 32-bit float stereo WAV at 44,100 Hz).
 *    Version:      0.1.0
 *    Created:      22-11-2026
 *    Modified:     22-11-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace saturn
{
	class ScspEngine;

	// The samples of one frame, in the ring's order.
	struct AudioFrame
	{
		std::vector<float> left, right;
	};

	// Takes everything the engine's ring holds, as the browser's pumpAudio() drains it. Called after every frame,
	// so the 16,384-sample ring (ScspEngine::CAP) never overwrites itself: a frame pushes about 735 (NTSC) or
	// 882 (PAL). Reading the ring changes nothing else in the engine.
	void drainAudio(ScspEngine* engine, AudioFrame& frame);

	// FNV-1a 32 over the raw bits of each float, one 32-bit word per mix, left then right per sample: the mix of
	// diag/audio-hash.mjs (h ^= bits; h = imul(h, 16777619)), not a byte-wise FNV. The comparison is bit for bit.
	constexpr uint32_t AUDIO_HASH_BASIS = 2166136261u;   // FNV-1a 32 offset basis (audio-hash.mjs's start)
	uint32_t audioHash(const AudioFrame& frame, uint32_t h = AUDIO_HASH_BASIS);

	// The --audio file: WAVE_FORMAT_IEEE_FLOAT, 2 channels, 32 bits, 44,100 Hz. Float and not 16-bit PCM because the
	// file is evidence: the samples are written with the bits the engine produced, so the file reproduces the
	// hash and tells two emulators apart where a 16-bit rounding would hide the difference, and any player still
	// plays it. The sizes are patched at close().
	class WavFloatWriter
	{
	public:
		static constexpr uint32_t SAMPLE_RATE = 44100;   // headless.cpp's HZ_AUDIO: the rate runFrame generates samples at (htmlsaturn's)
		static constexpr uint16_t CHANNELS = 2;
		bool open(const std::string& path);
		void write(const AudioFrame& frame);
		bool close();   // false if a write failed
		~WavFloatWriter();
	private:
		std::FILE* file = nullptr;
		uint32_t frames = 0;   // stereo samples written
		bool failed = false;
		void put32(uint32_t v);
		void put16(uint16_t v);
	};
}
