/**
 *    Name:         program.cpp
 *    Description:  The debugging core's load of a program just built (#165), without a BIOS: an ELF written here is read
 *                  as its loadable segments by their physical addresses, the disc folder made of it holds that image as
 *                  its first file and an IP.BIN whose 1st read address is the program's, and what is neither a disc nor
 *                  an ELF is refused with the reason. The run of an SDK example's ELF against its disc needs the BIOS
 *                  and is measured apart. Control: one byte of the written program changed must be found.
 *    Version:      0.1.0
 *    Created:      09-12-2026
 *    Modified:     09-12-2026
 *    Author:       Sebastian Toyos
 */
#include "debug/debugger.h"
#include "debug/program.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
	using namespace saturn::debug;
	namespace fs = std::filesystem;

	constexpr uint32_t ENTRY = 0x06004000;
	constexpr size_t BIOS_FILE_BYTES = 0x80000;
	constexpr size_t IP_BYTES = 0x1000;

	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::printf("%s %s\n", ok ? "ok" : "FAIL", what.c_str());
		if(!ok) failures++;
	}

	void write(const fs::path& file, const std::vector<uint8_t>& bytes)
	{
		std::ofstream out(file, std::ios::binary | std::ios::trunc);
		out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	}

	std::vector<uint8_t> read(const fs::path& file)
	{
		std::ifstream in(file, std::ios::binary);
		return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	}

	void put16(std::vector<uint8_t>& b, size_t at, uint32_t v) { b[at] = static_cast<uint8_t>(v >> 8); b[at + 1] = static_cast<uint8_t>(v); }
	void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) { put16(b, at, v >> 16); put16(b, at + 2, v); }

	// An ELF32 MSB SH executable (System V ABI) with a loadable segment of `code` at ENTRY, another of `data` 0x100
	// bytes further whose virtual address is elsewhere (as .data's is not on this machine, but the ABI allows), and a
	// segment of no file bytes (.bss).
	std::vector<uint8_t> elf(uint32_t entry, const std::vector<uint8_t>& code, const std::vector<uint8_t>& data)
	{
		constexpr size_t HEADER = 52, PHDR = 32, SEGMENTS = 3;
		const size_t codeAt = HEADER + PHDR * SEGMENTS, dataAt = codeAt + code.size();
		std::vector<uint8_t> b(dataAt + data.size(), 0);
		const uint8_t ident[] = { 0x7F, 'E', 'L', 'F', 1, 2, 1 };
		std::memcpy(b.data(), ident, sizeof ident);
		put16(b, 16, 2);            // ET_EXEC
		put16(b, 18, 42);           // EM_SH
		put32(b, 20, 1);
		put32(b, 24, entry);
		put32(b, 28, HEADER);       // e_phoff
		put16(b, 42, PHDR);
		put16(b, 44, SEGMENTS);
		const auto phdr = [&](size_t n, uint32_t offset, uint32_t vaddr, uint32_t paddr, uint32_t filesz, uint32_t memsz)
		{
			const size_t at = HEADER + PHDR * n;
			put32(b, at, 1);        // PT_LOAD
			put32(b, at + 4, offset);
			put32(b, at + 8, vaddr);
			put32(b, at + 12, paddr);
			put32(b, at + 16, filesz);
			put32(b, at + 20, memsz);
		};
		phdr(0, static_cast<uint32_t>(codeAt), ENTRY, ENTRY, static_cast<uint32_t>(code.size()), static_cast<uint32_t>(code.size()));
		phdr(1, static_cast<uint32_t>(dataAt), 0x00200000, ENTRY + 0x100, static_cast<uint32_t>(data.size()), static_cast<uint32_t>(data.size()));
		phdr(2, 0, ENTRY + 0x1000, ENTRY + 0x1000, 0, 0x400);
		std::memcpy(b.data() + codeAt, code.data(), code.size());
		std::memcpy(b.data() + dataAt, data.data(), data.size());
		return b;
	}

	std::vector<uint8_t> ipBin()
	{
		std::vector<uint8_t> ip(IP_BYTES, ' ');
		std::memcpy(ip.data(), "SEGA SEGASATURN ", 16);
		std::memcpy(ip.data() + 0x20, "T-TEST-448", 10);
		return ip;
	}

	// What a call throws; "" when it doesn't.
	template<class F> std::string refusal(F&& call)
	{
		try { call(); }
		catch(const DebugError& e) { return e.what(); }
		return "";
	}

	bool says(const std::string& reason, const char* part) { return reason.find(part) != std::string::npos; }
}

