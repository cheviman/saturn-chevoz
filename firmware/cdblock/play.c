/*
 * Name:         play.c
 * Description:  The host's drive requests (play, seek, pause, stop, scan, open tray: spec/cdblock/play.md 0x05 to 0x12),
 *               what the drive's reports do to them (drive.md sections 6 and 7), and the sectors a read brings from the
 *               decoder through the drive's filter into the buffer (drive.md section 8, buffer.md) (#180).
 *               The standby timer counts hal_tick's 10 ms.
 *               Not here: the timing of the header pulses at lock (same: two pulses are waited for, their period is not
 *               checked),
 *               and the P and Q correction of a bad sector (//? it goes straight to the retry rule).
 * Version:      0.1.1
 * Created:      26-12-2026
 * Modified:     31-12-2026 (0.1.1: #380, the standby time and the disc check's 20 s limit)
 * Author:       Sebastian Toyos
 */
#include "cdfw.h"

#define CMD_PLAY 0x06
#define CMD_PAUSE 0x08
#define CMD_SEEK 0x09
#define CMD_SCAN 0x0a
#define CMD_STOP 0x04
#define CMD_STANDBY_READ_TOC 0x03
#define CMD_STANDBY 0x05
#define CMD_TRAY 0x0c
#define CMD_RING_SEEK 0x02

#define LIMIT_REPORTS 150   /* reports without reaching the target (drive.md section 6) */
#define LIMIT_MISSING 16    /* reads again for a missing sector (section 7) */
#define LEAD_OUT_TRACK 0xaa
#define ENDLESS 15
#define COUNT_SHOWN 14

#define PLAY (&cdfw.play)

static uint32_t bcd(uint8_t b)
{
	return (uint32_t)(b >> 4) * 10 + (b & 0x0f);
}

static uint32_t lead_out(void)
{
	return cdfw_toc(101) & 0xffffff;
}

static uint32_t track_start(uint32_t n)
{
	return cdfw_toc(n - 1) & 0xffffff;
}

/* Where the track after n begins: the lead-out after the last. */
static uint32_t track_end(uint32_t n)
{
	return n < cdfw.drive.last_track ? track_start(n + 1) : lead_out();
}

static uint32_t track_of(uint32_t fad)
{
	uint32_t n = cdfw.drive.first_track;
	while (n < cdfw.drive.last_track && track_start(n + 1) <= fad)
		n++;
	return n;
}

static uint32_t clamp_track(uint32_t n)
{
	if (n < cdfw.drive.first_track)
		return cdfw.drive.first_track;
	return n > cdfw.drive.last_track ? cdfw.drive.last_track : n;
}

static int data_track(uint32_t n)
{
	return (cdfw_toc(n - 1) >> 24 & 0x40) != 0;
}

/* Byte 10: 2 for a data track, 1 for audio and, with 04's bit 4, for data too (drive.md section 4). */
static uint8_t speed_of(uint32_t n)
{
	return data_track(n) && !(cdfw.init_flags & 0x10) ? 2 : 1;
}

static uint32_t range_end(void)
{
	const uint32_t out = lead_out();
	return PLAY->end < out ? PLAY->end : out;
}

static int outside_range(uint32_t fad)
{
	return fad < PLAY->start || fad >= range_end();
}

static int repeats_left(void)
{
	return PLAY->max >= ENDLESS || PLAY->count < PLAY->max;
}

/* A pause outside the play range with no repeat left sets PEND (play.md section 9). */
static void pause_pend(void)
{
	if (outside_range(cdfw.report.fad) && !repeats_left())
		hal_hirq(HIRQ_PEND);
}

static void stop_intake(void)
{
	const uint32_t was = hal_irq_off();
	PLAY->reading = 0;
	PLAY->locking = 0;
	PLAY->at_end = 0;
	PLAY->ready = 0;
	hal_sector_stop();
	hal_decoder_mode(0);
	hal_irq_restore(was);
}

/* A sector has moved into the intake slot: the channel goes to the other one here, as the next sector's header may
 * be tens of microseconds away, and a command being answered takes longer. With the one before not yet taken the
 * channel is armed over this one, which is then missed like any sector not read. */
