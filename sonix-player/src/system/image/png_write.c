#include "png_write.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

// ---------------------------------------------------------------------------
// the zlib stream
// ---------------------------------------------------------------------------

// The streaming writer.
//
// The image is encoded one row at a time: a single input row plus a 32 KB output
// buffer, which becomes an IDAT chunk written to the file every time it fills.
// PNG allows any number of IDAT chunks -- readers concatenate them in order --
// so the peak stays at tens of kilobytes whatever the frame size. Building the
// whole image and the whole compressed result in memory would ask for two
// contiguous megabytes on a device that cannot spare them.

#define IDAT_BUF 32768

typedef struct {
	FILE *f;
	uint8_t out[IDAT_BUF];
	size_t used;
	bool ok;
} png_stream_t;

static bool write_chunk(FILE *f, const char type[4], const uint8_t *data, size_t len);

// Writes out whatever the buffer holds, as an IDAT.
static void stream_flush(png_stream_t *st) {
	if (st->used == 0) {
		return;
	}
	if (st->ok && !write_chunk(st->f, "IDAT", st->out, st->used)) {
		st->ok = false;
	}
	st->used = 0;
}

static void stream_put(png_stream_t *st, const uint8_t *data, size_t len) {
	while (len > 0 && st->ok) {
		size_t room = IDAT_BUF - st->used;
		size_t take = len < room ? len : room;
		memcpy(st->out + st->used, data, take);
		st->used += take;
		data += take;
		len -= take;
		if (st->used == IDAT_BUF) {
			stream_flush(st);
		}
	}
}

// ---------------------------------------------------------------------------
// the PNG chunks
// ---------------------------------------------------------------------------

static void put_be32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static bool write_chunk(FILE *f, const char type[4], const uint8_t *data, size_t len) {
	uint8_t head[8];
	put_be32(head, (uint32_t)len);
	memcpy(head + 4, type, 4);
	if (fwrite(head, 1, 8, f) != 8) {
		return false;
	}
	if (len && fwrite(data, 1, len, f) != len) {
		return false;
	}

	// The CRC covers the type and the data, not the length.
	uLong crc = crc32(0L, (const Bytef *)type, 4);
	if (len) {
		crc = crc32(crc, data, (uInt)len);
	}
	uint8_t tail[4];
	put_be32(tail, (uint32_t)crc);
	return fwrite(tail, 1, 4, f) == 4;
}


bool png_write_rgb565(const char *path, const uint16_t *pixels, int width, int height) {
	if (!path || !pixels || width <= 0 || height <= 0) {
		return false;
	}

	// A PNG row is a filter byte followed by the pixels. The filter stays zero:
	// on a flat screenshot the predictive filters gain almost nothing and would
	// cost another pass over a million pixels.
	size_t stride = 1 + (size_t)width * 3;

	uint8_t *row = malloc(stride);
	if (!row) {
		fprintf(stderr, "png: no memory for a %zu byte row\n", stride);
		return false;
	}

	FILE *f = fopen(path, "wb");
	if (!f) {
		fprintf(stderr, "png: %s does not open for writing: %s\n", path, strerror(errno));
		free(row);
		return false;
	}

	static const uint8_t SIGNATURE[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
	bool ok = fwrite(SIGNATURE, 1, 8, f) == 8;

	uint8_t ihdr[13];
	put_be32(ihdr + 0, (uint32_t)width);
	put_be32(ihdr + 4, (uint32_t)height);
	ihdr[8] = 8;  // bits per channel
	ihdr[9] = 2;  // truecolour, no alpha channel
	ihdr[10] = 0; // compression: deflate, the only one there is
	ihdr[11] = 0; // filters: the standard set
	ihdr[12] = 0; // no interlacing
	ok = ok && write_chunk(f, "IHDR", ihdr, sizeof(ihdr));

	png_stream_t *st = calloc(1, sizeof(*st));
	if (!st) {
		fprintf(stderr, "png: no memory for the stream\n");
		fclose(f);
		remove(path);
		free(row);
		return false;
	}
	st->f = f;
	st->ok = ok;

	// Level 6, zlib's default. On an interface screenshot, all flat tints, it
	// gets down to a few per cent of the original, and level 9 would cost
	// seconds of CPU to gain almost nothing.
	z_stream zs;
	memset(&zs, 0, sizeof(zs));
	if (deflateInit(&zs, 6) != Z_OK) {
		fprintf(stderr, "png: deflateInit failed\n");
		st->ok = false;
	}

	uint8_t packed[IDAT_BUF];

	for (int y = 0; y < height && st->ok; y++) {
		uint8_t *p = row;
		*p++ = 0; // filter: none
		const uint16_t *src = pixels + (size_t)y * width;
		for (int x = 0; x < width; x++) {
			uint16_t v = src[x];
			int r = (v >> 11) & 0x1F;
			int g = (v >> 5) & 0x3F;
			int b = v & 0x1F;
			// From 5 and 6 bits to 8 by replicating the high bits into the low
			// ones, not by shifting alone: full white stays 255 instead of
			// becoming 248.
			*p++ = (uint8_t)((r << 3) | (r >> 2));
			*p++ = (uint8_t)((g << 2) | (g >> 4));
			*p++ = (uint8_t)((b << 3) | (b >> 2));
		}

		zs.next_in = row;
		zs.avail_in = (unsigned)stride;
		while (zs.avail_in > 0 && st->ok) {
			zs.next_out = packed;
			zs.avail_out = (unsigned)sizeof(packed);
			if (deflate(&zs, Z_NO_FLUSH) != Z_OK) {
				st->ok = false;
				break;
			}
			stream_put(st, packed, sizeof(packed) - zs.avail_out);
		}
	}

	// The tail: keep asking until zlib says it has finished.
	int rc = Z_OK;
	while (rc != Z_STREAM_END && st->ok) {
		zs.next_in = NULL;
		zs.avail_in = 0;
		zs.next_out = packed;
		zs.avail_out = (unsigned)sizeof(packed);
		rc = deflate(&zs, Z_FINISH);
		if (rc != Z_OK && rc != Z_STREAM_END) {
			st->ok = false;
			break;
		}
		stream_put(st, packed, sizeof(packed) - zs.avail_out);
	}
	deflateEnd(&zs);

	stream_flush(st);
	ok = st->ok && write_chunk(f, "IEND", NULL, 0);
	free(st);
	free(row);

	if (fclose(f) != 0) {
		ok = false;
	}

	if (!ok) {
		fprintf(stderr, "png: writing %s failed: %s\n", path, strerror(errno));
		remove(path);
	}
	return ok;
}
