#include "FixedPow.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>

#include "openvic-simulation/utility/Logger.hpp"

using namespace OpenVic;

namespace {
	using raw_t = int64_t;

	constexpr int Q = 30;
	constexpr raw_t ONE_Q = raw_t { 1 } << Q;
	constexpr int SHIFT_TO_Q16 = Q - fixed_point_t::PRECISION; // 14

	// ln 2 in Q30 and in Q56 (round-to-nearest of 0.6931471805599453094...).
	constexpr raw_t LN2_Q30 = 744261118;
	constexpr raw_t LN2_Q56 = 49946518145322874;
	constexpr int LN2_Q56_TO_Q30 = 56 - Q;

	// exp saturates at usable_max (2^15 = 32768, ln ~= 10.40) and is 0 well below ln(epsilon / 2).
	constexpr raw_t EXP_MAX_INPUT_Q = raw_t { 11 } << Q;
	constexpr raw_t EXP_MIN_INPUT_Q = -(raw_t { 45 } << Q);

	constexpr raw_t MAX_ABS_EXPONENT_RAW = raw_t { 1024 } << fixed_point_t::PRECISION;

	// Arithmetic right shift with round-half-up. C++20 defines >> on negatives as arithmetic.
	constexpr raw_t round_shift(const raw_t value, const int shift) {
		if (shift <= 0) {
			return value;
		}
		if (shift >= 63) {
			return 0;
		}
		return (value + (raw_t { 1 } << (shift - 1))) >> shift;
	}

	// ln(x) in Q30 for x given as a positive raw Q16 value.
	raw_t ln_q(const raw_t raw) {
		// x = 2^k * m with m in [1, 2).
		const int msb = std::bit_width(static_cast<uint64_t>(raw)) - 1;
		const int k = msb - fixed_point_t::PRECISION;
		const raw_t m = msb >= Q ? raw >> (msb - Q) : raw << (Q - msb);

		// ln m = 2 atanh(z), z = (m - 1) / (m + 1) in [0, 1/3]: z^2 <= 1/9, so the series
		// gains more than 3 bits a term and 15 terms exceed Q30.
		const raw_t z = ((m - ONE_Q) << Q) / (m + ONE_Q);
		const raw_t z2 = (z * z) >> Q;
		raw_t term = z;
		raw_t sum = z;
		for (raw_t divisor = 3; divisor <= 31; divisor += 2) {
			term = (term * z2) >> Q;
			if (term == 0) {
				break;
			}
			sum += term / divisor;
		}

		return k * LN2_Q30 + 2 * sum;
	}

	// e^t for t in Q30, returned as raw Q16, with saturation.
	raw_t exp_q_to_raw(const raw_t t) {
		if (t > EXP_MAX_INPUT_Q) {
			return fixed_point_t::usable_max.get_raw_value();
		}
		if (t < EXP_MIN_INPUT_Q) {
			return 0;
		}

		// t = n ln2 + r, |r| <= ln2 / 2. n is computed with floor division so it is exact for
		// negative t too; r uses ln2 in Q56 so the reduction adds no error at Q30.
		const raw_t shifted = t + LN2_Q30 / 2;
		raw_t n = shifted / LN2_Q30;
		if (shifted < 0 && n * LN2_Q30 != shifted) {
			--n;
		}
		const raw_t r = t - round_shift(n * LN2_Q56, LN2_Q56_TO_Q30);

		// Taylor series for e^r, |r| <= 0.35: 13 terms are below 2^-30.
		raw_t term = ONE_Q;
		raw_t sum = ONE_Q;
		for (raw_t i = 1; i <= 16; ++i) {
			term = ((term * r) >> Q) / i;
			if (term == 0) {
				break;
			}
			sum += term;
		}

		// result = sum * 2^n, in Q30; convert to Q16.
		const raw_t shift_left = n - SHIFT_TO_Q16;
		if (shift_left > 0) {
			const raw_t max_raw = fixed_point_t::usable_max.get_raw_value();
			if (shift_left >= 62 || sum > (max_raw >> shift_left)) {
				return max_raw;
			}
			return sum << shift_left;
		}
		return round_shift(sum, static_cast<int>(std::min<raw_t>(-shift_left, 63)));
	}
}

fixed_point_t additions::fp::ln(const fixed_point_t x) {
	if (OV_unlikely(x <= 0)) {
		spdlog::error_s("additions::fp::ln of non-positive value {}", x);
		return fixed_point_t::usable_min;
	}
	return fixed_point_t::parse_raw(round_shift(ln_q(x.get_raw_value()), SHIFT_TO_Q16));
}

fixed_point_t additions::fp::exp(const fixed_point_t x) {
	const raw_t raw = x.get_raw_value();
	// Range check before the shift to Q30 so the shift cannot overflow.
	if (raw > (raw_t { 11 } << fixed_point_t::PRECISION)) {
		return fixed_point_t::usable_max;
	}
	if (raw < -(raw_t { 45 } << fixed_point_t::PRECISION)) {
		return 0;
	}
	return fixed_point_t::parse_raw(exp_q_to_raw(raw << SHIFT_TO_Q16));
}

fixed_point_t additions::fp::pow(const fixed_point_t base, const fixed_point_t exponent) {
	if (exponent == 0) {
		return 1;
	}
	if (OV_unlikely(base < 0)) {
		spdlog::error_s("additions::fp::pow of negative base {} (exponent {})", base, exponent);
		return 0;
	}
	if (base == 0) {
		return exponent > 0 ? fixed_point_t::_0 : fixed_point_t::usable_max;
	}
	if (base == 1) {
		return 1;
	}
	if (exponent == 1) {
		return base;
	}

	const raw_t e_raw = std::clamp(exponent.get_raw_value(), -MAX_ABS_EXPONENT_RAW, MAX_ABS_EXPONENT_RAW);
	const raw_t ln_base = ln_q(base.get_raw_value());

	// |e_raw| <= 2^26 and |ln_base| < 2^36 (ln of the largest int64 raw value is ~32.6), so the
	// product stays below 2^62. Bail out early where it would leave exp's range anyway.
	const raw_t t = (e_raw * ln_base) >> fixed_point_t::PRECISION;
	return fixed_point_t::parse_raw(exp_q_to_raw(t));
}
