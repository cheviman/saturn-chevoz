/**
 *    Name:         frame_io.cpp
 *    Description:  What sdk/tests/frame.mjs does around htmlsaturn's frame, for the native headless (#36): the
 *                  input steps of --input and the chips' memories of --dump, with both backup memories (#32) and
 *                  a RAM cartridge's DRAM (cheviman/saturn-fullset#388).
 *    Version:      0.3.2
 *    Created:      22-11-2026
 *    Modified:     27-12-2026 (0.3.2: arguments and paths as UTF-8, #356), 27-12-2026 (0.3.1: paths taken as UTF-8, #356), 21-12-2026 (0.3.0: each field read back, a step from parsed JSON and to it, for the recordings of
 *                  #261); 04-12-2026
 *    Author:       Sebastian Toyos
 */

#include "headless/frame_io.h"

#include "system_bus/system_bus.h"
#include "scsp/scsp.h"
#include "cart/cart.h"
#include "machine/json.h"
#include "machine/host_text.h"

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <filesystem>
#include <cmath>
#include <cstdint>
#include <limits>
#include <functional>

namespace saturn
{
	namespace
	{
		std::string jsonTypeName(const Json& j)
		{
			switch (j.type)
			{
			case Json::NUL: return "object";
			case Json::BOOL: return "boolean";
			case Json::NUMBER: return "number";
			case Json::STRING: return "string";
			case Json::ARRAY: return "object";
			case Json::OBJECT: return "object";
			}
			return "object";
		}

		std::string formatNumber(double n)
		{
			if (std::floor(n) == n)
			{
				std::ostringstream oss;
				oss << static_cast<long long>(n);
				return oss.str();
			}
			std::ostringstream oss;
			oss << n;
			return oss.str();
		}

	struct Field
	{
		std::string name;
		InputValue::Kind kind;
		double min, max;
		std::function<void(SystemBus&, const InputValue&)> set;
		std::function<bool(const std::string&)> accepts;   // STRING fields: the values it takes; empty = any
		// The value the bus holds, as set would put it there: what a recording (#261) compares before and after a
		// frame's input.
		std::function<InputValue(const SystemBus&)> get;
	};

	constexpr double BYTE_MAX = 255;         // a data byte, an axis or a key number
	constexpr double COUNTER_MAX = 65535;    // the Stunner's dot and line (uint16_t)
	constexpr int SLOT_PORT = -1;            // the slot is the port itself, not one of its multitap's connectors

	// The controller a slot names: port p's (connector SLOT_PORT) or its 6P multitap's connector c.
	Controller& slotController(SystemBus& bus, int p, int c)
	{
		return c == SLOT_PORT ? bus.ports[p] : bus.tapConnectors[p][c];
	}
	const Controller& slotController(const SystemBus& bus, int p, int c)
	{
		return c == SLOT_PORT ? bus.ports[p] : bus.tapConnectors[p][c];
	}

	InputValue numberValue(double n)
	{
		InputValue v;
		v.number = n;
		return v;
	}

	InputValue flagValue(bool flag)
	{
		InputValue v;
		v.kind = InputValue::BOOLEAN;
		v.flag = flag;
		return v;
	}