int main(int argc, char** argv)
{
	if(argc != 2) { std::fprintf(stderr, "usage: %s <work folder>\n", argv[0]); return 2; }
	const fs::path work = argv[1];
	fs::remove_all(work);
	fs::create_directories(work);

	const std::vector<uint8_t> code = { 0x00, 0x09, 0x00, 0x09, 0xAF, 0xFE, 0x00, 0x09 };
	const std::vector<uint8_t> data = { 0x11, 0x22, 0x33, 0x44 };
	std::vector<uint8_t> image(0x104, 0);
	std::memcpy(image.data(), code.data(), code.size());
	std::memcpy(image.data() + 0x100, data.data(), data.size());

	const fs::path program = work / "demo.elf";
	write(program, elf(ENTRY, code, data));
	check(isElf(program), "an ELF is told by its magic");
	const Program read448 = readElf(program);
	check(read448.address == ENTRY && read448.image == image, "its image is the segments by physical address, the gap 0");

	// The folder, from an IP.BIN beside the program.
	write(work / "IP.BIN", ipBin());
	fs::create_directory(work / "folder");
	writeProgramFolder(program, read448, {}, work / "folder");
	std::vector<uint8_t> wanted = ipBin();
	put32(wanted, 0xF0, ENTRY);
	check(read(work / "folder" / "A.BIN") == image, "A.BIN is the program");
	check(read(work / "folder" / "IP.BIN") == wanted, "the IP.BIN's 1st read address is the program's, the rest as it was");
	check(fs::exists(work / "folder" / "ABS.TXT") && fs::exists(work / "folder" / "BIB.TXT") && fs::exists(work / "folder" / "CPY.TXT"),
		"the volume's three files are there");

	// The SDK's <name>.cd beside the program: its files, with the 1st-read file replaced.
	const fs::path sdk = work / "sdk";
	fs::create_directories(sdk / "game.cd");
	write(sdk / "game.elf", elf(ENTRY, code, data));
	write(sdk / "game.cd" / "IP.BIN", ipBin());
	write(sdk / "game.cd" / "A.BIN", { 1, 2, 3 });
	write(sdk / "game.cd" / "DATA.DAT", { 4, 5, 6 });
	for(const char* name : { "ABS.TXT", "BIB.TXT", "CPY.TXT" }) write(sdk / "game.cd" / name, { 'x' });
	fs::create_directory(work / "folder-cd");
	writeProgramFolder(sdk / "game.elf", readElf(sdk / "game.elf"), {}, work / "folder-cd");
	check(read(work / "folder-cd" / "A.BIN") == image && read(work / "folder-cd" / "DATA.DAT") == std::vector<uint8_t>({ 4, 5, 6 })
		&& read(work / "folder-cd" / "ABS.TXT") == std::vector<uint8_t>({ 'x' }), "with its disc folder: the same files, the program as A.BIN");
	check(read(sdk / "game.cd" / "A.BIN") == std::vector<uint8_t>({ 1, 2, 3 }), "and the SDK's folder as it was");

	// The session takes it (the BIOS is not run: 512 KB of zeros), and says the disc's product.
	const fs::path bios = work / "zero-bios.bin";
	write(bios, std::vector<uint8_t>(BIOS_FILE_BYTES, 0));
	{
		Session session;
		LoadOptions options;
		options.bios = bios.u8string();
		options.disc = program.u8string();
		const std::string reason = refusal([&] { session.load(options); });
		check(reason.empty() && session.loaded() && session.disc().product == "T-TEST-448", "load takes the ELF as a disc: " + reason);

		options.disc = (work / "folder" / "A.BIN").u8string();
		fs::copy_file(work / "folder" / "A.BIN", work / "demo.raw");
		options.disc = (work / "demo.raw").u8string();
		options.hasAddress = true;
		options.address = ENTRY;
		check(refusal([&] { session.load(options); }).empty() && session.loaded(), "and a bare binary with its address");
	}

	// Refused, with the reason.
	{
		Session session;
		LoadOptions options;
		options.bios = bios.u8string();
		const auto refused = [&](const fs::path& file, const char* part, const std::string& what)
		{
			options.disc = file.u8string();
			const std::string reason = refusal([&] { session.load(options); });
			check(says(reason, part), what + ": " + reason);
		};
		write(work / "notes.txt", { 'h', 'i' });
		refused(work / "notes.txt", "neither", "a file that is neither a disc nor an ELF");
		write(work / "code.bin", code);
		refused(work / "code.bin", "SEGA SEGASATURN", "a bare binary without its address is not taken for a disc image");
		write(work / "off.elf", elf(ENTRY + 4, code, data));
		refused(work / "off.elf", "entry", "an ELF that doesn't start at its lowest address");
		std::vector<uint8_t> little = elf(ENTRY, code, data);
		little[5] = 1;      // ELFDATA2LSB
		write(work / "little.elf", little);
		refused(work / "little.elf", "big-endian", "a little-endian ELF");
		std::vector<uint8_t> cut = elf(ENTRY, code, data);
		cut.resize(cut.size() - 2);
		write(work / "cut.elf", cut);
		refused(work / "cut.elf", "past the file", "a cut ELF");
		fs::create_directory(work / "alone");
		write(work / "alone" / "demo.elf", elf(ENTRY, code, data));
		refused(work / "alone" / "demo.elf", "no IP.BIN", "a program with no IP.BIN beside it");
		options.address = 0x25C00000;
		options.hasAddress = true;
		refused(work / "code.bin", "not in work RAM", "an address that is not work RAM");
		refused(work / "demo.elf", "address", "an ELF with an address");
		check(!session.loaded(), "nothing is loaded after a refusal");
	}

	// Control: the same ELF with one byte of its second segment changed gives another image: the comparisons above can
	// fail.
	const std::vector<uint8_t> other = { 0x11, 0x22, 0x33, 0x45 };
	write(work / "other.elf", elf(ENTRY, code, other));
	check(readElf(work / "other.elf").image != image, "control: a changed byte in the ELF is found");

	std::printf("%s\n", failures ? "FAILED" : "PASS");
	return failures ? 1 : 0;
}
