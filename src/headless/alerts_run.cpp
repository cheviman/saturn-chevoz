/**
 *    Name:         alerts_run.cpp
 *    Description:  headless/alerts_run.h (#8).
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "headless/alerts_run.h"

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
		return writeJson(jsonObject({ { "wait_frames", jsonNumber(watch_->waitFrames()) }, { "annotator", jsonBool(annotator_ != nullptr) },
			{ "alerts", events } }));
	}
}
