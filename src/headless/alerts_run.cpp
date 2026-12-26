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

#include <cstdio>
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

		// A note's lines, each marked as the model's: none can pass for one of the emulator's.
		std::string quoted(const std::string& text)
		{
			std::string out = "HEADLESS:   | ";
			for(char c : text)
			{
				out += c;
				if(c == '\n') out += "HEADLESS:   | ";
			}
			return out + "\n";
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

	Alerts::Alerts(const AlertsOptions& options, bool ownHook) : options_(options)
	{
		if(!options_.url.empty())
		{
			debug::Annotator::Options a;
			std::string why;
			if(!debug::parseEndpoint(options_.url, a.endpoint, why)) throw debug::DebugError(why);
			a.model = options_.model;
			a.timeoutSeconds = options_.timeoutSeconds;
			annotator_ = std::make_unique<debug::Annotator>(a, [](const debug::Note& n) {
				const std::string head = "HEADLESS: alert " + std::to_string(n.event) +
					(n.ok ? ": the model's note (its words, not the emulator's):\n" : ": no note: " + n.text + "\n");
				const std::string all = head + (n.ok ? quoted(n.text) : std::string());
				std::fputs(all.c_str(), stderr);
			});
		}
		debug::EventWatch::Options w = options_.watch;
		w.context = annotator_ != nullptr;
		w.screenshot = annotator_ && !options_.imageless;
		watch_ = std::make_unique<debug::EventWatch>(w);
		watch_->onEvent = [this](const debug::Event& e) {
			std::fprintf(stderr, "HEADLESS: alert %d, frame %lld, %s: %s\n", e.number, static_cast<long long>(e.frame),
				e.kind.c_str(), e.summary.c_str());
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
			std::fprintf(stderr, "HEADLESS: no note for %u alert(s): the run ended and waited %d s\n",
				static_cast<unsigned>(met - noted), options_.timeoutSeconds);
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
