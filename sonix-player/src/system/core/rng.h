#ifndef RNG_H
#define RNG_H

#include <stddef.h>
#include <stdint.h>

// The player's random numbers: shuffle deals and random albums.
//
// rand() seeded with time() is not enough here. The C library's generator is
// weak in its low bits, which is what `rand() % n` keeps, and a clock seed
// repeats: the player starts within the same few seconds of every boot, and a
// board without a set clock starts at the same second every time, so the
// first deal after a boot was the same deal. This one is reseeded from the
// kernel's entropy pool (/dev/urandom) every time a shuffle is dealt.

// Mixes fresh kernel entropy into the generator. Cheap: one 16-byte read.
void rng_reseed(void);

// A uniform integer in [0, n), without the bias of a plain modulo. n == 0
// gives 0.
size_t rng_below(size_t n);

#endif // RNG_H