	// The fields of one slot, named prefix + slot + suffix: slot "1" or "2" for a port, "<port>_<connector>"
	// ("1_1" to "2_6") for a 6P multitap's connector.
	void addSlotFields(std::vector<Field>& fields, const std::string& s, int p, int c)
	{
		const auto byte = [&](const std::string& name, uint8_t Controller::*member)
		{
			fields.push_back({ name, InputValue::NUMBER, 0, BYTE_MAX,
				[p, c, member](SystemBus& bus, const InputValue& v) { slotController(bus, p, c).*member = static_cast<uint8_t>(v.number); }, {},
				[p, c, member](const SystemBus& bus) { return numberValue(slotController(bus, p, c).*member); } });
		};
		const auto movement = [&](const std::string& name, int32_t Controller::*member)
		{
			fields.push_back({ name, InputValue::NUMBER, static_cast<double>(std::numeric_limits<int32_t>::min()),
				static_cast<double>(std::numeric_limits<int32_t>::max()),
				[p, c, member](SystemBus& bus, const InputValue& v) { slotController(bus, p, c).*member = static_cast<int32_t>(v.number); }, {},
				[p, c, member](const SystemBus& bus) { return numberValue(slotController(bus, p, c).*member); } });
		};
		const auto counter = [&](const std::string& name, uint16_t Controller::*member)
		{
			fields.push_back({ name, InputValue::NUMBER, 0, COUNTER_MAX,
				[p, c, member](SystemBus& bus, const InputValue& v) { slotController(bus, p, c).*member = static_cast<uint16_t>(v.number); }, {},
				[p, c, member](const SystemBus& bus) { return numberValue(slotController(bus, p, c).*member); } });
		};
		const auto flag = [&](const std::string& name, bool Controller::*member)
		{
			fields.push_back({ name, InputValue::BOOLEAN, 0, 0,
				[p, c, member](SystemBus& bus, const InputValue& v) { slotController(bus, p, c).*member = v.flag; }, {},
				[p, c, member](const SystemBus& bus) { return flagValue(slotController(bus, p, c).*member); } });
		};

		// A connector accepts neither a multitap nor the Stunner (the Stunner bulletin warns against
		// plugging the Stunner into a 6Player adapter).
		const bool connector = c != SLOT_PORT;
		fields.push_back({ "peripheral" + s, InputValue::STRING, 0, 0,
			[p, c](SystemBus& bus, const InputValue& v)
			{
				ControllerKind kind;
				if (controllerKindFromName(v.text, kind)) slotController(bus, p, c).kind = kind;
			},
			[connector](const std::string& name)
			{
				ControllerKind kind;
				if (!controllerKindFromName(name, kind)) return false;
				return !connector || (kind != CONTROLLER_6P && kind != CONTROLLER_GUN);
			},
			[p, c](const SystemBus& bus)
			{
				InputValue v;
				v.kind = InputValue::STRING;
				v.text = controllerKindName(slotController(bus, p, c).kind);
				return v;
			} });
		byte("pad" + s + "a", &Controller::a);
		byte("pad" + s + "b", &Controller::b);
		byte("an" + s + "x", &Controller::ax);
		byte("an" + s + "y", &Controller::ay);
		byte("an" + s + "z", &Controller::az);
		byte("an" + s + "r", &Controller::ar);
		byte("an" + s + "l", &Controller::al);
		byte("an" + s + "x2", &Controller::bx);
		byte("an" + s + "y2", &Controller::by);
		byte("an" + s + "z2", &Controller::bz);
		byte("wheel" + s, &Controller::wheel);
		byte("mouse" + s + "btn", &Controller::mouseButtons);
		movement("mouse" + s + "dx", &Controller::mouseDx);
		movement("mouse" + s + "dy", &Controller::mouseDy);
		byte("key" + s, &Controller::key);
		flag("key" + s + "make", &Controller::keyMake);
		flag("key" + s + "break", &Controller::keyBreak);
		flag("key" + s + "caps", &Controller::capsLock);
		flag("key" + s + "num", &Controller::numLock);
		flag("key" + s + "scroll", &Controller::scrollLock);
		if (connector) return;
		counter("gun" + s + "x", &Controller::gunX);
		counter("gun" + s + "y", &Controller::gunY);
		flag("gun" + s + "trigger", &Controller::gunTrigger);
		flag("gun" + s + "start", &Controller::gunStart);
		flag("gun" + s + "light", &Controller::gunLight);
	}

	const std::vector<Field>& getFields()
	{
		// htmlsaturn's frame.mjs accepts any bus field whose typeof matches. Port 1's names are the fields its
		// bus.js reads for the peripherals; port 2's and the 6P connectors' are the native's own (#18), which
		// bus.js doesn't have. A number must be an integer that fits the field: //? the JS stores any number and
		// its SMPC masks it when it reads; no input file sets one outside the field, so the native refuses it
		// rather than guess the mask. A controller's name must be one the slot takes.
		static const std::vector<Field> fields = []
		{
			std::vector<Field> all;
			for (int p = 0; p < SMPC_PORTS; p++)
			{
				const std::string port = std::to_string(p + 1);
				addSlotFields(all, port, p, SLOT_PORT);
				for (int c = 0; c < SMPC_6P_CONNECTORS; c++)
					addSlotFields(all, port + "_" + std::to_string(c + 1), p, c);
			}
			return all;
		}();
		return fields;
	}
	}

	std::vector<InputStep> readInputSteps(const std::string& path, int frames)
	{
		std::ifstream file(pathFromUtf8(path), std::ios::binary);
		if (!file)
			throw std::runtime_error(path + ": can't read");

		std::stringstream buffer;
		buffer << file.rdbuf();
		std::string text = buffer.str();

		return inputStepsFromJson(path, parseJson(path, text), frames);
	}

