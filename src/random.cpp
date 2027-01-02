#include <random.hpp>
#include <math.hpp>
#include <system.hpp>

#include <atomic>


namespace rack {
namespace random {


namespace {


static std::atomic<uint64_t> gSeedCounter{0};


static uint64_t mix64(uint64_t x) {
	x ^= x >> 30;
	x *= 0xbf58476d1ce4e5b9ULL;
	x ^= x >> 27;
	x *= 0x94d049bb133111ebULL;
	x ^= x >> 31;
	return x;
}


/** Seeds a thread-local generator with time + a process-wide sequence so
concurrent threads never start with identical state.
*/
static void seedThreadRng(Xoroshiro128Plus& rng) {
	if (rng.isSeeded())
		return;
	double time = system::getUnixTime();
	uint64_t sec = (uint64_t) time;
	uint64_t nsec = (uint64_t) (std::fmod(time, 1.0) * 1e9);
	uint64_t seq = gSeedCounter.fetch_add(1, std::memory_order_relaxed);
	uint64_t s0 = mix64(sec ^ (seq * 0x9e3779b97f4a7c15ULL + 0x243f6a8885a308d3ULL));
	uint64_t s1 = mix64(nsec ^ ((seq + 1) * 0xbf58476d1ce4e5b9ULL + 0x13198a2e03707344ULL));
	if (s0 == 0 && s1 == 0)
		s0 = 1;
	rng.seed(s0, s1);

	// Shift state a few times due to low seed entropy
	for (int i = 0; i < 4; i++) {
		rng();
	}
}


struct ThreadRng {
	Xoroshiro128Plus rng;
	bool seeded = false;
};


static thread_local ThreadRng gThreadRng;


} // namespace


void init() {
	// Don't reset state if already seeded
	if (gThreadRng.seeded)
		return;
	seedThreadRng(gThreadRng.rng);
	gThreadRng.seeded = true;
}


Xoroshiro128Plus& local() {
	if (!gThreadRng.seeded) {
		seedThreadRng(gThreadRng.rng);
		gThreadRng.seeded = true;
	}
	return gThreadRng.rng;
}


} // namespace random
} // namespace rack
