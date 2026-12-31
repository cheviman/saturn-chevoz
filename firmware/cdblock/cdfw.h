/*
 * Name:         cdfw.h
 * Description:  Our firmware for the CD block's SH-1 (#180), written from spec/cdblock: its state and the parts of
 *               its logic. Freestanding C: the same code runs on the SH-1 and in the host tests.
 * Version:      0.1.1
 * Created:      26-12-2026
 * Modified:     31-12-2026 (0.1.1: #380, the standby time and the disc check's 20 s limit)
 * Author:       Sebastian Toyos
 */
#ifndef CDFW_H
#define CDFW_H

#include <stdint.h>
#include "hal.h"

/* HIRQ (spec/cdblock/interface.md section 3). */
#define HIRQ_CMOK 0x0001
#define HIRQ_DRDY 0x0002
#define HIRQ_CSCT 0x0004
#define HIRQ_BFUL 0x0008
#define HIRQ_PEND 0x0010
#define HIRQ_DCHG 0x0020
#define HIRQ_ESEL 0x0040
#define HIRQ_EHST 0x0080
#define HIRQ_ECPY 0x0100
#define HIRQ_EFLS 0x0200
#define HIRQ_SCDQ 0x0400
#define HIRQ_BOOT 0x0be1   /* at the signature (section 5) */
#define HIRQ_INIT_RESET 0x0bc1   /* after 04 with its reset bit (section 3) */

/* The status byte (section 4.1). */
#define ST_BUSY 0x00
#define ST_PAUSE 0x01
#define ST_STANDBY 0x02
#define ST_PLAY 0x03
#define ST_SEEK 0x04
#define ST_SCAN 0x05
#define ST_OPEN 0x06
#define ST_NODISC 0x07
#define ST_RETRY 0x08
#define ST_ERROR 0x09
#define ST_FATAL 0x0a
#define ST_PERIODIC 0x20
#define ST_DTREQ 0x40
#define ST_WAIT 0x80
#define ST_REJECT 0xff

/* The buffer (spec/cdblock/buffer.md, "The model"). */
#define SECTORS 200
#define PARTITIONS 24
#define FILTERS 24
#define SECTOR_BYTES 2352
#define NONE 0xff
/* Our layout of the DRAM: the TOC the host gets first, the sector slots from 4 KB on. Nothing outside sees it
 * (board.md section 3: the places are the firmware's choice). */
#define DRAM_TOC 0x0000
#define TOC_WORDS 204   /* 102 longs: 99 tracks, A0, A1, A2 (play.md, 0x02) */
#define DRAM_SUBCODE 0x0400   /* 20's five words */
#define DRAM_FILES 0x75000    /* past the slots: 256 file records of 12 bytes (board.md section 3) */
#define DRAM_SLOTS 0x1000
/* The buffer's slots and two more for the read under way: the one the drive's next sector is moved into and the one
 * that takes its place (board.md section 3). */
#define SLOTS (SECTORS + 2)

typedef struct
{
	uint32_t start, count;
	uint8_t mode, channel, file, submode_mask, submode, coding_mask, coding;
	uint8_t true_out, false_out;
} cdfw_filter;

typedef struct
{
	uint8_t status;      /* the drive status, without the periodic, transfer and wait bits */
	uint8_t flags;       /* CR1's low byte (section 4.2) */
	uint8_t valid;       /* a position is known */
	uint8_t ctrl_adr, track, index;
	uint32_t fad;
} cdfw_report;

enum { XFER_NONE, XFER_GET, XFER_GET_DELETE, XFER_PUT, XFER_BLOCK };

typedef struct
{
	uint8_t kind, filter, part, error, running;
	uint8_t n, at, limit;    /* sectors listed, the one on the channel, the count that will be sent */
	uint32_t moved;          /* words of the blocks the channel finished */
	uint16_t block;          /* words of the block on the channel */
	uint8_t list[SECTORS];   /* the sectors' slots, in order */
	uint32_t block_at;                 /* XFER_BLOCK: where in the DRAM */
	uint16_t block_words;
	uint8_t *next;           /* the sector after it, worked out ahead */
	uint16_t next_words;
} cdfw_xfer;

typedef struct
{
	uint8_t kind, filter, part, result, taken;   /* result: 0, 1 cut short (67) */
	uint8_t n, at;
	uint8_t list[SECTORS];
} cdfw_job;

enum { JOB_NONE, JOB_COPY, JOB_MOVE };

