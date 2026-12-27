/**
 *    Name:         satdisc_iso.h
 *    Description:  The Saturn disc image's ISO 9660 builder, split out of satdisc (#70): a disc folder and its
 *                  IP.BIN as the image's 2048-byte sectors, written to a file (satdisc iso) or handed to a sink
 *                  (the emulator's disc folder, in memory); the audio tracks' files and the cue, satdisc's track
 *                  and cue commands as functions, and a disc's kit made into its image (#918), so a host program
 *                  (a game's disc maker) compiles the whole image step in. MIT, as the rest of tools/; emu/ (GPL v2
 *                  or later) compiles it as it is, since the GPL takes MIT code.
 *    Version:      0.6.0
 *    Created:      29-11-2026
 *    Modified:     27-12-2026 (0.6.0: satdisc_kit_image_without, #1099);
 *                  24-12-2026 (0.5.0: SatdiscOrder, the files laid out in the order the game reads them, #912);
 *                  21-12-2026 (0.4.0: satdisc_track_file, satdisc_cue_file and satdisc_kit_image, #918); 30-11-2026
 *    Author:       Sebastian Toyos
 */

#ifndef SATDISC_ISO_H
#define SATDISC_ISO_H

#include <stddef.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The image's logical sector (ECMA-119 6.1.2: 2048 bytes, the only size a MODE1/2048 track holds). */
#define SATDISC_SECTOR_SIZE 2048

/* The system area's file: a disc folder's root holds it under this name, and it goes to sectors 0-15, left out of
   the root's listing (#70). The SDK writes it there (saturn_add_disc, step d). */
#define SATDISC_IP_NAME "IP.BIN"

/* Room for an error message: a path and a sentence. */
#define SATDISC_ERROR_MAX 1280

/* Where the image's bytes go, in order from sector 0. write returns NULL when the bytes went, or the message
   the build stops with; the first one is the one reported. */
typedef struct SatdiscSink {
	const char *(*write)(void *context, const void *data, size_t size);
	void *context;
} SatdiscSink;

/* The primary volume's names (#248): ISO 9660 Level 1, 8.3 (the default, the tree #195 made), or full ISO 9660
   names, a file's name and extension 30 characters together and a folder's 30, cut as xorriso 1.5.6's
   -full-iso9660-filenames cuts them (SaturnRingLib's discs). The Joliet tree is the same in both. */
typedef enum SatdiscNames {
	SATDISC_NAMES_LEVEL1 = 0,
	SATDISC_NAMES_FULL = 1
} SatdiscNames;

/* The order the files' sectors go in (#912): these first, in this order, and then the rest folder by folder in the
   directories' order, as with none (NULL). A path is the file's in the disc folder, from its root, with '/' and as it
   is written there ("MAP/LEVEL1.BIN"); one that isn't a file of the disc, or comes twice, is refused. The program, the
   root's first file record, which the BIOS reads first, stays before them all unless the order names it. The
   directories aren't changed: their records are always in ECMA-119 9.3's order. */
typedef struct SatdiscOrder {
	const char *const *paths;
	int count;
} SatdiscOrder;

/* The date the image's volume descriptors and directory records carry: SOURCE_DATE_EPOCH when it is set
   (reproducible-builds.org), read as a 64-bit count of seconds, otherwise `fallback`. Returns 0 with the date in
   *date, or 1 with the reason in error (error_size bytes, SATDISC_ERROR_MAX is enough) when SOURCE_DATE_EPOCH is set
   but isn't a whole number, or is one time_t can't hold (#336). */
int satdisc_iso_date(time_t fallback, time_t *date, char *error, size_t error_size);

/* Builds the image of the folder cd_dir (UTF-8) with ip_path (UTF-8, 1-32768 bytes) in its system area, dated
   `date`, its primary volume named as `names` says, and writes it to the sink. A root IP.BIN (SATDISC_IP_NAME) is left out of the listing. Returns 0, or 1
   with the reason in error (error_size bytes, SATDISC_ERROR_MAX is enough); nothing is written to the sink
   before the folder has been read and its tree accepted. Not reentrant: one build at a time. */
int satdisc_iso_write(const char *cd_dir, const char *ip_path, time_t date, SatdiscNames names,
	const SatdiscSink *sink, char *error, size_t error_size);

/* The same into the file out_path (UTF-8), created only once the tree has been accepted. */
int satdisc_iso_file(const char *cd_dir, const char *ip_path, time_t date, SatdiscNames names,
	const char *out_path, char *error, size_t error_size);

/* Both with the files' order (#912). */
int satdisc_iso_write_ordered(const char *cd_dir, const char *ip_path, time_t date, SatdiscNames names,
	const SatdiscOrder *order, const SatdiscSink *sink, char *error, size_t error_size);
int satdisc_iso_file_ordered(const char *cd_dir, const char *ip_path, time_t date, SatdiscNames names,
	const SatdiscOrder *order, const char *out_path, char *error, size_t error_size);

