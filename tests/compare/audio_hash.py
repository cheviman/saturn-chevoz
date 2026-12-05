#!/usr/bin/env python3
# Name:         audio_hash.py
# Description:  (#105) Hashes the audio of a WAV written by chevoz_headless --audio (format 3, IEEE float, 2ch, 32-bit,
#               44100 Hz) the way htmlsaturn's diag/audio-hash.mjs does: it drains the ring in blocks of 1024
#               stereo samples, so it hashes the first BLOCK*floor(N/BLOCK) samples and leaves the rest.
#               Also supports --silence to find the first non-zero sample and its NTSC frame.
# Version:      0.1.0
# Created:      22-11-2026
# Modified:     22-11-2026
# Author:       Sebastian Toyos
#
#     py emu/tests/compare/audio_hash.py <file.wav> [game] [frames]
#     py emu/tests/compare/audio_hash.py <file.wav> --silence
#
# Exit: 0 ok, 2 the file can't be read or is not a 2-channel 32-bit float WAV.

import struct
import sys

# WAV format constants
WAVE_FORMAT_IEEE_FLOAT = 3
EXPECTED_CHANNELS = 2
EXPECTED_BITS = 32
EXPECTED_RATE = 44100

# Hash constants (FNV-1a)
FNV_OFFSET = 2166136261
FNV_PRIME = 16777619
MASK_32 = 0xFFFFFFFF

# audio-hash.mjs drains the ring in blocks of this many stereo samples, as the browser's pumpAudio()
BLOCK_SIZE = 1024
# NTSC: 60000/1001 frames per second, so 735.7 samples per frame (headless.cpp's samplesPerFrame)
NTSC_FPS = 60000 / 1001
SAMPLES_PER_FRAME = EXPECTED_RATE / NTSC_FPS


def parse_wav(path):
	"""Parse a WAV file, returning (channels, bits, rate, data_bytes)."""
	with open(path, "rb") as f:
		header = f.read(12)
		if len(header) < 12:
			raise ValueError("file too short")
		if header[0:4] != b"RIFF" or header[8:12] != b"WAVE":
			raise ValueError("not a RIFF/WAVE file")

		channels = 0
		bits = 0
		rate = 0
		format_tag = 0
		data = b""

		while True:
			chunk_header = f.read(8)
			if len(chunk_header) < 8:
				break
			chunk_id = chunk_header[0:4]
			chunk_size = struct.unpack("<I", chunk_header[4:8])[0]
			chunk_data = f.read(chunk_size)
			# Pad odd chunk sizes
			if chunk_size % 2 != 0:
				f.read(1)

			if chunk_id == b"fmt ":
				if len(chunk_data) < 18:
					raise ValueError("fmt chunk too short")
				format_tag, channels, rate = struct.unpack("<HHI", chunk_data[0:8])
				bits = struct.unpack("<H", chunk_data[14:16])[0]
			elif chunk_id == b"data":
				data = chunk_data

	if format_tag != WAVE_FORMAT_IEEE_FLOAT:
		raise ValueError("format tag %d, expected %d (IEEE float)" % (format_tag, WAVE_FORMAT_IEEE_FLOAT))
	if channels != EXPECTED_CHANNELS:
		raise ValueError("%d channels, expected %d" % (channels, EXPECTED_CHANNELS))
	if bits != EXPECTED_BITS:
		raise ValueError("%d bits, expected %d" % (bits, EXPECTED_BITS))
	if rate != EXPECTED_RATE:
		raise ValueError("%d Hz, expected %d" % (rate, EXPECTED_RATE))

	return data


def hash_audio(data):
	"""Hash the audio data according to the htmlsaturn algorithm."""
	# Read all uint32 words (little-endian)
	words = struct.unpack("<%dI" % (len(data) // 4), data)

	# Total stereo samples
	n = len(words) // 2

	# Number of samples to hash: BLOCK * floor(N / BLOCK)
	hashed_samples = BLOCK_SIZE * (n // BLOCK_SIZE)

	h = FNV_OFFSET
	peak = 0.0
	non_zero = 0

	for i in range(hashed_samples):
		left_bits = words[2 * i]
		right_bits = words[2 * i + 1]

		# Mix left
		h ^= left_bits
		h = (h * FNV_PRIME) & MASK_32

		# Mix right
		h ^= right_bits
		h = (h * FNV_PRIME) & MASK_32

		# Decode floats for peak and non-zero
		left_val = struct.unpack("<f", struct.pack("<I", left_bits))[0]
		right_val = struct.unpack("<f", struct.pack("<I", right_bits))[0]

		abs_left = abs(left_val)
		abs_right = abs(right_val)

		if abs_left > peak:
			peak = abs_left
		if abs_right > peak:
			peak = abs_right

		if left_val != 0.0 or right_val != 0.0:
			non_zero += 1

	return h, hashed_samples, peak, non_zero


def find_first_non_zero(data):
	"""Find the index of the first non-zero stereo sample."""
	words = struct.unpack("<%dI" % (len(data) // 4), data)
	n = len(words) // 2

	for i in range(n):
		left_val = struct.unpack("<f", struct.pack("<I", words[2 * i]))[0]
		right_val = struct.unpack("<f", struct.pack("<I", words[2 * i + 1]))[0]
		if left_val != 0.0 or right_val != 0.0:
			return i, n
	return None, n


def main(argv):
	if len(argv) < 2:
		sys.stderr.write("usage: py emu/tests/compare/audio_hash.py <file.wav> [game] [frames] | py emu/tests/compare/audio_hash.py <file.wav> --silence\n")
		return 2

	path = argv[1]

	try:
		data = parse_wav(path)
	except (OSError, ValueError) as e:
		sys.stderr.write("audio_hash: %s: %s\n" % (path, e))
		return 2

	if len(argv) >= 3 and argv[2] == "--silence":
		idx, total = find_first_non_zero(data)
		if idx is None:
			print("silent: all %d samples are zero" % total)
		else:
			frame = int(idx / SAMPLES_PER_FRAME)
			print("first non-zero sample: %d (NTSC frame ~%d)" % (idx, frame))
		return 0

	game = argv[2] if len(argv) >= 3 else "rally"
	frames = argv[3] if len(argv) >= 4 else "1200"

	h, samples, peak, non_zero = hash_audio(data)

	if samples == 0:
		pct = "0"
	else:
		pct = "%.1f" % (100.0 * non_zero / samples)

	print("%s: audioHash=%x   samples=%d   peak=%.4f   nonZero=%s%%   (%s frames)" % (game, h, samples, peak, pct, frames))

	if peak == 0.0:
		print("  WARNING: absolute silence — this hash distinguishes nothing, try another game or more frames")

	return 0


if __name__ == "__main__":
	sys.exit(main(sys.argv))