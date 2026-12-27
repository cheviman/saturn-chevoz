/*
 * Name:         drive.c
 * Description:  The drive link (spec/cdblock/drive.md sections 1-3) and the drive's startup (section 5): the TOC of
 *               a disc of one session and the seek to its start. It keeps the cached report and raises the
 *               periodic one (#180).
 *               The host's requests and the sectors are in play.c.
 *               Not here: discs of several sessions.
 * Version:      0.1.0
 * Created:      26-12-2026
 * Modified:     26-12-2026
 * Author:       Sebastian Toyos
 */
#include "cdfw.h"

#define LINK_BYTES 13
#define CMD_READ_TOC 0x03
#define SEEN_A0 1
#define SEEN_A1 2
#define SEEN_A2 4
#define START_FAD 150

static uint32_t bcd(uint8_t b)
{
	return (uint32_t)(b >> 4) * 10 + (b & 0x0f);
}

/* The host's TOC (02): 99 tracks, then A0, A1 and A2, a longword each, control/ADR in the top byte. All ones
 * where there is no track (spec/cdblock/play.md, 0x02). */
/* Null for an index outside the table. */
static uint8_t *toc_entry(uint32_t i)
{
	return i < TOC_WORDS / 2 ? hal_dram() + DRAM_TOC + i * 4 : 0;
}

/* The entry's longword; all ones, as where there is no track, for an index outside the table. */
static uint32_t toc_get(uint32_t i)
{
	const uint8_t *e = toc_entry(i);
	return e ? (uint32_t)e[0] << 24 | (uint32_t)e[1] << 16 | (uint32_t)e[2] << 8 | e[3] : 0xffffffffu;
}

uint32_t cdfw_toc(uint32_t i)
{
	return toc_get(i);
}

static void toc_set(uint32_t i, uint8_t ctrl_adr, uint32_t value)
{
	uint8_t *e = toc_entry(i);
	if (!e)
		return;
	e[0] = ctrl_adr;
	e[1] = (uint8_t)(value >> 16);
	e[2] = (uint8_t)(value >> 8);
	e[3] = (uint8_t)value;
}

/* The TOC and the disc being known are one thing: 02 and 03 read the table only while disc_known says it is
 * whole, so it is forgotten here and nowhere else. */
static void forget_toc(void)
{
	cdfw_drive *d = &cdfw.drive;
	uint32_t i;
	for (i = 0; i < 102 * 4; i++)
		hal_dram()[DRAM_TOC + i] = 0xff;
	d->disc_known = 0;
	d->seen = 0;
	d->first_track = d->last_track = 0;
	for (i = 0; i < 4; i++)
		d->tracks_seen[i] = 0;
}

/* A track number as the lead-in carries it: BCD, 01 to 99; 0 for anything else. */
static uint32_t track_number(uint8_t b)
{
	return (b >> 4) <= 9 && (b & 0x0f) <= 9 ? bcd(b) : 0;
}

/* The frame's handlers read the command: it is written with them held off. */
static void set_command(uint8_t code, uint32_t value, uint8_t speed)
{
	cdfw_drive *d = &cdfw.drive;
	int i;
	for (i = 0; i < 11; i++)
		d->command[i] = 0;
	d->command[0] = code;
	d->command[1] = (uint8_t)(value >> 16);
	d->command[2] = (uint8_t)(value >> 8);
	d->command[3] = (uint8_t)value;
	d->command[10] = speed;
	d->command_pending = 1;
}

void cdfw_drive_send(uint8_t code, uint32_t value, uint8_t speed)
{
	const uint32_t was = hal_irq_off();
	set_command(code, value, speed);
	hal_irq_restore(was);
}

/* The full form of a track and index target (drive.md section 4). */
void cdfw_drive_send_index(uint8_t code, uint32_t start, uint32_t index, uint32_t next_start, uint32_t track,
                           uint8_t speed)
{
	cdfw_drive *d = &cdfw.drive;
	const uint32_t was = hal_irq_off();
	set_command(code, start, speed);
	d->command[4] = (uint8_t)index;
	d->command[5] = (uint8_t)(next_start >> 16);
	d->command[6] = (uint8_t)(next_start >> 8);
	d->command[7] = (uint8_t)next_start;
	d->command[8] = (uint8_t)track;
	hal_irq_restore(was);
}

static void read_toc(void)
{
	forget_toc();
	cdfw.drive.toc_reading = 1;
	/* 03's byte 1 is the session (drive.md section 4). */
	cdfw_drive_send(CMD_READ_TOC, 1u << 16, 2);
}

void cdfw_drive_init(void)
{
	cdfw_drive *d = &cdfw.drive;
	d->at = d->got = d->in_frame = d->sending = d->command_pending = d->ready = 0;
	d->reported = d->toc_reading = 0;
	d->info = 0xff;
	forget_toc();
}

