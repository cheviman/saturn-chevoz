/*
 * Name:         fake_hal.c
 * Description:  See fake_hal.h (#180).
 * Version:      0.1.1
 * Created:      26-12-2026
 * Modified:     31-12-2026 (0.1.1: #380, the standby time and the disc check's 20 s limit)
 * Author:       Sebastian Toyos
 */
#include <string.h>
#include "../cdfw.h"
#include "fake_hal.h"

#define FIFO_WORDS 6   /* board.md 4.4 */

static uint32_t dram[0x80000 / 4];
static uint16_t command[4], response[4], hirq, flags;
static uint16_t fifo[FIFO_WORDS];
static int fifo_n, enabled, from_host_now;
static uint8_t *pointer;
static uint16_t remaining;
static uint8_t link_in[13], link_out[13], link_byte;
static int link_at = 13, link_ready;
static uint8_t *sector_to, sector_status;
static int sector_done, header_seen, decoder_mode;
static int masked, at_slot_read, held;

static void pump(void)
{
	while (enabled && remaining)
	{
		if (from_host_now)
		{
			if (!fifo_n)
				return;
			pointer[0] = (uint8_t)(fifo[0] >> 8);
			pointer[1] = (uint8_t)fifo[0];
			memmove(fifo, fifo + 1, (size_t)--fifo_n * sizeof fifo[0]);
		}
		else
		{
			if (fifo_n == FIFO_WORDS)
				return;
			fifo[fifo_n++] = (uint16_t)(pointer[0] << 8 | pointer[1]);
		}
		pointer += 2;
		remaining--;
	}
}

void fake_reset(void)
{
	memset(dram, 0xa5, sizeof dram);
	memset(command, 0, sizeof command);
	memset(response, 0, sizeof response);
	hirq = flags = 0;
	fifo_n = enabled = 0;
	remaining = 0;
	link_at = 13;
	link_ready = 0;
	sector_to = 0;
	sector_done = header_seen = decoder_mode = 0;
	masked = at_slot_read = held = 0;
}

void fake_command(const uint16_t cr[4])
{
	memcpy(command, cr, sizeof command);
	flags |= 1;
}

int fake_command_waiting(void)
{
	return flags & 1;
}

void fake_response(uint16_t cr[4])
{
	memcpy(cr, response, sizeof response);
	flags |= 2;
}

uint16_t fake_hirq(void)
{
	return hirq;
}

void fake_hirq_clear(uint16_t keep)
{
	hirq &= keep;
}

uint16_t fake_read_word(void)
{
	uint16_t word;
	if (!fifo_n)
		return 0;
	word = fifo[0];
	memmove(fifo, fifo + 1, (size_t)--fifo_n * sizeof fifo[0]);
	pump();
	return word;
}

void fake_write_word(uint16_t word)
{
	if (fifo_n < FIFO_WORDS)
		fifo[fifo_n++] = word;
	pump();
}

void fake_frame(const uint8_t report[11])
{
	uint8_t sum = 0;
	int i;
	for (i = 0; i < 11; i++)
	{
		link_in[i] = report[i];
		sum = (uint8_t)(sum + report[i]);
	}
	link_in[11] = (uint8_t)~sum;
	link_in[12] = 0;
	link_at = 0;
}

int fake_frame_over(void)
{
	return link_at == 13 && !link_ready;
}

const uint8_t *fake_sent(void)
{
	return link_out;
}

void hal_init(void)
{
}

uint8_t *hal_dram(void)
{
	return (uint8_t *)dram;
}

int hal_command_pending(void)
{
	return flags & 1;
}

void hal_command_take(uint16_t cr[4])
{
	flags = 0;
	memcpy(cr, command, sizeof command);
}

int hal_response_read(void)
{
	return flags & 2;
}

void hal_respond(const uint16_t cr[4])
{
	memcpy(response, cr, sizeof response);
}

void hal_hirq(uint16_t bits)
{
	hirq |= bits;
}

void hal_xfer_next(int from_host, uint8_t *p, uint16_t words)
{
	from_host_now = from_host;
	pointer = p;
	remaining = words;
	pump();
}

void hal_xfer_begin(int from_host, uint8_t *p, uint16_t words)
{
	fifo_n = 0;
	enabled = 1;
	hal_xfer_next(from_host, p, words);
}

int hal_xfer_block_done(void)
{
	return !remaining;
}

void hal_xfer_drain(int from_host)
{
	(void)from_host;
	enabled = 0;
}

uint16_t hal_xfer_end(int from_host)
{
	uint16_t left;
	if (from_host)
		pump();
	left = remaining;
	enabled = 0;
	remaining = 0;
	return left;
}

int hal_link_strobe(void)
{
	return link_at < 13;
}

int hal_link_first(void)
{
	return link_at == 0;
}

int hal_link_received(uint8_t *byte)
{
	if (!link_ready)
		return 0;
	link_ready = 0;
	*byte = link_byte;
	return 1;
}

void hal_link_send(uint8_t byte)
{
	if (link_at >= 13)
		return;
	link_out[link_at] = byte;
	link_byte = link_in[link_at];
	link_ready = 1;
	link_at++;
}

void fake_sector(const uint8_t *bytes, uint8_t status)
{
	header_seen = 1;
	if (sector_to && !sector_done)
	{
		memcpy(sector_to, bytes, 2340);
		sector_status = status;
		sector_done = 1;
	}
}

int fake_sector_armed(void)
{
	return sector_to && !sector_done;
}

int fake_decoder_mode(void)
{
	return decoder_mode;
}

void hal_decoder_mode(int mode)
{
	decoder_mode = mode;
}

int hal_header_seen(void)
{
	const int seen = header_seen;
	header_seen = 0;
	return seen;
}

/* The read moves 2340 bytes from the header on. */
void hal_sector_arm(uint8_t *p)
{
	sector_to = p;
	sector_done = 0;
	decoder_mode = 7;
}

int hal_sector_done(void)
{
	return sector_done;
}

uint8_t hal_sector_status(void)
{
	return sector_status;
}

void hal_sector_stop(void)
{
	sector_to = 0;
	sector_done = 0;
}

void hal_irq_start(void)
{
}

uint32_t hal_irq_off(void)
{
	const uint32_t was = (uint32_t)masked;
	masked = 1;
	return was;
}

void hal_irq_restore(uint32_t was)
{
	masked = (int)was;
	if (!masked && held)
	{
		held = 0;
		if (sector_done)
			cdfw_isr_sector();
	}
}

void fake_interrupt_next_slot_read(void)
{
	at_slot_read = 1;
}

uint8_t hal_read_slot(const uint8_t *p)
{
	const uint8_t value = *p;
	if (at_slot_read)
	{
		at_slot_read = 0;
		if (sector_to && !sector_done)
		{
			sector_done = 1;
			if (masked)
				held = 1;
			else
				cdfw_isr_sector();
		}
	}
	return value;
}

/* The handlers, in place of the SH-1's interrupts. */
void hal_events(void)
{
	cdfw_isr_byte();
	cdfw_isr_strobe();
	if (enabled)
		cdfw_isr_xfer();
	if (sector_done)
		cdfw_isr_sector();
}

static int ticked;

void fake_tick(void)
{
	ticked = 1;
}

/* Time passes only as the test says (fake_tick). */
int hal_tick(void)
{
	const int was = ticked;
	ticked = 0;
	return was;
}

/* Each look finds 40 us gone by. */
uint16_t hal_now(void)
{
	static uint16_t now;
	now = (uint16_t)((now + 100) % HAL_COUNTS);
	return now;
}