/* A selector setting or a delete, carried out after its answer (buffer.md, "The commands"). */
typedef struct
{
	uint8_t command;   /* 0: none */
	uint16_t cr[4];
	uint8_t connect;       /* a 30 sent behind a 44, 46 or 48, carried out after it */
	uint16_t connect_cr3;
} cdfw_pending;

typedef struct
{
	uint8_t frame[13], command[11], out[11];   /* out: the command of the frame under way */
	uint8_t at, got, in_frame, sending, command_pending;
	uint8_t tx_sum, rx_sum;      /* the 8-bit sums of the frame's bytes so far, out and in */
	uint8_t ready, report[11];   /* a good report not yet acted on */
	uint8_t reported;   /* the drive has sent a valid report */
	uint8_t disc_known, toc_reading, seeking_start;
	uint8_t info;       /* byte 7 of the last lead-in report (interface.md, 01) */
	uint8_t first_track, last_track, seen;
	uint32_t tracks_seen[4];
} cdfw_drive;

/* What the drive is doing for the host or the firmware (play.c). */
enum
{
	ACT_NONE, ACT_STOPPED, ACT_SEEK, ACT_PLAY, ACT_END, ACT_PAUSE, ACT_FULL, ACT_SCAN_SEEK, ACT_SCAN, ACT_ERROR,
	ACT_TRAY, ACT_STANDBY, ACT_RING
};

typedef struct
{
	uint8_t action;
	uint8_t data, reading, locking, headers, arrived;   /* a read: its track's kind, the decoder's lock */
	uint8_t startup, settled, quiet, efls_next, at_end, ready, ready_status, take_fad, scan_direction;
	uint8_t count, max, retries;                        /* repeats made and asked, reads again */
	uint8_t want_track, want_index;                     /* a target by the Q */
	uint8_t kept_valid;
	uint16_t kept[4];                                   /* a request made before the disc's start was reached */
	uint16_t reports;
	uint32_t start, end, next, target;                  /* the play range (end not included), the frame needed */
	uint32_t rel;                                       /* the Q's time in the track */
	cdfw_report before;   /* the report as it was before the last 10 or 11 */
} cdfw_play;

/* The file system's request under way and its table (files.c). */
enum { FS_NONE, FS_DESCRIPTOR, FS_DIRECTORY, FS_FILE };

typedef struct
{
	uint8_t request, filter, table, root_known, last;
	uint8_t fresh, append, stored;   /* the directory read under way */
	uint8_t posted, posted_filter;   /* a 70 answered and not yet taken up */
	uint16_t posted_at;
	uint32_t posted_fad, posted_sectors;
	uint16_t count, offset, next_offset;
	uint32_t first;                  /* the window's first ID */
	uint32_t root_fad, root_sectors, dir_fad, dir_sectors;
	uint32_t sector, id, want, next_sector, next_id, left;
} cdfw_files;

/* The disc's check (auth.c). */
typedef struct
{
	uint8_t running, part, scanned, result, gate;
	uint8_t maker_known, maker[8];   /* a SEGASYSTEM disc that passed; kept until the CD block resets */
	uint8_t ringing;   /* the result to give when the ring seek is answered, 0 none sent */
	uint16_t ticks_left;   /* 10 ms ticks to the check's limit */
} cdfw_auth;

typedef struct
{
	cdfw_report report;
	cdfw_play play;
	cdfw_auth auth;
	cdfw_files fs;
	uint8_t intake, spare;   /* the slot of the drive's next sector, and the one after it */
	cdfw_drive drive;
	/* Buffer: the slots of each partition and the free ones are lists through next[]. */
	uint8_t next[SLOTS];
	uint8_t head[PARTITIONS], tail[PARTITIONS], count[PARTITIONS];
	uint8_t free_head, free_count, filed;   /* filed: sectors in partitions */
	cdfw_filter filter[FILTERS];
	uint8_t drive_conn, last_dest;
	uint8_t get_length, put_length;
	uint32_t actual_size;
	uint16_t search_pos;
	uint8_t search_part;
	uint32_t search_fad;
	/* 04's settings (interface.md, 04). */
	uint8_t init_flags, ecc, retry;
	uint16_t standby;
	uint32_t standby_left;   /* 10 ms ticks to the standby; 0 with the timer not running */
	cdfw_xfer xfer;
	cdfw_job job;
	cdfw_pending pending;
} cdfw_state;

extern cdfw_state cdfw;

/* core.c */
void cdfw_boot(void);     /* from reset to the signature */
void cdfw_step(void);     /* one turn of the main loop */
int cdfw_busy(void);      /* background work is waiting */
void cdfw_report_words(uint16_t cr[4], uint8_t status_byte);
void cdfw_answer(const uint16_t cr[4]);             /* CR1-CR4, then CMOK */
void cdfw_answer_status(uint8_t status_bits);       /* the cached report over the status bits */
void cdfw_reject(void);
void cdfw_wait(void);
void cdfw_periodic(void);
void cdfw_position_lost(uint8_t status);

