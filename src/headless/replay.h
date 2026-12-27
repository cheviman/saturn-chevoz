/**
 *    Name:         replay.h
 *    Description:  A run's input recorded and played back (#261): what --input can set, frame by frame, and what the
 *                  SMPC hands the program for it, every port with its peripheral IDs.
 *    Version:      0.3.0
 *    Created:      21-12-2026
 *    Modified:     26-12-2026 (0.3.0: the header says what else the run started with, the cartridge, the region and
 *                  the backup memories, #261),
 *                  26-12-2026 (0.2.0: the window records and replays too; recordingRefusal, one rule for both, #261),
 *                  21-12-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include "headless/frame_io.h"
#include "system_bus/system_bus.h"

#include <array>
#include <cstdint>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace saturn
{
	// A recording is one JSON value a line, written as the run goes, so a run that dies leaves every frame before
	// it: a crash comes as its own recording.
	//  1. The header: {"recording": "chevoz input", "format": 1, "emulator": {"stateVersion": 45, "sources": "..."},
	//     "bios": "<FNV-1a 32>", "disc": {"product", "version", "date", "title"}, "start": {"frame": F[, "state":
	//     "<file>", "stateHash": "<FNV-1a 32>"]}, "machine": {"cart": "<--cart's name>", "region": "<the SMPC's area
	//     code, 2 hex digits>", "backup": "<FNV-1a 32>", "cartBackup": "<FNV-1a 32>" or null}}. "machine" is what else
	//     the run started with: the cartridge in the slot, the region, and the bytes of the internal backup memory and
	//     of the cartridge's backup memory or flash at its first frame. A recording without it (made before it was
	//     written) is read as before and nothing of it is checked.
	//  2. A line for each frame whose input changed the bus: {"frame": F, "set": {...}, "smpc": {"port1": "F1 02 FF
	//     FF", "port2": "F0"}}. "set" is an --input step, the fields that changed before frame F ran, and replaying
	//     sets them through --input's own fields (frame_io.h), so there is one way in for the input, not two. "smpc"
	//     is what the INTBACK hands the program for each port from that frame on (ST-169-R1 figure 3.10: the port's
	//     status, then each peripheral's ID and data bytes), on the first line and wherever a port's bytes change: a
	//     replay checks the bytes it gives against them every frame, so the file says what the program was handed and
	//     the replay proves it hands the same.
	//  3. Last, {"end": N}: the frame the run stopped at. A recording without it is a run that didn't finish.
	//? chevoz has no release number yet: the emulator is named by its STATE_VERSION and by the FNV-1a 32 of the
	//? sources stamp beside the program (chevoz_headless.sources, cheviman/saturn-fullset#748), the files it was
	//? built from; null when there is none.
	// The window (--record, --replay; app/core_thread.cpp) records and replays the same file from its frame loop. A
	// recording it starts from a --load-state has beside it the state as chevoz_headless reads it ("<file>.state"):
	// the window's slot file carries a header and a thumbnail the headless doesn't read.
	// The headless puts in the slot the recording's cartridge and takes its region when --cart says nothing; the
	// backup memories' files are the player's to give (--backup, --cart-backup, --cart-flash), and the replay is
	// refused when their bytes aren't the recording's.
	struct RecordingHeader
	{
		uint32_t stateVersion = 0;
		std::string sources;          // 8 hex digits, or "" when the build has no stamp
		std::string bios;             // 8 hex digits
		std::string product, version, date, title;   // the disc's IP.BIN header (cd.h's HeaderGame)
		int64_t startFrame = 0;
		std::string startState;       // the --load-state file the run started from, as given; "" from power-on
		std::string startStateHash;   // its bytes' FNV-1a 32
		// The "machine" object; cart is "" in a recording without it.
		std::string cart;             // machine::CART_OPTIONS' name
		std::string region;           // the SMPC's area code, 2 hex digits
		std::string backup;           // the internal backup memory's FNV-1a 32
		std::string cartBackup;       // the cartridge's backup memory's or flash's, "" for neither
	};

	// The header for the machine as it is now (its BIOS, its disc), started at `startFrame`; `statePath` and its
	// `stateBytes` when it was loaded from a state. `sourcesStamp` is the stamp file's path ("" for none).
	RecordingHeader currentRecordingHeader(int64_t startFrame, const std::string& statePath,
		const std::vector<uint8_t>& stateBytes, const std::string& sourcesStamp);

	// Why a recording can't be replayed by a run whose header would be `now`: another disc, another start frame or
	// another start state, or, when the recording has "machine", another cartridge, region or backup memory at the
	// start. "" when it can.
	std::string recordingRefusal(const RecordingHeader& made, const RecordingHeader& now);

	// What the SMPC hands the program for a port, as a recording writes it: the bytes in hex, spaced ("F1 02 FF FF").
	std::string portReport(const SystemBus& bus, int port);

	class InputRecorder
	{
	public:
		// Writes the header. False with the reason when the file can't be written.
		bool open(const std::string& path, const RecordingHeader& header, std::string& error);
		bool recording() const { return file.is_open(); }
		// Around a frame's input: before() as the frame comes, after() once its input is on the bus, before it runs.
		void before(const SystemBus& bus);
		void after(int frame, const SystemBus& bus);
		// The last line: the frame the run stopped at.
		void end(int64_t frame);

	private:
		std::ofstream file;
		std::vector<std::pair<std::string, InputValue>> fields;
		std::array<std::string, SMPC_PORTS> ports;
		bool first = true;
	};

	class InputReplay
	{
	public:
		// Reads a recording. Throws std::runtime_error "<path>: line N: ..." when a line is not one a recording has.
		void load(const std::string& path);
		const RecordingHeader& header() const { return head; }
		// The recording's input as --input steps, in frame order.
		const std::vector<InputStep>& steps() const { return inputSteps; }
		// The frame the recording ended at; -1 when it has no end.
		int64_t endFrame() const { return end; }
		// Once frame `frame`'s steps are on the bus: "" when every port gives what the recording has, else what
		// differs. Frames come in order.
		std::string check(int frame, const SystemBus& bus);

	private:
		struct Smpc
		{
			int frame;
			std::array<std::string, SMPC_PORTS> ports;
		};
		RecordingHeader head;
		std::vector<InputStep> inputSteps;
		std::vector<Smpc> smpc;
		size_t smpcAt = 0;
		int64_t end = -1;
	};
}
