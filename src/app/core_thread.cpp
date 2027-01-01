/**
 *    Name:         core_thread.cpp
 *    Description:  The machine on its own thread for chevoz's window (#88): audio-led pacing, the frame handed over
 *                  composed, the pad applied before each frame.
 *    Version:      0.3.9
 *    Created:      29-11-2026
 *    Modified:     01-01-2027 (0.3.9: callsServed, #92), 31-12-2026 (0.3.8: #383, frames drawn by the GPU), 27-12-2026 (0.3.7: paths taken as UTF-8, #356; the lead is not read from the first sound after a start, a pause or a load, #143), 27-12-2026 (0.3.6: a question is answered once the held frame is up to date, #92), 26-12-2026 (0.3.5: --sci-port, #348; 0.3.4: the run's input recorded and replayed, #261), 21-12-2026 (0.3.3: the video viewers' read between two frames, #262),
 *                  16-12-2026 (0.3.2: the port's kind and axes, not only the pad's bytes, #260)
 *    Author:       Sebastian Toyos
 */

#include "app/core_thread.h"
#include "machine/host_text.h"
#include "debug/debugger.h"
#include "debug/event_watch.h"
#include "debug/log_taps.h"
#include "app/pad_input.h"
#include "app/state_slots.h"
#include "machine/machine.h"
#include "system_bus/write_record.h"
#include "vdp2_gpu/gpu_composer.h"
#include "vdp2_worker/vdp2_worker.h"
#include "headless/audio_out.h"

#include <cctype>
#include <chrono>
#include <set>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>

namespace fs = std::filesystem;

