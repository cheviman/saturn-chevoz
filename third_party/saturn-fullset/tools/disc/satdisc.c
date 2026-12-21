/**
 *    Name:         satdisc.c
 *    Description:  Portable Sega Saturn disc image builder (ISO 9660 + CUE): the command line, the audio tracks and
 *                  the cue; the image itself is satdisc_iso.c's (#70), which the emulator builds in memory too.
 *    Version:      0.5.1
 *    Created:      17-11-2026
 *    Modified:     30-11-2026
 *    Author:       Sebastian Toyos
 */

#include "satdisc_iso.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>
#include <stdint.h>
#include <stdarg.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define MAX_FILES 4096
#define SATDISC_MAX_PATH 1024

static void die(const char *msg) {
	fprintf(stderr, "satdisc: %s\n", msg);
	exit(1);
}

static void die_fmt(const char *fmt, const char *arg) {
	fprintf(stderr, "satdisc: ");
	fprintf(stderr, fmt, arg);
	fprintf(stderr, "\n");
	exit(1);
}

static char *satdisc_strdup(const char *s) {
	size_t len = strlen(s) + 1;
	char *p = (char *)malloc(len);
	if (!p) die("out of memory");
	memcpy(p, s, len);
	return p;
}

/* sort -n on the leading digits, then byte order for the rest */
static int cmp_audio_files(const void *a, const void *b) {
	const char *na = *(const char *const *)a;
	const char *nb = *(const char *const *)b;

	int num_a = 0, num_b = 0;
	const char *pa = na, *pb = nb;
	while (isdigit((unsigned char)*pa)) { num_a = num_a * 10 + (*pa - '0'); pa++; }
	while (isdigit((unsigned char)*pb)) { num_b = num_b * 10 + (*pb - '0'); pb++; }

	if (num_a != num_b) return (num_a > num_b) - (num_a < num_b);
	return strcmp(na, nb);
}

static void safe_snprintf(char *buf, size_t size, const char *fmt, ...) {
	va_list args;
	va_start(args, fmt);
	int ret = vsnprintf(buf, size, fmt, args);
	va_end(args);
	if (ret < 0 || (size_t)ret >= size) die("path too long");
}

/* A path of the command line as satdisc_iso.c takes it, UTF-8: on Windows argv comes in the ANSI code page. */
static void arg_path(const char *arg, char *out, size_t size) {
#ifdef _WIN32
	wchar_t w[SATDISC_MAX_PATH];
	if (MultiByteToWideChar(CP_ACP, 0, arg, -1, w, SATDISC_MAX_PATH) <= 0) die("path too long");
	if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)size, NULL, NULL) <= 0) die("path too long");
#else
	safe_snprintf(out, size, "%s", arg);
#endif
}

/* An audio track's sector: 588 stereo samples of 16 bits, 2352 bytes (#177). */
#define AUDIO_SECTOR_SIZE 2352
/* A stereo sample of 16 bits: the unit an audio file is made of (#177). */
#define AUDIO_FRAME_SIZE 4
/* The pregap the cue gives every audio track: INDEX 00 at 00:00:00 and INDEX 01 at 00:02:00 of its file,
 * 2 seconds of 75 sectors (the cue's lines below, as libyaul's make-cue writes them) (#177). */
#define AUDIO_PREGAP_SECTORS 150

/* Write an audio track's file for the cue: the pregap's silence, the audio as it is, and its last sector
 * padded with silence (#177). */
static void write_track(const char *in_path, const char *out_path) {
	FILE *f_in = fopen(in_path, "rb");
	if (!f_in) die_fmt("cannot open %s", in_path);
	fseek(f_in, 0, SEEK_END);
	long size = ftell(f_in);
	fseek(f_in, 0, SEEK_SET);
	if (size < 0) { fclose(f_in); die_fmt("cannot read %s", in_path); }
	if (size == 0) { fclose(f_in); die_fmt("%s: an audio track can't be empty", in_path); }
	if (size % AUDIO_FRAME_SIZE) { fclose(f_in); die_fmt("%s: not whole stereo samples of 16 bits", in_path); }
	FILE *f_out = fopen(out_path, "wb");
	if (!f_out) { fclose(f_in); die_fmt("cannot create %s", out_path); }
	unsigned char buf[AUDIO_SECTOR_SIZE];
	int failed = 0;
	memset(buf, 0, sizeof(buf));
	for (int i = 0; i < AUDIO_PREGAP_SECTORS; i++)
		failed |= fwrite(buf, 1, sizeof(buf), f_out) != sizeof(buf);
	size_t n;
	long total = 0;
	while ((n = fread(buf, 1, sizeof(buf), f_in)) > 0) {
		failed |= fwrite(buf, 1, n, f_out) != n;
		total += (long)n;
	}
	failed |= ferror(f_in) || total != size;
	memset(buf, 0, sizeof(buf));
	long pad = (AUDIO_SECTOR_SIZE - total % AUDIO_SECTOR_SIZE) % AUDIO_SECTOR_SIZE;
	if (pad) failed |= fwrite(buf, 1, (size_t)pad, f_out) != (size_t)pad;
	fclose(f_in);
	failed |= fclose(f_out) != 0;
	/* A track cut short would play as a shorter one: nothing is left behind. */
	if (failed) { remove(out_path); die_fmt("cannot write %s", out_path); }
}

