/**
 *    Name:         core_thread.h
 *    Description:  The machine on its own thread for chevoz's window (#88): it runs frames paced by the audio,
 *                  has each one composed on the composing thread (#162) and the newest handed to the interface,
 *                  which draws it on the GPU.
 *    Version:      0.3.8
 *    Created:      29-11-2026
 *    Modified:     01-01-2027 (0.3.8: callsServed, #92), 31-12-2026 (0.3.7: #383, frames drawn by the GPU), 26-12-2026 (0.3.6: --sci-port, #348; 0.3.5: the run's input recorded and replayed, #261), 21-12-2026 (0.3.4: the video viewers' read, VideoView, between two frames, #262),
 *                  16-12-2026 (0.3.3: PadBytes carries the kind and the 3D pad's and wheel's axes, #260)
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "debug/sci_log.h"
#include "debug/sci_serial.h"
#include "debug/video.h"
#include "headless/audio_out.h"
#include "headless/replay.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <cstdint>
#include <mutex>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace saturn
{
namespace debug { class Session; class EventWatch; }
class Vdp1;
class Vdp2;
namespace vdp2_gpu { struct Picture; }

namespace app
{
	// What the window plugs into a port (#260), as --input names them: nothing, a SATURN pad, a 3D Control Pad, an
	// Arcade Racer. The core thread makes it the bus's ControllerKind (pad_input.h's toController).
	enum PadKind : uint8_t { PAD_KIND_NONE, PAD_KIND_PAD, PAD_KIND_PAD3D, PAD_KIND_WHEEL };

	// One port's controller as the window reads it: its kind, and the fields its format sends. The two button bytes
	// are the cable's (ST-169-R1 table 3.10), 0 = pressed: the first Right Left Down Up Start A C B from bit 7 down,
	// the second R X Y Z L in bits 7-3 and bits 2-0 at 1. The axes are the 3D pad's and the Arcade Racer's, at rest
	// as the bus's Controller starts them.
	struct PadBytes
	{
		PadKind kind = PAD_KIND_NONE;
		uint8_t first = 0xFF;
		uint8_t second = 0xFF;
		uint8_t ax = 0x80, ay = 0x80;   // the 3D pad's stick
		uint8_t ar = 0x00, al = 0x00;   // the 3D pad's triggers
		uint8_t wheel = 127;            // the Arcade Racer's wheel, centre 127 (Arcade Racer bulletin, table 1)
	};

	// One composed frame: RGBA as machine::composeFrame leaves it in the VDP2's buffer.
	// One the GPU drew (#383, CoreThread::setGpu) has it in `picture` instead, with rgba empty and hash 0 until somebody
	// needs its pixels (CoreThread::finishFrame): the processor composes those, and the two are the same dots.
	struct Frame
	{
		std::vector<uint8_t> rgba;
		std::shared_ptr<vdp2_gpu::Picture> picture;
		int width = 0;
		int height = 0;
		int64_t number = -1;      // the machine's frame count after it ran (machine::framesEmulated)
		uint64_t order = 0;       // how many frames the core had handed over with it, 0 for none: it only grows, while
		                          // `number` goes back when a state of an earlier frame is loaded
		bool displayOff = false;
		uint32_t hash = 0;        // FNV-1a 32 of rgba: the frame hash #88 compares with chevoz_headless's
	};

	// A frame of one colour: the display off, or every pixel the first one's RGB (the BIOS's black before it
	// draws, a fade). No picture of a game (main.cpp's endPlay keeps the card's picture), and what a BIOS that
	// never drew shows (#130: the no-picture notice). A frame with no pixels counts as one colour.
	inline bool oneColour(const Frame& frame)
	{
		if(frame.displayOff || frame.rgba.size() < 4) return true;
		for(size_t i = 4; i + 3 < frame.rgba.size(); i += 4)
			if(frame.rgba[i] != frame.rgba[0] || frame.rgba[i + 1] != frame.rgba[1] || frame.rgba[i + 2] != frame.rgba[2]) return false;
		return true;
	}

	// A frame's hash as the run left it, for --frame-hashes (#88): chevoz_headless writes the same lines.
	struct FrameHash
	{
		int64_t number;
		uint32_t hash;
		int width, height;
	};

	// What the development layer's video viewers show (#262): debug/video.h's reads of the machine at one point
	// between two frames. Reading them redraws and decodes on the machine and puts it back as it was.
	struct VideoView
	{
		int64_t frame = -1;                         // the machine's frame count when it was read
		debug::Vdp1List list;
		std::vector<std::vector<uint32_t>> dots;    // each table's dots, bank indices (y * list.bankWidth + x)
		debug::Vdp2State vdp2;
		std::vector<debug::VramRegion> vdp1Vram, vdp2Vram, cram;
		std::string error;                          // why it could not be read; the rest is then empty
	};

	// machine::CART_BY_SERIAL, which this header doesn't include (core_thread.cpp checks the two agree).
	const int CORE_CART_BY_SERIAL = -1;

	// The machine is one per process (machine.h), so there is one CoreThread. Each start() powers the machine on
	// anew (machine::build, #130): a second disc in the same run starts from the state a fresh process starts from.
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

		// Copies the newest frame into `out` when it was handed over after it (Frame::order). False when there is none.
		bool takeFrame(Frame& out);
		// Once stop() returned: the run's last frame with its pixels, when `out` is one the GPU drew.
		void takeLast(Frame& out);
		// Who draws the frames from the next one on (#383): `draw` gets the composing thread's copy of the machine, on
		// that thread, and gives the picture, or null for the processor to compose the frame. Empty, the processor
		// always, as at the start and in a run of a set number of frames (its hashes are of pixels). It waits for the
		// frame in hand: the `draw` before isn't in use when it returns. From the interface's thread.
		using GpuDraw = std::function<std::shared_ptr<vdp2_gpu::Picture>(Vdp2&, Vdp1&, bool& displayOff)>;
		void setGpu(GpuDraw draw);
		// Why the run stopped by itself (a compose error), empty while it runs.
		std::string failure() const;
		// The machine's frame count, once that frame was handed over: takeFrame() then has it or a later one.
		int64_t frameCount() const { return frames.load(); }
		// Frames per second the machine ran over the last second of wall time.
		double rate() const { return fps.load(); }
		// The sound still queued ahead of the speakers when a frame's was added, in milliseconds: the lowest of the
		// last second, and -1 for a run with no sound or before its first second (#143). It is the margin a slow
		// frame has: at 0 the queue ran dry.
		double audioLeadMs() const { return leadLowMs.load(); }
		// Frames of this run whose sound found the queue empty, the first one apart: each is a gap heard (#143).
		int64_t audioDryCount() const { return audioDry.load(); }
		// One line a second on std::clog with the frame, the rate and the two above (--rate-log, #143): the window's
		// pacing measured without reading the screen. Set before start().
		void setRateLog(bool on) { rateLog = on; }
		// The disc's title and product number from its IP.BIN, as the loader read them.
		std::string discTitle() const { return title; }
		std::string discProduct() const { return product; }
		// Every frame's hash of a run with a frame cap, in order; read it once finished() is true.
		const std::vector<FrameHash>& frameHashes() const { return hashes; }
		// The machine's fields of chevoz_headless --trace's line for a capped run's last frame, from "f=" to "rt=" (its
		// line less the frame's audio, " an=" on): what #130 compares to say a power-on reached a fresh process's
		// state, memories and CPUs included, not only the picture. Empty for a run without a cap.
		const std::string& endState() const { return endStateText; }

		// Save states (#91). The machine is the core thread's alone, so a save or a load is a request it takes
		// between two frames (paused or not); the interface asks and later reads the answer.
		//  - saveState: the state and a thumbnail of the newest frame to `path` (state_slots.h's file).
		//  - loadState: the state from `path`; on success the frame it holds is composed and handed over at once,
		//    and the audio queued ahead is dropped (it belongs to the run that was left).
		void saveState(const std::string& path, int slot);
		void loadState(const std::string& path);
		// True while a request waits or runs.
		bool stateBusy() const { return stateRequest.load() != STATE_NONE || stateServing.load(); }
		// The last request's result: true with what was done, false with why not; read once (it is then cleared).
		bool takeStateResult(bool& ok, std::string& message);
		// The --frame-hashes run's control points (#91): save at frame N into `path`, or load `path` before the
		// first frame, from the command line.
		void saveAtFrame(int64_t frame, const std::string& path) { saveFrame = frame; saveFramePath = path; }
		void loadBeforeStart(const std::string& path) { loadFirstPath = path; }

		// The development layer's VDP2 layer switches (#92), a bit per screen: NBG0 to NBG3, RBG0 and the sprite layer
		// (LAYER_NAMES' order; NBG0's takes RBG1 with it, which is drawn in its place, ST-058-R2 p.224). Only the
		// picture changes, never the machine. Paused, the frame in hand is composed again.
		static const int LAYER_COUNT = 6;
		static const char* const LAYER_NAMES[LAYER_COUNT];
		void setLayersOff(unsigned mask) { layerMask = mask; wake.notify_all(); }
		unsigned layersOff() const { return layerMask.load(); }
		// The VDP1's switches (#92), Vdp1::VIEW_*: the frame on the screen is composed from the list drawn again
		// without that (debug::withVdp1Off); the machine runs the same. The save and put back it takes make a frame
		// slower while any is on.
		void setVdp1Off(unsigned mask) { vdp1Mask = mask; wake.notify_all(); }
		unsigned vdp1Off() const { return vdp1Mask.load(); }

		// The video viewers (#262): a read of the machine for VideoView, a request the core takes between two frames
		// (paused or not), as a save state. takeVideo copies the newest read once; false when none is newer.
		void requestVideo();
		bool videoBusy() const { return videoRequest.load(); }
		bool takeVideo(VideoView& out);

		// The next start()'s input written to `record` as the run goes, or taken from `replay` instead of the pads
		// (#261, headless/replay.h: chevoz_headless's file). One run's, as loadBeforeStart. Empty: neither.
		void recordNext(const std::string& record) { recordNextPath = record; }
		void replayNext(const std::string& from) { replayNextPath = from; }

		// Backup RAM files (#91): the internal memory's and the cartridge's, read when the disc is mounted (a file
		// that isn't there yet is not an error: the console's memory runs and the file is written later) and written
		// back once a game has written to the memory and BACKUP_WRITE_FRAMES frames have passed, and when the run
		// ends. Empty paths: nothing is read or written. Set before start().
		// The files are <folder>/<product>.internal.bkr and <product>.cart.bkr, or shared.internal.bkr and
		// shared.cart.bkr when `shared` (one memory for every game, as one console's).
		void setBackupFolder(const std::string& folder, bool shared) { backupFolder = folder; backupShared = shared; }
		const std::string& internalBackupFile() const { return backupPath; }
		const std::string& cartBackupFile() const { return cartBackupPath; }
		// The region (machine::applyRegion's mode), applied once the disc is mounted; regionName() is the result.
		// Called on start()'s thread once the disc is mounted, with its product number, before the region and the
		// backup memories are applied: the per-game settings set them there (#91).
		void onDiscMounted(std::function<void(const std::string&)> callback) { discMounted = std::move(callback); }
		void setRegion(const std::string& mode) { regionMode = mode; }
		// The cartridge for the next start (machine::CART_OPTIONS's type, or machine::CART_BY_SERIAL): set by the
		// disc-mounted callback, so a game's own Expansion setting picks it (#91).
		void setCart(int type) { cartType = type; }
		std::string regionName() const { return regionText; }
		// Frames of sound queued ahead of the speakers (Settings, Audio: latency), 1 to 8.
		void setAudioLead(int lead) { audioLeadFrames = lead < 1 ? 1 : (lead > 8 ? 8 : lead); }
		// What the files said when the disc was mounted, for the menu ("loaded", "new", or why not).
		std::string backupStatus() const;

		// The debugging core on this machine (#92, piece 2; debug::Session, hosted). The machine stays this thread's:
		// a panel or the MCP hands it a closure, which runs on the core's thread between two frames, or while a stop
		// holds one, with the frame in hand composed. The future gives what the closure threw. Calling attaches the
		// debugger; it goes with detachDebugger or the run. With none attached the frames run as without it.
		std::future<void> call(std::function<void(debug::Session&)> ask);
		// The closures of call() served so far; inside one, it counts itself. A panel that keeps the count of its last
		// read knows when another face (the MCP) has asked something since, which may have moved the machine (#92).
		uint64_t callsServed() const { return served.load(); }
		void detachDebugger();
		// The alerts (#8, debug/event_watch.h) for the next start's run, which is then watched from its first frame by
		// a debugger attached for that; `watch` outlives the run. Null: none, and nothing is attached for it.
		void setEventWatch(debug::EventWatch* watch) { eventWatch = watch; }
		// Something that reads the machine after every frame, on the core's thread (#263's panel). Set and read only
		// from that thread, inside a call()'s closure, which owns nothing of it: the run's end drops it there.
		struct FrameWatch
		{
			virtual ~FrameWatch() = default;
			virtual void frameEnded(int64_t frame) = 0;
			virtual bool readsChips() const { return false; }     // waits for the frame's composition first
		};
		void setFrameWatch(std::shared_ptr<FrameWatch> watch) { watcher = std::move(watch); watched = watcher != nullptr; }
		const std::shared_ptr<FrameWatch>& frameWatch() const { return watcher; }
		bool framesWatched() const { return watched.load(); }
		// A breakpoint, watchpoint or step holds the machine inside a frame.
		bool heldInFrame() const { return held.load(); }
		// The next start's run waits paused before its first frame (the MCP's load).
		// `within` (#357): that start's disc is one an MCP client named, its files held to this folder.
		void startPaused(const std::filesystem::path& within = {}) { pauseAtStart = true; startFolder = within; }
		// Why the last start()'s disc didn't load; empty when it did.
		const std::string& startError() const { return startFailure; }
		// --sci-port (#348, debug/sci_serial.h): the listening port every start()'s SH-2s are wired to; `port` outlives
		// the runs. Set before start().
		void setSciPort(debug::SciPort* port) { sciPort = port; }
		bool startPending() const { return pauseAtStart; }     // no start() came since startPaused()
		void cancelStartPaused() { pauseAtStart = false; startFolder.clear(); }

	private:
		struct Debugger;    // the Session and its host (core_thread.cpp)
		struct GpuDrawer;   // asked by the composing thread before each frame (core_thread.cpp)
		std::unique_ptr<GpuDrawer> gpu;
		void run();
		void attachDebugger();
		void serveDebugger();
		void endDebugger();
		// A frame's two halves: its input before it, and after it the sound, the composition, the files and the rate.
		// False ends the run, failureText saying why.
		bool frameBefore();
		bool frameAfter();
		bool finishFrame();     // the composing thread's frame in hand
		std::unique_ptr<Debugger> debugger;     // the core thread's
		debug::EventWatch* eventWatch = nullptr;
		std::shared_ptr<FrameWatch> watcher;    // the core thread's
		std::atomic<bool> watched{false};
		std::vector<uint8_t> biosImage;
		std::deque<std::pair<std::function<void(debug::Session&)>, std::promise<void>>> asks;    // guarded by lock
		std::atomic<bool> askPending{false}, detachPending{false}, held{false};
		bool frameFailed = false;
		bool pauseAtStart = false;
		std::filesystem::path startFolder;   // startPaused()'s `within`, for the next start()
		std::string startFailure;
		bool serving = false;       // the core thread's: a closure of call() is being served
		std::atomic<uint64_t> served{0};    // callsServed()
		// The frame loop's, from one frame to the next.
		struct Loop
		{
			std::vector<float> interleaved;
			Frame made;
			std::chrono::steady_clock::time_point rateStart;
			int64_t rateFrames = 0;
			int lowQueued = -1;      // the second's lowest queue, in bytes, -1 before a frame's sound
			bool soundPut = false;
		} loop;
		AudioFrame sound;
		void serveStateRequest(const Frame& shown);
		void serveVideoRequest();
		// The switches' layers on the VDP2 as it stands (a SYSRES builds another); true when that changed them.
		bool applyLayers();
		// Each SH-2's SCI lines (#92, #26, debug/sci_log.h) go to std::clog, and so to the log.
		debug::SciLog sciLog;
		debug::SciPort* sciPort = nullptr;
		std::atomic<unsigned> layerMask{0};
		unsigned layersApplied = 0;   // the core thread's
		std::atomic<unsigned> vdp1Mask{0};
		unsigned vdp1Applied = 0;     // the core thread's
		// The frame composed now as the switches show it, into `made` and published. On the core thread.
		bool publishShown(Frame& made, std::string& error);
		bool startRecording(std::string& error);
		// A frame's input on the bus: the recording's while one replays, else the pads; written when recording.
		// False with failureText when the replay's bytes differ.
		bool applyInput();
		// The recording ends at the machine's frame and the replay stops: the run stops, or a state takes it elsewhere.
		void endRecording();
		std::string recordNextPath, replayNextPath;
		std::vector<uint8_t> startStateBytes;   // the --load-state's, for the recording's header
		std::string startStatePath;
		InputRecorder recorder;
		InputReplay replay;
		bool replaying = false;
		size_t replayStep = 0;
		bool loadStateFile(const std::string& path, std::string& message);
		// A composed frame (frame.fb) handed to the interface as the newest, on the thread that composed it.
		void publishFrame(const Vdp2& frame, int64_t number, bool displayOff, Frame& made);
		uint64_t published = 0;           // guarded by lock: Frame::order's count, one for every run
		void writeBackups();
		std::string backupFolder, backupPath, cartBackupPath, backupText, regionMode = "bios", regionText;
		int cartType = CORE_CART_BY_SERIAL;
		bool backupShared = false;
		std::function<void(const std::string&)> discMounted;
		std::atomic<int> audioLeadFrames{3};
		int64_t backupDirtySince = -1;    // the frame the memory was first seen written since the last write, -1 none

		static const int STATE_NONE = 0, STATE_SAVE = 1, STATE_LOAD = 2;
		// The kind, the path and the slot change together under `lock`; the core takes all three at once and clears
		// the kind, so a request made while another is served waits its turn instead of being cleared with it.
		std::atomic<int> stateRequest{STATE_NONE};
		std::atomic<bool> stateServing{false};
		std::string statePath;            // guarded by lock, with stateSlot
		int stateSlot = 0;
		bool stateResultReady = false;    // guarded by lock, with stateOk and stateMessage
		bool stateOk = false;
		std::string stateMessage;
		int64_t saveFrame = -1;

		std::atomic<bool> videoRequest{false};
		VideoView video;                  // guarded by lock, with videoOrder and videoTaken
		uint64_t videoOrder = 0, videoTaken = 0;
		std::string saveFramePath, loadFirstPath;

		SDL_AudioStream* audio;
		std::thread thread;
		std::atomic<bool> quit{false};
		std::atomic<bool> done{false};
		std::atomic<bool> pausedFlag{false};
		std::atomic<int> steps{0};
		std::atomic<int64_t> frames{0};
		std::atomic<double> fps{0.0};
		std::atomic<double> leadLowMs{-1.0};
		std::atomic<int64_t> audioDry{0};
		bool rateLog = false;
		int64_t maxFrames = 0;
		bool unpaced = false;
		bool hasRun = false;
		std::string title, product;
		std::vector<FrameHash> hashes;
		std::string endStateText;

		mutable std::mutex lock;          // guards newest, pads, failureText
		std::condition_variable wake;     // a pause lifted, a step asked for, or stop
		Frame newest;
		// Port 1 starts with a pad and port 2 empty, as the bus's ports do, until the window's first read.
		PadBytes pads[2] = { PadBytes{ PAD_KIND_PAD }, PadBytes{} };
		std::string failureText;
	};
}
}