void cdfw_isr_sector(void)
{
	if (!PLAY->ready)
	{
		const uint8_t filled = cdfw.intake;
		PLAY->ready_status = hal_sector_status();
		cdfw.intake = cdfw.spare;
		cdfw.spare = filled;
		PLAY->ready = 1;
	}
	hal_sector_arm(cdfw_slot(cdfw.intake) + 12);
}

/* The position of the target while the drive goes to it (interface.md 4.2). */
static void show_target(uint32_t fad)
{
	uint32_t n;
	cdfw.report.fad = fad;
	cdfw.report.valid = 1;
	cdfw.report.index = 1;
	if (fad >= lead_out())
	{
		cdfw.report.track = LEAD_OUT_TRACK;
		cdfw.report.ctrl_adr = (uint8_t)(cdfw_toc(101) >> 24);
		return;
	}
	n = track_of(fad);
	cdfw.report.track = (uint8_t)n;
	cdfw.report.ctrl_adr = (uint8_t)(cdfw_toc(n - 1) >> 24);
}

/* A position report's Q (drive.md section 3). */
static void take_q(const uint8_t *r, int take_fad)
{
	cdfw.report.ctrl_adr = r[1];
	cdfw.report.track = r[2] == LEAD_OUT_TRACK ? LEAD_OUT_TRACK : (uint8_t)bcd(r[2]);
	cdfw.report.index = (uint8_t)bcd(r[3]);
	PLAY->rel = bcd(r[4]) * 4500 + bcd(r[5]) * 75 + bcd(r[6]);
	if (take_fad)
		cdfw.report.fad = bcd(r[8]) * 4500 + bcd(r[9]) * 75 + bcd(r[10]);
	cdfw.report.valid = 1;
}

/* A read from `from`: 06 goes to the frame before it on a data track (drive.md section 4). The decoder is locked
 * anew once the drive says it reads. */
static void begin_read(uint32_t from)
{
	const uint32_t n = track_of(from);
	stop_intake();
	PLAY->action = ACT_PLAY;
	PLAY->data = (uint8_t)data_track(n);
	PLAY->next = from;
	PLAY->arrived = 0;
	PLAY->reports = 0;
	/* The disc check reads at double speed whatever 04 set (auth.md). */
	cdfw_drive_send(CMD_PLAY, PLAY->data ? from - 1 : from, cdfw.auth.running ? 2 : speed_of(n));
}

static void seek_to(uint32_t fad, uint8_t action)
{
	stop_intake();
	PLAY->action = action;
	PLAY->settled = 0;
	PLAY->quiet = 0;
	PLAY->target = fad;
	PLAY->want_track = 0;
	cdfw_drive_send(CMD_SEEK, fad, speed_of(track_of(fad)));
}

/* A track and index: the full form for audio and for indexes above 1 (drive.md section 4). */
static void seek_index(uint32_t n, uint32_t index, uint8_t action)
{
	const uint32_t start = track_start(n);
	if (data_track(n) && index <= 1)
	{
		seek_to(start, action);
		return;
	}
	if (!index)
		index = 1;
	stop_intake();
	PLAY->action = action;
	PLAY->settled = 0;
	PLAY->quiet = 0;
	PLAY->target = start;
	PLAY->want_track = (uint8_t)(index > 1 ? n : 0);
	PLAY->want_index = (uint8_t)index;
	cdfw_drive_send_index(CMD_SEEK, start, index, track_end(n), n, speed_of(n));
}

void cdfw_play_reset(void)
{
	PLAY->start = 150;
	PLAY->end = 0xffffffffu;   /* the lead-out, whatever disc is in */
	PLAY->max = PLAY->count = 0;
}

void cdfw_play_abort(void)
{
	stop_intake();
	PLAY->action = ACT_NONE;
	PLAY->startup = 0;
	cdfw.report.flags = 0;
}

