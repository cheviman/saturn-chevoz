/**
 *    Name:         alerts_run.cpp
 *    Description:  headless/alerts_run.h (#8).
 *    Version:      0.1.1
 *    Created:      26-12-2026
 *    Modified:     27-12-2026 (0.1.1: paths taken as UTF-8, #356), 26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "headless/alerts_run.h"
#include "machine/host_text.h"

#include "debug/debugger.h"
#include "headless/frame_io.h"
#include "machine/machine.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "debug/debugger.h"
#include "debug/log_stream.h"

#include <cstdlib>

namespace saturn
{
	namespace
	{
		bool number(const char* text, int most, int& out)
		{
			char* end = nullptr;
			const long n = std::strtol(text, &end, 10);
			if(end == text || *end || n < 1 || n > most) return false;
			out = static_cast<int>(n);
			return true;
		}

		// A note's lines, each a log line marked as the model's: none can pass for one of the emulator's.
		void writeNote(const AlertLine& write, const debug::Note& note)
		{
			const std::string alert = "chevoz: alert " + std::to_string(note.event);
			if(!note.ok) { write(alert + ": no note: " + note.text); return; }
			write(alert + ", the model's note (its words, not the emulator's):");
			size_t from = 0;
			for(;;)
			{
				const size_t end = note.text.find('\n', from);
				write(alert + " | " + note.text.substr(from, end == std::string::npos ? end : end - from));
				if(end == std::string::npos) break;
				from = end + 1;
			}
		}
	}

	bool takeAlertOption(int argc, char** argv, int& i, AlertsOptions& options, std::string& error)
	{
		const std::string option = argv[i];
		if(option == "--alerts") { options.on = true; return true; }
		if(option == "--annotate-code") { options.watch.code = true; return true; }
		if(option == "--annotate-no-image") { options.imageless = true; return true; }
		if(option == "--alert" || option == "--alert-dump")
		{
			if(i + 1 >= argc) { error = option + " takes a value"; return true; }
			const std::string value = argv[++i];
			options.on = true;
			if(option == "--alert-dump") { options.dumpDir = value; return true; }
			const size_t at = value.find('=');
			const std::string kind = value.substr(0, at);
			const auto& kinds = debug::alertKinds();
			debug::AlertMode mode;
			if(at == std::string::npos || std::find(kinds.begin(), kinds.end(), kind) == kinds.end()
				|| !debug::parseAlertMode(value.substr(at + 1), mode))
			{
				error = "--alert " + value + ": <kind>=off|log|stop, the kinds being";
				for(const std::string& k : kinds) error += " " + k;
			}
			else options.watch.modes[kind] = mode;
			return true;
		}
		if(option != "--alert-wait-frames" && option != "--annotate" && option != "--annotate-model" && option != "--annotate-timeout")
			return false;
		if(i + 1 >= argc) { error = option + " takes a value"; return true; }
		const char* value = argv[++i];
		if(option == "--annotate")
		{
			debug::Endpoint endpoint;
			if(debug::parseEndpoint(value, endpoint, error)) { options.url = value; options.on = true; }
		}
		else if(option == "--annotate-model") options.model = value;
		else if(option == "--alert-wait-frames")
		{
			if(!number(value, 1000000, options.watch.waitFrames)) error = option + " " + value + ": a number of frames, 1 or more";
			options.on = true;
		}
		else if(!number(value, 3600, options.timeoutSeconds)) error = option + " " + value + ": seconds, 1 to 3600";
		return true;
	}

	Alerts::Alerts(const AlertsOptions& options, bool ownHook, AlertLine write) : options_(options), write_(std::move(write))
	{
		if(!write_) write_ = [](const std::string& line) { debug::runLog().add(debug::LogLevel::INFO, line); };
		if(!options_.url.empty())
		{
			debug::Annotator::Options a;
			std::string why;
			if(!debug::parseEndpoint(options_.url, a.endpoint, why)) throw debug::DebugError(why);
			a.model = options_.model;
			a.timeoutSeconds = options_.timeoutSeconds;
			annotator_ = std::make_unique<debug::Annotator>(a, [this](const debug::Note& n) { writeNote(write_, n); });
		}
		debug::EventWatch::Options w = options_.watch;
		w.context = annotator_ != nullptr;
		w.screenshot = annotator_ && !options_.imageless;
		watch_ = std::make_unique<debug::EventWatch>(w);
		watch_->onEvent = [this](const debug::Event& e) {
			write_("chevoz f=" + std::to_string(e.frame) + ": alert " + std::to_string(e.number) + ", " + e.kind + ": " + e.summary);
			if(watch_->mode(e.kind) == debug::AlertMode::Stop) write_(dump(e));
			if(annotator_) annotator_->submit(e.number, e.context, e.png);
		};
		if(ownHook) watch_->hookAccesses();
	}

	Alerts::~Alerts()
	{
		const size_t met = watch_->events().size();
		watch_.reset();
		if(!annotator_) return;
		annotator_->finish(options_.timeoutSeconds);
		const size_t noted = annotator_->notes().size();
		if(noted < met)
			write_("chevoz: no note for " + std::to_string(met - noted) + " alert(s): the run ended and waited " +
				std::to_string(options_.timeoutSeconds) + " s");
	}

	// A stop's dump (docs/debug-contract.md section 7), one folder for each: the alert with the registers and the last
	// PCs, the screen, the chips' memories as --dump writes them and both work RAMs. Returns the log's line.
	std::string Alerts::dump(const debug::Event& e)
	{
		const std::filesystem::path folder = pathFromUtf8(options_.dumpDir) /
			("alert-" + std::to_string(e.number) + "-" + e.kind + "-f" + std::to_string(e.frame));
		const std::string alert = "chevoz: alert " + std::to_string(e.number);
		try
		{
			writeDump(machine::bus, utf8Of(folder));
			const auto put = [&folder](const char* name, const void* data, size_t size)
			{
				std::ofstream file(folder / name, std::ios::binary);
				file.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
				if(!file) throw std::runtime_error(std::string("can't write ") + name);
			};
			put("alert.txt", e.context.data(), e.context.size());
			put("wram-high.bin", machine::bus.wramHigh.data(), machine::bus.wramHigh.size());
			put("wram-low.bin", machine::bus.wramLow.data(), machine::bus.wramLow.size());
			if(!e.png.empty()) put("screen.png", e.png.data(), e.png.size());
		}
		catch(const std::exception& x) { return alert + ": its dump failed: " + x.what(); }
		return alert + ": stopped, dumped to " + utf8Of(folder);
	}

	void Alerts::setMode(const std::string& kind, const std::string& mode)
	{
		const auto& kinds = debug::alertKinds();
		debug::AlertMode parsed;
		if(std::find(kinds.begin(), kinds.end(), kind) == kinds.end()) throw debug::DebugError("alerts: no kind " + kind);
		if(!debug::parseAlertMode(mode, parsed)) throw debug::DebugError("alerts: mode is off, log or stop");
		watch_->setMode(kind, parsed);
	}

	std::string Alerts::json() const
	{
		const std::vector<debug::Note> notes = annotator_ ? annotator_->notes() : std::vector<debug::Note>();
		Json events = jsonArray();
		for(const debug::Event& e : watch_->events())
		{
			Json one = jsonObject({ { "number", jsonNumber(e.number) }, { "kind", jsonString(e.kind) },
				{ "frame", jsonNumber(static_cast<double>(e.frame)) }, { "cpu", jsonString(e.cpu) }, { "summary", jsonString(e.summary) },
				{ "chip", jsonString(e.chip) }, { "register", jsonString(e.reg) } });
			// The newest note of that number: a power-on numbers from 1 again.
			for(auto n = notes.rbegin(); n != notes.rend(); ++n)
				if(n->event == e.number)
				{
					one.members.emplace_back(n->ok ? "model_note" : "no_note", jsonString(n->text));
					break;
				}
			events.items.push_back(std::move(one));
		}
		Json modes = jsonObject({});
		for(const std::string& kind : debug::alertKinds())
			modes.members.emplace_back(kind, jsonString(debug::alertModeName(watch_->mode(kind))));
		return writeJson(jsonObject({ { "wait_frames", jsonNumber(watch_->waitFrames()) }, { "annotator", jsonBool(annotator_ != nullptr) },
			{ "modes", modes },
			{ "alerts", events } }));
	}
}
