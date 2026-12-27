/*
 * Name:         auth.c
 * Description:  The disc check the host asks with E0 and its result, E1 (spec/cdblock/auth.md) (#180): the ready and
 *               data track tests, the header read and its scan, and the delivery gate.
 *               One ring seek is sent, the ring itself is not read (RING_RESULT_OF_AN_ORIGINAL below). No MPEG card: E0 subcode 1
 *               and E2 are rejected. //? The 20 s limit is not kept (no timer set up): a header area that cannot be
 *               read ends by the read's own limits.
 * Version:      0.1.0
 * Created:      26-12-2026
 * Modified:     26-12-2026
 * Author:       Sebastian Toyos
 */
#include "cdfw.h"

#define HEADER_FRAMES 15
#define START_FAD 150

/* //? ONE RING SEEK AND NO RING READ. The console makes four ring seeks, scores their answers and reads the ring
 * //? three times (auth.md, steps 7 to 9); their targets and the ring's pattern are not in the specification. A
 * //? console's drive link during an E0 gives the four targets and answers, and the ring of a pressed disc the
 * //? pattern. One seek is sent so that the check takes the drive's time for it (4.5 s from E0 on the console; the
 * //? board's drive puts all of it on a ring seek, #354), to a place in the ring's band (LBA 297,700 to 328,300),
 * //? which is not the console's target, and its answer is not scored. In the answer's place is the emulator's rule, not the console's, the one the high-level block
 * //? keeps (src/system_bus/system_bus.cpp, authWait): a disc whose first sector has the system identifier gets an
 * //? original disc's result, any other that reaches this step the result of a disc with no ring. */
#define RING_RESULT_OF_AN_ORIGINAL 4
#define RESULT_NO_RING 3
#define RING_FAD (313000 + 150)   /* //? the middle of the band, see above */

static void finish(uint8_t result, int gate)
{
	cdfw.auth.running = 0;
	cdfw.auth.result = result;
	cdfw.auth.gate = (uint8_t)gate;
}

static int same(const uint8_t *a, const char *b, int n)
{
	int i;
	for (i = 0; i < n; i++)
		if (a[i] != (uint8_t)b[i])
			return 0;
	return 1;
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

/* The header found (auth.md, steps 6 to 9): data bytes 0x10..0x17 are the maker, 0x20..0x29 the product number. */
static void judge(const uint8_t *data)
{
	uint8_t result;
	int i;

	/* The remembered maker: accepted from the header alone. //? The console takes about 3.5 s more. */
	if (cdfw.auth.maker_known && same(data + 0x10, (const char *)cdfw.auth.maker, 8))
	{
		complete(RING_RESULT_OF_AN_ORIGINAL, 1);
		return;
	}
	result = cdfw.auth.scanned ? RESULT_NO_RING : RING_RESULT_OF_AN_ORIGINAL;
	if (result == RING_RESULT_OF_AN_ORIGINAL && same(data + 0x20, "SEGASYSTEM", 10))
	{
		cdfw.auth.maker_known = 1;
		for (i = 0; i < 8; i++)
			cdfw.auth.maker[i] = data[0x10 + i];
	}
	cdfw.drive_conn = NONE;
	cdfw.auth.ringing = result;
	cdfw_play_ring(RING_FAD);
}

/* The ring seek's answer ends the check. */
void cdfw_auth_ring(void)
{
	const uint8_t result = cdfw.auth.ringing;
	cdfw.auth.ringing = 0;
	if (cdfw.auth.running)
		complete(result, result == RING_RESULT_OF_AN_ORIGINAL);
}

void cdfw_auth_sector(const uint8_t *s)
{
	static const char header[] = "SEGA SEGASATURN ";

	if (cdfw.auth.ringing)
		return;
	if (s[15] != 1)
		complete(2, 1);
	else if (same(s + 16, header, 16))
		judge(s + 16);
	else if (++cdfw.auth.scanned >= HEADER_FRAMES)
		complete(2, 1);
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
			out[1] = (uint16_t)(cdfw.auth.maker_known << 8 | cdfw.auth.result);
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
	cdfw.auth.ringing = 0;
	cdfw_play_read(START_FAD);
}
