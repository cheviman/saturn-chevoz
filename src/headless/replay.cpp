/**
 *    Name:         replay.cpp
 *    Description:  A run's input recorded and played back (#261): replay.h has the file's format.
 *    Version:      0.2.2
 *    Created:      21-12-2026
 *    Modified:     27-12-2026 (0.2.2: arguments and paths as UTF-8, #356), 27-12-2026 (0.2.1: paths taken as UTF-8, #356), 26-12-2026 (0.2.0: the header's "machine", #261), 21-12-2026
 *    Author:       Sebastian Toyos
 */

#include "headless/replay.h"

#include "system_bus/system_bus.h"
#include "machine/machine.h"
#include "cart/cart.h"
#include "machine/json.h"
#include "machine/host_text.h"

#include <cmath>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace saturn
{
	namespace
	{
		const char* const RECORDING = "chevoz input";
		constexpr int FORMAT = 1;

		std::string hex8(uint32_t v)
		{
			static const char* const DIGITS = "0123456789abcdef";
			std::string s(8, '0');
			for(int i = 7; i >= 0; i--, v >>= 4) s[i] = DIGITS[v & 0xF];
			return s;
		}

		std::string hashOf(const uint8_t* bytes, size_t size)
		{
			return hex8(machine::fnv1a(bytes, size));
		}

		std::string portName(int port)
		{
			return "port" + std::to_string(port + 1);
		}

		// A port's bytes as portReport writes them: two upper-case hex digits each, one space between.
		bool isReport(const std::string& s)
		{
			if(s.empty() || (s.size() + 1) % 3 != 0) return false;
			for(size_t i = 0; i < s.size(); i++)
			{
				const char c = s[i];
				if(i % 3 == 2) { if(c != ' ') return false; }
				else if(!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) return false;
			}
			return true;
		}

		const Json& member(const Json& value, const std::string& key, Json::Type type, const std::string& where)
		{
			const Json* m = jsonMember(value, key);
			if(m == nullptr || m->type != type)
				throw std::runtime_error(where + ": '" + key + "' missing or of another type");
			return *m;
		}

		std::string textOf(const Json& value, const std::string& key, const std::string& where)
		{
			const Json* m = jsonMember(value, key);
			if(m == nullptr || m->type == Json::NUL) return "";
			if(m->type != Json::STRING) throw std::runtime_error(where + ": '" + key + "' must be a string");
			return m->s;
		}

		int64_t integer(const Json& value, const std::string& key, const std::string& where)
		{
			const Json& m = member(value, key, Json::NUMBER, where);
			if(std::floor(m.n) != m.n || m.n < 0 || m.n > std::numeric_limits<int>::max())
				throw std::runtime_error(where + ": '" + key + "' must be a frame, an integer from 0");
			return static_cast<int64_t>(m.n);
		}
	}

	RecordingHeader currentRecordingHeader(int64_t startFrame, const std::string& statePath,
		const std::vector<uint8_t>& stateBytes, const std::string& sourcesStamp)
	{
		RecordingHeader h;
		h.stateVersion = machine::STATE_VERSION;
		if(!sourcesStamp.empty())
		{
			std::ifstream stamp(pathFromUtf8(sourcesStamp), std::ios::binary);
			if(stamp)
			{
				const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(stamp)), std::istreambuf_iterator<char>());
				h.sources = hex8(machine::fnv1a(bytes.data(), bytes.size()));
			}
		}
		h.bios = hex8(machine::biosHash());
		if(const CdReader::HeaderGame* info = machine::reader ? machine::reader->info() : nullptr)
		{
			h.product = info->productNumber;
			h.version = info->version;
			h.date = info->date;
			h.title = info->title;
		}
		h.startFrame = startFrame;
		if(!statePath.empty())
		{
			h.startState = statePath;
			h.startStateHash = hex8(machine::fnv1a(stateBytes.data(), stateBytes.size()));
		}
		const Cartridge* slot = machine::cart.get();
		for(const machine::CartOption& c : machine::CART_OPTIONS)
			if(c.type == (slot ? slot->type : Cartridge::NONE)) h.cart = c.name;
		h.region = hex8(machine::bus.areaCode).substr(6);
		h.backup = hashOf(machine::bus.backupRam.data(), machine::bus.backupRam.size());
		if(slot && slot->bupram) h.cartBackup = hashOf(slot->bufferRaw(), slot->buf.size());
		else if(slot && !slot->flash.empty())
		{
			const std::vector<uint8_t> flash = slot->flashImage();
			h.cartBackup = hashOf(flash.data(), flash.size());
		}
		return h;
	}

	std::string recordingRefusal(const RecordingHeader& made, const RecordingHeader& now)
	{
		if(made.product != now.product)
			return "it is of the disc " + made.product + ", the disc mounted is " + now.product;
		if(made.startFrame != now.startFrame)
			return "it starts at frame " + std::to_string(made.startFrame)
				+ (made.startState.empty() ? std::string(", from power-on") : ", from the state " + made.startState)
				+ "; this run starts at frame " + std::to_string(now.startFrame);
		if(made.startStateHash != now.startStateHash)
			return made.startState.empty() ? std::string("it starts from power-on, this run from a state")
				: "it starts from the state " + made.startState + " (" + made.startStateHash + "), this run from another";
		if(made.cart.empty()) return "";
		if(made.cart != now.cart)
			return "it was recorded with the cartridge " + made.cart + " in the slot, this run has " + now.cart + " (--cart)";
		if(made.region != now.region)
			return "it was recorded with the region code " + made.region + ", this run's is " + now.region;
		if(made.backup != now.backup)
			return "it starts with another internal backup memory than this run's (--backup)";
		if(made.cartBackup != now.cartBackup)
			return "it starts with another cartridge backup memory or flash than this run's (--cart-backup, --cart-flash)";
		return "";
	}

	std::string portReport(const SystemBus& bus, int port)
	{
		std::vector<uint8_t> bytes;
		bus._reportPort(port, bytes);
		static const char* const DIGITS = "0123456789ABCDEF";
		std::string s;
		for(uint8_t b : bytes)
		{
			if(!s.empty()) s += ' ';
			s += DIGITS[b >> 4];
			s += DIGITS[b & 0xF];
		}
		return s;
	}

	bool InputRecorder::open(const std::string& path, const RecordingHeader& h, std::string& error)
	{
		file.open(pathFromUtf8(path), std::ios::binary | std::ios::trunc);
		if(!file.is_open()) { error = "can't write " + path; return false; }
		std::vector<std::pair<std::string, Json>> start = { { "frame", jsonNumber(static_cast<double>(h.startFrame)) } };
		if(!h.startState.empty())
		{
			start.emplace_back("state", jsonString(h.startState));
			start.emplace_back("stateHash", jsonString(h.startStateHash));
		}
		std::vector<std::pair<std::string, Json>> head = {
			{ "recording", jsonString(RECORDING) },
			{ "format", jsonNumber(FORMAT) },
			{ "emulator", jsonObject({ { "stateVersion", jsonNumber(h.stateVersion) },
				{ "sources", h.sources.empty() ? Json{} : jsonString(h.sources) } }) },
			{ "bios", jsonString(h.bios) },
			{ "disc", jsonObject({ { "product", jsonString(h.product) }, { "version", jsonString(h.version) },
				{ "date", jsonString(h.date) }, { "title", jsonString(h.title) } }) },
			{ "start", jsonObject(std::move(start)) } };
		if(!h.cart.empty())   // a header made by hand, for no machine, has none
			head.emplace_back("machine", jsonObject({ { "cart", jsonString(h.cart) }, { "region", jsonString(h.region) },
				{ "backup", jsonString(h.backup) },
				{ "cartBackup", h.cartBackup.empty() ? Json{} : jsonString(h.cartBackup) } }));
		file << writeJson(jsonObject(std::move(head))) << '\n';
		file.flush();
		return true;
	}

	void InputRecorder::before(const SystemBus& bus)
	{
		if(!recording()) return;
		fields = readInputFields(bus);
	}

	void InputRecorder::after(int frame, const SystemBus& bus)
	{
		if(!recording()) return;
		InputStep step;
		step.frame = frame;
		const auto now = readInputFields(bus);
		for(size_t i = 0; i < now.size(); i++)
			if(!sameInputValue(fields[i].second, now[i].second)) step.set.push_back(now[i]);

		bool portsChanged = first;
		std::vector<std::pair<std::string, Json>> smpc;
		for(int p = 0; p < SMPC_PORTS; p++)
		{
			const std::string report = portReport(bus, p);
			if(report != ports[p]) portsChanged = true;
			ports[p] = report;
		}
		if(step.set.empty() && !portsChanged) return;

		std::vector<std::pair<std::string, Json>> line = { { "frame", jsonNumber(frame) } };
		if(!step.set.empty()) line.emplace_back("set", *jsonMember(inputStepJson(step), "set"));
		if(portsChanged)
		{
			for(int p = 0; p < SMPC_PORTS; p++) smpc.emplace_back(portName(p), jsonString(ports[p]));
			line.emplace_back("smpc", jsonObject(std::move(smpc)));
		}
		first = false;
		file << writeJson(jsonObject(std::move(line))) << '\n';
		file.flush();
	}

	void InputRecorder::end(int64_t frame)
	{
		if(!recording()) return;
		file << writeJson(jsonObject({ { "end", jsonNumber(static_cast<double>(frame)) } })) << '\n';
		file.close();
	}

	void InputReplay::load(const std::string& path)
	{
		std::ifstream file(pathFromUtf8(path), std::ios::binary);
		if(!file) throw std::runtime_error(path + ": can't read");
		std::string lineText;
		int number = 0;
		bool header = false;
		int64_t last = -1;
		while(std::getline(file, lineText))
		{
			number++;
			if(!lineText.empty() && lineText.back() == '\r') lineText.pop_back();
			if(lineText.empty()) continue;
			const std::string where = path + ": line " + std::to_string(number);
			const Json line = parseJson(where, lineText);
			if(line.type != Json::OBJECT) throw std::runtime_error(where + ": not an object");
			if(!header)
			{
				if(textOf(line, "recording", where) != RECORDING)
					throw std::runtime_error(where + ": not a chevoz input recording");
				const Json& format = member(line, "format", Json::NUMBER, where);
				if(format.n != FORMAT)
					throw std::runtime_error(where + ": format " + std::to_string(static_cast<long long>(format.n)) + ", this build reads " + std::to_string(FORMAT));
				const Json& emulator = member(line, "emulator", Json::OBJECT, where);
				head.stateVersion = static_cast<uint32_t>(integer(emulator, "stateVersion", where));
				head.sources = textOf(emulator, "sources", where);
				head.bios = textOf(line, "bios", where);
				const Json& disc = member(line, "disc", Json::OBJECT, where);
				head.product = textOf(disc, "product", where);
				head.version = textOf(disc, "version", where);
				head.date = textOf(disc, "date", where);
				head.title = textOf(disc, "title", where);
				const Json& start = member(line, "start", Json::OBJECT, where);
				head.startFrame = integer(start, "frame", where);
				head.startState = textOf(start, "state", where);
				head.startStateHash = textOf(start, "stateHash", where);
				head.cart = head.region = head.backup = head.cartBackup = "";
				if(jsonMember(line, "machine") != nullptr)
				{
					const Json& was = member(line, "machine", Json::OBJECT, where);
					head.cart = textOf(was, "cart", where);
					head.region = textOf(was, "region", where);
					head.backup = textOf(was, "backup", where);
					head.cartBackup = textOf(was, "cartBackup", where);
				}
				header = true;
				continue;
			}
			if(end >= 0) throw std::runtime_error(where + ": a line after the end");
			if(jsonMember(line, "end") != nullptr)
			{
				end = integer(line, "end", where);
				continue;
			}
			const int64_t frame = integer(line, "frame", where);
			if(frame < head.startFrame || frame <= last)
				throw std::runtime_error(where + ": frame " + std::to_string(frame) + " is not after the line before it nor from the start");
			if(smpc.empty() && jsonMember(line, "smpc") == nullptr)
				throw std::runtime_error(where + ": the first frame's line has no 'smpc'");
			last = frame;
			if(const Json* set = jsonMember(line, "set"))
			{
				// --input's own reading: the same fields, types and limits (frame_io.cpp).
				const Json step = jsonObject({ { "frame", jsonNumber(static_cast<double>(frame)) }, { "set", *set } });
				for(InputStep& s : inputStepsFromJson(where, jsonArray({ step }), std::numeric_limits<int>::max()))
					inputSteps.push_back(std::move(s));
			}
			if(const Json* ports = jsonMember(line, "smpc"))
			{
				if(ports->type != Json::OBJECT) throw std::runtime_error(where + ": 'smpc' must be an object");
				Smpc s{ static_cast<int>(frame), {} };
				for(int p = 0; p < SMPC_PORTS; p++)
				{
					s.ports[p] = textOf(*ports, portName(p), where);
					if(!isReport(s.ports[p]))
						throw std::runtime_error(where + ": 'smpc' " + portName(p) + " must be the port's bytes in hex (\"F1 02 FF FF\")");
				}
				smpc.push_back(std::move(s));
			}
		}
		if(!header) throw std::runtime_error(path + ": empty, no header");
		if(smpc.empty()) throw std::runtime_error(path + ": no frame");
	}

	std::string InputReplay::check(int frame, const SystemBus& bus)
	{
		while(smpcAt + 1 < smpc.size() && smpc[smpcAt + 1].frame <= frame) smpcAt++;
		if(smpc.empty() || smpc[smpcAt].frame > frame) return "";
		for(int p = 0; p < SMPC_PORTS; p++)
		{
			const std::string now = portReport(bus, p);
			if(now != smpc[smpcAt].ports[p])
				return "frame " + std::to_string(frame) + " " + portName(p) + ": the SMPC hands " + now
					+ ", the recording has " + smpc[smpcAt].ports[p] + " (from frame " + std::to_string(smpc[smpcAt].frame) + ")";
		}
		return "";
	}
}
