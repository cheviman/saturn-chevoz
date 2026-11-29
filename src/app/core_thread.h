/**
 *    Name:         core_thread.h
 *    Description:  The machine on its own thread for saturn's window (#261): it runs frames paced by the audio,
 *                  composes each one and hands the newest to the interface, which draws it on the GPU.
 *    Version:      0.2.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <SDL3/SDL.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace saturn
{
namespace app
{
	// The SATURN pad's two data bytes as the cable sends them (ST-169-R1 table 3.10), 0 = pressed: the first
	// Right Left Down Up Start A C B from bit 7 down, the second R X Y Z L in bits 7-3 and bits 2-0 at 1.
	struct PadBytes
	{
		uint8_t first = 0xFF;
		uint8_t second = 0xFF;
	};

	// One composed frame: RGBA as machine::composeFrame leaves it in the VDP2's buffer.
	struct Frame
	{
		std::vector<uint8_t> rgba;
		int width = 0;
		int height = 0;
		int64_t number = -1;      // the machine's frame count after it ran (machine::framesEmulated)
		bool displayOff = false;
		uint32_t hash = 0;        // FNV-1a 32 of rgba: the frame hash #261 compares with saturn_headless's
	};

	// A frame's hash as the run left it, for --frame-hashes (#261): saturn_headless writes the same lines.
	struct FrameHash
	{
		int64_t number;
		uint32_t hash;
		int width, height;
	};

	// The machine is one per process (machine.h), so there is one CoreThread. Each start() powers the machine on
	// anew (machine::build, #332): a second disc in the same run starts from the state a fresh process starts from.
	class CoreThread
	{
	public:
		// `audio` takes 44,100 Hz stereo float (the SCSP's rate, drainAudio's samples); it may be null for a run
		// with no sound device, which then runs as fast as it can.
		explicit CoreThread(SDL_AudioStream* audio);
		~CoreThread();

		// Powers the machine on with the BIOS and the disc, then starts the thread. False with the reason in `error`,
		// and nothing runs. `maxFrames` > 0 stops the run after that many frames (the hash check); unpaced runs ignore
		// the audio. A run going is refused: stop() it first.
		bool start(const std::string& biosPath, const std::string& discPath, int64_t maxFrames, bool unpaced,
			std::string& error);
		void stop();

		// A run is going (stop() ends it: started() is false again, and the machine has run, see ran()).
		bool started() const { return thread.joinable(); }
		// The machine has powered on in this process at least once.
		bool ran() const { return hasRun; }
		bool finished() const { return done.load(); }
		void setPaused(bool on);
		bool paused() const { return pausedFlag.load(); }
		// While paused, runs exactly one frame.
		void stepFrame();
		void setPad(int port, PadBytes pad);

		// Copies the newest frame into `out` when it is newer than out.number. False when there is none newer.
		bool takeFrame(Frame& out);
		// Why the run stopped by itself (a compose error), empty while it runs.
		std::string failure() const;
		int64_t frameCount() const { return frames.load(); }
		// Frames per second the machine ran over the last second of wall time.
		double rate() const { return fps.load(); }
		// The disc's title and product number from its IP.BIN, as the loader read them.
		std::string discTitle() const { return title; }
		std::string discProduct() const { return product; }
		// Every frame's hash of a run with a frame cap, in order; read it once finished() is true.
		const std::vector<FrameHash>& frameHashes() const { return hashes; }
		// The machine's fields of saturn_headless --trace's line for a capped run's last frame, from "f=" to "rt=" (its
		// line less the frame's audio, " an=" on): what #332 compares to say a power-on reached a fresh process's
		// state, memories and CPUs included, not only the picture. Empty for a run without a cap.
		const std::string& endState() const { return endStateText; }

	private:
		void run();

		SDL_AudioStream* audio;
		std::thread thread;
		std::atomic<bool> quit{false};
		std::atomic<bool> done{false};
		std::atomic<bool> pausedFlag{false};
		std::atomic<int> steps{0};
		std::atomic<int64_t> frames{0};
		std::atomic<double> fps{0.0};
		int64_t maxFrames = 0;
		bool unpaced = false;
		bool hasRun = false;
		std::string title, product;
		std::vector<FrameHash> hashes;
		std::string endStateText;

		mutable std::mutex lock;          // guards newest, pads, failureText
		std::condition_variable wake;     // a pause lifted, a step asked for, or stop
		Frame newest;
		PadBytes pads[2];
		std::string failureText;
	};
}
}
