#include "src/system/core/rng.h"

#include <fcntl.h>
#include <stdbool.h>
#include <time.h>
#include <unistd.h>

// xoshiro256** (Blackman and Vigna, public domain): fast, 64-bit output, and
// good in every bit, which rand() is not.
static uint64_t state[4];
static bool seeded;

static uint64_t rotl(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }

static uint64_t next(void) {
	uint64_t result = rotl(state[1] * 5, 7) * 9;
	uint64_t t = state[1] << 17;
	state[2] ^= state[0];
	state[3] ^= state[1];
	state[1] ^= state[2];
	state[0] ^= state[3];
	state[2] ^= t;
	state[3] = rotl(state[3], 45);
	return result;
}

// splitmix64, to spread a seed over the whole state.
static uint64_t splitmix(uint64_t *x) {
	uint64_t z = (*x += 0x9E3779B97F4A7C15ull);
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
	return z ^ (z >> 31);
}

void rng_reseed(void) {
	uint64_t seed[2] = {0, 0};
	bool got = false;
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		got = read(fd, seed, sizeof(seed)) == (ssize_t)sizeof(seed);
		close(fd);
	}
	// Without the pool (it is always there on the player; this is for an odd
	// host), the monotonic clock in nanoseconds and the pid, which at least
	// differ from one deal to the next.
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	if (!got) {
		seed[0] = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
		seed[1] = (uint64_t)getpid();
	}

	// Mixed into what is there rather than replacing it, so a reseed can only
	// add randomness.
	uint64_t x = seed[0] ^ (seeded ? next() : 0);
	uint64_t y = seed[1] ^ (uint64_t)ts.tv_nsec;
	state[0] ^= splitmix(&x);
	state[1] ^= splitmix(&x);
	state[2] ^= splitmix(&y);
	state[3] ^= splitmix(&y);
	if (!(state[0] | state[1] | state[2] | state[3])) {
		state[0] = 1; // the one state xoshiro cannot leave
	}
	seeded = true;
}

size_t rng_below(size_t n) {
	if (n == 0) {
		return 0;
	}
	if (!seeded) {
		rng_reseed();
	}
	// Rejection sampling: drop the top sliver of the range that does not divide
	// evenly by n, so every value in [0, n) is exactly as likely.
	uint64_t limit = UINT64_MAX - (UINT64_MAX % n);
	uint64_t r;
	do {
		r = next();
	} while (r >= limit);
	return (size_t)(r % n);
}