/* One TOC entry of the lead-in (drive.md, "Reading the TOC"). */
static void toc_report(const uint8_t *r)
{
	cdfw_drive *d = &cdfw.drive;
	const uint8_t point = r[3];
	const uint32_t fad = bcd(r[8]) * 4500 + bcd(r[9]) * 75 + bcd(r[10]);
	uint32_t n;

	d->info = r[7];
	if ((r[1] & 0x0f) != 1)
		return;
	if ((point == 0xa0 || point == 0xa1) && !track_number(r[8]))
		return;
	if (point == 0xa0)
	{
		d->first_track = (uint8_t)track_number(r[8]);
		/* The first track's number in the longword's second byte, the disc type in its third (play.md, 0x02). */
		toc_set(99, r[1], (uint32_t)d->first_track << 16 | (uint32_t)r[9] << 8);
		d->seen |= SEEN_A0;
	}
	else if (point == 0xa1)
	{
		d->last_track = (uint8_t)track_number(r[8]);
		toc_set(100, r[1], (uint32_t)d->last_track << 16);
		d->seen |= SEEN_A1;
	}
	else if (point == 0xa2)
	{
		toc_set(101, r[1], fad);
		d->seen |= SEEN_A2;
	}
	else
	{
		n = track_number(point);
		if (!n)
			return;
		toc_set(n - 1, r[1], fad);
		d->tracks_seen[n >> 5] |= 1u << (n & 31);
	}
	if (d->seen != (SEEN_A0 | SEEN_A1 | SEEN_A2) || d->last_track < d->first_track)
		return;
	for (n = d->first_track; n <= d->last_track; n++)
		if (!(d->tracks_seen[n >> 5] & (1u << (n & 31))))
			return;
	/* Complete: seek to the disc's start. */
	d->toc_reading = 0;
	d->disc_known = 1;
	cdfw_play_startup();
}

/* 03 (play.md): the whole disc for session 0, session 1's first track and start, all ones for any other or with
 * no disc. This firmware reads one session. */
void cdfw_session_info(const uint16_t cr[4])
{
	const cdfw_drive *d = &cdfw.drive;
	const uint8_t status = cdfw.report.status, session = (uint8_t)cr[0];
	uint16_t out[4] = { 0, 0, 0xffff, 0xffff };
	uint32_t fad;

	if ((!d->disc_known || cdfw.play.startup) && status != ST_OPEN && status != ST_NODISC)
	{
		cdfw_wait();
		return;
	}
	out[0] = (uint16_t)(status << 8);
	if (d->disc_known && session <= 1)
	{
		fad = toc_get(session ? d->first_track - 1u : 101) & 0xffffff;
		if (session)
		{
			out[2] = (uint16_t)((uint32_t)d->first_track << 8 | (((fad - START_FAD) >> 16) & 0xff));
			out[3] = (uint16_t)(fad - START_FAD);
		}
		else
		{
			out[2] = (uint16_t)(1u << 8 | ((fad >> 16) & 0xff));
			out[3] = (uint16_t)fad;
		}
	}
	cdfw_answer(out);
}

static void disc_gone(void)
{
	cdfw_drive *d = &cdfw.drive;
	/* DCHG when the disc goes away or a request finds none; EFLS with it after 05, a report later when the tray is
	 * opened by hand (play.md section 4). */
	if (cdfw.report.status != ST_OPEN && (d->disc_known || cdfw.play.action == ACT_TRAY))
	{
		if (cdfw.play.action == ACT_TRAY)
			hal_hirq(HIRQ_DCHG | HIRQ_EFLS);
		else
		{
			hal_hirq(HIRQ_DCHG);
			cdfw.play.efls_next = 1;
		}
	}
	else if (cdfw.play.efls_next)
	{
		cdfw.play.efls_next = 0;
		hal_hirq(HIRQ_EFLS);
	}
	cdfw_play_abort();
	cdfw_auth_abort();
	cdfw_fs_forget();
	forget_toc();
	d->toc_reading = 0;
	d->command_pending = 0;
	cdfw_position_lost(ST_OPEN);
}

/* A drive that holds a disc and moves over it or pauses on it (drive.md section 3). */
static int moving(void)
{
	const uint8_t s = cdfw.report.status;
	return s == ST_PAUSE || s == ST_STANDBY || s == ST_PLAY || s == ST_SEEK || s == ST_SCAN || s == ST_RETRY
	       || s == ST_ERROR;
}

