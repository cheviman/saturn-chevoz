# Name:         make_expected.py
# Description:  Writes the asset sample's frame check (expected.json) from picture.png itself, read
#               with a PNG reader of its own: the reference is the PNG, not satasset's output (#33).
# Version:      0.1.1
# Created:      18-11-2026
# Modified:     16-12-2026 (0.1.1: frames counted from power on with the console drive's boot, #832),
#               22-11-2026
# Author:       Sebastian Toyos

import json
import os
import struct
import zlib

# The reader is its own: satasset reads PNG through stb_image, and a check that read it the same way
# would agree with stb_image's mistakes.


def read_png(path):
	"""
	Read a PNG file, returning (width, height, rows) where rows is a list of rows of (r, g, b, a).
	Only bit depth 8, colour type 6 (RGBA) or 2 (RGB), and interlace 0 are supported.
	"""
	with open(path, 'rb') as f:
		data = f.read()

	# Check the 8-byte signature
	signature = b'\x89PNG\r\n\x1a\n'
	if len(data) < 8 or data[:8] != signature:
		raise ValueError('not a PNG file: bad signature')

	pos = 8
	idat_data = b''
	width = height = bit_depth = colour_type = interlace = None

	while pos < len(data):
		# Chunk: length (4 bytes, big-endian), type (4 bytes), data (length bytes), CRC (4 bytes)
		if pos + 4 > len(data):
			raise ValueError('truncated chunk length')
		length = struct.unpack('>I', data[pos:pos + 4])[0]
		pos += 4
		if pos + 4 > len(data):
			raise ValueError('truncated chunk type')
		chunk_type = data[pos:pos + 4]
		pos += 4
		if pos + length > len(data):
			raise ValueError('truncated chunk data')
		chunk_data = data[pos:pos + length]
		pos += length
		if pos + 4 > len(data):
			raise ValueError('truncated chunk CRC')
		crc_stored = struct.unpack('>I', data[pos:pos + 4])[0]
		pos += 4

		# Verify CRC over chunk type and data
		crc_calc = zlib.crc32(chunk_type + chunk_data) & 0xffffffff
		if crc_calc != crc_stored:
			raise ValueError('CRC mismatch in chunk %s' % chunk_type.decode('ascii', errors='replace'))

		if chunk_type == b'IHDR':
			if len(chunk_data) != 13:
				raise ValueError('IHDR data length is not 13')
			width, height, bit_depth, colour_type, compression, filter_method, interlace = struct.unpack(
				'>IIBBBBB', chunk_data)
			if compression != 0:
				raise ValueError('unsupported compression method %d' % compression)
			if filter_method != 0:
				raise ValueError('unsupported filter method %d' % filter_method)
		elif chunk_type == b'IDAT':
			idat_data += chunk_data
		elif chunk_type == b'IEND':
			break

	if width is None:
		raise ValueError('missing IHDR chunk')

	# Accept only bit depth 8, colour type 6 (RGBA) or 2 (RGB), interlace 0
	if bit_depth != 8:
		raise ValueError('unsupported bit depth %d (only 8 is supported)' % bit_depth)
	if colour_type not in (2, 6):
		raise ValueError('unsupported colour type %d (only 2 RGB and 6 RGBA are supported)' % colour_type)
	if interlace != 0:
		raise ValueError('unsupported interlace %d (only 0 is supported)' % interlace)

	# Join IDAT data and decompress
	raw = zlib.decompress(idat_data)

	# bpp is 4 for RGBA (colour type 6), 3 for RGB (colour type 2)
	bpp = 4 if colour_type == 6 else 3
	bytes_per_row = width * bpp

	# Undo the scanline filters per the PNG specification
	rows = []
	prev_row = [0] * (width * bpp)
	pos = 0
	for y in range(height):
		if pos >= len(raw):
			raise ValueError('truncated decompressed data')
		filter_type = raw[pos]
		pos += 1
		if pos + bytes_per_row > len(raw):
			raise ValueError('truncated decompressed data')
		row = list(raw[pos:pos + bytes_per_row])
		pos += bytes_per_row

		# Apply filter
		for i in range(bytes_per_row):
			a = row[i - bpp] if i >= bpp else 0
			b = prev_row[i]
			c = prev_row[i - bpp] if i >= bpp else 0
			if filter_type == 0:  # None
				pass
			elif filter_type == 1:  # Sub
				row[i] = (row[i] + a) & 0xff
			elif filter_type == 2:  # Up
				row[i] = (row[i] + b) & 0xff
			elif filter_type == 3:  # Average
				row[i] = (row[i] + ((a + b) >> 1)) & 0xff
			elif filter_type == 4:  # Paeth
				p = a + b - c
				pa = abs(p - a)
				pb = abs(p - b)
				pc = abs(p - c)
				if pa <= pb and pa <= pc:
					pr = a
				elif pb <= pc:
					pr = b
				else:
					pr = c
				row[i] = (row[i] + pr) & 0xff
			else:
				raise ValueError('unsupported filter type %d' % filter_type)

		# Convert to (r, g, b, a) tuples
		pixels = []
		for x in range(width):
			off = x * bpp
			r = row[off]
			g = row[off + 1]
			b = row[off + 2]
			alpha = row[off + 3] if colour_type == 6 else 255
			pixels.append((r, g, b, alpha))
		rows.append(pixels)
		prev_row = row

	return width, height, rows


