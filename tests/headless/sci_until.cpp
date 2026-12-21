/**
 *    Name:         sci_until.cpp
 *    Description:  chevoz_headless --sci-until's rule (cheviman/saturn-fullset#621), SciLineWatch: a CPU's characters hold the watched line
 *                  when a line, ended by "\n" with or without a "\r" before it, is that text and nothing more;
 *                  --sci-until-prefix's start of a line, --sci-until-then's lines in a row and several waits at
 *                  once (#257), SciWaits. Each case feeds bytes alone and checks the character the rule must
 *                  stop on; its controls are the texts that are not the line: a longer line holding it, a shorter
 *                  one, the line with no end yet, another "\r" inside. sdk/tests/sci_until.py checks the run's
 *                  stop on a disc.
 *    Version:      0.2.0
 *    Created:      09-12-2026
 *    Modified:     21-12-2026 (0.2.0: a line's start, lines in a row and several waits, #257)
 *    Author:       Sebastian Toyos
 */
#include "headless/sci_out.h"

#include <cstdio>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace
{

int failures = 0;


// Feeds text one character at a time and gives the index of the first character on which feed() said the line
// came, or -1: the stop the headless makes at that character's frame.
long firstHit(saturn::SciLineWatch& watch, const std::string& text)
{
	for(size_t i = 0; i < text.size(); i++)
		if(watch.feed(static_cast<uint8_t>(text[i]))) return static_cast<long>(i);
	return -1;
}

void expect(const char* name, const std::string& line, const std::string& text, long hit)
{
	saturn::SciLineWatch watch(line);
	const long got = firstHit(watch, text);
	if(got == hit) std::printf("ok   %s\n", name);
	else
	{
		std::printf("FAIL %s: the line came at character %ld, not %ld\n", name, got, hit);
		failures++;
	}
}

// Like firstHit but for a watch built from several lines: the wait comes on the "\n" that ends its last line,
// the lines before it having come just before it on the same text (#257: a summary line and then its "OK").
long firstHitLines(const std::vector<saturn::SciLine>& lines, const std::string& text)
{
	saturn::SciLineWatch watch(lines);
	return firstHit(watch, text);
}

void expectLines(const char* name, std::vector<saturn::SciLine> lines, const std::string& text, long hit)
{
	const long got = firstHitLines(lines, text);
	if(got == hit) std::printf("ok   %s\n", name);
	else
	{
		std::printf("FAIL %s: the line came at character %ld, not %ld\n", name, got, hit);
		failures++;
	}
}

// The wait must come on the text's last character, the "\n" that ends it.
void expectLinesAtEnd(const char* name, std::vector<saturn::SciLine> lines, const std::string& text)
{
	expectLines(name, std::move(lines), text, static_cast<long>(text.size()) - 1);
}

// Feeds each (cpu, text, frame) character by character in order and gives the frame in which the last of the
// waits came, -1 until every one has: what the headless stops the run on.
int lastFrameOf(saturn::SciWaits& waits, const std::vector<std::tuple<int,std::string,int>>& sends)
{
	for(const auto& [cpu, text, frame] : sends)
		for(uint8_t c : text)
			waits.feed(cpu, c, frame);
	return waits.lastFrame();
}

void expectWaits(const char* name, saturn::SciWaits waits, const std::vector<std::tuple<int,std::string,int>>& sends, int frame)
{
	const int got = lastFrameOf(waits, sends);
	if(got == frame) std::printf("ok   %s\n", name);
	else
	{
		std::printf("FAIL %s: the last wait came in frame %d, not %d\n", name, got, frame);
		failures++;
	}
}

}

