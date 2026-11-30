/**
 *    Name:         core_thread.cpp
 *    Description:  The machine on its own thread for saturn's window (#261): audio-led pacing, the frame handed over
 *                  composed, the pad applied before each frame.
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */

#include "app/core_thread.h"
#include "machine/machine.h"
#include "headless/audio_out.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

namespace fs = std::filesystem;

// The audio queued ahead of the speakers when the core stops to wait: three frames of the SCSP's 44,100 Hz stereo
// float. Audio-led pacing (docs/decisions.md, #261): the SCSP's sample clock sets the speed, so the sound never runs
// dry or piles up, and the picture shows whichever frame is newest at each vsync; a field of 59.83 Hz on a 60 Hz
// screen then repeats one frame about every six seconds. Fewer frames ahead underran on a loaded machine; more
// only add latency.
#define CORE_AUDIO_FRAMES_AHEAD  3
#define CORE_AUDIO_RATE          44100   // WavFloatWriter::SAMPLE_RATE: the rate runFrame makes samples at
#define CORE_AUDIO_CHANNELS      2
#define CORE_FIELD_RATE_NTSC     60      // a frame's worth of samples, rounded up: NTSC's 59.83 Hz field
#define CORE_AUDIO_LEAD_BYTES    (CORE_AUDIO_FRAMES_AHEAD * (CORE_AUDIO_RATE / CORE_FIELD_RATE_NTSC + 1) * CORE_AUDIO_CHANNELS * (int)sizeof(float))
// How long the core sleeps while the queue is full or it is paused: well under a frame, so a frame is never late.
#define CORE_WAIT_MS             1
#define FNV1A_BASIS              0x811C9DC5u   // FNV-1a 32 (headless.cpp's fnv1a, emu/tests/compare/trace.mjs)
#define FNV1A_PRIME              0x01000193u

namespace saturn
{
namespace app
{
	using namespace saturn::machine;

	static uint32_t fnv1a(const uint8_t* data, size_t size)
	{
		uint32_t h = FNV1A_BASIS;
		for(size_t i = 0; i < size; i++)
		{
			h ^= data[i];
			h *= FNV1A_PRIME;
		}
		return h;
	}

	// headless.cpp's hexStr(v, 8): "0x" and eight lowercase digits.
	static std::string hex8(uint32_t v)
	{
		char text[16];
		std::snprintf(text, sizeof text, "0x%08x", (unsigned)v);
		return text;
	}

	// The machine's fields of headless.cpp's --trace line, in its order and format, for the frame just run.
	static std::string traceFields()
	{
		std::ostringstream line;
		line << "f=" << (framesEmulated - 1)
			<< " m=" << hex8(cpu->pc)
			<< " mc=" << cpu->cycles
			<< " s=" << hex8(cpuSlave->pc)
			<< " sc=" << cpuSlave->cycles
			<< " sh=" << (bus.smpcSlaveOn ? 1 : 0)
			<< " wl=" << hex8(fnv1a(bus.wramLow.data(), bus.wramLow.size()))
			<< " wh=" << hex8(fnv1a(bus.wramHigh.data(), bus.wramHigh.size()))
			<< " vr=" << hex8(fnv1a(bus.vdp2Vram.data(), bus.vdp2Vram.size()))
			<< " v1=" << hex8(fnv1a(bus.vdp1Vram.data(), bus.vdp1Vram.size()))
			<< " sr=" << hex8(fnv1a(bus.soundRam.data(), bus.soundRam.size()))
			<< " rt=" << bus.rtcMs;
		return line.str();
	}

	CoreThread::CoreThread(SDL_AudioStream* audio) : audio(audio) {}

	CoreThread::~CoreThread()
	{
		stop();
	}

