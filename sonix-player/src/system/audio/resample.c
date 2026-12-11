#include "src/system/audio/resample.h"

#include <stdlib.h>

#ifdef HOST_BUILD

resampler_t *resampler_new(int channels, int in_rate, int out_rate, int quality) {
	(void)channels;
	(void)in_rate;
	(void)out_rate;
	(void)quality;
	return NULL;
}

int resampler_s32(resampler_t *r, int32_t *buf, int frames, int cap_frames) {
	(void)r;
	(void)buf;
	(void)cap_frames;
	return frames;
}

int resampler_out_frames(const resampler_t *r, int frames) {
	(void)r;
	return frames;
}

void resampler_reset(resampler_t *r) { (void)r; }

void resampler_free(resampler_t *r) { (void)r; }

#else

#include <speex/speex_resampler.h>

struct resampler {
	SpeexResamplerState *st;
	int channels;
	int in_rate;
	int out_rate;
	float *in;
	float *out;
	int in_cap;	 // frames
	int out_cap; // frames
};

resampler_t *resampler_new(int channels, int in_rate, int out_rate, int quality) {
	if (channels < 1 || in_rate <= 0 || out_rate <= 0) {
		return NULL;
	}
	if (quality < SPEEX_RESAMPLER_QUALITY_MIN) {
		quality = SPEEX_RESAMPLER_QUALITY_MIN;
	}
	if (quality > SPEEX_RESAMPLER_QUALITY_MAX) {
		quality = SPEEX_RESAMPLER_QUALITY_MAX;
	}
	resampler_t *r = calloc(1, sizeof(*r));
	if (!r) {
		return NULL;
	}
	int err = 0;
	r->st = speex_resampler_init((spx_uint32_t)channels, (spx_uint32_t)in_rate, (spx_uint32_t)out_rate, quality, &err);
	if (!r->st || err != RESAMPLER_ERR_SUCCESS) {
		free(r);
		return NULL;
	}
	// Without this the first output is the filter's delay line, in zeros: a
	// few milliseconds of silence ahead of every track and every seek.
	speex_resampler_skip_zeros(r->st);
	r->channels = channels;
	r->in_rate = in_rate;
	r->out_rate = out_rate;
	return r;
}

int resampler_out_frames(const resampler_t *r, int frames) {
	if (!r) {
		return frames;
	}
	// Rounded up, plus what the filter can still be holding back from the
	// previous block.
	return (int)(((int64_t)frames * r->out_rate + r->in_rate - 1) / r->in_rate) + 16;
}

static int grow(float **p, int *cap, int frames, int channels) {
	if (frames <= *cap) {
		return 0;
	}
	float *bigger = realloc(*p, (size_t)frames * (size_t)channels * sizeof(float));
	if (!bigger) {
		return -1;
	}
	*p = bigger;
	*cap = frames;
	return 0;
}

int resampler_s32(resampler_t *r, int32_t *buf, int frames, int cap_frames) {
	if (!r || frames <= 0) {
		return frames < 0 ? 0 : frames;
	}
	int out_max = resampler_out_frames(r, frames);
	if (out_max > cap_frames) {
		out_max = cap_frames;
	}
	if (grow(&r->in, &r->in_cap, frames, r->channels) < 0 || grow(&r->out, &r->out_cap, out_max, r->channels) < 0) {
		return -1;
	}

	int samples = frames * r->channels;
	const float scale_in = 1.0f / 2147483648.0f;
	for (int i = 0; i < samples; i++) {
		r->in[i] = (float)buf[i] * scale_in;
	}

	spx_uint32_t in_len = (spx_uint32_t)frames;
	spx_uint32_t out_len = (spx_uint32_t)out_max;
	speex_resampler_process_interleaved_float(r->st, r->in, &in_len, r->out, &out_len);

	// Back to S32, clipped: the filter's ripple can take a full-scale sample a
	// hair past full scale, and an overflowing int32 is a full-scale click of
	// the opposite sign.
	int out_samples = (int)out_len * r->channels;
	for (int i = 0; i < out_samples; i++) {
		float v = r->out[i] * 2147483648.0f;
		if (v >= 2147483647.0f) {
			buf[i] = INT32_MAX;
		} else if (v <= -2147483648.0f) {
			buf[i] = INT32_MIN;
		} else {
			buf[i] = (int32_t)v;
		}
	}
	return (int)out_len;
}

void resampler_reset(resampler_t *r) {
	if (!r) {
		return;
	}
	speex_resampler_reset_mem(r->st);
	speex_resampler_skip_zeros(r->st);
}

void resampler_free(resampler_t *r) {
	if (!r) {
		return;
	}
	speex_resampler_destroy(r->st);
	free(r->in);
	free(r->out);
	free(r);
}

#endif
