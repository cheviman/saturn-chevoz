/**
 *    Name:         frame_io.h
 *    Description:  What sdk/tests/frame.mjs does around htmlsaturn's frame, for the native headless (#36): the
 *                  input steps of --input (bus fields set before a frame) and the chips' memories of --dump.
 *    Version:      0.3.0
 *    Created:      22-11-2026
 *    Modified:     21-12-2026 (0.3.0: the bus's fields read back and the steps to and from parsed JSON, for the
 *                  recordings of #261); 22-11-2026
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <string>
#include <utility>
#include <vector>

namespace saturn
{
	class SystemBus;
	struct Json;

	// A value of an input step, as JSON gives it: frame.mjs compares typeof against the bus field's, so a
	// field takes a number, a string or a boolean and nothing else.
	struct InputValue
	{
		enum Kind { NUMBER, STRING, BOOLEAN } kind = NUMBER;
		double number = 0;
		std::string text;
		bool flag = false;
	};

	// One step of the --input file: {"frame": F, "set": {field: value, ...}}, the fields in the file's order
	// (frame.mjs prints and applies them in that order).
	struct InputStep
	{
		int frame = 0;
		std::vector<std::pair<std::string, InputValue>> set;
	};

	// Reads and checks an --input file against a run of `frames` frames, with frame.mjs's rules and messages:
	// a non-empty list, each step's frame an integer in [0, frames), each set a non-empty object, each field
	// one the bus has, with a value of its type. Throws std::runtime_error with the message frame.mjs gives.
	std::vector<InputStep> readInputSteps(const std::string& path, int frames);
	// The same, from JSON already parsed; `path` names it in the messages. A recording's steps (replay.h, #261) are
	// read by it, so a recording feeds the bus through the fields --input has and nothing else.
	std::vector<InputStep> inputStepsFromJson(const std::string& path, const Json& root, int frames);

	// Every field --input can set, with the value the bus holds now, in the order the fields are known: port 1,
	// its six 6P connectors, port 2, its connectors. Setting them all back leaves the controllers as they were.
	std::vector<std::pair<std::string, InputValue>> readInputFields(const SystemBus& bus);
	bool sameInputValue(const InputValue& a, const InputValue& b);

	// A step as the --input file has it: {"frame": F, "set": {field: value, ...}}.
	Json inputStepJson(const InputStep& step);

	// Sets a step's fields on the bus, in order.
	void applyInputStep(SystemBus& bus, const InputStep& step);

	// frame.mjs's log line for a step applied at frame f: "input: frame 600, set peripheral1=pad pad1a=251".
	std::string describeInputStep(const InputStep& step, int frame);

	// Writes frame.mjs --dump's files into dir (created if missing): vdp1-vram, vdp2-vram, cram, vdp2-regs,
	// sound-ram and scsp-regs as .bin, the bus's bytes as they are, and scsp-slots.json, the SCSP engine's
	// slots as JSON.stringify(slots, null, 1) prints them; then, past frame.mjs's (#32), backup.bin, the internal
	// backup memory, and cart-backup.bin when a backup cart is in the slot. Returns frame.mjs's log line
	// ("dump <dir>: ...") with those two names at its end. Throws std::runtime_error when a file can't be written.
	std::string writeDump(SystemBus& bus, const std::string& dir);
}
