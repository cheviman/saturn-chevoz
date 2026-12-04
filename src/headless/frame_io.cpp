/**
 *    Name:         frame_io.cpp
 *    Description:  What sdk/tests/frame.mjs does around htmlsaturn's frame, for the native headless (#154): the
 *                  input steps of --input and the chips' memories of --dump, with both backup memories (#150) and
 *                  a RAM cartridge's DRAM (#388).
 *    Version:      0.2.3
 *    Created:      22-11-2026
 *    Modified:     03-12-2026
 *    Author:       Sebastian Toyos
 */

#include "headless/frame_io.h"

#include "system_bus/system_bus.h"
#include "scsp/scsp.h"
#include "cart/cart.h"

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
		struct Json
		{
			enum Type { NUL, BOOL, NUMBER, STRING, ARRAY, OBJECT } type = NUL;
			bool b = false;
			double n = 0;
			std::string s;
			std::vector<Json> items;
			std::vector<std::pair<std::string, Json>> members;
		};

		class JsonParser
		{
		public:
			JsonParser(const std::string& path, const std::string& text) : path_(path), text_(text) {}

			Json parse()
			{
				skipWhitespace();
				Json value = parseValue();
				skipWhitespace();
				if (pos_ != text_.size())
					throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
				return value;
			}

		private:
			const std::string& path_;
			const std::string& text_;
			size_t pos_ = 0;

			void skipWhitespace()
			{
				while (pos_ < text_.size())
				{
					char c = text_[pos_];
					if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
						pos_++;
					else
						break;
				}
			}

			void expect(char c)
			{
				if (pos_ >= text_.size() || text_[pos_] != c)
					throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
				pos_++;
			}

			Json parseValue()
			{
				if (pos_ >= text_.size())
					throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));

				char c = text_[pos_];
				if (c == 'n') return parseNull();
				if (c == 't') return parseTrue();
				if (c == 'f') return parseFalse();
				if (c == '"') return parseString();
				if (c == '[') return parseArray();
				if (c == '{') return parseObject();
				if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();

				throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
			}

			Json parseNull()
			{
				if (text_.compare(pos_, 4, "null") == 0)
				{
					pos_ += 4;
					Json j;
					j.type = Json::NUL;
					return j;
				}
				throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
			}

			Json parseTrue()
			{
				if (text_.compare(pos_, 4, "true") == 0)
				{
					pos_ += 4;
					Json j;
					j.type = Json::BOOL;
					j.b = true;
					return j;
				}
				throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
			}

			Json parseFalse()
			{
				if (text_.compare(pos_, 5, "false") == 0)
				{
					pos_ += 5;
					Json j;
					j.type = Json::BOOL;
					j.b = false;
					return j;
				}
				throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
			}

			Json parseString()
			{
				expect('"');
				std::string result;
				while (pos_ < text_.size())
				{
					char c = text_[pos_];
					if (c == '"')
					{
						pos_++;
						Json j;
						j.type = Json::STRING;
						j.s = result;
						return j;
					}
					if (c == '\\')
					{
						pos_++;
						if (pos_ >= text_.size())
							throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
						char esc = text_[pos_];
						pos_++;
						switch (esc)
						{
						case '"': result += '"'; break;
						case '\\': result += '\\'; break;
						case '/': result += '/'; break;
						case 'b': result += '\b'; break;
						case 'f': result += '\f'; break;
						case 'n': result += '\n'; break;
						case 'r': result += '\r'; break;
						case 't': result += '\t'; break;
						case 'u':
						{
							if (pos_ + 4 > text_.size())
								throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
							std::string hex = text_.substr(pos_, 4);
							pos_ += 4;
							for (char h : hex)
								if (!((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F')))
									throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
							unsigned int codePoint = std::stoul(hex, nullptr, 16);
							if (codePoint >= 0xD800 && codePoint <= 0xDFFF)
								throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
							encodeUtf8(result, codePoint);
							break;
						}
						default:
							throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
						}
					}
					else
					{
						result += c;
						pos_++;
					}
				}
				throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
			}

			void encodeUtf8(std::string& out, unsigned int cp)
			{
				if (cp < 0x80)
					out += static_cast<char>(cp);
				else if (cp < 0x800)
				{
					out += static_cast<char>(0xC0 | (cp >> 6));
					out += static_cast<char>(0x80 | (cp & 0x3F));
				}
				else if (cp < 0x10000)
				{
					out += static_cast<char>(0xE0 | (cp >> 12));
					out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
					out += static_cast<char>(0x80 | (cp & 0x3F));
				}
				else
				{
					out += static_cast<char>(0xF0 | (cp >> 18));
					out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
					out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
					out += static_cast<char>(0x80 | (cp & 0x3F));
				}
			}

			Json parseNumber()
			{
				size_t start = pos_;
				if (pos_ < text_.size() && text_[pos_] == '-') pos_++;
				while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') pos_++;
				if (pos_ < text_.size() && text_[pos_] == '.')
				{
					pos_++;
					while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') pos_++;
				}
				if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E'))
				{
					pos_++;
					if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) pos_++;
					while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') pos_++;
				}
				std::string numStr = text_.substr(start, pos_ - start);
				char* end;
				double val = std::strtod(numStr.c_str(), &end);
				if (end == numStr.c_str())
					throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(start));
				Json j;
				j.type = Json::NUMBER;
				j.n = val;
				return j;
			}

			Json parseArray()
			{
				expect('[');
				Json j;
				j.type = Json::ARRAY;
				skipWhitespace();
				if (pos_ < text_.size() && text_[pos_] == ']')
				{
					pos_++;
					return j;
				}
				while (true)
				{
					skipWhitespace();
					j.items.push_back(parseValue());
					skipWhitespace();
					if (pos_ >= text_.size())
						throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
					if (text_[pos_] == ',')
					{
						pos_++;
						continue;
					}
					if (text_[pos_] == ']')
					{
						pos_++;
						break;
					}
					throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
				}
				return j;
			}

			Json parseObject()
			{
				expect('{');
				Json j;
				j.type = Json::OBJECT;
				skipWhitespace();
				if (pos_ < text_.size() && text_[pos_] == '}')
				{
					pos_++;
					return j;
				}
				while (true)
				{
					skipWhitespace();
					Json key = parseString();
					skipWhitespace();
					expect(':');
					skipWhitespace();
					Json val = parseValue();
					j.members.emplace_back(key.s, val);
					skipWhitespace();
					if (pos_ >= text_.size())
						throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
					if (text_[pos_] == ',')
					{
						pos_++;
						continue;
					}
					if (text_[pos_] == '}')
					{
						pos_++;
						break;
					}
					throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
				}
				return j;
			}
		};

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
	};

	constexpr double BYTE_MAX = 255;         // a data byte, an axis or a key number
	constexpr double COUNTER_MAX = 65535;    // the Stunner's dot and line (uint16_t)
	constexpr int SLOT_PORT = -1;            // the slot is the port itself, not one of its multitap's connectors

	// The controller a slot names: port p's (connector SLOT_PORT) or its 6P multitap's connector c.
	Controller& slotController(SystemBus& bus, int p, int c)
	{
		return c == SLOT_PORT ? bus.ports[p] : bus.tapConnectors[p][c];
	}

	// The fields of one slot, named prefix + slot + suffix: slot "1" or "2" for a port, "<port>_<connector>"
	// ("1_1" to "2_6") for a 6P multitap's connector.
	void addSlotFields(std::vector<Field>& fields, const std::string& s, int p, int c)
	{
		const auto byte = [&](const std::string& name, uint8_t Controller::*member)
		{
			fields.push_back({ name, InputValue::NUMBER, 0, BYTE_MAX,
				[p, c, member](SystemBus& bus, const InputValue& v) { slotController(bus, p, c).*member = static_cast<uint8_t>(v.number); }, {} });
		};
		const auto movement = [&](const std::string& name, int32_t Controller::*member)
		{
			fields.push_back({ name, InputValue::NUMBER, static_cast<double>(std::numeric_limits<int32_t>::min()),
				static_cast<double>(std::numeric_limits<int32_t>::max()),
				[p, c, member](SystemBus& bus, const InputValue& v) { slotController(bus, p, c).*member = static_cast<int32_t>(v.number); }, {} });
		};
		const auto counter = [&](const std::string& name, uint16_t Controller::*member)
		{
			fields.push_back({ name, InputValue::NUMBER, 0, COUNTER_MAX,
				[p, c, member](SystemBus& bus, const InputValue& v) { slotController(bus, p, c).*member = static_cast<uint16_t>(v.number); }, {} });
		};
		const auto flag = [&](const std::string& name, bool Controller::*member)
		{
			fields.push_back({ name, InputValue::BOOLEAN, 0, 0,
				[p, c, member](SystemBus& bus, const InputValue& v) { slotController(bus, p, c).*member = v.flag; }, {} });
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
		// bus.js reads for the peripherals; port 2's and the 6P connectors' are the native's own (#74), which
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
		std::ifstream file(path, std::ios::binary);
		if (!file)
			throw std::runtime_error(path + ": can't read");

		std::stringstream buffer;
		buffer << file.rdbuf();
		std::string text = buffer.str();

		JsonParser parser(path, text);
		Json root = parser.parse();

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
		std::filesystem::create_directories(dir);

		auto writeBin = [&](const std::string& name, const void* data, size_t size)
		{
			std::string path = (std::filesystem::path(dir) / name).string();
			std::ofstream file(path, std::ios::binary);
			if (!file)
				throw std::runtime_error("can't write " + path);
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

			std::string path = (std::filesystem::path(dir) / "scsp-slots.json").string();
			std::ofstream file(path, std::ios::binary);
			if (!file)
				throw std::runtime_error("can't write " + path);
			file << oss.str();

			result += " scsp-slots.json";
		}

		// The two backup memories (#150), which frame.mjs's dump doesn't have: htmlsaturn stays as it is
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
		// A RAM cart's DRAM (#388), for sdk/tests/perf_meter.py to walk the cartridge's heap in: the buffer as
		// cart.cpp keeps it, big-endian, the 1 MB cart's 0x024xxxxx half first and its 0x026xxxxx half after it,
		// which is the order of Janus's 1 MB area (DRAM #0's last mirror, then DRAM #1).
		if (bus.cart != nullptr && bus.cart->dram != nullptr)
		{
			writeBin("cart-dram.bin", bus.cart->bufferRaw(), bus.cart->buf.size());
			result += " cart-dram.bin";
		}

		return result;
	}
}