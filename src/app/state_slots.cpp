/**
 *    Name:         state_slots.cpp
 *    Description:  The save state's slot files (#91): the path of a slot, the file's layout, and its read, write
 *                  and delete.
 *    Version:      0.1.1
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.1.1: paths taken as UTF-8, #356), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "app/state_slots.h"
#include "machine/host_text.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace saturn
{
namespace app
{
	static std::string safeProduct(const std::string& product)
	{
		std::string out;
		out.reserve(product.size());
		for(char c : product)
		{
			if(c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' || c == ' ')
				out += '_';
			else
				out += c;
		}
		if(out.empty())
			out = "_";
		return out;
	}

	std::string stateSlotPath(const std::string& dataFolder, const std::string& product, int slot)
	{
		const std::string name = (slot == STATE_SLOT_QUICK) ? "quick.state" : ("slot" + std::to_string(slot) + ".state");
		// UTF-8 in and out, as every path of the window's (#356); the functions below take it back.
		return utf8Of(pathFromUtf8(dataFolder) / STATES_FOLDER / safeProduct(product) / name);
	}

	void makeThumbnail(const std::vector<uint8_t>& rgba, int width, int height,
		std::vector<uint8_t>& thumb, int& thumbWidth, int& thumbHeight)
	{
		thumb.clear();
		if(width <= 0 || height <= 0)
		{
			thumbWidth = 0;
			thumbHeight = 0;
			return;
		}

		if(width <= STATE_THUMB_WIDTH)
		{
			thumbWidth = width;
			thumbHeight = height;
			thumb = rgba;
			return;
		}

		thumbWidth = STATE_THUMB_WIDTH;
		thumbHeight = std::max(1, height * thumbWidth / width);
		thumb.resize(static_cast<size_t>(thumbWidth) * thumbHeight * 4);

		for(int y = 0; y < thumbHeight; y++)
		{
			const int sy = y * height / thumbHeight;
			for(int x = 0; x < thumbWidth; x++)
			{
				const int sx = x * width / thumbWidth;
				const uint8_t* src = &rgba[(static_cast<size_t>(sy) * width + sx) * 4];
				uint8_t* dst = &thumb[(static_cast<size_t>(y) * thumbWidth + x) * 4];
				dst[0] = src[0];
				dst[1] = src[1];
				dst[2] = src[2];
				dst[3] = src[3];
			}
		}
	}

	static bool readLeInt64(std::istream& in, int64_t& value)
	{
		uint8_t b[8];
		in.read(reinterpret_cast<char*>(b), 8);
		if(!in)
			return false;
		value = static_cast<int64_t>(b[0])
			| (static_cast<int64_t>(b[1]) << 8)
			| (static_cast<int64_t>(b[2]) << 16)
			| (static_cast<int64_t>(b[3]) << 24)
			| (static_cast<int64_t>(b[4]) << 32)
			| (static_cast<int64_t>(b[5]) << 40)
			| (static_cast<int64_t>(b[6]) << 48)
			| (static_cast<int64_t>(b[7]) << 56);
		return true;
	}

	static bool readLeInt32(std::istream& in, int32_t& value)
	{
		uint8_t b[4];
		in.read(reinterpret_cast<char*>(b), 4);
		if(!in)
			return false;
		value = static_cast<int32_t>(static_cast<uint32_t>(b[0])
			| (static_cast<uint32_t>(b[1]) << 8)
			| (static_cast<uint32_t>(b[2]) << 16)
			| (static_cast<uint32_t>(b[3]) << 24));
		return true;
	}

	static bool readLeUint64(std::istream& in, uint64_t& value)
	{
		uint8_t b[8];
		in.read(reinterpret_cast<char*>(b), 8);
		if(!in)
			return false;
		value = static_cast<uint64_t>(b[0])
			| (static_cast<uint64_t>(b[1]) << 8)
			| (static_cast<uint64_t>(b[2]) << 16)
			| (static_cast<uint64_t>(b[3]) << 24)
			| (static_cast<uint64_t>(b[4]) << 32)
			| (static_cast<uint64_t>(b[5]) << 40)
			| (static_cast<uint64_t>(b[6]) << 48)
			| (static_cast<uint64_t>(b[7]) << 56);
		return true;
	}

	static void writeLeInt64(std::ostream& out, int64_t value)
	{
		uint8_t b[8];
		b[0] = static_cast<uint8_t>(value & 0xFF);
		b[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
		b[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
		b[3] = static_cast<uint8_t>((value >> 24) & 0xFF);
		b[4] = static_cast<uint8_t>((value >> 32) & 0xFF);
		b[5] = static_cast<uint8_t>((value >> 40) & 0xFF);
		b[6] = static_cast<uint8_t>((value >> 48) & 0xFF);
		b[7] = static_cast<uint8_t>((value >> 56) & 0xFF);
		out.write(reinterpret_cast<const char*>(b), 8);
	}

	static void writeLeInt32(std::ostream& out, int32_t value)
	{
		uint8_t b[4];
		b[0] = static_cast<uint8_t>(value & 0xFF);
		b[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
		b[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
		b[3] = static_cast<uint8_t>((value >> 24) & 0xFF);
		out.write(reinterpret_cast<const char*>(b), 4);
	}

	static void writeLeUint64(std::ostream& out, uint64_t value)
	{
		uint8_t b[8];
		b[0] = static_cast<uint8_t>(value & 0xFF);
		b[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
		b[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
		b[3] = static_cast<uint8_t>((value >> 24) & 0xFF);
		b[4] = static_cast<uint8_t>((value >> 32) & 0xFF);
		b[5] = static_cast<uint8_t>((value >> 40) & 0xFF);
		b[6] = static_cast<uint8_t>((value >> 48) & 0xFF);
		b[7] = static_cast<uint8_t>((value >> 56) & 0xFF);
		out.write(reinterpret_cast<const char*>(b), 8);
	}

	static bool readSlotHeader(std::istream& in, int64_t& savedAt, int64_t& frame, int32_t& thumbWidth, int32_t& thumbHeight)
	{
		char magic[8];
		in.read(magic, 8);
		if(!in || std::memcmp(magic, STATE_FILE_MAGIC, 8) != 0)
			return false;

		if(!readLeInt64(in, savedAt) || !readLeInt64(in, frame) || !readLeInt32(in, thumbWidth) || !readLeInt32(in, thumbHeight))
			return false;

		return true;
	}

	static bool saneThumbSize(int32_t w, int32_t h)
	{
		if(w <= 0 || h <= 0 || w > 4096 || h > 4096)
			return false;
		const uint64_t pixels = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
		return pixels <= (1ull << 30);
	}

	bool writeStateSlot(const std::string& path, const StateSlot& info, const std::vector<uint8_t>& state,
		std::string& error)
	{
		const fs::path file = pathFromUtf8(path), tmpPath = pathFromUtf8(path + ".tmp");

		std::error_code ec;
		const fs::path parent = file.parent_path();
		if(!parent.empty())
			fs::create_directories(parent, ec);

		std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
		if(!out)
		{
			error = "can't open the slot's temporary file for writing";
			return false;
		}

		out.write(STATE_FILE_MAGIC, 8);
		writeLeInt64(out, info.savedAt);
		writeLeInt64(out, info.frame);
		writeLeInt32(out, info.thumbWidth);
		writeLeInt32(out, info.thumbHeight);

		const size_t thumbBytes = static_cast<size_t>(info.thumbWidth) * info.thumbHeight * 4;
		if(info.thumbRgba.size() != thumbBytes)
		{
			out.close();
			fs::remove(tmpPath, ec);
			error = "the thumbnail's bytes don't match its size";
			return false;
		}
		out.write(reinterpret_cast<const char*>(info.thumbRgba.data()), static_cast<std::streamsize>(thumbBytes));

		writeLeUint64(out, state.size());
		if(!state.empty())
			out.write(reinterpret_cast<const char*>(state.data()), static_cast<std::streamsize>(state.size()));

		out.close();
		if(out.fail())
		{
			fs::remove(tmpPath, ec);
			error = "writing the slot's file failed";
			return false;
		}

		fs::rename(tmpPath, file, ec);
		if(ec)
		{
			fs::remove(file, ec);
			fs::rename(tmpPath, file, ec);
		}
		if(ec)
		{
			fs::remove(tmpPath, ec);
			error = "renaming the slot's file failed";
			return false;
		}

		return true;
	}

	StateSlot readStateSlotInfo(const std::string& path, int slot)
	{
		StateSlot result;
		result.slot = slot;
		result.exists = false;

		std::ifstream in(pathFromUtf8(path), std::ios::binary);
		if(!in)
			return result;

		int64_t savedAt = 0;
		int64_t frame = 0;
		int32_t thumbWidth = 0;
		int32_t thumbHeight = 0;
		if(!readSlotHeader(in, savedAt, frame, thumbWidth, thumbHeight))
			return result;

		if(!saneThumbSize(thumbWidth, thumbHeight))
			return result;

		const size_t thumbBytes = static_cast<size_t>(thumbWidth) * thumbHeight * 4;
		std::vector<uint8_t> thumb;
		try
		{
			thumb.resize(thumbBytes);
		}
		catch(const std::bad_alloc&)
		{
			return result;
		}
		in.read(reinterpret_cast<char*>(thumb.data()), static_cast<std::streamsize>(thumbBytes));
		if(!in)
			return result;

		result.exists = true;
		result.savedAt = savedAt;
		result.frame = frame;
		result.thumbWidth = thumbWidth;
		result.thumbHeight = thumbHeight;
		result.thumbRgba = std::move(thumb);
		return result;
	}

	bool readStateSlotState(const std::string& path, std::vector<uint8_t>& state, std::string& error)
	{
		state.clear();

		std::ifstream in(pathFromUtf8(path), std::ios::binary);
		if(!in)
		{
			error = "can't open the slot's file";
			return false;
		}

		int64_t savedAt;
		int64_t frame;
		int32_t thumbWidth;
		int32_t thumbHeight;
		if(!readSlotHeader(in, savedAt, frame, thumbWidth, thumbHeight))
		{
			error = "the file isn't a slot";
			return false;
		}

		if(!saneThumbSize(thumbWidth, thumbHeight))
		{
			error = "the thumbnail's size is invalid";
			return false;
		}

		const size_t thumbBytes = static_cast<size_t>(thumbWidth) * thumbHeight * 4;
		in.seekg(static_cast<std::streamoff>(thumbBytes), std::ios::cur);
		if(!in)
		{
			error = "can't skip the thumbnail";
			return false;
		}

		uint64_t stateLength = 0;
		if(!readLeUint64(in, stateLength))
		{
			error = "can't read the state's length";
			return false;
		}

		if(stateLength > (1ull << 30))
		{
			error = "the state's length is invalid";
			return false;
		}

		try
		{
			state.resize(stateLength);
		}
		catch(const std::bad_alloc&)
		{
			state.clear();
			error = "can't allocate the state's bytes";
			return false;
		}

		if(stateLength > 0)
		{
			in.read(reinterpret_cast<char*>(state.data()), static_cast<std::streamsize>(stateLength));
			if(!in)
			{
				state.clear();
				error = "the state's bytes are missing";
				return false;
			}
		}

		return true;
	}

	bool deleteStateSlot(const std::string& path)
	{
		std::error_code ec;
		const fs::path file = pathFromUtf8(path);
		fs::remove(file, ec);
		return !fs::exists(file, ec);
	}
}
}
