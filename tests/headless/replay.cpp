/**
 *    Name:         replay.cpp
 *    Description:  chevoz_headless --record and --replay (#261): the recording's lines, the replay's checks against
 *                  them, and the SMPC bytes from ST-169-R1's tables, not from what the emulator does.
 *    Version:      0.1.0
 *    Created:      21-12-2026
 *    Modified:     21-12-2026
 *    Author:       Sebastian Toyos
 */

#include "headless/replay.h"
#include "headless/frame_io.h"
#include "system_bus/system_bus.h"

#include <cstdio>
#include <exception>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace
{
	using namespace saturn;

	int failures = 0;

	void expect(bool ok, const std::string& name, const std::string& detail)
	{
		if (ok)
		{
			std::printf("ok   %s\n", name.c_str());
		}
		else
		{
			std::printf("FAIL %s: %s\n", name.c_str(), detail.c_str());
			++failures;
		}
	}

	InputValue numberValue(int v)
	{
		InputValue iv;
		iv.kind = InputValue::NUMBER;
		iv.number = v;
		return iv;
	}

	InputValue textValue(const std::string& v)
	{
		InputValue iv;
		iv.kind = InputValue::STRING;
		iv.text = v;
		return iv;
	}

	InputStep step(int frame, std::vector<std::pair<std::string, InputValue>> set)
	{
		InputStep s;
		s.frame = frame;
		s.set = std::move(set);
		return s;
	}

	std::vector<std::string> lines(const std::string& path)
	{
		std::vector<std::string> result;
		std::ifstream file(path);
		std::string line;
		while (std::getline(file, line))
		{
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			result.push_back(line);
		}
		return result;
	}

	void writeFile(const std::string& path, const std::string& content)
	{
		std::ofstream out(path, std::ios::binary);
		out.write(content.data(), static_cast<std::streamsize>(content.size()));
	}
}