/* An audio track's sector: 588 stereo samples of 16 bits, 2352 bytes (#177). */
#define SATDISC_AUDIO_SECTOR_SIZE 2352
/* A stereo sample of 16 bits: the unit an audio track's source is made of (#177). */
#define SATDISC_AUDIO_FRAME_SIZE 4
/* The pregap the cue gives every audio track: INDEX 00 at 00:00:00 and INDEX 01 at 00:02:00 of its file, 2 seconds
   of 75 sectors, as libyaul's make-cue writes them (#177). */
#define SATDISC_AUDIO_PREGAP_SECTORS 150
/* A disc's tracks: 1 the image, 2 to 99 audio (a cue's TRACK 99), so 98 audio tracks at most (#177). */
#define SATDISC_AUDIO_TRACKS_MAX 98

/* Writes an audio track's file as the cue names it (satdisc track, #177): SATDISC_AUDIO_PREGAP_SECTORS sectors of
   silence, then in_path's (UTF-8) samples, 16-bit stereo at 44,100 Hz, little-endian, left first, then its last
   sector padded with silence, to out_path (UTF-8). The source is the samples alone, or a WAV that holds them (#494).
   One that is empty, isn't whole stereo samples, or is a WAV of another format is refused. Returns 0, or 1 with the reason in error; a file cut short is removed, since it would
   play as a shorter track. */
int satdisc_track_file(const char *in_path, const char *out_path, char *error, size_t error_size);

/* Writes the cue (satdisc cue, #177) to cue_path (UTF-8), with LF line ends on every system: track 1 the image,
   image_name, MODE1/2048; then the track_count files tracks[] (their names in the folder audio_name, beside the
   cue), in that order, as tracks 2 on, each AUDIO with its pregap (INDEX 00 and INDEX 01, as
   SATDISC_AUDIO_PREGAP_SECTORS says). The names are written as they are. Returns 0, or 1 with the reason in error. */
int satdisc_cue_file(const char *cue_path, const char *image_name, const char *audio_name,
	const char *const *tracks, int track_count, char *error, size_t error_size);

/* A disc's kit (#918): what saturn_add_disc's <name>_kit target writes, for a game whose disc a player's tool
   finishes on the player's computer with files of the player's own (its PLAYER_FILES). The folder holds:
     cd/            the disc folder without the player's files, IP.BIN in its root (SATDISC_IP_NAME)
     audio/         the audio tracks' sources, as AUDIO_TRACKS gives them, under the names SATDISC_KIT_NAME lists
     SATDISC_KIT_NAME   what else the image step takes, one line each, LF or CRLF:
                    "satdisc-kit <version>"   the first line; a version past SATDISC_KIT_VERSION is refused
                    "names level1" or "names full"   the primary volume's names (SatdiscNames, ISO9660_FULL_NAMES)
                    "order <path>"    a file of the disc folder, one line each, in SatdiscOrder's order (#912); sources
                                      from before it refuse the kit, as they do any line they don't know
                    "player <name>"   a file of the root the player's tool adds, one line each
                    "track <file>"    an audio track's source in audio/, one line each, in the tracks' order
   A line of any other kind is refused, so a kit that carries something these sources don't know (a newer Janus's)
   stops the image instead of giving another one. */
#define SATDISC_KIT_NAME "image.txt"
#define SATDISC_KIT_VERSION 1

/* Builds the image of a kit as saturn_add_disc builds the disc's (step e): kit_dir's SATDISC_KIT_NAME read and
   checked; every "player" file looked for in cd_dir (the kit's cd/ with the player's files added, or a copy of it
   elsewhere; NULL for <kit_dir>/cd), and the build refused, naming it, when one isn't there; the image
   <out_dir>/<name>.iso from cd_dir and its IP.BIN, dated `date` (satdisc_iso_date gives SOURCE_DATE_EPOCH or a
   fallback), with the kit's names; each "track" written by satdisc_track_file to <out_dir>/<name>.audio/NN.bin, NN
   01 on in the kit's order (the folder made when there are tracks); and the cue <out_dir>/<name>.cue naming
   <name>.iso and those files. Paths and names UTF-8; out_dir must exist. Returns 0, or 1 with the reason in error.
   Not reentrant, as satdisc_iso_write. */
int satdisc_kit_image(const char *kit_dir, const char *cd_dir, time_t date, const char *out_dir, const char *name,
	char *error, size_t error_size);

/* The same with some of the kit's "player" files left out, for a file the player may not have and the game does without
   (#1099): without[] names without_count of them, as the kit does. They aren't looked for, and an "order" line that
   names one is passed over. A name that isn't a "player" file of the kit's is refused. */
int satdisc_kit_image_without(const char *kit_dir, const char *cd_dir, time_t date, const char *out_dir,
	const char *name, const char *const *without, int without_count, char *error, size_t error_size);

#ifdef __cplusplus
}
#endif

#endif
