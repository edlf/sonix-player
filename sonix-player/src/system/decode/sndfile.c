#include "sndfile.h"

#include "src/system/core/utils.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sndfile.h>

struct sndfile {
	SNDFILE *handle;
	int channels;
	int sample_rate;
	int bits;
	uint64_t frames;
};

bool sndfile_handles(const char *filepath) {
	// AIFF and CAF only. libsndfile also reads Wave64, RF64 and Sun/NeXT, but
	// claiming them would add four extensions to scan in every folder for file
	// types nobody here has.
	static const char *const EXTS[] = {".aif", ".aiff", ".aifc", ".caf"};
	for (size_t i = 0; i < sizeof(EXTS) / sizeof(EXTS[0]); i++) {
		if (has_extension(filepath, EXTS[i])) {
			return true;
		}
	}
	return false;
}

// ---------------------------------------------------------------------------
// reading
// ---------------------------------------------------------------------------

// What the file really holds, so a 24-bit AIFF is played as a hi-res track
// rather than squeezed into sixteen. A floating-point subformat is treated as
// 32: it is at least that wide.
static int bits_of(int format) {
	switch (format & SF_FORMAT_SUBMASK) {
	case SF_FORMAT_PCM_S8:
	case SF_FORMAT_PCM_U8:
	case SF_FORMAT_PCM_16:
		return 16;
	case SF_FORMAT_PCM_24:
		return 24;
	case SF_FORMAT_PCM_32:
	case SF_FORMAT_FLOAT:
	case SF_FORMAT_DOUBLE:
		return 32;
	default:
		// A compressed subformat -- ALAC in a CAF, IMA/MS ADPCM, GSM.
		// libsndfile decodes them all to 16-bit cleanly.
		return 16;
	}
}

sndfile_t *sndfile_open(const char *filepath) {
	SF_INFO info;
	memset(&info, 0, sizeof(info));

	SNDFILE *handle = sf_open(filepath, SFM_READ, &info);
	if (!handle) {
		fprintf(stderr, "sndfile: %s does not open: %s\n", filepath, sf_strerror(NULL));
		return NULL;
	}
	if (info.channels < 1 || info.channels > 8 || info.samplerate <= 0) {
		sf_close(handle);
		return NULL;
	}

	sndfile_t *s = calloc(1, sizeof(*s));
	if (!s) {
		sf_close(handle);
		return NULL;
	}
	s->handle = handle;
	s->channels = info.channels;
	s->sample_rate = info.samplerate;
	s->bits = bits_of(info.format);
	s->frames = info.frames > 0 ? (uint64_t)info.frames : 0;

	printf("sndfile: %s -- %d Hz, %d ch, %d bit, %llu frame\n", filepath, s->sample_rate, s->channels, s->bits,
		   (unsigned long long)s->frames);
	return s;
}

void sndfile_close(sndfile_t *s) {
	if (!s) {
		return;
	}
	if (s->handle) {
		sf_close(s->handle);
	}
	free(s);
}

int sndfile_channels(const sndfile_t *s) { return s ? s->channels : 0; }
int sndfile_sample_rate(const sndfile_t *s) { return s ? s->sample_rate : 0; }
int sndfile_bits(const sndfile_t *s) { return s ? s->bits : 16; }
uint64_t sndfile_total_frames(const sndfile_t *s) { return s ? s->frames : 0; }

uint64_t sndfile_read_s16(sndfile_t *s, uint64_t frames, short *out) {
	if (!s || !out || frames == 0) {
		return 0;
	}
	sf_count_t got = sf_readf_short(s->handle, out, (sf_count_t)frames);
	return got > 0 ? (uint64_t)got : 0;
}

uint64_t sndfile_read_s32(sndfile_t *s, uint64_t frames, int32_t *out) {
	if (!s || !out || frames == 0) {
		return 0;
	}
	// sf_readf_int already left-justifies: libsndfile's contract is that the
	// sample fills the top of the int whatever the file's own depth is, which
	// is exactly what the rest of this player expects from a 32-bit read.
	sf_count_t got = sf_readf_int(s->handle, (int *)out, (sf_count_t)frames);
	return got > 0 ? (uint64_t)got : 0;
}

bool sndfile_seek(sndfile_t *s, uint64_t frame) {
	if (!s) {
		return false;
	}
	return sf_seek(s->handle, (sf_count_t)frame, SEEK_SET) >= 0;
}
