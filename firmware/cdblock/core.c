/*
 * Name:         core.c
 * Description:  Boot, the command handshake, the status report and the commands of spec/cdblock/interface.md
 *               (00 01 04 FF; 06 is in transfer.c), and the main loop (#180).
 * Version:      0.1.1
 * Created:      26-12-2026
 * Modified:     31-12-2026 (0.1.1: #380, the standby time and the disc check's 20 s limit)
 * Author:       Sebastian Toyos
 */
#include "cdfw.h"

cdfw_state cdfw;

/* The CD block version 01 answers: this firmware chooses its own (interface.md, 01) and gives the figure of the one
 * the specification follows. //? Which value the BIOS and games need. */
#define VERSION 0x0001

/* The words of the cached report under the status byte (interface.md, 4.2): all 0xff with no position. */
void cdfw_report_words(uint16_t cr[4], uint8_t status_byte)
{
	const cdfw_report *r = &cdfw.report;
	if (!r->valid)
	{
		cr[0] = (uint16_t)(status_byte << 8 | 0xff);
		cr[1] = cr[2] = cr[3] = 0xffff;
		return;
	}
	cr[0] = (uint16_t)(status_byte << 8 | r->flags);
	cr[1] = (uint16_t)(r->ctrl_adr << 8 | r->track);
	cr[2] = (uint16_t)(r->index << 8 | ((r->fad >> 16) & 0xff));
	cr[3] = (uint16_t)r->fad;
}

void cdfw_answer(const uint16_t cr[4])
{
	hal_respond(cr);
	hal_hirq(HIRQ_CMOK);
}

void cdfw_answer_status(uint8_t status_bits)
{
	uint16_t cr[4];
	cdfw_report_words(cr, (uint8_t)(cdfw.report.status | status_bits));
	cdfw_answer(cr);
}

void cdfw_reject(void)
{
	uint16_t cr[4];
	cdfw_report_words(cr, ST_REJECT);
	cdfw_answer(cr);
}

void cdfw_wait(void)
{
	cdfw_answer_status(ST_WAIT);
}

/* After each report the drive sends (interface.md, 4.3): CR1-CR4 once the host has read CR4, SCDQ always. */
void cdfw_periodic(void)
{
	uint16_t cr[4];
	if (hal_response_read())
	{
		cdfw_report_words(cr, (uint8_t)(cdfw.report.status | ST_PERIODIC));
		if (cdfw.auth.running)
		{
			/* A disc check: busy, no position (auth.md, "The busy rule"). */
			cr[0] = ST_PERIODIC << 8 | 0xff;
			cr[1] = cr[2] = cr[3] = 0xffff;
		}
		hal_respond(cr);
	}
	hal_hirq(HIRQ_SCDQ);
}

void cdfw_position_lost(uint8_t status)
{
	cdfw.report.status = status;
	cdfw.report.valid = 0;
}

static void reset_settings(void)
{
	cdfw.init_flags = 0;
	cdfw.standby = 180;
	cdfw.ecc = 0;
	cdfw.retry = 0;
}

/* 04 (interface.md): the settings, with bit 0 and not bit 7 the software reset, and the drive paused. */
static void initialize(const uint16_t cr[4])
{
	const uint8_t flags = (uint8_t)cr[0];
	const int reset = (flags & 0x01) && !(flags & 0x80);
	uint16_t words[4];
	if (!(flags & 0x80))
		cdfw.init_flags = flags;
	if (cr[1] != 0xffff)
		cdfw.standby = cr[1] ? cr[1] : 180;
	if ((cr[3] >> 8) != 0xff)
		cdfw.ecc = (uint8_t)(cr[3] >> 8);
	if ((cr[3] & 0xff) != 0xff)
		cdfw.retry = (uint8_t)cr[3];
	cdfw_report_words(words, ST_BUSY);
	cdfw_answer(words);
	if (reset)
	{
		cdfw_xfer_close();
		cdfw_buffer_reset();
		cdfw.pending.command = cdfw.pending.connect = 0;
		reset_settings();
		cdfw_fs_abort();
		cdfw_play_reset();
		/* CMOK is in these flags: not while a command sent during the reset still has no answer. */
		hal_hirq((uint16_t)(hal_command_pending() ? HIRQ_INIT_RESET & ~0x0001 : HIRQ_INIT_RESET));
	}
	cdfw_play_initialize();
}

/* FF (interface.md): raw words, no status. We run no startup checks and sum no program, so subcode 1 answers the
 * values of a board that passed them with no MPEG card. */
static void diagnostics(const uint16_t cr[4])
{
	uint16_t out[4] = { 0, 0, 0, 0 };
	if ((cr[0] & 0xff) == 0)
	{
		out[0] = out[2] = cr[2];
		out[1] = out[3] = cr[3];
	}
	else if ((cr[0] & 0xff) == 1)
		out[1] = 0x00f0;
	cdfw_answer(out);
}

