/*
 * Name:         hal.h
 * Description:  The thin hardware layer under our CD block firmware (#180): what the logic asks of the board (the
 *               interface chip of spec/cdblock/board.md section 4, the buffer DRAM, DMA channels 0 and 1 and the drive
 *               link of spec/cdblock/drive.md section 1). Two backends: sh1/hal_sh1.c for the SH-1 and
 *               tests/fake_hal.c for the host tests.
 * Version:      0.1.1
 * Created:      26-12-2026
 * Modified:     31-12-2026 (0.1.1: #380, the standby time and the disc check's 20 s limit)
 * Author:       Sebastian Toyos
 */
#ifndef CDFW_HAL_H
#define CDFW_HAL_H

#include <stdint.h>

/* The board set up: the interface chip, the DMA controller and the drive link. */
void hal_init(void);
/* The buffer DRAM, 512 KB (board.md section 3). */
uint8_t *hal_dram(void);

/* Commands and answers (board.md section 4.2). */
int hal_command_pending(void);
/* The command flags cleared, then CR4, CR3, CR2 and CR1 read, in that order (board.md section 4.2). */
void hal_command_take(uint16_t cr[4]);
/* The host has read the answer's CR4 since the flags were last cleared. */
int hal_response_read(void);
void hal_respond(const uint16_t cr[4]);
/* Sets the host's flags that are 1 in bits (board.md section 4.3). */
void hal_hirq(uint16_t bits);

/* The transfer FIFO and DMA channel 1 (board.md section 4.4). Lengths in 16-bit words; p is on a word. */
void hal_xfer_begin(int from_host, uint8_t *p, uint16_t words);
void hal_xfer_next(int from_host, uint8_t *p, uint16_t words);
/* The channel has moved every word it was given. */
int hal_xfer_block_done(void);
/* The last block is over: the channel stops, the words in the FIFO stay. */
void hal_xfer_drain(int from_host);
/* The host ended the transfer: a put's words still in the FIFO are stored after the channel's, and the channel
 * stops. Returns the words the channel had not moved, less those stored here. */
uint16_t hal_xfer_end(int from_host);

/* The CD-ROM decoder and DMA channel 0 (board.md section 4.5). */
/* Decoder control: 0 stopped, 2 waiting for steady headers, 7 taking sectors. */
void hal_decoder_mode(int mode);
int hal_header_seen(void);   /* a sector header since the last call */
/* The next sector, from its header on (1170 words), goes to p. */
void hal_sector_arm(uint8_t *p);
int hal_sector_done(void);
uint8_t hal_sector_status(void);   /* the decoder's status of the sector moved */
void hal_sector_stop(void);
/* One of the two slot numbers the sector's interrupt swaps (cdfw.intake, cdfw.spare), read outside it. */
uint8_t hal_read_slot(const uint8_t *p);

/* The interrupts: DMA channel 1's end, COMREQ's strobe and the link's received byte call cdfw_isr_xfer,
 * cdfw_isr_strobe and cdfw_isr_byte (cdfw.h). Started once the state is set up. */
void hal_irq_start(void);
/* Interrupts held off around state the handlers share; restore takes what off returned. */
uint32_t hal_irq_off(void);
void hal_irq_restore(uint32_t was);
/* A hosted backend calls the handlers from here, once a turn of the main loop; on the SH-1 this is nothing. */
void hal_events(void);

/* 1 once for each 10 ms gone by. */
#define HAL_TICKS_PER_SECOND 100
int hal_tick(void);
/* A free count of 0.4 us, from 0 to HAL_COUNTS - 1 and round. */
#define HAL_COUNTS 25000
uint16_t hal_now(void);

/* The drive link (drive.md sections 1 and 2). */
int hal_link_strobe(void);        /* a falling edge of COMREQ since the last call */
int hal_link_first(void);         /* COMSYNC low: this strobe starts a frame */
int hal_link_received(uint8_t *byte);  /* the byte the last transfer brought, once */
void hal_link_send(uint8_t byte);      /* starts a transfer */

#endif