# Constants, the same as main.c (change one, change the other)
PICTURE_X = 128
PICTURE_Y = 64
FRAMES = 1080
# BACK_COLOR (8, 8, 8) as 5-bit RGB (main.c's RGB1555(1, 8, 8, 8)); the back screen colour
# that shows through where satasset writes 0x0000 (the transparent code)
BACK_COLOR = [8, 8, 8]
ALPHA_OPAQUE = 128


def screen_pixel(r, g, b, a):
	"""
	Return what the screen shows for a pixel, in the 5 bits per channel framecheck.py compares.
	Alpha below ALPHA_OPAQUE shows the back screen, BACK_COLOR (satasset writes 0x0000, the transparent code);
	otherwise [r >> 3, g >> 3, b >> 3].
	"""
	if a < ALPHA_OPAQUE:
		return list(BACK_COLOR)
	return [r >> 3, g >> 3, b >> 3]


def main():
	# Read the PNG
	script_dir = os.path.dirname(os.path.abspath(__file__))
	png_path = os.path.join(script_dir, 'picture.png')
	width, height, rows = read_png(png_path)

	regions = []

	# For each row of the picture, one region per run of equal colours
	for y in range(height):
		row_pixels = rows[y]
		# Compute screen colours for this row
		screen_row = [screen_pixel(r, g, b, a) for (r, g, b, a) in row_pixels]

		x = 0
		while x < width:
			# Find run of equal colours
			colour = screen_row[x]
			run_len = 1
			while x + run_len < width and screen_row[x + run_len] == colour:
				run_len += 1
			regions.append({
				'name': 'row%d-x%d' % (y, x),
				'x': PICTURE_X + x,
				'y': PICTURE_Y + y,
				'w': run_len,
				'h': 1,
				'rgb555': colour
			})
			x += run_len

	# Four regions around the picture that must show BACK_COLOR
	# "above": the full 320 width, from y 0 to PICTURE_Y
	regions.append({
		'name': 'above',
		'x': 0,
		'y': 0,
		'w': 320,
		'h': PICTURE_Y,
		'rgb555': list(BACK_COLOR)
	})

	# "below": from PICTURE_Y + height to 224
	below_h = 224 - (PICTURE_Y + height)
	if below_h > 0:
		regions.append({
			'name': 'below',
			'x': 0,
			'y': PICTURE_Y + height,
			'w': 320,
			'h': below_h,
			'rgb555': list(BACK_COLOR)
		})

	# "left" and "right" of the picture on its rows
	if PICTURE_X > 0:
		regions.append({
			'name': 'left',
			'x': 0,
			'y': PICTURE_Y,
			'w': PICTURE_X,
			'h': height,
			'rgb555': list(BACK_COLOR)
		})
	right_x = PICTURE_X + width
	right_w = 320 - right_x
	if right_w > 0:
		regions.append({
			'name': 'right',
			'x': right_x,
			'y': PICTURE_Y,
			'w': right_w,
			'h': height,
			'rgb555': list(BACK_COLOR)
		})

	# Write expected.json next to the script
	expected = {
		'frames': FRAMES,
		'regions': regions
	}
	out_path = os.path.join(script_dir, 'expected.json')
	with open(out_path, 'w', newline='\n') as f:
		json.dump(expected, f, indent=1)
		f.write('\n')

	print('wrote %d regions' % len(regions))


if __name__ == '__main__':
	main()