static void command(const uint16_t cr[4])
{
	const uint8_t code = (uint8_t)(cr[0] >> 8);
	if (cdfw.auth.running && code != 0x05)
	{
		static const uint16_t busy[4] = { 0xffff, 0xffff, 0xffff, 0xffff };
		cdfw_answer(busy);
		return;
	}
	switch (code)
	{
	case 0x00:
		cdfw_answer_status(0);
		break;
	case 0x01:
	{
		uint16_t out[4];
		out[0] = (uint16_t)(cdfw.report.status << 8);
		out[1] = VERSION;
		out[2] = 0;
		out[3] = (uint16_t)(cdfw.drive.info << 8);
		cdfw_answer(out);
		break;
	}
	case 0x04:
		initialize(cr);
		break;
	case 0xff:
		diagnostics(cr);
		break;
	case 0x02:
	case 0x06:
	case 0x20:
	case 0x61: case 0x62: case 0x63: case 0x64: case 0x65: case 0x66: case 0x67:
		cdfw_data_command(cr);
		break;
	case 0x30: case 0x31: case 0x32:
	case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47: case 0x48:
	case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56:
	case 0x60:
		cdfw_selector_command(cr);
		break;
	case 0x03:
		cdfw_session_info(cr);
		break;
	case 0x05: case 0x10: case 0x11: case 0x12:
		cdfw_play_command(cr);
		break;
	case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75:
		cdfw_fs_command(cr);
		break;
	case 0xe0: case 0xe1: case 0xe2:
		cdfw_auth_command(cr);
		break;
	default:
		/* The codes interface.md 6.1 rejects, the MPEG commands of a board with no card, and the ones this
		 * firmware does not have yet (#180). REJECT says the command was not taken, which is true of them all. */
		cdfw_reject();
		break;
	}
}

int cdfw_busy(void)
{
	return cdfw.pending.command != 0 || cdfw.job.kind != JOB_NONE || (cdfw.xfer.running && hal_xfer_block_done());
}

/* One command latch, read once per command (interface.md, section 2). A command is taken before the background
 * work, so one sent before a setting was carried out finds it pending and answers WAIT (buffer.md). */
void cdfw_step(void)
{
	int ticked;
	cdfw_drive_poll();
	if (hal_command_pending())
	{
		uint16_t cr[4];
		hal_command_take(cr);
		command(cr);
		return;
	}
	cdfw_play_step();
	cdfw_fs_step();
	/* One look at the tick for both timers: a tick is told once. */
	ticked = hal_tick();
	cdfw_auth_step(ticked);
	cdfw_standby_step(ticked);
	cdfw_run_pending();
	cdfw_job_step();
}

/* interface.md section 5 and board.md section 8: the buffer zeroed (what the DRAM test leaves), the state of a
 * fresh start, then HIRQ and the signature. Before the drive's first report the status is BUSY with no position.
 * //? The signature comes here as soon as the board is set up: Sega's firmware takes about 433 ms, most of it
 * //? self tests that this one does not run. */
void cdfw_boot(void)
{
	static const uint16_t signature[4] = { 0x0043, 0x4442, 0x4c4f, 0x434b };
	uint8_t *dram;   /* on a longword: the buffer's start */
	uint32_t i;
	uint16_t cr[4];

	hal_init();
	dram = hal_dram();
	for (i = 0; i < 0x80000 / 4; i++)
		((uint32_t *)dram)[i] = 0;
	cdfw.report.status = ST_BUSY;
	cdfw.report.flags = 0;
	cdfw.report.valid = 0;
	cdfw.xfer.kind = XFER_NONE;
	cdfw.xfer.running = 0;
	cdfw.job.kind = JOB_NONE;
	cdfw.job.result = 0;
	cdfw.pending.command = cdfw.pending.connect = 0;
	reset_settings();
	cdfw.auth.running = cdfw.auth.result = cdfw.auth.gate = cdfw.auth.maker_known = 0;
	cdfw.intake = SECTORS;
	cdfw.spare = SECTORS + 1;
	cdfw_buffer_reset();
	cdfw.play.action = ACT_NONE;
	cdfw.play.reading = cdfw.play.locking = cdfw.play.startup = cdfw.play.kept_valid = 0;
	cdfw.play.quiet = cdfw.play.count = cdfw.play.efls_next = cdfw.play.at_end = cdfw.play.ready = 0;
	cdfw.standby_left = 0;
	cdfw_play_reset();
	cdfw_fs_forget();
	cdfw_drive_init();
	hal_irq_start();
	/* A command written before this is lost (board.md section 8). */
	if (hal_command_pending())
		hal_command_take(cr);
	hal_hirq(HIRQ_BOOT);
	hal_respond(signature);
}
