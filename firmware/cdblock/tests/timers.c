/*
 * Name:         timers.c
 * Description:  The firmware's two times in 10 ms ticks (#380): the standby time after a pause
 *               (spec/cdblock/play.md section 10) and the disc check's 20 s limit (auth.md, "The 20 s limit"), with
 *               the result each end of it gives and the gate closed.
 * Version:      0.1.0
 * Created:      31-12-2026
 * Modified:     31-12-2026
 * Author:       Sebastian Toyos
 */
#include <stdio.h>

#include "../cdfw.h"
#include "../hal.h"
#include "fake_hal.h"

#define STANDBY_SECONDS 3
#define LIMIT_SECONDS 20
#define DATA_TRACK 0x41   /* control/ADR of a data track, in the TOC's longword */

static int failures;

static void check(int ok, const char *what)
{
	printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	failures += !ok;
}

static void ticks(int n)
{
	while (n--)
	{
		fake_tick();
		cdfw_step();
	}
}

/* A drive paused on a disc whose first track is data: the state the drive's reports leave, set by hand. */
static void paused(void)
{
	uint8_t *toc;
	uint16_t answer[4];
	fake_reset();
	cdfw_boot();
	fake_response(answer);
	toc = hal_dram() + DRAM_TOC;
	toc[0] = DATA_TRACK;
	cdfw.drive.disc_known = 1;
	cdfw.drive.first_track = cdfw.drive.last_track = 1;
	cdfw.play.action = ACT_NONE;
	cdfw.play.startup = 0;
	cdfw.report.status = ST_PAUSE;
}

static void standby(void)
{
	paused();
	cdfw.standby = STANDBY_SECONDS;
	cdfw_step();   /* the pause is seen */
	ticks(STANDBY_SECONDS * HAL_TICKS_PER_SECOND);
	check(cdfw.report.status == ST_PAUSE && cdfw.play.action == ACT_NONE, "the control: paused at 3.00 s");
	ticks(1);
	check(cdfw.play.action == ACT_STANDBY, "the drive told to stand by a tick later");
}

/* E0, then the limit with nothing from the drive; `header` as the ring seek under way leaves the check. */
static void limit(int header, uint8_t result, const char *what)
{
	static const uint16_t e0[4] = { 0xe000, 0x0000, 0x0000, 0x0000 };
	uint16_t answer[4];

	paused();
	fake_command(e0);
	cdfw_step();
	fake_response(answer);
	check(cdfw.auth.running, "the check runs");
	if (header)
		cdfw.auth.ringing = 4;
	fake_hirq_clear(0);
	ticks(LIMIT_SECONDS * HAL_TICKS_PER_SECOND);
	check(cdfw.auth.running && !(fake_hirq() & HIRQ_EFLS), "the control: running at 20.00 s");
	ticks(1);
	check(!cdfw.auth.running && cdfw.auth.result == result && !cdfw.auth.gate
	      && (fake_hirq() & HIRQ_EFLS), what);
}

int main(void)
{
	standby();
	limit(0, 0, "no header in 20 s: result 0, the gate closed, EFLS");
	limit(1, 3, "header found and no end in 20 s: result 3, the gate closed, EFLS");
	return failures != 0;
}
