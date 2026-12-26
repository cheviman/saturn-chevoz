/*
 * Name:         auth.c
 * Description:  The disc check the host asks with E0 and its result, E1 (spec/cdblock/auth.md) (#180): the ready and
 *               data track tests, the header read and its scan, and the delivery gate.
 *               //? The check itself (four ring seeks, three ring reads) needs the seeks' positions and the pattern
 *               //? expected of the ring, which the specification leaves out: they come from a real console and a
 *               //? pressed disc. Without them no disc can be told to carry the ring, so a disc with a Saturn header
 *               //? ends with result 3, which closes the gate, as a disc with no ring does. The SEGASYSTEM shortcut
 *               //? follows a disc that passed, so it never applies. No MPEG card: E0 subcode 1 and E2 are rejected.
 *               //? The 20 s limit is not kept (no timer set up): a header area that cannot be read ends by the read's
 *               //? own limits.
 * Version:      0.1.0
 * Created:      26-12-2026
 * Modified:     26-12-2026
 * Author:       Sebastian Toyos
 */
#include "cdfw.h"

#define HEADER_FRAMES 15
#define START_FAD 150

static void finish(uint8_t result, int gate)
{
	cdfw.auth.running = 0;
	cdfw.auth.result = result;
	cdfw.auth.gate = (uint8_t)gate;
}

/* The check over: filter p's range and mode cleared, no connection, the drive back to 00:02:00 (step 11). */
static void complete(uint8_t result, int gate)
{
	cdfw_filter *f = &cdfw.filter[cdfw.auth.part];
	finish(result, gate);
	f->start = f->count = 0;
	f->mode = 0;
	cdfw.drive_conn = NONE;
	cdfw_play_return(START_FAD);
	hal_hirq(HIRQ_EFLS);
}

void cdfw_auth_sector(const uint8_t *s)
{
	static const char header[] = "SEGA SEGASATURN ";
	int i;

	if (s[15] != 1)
	{
		complete(2, 1);
		return;
	}
	for (i = 0; i < 16; i++)
		if (s[16 + i] != (uint8_t)header[i])
		{
			if (++cdfw.auth.scanned >= HEADER_FRAMES)
				complete(2, 1);
			return;
		}
	complete(3, 0);
}

/* A sector of the header area that cannot be read counts as scanned and the read is asked from the next frame.
 * Returns whether the check took the failure. */
int cdfw_auth_read_failed(void)
{
	if (!cdfw.auth.running)
		return 0;
	if (++cdfw.auth.scanned >= HEADER_FRAMES)
		complete(2, 1);
	else
		cdfw_play_read(cdfw.play.next + 1);
	return 1;
}

/* The tray (05) ends a check: result 0 before the header. */
void cdfw_auth_cut(void)
{
	if (!cdfw.auth.running)
		return;
	/* DCHG and EFLS follow with the drive's report of the open tray. */
	finish(0, 0);
}

/* The drive stopped or the disc went: the result is cleared and the gate closes (auth.md). */
void cdfw_auth_abort(void)
{
	cdfw.auth.running = 0;
	cdfw.auth.result = 0;
	cdfw.auth.gate = 0;
}

/* E0, E1 and E2. */
void cdfw_auth_command(const uint16_t cr[4])
{
	const uint8_t code = (uint8_t)(cr[0] >> 8), sub = (uint8_t)cr[1], part = (uint8_t)(cr[2] >> 8);
	const uint8_t status = cdfw.report.status;

	if (code == 0xe1)
	{
		uint16_t out[4] = { 0, 0, 0, 0 };
		if (sub > 1)
		{
			cdfw_reject();
			return;
		}
		out[0] = (uint16_t)(status << 8);
		if (!sub)
			out[1] = cdfw.auth.result;
		cdfw_answer(out);
		return;
	}
	if (code != 0xe0 || sub || part >= FILTERS)
	{
		cdfw_reject();
		return;
	}
	cdfw_answer_status(0);
	/* The drive not ready: result 0 at once, the gate left as it was. */
	if (status == ST_BUSY || status == ST_OPEN || status == ST_NODISC || status == ST_FATAL
	    || !cdfw.drive.disc_known || cdfw.play.startup)
	{
		cdfw.auth.result = 0;
		hal_hirq(HIRQ_EFLS);
		return;
	}
	if (!(cdfw_toc(cdfw.drive.first_track - 1u) >> 24 & 0x40))
	{
		cdfw.auth.result = 1;
		hal_hirq(HIRQ_EFLS);
		return;
	}
	cdfw_fs_abort();
	cdfw.auth.running = 1;
	cdfw.auth.gate = 1;
	cdfw.auth.part = part;
	cdfw.auth.scanned = 0;
	cdfw_play_read(START_FAD);
}