// The audio queued ahead of the speakers when the core stops to wait: three frames of the SCSP's 44,100 Hz stereo
// float. Audio-led pacing (docs/decisions.md, #88): the SCSP's sample clock sets the speed, so the sound never runs
// dry or piles up, and the picture shows whichever frame is newest at each vsync; a field of 59.83 Hz on a 60 Hz
// screen then repeats one frame about every six seconds. Fewer frames ahead underran on a loaded machine; more
// only add latency.
#define CORE_AUDIO_FRAMES_AHEAD  3
#define CORE_AUDIO_RATE          44100   // WavFloatWriter::SAMPLE_RATE: the rate runFrame makes samples at
#define CORE_AUDIO_CHANNELS      2
#define CORE_FIELD_RATE_NTSC     60      // a frame's worth of samples, rounded up: NTSC's 59.83 Hz field
// One frame's sound in bytes; the lead is a number of these, CORE_AUDIO_FRAMES_AHEAD unless Settings, Audio changes it.
#define CORE_AUDIO_FRAME_BYTES   ((CORE_AUDIO_RATE / CORE_FIELD_RATE_NTSC + 1) * CORE_AUDIO_CHANNELS * (int)sizeof(float))
#define CORE_MS_PER_SECOND       1000.0
#define CORE_AUDIO_BYTES_PER_SECOND (CORE_AUDIO_RATE * CORE_AUDIO_CHANNELS * (int)sizeof(float))
// How long the core sleeps while the queue is full or it is paused: well under a frame, so a frame is never late.
#define CORE_WAIT_MS             1
#define FNV1A_BASIS              0x811C9DC5u   // FNV-1a 32 (headless.cpp's fnv1a, emu/tests/compare/trace.mjs)
#define FNV1A_PRIME              0x01000193u
// A game writes its save in a burst of frames (the BIOS's backup library copies a file block by block): written a
// second after the last write was seen started, a save is on disk before the player can quit, and the file isn't
// rewritten for every block. //? Measured on no game yet: Daytona USA's save took one frame's burst in #32's runs.
#define BACKUP_WRITE_FRAMES      60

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

	const char* const CoreThread::LAYER_NAMES[CoreThread::LAYER_COUNT] = { "nbg0", "nbg1", "nbg2", "nbg3", "rbg0", "sprite" };

	bool CoreThread::applyLayers()
	{
		const unsigned mask = layersApplied = layerMask.load();
		std::set<std::string> off;
		for(int i = 0; i < LAYER_COUNT; i++)
			if(mask >> i & 1) off.insert(LAYER_NAMES[i]);
		if(mask & 1) off.insert("rbg1");
		const bool vdp1Changed = vdp1Applied != vdp1Mask.load();
		vdp1Applied = vdp1Mask.load();
		if(vdp2->layersOff == off) return vdp1Changed;
		vdp2->layersOff = std::move(off);
		return true;
	}

	bool CoreThread::publishShown(Frame& made, std::string& error)
	{
		bool composed = false;
		try
		{
			debug::withVdp1Off(vdp1Mask.load(), [&]
			{
				composed = composeFrame(made.displayOff, error);
				if(composed) publishFrame(*vdp2, framesEmulated, made.displayOff, made);
			});
		}
		catch(const debug::DebugError& e) { error = e.what(); return false; }
		return composed;
	}

	struct CoreThread::Debugger : debug::Host
	{
		explicit Debugger(CoreThread& core) : core(core) {}
		// A long run asked of the core ends when the game is closed.
		bool beforeFrame() override { return !core.quit && core.frameBefore(); }
		void afterFrame() override
		{
			debug::SciLog::flush();     // as a frame run without a debugger ends (#144)
			if(!core.frameAfter()) core.frameFailed = true;
		}
		void stateLoaded() override
		{
			if(core.recorder.recording() || core.replaying) core.endRecording();
			if(core.audio) SDL_ClearAudioStream(core.audio);
			core.loop.soundPut = false;
			Frame made;
			std::string error;
			core.publishShown(made, error);
			core.frames = framesEmulated;
		}
		bool hostPaused() const override { return core.paused(); }
		void setHostPaused(bool on) override { core.setPaused(on); }
		CoreThread& core;
		debug::Session session;     // goes first: it ends a held frame through the host
	};

	// #383: a frame the GPU draws goes to the interface as the picture it is.
	struct CoreThread::GpuDrawer : vdp2_worker::FrameDrawer
	{
		GpuDrawer(CoreThread& core, GpuDraw draw) : core(core), drawFrame(std::move(draw)) {}

		bool draw(Vdp2& vdp2, Vdp1& vdp1, int64_t number) override
		{
			if(core.maxFrames > 0) return false;
			Frame made;
			made.picture = drawFrame(vdp2, vdp1, made.displayOff);
			if(!made.picture) return false;
			made.width = made.picture->width;
			made.height = made.picture->height;
			made.number = number;
			{
				std::lock_guard<std::mutex> guard(core.lock);
				made.order = ++core.published;
				std::swap(core.newest, made);
			}
			core.frames = number;
			return true;
		}

		CoreThread& core;
		GpuDraw drawFrame;
	};

	CoreThread::CoreThread(SDL_AudioStream* audio) : audio(audio)
	{
		// The log sources a run turns on (#92) write to std::clog, which the log file and so the panel take.
		debug::setLogTapWriter([](const std::string& line) { std::clog << line << std::endl; });
	}

	std::future<void> CoreThread::call(std::function<void(debug::Session&)> ask)
	{
		std::promise<void> answer;
		std::future<void> answered = answer.get_future();
		std::lock_guard<std::mutex> guard(lock);
		if(!started() || done.load())
		{
			answer.set_exception(std::make_exception_ptr(debug::DebugError("no game is running")));
			return answered;
		}
		asks.emplace_back(std::move(ask), std::move(answer));
		askPending = true;
		wake.notify_all();
		return answered;
	}

	void CoreThread::detachDebugger()
	{
		detachPending = true;
		wake.notify_all();
	}

	void CoreThread::attachDebugger()
	{
		if(debugger) return;
		auto made = std::make_unique<Debugger>(*this);
		made->session.attach(*made, {title, product, cart ? std::string(cart->name) : std::string()}, biosImage);
		if(eventWatch) made->session.setEventWatch(eventWatch);
		debugger = std::move(made);
	}

	// The closures asked for, on the core thread with the frame in hand composed. The first one attaches the debugger.
	void CoreThread::serveDebugger()
	{
		std::deque<std::pair<std::function<void(debug::Session&)>, std::promise<void>>> now;
		{
			std::lock_guard<std::mutex> guard(lock);
			now.swap(asks);
			askPending = false;
		}
		for(auto& [ask, answer] : now)
		{
			std::exception_ptr failed;
			try
			{
				attachDebugger();
				serving = true;
				served++;
				ask(debugger->session);
			}
			catch(...) { failed = std::current_exception(); }
			// The answer goes last: who asked reads heldInFrame() as soon as it comes, and must not find the one of before.
			serving = false;
			held = debugger && debugger->session.inFrame();
			if(failed) answer.set_exception(failed);
			else answer.set_value();
		}
	}

	void CoreThread::endDebugger()
	{
		debugger.reset();   // a held frame runs to its end first
		held = false;
	}

	void CoreThread::setGpu(GpuDraw draw)
	{
		setFrameDrawer(nullptr);
		gpu.reset();
		if(!draw) return;
		gpu = std::make_unique<GpuDrawer>(*this, std::move(draw));
		setFrameDrawer(gpu.get());
	}

	void CoreThread::takeLast(Frame& out)
	{
		std::lock_guard<std::mutex> guard(lock);
		if(out.picture && !newest.rgba.empty()) out = newest;
	}

	CoreThread::~CoreThread()
	{
		stop();
		setGpu({});
	}

	bool CoreThread::start(const std::string& biosPath, const std::string& discPath, int64_t frameCap, bool noPacing,
		std::string& error)
	{
		if(started()) { error = "the machine is already running a disc"; return false; }
		startFailure.clear();
		std::ifstream biosFile(pathFromUtf8(biosPath), std::ios::binary);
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
		pausedFlag = pauseAtStart;
		pauseAtStart = false;
		held = askPending = detachPending = false;
		frameFailed = false;
		{
			std::lock_guard<std::mutex> guard(lock);
			newest = Frame{};
			failureText.clear();
			// A save or a load asked for just before the disc changed is not the new game's: served now it would
			// write this game's state into the other's slot.
			stateRequest = STATE_NONE;
			stateServing = false;
			statePath.clear();
			stateResultReady = false;
		}
		if(audio) SDL_ClearAudioStream(audio);

		// The headless's order (main): the machine wired (built anew when it ran before, #130), the BIOS applied, the
		// disc mounted, tracing on.
		hasRun = true;
		build();
		if(eventWatch) eventWatch->reset();     // this power-on's alerts
		applyBios(utf8Of(pathFromUtf8(biosPath).filename()), biosBytes.data(), biosBytes.size());
		biosImage = biosBytes;
		// The window's paths are UTF-8: argv's (SDL_main), a dialog's, a drop's, the library's, the MCP's (#356).
		try { reader = loadDiscFromCue(pathFromUtf8(discPath), std::exchange(startFolder, {})); }
		catch(const DiscError& e) { error = startFailure = e.what(); return false; }
		if(const auto* info = reader->info())
		{
			title = info->title;
			product = info->productNumber;
		}
		cpuSlave->tracing = true;
		cpu->tracing = true;
		sciLog.attach(*cpu, *cpuSlave, [](const std::string& line) { std::clog << line << std::endl; });
		if(sciPort) sciPort->attach(*cpu, *cpuSlave);
		static_assert(CORE_CART_BY_SERIAL == machine::CART_BY_SERIAL, "core_thread.h's copy of CART_BY_SERIAL");
		if(discMounted) discMounted(product);
		// The callback chose the cartridge from the settings: the slot takes it before the first frame (#91).
		if(cartType != machine::cartOverride)
		{
			machine::cartOverride = cartType;
			machine::chooseCartridge(reader.get());
		}
		regionText = applyRegion(regionMode);
		// The backup memories' files (#91), over the memories the console powers on with.
		backupText.clear();
		backupPath.clear();
		cartBackupPath.clear();
		if(!backupFolder.empty())
		{
			std::string name = backupShared ? std::string("shared") : product;
			for(char& c : name) if(!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_' && c != '.') c = '_';
			if(name.empty()) name = "_";
			std::error_code made;
			fs::create_directories(pathFromUtf8(backupFolder), made);
			backupPath = utf8Of(pathFromUtf8(backupFolder) / (name + ".internal.bkr"));
			cartBackupPath = utf8Of(pathFromUtf8(backupFolder) / (name + ".cart.bkr"));
		}
		if(!backupPath.empty())
		{
			bool loaded = false;
			std::string why;
			if(!readBackupImage(pathFromUtf8(backupPath), bus.backupRam.data(), bus.backupRam.size(), loaded, why)) { error = why; return false; }
			backupText = loaded ? "internal: loaded" : "internal: new";
		}
		if(!cartBackupPath.empty() && cart && cart->bupram)
		{
			bool loaded = false;
			std::string why;
			if(!readBackupImage(pathFromUtf8(cartBackupPath), cart->buf.data(), cart->buf.size(), loaded, why)) { error = why; return false; }
			backupText += std::string(backupText.empty() ? "" : ", ") + (loaded ? "cartridge: loaded" : "cartridge: new");
		}
		bus.backupDirty = false;
		if(cart) cart->clearDirty();
		backupDirtySince = -1;
		// --load-state (#91): the run starts from the state, before the thread's first frame.
		startStateBytes.clear();
		startStatePath.clear();
		if(!loadFirstPath.empty())
		{
			std::string message;
			if(!loadStateFile(loadFirstPath, message)) { error = message; return false; }
			startStatePath = loadFirstPath;
			loadFirstPath.clear();   // one run's: the window's next game starts from its power-on
		}
		if(!startRecording(error)) return false;

		maxFrames = frameCap;
		unpaced = noPacing || audio == nullptr;
		quit = false;
		done = false;
		thread = std::thread(&CoreThread::run, this);
		return true;
	}

	// --replay and --record (#261), with the machine as the first frame finds it (headless.cpp's order).
	bool CoreThread::startRecording(std::string& error)
	{
		const std::string record = recordNextPath, replayPath = replayNextPath;
		recordNextPath.clear();
		replayNextPath.clear();
		replaying = false;
		replayStep = 0;
		if(record.empty() && replayPath.empty()) return true;
		// The headless hashes the state file it loads: the machine's bytes, not the window's slot file around them.
		std::vector<uint8_t> state;
		if(!startStatePath.empty() && !readStateSlotState(startStatePath, state, error)) return false;
		if(!replayPath.empty())
		{
			try
			{
				replay = InputReplay();
				replay.load(replayPath);
			}
			catch(const std::exception& e) { error = std::string("--replay ") + e.what(); return false; }
			const std::string refused = recordingRefusal(replay.header(),
				currentRecordingHeader(framesEmulated, startStatePath, state, ""));
			if(!refused.empty()) { error = "--replay " + replayPath + ": " + refused; return false; }
			replaying = true;
			std::clog << "chevoz: replaying " << replayPath << std::endl;
		}
		if(!record.empty())
		{
			std::string beside;
			if(!startStatePath.empty())
			{
				beside = record + ".state";
				std::ofstream out(pathFromUtf8(beside), std::ios::binary | std::ios::trunc);
				out.write(reinterpret_cast<const char*>(state.data()), static_cast<std::streamsize>(state.size()));
				if(!out) { error = "--record: can't write " + beside; return false; }
			}
			if(!recorder.open(record, currentRecordingHeader(framesEmulated, beside, state, ""), error))
			{
				error = "--record: " + error;
				return false;
			}
			std::clog << "chevoz: recording the input to " << record << std::endl;
		}
		return true;
	}

	bool CoreThread::applyInput()
	{
		const int frame = static_cast<int>(framesEmulated);
		if(replaying && replay.endFrame() >= 0 && frame >= replay.endFrame())
		{
			replaying = false;
			std::clog << "chevoz: the replay ended at frame " << frame << ": the input is the player's again" << std::endl;
		}
		recorder.before(bus);
		if(replaying)
		{
			const std::vector<InputStep>& steps = replay.steps();
			while(replayStep < steps.size() && steps[replayStep].frame <= frame)
				applyInputStep(bus, steps[replayStep++]);
		}
		else
		{
			std::lock_guard<std::mutex> guard(lock);
			for(int port = 0; port < 2; port++) toController(pads[port], bus.ports[port]);
		}
		recorder.after(frame, bus);
		if(!replaying) return true;
		const std::string differs = replay.check(frame, bus);
		if(differs.empty()) return true;
		std::lock_guard<std::mutex> guard(lock);
		failureText = "replay: " + differs;
		return false;
	}

	void CoreThread::endRecording()
	{
		recorder.end(framesEmulated);
		replaying = false;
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

	void CoreThread::requestVideo()
	{
		videoRequest = true;
		wake.notify_all();
	}

	bool CoreThread::takeVideo(VideoView& out)
	{
		std::lock_guard<std::mutex> guard(lock);
		if(videoOrder == videoTaken) return false;
		out = video;
		videoTaken = videoOrder;
		return true;
	}

	// The viewers' read (#262), on the core's thread with no frame being composed: debug/video.h's calls save the
	// machine, redraw and decode on it, and load it back, so the run goes on as if nobody had looked (debug_video's
	// and debug_mcp's controls). A failure is the read's, not the run's.
	void CoreThread::serveVideoRequest()
	{
		VideoView view;
		view.frame = framesEmulated;
		try
		{
			view.list = debug::vdp1List(&view.dots);
			view.vdp2 = debug::vdp2State();
			view.vdp1Vram = debug::vramMap("vdp1-vram");
			view.vdp2Vram = debug::vramMap("vdp2-vram");
			view.cram = debug::vramMap("cram");
		}
		catch(const std::exception& e)
		{
			view = VideoView{};
			view.frame = framesEmulated;
			view.error = e.what();
		}
		{
			std::lock_guard<std::mutex> guard(lock);
			video = std::move(view);
			videoOrder++;
		}
		videoRequest = false;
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
		if(newest.order <= out.order) return false;
		out = newest;
		return true;
	}

	void CoreThread::saveState(const std::string& path, int slot)
	{
		{
			std::lock_guard<std::mutex> guard(lock);
			statePath = path;
			stateSlot = slot;
			stateRequest = STATE_SAVE;
		}
		wake.notify_all();
	}

	void CoreThread::loadState(const std::string& path)
	{
		{
			std::lock_guard<std::mutex> guard(lock);
			statePath = path;
			stateRequest = STATE_LOAD;
		}
		wake.notify_all();
	}

	bool CoreThread::takeStateResult(bool& ok, std::string& message)
	{
		std::lock_guard<std::mutex> guard(lock);
		if(!stateResultReady) return false;
		stateResultReady = false;
		ok = stateOk;
		message = stateMessage;
		return true;
	}

	// The machine's state into a slot's file, with the frame on the screen as its thumbnail. On the core thread.
	static bool saveStateFile(const std::string& path, int slot, const Frame& shown, std::string& message)
	{
		StateSlot info;
		info.slot = slot;
		info.savedAt = static_cast<int64_t>(std::time(nullptr));
		info.frame = framesEmulated;
		if(!shown.rgba.empty()) makeThumbnail(shown.rgba, shown.width, shown.height, info.thumbRgba, info.thumbWidth, info.thumbHeight);
		if(!writeStateSlot(path, info, saveState(), message)) return false;
		message = "saved at frame " + std::to_string(framesEmulated);
		return true;
	}

	// A slot's state into the machine. On the core thread, or in start() before it runs.
	bool CoreThread::loadStateFile(const std::string& path, std::string& message)
	{
		std::vector<uint8_t> bytes;
		if(!readStateSlotState(path, bytes, message)) return false;
		try { machine::loadState(bytes); }
		catch(const StateError& e) { message = e.what(); return false; }
		// Who wrote what is there now, nobody saw (#321, #263's sound RAM).
		if(machine::bus.writeRecord) machine::bus.writeRecord->restart();
		frames = framesEmulated;
		message = "loaded at frame " + std::to_string(framesEmulated);
		return true;
	}

	void CoreThread::serveStateRequest(const Frame& shown)
	{
		int request = STATE_NONE;
		std::string path;
		int slot = 0;
		{
			std::lock_guard<std::mutex> guard(lock);
			request = stateRequest.load();
			path = statePath;
			slot = stateSlot;
			stateServing = true;
			stateRequest = STATE_NONE;
		}
		std::string message;
		bool ok = false;
		// A failure of the host (no memory, a file system error) is the request's result, not the end of the run.
		try
		{
			if(held) message = "the machine is held inside a frame: resume or step first";
			else if(request == STATE_SAVE) ok = saveStateFile(path, slot, shown, message);
			else if(request == STATE_LOAD)
			{
				// A recording is one line of time: it ends where the state takes the run elsewhere, and a replay with it.
				if(recorder.recording() || replaying)
				{
					std::clog << "chevoz: a state is loaded: the recording or replay ends at frame " << framesEmulated << std::endl;
					endRecording();
				}
				ok = loadStateFile(path, message);
				if(ok)
				{
					// The audio queued ahead is the abandoned run's; the picture is the state's own frame, composed now
					// as the frame loop composes it (composing doesn't touch the machine, #88's control).
					if(audio) SDL_ClearAudioStream(audio);
					Frame made;
					std::string error;
					publishShown(made, error);
				}
			}
		}
		catch(const std::exception& e) { ok = false; message = e.what(); }
		{
			std::lock_guard<std::mutex> guard(lock);
			stateOk = ok;
			stateMessage = message;
			stateResultReady = true;
		}
		stateServing = false;
	}

	// The composed frame handed to the interface as the newest.
	void CoreThread::publishFrame(const Vdp2& frame, int64_t number, bool displayOff, Frame& made)
	{
		made.picture.reset();
		made.rgba = frame.fb;
		made.width = frame.width;
		made.height = frame.height;
		made.number = number;
		made.displayOff = displayOff;
		made.hash = fnv1a(made.rgba.data(), made.rgba.size());
		std::lock_guard<std::mutex> guard(lock);
		made.order = ++published;
		std::swap(newest, made);
	}

	std::string CoreThread::backupStatus() const
	{
		std::lock_guard<std::mutex> guard(lock);
		return backupText;
	}

	// The memories a game wrote, to their files. On the core thread (or after it ended).
	void CoreThread::writeBackups()
	{
		std::string text;
		if(!backupPath.empty() && bus.backupDirty)
		{
			if(writeBackupImage(pathFromUtf8(backupPath), bus.backupRam.data(), bus.backupRam.size())) bus.backupDirty = false;
			else std::cerr << "chevoz: can't write the backup memory to " << backupPath << std::endl;
		}
		if(!cartBackupPath.empty() && cart && cart->bupram && cart->dirty)
		{
			if(writeBackupImage(pathFromUtf8(cartBackupPath), cart->bufferRaw(), cart->buf.size())) cart->clearDirty();
			else std::cerr << "chevoz: can't write the cartridge's backup memory to " << cartBackupPath << std::endl;
		}
		backupDirtySince = -1;
	}

	std::string CoreThread::failure() const
	{
		std::lock_guard<std::mutex> guard(lock);
		return failureText;
	}

	bool CoreThread::finishFrame()
	{
		std::string error;
		const bool composed = finishFrames(error);
		std::lock_guard<std::mutex> guard(lock);
		if(composed)
		{
			// A frame the GPU drew gets its pixels here, where a state's thumbnail or the game's card may want them:
			// the machine's VDP2 has the processor's composition of it now (FrameComposer::sync).
			if(newest.picture && newest.rgba.empty() && vdp2 && newest.number == framesEmulated)
			{
				newest.rgba = vdp2->fb;
				newest.hash = fnv1a(newest.rgba.data(), newest.rgba.size());
			}
			return true;
		}
		failureText = "VDP1 compose: " + error;
		return false;
	}

	bool CoreThread::frameBefore()
	{
		// The input before the frame: the SMPC reads the ports at the INTBACK the frame's code asks for. And the
		// PC's bytes on the SH-2s' RxD (--sci-port, #348).
		if(sciPort) sciPort->beginFrame(*cpu, *cpuSlave);
		if(applyInput()) return true;
		frameFailed = true;
		return false;
	}

	bool CoreThread::frameAfter()
	{
		if(sciPort) sciPort->endFrame(*cpu, *cpuSlave);   // TxD's bytes to the PC (#348)
			drainAudio(bus.scspEngine, sound);
			if(audio && !unpaced)
			{
				loop.interleaved.resize(sound.left.size() * CORE_AUDIO_CHANNELS);
				for(size_t i = 0; i < sound.left.size(); i++)
				{
					loop.interleaved[i * 2] = sound.left[i];
					loop.interleaved[i * 2 + 1] = sound.right[i];
				}
				const int queued = SDL_GetAudioStreamQueued(audio);
				// The first sound after a start, a pause or a load finds the queue empty by design: neither a gap nor a lead.
				if(loop.soundPut && (loop.lowQueued < 0 || queued < loop.lowQueued)) loop.lowQueued = queued;
				if(loop.soundPut && queued == 0) audioDry++;
				loop.soundPut = true;
				// A run a debugger asked for goes as fast as the machine does: past the lead its sound isn't kept, so
				// none of it plays seconds later.
				if(!serving || queued <= audioLeadFrames.load() * CORE_AUDIO_FRAME_BYTES)
					SDL_PutAudioStreamData(audio, loop.interleaved.data(), (int)(loop.interleaved.size() * sizeof(float)));
			}

		// Each frame on the composing thread (#162), in order: `made` is that thread's until finishFrames().
		const vdp2_worker::FrameDone composed = [this, &made = loop.made](const Vdp2& frame, int64_t number, bool displayOff)
		{
			publishFrame(frame, number, displayOff, made);
			if(maxFrames > 0)
			{
				std::lock_guard<std::mutex> guard(lock);
				hashes.push_back({newest.number, newest.hash, newest.width, newest.height});
			}
			// The count moves here, once the frame can be taken, not when the core handed it to this thread: whoever
			// sees frame N counted takes frame N or a later one, as with the composition in line.
			frames = number;
		};
			std::string error;
			bool shown = true;
			if(vdp1Mask.load())
			{
				// The VDP1's switches compose here: the redraw is put back before the run goes on.
				if(!finishFrame()) return false;
				shown = publishShown(loop.made, error);
				if(shown && maxFrames > 0)
				{
					std::lock_guard<std::mutex> guard(lock);
					hashes.push_back({newest.number, newest.hash, newest.width, newest.height});
				}
				if(shown) frames = framesEmulated;
			}
			else
				shown = composeFrameApart(composed, error);
			if(!shown)
			{
				std::lock_guard<std::mutex> guard(lock);
				failureText = "VDP1 compose: " + error;
				return false;
			}
			if(watcher)
			{
				if(watcher->readsChips() && !finishFrame()) return false;
				watcher->frameEnded(framesEmulated);
			}
			// The backup memories, once a game wrote them and BACKUP_WRITE_FRAMES passed (#91).
			if(bus.backupDirty || (cart && cart->dirty))
			{
				if(backupDirtySince < 0) backupDirtySince = framesEmulated;
				else if(framesEmulated - backupDirtySince >= BACKUP_WRITE_FRAMES) writeBackups();
			}
			// --save-state (#91): the state after frame N and its composition, where chevoz_headless saves it.
			if(framesEmulated == saveFrame)
			{
				if(!finishFrame()) return false;
				std::string message;
				Frame shown;
				{
					std::lock_guard<std::mutex> guard(lock);
					shown = newest;
				}
				if(!saveStateFile(saveFramePath, STATE_SLOT_QUICK, shown, message))
				{
					std::lock_guard<std::mutex> guard(lock);
					failureText = "--save-state: " + message;
					return false;
				}
			}

			loop.rateFrames++;
			const auto now = std::chrono::steady_clock::now();
			const double seconds = std::chrono::duration<double>(now - loop.rateStart).count();
			if(seconds >= 1.0)
			{
				fps = loop.rateFrames / seconds;
				leadLowMs = loop.lowQueued < 0 ? -1.0 : loop.lowQueued * CORE_MS_PER_SECOND / CORE_AUDIO_BYTES_PER_SECOND;
				loop.lowQueued = -1;
				if(rateLog)
					std::clog << "chevoz: rate frame " << framesEmulated << " fps " << fps.load() << " audio lead "
						<< leadLowMs.load() << " ms dry " << audioDry.load() << std::endl;
				loop.rateFrames = 0;
				loop.rateStart = now;
			}
			return true;
	}

	void CoreThread::run()
	{
		loop = Loop();
		loop.rateStart = std::chrono::steady_clock::now();
		leadLowMs = -1.0;
		audioDry = 0;

		while(!quit && (maxFrames <= 0 || framesEmulated < maxFrames))
		{
			if(detachPending.exchange(false)) endDebugger();
			if(askPending.load())
			{
				if(!finishFrame()) break;
				serveDebugger();
				if(frameFailed) break;
				continue;
			}
			// A save or a load goes between two frames, paused or not (#91).
			if(stateRequest.load() != STATE_NONE)
			{
				if(!finishFrame()) break;
				Frame shown;
				{
					std::lock_guard<std::mutex> guard(lock);
					shown = newest;
				}
				serveStateRequest(shown);
				loop.soundPut = false;   // a load drops the queued sound: the next frame's empty queue is no gap
				continue;
			}
			// The video viewers' read goes between two frames too (#262), once the frame in hand is composed: the read
			// redraws on the chips and puts them back, so no composition may be reading them meanwhile.
			if(videoRequest.load())
			{
				if(!finishFrame()) break;
				serveVideoRequest();
				continue;
			}
			// The layer switches (#92), between two frames: paused, the frame in hand is composed again with them.
			if(!held && applyLayers() && pausedFlag && steps.load() == 0 && framesEmulated > 0)
			{
				Frame again;
				std::string error;
				if(!finishFrame()) break;
				publishShown(again, error);
			}
			if(pausedFlag && steps.load() == 0)
			{
				loop.soundPut = false;   // the queue drains while paused: nothing is late when it goes on
				std::unique_lock<std::mutex> guard(lock);
				wake.wait_for(guard, std::chrono::milliseconds(CORE_WAIT_MS), [this] { return quit || !pausedFlag || steps.load() > 0 || stateRequest.load() != STATE_NONE || videoRequest.load() || (!held && (layerMask.load() != layersApplied || vdp1Mask.load() != vdp1Applied)) || askPending.load() || detachPending.load(); });
				continue;
			}
			if(!unpaced && !pausedFlag && SDL_GetAudioStreamQueued(audio) > audioLeadFrames.load() * CORE_AUDIO_FRAME_BYTES)
			{
				SDL_Delay(CORE_WAIT_MS);
				continue;
			}
			if(steps.load() > 0) steps--;

			// A watched run (#8) has its debugger from the first frame, and again after a detach.
			if(eventWatch && !debugger)
			{
				if(!finishFrame()) break;
				try { attachDebugger(); }
				catch(const debug::DebugError& e)
				{
					std::lock_guard<std::mutex> guard(lock);
					failureText = e.what();
					break;
				}
			}
			// With a debugger attached the frame is the Session's, which makes the two halves here (Debugger) and
			// stops inside it at a breakpoint; a frame held goes on to its end.
			if(debugger)
			{
				try { debugger->session.advance(); }
				catch(const debug::DebugError& e)
				{
					std::lock_guard<std::mutex> guard(lock);
					failureText = e.what();
					break;
				}
				held = debugger->session.inFrame();
				if(frameFailed) break;
				continue;
			}
			if(!frameBefore()) break;
			runFrame();
			// The characters that finished by the frame's end (#144's flush).
			debug::SciLog::flush();
			if(!frameAfter()) break;
		}
		endDebugger();
		finishFrame();
		setFrameWatch(nullptr);
		{
			std::lock_guard<std::mutex> guard(lock);
			for(auto& ask : asks) ask.second.set_exception(std::make_exception_ptr(debug::DebugError("no game is running")));
			asks.clear();
			done = true;
		}
		endRecording();
		if(maxFrames > 0 && framesEmulated > 0) endStateText = traceFields();
		writeBackups();
	}
}
}
