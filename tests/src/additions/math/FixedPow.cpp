#include "openvic-simulation/additions/math/FixedPow.hpp"

#include <cmath>
#include <cstdint>

#include "openvic-simulation/core/object/FixedPoint.hpp"

#include <snitch/snitch_macros_check.hpp>
#include <snitch/snitch_macros_test_case.hpp>

using namespace OpenVic;
namespace afp = OpenVic::additions::fp;

namespace {
	constexpr long double ULP = 1.0L / 65536.0L;
	const long double USABLE_MAX = static_cast<long double>(fixed_point_t::usable_max.get_raw_value()) * ULP;

	long double to_ld(const fixed_point_t x) {
		return static_cast<long double>(x.get_raw_value()) * ULP;
	}

	// Allowed error: 2 ULPs absolute (the input itself is only known to half an ULP, and the result
	// is rounded once), or 2e-7 relative for large results where Q16 rounding is no longer the limit.
	bool close(const fixed_point_t actual, const long double expected) {
		const long double error = std::fabs(to_ld(actual) - expected);
		return error <= 2 * ULP || error <= 2e-7L * std::fabs(expected);
	}
}

TEST_CASE("additions::fp::ln matches long double", "[additions][fixed_pow]") {
	// Sweep raw values geometrically from epsilon to near usable_max.
	for (int64_t raw = 1; raw < (int64_t { 1 } << 62); raw = raw + raw / 7 + 1) {
		const fixed_point_t x = fixed_point_t::parse_raw(raw);
		CHECK(close(afp::ln(x), std::log(to_ld(x))));
	}
	CHECK(afp::ln(1) == 0);
}

TEST_CASE("additions::fp::exp matches long double", "[additions][fixed_pow]") {
	for (int64_t raw = -(int64_t { 12 } << 16); raw <= (int64_t { 12 } << 16); raw += 997) {
		const fixed_point_t x = fixed_point_t::parse_raw(raw);
		const long double expected = std::exp(to_ld(x));
		if (expected >= USABLE_MAX) {
			CHECK(afp::exp(x) == fixed_point_t::usable_max);
		} else {
			CHECK(close(afp::exp(x), expected));
		}
	}
	CHECK(afp::exp(0) == 1);
	CHECK(afp::exp(11) == fixed_point_t::usable_max);
	CHECK(afp::exp(-50) == 0);
}

TEST_CASE("additions::fp::pow matches long double", "[additions][fixed_pow]") {
	// Bases and exponents in the range inventory pricing uses: stock ratios 0.01..100 and price
	// elasticities 0.1..4, plus the 1 - epsilon of the integrated price curve (negative).
	for (int64_t base_raw = 655; base_raw <= (int64_t { 100 } << 16); base_raw = base_raw + base_raw / 5 + 1) {
		for (int64_t exp_raw = -(int64_t { 3 } << 16); exp_raw <= (int64_t { 4 } << 16); exp_raw += 6553) {
			const fixed_point_t base = fixed_point_t::parse_raw(base_raw);
			const fixed_point_t exponent = fixed_point_t::parse_raw(exp_raw);
			const long double expected = std::pow(to_ld(base), to_ld(exponent));
			if (expected >= USABLE_MAX) {
				CHECK(afp::pow(base, exponent) == fixed_point_t::usable_max);
			} else {
				CHECK(close(afp::pow(base, exponent), expected));
			}
		}
	}
}

TEST_CASE("additions::fp::pow edge cases", "[additions][fixed_pow]") {
	CHECK(afp::pow(5, 0) == 1);
	CHECK(afp::pow(0, 0) == 1);
	CHECK(afp::pow(0, 2) == 0);
	CHECK(afp::pow(0, -1) == fixed_point_t::usable_max);
	CHECK(afp::pow(1, 1000) == 1);
	CHECK(afp::pow(7, 1) == 7);
	CHECK(afp::pow(2, 10) == 1024);
	CHECK(afp::pow(4, fixed_point_t::_0_50) == 2);
	CHECK(afp::pow(10, 100) == fixed_point_t::usable_max);
}

TEST_CASE("additions::fp results are pinned (determinism)", "[additions][fixed_pow]") {
	// Integer-only arithmetic: these raw values must be identical on every platform and compiler.
	// If an intentional change to the algorithm moves them, update the pins in the same commit.
	CHECK(afp::ln(10).get_raw_value() == 150902);
	CHECK(afp::exp(fixed_point_t::_0_50).get_raw_value() == 108051);
	CHECK(afp::pow(3, fixed_point_t::parse_raw(98304)).get_raw_value() == 340535);
}