int main(int argc, char *argv[]) {
	if (argc < 2) {
		fprintf(stderr, "Usage: satdisc iso [--full-names] <cd-directory> <IP.BIN> <output-directory> <name>\n");
		fprintf(stderr, "       satdisc cue <audio-tracks-directory> <image.iso>\n");
		fprintf(stderr, "       satdisc track <audio> <track.bin>\n");
		return 1;
	}

	if (strcmp(argv[1], "track") == 0) {
		if (argc != 4) {
			fprintf(stderr, "Usage: satdisc track <audio> <track.bin>\n");
			return 1;
		}
		write_track(argv[2], argv[3]);
		return 0;
	}

	if (strcmp(argv[1], "iso") == 0) {
		/* --full-names (#248): full ISO 9660 names in the primary volume; without it, Level 1 as before. */
		int arg = 2;
		const int full = argc > arg && strcmp(argv[arg], "--full-names") == 0;
		if (full) arg++;
		if (argc != arg + 4) {
			fprintf(stderr, "Usage: satdisc iso [--full-names] <cd-directory> <IP.BIN> <output-directory> <name>\n");
			return 1;
		}
		char cd_dir[SATDISC_MAX_PATH], ip_path[SATDISC_MAX_PATH], out_dir[SATDISC_MAX_PATH], name[SATDISC_MAX_PATH];
		char out_path[SATDISC_MAX_PATH], error[SATDISC_ERROR_MAX];
		arg_path(argv[arg], cd_dir, sizeof cd_dir);
		arg_path(argv[arg + 1], ip_path, sizeof ip_path);
		arg_path(argv[arg + 2], out_dir, sizeof out_dir);
		arg_path(argv[arg + 3], name, sizeof name);
		safe_snprintf(out_path, sizeof(out_path), "%s/%s.iso", out_dir, name);
		/* Dated SOURCE_DATE_EPOCH when it is set, otherwise now; one that isn't a whole number stops the build (#336). */
		time_t date;
		if (satdisc_iso_date(time(NULL), &date, error, sizeof error) != 0)
			die(error);
		if (satdisc_iso_file(cd_dir, ip_path, date, full ? SATDISC_NAMES_FULL : SATDISC_NAMES_LEVEL1,
			out_path, error, sizeof error) != 0)
			die(error);
		return 0;

	} else if (strcmp(argv[1], "cue") == 0) {
		if (argc != 4) {
			fprintf(stderr, "Usage: satdisc cue <audio-tracks-directory> <image.iso>\n");
			return 1;
		}
		const char *audio_dir = argv[2];
		const char *image_path = argv[3];

		FILE *f_img = fopen(image_path, "rb");
		if (!f_img) die("image not found");
		fclose(f_img);

		const char *base = strrchr(image_path, '/');
		if (!base) base = strrchr(image_path, '\\');
		if (base) base++;
		else base = image_path;

		const char *audio_base = strrchr(audio_dir, '/');
		if (!audio_base) audio_base = strrchr(audio_dir, '\\');
		if (audio_base) audio_base++;
		else audio_base = audio_dir;

		char cue_path[SATDISC_MAX_PATH];
		size_t len = strlen(image_path);
		if (len >= 4 && strcmp(image_path + len - 4, ".iso") == 0) {
			memcpy(cue_path, image_path, len - 4);
			strcpy(cue_path + len - 4, ".cue");
		} else {
			strcpy(cue_path, image_path);
			strcat(cue_path, ".cue");
		}

		/* Binary mode so LF is the only line ending on every platform */
		FILE *f_cue = fopen(cue_path, "wb");
		if (!f_cue) die("cannot create cue file");

		fprintf(f_cue, "FILE \"%s\" BINARY\n", base);
		fprintf(f_cue, "  TRACK 01 MODE1/2048\n");
		fprintf(f_cue, "    INDEX 01 00:00:00\n");

		char **files = (char **)malloc(MAX_FILES * sizeof(char *));
		if (!files) die("out of memory");
		int count = 0;

#ifdef _WIN32
		WIN32_FIND_DATAA fd;
		char search_path[SATDISC_MAX_PATH];
		safe_snprintf(search_path, sizeof(search_path), "%s\\*", audio_dir);
		HANDLE hFind = FindFirstFileA(search_path, &fd);
		if (hFind == INVALID_HANDLE_VALUE) die("cannot open audio directory");
		do {
			if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;

			if (count >= MAX_FILES) die("too many files");
			files[count] = satdisc_strdup(fd.cFileName);
			count++;
		} while (FindNextFileA(hFind, &fd) != 0);
		FindClose(hFind);
#else
		DIR *dir = opendir(audio_dir);
		if (!dir) die("cannot open audio directory");
		struct dirent *ent;
		while ((ent = readdir(dir)) != NULL) {
			if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
			char full_path[SATDISC_MAX_PATH];
			safe_snprintf(full_path, sizeof(full_path), "%s/%s", audio_dir, ent->d_name);
			struct stat st;
			if (stat(full_path, &st) != 0) continue;
			if (!S_ISREG(st.st_mode)) continue;

			if (count >= MAX_FILES) die("too many files");
			files[count] = satdisc_strdup(ent->d_name);
			count++;
		}
		closedir(dir);
#endif

		qsort(files, (size_t)count, sizeof(char *), cmp_audio_files);

		int track_no = 2;
		for (int i = 0; i < count; i++) {
			fprintf(f_cue, "FILE \"%s/%s\" BINARY\n", audio_base, files[i]);
			fprintf(f_cue, "  TRACK %02d AUDIO\n", track_no);
			fprintf(f_cue, "    INDEX 00 00:00:00\n");
			fprintf(f_cue, "    INDEX 01 00:02:00\n");
			track_no++;
			free(files[i]);
		}
		free(files);
		fclose(f_cue);
		return 0;
	} else {
		fprintf(stderr, "Unknown command: %s\n", argv[1]);
		return 1;
	}
}