void cdfw_drive_report(const uint8_t *r)
{
	cdfw_drive *d = &cdfw.drive;
	const uint8_t code = r[0] >> 4, low = r[0] & 0x0f;
	const int first = !d->reported;

	d->reported = 1;
	if (code == 8)
	{
		/* Tray or disc (drive.md section 3). */
		if (low >= 8 || (low == 3 && moving()))
		{
			cdfw_play_abort();
			cdfw_auth_abort();
			cdfw_position_lost(ST_FATAL);
		}
		else if (low == 3)
		{
			cdfw_play_abort();
			cdfw_fs_forget();
			d->toc_reading = 0;
			forget_toc();
			cdfw_position_lost(ST_NODISC);
		}
		else if (low == 1 && first)
			cdfw_position_lost(ST_BUSY);
		else if (low != 2)
			disc_gone();
	}
	else if (cdfw.report.status == ST_FATAL)
		return;
	else if (first || cdfw.report.status == ST_OPEN || cdfw.report.status == ST_NODISC
	         || (!d->disc_known && !d->toc_reading && !d->command_pending))
	{
		/* A disc to read: the first report, or the tray closed. */
		cdfw_position_lost(ST_BUSY);
		read_toc();
	}
	else if (d->toc_reading)
	{
		if (code == 0 && (r[0] & 0x04) && r[2] == 0)
			toc_report(r);
	}
	else if (!d->command_pending)
		/* A report from before the command still to be sent says nothing of it. */
		cdfw_play_report(r);
}

/* 11 bytes and their inverted sum (drive.md section 2). */
static void frame_end(void)
{
	cdfw_drive *d = &cdfw.drive;
	const int good = (uint8_t)~d->rx_sum == d->frame[11];
	const int carried = d->sending;
	int i;
	d->in_frame = 0;
	/* The drive's last byte other than 00 has the command sent again, unless another was decided since. */
	if (carried && d->frame[12] != 0 && !d->command_pending)
	{
		for (i = 0; i < 11; i++)
			d->command[i] = d->out[i];
		d->command_pending = 1;
	}
	d->sending = 0;
	if (!good)
		return;
	/* The report of the frame that carries a command is from before it: its status byte is left out. */
	for (i = 0; i < 11; i++)
		d->report[i] = d->frame[i];
	d->ready = (uint8_t)(carried ? 2 : 1);
}

/* Each strobe starts one transfer; the byte of the transfer before is collected then, the frame's last when it
 * ends (drive.md sections 1 and 2). */
void cdfw_isr_byte(void)
{
	cdfw_drive *d = &cdfw.drive;
	uint8_t byte;
	if (!hal_link_received(&byte) || !d->in_frame || d->got >= LINK_BYTES)
		return;
	/* The checksum is summed as the bytes pass: the strobe that answers it has no time for a loop. */
	if (d->got < 11)
		d->rx_sum = (uint8_t)(d->rx_sum + byte);
	d->frame[d->got++] = byte;
	if (d->got == LINK_BYTES)
		frame_end();
}

void cdfw_isr_strobe(void)
{
	cdfw_drive *d = &cdfw.drive;
	uint8_t byte;

	if (!hal_link_strobe())
		return;
	if (hal_link_first())
	{
		/* The byte first, the bookkeeping after: the margin over a byte's time is some 40 us (drive.md section 1). */
		hal_link_send(d->command_pending ? d->command[0] : 0);
		/* A frame cut short (a strobe not answered in time) reached the drive with no checksum: its command goes
		 * again, after this one. */
		if (d->in_frame && d->sending && !d->command_pending)
		{
			int i;
			for (i = 0; i < 11; i++)
				d->command[i] = d->out[i];
			d->command_pending = 2;   /* from the next frame: this one's first byte is out */
		}
		d->at = 1;
		d->got = 0;
		d->tx_sum = 0;
		d->rx_sum = 0;
		d->in_frame = 1;
		/* The frame takes the command as it is now: one decided while the frame runs goes in the next. */
		d->sending = d->command_pending == 1;
		if (d->sending)
		{
			int i;
			for (i = 0; i < 11; i++)
				d->out[i] = d->command[i];
			d->command_pending = 0;
		}
		else if (d->command_pending)
			d->command_pending = 1;
		if (d->sending)
			d->tx_sum = d->out[0];
		return;
	}
	if (!d->in_frame || d->at >= LINK_BYTES)
	{
		hal_link_send(0);
		return;
	}
	/* A byte takes 160 us of the 200 us between strobes, and one still shifting at the next is lost, with the whole
	 * command when it is the checksum: it and the answer are ready, not computed here. */
	if (d->at < 11)
	{
		byte = d->sending ? d->out[d->at] : 0;
		d->tx_sum = (uint8_t)(d->tx_sum + byte);
	}
	else if (d->at == 11)
		byte = (uint8_t)~d->tx_sum;
	else
		byte = (uint8_t)~d->rx_sum == d->frame[11] ? 0 : 1;
	hal_link_send(byte);
	d->at++;
}

void cdfw_drive_poll(void)
{
	cdfw_drive *d = &cdfw.drive;
	uint8_t report[11];
	uint32_t was;
	int ready, i;

	hal_events();
	was = hal_irq_off();
	ready = d->ready;
	d->ready = 0;
	for (i = 0; i < 11; i++)
		report[i] = d->report[i];
	hal_irq_restore(was);
	if (!ready)
		return;
	if (ready != 2)
		cdfw_drive_report(report);
	cdfw_periodic();
}