/* A file system request's end: the drive is paused where it is (files.md), with no PEND. */
void cdfw_play_end_internal(void)
{
	/* The status stays busy until the drive reports the pause: EFLS comes before it (files.md). */
	cdfw_play_pause();
	PLAY->quiet = 1;
}

/* The startup's seek to the disc's start: the status stays BUSY until the drive holds it (drive.md section 5). */
void cdfw_play_startup(void)
{
	show_target(150);
	PLAY->startup = 1;
	PLAY->count = 0;
	seek_to(150, ACT_SEEK);
}

/* The disc check's read of the header area (auth.md), outside the host's play range. */
void cdfw_play_read(uint32_t from)
{
	show_target(from);
	begin_read(from);
	PLAY->want_track = 0;
}

/* The disc check's special seek (auth.md step 7): the drive leaves the header read for it with no pause between,
 * and answers with report code 11. */
void cdfw_play_ring(uint32_t fad)
{
	stop_intake();
	PLAY->action = ACT_RING;
	cdfw_drive_send(CMD_RING_SEEK, fad, 2);
}

/* The check's end: the drive back to a pause at `fad`, with no PEND (auth.md, "Completion"). */
void cdfw_play_return(uint32_t fad)
{
	seek_to(fad, ACT_SEEK);
	PLAY->quiet = 1;
}

/* 10's position: bit 23 a FAD or, for the end, a count; else track and index (play.md, 0x10). */
static void do_play(const uint16_t cr[4])
{
	const uint32_t start = (uint32_t)(cr[0] & 0xff) << 16 | cr[1];
	const uint32_t end = (uint32_t)(cr[2] & 0xff) << 16 | cr[3];
	const uint8_t mode = (uint8_t)(cr[2] >> 8), repeat = mode & 0x7f;
	const uint32_t was = cdfw.report.fad;
	const int playing = PLAY->action == ACT_PLAY && PLAY->arrived;
	uint32_t from = PLAY->start, to = PLAY->end;
	uint8_t from_track = 0, from_index = 1;

	if (!start && !end)
	{
		from = 150;
		to = 0xffffffffu;
	}
	else
	{
		if (start != 0xffffff)
		{
			if (start & 0x800000)
				from = start & 0x7fffff;
			else
			{
				from_track = (uint8_t)clamp_track(start >> 8);
				from_index = (uint8_t)start;
				from = track_start(from_track);
			}
		}
		if (end != 0xffffff)
		{
			if (end & 0x800000)
				to = from + (end & 0x7fffff);
			else if ((end >> 8) > cdfw.drive.last_track)
				to = 0xffffffffu;
			else
				to = track_end(clamp_track(end >> 8));
		}
	}
	if (repeat <= ENDLESS)
	{
		PLAY->max = repeat;
		PLAY->count = 0;
	}
	else if (repeat != 0x7f)
		PLAY->count = 0;
	if (from < 150)
		from = 150;
	PLAY->start = from;
	PLAY->end = to;
	PLAY->retries = 0;
	cdfw.report.flags = PLAY->count;

	/* Mode bit 7: the pickup is not moved if it is inside the new range already. */
	if ((mode & 0x80) && playing)
	{
		if (was >= from && was < range_end())
			return;
		if (was < from)
		{
			cdfw_play_pause();
			return;
		}
	}
	cdfw.report.status = ST_BUSY;
	if (from >= lead_out() || from >= range_end())
	{
		/* An empty range: seek to the start, pause there, PEND. */
		PLAY->count = PLAY->max = 0;
		if (from > lead_out())
			from = lead_out();
		show_target(from);
		seek_to(from, ACT_SEEK);
		return;
	}
	show_target(from);
	begin_read(from);
	/* An index above 1 is found by the Q: the data begins where the drive shows it. */
	PLAY->want_track = (uint8_t)(from_track && from_index > 1 ? from_track : 0);
	PLAY->want_index = from_index;
}

