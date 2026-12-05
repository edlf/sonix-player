#include "aacdec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fdk-aac/aacdecoder_lib.h>

static char last_error[160];

struct aacdec {
	HANDLE_AACDECODER handle;
	int channels;
	int sample_rate;
	int frame_size;
};

const char *aacdec_last_error(void) { return last_error; }

aacdec_t *aacdec_open(const unsigned char *asc, int asc_len) {
	if (!asc || asc_len <= 0) {
		return NULL;
	}

	aacdec_t *d = calloc(1, sizeof(*d));
	if (!d) {
		return NULL;
	}

	// Raw access units: the MP4 hands over whole frames with no sync word, and
	// the configuration comes from the container rather than the stream.
	d->handle = aacDecoder_Open(TT_MP4_RAW, 1);
	if (!d->handle) {
		snprintf(last_error, sizeof(last_error), "the AAC decoder did not open");
		free(d);
		return NULL;
	}

	unsigned char config[64];
	if (asc_len > (int)sizeof(config)) {
		asc_len = (int)sizeof(config);
	}
	memcpy(config, asc, (size_t)asc_len);
	unsigned char *conf[1] = {config};
	unsigned int conf_len[1] = {(unsigned int)asc_len};

	if (aacDecoder_ConfigRaw(d->handle, conf, conf_len) != AAC_DEC_OK) {
		snprintf(last_error, sizeof(last_error), "AAC configuration refused by the decoder");
		aacDecoder_Close(d->handle);
		free(d);
		return NULL;
	}

	// A book is spoken word through headphones: the limiter is meant for
	// broadcast material and only costs headroom here, while concealment keeps
	// a damaged frame from becoming a click.
	aacDecoder_SetParam(d->handle, AAC_PCM_LIMITER_ENABLE, 0);
	aacDecoder_SetParam(d->handle, AAC_CONCEAL_METHOD, 1);
	// Leave the channel count alone: a mono book must stay mono, so that
	// audio.c opens a mono stream instead of doubling every sample.
	aacDecoder_SetParam(d->handle, AAC_PCM_MIN_OUTPUT_CHANNELS, -1);
	aacDecoder_SetParam(d->handle, AAC_PCM_MAX_OUTPUT_CHANNELS, -1);

	return d;
}

aacdec_t *aacdec_open_adts(void) {
	aacdec_t *d = calloc(1, sizeof(*d));
	if (!d) {
		return NULL;
	}

	// No aacDecoder_ConfigRaw, by design: in ADTS the sample rate, channels and
	// profile are written in every header, so the decoder configures itself from
	// the first frame. Passing a configuration here would mean guessing one, and
	// on a radio station it can change between programmes.
	d->handle = aacDecoder_Open(TT_MP4_ADTS, 1);
	if (!d->handle) {
		snprintf(last_error, sizeof(last_error), "the AAC decoder did not open");
		free(d);
		return NULL;
	}

	// Limiter on, unlike the audiobook case: radio sends material that is
	// already compressed and pushed hard, and the peaks it produces are exactly
	// what that limiter exists for.
	aacDecoder_SetParam(d->handle, AAC_PCM_LIMITER_ENABLE, 1);
	aacDecoder_SetParam(d->handle, AAC_CONCEAL_METHOD, 1);
	aacDecoder_SetParam(d->handle, AAC_PCM_MIN_OUTPUT_CHANNELS, -1);
	aacDecoder_SetParam(d->handle, AAC_PCM_MAX_OUTPUT_CHANNELS, -1);
	return d;
}

int aacdec_fill(aacdec_t *d, const unsigned char *data, int len) {
	if (!d || !d->handle || !data || len <= 0) {
		return 0;
	}
	unsigned char *buf[1] = {(unsigned char *)data};
	unsigned int size[1] = {(unsigned int)len};
	unsigned int valid = (unsigned int)len;
	if (aacDecoder_Fill(d->handle, buf, size, &valid) != AAC_DEC_OK) {
		return -1;
	}
	// `valid` comes back holding what was not taken: the difference is what the
	// decoder kept, and that is what the caller must consume.
	return len - (int)valid;
}

int aacdec_pull(aacdec_t *d, short *out, int out_samples) {
	if (!d || !d->handle || !out || out_samples <= 0) {
		return -1;
	}
	AAC_DECODER_ERROR err = aacDecoder_DecodeFrame(d->handle, out, out_samples, 0);
	if (err == AAC_DEC_NOT_ENOUGH_BITS) {
		return 0; // it needs more input
	}
	if (err != AAC_DEC_OK) {
		return 0; // a damaged frame is not a reason to stop
	}

	CStreamInfo *info = aacDecoder_GetStreamInfo(d->handle);
	if (!info || info->numChannels <= 0 || info->frameSize <= 0) {
		return 0;
	}
	d->channels = info->numChannels;
	d->sample_rate = info->sampleRate;
	d->frame_size = info->frameSize;

	int frames = info->frameSize;
	if (frames * info->numChannels > out_samples) {
		frames = out_samples / info->numChannels;
	}
	return frames;
}

void aacdec_close(aacdec_t *d) {
	if (!d) {
		return;
	}
	if (d->handle) {
		aacDecoder_Close(d->handle);
	}
	free(d);
}

int aacdec_decode(aacdec_t *d, const unsigned char *au, int au_len, short *out, int out_samples) {
	if (!d || !d->handle || !out || out_samples <= 0) {
		return -1;
	}

	if (au && au_len > 0) {
		unsigned char *buf[1] = {(unsigned char *)au};
		unsigned int size[1] = {(unsigned int)au_len};
		unsigned int valid = (unsigned int)au_len;
		if (aacDecoder_Fill(d->handle, buf, size, &valid) != AAC_DEC_OK) {
			return -1;
		}
	}

	AAC_DECODER_ERROR err = aacDecoder_DecodeFrame(d->handle, out, out_samples, 0);
	if (err == AAC_DEC_NOT_ENOUGH_BITS) {
		return 0; // normal: the decoder is still filling up
	}
	if (err != AAC_DEC_OK) {
		// A concealed or dropped frame is not a reason to stop a ten-hour
		// book; only a missing stream is.
		return 0;
	}

	CStreamInfo *info = aacDecoder_GetStreamInfo(d->handle);
	if (!info || info->numChannels <= 0 || info->frameSize <= 0) {
		return 0;
	}
	d->channels = info->numChannels;
	d->sample_rate = info->sampleRate;
	d->frame_size = info->frameSize;

	int frames = info->frameSize;
	if (frames * info->numChannels > out_samples) {
		frames = out_samples / info->numChannels;
	}
	return frames;
}

void aacdec_flush(aacdec_t *d) {
	if (d && d->handle) {
		aacDecoder_SetParam(d->handle, AAC_TPDEC_CLEAR_BUFFER, 1);
	}
}

int aacdec_channels(const aacdec_t *d) { return d ? d->channels : 0; }
int aacdec_sample_rate(const aacdec_t *d) { return d ? d->sample_rate : 0; }
int aacdec_frame_size(const aacdec_t *d) { return d ? d->frame_size : 0; }