	bool CoreThread::start(const std::string& biosPath, const std::string& discPath, int64_t frameCap, bool noPacing,
		std::string& error)
	{
		if(started()) { error = "the machine is already running a disc"; return false; }
		std::ifstream biosFile(biosPath, std::ios::binary);
		if(!biosFile.is_open()) { error = "can't read the BIOS file " + biosPath; return false; }
		std::vector<uint8_t> biosBytes((std::istreambuf_iterator<char>(biosFile)), std::istreambuf_iterator<char>());

		// What a run hands over starts as it does in a fresh process: an earlier run's hashes, failure and last frame
		// are not this one's, a pause doesn't carry into the next disc, and its sound still queued is not played.
		hashes.clear();
		endStateText.clear();
		title.clear();
		product.clear();
		frames = 0;
		fps = 0.0;
		steps = 0;
		pausedFlag = false;
		{
			std::lock_guard<std::mutex> guard(lock);
			newest = Frame{};
			failureText.clear();
		}
		if(audio) SDL_ClearAudioStream(audio);

		// The headless's order (main): the machine wired (built anew when it ran before, #332), the BIOS applied, the
		// disc mounted, tracing on.
		hasRun = true;
		build();
		applyBios(fs::path(biosPath).filename().string(), biosBytes.data(), biosBytes.size());
		try { reader = loadDiscFromCue(discPath); }
		catch(const DiscError& e) { error = e.what(); return false; }
		if(const auto* info = reader->info())
		{
			title = info->title;
			product = info->productNumber;
		}
		cpuSlave->tracing = true;
		cpu->tracing = true;

		maxFrames = frameCap;
		unpaced = noPacing || audio == nullptr;
		quit = false;
		done = false;
		thread = std::thread(&CoreThread::run, this);
		return true;
	}

	void CoreThread::stop()
	{
		quit = true;
		wake.notify_all();
		if(thread.joinable()) thread.join();
	}

	void CoreThread::setPaused(bool on)
	{
		pausedFlag = on;
		wake.notify_all();
	}

	void CoreThread::stepFrame()
	{
		steps++;
		wake.notify_all();
	}

	void CoreThread::setPad(int port, PadBytes pad)
	{
		if(port < 0 || port > 1) return;
		std::lock_guard<std::mutex> guard(lock);
		pads[port] = pad;
	}

	bool CoreThread::takeFrame(Frame& out)
	{
		std::lock_guard<std::mutex> guard(lock);
		if(newest.number <= out.number) return false;
		out = newest;
		return true;
	}

	std::string CoreThread::failure() const
	{
		std::lock_guard<std::mutex> guard(lock);
		return failureText;
	}

	void CoreThread::run()
	{
		AudioFrame sound;
		std::vector<float> interleaved;
		Frame made;
		auto rateStart = std::chrono::steady_clock::now();
		int64_t rateFrames = 0;

		while(!quit && (maxFrames <= 0 || framesEmulated < maxFrames))
		{
			if(pausedFlag && steps.load() == 0)
			{
				std::unique_lock<std::mutex> guard(lock);
				wake.wait_for(guard, std::chrono::milliseconds(CORE_WAIT_MS), [this] { return quit || !pausedFlag || steps.load() > 0; });
				continue;
			}
			if(!unpaced && !pausedFlag && SDL_GetAudioStreamQueued(audio) > CORE_AUDIO_LEAD_BYTES)
			{
				SDL_Delay(CORE_WAIT_MS);
				continue;
			}
			if(steps.load() > 0) steps--;

			{
				// The pad before the frame: the SMPC reads the port at the INTBACK the frame's code asks for.
				std::lock_guard<std::mutex> guard(lock);
				for(int port = 0; port < 2; port++)
				{
					bus.ports[port].a = pads[port].first;
					bus.ports[port].b = pads[port].second;
				}
			}
			runFrame();

			drainAudio(bus.scspEngine, sound);
			if(audio && !unpaced)
			{
				interleaved.resize(sound.left.size() * CORE_AUDIO_CHANNELS);
				for(size_t i = 0; i < sound.left.size(); i++)
				{
					interleaved[i * 2] = sound.left[i];
					interleaved[i * 2 + 1] = sound.right[i];
				}
				SDL_PutAudioStreamData(audio, interleaved.data(), (int)(interleaved.size() * sizeof(float)));
			}

			std::string error;
			if(!composeFrame(made.displayOff, error))
			{
				std::lock_guard<std::mutex> guard(lock);
				failureText = "VDP1 compose: " + error;
				break;
			}
			made.rgba = vdp2->fb;
			made.width = vdp2->width;
			made.height = vdp2->height;
			made.number = framesEmulated;
			made.hash = fnv1a(made.rgba.data(), made.rgba.size());
			if(maxFrames > 0) hashes.push_back({made.number, made.hash, made.width, made.height});
			{
				std::lock_guard<std::mutex> guard(lock);
				std::swap(newest, made);
			}
			frames = framesEmulated;

			rateFrames++;
			const auto now = std::chrono::steady_clock::now();
			const double seconds = std::chrono::duration<double>(now - rateStart).count();
			if(seconds >= 1.0)
			{
				fps = rateFrames / seconds;
				rateFrames = 0;
				rateStart = now;
			}
		}
		if(maxFrames > 0 && framesEmulated > 0) endStateText = traceFields();
		done = true;
	}
}
}
