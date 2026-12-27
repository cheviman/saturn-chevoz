/**
 *    Name:         scheduler.cpp
 *    Description:  Ported from htmlsaturn (comments kept).
 *    Version:      0.1.7
 *    Created:      17-11-2026
 *    Modified:     21-12-2026 (0.1.7: #171, EV_SMPC's name), 18-12-2026 (#297: V-Blank-OUT's interrupt in the blank's last line), 12-12-2026 (#212: EV_VDP1_CHANGE)
 *    Author:       Sebastian Toyos
 */
#include "sh2/sh2.h"
#include "cart/cart.h"
#include "cd/cd.h"
#include "m68k/m68k.h"
#include "m68k_core/m68k_core.h"
#include "scheduler/scheduler.h"
#include "scsp/scsp.h"
#include "scu/scu.h"
#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp1_worker/vdp1_worker.h"
#include "vdp2/vdp2.h"
#include "vdp2_worker/vdp2_worker.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cctype>
#include <algorithm>
#include <string>
#include <vector>
#include <array>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <memory>
#include <regex>
#include <map>

namespace saturn
{

// ==== chunk scheduler_00 ====
const std::array<std::string, EV_TYPES> EV_NAMES = { "HBlank-IN", "VBlank-IN", "VBlank-OUT", "CD-sector", "SCU-DMA", "SCU-T1", "VDP1-end", "VDP1-change", "VBlank-OUT-irq", "SMPC", "SCU-DSP", "NetLink" };

void Scheduler::connectCpu(Sh2* cpu)
{
	this->cpu = cpu ? cpu : nullptr;
	this->cpuBase = cpu ? static_cast<int64_t>(cpu->cycles) : 0;
}

// `ahead`: the cycles of this segment the CPU already ran, past the last one's end (#60), so its progress is
// counted from where the segment starts and not from where the CPU stands.
void Scheduler::markSegment(int64_t ahead)
{
	if(this->cpu) this->cpuBase = static_cast<int64_t>(this->cpu->cycles) - ahead;
}

int64_t Scheduler::cycleAlive()
{
	if(!this->cpu) return this->cycle;
	// The progress can come out negative if the CPU was reset mid-segment (cpu.cycles
	// goes back to zero): then there is no progress to add.
	const int64_t advance = static_cast<int64_t>(this->cpu->cycles) - this->cpuBase;
	return advance > 0 ? this->cycle + advance : this->cycle;
}

void Scheduler::clear()
{
	this->queue.clear();
}

void Scheduler::scheduleIn(int type, int64_t cycle)
{
	this->cancel(type);
	// Insertion ordered by cycle. The queue has 3-4 elements: searching from the end
	// is faster than any more sophisticated structure.
	int i = static_cast<int>(this->queue.size());
	while(i > 0 && this->queue[i - 1].second > cycle) i--;
	this->queue.insert(this->queue.begin() + i, { type, cycle });
}

void Scheduler::schedule(int type, int64_t inside)
{
	this->scheduleIn(type, this->cycle + inside);
}

void Scheduler::cancel(int type)
{
	for(int i = 0; i < static_cast<int>(this->queue.size()); i++)
		if(this->queue[i].first == type){ this->queue.erase(this->queue.begin() + i); return; }
}

int64_t Scheduler::nextCycle()
{
	return this->queue.size() ? this->queue[0].second : INT64_MAX;
}

int Scheduler::takeExpired()
{
	if(!this->queue.size() || this->queue[0].second > this->cycle) return -1;
	const auto ev = this->queue[0];
	this->queue.erase(this->queue.begin());
	this->dispatched[ev.first]++;
	return ev.first;
}

void Scheduler::bootFrame(int64_t cyclesPerFrame, int32_t lines, int32_t linesVisible)
{
	this->frameStart   = this->cycle;
	this->cyclesPerFrame = cyclesPerFrame;
	this->lines        = lines;
	this->linesVisible = linesVisible;
	this->line         = 0;
	// Line 0 starts NOW: its HBlank-IN is immediate. The following ones are scheduled
	// from the dispatch of the previous one (see nextLine()).
	this->scheduleIn(EV_HBLANK_IN, this->cycle);
	// VBlank-OUT falls when the retrace lines end and the display comes back.
	this->scheduleIn(EV_VBLANK_OUT, this->cycleOfLine(lines - linesVisible));
	// Its interrupt comes before it, in the blank's last line (#297). On the console Janus's V-Blank-OUT callback read
	// VCNT 511, that line (cheviman/saturn-fullset#604's 3-604 fieldsctl, 12-12-2026), and the native runs 457 cycles from the interrupt to
	// that read; FBCR written on that line is still that blank's change (vdp1_change, #212). Raised with line 0, as
	// before, the handler's FBCR was a field late: Sega Rally writes FCM and FCT 210 cycles after the interrupt.
	//? Where in the line isn't measured, only that it is 457 cycles to a line before line 0: the line's start is taken.
	this->scheduleIn(EV_VBLANK_OUT_IRQ, this->cycleOfLine(lines - linesVisible - 1));
}

int64_t Scheduler::cycleOfLine(int32_t n)
{
	return this->frameStart + static_cast<int64_t>(std::ceil(static_cast<double>(n) * this->cyclesPerFrame / this->lines));
}

int32_t Scheduler::nextLine()
{
	const int32_t laThatStarts = this->line;
	this->line++;
	if(this->line < this->lines) this->scheduleIn(EV_HBLANK_IN, this->cycleOfLine(this->line));
	return laThatStarts;
}

int32_t Scheduler::currentLine()
{
	if(!this->cyclesPerFrame) return 0;
	const int64_t inside = this->cycleAlive() - this->frameStart;
	return static_cast<int32_t>(std::floor(static_cast<double>(inside) * this->lines / this->cyclesPerFrame));
}

double Scheduler::fractionOfLine()
{
	if(!this->cyclesPerFrame) return 0;
	const double perLine = static_cast<double>(this->cyclesPerFrame) / this->lines;
	const double inside = static_cast<double>(this->cycleAlive() - this->frameStart);
	const double inLine = inside - std::floor(inside / perLine) * perLine;
	return inLine / perLine;
}

Scheduler::StateInfo Scheduler::state()
{
	StateInfo info;
	info.cycle = this->cycle;
	for(const auto& e : this->queue)
	{
		info.events.push_back({ e.first, e.second - this->cycle });
	}
	std::string summary;
	for(int i = 0; i < EV_TYPES; i++)
	{
		if(i > 0) summary += " ";
		summary += EV_NAMES[i] + ":" + std::to_string(this->dispatched[i]);
	}
	info.summary = summary;
	return info;
}

}
