/**
 *    Name:         audio_out.cpp
 *    Description:  The SCSP's output out of the native headless (#21): the frame's drain of the engine's ring, the
 *                  hash of diag/audio-hash.mjs and the 32-bit float WAV of --audio.
 *    Version:      0.1.1
 *    Created:      22-11-2026
 *    Modified:     27-12-2026 (0.1.1: arguments and paths as UTF-8, #356), 22-11-2026
 *    Author:       Sebastian Toyos
 */

#include "headless/audio_out.h"
#include "machine/host_text.h"
#include "scsp/scsp.h"

#include <cstring>

namespace saturn
{
	// The WAV's fixed fields (Microsoft's RIFF WAVE format): a non-PCM format carries an 18-byte fmt chunk
	// (cbSize = 0) and a fact chunk with the sample frames.
	static constexpr uint16_t WAVE_FORMAT_IEEE_FLOAT = 0x0003;
	static constexpr uint16_t BITS_PER_SAMPLE = 32;
	static constexpr uint32_t FMT_CHUNK_SIZE = 18;
	static constexpr uint32_t FACT_CHUNK_SIZE = 4;
	static constexpr uint32_t HEADER_SIZE = 12 + (8 + FMT_CHUNK_SIZE) + (8 + FACT_CHUNK_SIZE) + 8;   // RIFF, fmt, fact, data's head
	static constexpr long FACT_FRAMES_OFFSET = 12 + (8 + FMT_CHUNK_SIZE) + 8;
	static constexpr uint32_t BYTES_PER_FRAME = WavFloatWriter::CHANNELS * (BITS_PER_SAMPLE / 8);

	static uint32_t floatBits(float f)
	{
		uint32_t u;
		std::memcpy(&u, &f, sizeof u);
		return u;
	}

	void drainAudio(ScspEngine* engine, AudioFrame& frame)
	{
		const int n = engine ? engine->samplesAvailable() : 0;
		frame.left.resize(n);
		frame.right.resize(n);
		if(n > 0) engine->readAudio(frame.left.data(), frame.right.data(), n);
	}

	uint32_t audioHash(const AudioFrame& frame, uint32_t h)
	{
		for(size_t i = 0; i < frame.left.size(); i++)
		{
			h ^= floatBits(frame.left[i]);  h *= 16777619u;
			h ^= floatBits(frame.right[i]); h *= 16777619u;
		}
		return h;
	}

	// Little-endian whatever the host is: the WAV's byte order.
	void WavFloatWriter::put32(uint32_t v)
	{
		const unsigned char b[4] = { static_cast<unsigned char>(v), static_cast<unsigned char>(v >> 8), static_cast<unsigned char>(v >> 16), static_cast<unsigned char>(v >> 24) };
		if(std::fwrite(b, 1, 4, file) != 4) failed = true;
	}

	void WavFloatWriter::put16(uint16_t v)
	{
		const unsigned char b[2] = { static_cast<unsigned char>(v), static_cast<unsigned char>(v >> 8) };
		if(std::fwrite(b, 1, 2, file) != 2) failed = true;
	}

	bool WavFloatWriter::open(const std::string& path)
	{
#ifdef _WIN32
		file = _wfopen(pathFromUtf8(path).c_str(), L"wb");
#else
		file = std::fopen(path.c_str(), "wb");
#endif
		if(!file) return false;
		// The sizes go as 0 and are patched at close(), when the frames are known.
		std::fwrite("RIFF", 1, 4, file); put32(0); std::fwrite("WAVE", 1, 4, file);
		std::fwrite("fmt ", 1, 4, file); put32(FMT_CHUNK_SIZE);
		put16(WAVE_FORMAT_IEEE_FLOAT); put16(CHANNELS); put32(SAMPLE_RATE); put32(SAMPLE_RATE * BYTES_PER_FRAME);
		put16(static_cast<uint16_t>(BYTES_PER_FRAME)); put16(BITS_PER_SAMPLE); put16(0);
		std::fwrite("fact", 1, 4, file); put32(FACT_CHUNK_SIZE); put32(0);
		std::fwrite("data", 1, 4, file); put32(0);
		return !failed;
	}

	void WavFloatWriter::write(const AudioFrame& frame)
	{
		if(!file) return;
		for(size_t i = 0; i < frame.left.size(); i++)
		{
			put32(floatBits(frame.left[i]));
			put32(floatBits(frame.right[i]));
		}
		frames += static_cast<uint32_t>(frame.left.size());
	}

	bool WavFloatWriter::close()
	{
		if(!file) return false;
		const uint32_t dataBytes = frames * BYTES_PER_FRAME;
		if(std::fseek(file, 4, SEEK_SET) != 0) failed = true;
		put32(HEADER_SIZE - 8 + dataBytes);
		if(std::fseek(file, FACT_FRAMES_OFFSET, SEEK_SET) != 0) failed = true;
		put32(frames);
		if(std::fseek(file, HEADER_SIZE - 4, SEEK_SET) != 0) failed = true;
		put32(dataBytes);
		if(std::fclose(file) != 0) failed = true;
		file = nullptr;
		return !failed;
	}

	WavFloatWriter::~WavFloatWriter()
	{
		if(file) std::fclose(file);
	}
}