/* drive.c */
void cdfw_drive_init(void);
void cdfw_drive_poll(void);   /* what a whole frame brought */
/* The interrupt handlers (hal.h, hal_irq_start). */
void cdfw_isr_strobe(void);
void cdfw_isr_byte(void);
void cdfw_isr_xfer(void);
void cdfw_drive_report(const uint8_t *r);   /* the 11 bytes of a good report */
void cdfw_session_info(const uint16_t cr[4]);   /* 03 */
uint32_t cdfw_toc(uint32_t i);   /* the host's TOC, a longword */
void cdfw_drive_send(uint8_t code, uint32_t value, uint8_t speed);
void cdfw_drive_send_index(uint8_t code, uint32_t start, uint32_t index, uint32_t next_start, uint32_t track,
                           uint8_t speed);

/* play.c */
void cdfw_play_reset(void);     /* the range and the repeats */
void cdfw_play_abort(void);     /* the disc went */
void cdfw_play_startup(void);   /* the TOC is whole: the seek to the disc's start */
void cdfw_play_command(const uint16_t cr[4]);   /* 05, 10, 11, 12 */
void cdfw_play_pause(void);
void cdfw_play_initialize(void);
/* The standby timer (play.md section 10), once a turn of the main loop; ticked, 10 ms went by (hal_tick). */
void cdfw_standby_step(int ticked);
void cdfw_play_lose(void);
void cdfw_isr_sector(void);   /* a sector has moved into its slot */
void cdfw_play_report(const uint8_t *r);
void cdfw_play_step(void);
void cdfw_play_read(uint32_t from);
void cdfw_play_return(uint32_t fad);
void cdfw_play_ring(uint32_t fad);         /* the disc check's ring seek, drive command 02 */
void cdfw_play_end_internal(void);   /* a file system request's end: the drive paused */

/* files.c */
void cdfw_fs_command(const uint16_t cr[4]);   /* 70-75 */
void cdfw_fs_delivered(uint8_t part);
void cdfw_fs_forget(void);
void cdfw_fs_abort(void);
void cdfw_fs_drop(void);
void cdfw_fs_step(void);

/* auth.c */
void cdfw_auth_command(const uint16_t cr[4]);   /* E0, E1, E2 */
void cdfw_auth_step(int ticked);                 /* the check's 20 s limit, once a turn of the main loop */
void cdfw_auth_sector(const uint8_t *sector);
void cdfw_auth_ring(void);                 /* the drive answered the ring seek */
int cdfw_auth_read_failed(void);
void cdfw_auth_cut(void);
void cdfw_auth_abort(void);

/* buffer.c */
void cdfw_buffer_reset(void);
uint8_t *cdfw_slot(uint8_t slot);
uint8_t cdfw_alloc(void);
void cdfw_free(uint8_t slot);
void cdfw_append(uint8_t part, uint8_t slot);
uint8_t cdfw_slot_at(uint8_t part, uint8_t pos);
void cdfw_unlink(uint8_t part, uint8_t pos, uint8_t n);   /* out of the partition, not freed */
int cdfw_route(uint8_t filter, const uint8_t *sector);    /* the partition, or -1 */
void cdfw_file(uint8_t filter, uint8_t slot);
void cdfw_disconnect_input(uint8_t filter);
void cdfw_init_filter(uint8_t filter);
uint32_t cdfw_header_fad(const uint8_t *sector);
uint16_t cdfw_get_span(const uint8_t *sector, uint16_t *offset);   /* words a get sends */

/* commands.c and transfer.c */
int cdfw_range(uint8_t part, uint16_t pos, uint16_t count, uint8_t *first, uint8_t *n);
void cdfw_selector_command(const uint16_t cr[4]);   /* 30-32, 40-56, 60 */
void cdfw_run_pending(void);
void cdfw_data_command(const uint16_t cr[4]);       /* 06, 61-67 */
void cdfw_job_step(void);
void cdfw_xfer_close(void);
void cdfw_reader_taken(uint8_t part);
void cdfw_empty_partition(uint8_t part);
void cdfw_get_block(uint32_t at, uint16_t words, uint16_t said);   /* a transfer of DRAM words to the host */   /* a get and a copy or move of this partition's sectors go on */
void cdfw_cut_get(void);
void cdfw_cut_job(void);

#endif
