/*
 * Name:         core.c
 * Description:  Boot, the command handshake, the status report and the commands of spec/cdblock/interface.md
 *               (00 01 FF), and the main loop (#180).
 * Version:      0.1.0
 * Created:      26-12-2026
 * Modified:     26-12-2026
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
		hal_respond(cr);
	}
	hal_hirq(HIRQ_SCDQ);
}

void cdfw_position_lost(uint8_t status)
{
	cdfw.report.status = status;
	cdfw.report.valid = 0;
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
	case 0xff:
		diagnostics(cr);
		break;
	default:
		/* The codes interface.md 6.1 rejects, and the ones this firmware does not have yet (#180). REJECT says
		 * the command was not taken, which is true of them all. */
		cdfw_reject();
		break;
	}
}

/* One command latch, read once per command (interface.md, section 2). */
void cdfw_step(void)
{
	cdfw_drive_poll();
	if (hal_command_pending())
	{
		uint16_t cr[4];
		hal_command_take(cr);
		command(cr);
	}
}

/* interface.md section 5 and board.md section 8: the buffer DRAM zeroed (what the DRAM test leaves), the state of a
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
	cdfw_drive_init();
	/* A command written before this is lost (board.md section 8). */
	if (hal_command_pending())
		hal_command_take(cr);
	hal_hirq(HIRQ_BOOT);
	hal_respond(signature);
}