static void do_seek(const uint16_t cr[4])
{
	const uint32_t to = (uint32_t)(cr[0] & 0xff) << 16 | cr[1];
	uint32_t fad;

	if (to == 0xffffff)
	{
		if (PLAY->action == ACT_STOPPED || PLAY->action == ACT_SCAN)
		{
			fad = PLAY->action == ACT_STOPPED ? 150 : cdfw.report.fad;
			cdfw.report.status = ST_BUSY;
			show_target(fad);
			seek_to(fad, ACT_SEEK);
		}
		else
			cdfw_play_pause();
		return;
	}
	cdfw.report.status = ST_BUSY;
	cdfw.report.flags = 0;
	if (!to)
	{
		stop_intake();
		PLAY->action = ACT_STOPPED;
		cdfw_drive_send(CMD_STOP, 0, 0);
		return;
	}
	if (to & 0x800000)
	{
		fad = to & 0x7fffff;
		if (fad < 150)
			fad = 150;
		if (fad > lead_out())
			fad = lead_out();
		show_target(fad);
		seek_to(fad, ACT_SEEK);
	}
	else
	{
		const uint32_t n = clamp_track(to >> 8);
		show_target(track_start(n));
		seek_index(n, to & 0xff, ACT_SEEK);
	}
}

static void send_scan(uint8_t direction, int settled)
{
	PLAY->action = ACT_SCAN;
	cdfw.report.flags = 0;
	cdfw_drive_send((uint8_t)(CMD_SCAN + direction), settled ? 1u << 16 : 0, speed_of(track_of(cdfw.report.fad)));
}

static void do_scan(const uint16_t cr[4])
{
	const uint8_t direction = (uint8_t)cr[0];
	PLAY->scan_direction = direction;
	if (PLAY->action == ACT_PLAY && PLAY->arrived)
	{
		stop_intake();
		cdfw.report.status = ST_BUSY;
		send_scan(direction, 0);
		return;
	}
	if (PLAY->action == ACT_STOPPED)
		show_target(150);
	cdfw.report.status = ST_SEEK;
	cdfw.report.flags = 0;
	seek_to(cdfw.report.fad, ACT_SCAN_SEEK);
}

static void run_request(const uint16_t cr[4])
{
	cdfw_fs_abort();
	switch (cr[0] >> 8)
	{
	case 0x10:
		do_play(cr);
		break;
	case 0x11:
		do_seek(cr);
		break;
	case 0x12:
		do_scan(cr);
		break;
	}
}

/* The host's pause: 11 ffffff, and 04 (interface.md). */
void cdfw_play_pause(void)
{
	const int reading = PLAY->action == ACT_PLAY && PLAY->arrived && PLAY->data;
	stop_intake();
	PLAY->action = ACT_PAUSE;
	PLAY->quiet = 0;
	PLAY->take_fad = (uint8_t)!reading;
	if (cdfw.report.status == ST_STANDBY && cdfw.report.fad != 0xffffff)
	{
		/* From standby: a seek to the kept position (play.md, 0x11). */
		cdfw.report.status = ST_BUSY;
		cdfw.report.flags = PLAY->count;
		PLAY->quiet = 0;
		seek_to(cdfw.report.fad, ACT_SEEK);
		return;
	}
	cdfw.report.status = ST_BUSY;
	cdfw.report.flags = PLAY->count;
	cdfw_drive_send(CMD_PAUSE, 0, speed_of(track_of(cdfw.report.fad)));
}

/* 04's drive part: a drive that moves or holds is paused where it is. */
void cdfw_play_initialize(void)
{
	const uint8_t status = cdfw.report.status;
	if (status != ST_BUSY && status != ST_OPEN && status != ST_NODISC && status != ST_FATAL && cdfw.drive.disc_known)
		cdfw_play_pause();
}

static int internal(void)
{
	return cdfw.auth.running || cdfw.fs.request != FS_NONE;
}

/* Each pause starts the standby time, anything else stops it; at its end the drive is put in standby with the
 * position kept (play.md section 10, drive.md "Standby timer"). */
