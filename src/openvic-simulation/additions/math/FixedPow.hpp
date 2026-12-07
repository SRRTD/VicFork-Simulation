#pragma once

#include "openvic-simulation/core/object/FixedPoint.hpp"

// VicFork addition: deterministic natural log, exponential and power for fixed_point_t.
//
// GlobalPatrician-style inventory pricing needs P = P_ref * (S_target / S)^epsilon and its integral,
// which upstream's fixed-point library cannot express (it has sqrt and a LUT exp, but no ln or pow).
//
// Everything here is integer arithmetic on int64_t, so results are bit-identical on every platform
// and compiler, which multiplayer lockstep requires. Internally values are carried in Q30 (30
// fractional bits) and rounded to fixed_point_t's Q16 once at the end. Measured against long double
// (tests/src/additions/math/FixedPow.cpp): within 2 ULPs (2^-15) or 2e-7 relative, whichever is
// larger. Results saturate at fixed_point_t::usable_max (32768), as elsewhere in the simulation.
namespace OpenVic::additions::fp {
	// ln(x). Requires x > 0; returns fixed_point_t::usable_min and logs an error otherwise.
	[[nodiscard]] fixed_point_t ln(fixed_point_t x);

	// e^x. Saturates to fixed_point_t::usable_max on overflow and to 0 when the result is below
	// half an epsilon.
	[[nodiscard]] fixed_point_t exp(fixed_point_t x);

	// base^exponent for base >= 0.
	// - base == 0: returns 0 for exponent > 0, 1 for exponent == 0, usable_max for exponent < 0.
	// - base < 0: logs an error and returns 0 (fractional powers of negatives are not real).
	// - |exponent| is clamped to 1024; any larger exponent saturates anyway for base != 1.
	[[nodiscard]] fixed_point_t pow(fixed_point_t base, fixed_point_t exponent);
}
