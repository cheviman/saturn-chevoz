/**
 *    Name:         json.cpp
 *    Description:  The JSON reader and writer of machine/json.h (#36, #7).
 *    Version:      0.1.0
 *    Created:      04-12-2026
 *    Modified:     04-12-2026
 *    Author:       Sebastian Toyos
 */
#include "machine/json.h"

#include "machine/host_text.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace saturn
{
	namespace
	{
		// UTF-16's surrogates (RFC 2781, section 2.1).
		constexpr unsigned int SURROGATE_HIGH = 0xD800;
		constexpr unsigned int SURROGATE_LOW = 0xDC00;
		constexpr unsigned int SURROGATE_END = 0xDFFF;
		constexpr unsigned int SUPPLEMENTARY_BASE = 0x10000;
		// The largest integer a double holds exactly (2^53).
		constexpr double EXACT_INTEGERS = 9007199254740992.0;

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
							// A high surrogate takes the low one that follows it: JSON writes a character past U+FFFF as the
							// pair of its UTF-16 units (RFC 8259, section 7). Either one alone is refused.
							if (codePoint >= SURROGATE_HIGH && codePoint <= SURROGATE_END)
							{
								if (codePoint >= SURROGATE_LOW || text_.compare(pos_, 2, "\\u") != 0 || pos_ + 6 > text_.size())
									throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
								const std::string lowHex = text_.substr(pos_ + 2, 4);
								if (lowHex.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
									throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
								const unsigned int low = static_cast<unsigned int>(std::stoul(lowHex, nullptr, 16));
								if (low < SURROGATE_LOW || low > SURROGATE_END)
									throw std::runtime_error(path_ + ": not valid JSON at byte " + std::to_string(pos_));
								pos_ += 6;
								codePoint = SUPPLEMENTARY_BASE + ((codePoint - SURROGATE_HIGH) << 10) + (low - SURROGATE_LOW);
							}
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

		void writeText(std::string& out, const std::string& s)
		{
			// JSON is UTF-8 (RFC 8259, 8.1), whatever the text came from (#356: a system's message, a cue's bytes).
			out += '"';
			for (const char c : utf8Clean(s))
			{
				if (c == '"' || c == '\\') { out += '\\'; out += c; }
				else if (c == '\n') out += "\\n";
				else if (c == '\r') out += "\\r";
				else if (c == '\t') out += "\\t";
				else if (static_cast<unsigned char>(c) < 0x20)
				{
					char esc[8];
					std::snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned int>(c));
					out += esc;
				}
				else out += c;
			}
			out += '"';
		}

		void writeValue(std::string& out, const Json& v)
		{
			switch (v.type)
			{
			case Json::NUL: out += "null"; break;
			case Json::BOOL: out += v.b ? "true" : "false"; break;
			case Json::NUMBER:
			{
				char text[32];
				if (!std::isfinite(v.n)) std::snprintf(text, sizeof(text), "null");
				else if (std::floor(v.n) == v.n && std::fabs(v.n) <= EXACT_INTEGERS) std::snprintf(text, sizeof(text), "%.0f", v.n);
				else std::snprintf(text, sizeof(text), "%.17g", v.n);
				out += text;
				break;
			}
			case Json::STRING: writeText(out, v.s); break;
			case Json::ARRAY:
				out += '[';
				for (size_t i = 0; i < v.items.size(); i++)
				{
					if (i) out += ',';
					writeValue(out, v.items[i]);
				}
				out += ']';
				break;
			case Json::OBJECT:
				out += '{';
				for (size_t i = 0; i < v.members.size(); i++)
				{
					if (i) out += ',';
					writeText(out, v.members[i].first);
					out += ':';
					writeValue(out, v.members[i].second);
				}
				out += '}';
				break;
			}
		}
	}

	Json parseJson(const std::string& name, const std::string& text)
	{
		JsonParser parser(name, text);
		return parser.parse();
	}

	std::string writeJson(const Json& value)
	{
		std::string out;
		writeValue(out, value);
		return out;
	}

	Json jsonBool(bool b) { Json j; j.type = Json::BOOL; j.b = b; return j; }
	Json jsonNumber(double n) { Json j; j.type = Json::NUMBER; j.n = n; return j; }
	Json jsonString(const std::string& s) { Json j; j.type = Json::STRING; j.s = s; return j; }
	Json jsonArray(std::vector<Json> items) { Json j; j.type = Json::ARRAY; j.items = std::move(items); return j; }
	Json jsonObject(std::vector<std::pair<std::string, Json>> members) { Json j; j.type = Json::OBJECT; j.members = std::move(members); return j; }

	const Json* jsonMember(const Json& value, const std::string& key)
	{
		if (value.type != Json::OBJECT) return nullptr;
		for (const auto& member : value.members)
			if (member.first == key) return &member.second;
		return nullptr;
	}
}