	std::vector<InputStep> inputStepsFromJson(const std::string& path, const Json& root, int frames)
	{
		if (root.type != Json::ARRAY || root.items.empty())
			throw std::runtime_error(path + ": must be a non-empty list");

		std::vector<InputStep> steps;
		const auto& fields = getFields();

		for (size_t i = 0; i < root.items.size(); i++)
		{
			const Json& stepJson = root.items[i];
			if (stepJson.type != Json::OBJECT)
				throw std::runtime_error(path + ": step " + std::to_string(i) + " 'frame' must be an integer between 0 and " + std::to_string(frames - 1));

			InputStep step;

			// Find "frame"
			bool hasFrame = false;
			for (const auto& [key, val] : stepJson.members)
			{
				if (key == "frame")
				{
					hasFrame = true;
					if (val.type != Json::NUMBER || std::floor(val.n) != val.n || val.n < 0 || val.n >= frames)
						throw std::runtime_error(path + ": step " + std::to_string(i) + " 'frame' must be an integer between 0 and " + std::to_string(frames - 1));
					step.frame = static_cast<int>(val.n);
					break;
				}
			}
			if (!hasFrame)
				throw std::runtime_error(path + ": step " + std::to_string(i) + " 'frame' must be an integer between 0 and " + std::to_string(frames - 1));

			// Find "set"
			bool hasSet = false;
			for (const auto& [key, val] : stepJson.members)
			{
				if (key == "set")
				{
					hasSet = true;
					if (val.type != Json::OBJECT || val.members.empty())
						throw std::runtime_error(path + ": step " + std::to_string(i) + " 'set' must be a non-empty object");

					for (const auto& [fieldKey, fieldVal] : val.members)
					{
						const Field* field = nullptr;
						for (const auto& f : fields)
						{
							if (f.name == fieldKey)
							{
								field = &f;
								break;
							}
						}
						if (!field)
							throw std::runtime_error(path + ": step " + std::to_string(i) + " sets " + fieldKey + ": not a bus field");

						std::string want;
						switch (field->kind)
						{
						case InputValue::NUMBER: want = "number"; break;
						case InputValue::STRING: want = "string"; break;
						case InputValue::BOOLEAN: want = "boolean"; break;
						}
						std::string got = jsonTypeName(fieldVal);
						if (want != got)
							throw std::runtime_error(path + ": step " + std::to_string(i) + " sets " + fieldKey + ": expected " + want + ", got " + got);

						InputValue iv;
						switch (field->kind)
						{
						case InputValue::NUMBER:
						{
							if (std::floor(fieldVal.n) != fieldVal.n || fieldVal.n < field->min || fieldVal.n > field->max)
								throw std::runtime_error(path + ": step " + std::to_string(i) + " sets " + fieldKey + ": " + formatNumber(fieldVal.n) + " does not fit the field");
							iv.kind = InputValue::NUMBER;
							iv.number = fieldVal.n;
							break;
						}
						case InputValue::STRING:
							if (field->accepts && !field->accepts(fieldVal.s))
								throw std::runtime_error(path + ": step " + std::to_string(i) + " sets " + fieldKey + ": " + fieldVal.s + " is not a controller it takes");
							iv.kind = InputValue::STRING;
							iv.text = fieldVal.s;
							break;
						case InputValue::BOOLEAN:
							iv.kind = InputValue::BOOLEAN;
							iv.flag = fieldVal.b;
							break;
						}
						step.set.emplace_back(fieldKey, iv);
					}
					break;
				}
			}
			if (!hasSet)
				throw std::runtime_error(path + ": step " + std::to_string(i) + " 'set' must be a non-empty object");

			steps.push_back(std::move(step));
		}

		return steps;
	}

	void applyInputStep(SystemBus& bus, const InputStep& step)
	{
		const auto& fields = getFields();
		for (const auto& [key, value] : step.set)
		{
			for (const auto& f : fields)
			{
				if (f.name == key)
				{
					f.set(bus, value);
					break;
				}
			}
		}
	}

	std::vector<std::pair<std::string, InputValue>> readInputFields(const SystemBus& bus)
	{
		std::vector<std::pair<std::string, InputValue>> values;
		for (const auto& f : getFields())
			values.emplace_back(f.name, f.get(bus));
		return values;
	}

	bool sameInputValue(const InputValue& a, const InputValue& b)
	{
		if (a.kind != b.kind) return false;
		switch (a.kind)
		{
		case InputValue::NUMBER: return a.number == b.number;
		case InputValue::STRING: return a.text == b.text;
		case InputValue::BOOLEAN: return a.flag == b.flag;
		}
		return false;
	}

	Json inputStepJson(const InputStep& step)
	{
		std::vector<std::pair<std::string, Json>> set;
		for (const auto& [key, value] : step.set)
		{
			switch (value.kind)
			{
			case InputValue::NUMBER: set.emplace_back(key, jsonNumber(value.number)); break;
			case InputValue::STRING: set.emplace_back(key, jsonString(value.text)); break;
			case InputValue::BOOLEAN: set.emplace_back(key, jsonBool(value.flag)); break;
			}
		}
		return jsonObject({ { "frame", jsonNumber(step.frame) }, { "set", jsonObject(std::move(set)) } });
	}