void cdfw_standby_step(int ticked)
{
	if (cdfw.report.status != ST_PAUSE || PLAY->action != ACT_NONE || internal())
	{
		cdfw.standby_left = 0;
		return;
	}
	if (!cdfw.standby_left)
	{
		cdfw.standby_left = (uint32_t)cdfw.standby * HAL_TICKS_PER_SECOND + 1;   /* the tick under way is not a whole one */
		return;
	}
	if (ticked && !--cdfw.standby_left)
	{
		PLAY->action = ACT_STANDBY;
		cdfw.report.status = ST_BUSY;   /* one report before STANDBY */
		cdfw_drive_send(CMD_STANDBY, 0, 0);
	}
}

/* 02 or 20 before the drive has been told of a 10 or 11 loses the request: status BUSY stays until the next one
 * (play.md section 11). */
void cdfw_play_lose(void)
{
	const uint32_t was = hal_irq_off();
	if (cdfw.drive.command_pending && !PLAY->startup && (PLAY->action == ACT_SEEK || PLAY->action == ACT_PLAY))
	{
		cdfw.drive.command_pending = 0;
		PLAY->action = ACT_NONE;
		cdfw.report = PLAY->before;
		cdfw.report.status = ST_BUSY;
	}
	hal_irq_restore(was);
}

static int ready(void)
{
	return cdfw.drive.disc_known && !PLAY->startup;
}

/* 05, 10, 11, 12: answered with BUSY over the old flags and position, then carried out. */
void cdfw_play_command(const uint16_t cr[4])
{
	const uint8_t code = (uint8_t)(cr[0] >> 8);
	const uint8_t status = cdfw.report.status;
	uint16_t words[4];
	int i;

	if (code == 0x10 || code == 0x11)
		PLAY->before = cdfw.report;   /* given back if 02 or 20 loses the request (section 11) */
	if (code == 0x10)
	{
		const uint32_t start = (uint32_t)(cr[0] & 0xff) << 16 | cr[1];
		const uint32_t end = (uint32_t)(cr[2] & 0xff) << 16 | cr[3];
		if (start && end && start != 0xffffff && end != 0xffffff && ((start ^ end) & 0x800000))
		{
			cdfw_reject();
			return;
		}
	}
	else if (code == 0x12 && (cr[0] & 0xff) > 1)
	{
		cdfw_reject();
		return;
	}
	cdfw_report_words(words, ST_BUSY);
	if (code == 0x05 && cdfw.auth.running)
	{
		words[0] = ST_BUSY << 8 | 0xff;
		words[1] = words[2] = words[3] = 0xffff;
	}
	cdfw_answer(words);
	/* Before the drive's first report the request is dropped (play.md section 5). */
	if (!cdfw.drive.reported || status == ST_FATAL)
		return;
	if (code == 0x05)
	{
		if (status == ST_OPEN)
			return;
		cdfw_auth_cut();
		cdfw_fs_abort();
		stop_intake();
		PLAY->action = ACT_TRAY;
		PLAY->kept_valid = 0;
		cdfw_position_lost(ST_BUSY);
		cdfw_drive_send(CMD_TRAY, 0, 0);
		return;
	}
	if (status == ST_NODISC)
	{
		PLAY->action = ACT_TRAY;
		cdfw_position_lost(ST_BUSY);
		cdfw_drive_send(CMD_TRAY, 0, 0);
		return;
	}
	if (status == ST_OPEN || !ready())
	{
		/* Kept until the disc's start is reached; the last one wins. */
		for (i = 0; i < 4; i++)
			PLAY->kept[i] = cr[i];
		PLAY->kept_valid = 1;
		if (status == ST_OPEN)
		{
			cdfw_position_lost(ST_BUSY);
			cdfw_drive_send(CMD_STANDBY_READ_TOC, 1u << 16, 2);
		}
		return;
	}
	run_request(cr);
}