int main(int argc, char* argv[])
{
	if (argc < 2)
	{
		std::printf("usage: test_headless_replay <build folder>\n");
		return 2;
	}

	const std::string build = argv[1];
	const std::string path = build + "/replay-test.jsonl";
	const std::string editedPath = build + "/replay-test-edited.jsonl";

	// Case 1: "port reports from ST-169-R1"
	{
		const auto bus = std::make_unique<saturn::SystemBus>();

		// Fresh bus: port 1 has a SATURN pad, port 2 has nothing.
		// ST-169-R1 table 3.5: status F1 = one peripheral connected directly.
		// ST-169-R1 table 3.10: SATURN pad ID 02H, data bytes FF FF (all bits set = all released).
		// Port 2: status F0 = nothing connected.
		std::string p1 = portReport(*bus, 0);
		std::string p2 = portReport(*bus, 1);
		expect(p1 == "F1 02 FF FF", "port reports from ST-169-R1: initial port1",
			"got \"" + p1 + "\", expected \"F1 02 FF FF\"");
		expect(p2 == "F0", "port reports from ST-169-R1: initial port2",
			"got \"" + p2 + "\", expected \"F0\"");

		// Apply pad1a = 0xEF (239): bit 4 = Up, pressed = 0.
		{
			InputStep s = step(0, {{"pad1a", numberValue(0xEF)}});
			applyInputStep(*bus, s);
		}
		p1 = portReport(*bus, 0);
		expect(p1 == "F1 02 EF FF", "port reports from ST-169-R1: after pad1a=0xEF",
			"got \"" + p1 + "\", expected \"F1 02 EF FF\"");

		// Apply pad1b = 0x7F (127): bit 7 = R, pressed = 0.
		{
			InputStep s = step(0, {{"pad1b", numberValue(0x7F)}});
			applyInputStep(*bus, s);
		}
		p1 = portReport(*bus, 0);
		expect(p1 == "F1 02 EF 7F", "port reports from ST-169-R1: after pad1b=0x7F",
			"got \"" + p1 + "\", expected \"F1 02 EF 7F\"");

		// Connect a pad on port 2.
		{
			InputStep s = step(0, {{"peripheral2", textValue("pad")}});
			applyInputStep(*bus, s);
		}
		p2 = portReport(*bus, 1);
		expect(p2 == "F1 02 FF FF", "port reports from ST-169-R1: after peripheral2=pad",
			"got \"" + p2 + "\", expected \"F1 02 FF FF\"");
	}

	// Case 2: "a recording"
	{
		RecordingHeader h;
		h.stateVersion = 45;
		h.bios = "12fed9eb";
		h.product = "TEST";
		h.version = "V1.000";
		h.date = "01/01/1994";
		h.title = "REPLAY";
		h.startFrame = 0;
		// sources, startState, startStateHash left ""

		InputRecorder r;
		std::string error;
		bool opened = r.open(path, h, error);
		expect(opened, "a recording: open", opened ? "" : error);

		const auto bus = std::make_unique<saturn::SystemBus>();
		for (int f = 0; f < 10; ++f)
		{
			r.before(*bus);
			if (f == 3)
			{
				InputStep s = step(3, {{"pad1a", numberValue(239)}});
				applyInputStep(*bus, s);
			}
			if (f == 6)
			{
				InputStep s = step(6, {{"pad1a", numberValue(255)}, {"peripheral2", textValue("pad")}});
				applyInputStep(*bus, s);
			}
			r.after(f, *bus);
		}
		r.end(10);

		std::vector<std::string> got = lines(path);
		// Expected lines (5 total):
		const std::vector<std::string> expected = {
			"{\"recording\":\"chevoz input\",\"format\":1,\"emulator\":{\"stateVersion\":45,\"sources\":null},\"bios\":\"12fed9eb\",\"disc\":{\"product\":\"TEST\",\"version\":\"V1.000\",\"date\":\"01/01/1994\",\"title\":\"REPLAY\"},\"start\":{\"frame\":0}}",
			"{\"frame\":0,\"smpc\":{\"port1\":\"F1 02 FF FF\",\"port2\":\"F0\"}}",
			"{\"frame\":3,\"set\":{\"pad1a\":239},\"smpc\":{\"port1\":\"F1 02 EF FF\",\"port2\":\"F0\"}}",
			"{\"frame\":6,\"set\":{\"pad1a\":255,\"peripheral2\":\"pad\"},\"smpc\":{\"port1\":\"F1 02 FF FF\",\"port2\":\"F1 02 FF FF\"}}",
			"{\"end\":10}"
		};

		bool countOk = (got.size() == expected.size());
		expect(countOk, "a recording: line count",
			"got " + std::to_string(got.size()) + " lines, expected " + std::to_string(expected.size()));

		for (size_t i = 0; i < got.size() && i < expected.size(); ++i)
		{
			if (got[i] != expected[i])
			{
				expect(false, "a recording: line " + std::to_string(i),
					"got \"" + got[i] + "\"\nexpected \"" + expected[i] + "\"");
			}
			else
			{
				expect(true, "a recording: line " + std::to_string(i), "");
			}
		}
	}

	// Case 3: "the recording replayed"
	{
		InputReplay p;
		try
		{
			p.load(path);
		}
		catch (const std::exception& e)
		{
			expect(false, "the recording replayed: load", e.what());
		}

		expect(p.steps().size() == 2, "the recording replayed: steps count",
			"got " + std::to_string(p.steps().size()) + ", expected 2");

		bool framesOk = (p.steps().size() >= 2 && p.steps()[0].frame == 3 && p.steps()[1].frame == 6);
		expect(framesOk, "the recording replayed: step frames",
			p.steps().size() >= 2
				? "got frames " + std::to_string(p.steps()[0].frame) + " and " + std::to_string(p.steps()[1].frame) + ", expected 3 and 6"
				: "not enough steps");

		expect(p.endFrame() == 10, "the recording replayed: endFrame",
			"got " + std::to_string(p.endFrame()) + ", expected 10");

		expect(p.header().product == "TEST", "the recording replayed: header product",
			"got \"" + p.header().product + "\", expected \"TEST\"");

		const auto bus = std::make_unique<saturn::SystemBus>();
		bool allOk = true;
		std::string failDetail;
		for (int f = 0; f < 10; ++f)
		{
			for (const auto& s : p.steps())
			{
				if (s.frame == f)
					applyInputStep(*bus, s);
			}
			std::string check = p.check(f, *bus);
			if (!check.empty())
			{
				allOk = false;
				failDetail = "frame " + std::to_string(f) + ": " + check;
				break;
			}
		}
		expect(allOk, "the recording replayed: check all frames", failDetail);
	}

	// Case 4: "control: a step one frame late"
	{
		InputReplay q;
		q.load(path);

		const auto bus = std::make_unique<saturn::SystemBus>();
		int firstFailFrame = -1;
		std::string firstFailText;
		for (int f = 0; f < 10; ++f)
		{
			// Apply each step one frame late: step at frame F is applied at frame F+1.
			for (const auto& s : q.steps())
			{
				if (s.frame + 1 == f)
					applyInputStep(*bus, s);
			}
			std::string check = q.check(f, *bus);
			if (!check.empty() && firstFailFrame < 0)
			{
				firstFailFrame = f;
				firstFailText = check;
			}
		}
		expect(firstFailFrame == 3, "control: a step one frame late: first fail at frame 3",
			"first non-empty check at frame " + std::to_string(firstFailFrame) + ", expected 3");
		expect(firstFailText.find("port1") != std::string::npos,
			"control: a step one frame late: fail mentions port1",
			"got \"" + firstFailText + "\"");
	}

	// Case 5: "control: bytes that are not the SMPC's"
	{
		// Read the original recording and replace "F1 02 EF FF" with "F1 02 EE FF".
		std::vector<std::string> original = lines(path);
		std::string editedContent;
		for (size_t i = 0; i < original.size(); ++i)
		{
			std::string line = original[i];
			// Replace only the first occurrence per line to be safe.
			size_t pos = line.find("F1 02 EF FF");
			if (pos != std::string::npos)
			{
				line.replace(pos, 11, "F1 02 EE FF");
			}
			editedContent += line;
			editedContent += "\n";
		}
		writeFile(editedPath, editedContent);

		InputReplay r;
		r.load(editedPath);

		const auto bus = std::make_unique<saturn::SystemBus>();
		int firstFailFrame = -1;
		std::string firstFailText;
		for (int f = 0; f < 10; ++f)
		{
			for (const auto& s : r.steps())
			{
				if (s.frame == f)
					applyInputStep(*bus, s);
			}
			std::string check = r.check(f, *bus);
			if (!check.empty() && firstFailFrame < 0)
			{
				firstFailFrame = f;
				firstFailText = check;
			}
		}
		expect(firstFailFrame == 3, "control: bytes that are not the SMPC's: first fail at frame 3",
			"first non-empty check at frame " + std::to_string(firstFailFrame) + ", expected 3");
		expect(firstFailText.find("F1 02 EE FF") != std::string::npos,
			"control: bytes that are not the SMPC's: fail mentions F1 02 EE FF",
			"got \"" + firstFailText + "\"");
	}

	// Case 6: "a field --input doesn't have"
	{
		// First sub-case: unknown field "pad1q".
		{
			std::vector<std::string> orig = lines(path);
			std::string content;
			if (!orig.empty())
			{
				content += orig[0];
				content += "\n";
			}
			content += "{\"frame\":0,\"set\":{\"pad1q\":1},\"smpc\":{\"port1\":\"F1 02 FF FF\",\"port2\":\"F0\"}}\n";
			writeFile(path + ".bad-field", content);

			InputReplay bad;
			bool threw = false;
			std::string what;
			try
			{
				bad.load(path + ".bad-field");
			}
			catch (const std::runtime_error& e)
			{
				threw = true;
				what = e.what();
			}
			expect(threw, "a field --input doesn't have: unknown field throws",
				"did not throw");
			expect(threw && what.find("not a bus field") != std::string::npos,
				"a field --input doesn't have: unknown field message",
				threw ? "got \"" + what + "\"" : "did not throw");
		}

		// Second sub-case: not a chevoz input recording.
		{
			std::string content = "{\"recording\":\"something else\",\"format\":1}\n";
			writeFile(path + ".bad-recording", content);

			InputReplay bad;
			bool threw = false;
			std::string what;
			try
			{
				bad.load(path + ".bad-recording");
			}
			catch (const std::runtime_error& e)
			{
				threw = true;
				what = e.what();
			}
			expect(threw, "a field --input doesn't have: wrong recording throws",
				"did not throw");
			expect(threw && what.find("not a chevoz input recording") != std::string::npos,
				"a field --input doesn't have: wrong recording message",
				threw ? "got \"" + what + "\"" : "did not throw");
		}
	}

	if (failures)
	{
		std::printf("%d failures\n", failures);
	}
	return failures ? 1 : 0;
}