	std::string describeInputStep(const InputStep& step, int frame)
	{
		std::string result = "input: frame " + std::to_string(frame) + ", set ";
		for (size_t i = 0; i < step.set.size(); i++)
		{
			if (i > 0) result += " ";
			const auto& [key, value] = step.set[i];
			result += key + "=";
			switch (value.kind)
			{
			case InputValue::NUMBER:
				result += std::to_string(static_cast<long long>(value.number));
				break;
			case InputValue::STRING:
				result += value.text;
				break;
			case InputValue::BOOLEAN:
				result += value.flag ? "true" : "false";
				break;
			}
		}
		return result;
	}

	std::string writeDump(SystemBus& bus, const std::string& dir)
	{
		const std::filesystem::path folder = pathFromUtf8(dir);
		std::filesystem::create_directories(folder);

		auto writeBin = [&](const std::string& name, const void* data, size_t size)
		{
			const std::filesystem::path at = folder / name;
			std::ofstream file(at, std::ios::binary);
			if (!file)
				throw std::runtime_error("can't write " + utf8Of(at));
			file.write(static_cast<const char*>(data), size);
		};

		writeBin("vdp1-vram.bin", bus.vdp1Vram.data(), bus.vdp1Vram.size());
		writeBin("vdp2-vram.bin", bus.vdp2Vram.data(), bus.vdp2Vram.size());
		writeBin("cram.bin", bus.cram.data(), bus.cram.size());
		writeBin("vdp2-regs.bin", bus.vdp2Regs.data(), bus.vdp2Regs.size());
		writeBin("sound-ram.bin", bus.soundRam.data(), bus.soundRam.size());
		writeBin("scsp-regs.bin", bus.scspRam.data(), bus.scspRam.size());

		std::string result = "dump " + dir + ": vdp1-vram.bin vdp2-vram.bin cram.bin vdp2-regs.bin sound-ram.bin scsp-regs.bin";

		if (bus.scspEngine != nullptr)
		{
			std::ostringstream oss;
			oss << "[";
			for (int i = 0; i < 32; i++)
			{
				if (i > 0) oss << ",";
				oss << "\n {\n";
				const ScspSlot& slot = bus.scspEngine->slots[i];
				oss << "  \"num\": " << slot.num << ",\n";
				oss << "  \"key\": " << slot.key << ",\n";
				oss << "  \"pcm8b\": " << slot.pcm8b << ",\n";
				oss << "  \"lpctl\": " << slot.lpctl << ",\n";
				oss << "  \"sa\": " << slot.sa << ",\n";
				oss << "  \"lsa\": " << slot.lsa << ",\n";
				oss << "  \"lea\": " << slot.lea << ",\n";
				oss << "  \"fsft\": " << slot.fsft << ",\n";
				oss << "  \"finc\": " << slot.finc << ",\n";
				oss << "  \"fcnt\": " << slot.fcnt << ",\n";
				oss << "  \"ecurp\": " << slot.ecurp << ",\n";
				oss << "  \"att\": " << slot.att << "\n";
				oss << " }";
			}
			oss << "\n]";   // JSON.stringify(slots, null, 1) closes the list on its own line

			const std::filesystem::path at = folder / "scsp-slots.json";
			std::ofstream file(at, std::ios::binary);
			if (!file)
				throw std::runtime_error("can't write " + utf8Of(at));
			file << oss.str();

			result += " scsp-slots.json";
		}

		// The two backup memories (#32), which frame.mjs's dump doesn't have: htmlsaturn stays as it is
		// (22-11-2026), so they go after its files and the line is frame.mjs's up to them. Each is the
		// image --backup and --cart-backup read and write: the bus's 64 KB, and the backup cart's whole
		// buffer (its bytes at odd addresses and the even ones between them).
		writeBin("backup.bin", bus.backupRam.data(), bus.backupRam.size());
		result += " backup.bin";
		if (bus.cart != nullptr && bus.cart->bupram != nullptr)
		{
			writeBin("cart-backup.bin", bus.cart->bufferRaw(), bus.cart->buf.size());
			result += " cart-backup.bin";
		}
		// A RAM cart's DRAM (cheviman/saturn-fullset#388), for sdk/tests/perf_meter.py to walk the cartridge's heap in: the buffer as
		// cart.cpp keeps it, big-endian, the 1 MB cart's 0x024xxxxx half first and its 0x026xxxxx half after it,
		// which is the order of Janus's 1 MB area (DRAM cheviman/saturn-fullset#0's last mirror, then DRAM cheviman/saturn-link#1).
		if (bus.cart != nullptr && bus.cart->dram != nullptr)
		{
			writeBin("cart-dram.bin", bus.cart->bufferRaw(), bus.cart->buf.size());
			result += " cart-dram.bin";
		}

		return result;
	}
}