/* A seek's end. */
static void arrived(const uint8_t *r)
{
	take_q(r, 1);
	if (PLAY->action == ACT_SCAN_SEEK)
	{
		if (outside_range(cdfw.report.fad))
		{
			PLAY->action = ACT_NONE;
			cdfw.report.status = ST_PAUSE;
			hal_hirq(HIRQ_PEND);
			return;
		}
		send_scan(PLAY->scan_direction, 1);
		return;
	}
	PLAY->action = ACT_NONE;
	cdfw.report.status = ST_PAUSE;
	cdfw.report.flags = PLAY->count;
	if (!PLAY->quiet)
		pause_pend();
	PLAY->quiet = 0;
	if (PLAY->startup)
	{
		PLAY->startup = 0;
		if (PLAY->kept_valid)
		{
			PLAY->kept_valid = 0;
			run_request(PLAY->kept);
		}
	}
}

static void read_error(void)
{
	if (cdfw_auth_read_failed())
		return;
	cdfw_fs_abort();
	stop_intake();
	PLAY->action = ACT_ERROR;
	cdfw.report.flags = 0;
	cdfw_position_lost(ST_ERROR);
	cdfw_drive_send(CMD_PAUSE, 0, 2);
}

/* Reads again from the sector still needed, `back` frames earlier still; the status shows 8. */
static void read_again(uint32_t back)
{
	const uint32_t need = PLAY->next;
	begin_read(need > back ? need - back : need);
	PLAY->next = need;
	cdfw.report.status = ST_RETRY;
}

/* The range is played: 08, then the next pass or the pause when the drive stops. */
static void range_done(void)
{
	stop_intake();
	PLAY->action = ACT_END;
	cdfw.report.status = ST_BUSY;
	cdfw.report.fad = range_end();
	/* Audio's PEND comes with the end, a data read's with the pause (play.md, 0x10). */
	if (!PLAY->data && !repeats_left())
	{
		cdfw_periodic();
		hal_hirq(HIRQ_PEND);
	}
	cdfw_drive_send(CMD_PAUSE, 0, speed_of(track_of(PLAY->start)));
}

static void full(void)
{
	stop_intake();
	PLAY->action = ACT_FULL;
	cdfw_drive_send(CMD_PAUSE, 0, 2);
}

/* A play's position reports (status code 3). */
static void playing(const uint8_t *r)
{
	if (!PLAY->reading)
	{
		PLAY->reading = 1;
		if (PLAY->data)
		{
			(void)hal_header_seen();   /* a pulse from before this read */
			hal_decoder_mode(2);
			PLAY->locking = 1;
			PLAY->headers = 0;
		}
	}
	if (PLAY->at_end)
	{
		range_done();
		return;
	}
	if (r[0] & 0x04)
	{
		take_q(r, !PLAY->data);
		if (PLAY->want_track && cdfw.report.track >= PLAY->want_track && cdfw.report.index >= PLAY->want_index)
		{
			PLAY->want_track = 0;
			PLAY->next = bcd(r[8]) * 4500 + bcd(r[9]) * 75 + bcd(r[10]) + 1;
		}
		/* Into the pregap of a track of the other kind: the play goes on from that track's start. */
		if (PLAY->arrived && !cdfw.report.index && cdfw.report.track >= cdfw.drive.first_track
		    && cdfw.report.track <= cdfw.drive.last_track && data_track(cdfw.report.track) != PLAY->data)
		{
			const uint32_t start = track_start(cdfw.report.track);
			if (internal() || start < range_end())
				begin_read(start);
			else
				range_done();
			return;
		}
	}
	else if (!PLAY->data)
		cdfw.report.fad++;
	if (!PLAY->data)
	{
		if (cdfw.report.fad >= PLAY->next)
		{
			PLAY->arrived = 1;
			cdfw.report.status = ST_PLAY;
			cdfw.report.flags = PLAY->count;
			if (!internal() && cdfw.report.fad + 1 >= range_end())
				range_done();
		}
	}
	else if (PLAY->arrived)
		cdfw.report.fad = PLAY->next;
	if (PLAY->action == ACT_PLAY && !PLAY->arrived && ++PLAY->reports >= LIMIT_REPORTS)
		read_error();
}

