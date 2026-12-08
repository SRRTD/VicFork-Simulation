#pragma once

#include <cstdint>

// VicFork addition: a random seed per province and day. Upstream gave each of 32 work bundles one
// random stream shared by all its provinces, so one extra draw anywhere shifted every later
// province in the bundle, and results depended on how provinces were grouped. Seeding from the
// province and the date keeps each province's randomness to itself.
namespace OpenVic::additions::determinism {
	constexpr uint64_t splitmix64(uint64_t x) {
		x += 0x9E3779B97F4A7C15ULL;
		x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
		x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
		return x ^ (x >> 31);
	}

	constexpr uint64_t province_day_seed(const uint64_t game_seed, const uint64_t province_index, const int64_t day) {
		return splitmix64(game_seed ^ splitmix64(province_index ^ splitmix64(static_cast<uint64_t>(day))));
	}
}
