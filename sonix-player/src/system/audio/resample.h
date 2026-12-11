#ifndef RESAMPLE_H
#define RESAMPLE_H

#include <stdint.h>

// Sample-rate conversion of interleaved S32 frames, for Bluetooth: a track at
// 44.1 kHz going to headphones that run at 48 kHz (or the other way round).
//
// Done in the player and not in alsa's plug for two reasons. The plug's
// converter is linear interpolation, which aliases audibly on cymbals; this is
// speexdsp's windowed-sinc resampler. And with the conversion here, every track
// reaches the Bluetooth PCM at the headphones' one rate, so a stream held across
// a switch of track (bt_hold_for_switch in audio.c) suits the next track
// whatever rate that track is, and the link is never released and acquired
// again for a change of rate.
//
// The device build only: on the host there is no Bluetooth, and
// resampler_new() returns NULL.

typedef struct resampler resampler_t;

// `quality` 0 (cheapest) to 10 (best). NULL on failure.
resampler_t *resampler_new(int channels, int in_rate, int out_rate, int quality);

// Converts `frames` frames in `buf` in place and returns how many come out.
// `buf` must have room for `cap_frames` frames, at least
// resampler_out_frames(frames). The count carries across calls; the result
// can be 0 for a very short block. -1 on failure (out of memory).
int resampler_s32(resampler_t *r, int32_t *buf, int frames, int cap_frames);

// The most frames `frames` input frames can give.
int resampler_out_frames(const resampler_t *r, int frames);

// Forgets the history: after a seek, or a pause that rewound the decoder.
void resampler_reset(resampler_t *r);

void resampler_free(resampler_t *r);

#endif