/* The 11 bytes of a good report while the disc is known (drive.md sections 6 and 7). */
void cdfw_play_report(const uint8_t *r)
{
	const uint8_t code = r[0] >> 4;

	if (code == 1)
	{
		if (PLAY->action == ACT_STOPPED)
			cdfw_position_lost(ST_STANDBY);
		else if (PLAY->action == ACT_STANDBY)
		{
			PLAY->action = ACT_NONE;
			cdfw.report.status = ST_STANDBY;
		}
		else if (cdfw.report.status == ST_PAUSE || cdfw.report.status == ST_PLAY || cdfw.report.status == ST_SEEK
		         || cdfw.report.status == ST_SCAN)
		{
			cdfw_play_abort();
			cdfw_auth_abort();
			cdfw_position_lost(ST_FATAL);
		}
		return;
	}
	if (code == 2)
	{
		if ((PLAY->action == ACT_SEEK && !PLAY->startup) || (PLAY->action == ACT_PLAY && !PLAY->arrived
		    && cdfw.report.status != ST_RETRY))
			cdfw.report.status = ST_SEEK;
		return;
	}
	if (code == 3)
	{
		if (PLAY->action == ACT_PLAY)
			playing(r);
		return;
	}
	if (code == 5 && PLAY->action == ACT_SCAN)
	{
		cdfw.report.status = ST_SCAN;
		if (r[0] & 0x04)
			take_q(r, 1);
		if (outside_range(cdfw.report.fad))
		{
			PLAY->action = ACT_PAUSE;
			PLAY->take_fad = 0;
			cdfw_drive_send(CMD_PAUSE, 0, 2);
		}
		return;
	}
	if (code == 11 && PLAY->action == ACT_RING)
	{
		PLAY->action = ACT_NONE;
		cdfw_auth_ring();
		return;
	}
	if (code != 4 || !(r[0] & 0x04))
		return;
	switch (PLAY->action)
	{
	case ACT_SEEK:
	case ACT_SCAN_SEEK:
		/* The first paused report settles the seek; the next at the target is the position held. */
		if (!PLAY->settled)
		{
			PLAY->settled = 1;
			return;
		}
		if (PLAY->want_track ? bcd(r[2]) >= PLAY->want_track && bcd(r[3]) >= PLAY->want_index
		                     : r[2] == LEAD_OUT_TRACK
		                       || bcd(r[8]) * 4500 + bcd(r[9]) * 75 + bcd(r[10]) >= PLAY->target)
			arrived(r);
		break;
	case ACT_END:
		if (repeats_left())
		{
			if (PLAY->count < COUNT_SHOWN)
				PLAY->count++;
			cdfw.report.flags = PLAY->count;
			cdfw.report.status = ST_BUSY;
			show_target(PLAY->start);
			begin_read(PLAY->start);
			break;
		}
		PLAY->action = ACT_NONE;
		cdfw.report.status = ST_PAUSE;
		/* A data play's pause keeps bit 7 (play.md section 1). */
		cdfw.report.flags = (uint8_t)((PLAY->data ? 0x80 : 0) | PLAY->count);
		/* The frame after the last one played, in the track it belongs to. */
		show_target(range_end());
		if (PLAY->data)
			hal_hirq(HIRQ_PEND);
		break;
	case ACT_PAUSE:
		PLAY->action = ACT_NONE;
		take_q(r, PLAY->take_fad);
		cdfw.report.status = ST_PAUSE;
		if (!PLAY->quiet)
			pause_pend();
		PLAY->quiet = 0;
		break;
	case ACT_FULL:
		cdfw.report.status = ST_PAUSE;
		cdfw.report.flags = PLAY->count;
		break;
	}
}

