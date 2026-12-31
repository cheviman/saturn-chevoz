/*
 * Name:         fake_hal.h
 * Description:  The hardware layer's backend for the host tests (#180): the interface chip's registers, FIFO and DMA
 *               channel 1 as spec/cdblock/board.md section 4 gives them, and a drive link the test feeds frames.
 * Version:      0.1.1
 * Created:      26-12-2026
 * Modified:     31-12-2026 (0.1.1: #380, the standby time and the disc check's 20 s limit)
 * Author:       Sebastian Toyos
 */
#ifndef CDFW_FAKE_HAL_H
#define CDFW_FAKE_HAL_H

#include <stdint.h>

/* The host's side. */
void fake_reset(void);
void fake_command(const uint16_t cr[4]);
int fake_command_waiting(void);
void fake_response(uint16_t cr[4]);   /* reads all four: CR4 marks the answer read */
uint16_t fake_hirq(void);
void fake_hirq_clear(uint16_t keep);
uint16_t fake_read_word(void);
void fake_write_word(uint16_t word);
/* The drive's side: one link frame carrying this report; the firmware takes it as it polls. */
void fake_frame(const uint8_t report[11]);
int fake_frame_over(void);
const uint8_t *fake_sent(void);       /* the 13 bytes the firmware sent in the last frame */
/* 10 ms go by: the next hal_tick says so. No other time passes. */
void fake_tick(void);

/* A sector at the decoder, from its header on (2340 bytes), with its status: the header pulse, and the move into
 * the slot if the channel was armed before it. */
void fake_sector(const uint8_t *bytes, uint8_t status);
int fake_sector_armed(void);
int fake_decoder_mode(void);
/* A sector moves into the armed slot just after the next hal_read_slot: its interrupt is taken at once, or at
 * hal_irq_restore with them off. */
void fake_interrupt_next_slot_read(void);

#endif
