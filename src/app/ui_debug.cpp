/**
 *    Name:         ui_debug.cpp
 *    Description:  The "Debugger" panel (ui_debug.h).
 *    Version:      0.1.1
 *    Created:      26-12-2026
 *    Modified:     01-01-2027 (0.1.1: it follows what the MCP does inside a frame, #92), 26-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/ui_debug.h"

#include <imgui.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace saturn::app
{
	// The panel's first-use size at a scale of 1, in points.
	constexpr int DEBUG_W = 560;
	constexpr int DEBUG_H = 520;
	constexpr int MEMORY_ROW = 16;
	// The code shown: this many instructions, this many of them before the PC (2 bytes each).
	constexpr int CODE_LINES = 16;
	constexpr int CODE_BEFORE = 6;

	static uint32_t hexOf(const char* text) { return (uint32_t)std::strtoul(text, nullptr, 16); }

	static std::string stopText(const debug::Stop& stop)
	{
		std::string text = debug::stopKindName(stop.kind);
		if(stop.kind != debug::StopKind::Frames)
		{
			char where[64];
			std::snprintf(where, sizeof where, ", %s at %08X", debug::processorName(stop.processor), stop.pc);
			text += where;
			if(stop.kind == debug::StopKind::Watchpoint)
			{
				std::snprintf(where, sizeof where, ", %s %08X", stop.write ? "wrote" : "read", stop.address);
				text += where;
			}
		}
		return text;
	}

	bool askDebug(CoreThread& core, DebugPanelState& state, DebugAction action, uint32_t value)
	{
		if(state.asked.valid()) return false;
		state.answer = std::make_shared<DebugSnapshot>();
		state.askedHeld = core.heldInFrame();
		state.askedFrame = core.frameCount();
		state.answer->calls = core.callsServed();     // stands if the call never runs: the game was closed
		state.asked = core.call([&core, action, value, out = state.answer, processor = (debug::Processor)state.processor,
			at = hexOf(state.memoryAt), watched = std::string(state.watchValue), nth = std::strtoull(state.stopAt, nullptr, 10), elf = std::string(state.elf),
			symbols = state.shown.symbols](debug::Session& session)
		{
			out->symbols = symbols;
			out->calls = core.callsServed();
			try
			{
				switch(action)
				{
				case DebugAction::Read: break;
				case DebugAction::StepInstruction: session.step(processor); break;
				case DebugAction::StepLine: session.stepLine(); break;
				case DebugAction::StepFrame: session.run(1); break;
				case DebugAction::AddBreak: session.addBreakpoint(processor, value, nth); break;
				case DebugAction::AddWatch:
				{
					debug::WatchCondition condition;
					condition.set = !watched.empty();
					condition.value = hexOf(watched.c_str());
					session.addWatchpoint(value, 1, debug::Access::Write, 1u << (int)debug::Processor::Master | 1u << (int)debug::Processor::Slave,
						condition, nth);
					break;
				}
				case DebugAction::LoadElf:
					out->symbols = std::make_shared<const debug::Symbols>(std::filesystem::u8path(elf));
					break;
				case DebugAction::SetAlert:
					if(session.eventWatch()) session.eventWatch()->setMode(debug::alertKinds()[value / 3], (debug::AlertMode)(value % 3));
					break;
				case DebugAction::Remove:
					if(!session.removeBreakpoint((int)value)) session.removeWatchpoint((int)value);
					break;
				}
			}
			catch(const debug::DebugError& e) { out->error = e.what(); }
			out->held = session.inFrame();
			if(session.eventWatch())
				for(const std::string& kind : debug::alertKinds()) out->alerts.push_back(session.eventWatch()->mode(kind));
			out->stop = stopText(session.lastStop());
			out->breakpoints = session.breakpoints();
			out->watchpoints = session.watchpoints();
			for(int p = 0; p < debug::PROCESSORS; p++)
			{
				try { out->registers[p] = debug::readRegisterFile((debug::Processor)p); }
				catch(const debug::DebugError&) {}   // not there yet: the 68000 before SNDON
			}
			const debug::Cpu cpu = processor == debug::Processor::Slave ? debug::Cpu::Slave : debug::Cpu::Master;
			try
			{
				if(out->symbols) out->symbols->checkLoaded(session.loadedBios(), session.loadedProgram());
			}
			catch(const debug::DebugError& e) { out->symbols.reset(); if(out->error.empty()) out->error = e.what(); }
			out->code = debug::disassemble(cpu, debug::readRegisters(cpu).pc - 2 * CODE_BEFORE, CODE_LINES, out->symbols.get());
			out->trace = debug::trace(cpu, out->symbols.get());
			out->memoryAt = at;
			try { out->memory = debug::readMemory(at, DEBUG_MEMORY_BYTES); }
			catch(const debug::DebugError& e) { if(out->error.empty()) out->error = e.what(); }
		});
		return true;
	}

	bool takeDebug(DebugPanelState& state)
	{
		if(!state.asked.valid() || state.asked.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
		try
		{
			state.asked.get();
			state.shown = std::move(*state.answer);
		}
		catch(const std::exception& e)
		{
			const uint64_t calls = state.answer->calls;     // a read that failed isn't asked again until something else is
			state.shown = DebugSnapshot();
			state.shown.calls = calls;
			state.shown.error = e.what();
		}
		state.shown.frame = state.askedFrame;
		state.have = true;
		return true;
	}

	bool debugMoved(const CoreThread& core, const DebugPanelState& state)
	{
		return !state.have || state.askedFrame != core.frameCount() || state.askedHeld != core.heldInFrame()
			|| state.shown.calls != core.callsServed();
	}

	void drawDebugPanel(DebugPanelState& state, CoreThread* core, ImFont* mono, float k, bool* open)
	{
		takeDebug(state);
		ImGui::SetNextWindowSize(ImVec2(DEBUG_W * k, DEBUG_H * k), ImGuiCond_FirstUseEver);
		if(!ImGui::Begin("Debugger", open, ImGuiWindowFlags_NoCollapse))
		{
			ImGui::End();
			return;
		}
		if(!core)
		{
			ImGui::TextUnformatted("No disc running.");
			ImGui::End();
			return;
		}
		const bool paused = core->paused();
		// Paused or stopped, the panel reads again when the machine moved.
		if(paused && debugMoved(*core, state))
			askDebug(*core, state, DebugAction::Read);

		static const char* const NAMES[debug::PROCESSORS] = { "master", "slave", "m68k", "scu-dsp" };
		ImGui::SetNextItemWidth(110 * k);
		ImGui::Combo("##processor", &state.processor, NAMES, debug::PROCESSORS);
		ImGui::SameLine();
		if(ImGui::Button(paused ? "Run" : "Pause")) core->setPaused(!paused);
		ImGui::SameLine();
		ImGui::BeginDisabled(!paused || state.asked.valid());
		if(ImGui::Button("Instruction")) askDebug(*core, state, DebugAction::StepInstruction);
		ImGui::SameLine();
		if(ImGui::Button("Line")) askDebug(*core, state, DebugAction::StepLine);
		ImGui::SameLine();
		if(ImGui::Button("Frame##debug")) askDebug(*core, state, DebugAction::StepFrame);
		ImGui::EndDisabled();
		ImGui::SameLine();
		if(ImGui::Button("Read")) askDebug(*core, state, DebugAction::Read);

		const DebugSnapshot& s = state.shown;
		ImGui::PushFont(mono);
		ImGui::Text("frame %lld%s  %s", (long long)s.frame, s.held ? " (inside)" : "", s.stop.c_str());
		if(!s.error.empty()) ImGui::TextWrapped("%s", s.error.c_str());

		if(ImGui::CollapsingHeader("Registers", ImGuiTreeNodeFlags_DefaultOpen))
		{
			const auto& layout = debug::registerLayout((debug::Processor)state.processor);
			const std::vector<uint64_t>& values = s.registers[state.processor];
			if(values.size() != layout.size()) ImGui::TextUnformatted("not there yet");
			else for(size_t i = 0; i < layout.size(); i++)
			{
				if(i % 4) ImGui::SameLine((float)(i % 4) * 132 * k);
				ImGui::Text("%-4s %0*llX", layout[i].name, (layout[i].bits + 3) / 4, (unsigned long long)values[i]);
			}
		}

		const auto listing = [](const std::vector<debug::Sh2Line>& lines, uint32_t pc)
		{
			for(const debug::Sh2Line& line : lines)
				ImGui::Text("%s %08X  %04X  %-28s %s", line.pc == pc ? ">" : " ", line.pc, line.word, line.code.text.c_str(), line.note.c_str());
		};
		// The 68000's and the DSP's have no disassembler here: the master's code stands beside their registers.
		const int sh2 = state.processor == (int)debug::Processor::Slave ? 1 : 0;
		const uint32_t pc = s.registers[sh2].size() > 16 ? (uint32_t)s.registers[sh2][16] : 0;
		if(ImGui::CollapsingHeader(sh2 ? "Code (slave)###code" : "Code (master)###code", ImGuiTreeNodeFlags_DefaultOpen))
		{
			ImGui::SetNextItemWidth(260 * k);
			ImGui::InputText("##elf", state.elf, sizeof state.elf);
			ImGui::SameLine();
			if(ImGui::Button("Load ELF") && state.elf[0]) askDebug(*core, state, DebugAction::LoadElf);
			if(!s.code.empty() && !s.code[0].name.empty()) ImGui::Text("in %s", s.code[0].name.c_str());
			listing(s.code, pc);
		}
		if(ImGui::CollapsingHeader("Trace"))
			listing(s.trace, pc);

		if(ImGui::CollapsingHeader("Breakpoints", ImGuiTreeNodeFlags_DefaultOpen))
		{
			ImGui::SetNextItemWidth(90 * k);
			ImGui::InputText("##at", state.breakAt, sizeof state.breakAt, ImGuiInputTextFlags_CharsHexadecimal);
			ImGui::SameLine();
			if(ImGui::Button("Break at") && state.breakAt[0]) askDebug(*core, state, DebugAction::AddBreak, hexOf(state.breakAt));
			ImGui::SameLine();
			if(ImGui::Button("Watch writes") && state.breakAt[0]) askDebug(*core, state, DebugAction::AddWatch, hexOf(state.breakAt));
			ImGui::SameLine();
			ImGui::SetNextItemWidth(90 * k);
			ImGui::InputText("value", state.watchValue, sizeof state.watchValue, ImGuiInputTextFlags_CharsHexadecimal);
			ImGui::SameLine();
			ImGui::SetNextItemWidth(50 * k);
			ImGui::InputText("on hit", state.stopAt, sizeof state.stopAt, ImGuiInputTextFlags_CharsDecimal);
			const auto remove = [&](int id)
			{
				ImGui::SameLine();
				ImGui::PushID(id);
				if(ImGui::SmallButton("remove")) askDebug(*core, state, DebugAction::Remove, (uint32_t)id);
				ImGui::PopID();
			};
			for(const debug::Breakpoint& b : s.breakpoints)
			{
				ImGui::Text("%d  break %s %08X  hits %llu, stops from %llu", b.id, debug::processorName(b.processor), b.address,
					(unsigned long long)b.hits, (unsigned long long)b.nth);
				remove(b.id);
			}
			for(const debug::Watchpoint& w : s.watchpoints)
			{
				char when[16] = "";
				if(w.condition.set) std::snprintf(when, sizeof when, " = %X", w.condition.value);
				ImGui::Text("%d  watch %08X%s  hits %llu, stops from %llu", w.id, w.address, when, (unsigned long long)w.hits,
					(unsigned long long)w.nth);
				remove(w.id);
			}
		}

		if(ImGui::CollapsingHeader("Alerts"))
		{
			if(s.alerts.empty()) ImGui::TextUnformatted("Start with --alerts to watch for them.");
			for(size_t i = 0; i < s.alerts.size(); i++)
			{
				int mode = (int)s.alerts[i];
				ImGui::SetNextItemWidth(90 * k);
				if(ImGui::Combo(debug::alertKinds()[i].c_str(), &mode, "off\0log\0stop\0"))
					askDebug(*core, state, DebugAction::SetAlert, (uint32_t)(i * 3 + mode));
			}
		}

		if(ImGui::CollapsingHeader("Memory", ImGuiTreeNodeFlags_DefaultOpen))
		{
			ImGui::SetNextItemWidth(90 * k);
			if(ImGui::InputText("address", state.memoryAt, sizeof state.memoryAt,
				ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_EnterReturnsTrue))
				askDebug(*core, state, DebugAction::Read);
			for(size_t row = 0; row < s.memory.size(); row += MEMORY_ROW)
			{
				char line[16 + MEMORY_ROW * 4];
				int n = std::snprintf(line, sizeof line, "%08X ", (unsigned)(s.memoryAt + row));
				for(size_t i = row; i < row + MEMORY_ROW && i < s.memory.size(); i++)
					n += std::snprintf(line + n, sizeof line - n, " %02X", s.memory[i]);
				ImGui::TextUnformatted(line);
			}
		}
		ImGui::PopFont();
		ImGui::End();
	}
}
