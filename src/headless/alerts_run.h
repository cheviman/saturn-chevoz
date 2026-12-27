/**
 *    Name:         alerts_run.h
 *    Description:  The headless's face of the events and their notes (#8): the options of a run and of --mcp, the log's
 *                  lines and the MCP's alerts tool, over debug/event_watch.h and debug/annotator.h.
 *    Version:      0.1.0
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "debug/annotator.h"
#include "debug/event_watch.h"
#include "machine/json.h"

#include <functional>
#include <memory>
#include <string>

namespace saturn
{
	struct AlertsOptions
	{
		bool on = false;
		debug::EventWatch::Options watch;
		std::string url, model;         // --annotate; "" asks no model
		int timeoutSeconds = 120;
		bool imageless = false;
		std::string dumpDir = "alert-dumps";    // where a stop writes its dump (--alert-dump)
	};

	// Where the alerts' lines go (#92's log).
	using AlertLine = std::function<void(const std::string&)>;

	// Takes argv[i] when it is one of the alerts' options, moving i past its value. False when it isn't one; true
	// with `error` set when its value is missing or wrong.
	bool takeAlertOption(int argc, char** argv, int& i, AlertsOptions& options, std::string& error);

	class Alerts
	{
	public:
		// `ownHook`: no debugging session drives the frames, so the SH-2s' access hook is taken here.
		// `write` takes each line of an alert or of a note; without it they go to debug::runLog(), which every face
		// reads. A note's lines come from the annotator's thread.
		Alerts(const AlertsOptions& options, bool ownHook, AlertLine write = AlertLine());
		// Waits for the notes still due, the request's time limit at most.
		~Alerts();

		debug::EventWatch& watch() { return *watch_; }
		// Sets a kind's mode by name. Throws DebugError. Call it where the frames run, or while they wait.
		void setMode(const std::string& kind, const std::string& mode);
		// The events of this power-on, each with its note when it has come, as JSON text.
		std::string json() const;

	private:
		std::string dump(const debug::Event& e);

		AlertsOptions options_;
		AlertLine write_;       // before annotator_: its thread writes until it goes
		std::unique_ptr<debug::Annotator> annotator_;
		std::unique_ptr<debug::EventWatch> watch_;
	};
}