int main()
{
	// The line, ended either way, after other lines: it comes on its "\n".
	expect("the line after others, \"\\n\"", "done", "a\nb\ndone\n", 8);
	expect("the line after others, \"\\r\\n\"", "done", "a\r\nb\r\ndone\r\n", 11);
	expect("the first line", "done", "done\n", 4);
	expect("the line twice: the first one", "ok", "ok\nok\n", 2);
	expect("an empty line", "", "x\n\n", 2);
	// What follows the line in the same frame doesn't matter to the rule: the stop is the "\n".
	expect("more after the line", "done", "done\nmore\n", 4);
	// The controls: none of these texts holds the line, and each must reach its end without a stop.
	expect("control: no end yet", "done", "done", -1);
	expect("control: a line holding it, longer", "done", "all done\nnot done yet\n", -1);
	expect("control: a line it begins with", "done", "done!\n", -1);
	expect("control: a shorter line", "done", "don\n", -1);
	expect("control: a \"\\r\" inside", "done", "do\rne\n", -1);
	expect("control: two \"\\r\" at its end", "done", "done\r\r\n", -1);
	expect("control: an empty line watched, none sent", "", "a\nb\n", -1);
	// A long line costs nothing: the watch keeps one character past the line's length.
	expect("a long line, then the line", "done", std::string(100000, 'x') + "\ndone\n", 100005);
	// --sci-until-prefix (#257): the line begins with the text and may go on past it (a program's last line
	// carries the values it measured after the start), and the wait still comes on that line's "\n".
	expectLinesAtEnd("a line that begins with it", {saturn::SciLine{"field_length: rate ", true}}, "start\nfield_length: rate 60 mode 320 ticks 8422575\n");
	expectLinesAtEnd("a line that begins with it, \"\\r\\n\"", {saturn::SciLine{"field_length: rate ", true}}, "start\r\nfield_length: rate 60 mode 320 ticks 8422575\r\n");
	// The start alone is the whole line: the prefix rule must not need anything after it.
	expectLines("the start alone", {saturn::SciLine{"done", true}}, "done\n", 4);
	// The start's length bounds what is kept, not the line's: a line past it is still the line's.
	expectLinesAtEnd("a long line that begins with it", {saturn::SciLine{"stack test past the end: ", true}}, "stack test past the end: " + std::string(100000, 'x') + "\n");
	// The controls: the start must be at the start of the line, and the line must end.
	expectLines("control: the start inside the line, not at its start", {saturn::SciLine{"rate ", true}}, "field_length: rate 60\n", -1);
	expectLines("control: a line shorter than the start", {saturn::SciLine{"field_length: rate ", true}}, "field_length\n", -1);
	expectLines("control: the start with no end yet", {saturn::SciLine{"done", true}}, "done and more", -1);
	expectLines("control: the start split by a \"\\r\"", {saturn::SciLine{"done", true}}, "do\rne\n", -1);
	// Lines in a row (#257): the wait comes on the "\n" of its last line, the lines before it having come just
	// before it, so a line that equals one of them but is not in its place is not the end.
	expectLinesAtEnd("the summary, then OK: the cases' own OK before it are not the end",
		{saturn::SciLine{"4 Tests 0 Failures 0 Ignored ", false}, saturn::SciLine{"OK", false}},
		"a.c:1:t1:PASS\nOK\nOK\n-----------------------\n4 Tests 0 Failures 0 Ignored \nOK\n");
	expectLinesAtEnd("the summary, then OK, \"\\r\\n\"",
		{saturn::SciLine{"4 Tests 0 Failures 0 Ignored ", false}, saturn::SciLine{"OK", false}},
		"a.c:1:t1:PASS\r\nOK\r\nOK\r\n-----------------------\r\n4 Tests 0 Failures 0 Ignored \r\nOK\r\n");
	// A line of the wait may be a prefix and the next an exact line: the summary's start, then its "OK".
	expectLines("a prefix, then an exact line",
		{saturn::SciLine{"4 Tests", true}, saturn::SciLine{"OK", false}},
		"4 Tests 0 Failures 0 Ignored \nOK\n", 32);
	// Lines that repeat: the wait is found wherever its lines begin, so the third "A" starts it and the "B"
	// ends it, the first "A" having none of its lines before it.
	expectLines("lines that repeat, found where they begin",
		{saturn::SciLine{"A", false}, saturn::SciLine{"A", false}, saturn::SciLine{"B", false}},
		"A\nA\nA\nB\n", 7);
	// The controls: the lines must be in order, nothing between them, and all of them.
	expectLines("control: a line between the two",
		{saturn::SciLine{"S", false}, saturn::SciLine{"OK", false}}, "S\nx\nOK\n", -1);
	expectLines("control: the two in the other order",
		{saturn::SciLine{"S", false}, saturn::SciLine{"OK", false}}, "OK\nS\n", -1);
	expectLines("control: the first alone",
		{saturn::SciLine{"S", false}, saturn::SciLine{"OK", false}}, "S\n", -1);
	// SciWaits (#257): each wait on either CPU, and the run stops in the frame the last of them came in. The
	// last line of each CPU is watched, so the frame is the later of the two.
	{
		saturn::SciWaits waits;
		waits.add(saturn::SciLine{"destructor"});
		waits.add(saturn::SciLine{"terminate"});
		expectWaits("each CPU's last line, the slave's first", waits,
			{{1, "pure virtual: calling\nterminate\n", 900}, {0, "main returns\n~Global 42\ndestructor\n", 905}}, 905);
	}
	{
		saturn::SciWaits waits;
		waits.add(saturn::SciLine{"destructor"});
		waits.add(saturn::SciLine{"terminate"});
		expectWaits("each CPU's last line, the master's first", waits,
			{{0, "main returns\ndestructor\n", 900}, {1, "terminate\n", 903}}, 903);
	}
	// One line completes one wait at most, the first given that it completes, so a line given twice (both CPUs
	// ending on it) needs that line twice before the run stops.
	{
		saturn::SciWaits waits;
		waits.add(saturn::SciLine{"..."});
		waits.add(saturn::SciLine{"..."});
		expectWaits("a line given twice needs it twice: both CPUs end on it", waits,
			{{1, "x\n...\n", 880}, {0, "x\n...\n", 890}}, 890);
	}
	// --sci-until-then: the line after the last wait's, on the same CPU, so the frame is the later one.
	{
		saturn::SciWaits waits;
		waits.add(saturn::SciLine{"4 Tests 0 Failures 0 Ignored "});
		waits.addThen(saturn::SciLine{"OK"});
		expectWaits("a wait and its then", waits,
			{{0, "OK\n4 Tests 0 Failures 0 Ignored \n", 700}, {0, "OK\n", 701}}, 701);
	}
	{
		saturn::SciWaits waits;
		waits.add(saturn::SciLine{"field_length: rate ", true});
		expectWaits("a prefix wait", waits, {{0, "field_length: rate 60 mode 352\n", 1500}}, 1500);
	}
	// The controls: every wait must come, each its own line, and the then on the CPU of the wait before it.
	{
		saturn::SciWaits waits;
		waits.add(saturn::SciLine{"destructor"});
		waits.add(saturn::SciLine{"terminate"});
		expectWaits("control: one CPU's line never comes", waits, {{0, "destructor\n", 900}}, -1);
	}
	{
		saturn::SciWaits waits;
		waits.add(saturn::SciLine{"..."});
		waits.add(saturn::SciLine{"..."});
		expectWaits("control: a line given twice, sent once", waits, {{0, "...\n", 880}}, -1);
	}
	{
		saturn::SciWaits waits;
		waits.add(saturn::SciLine{"S"});
		waits.addThen(saturn::SciLine{"OK"});
		expectWaits("control: the then's line on the other CPU", waits, {{0, "S\n", 10}, {1, "OK\n", 11}}, -1);
	}
	{
		saturn::SciWaits waits;
		expectWaits("control: no wait", waits, {{0, "done\n", 5}}, -1);
	}
	// A then with no wait before it has nothing to follow, so it is refused rather than watched alone.
	{
		saturn::SciWaits waits;
		if(!waits.addThen(saturn::SciLine{"OK"})) std::printf("ok   addThen with no wait is refused\n");
		else
		{
			std::printf("FAIL addThen with no wait is refused: it was taken\n");
			failures++;
		}
	}
	if(failures)
	{
		std::printf("sci_until: %d failed\n", failures);
		return 1;
	}
	std::printf("sci_until: each wait is found on its end and nowhere else\n");
	return 0;
}