/* A sector the channel moved into slot `filled` (drive.md section 8), with the decoder's status. */
static void take_sector(uint8_t filled, uint8_t status)
{
	uint8_t *s = cdfw_slot(filled);
	const uint32_t fad = cdfw_header_fad(s);
	uint8_t mask = 0x20;
	int form2 = 0, bad, host;

	if (fad < PLAY->next)
		return;
	if (fad > PLAY->next)
	{
		if (cdfw_auth_read_failed())
			return;
		if (PLAY->retries >= LIMIT_MISSING)
			read_error();
		else
			read_again(++PLAY->retries - 1u);
		return;
	}
	if (s[15] == 1)
		mask = 0x21;
	else if (s[15] == 2 && !(cdfw.init_flags & 0x04))
	{
		form2 = (s[18] & 0x20) != 0;
		mask = form2 ? 0x24 : 0x22;
		/* A form 2 sector with no EDC says nothing with that bit. */
		if (form2 && !(s[2348] | s[2349] | s[2350] | s[2351]))
			mask = 0x20;
	}
	bad = (status & mask) != 0;
	if (s[15] == 2 && !(cdfw.init_flags & 0x04)
	    && (s[16] != s[20] || s[17] != s[21] || s[18] != s[22] || s[19] != s[23]))
		bad = 1;
	if (bad && !(form2 && !(cdfw.init_flags & 0x08)))
	{
		const uint8_t retry = cdfw.retry;
		if ((retry & 0x80) || PLAY->retries < (retry & 0x0f))
		{
			if (PLAY->retries < 0xff)
				PLAY->retries++;
			read_again(0);
			return;
		}
		if (!(retry & 0x40))
		{
			read_error();
			return;
		}
	}
	if (!cdfw.auth.running && !cdfw.free_count)
	{
		/* The host's puts took the room. */
		full();
		return;
	}
	PLAY->retries = 0;
	PLAY->next++;
	PLAY->arrived = 1;
	cdfw.report.status = ST_PLAY;
	cdfw.report.flags = (uint8_t)(0x80 | PLAY->count);
	cdfw.report.fad = PLAY->next;
	if (cdfw.auth.running)
	{
		hal_hirq(HIRQ_CSCT);
		cdfw.last_dest = cdfw.auth.part;   /* 32 answers the check's partition (auth.md, step 3) */
		cdfw_auth_sector(s);
		return;
	}
	/* Whether this read is the host's play, before the file system takes the sector. */
	host = !internal();
	if (!cdfw.auth.gate)
		/* Before the disc's check every sector is dropped and the connection cleared (buffer.md). */
		cdfw.drive_conn = NONE;
	else
	{
		const int part = cdfw_route(cdfw.drive_conn, s);
		cdfw.last_dest = NONE;
		if (part >= 0)
		{
			cdfw.spare = cdfw_alloc();   /* a free slot takes the filed one's place */
			cdfw.last_dest = (uint8_t)part;
			cdfw_append((uint8_t)part, filled);
			cdfw_fs_delivered((uint8_t)part);
		}
	}
	hal_hirq(HIRQ_CSCT);   /* after BFUL (buffer.md, "The full buffer") */
	if (PLAY->action != ACT_PLAY)
		return;
	if (host && PLAY->next >= range_end())
	{
		/* The end is found as the drive passes it, a sector period on: until then the status is still PLAY, and the
		 * PEND that follows the pause comes about as late as the console's (play.md 0x10; cd_wait on the console,
		 * 12,461 FRT ticks after the last CSCT). */
		hal_sector_stop();
		PLAY->at_end = 1;
	}
	else if (!cdfw.free_count)
		full();
}

/* One turn of the main loop: the lock, the channel, and the read that waits for room. */
void cdfw_play_step(void)
{
	if (PLAY->action == ACT_FULL && cdfw.report.status == ST_PAUSE && cdfw.free_count)
	{
		cdfw.report.status = ST_BUSY;
		begin_read(PLAY->next);
		return;
	}
	if (!PLAY->reading || !PLAY->data)
		return;
	if (PLAY->locking)
	{
		/* The two sectors of the lock are not taken. */
		if (hal_header_seen() && ++PLAY->headers == 2)
		{
			PLAY->locking = 0;
			hal_sector_arm(cdfw_slot(cdfw.intake) + 12);   /* from the header on */
		}
		return;
	}
	if (PLAY->ready)
	{
		/* The slot taken is the spare: nothing else moves into it while the next sector moves into the intake. */
		take_sector(cdfw.spare, PLAY->ready_status);
		PLAY->ready = 0;
	}
}
