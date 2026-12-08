#include "PriceCurve.hpp"

#include <algorithm>

#include "openvic-simulation/additions/math/FixedPow.hpp"

using namespace OpenVic;
using namespace OpenVic::additions::market;

namespace afp = OpenVic::additions::fp;

fixed_point_t PriceCurve::clamped_eps() const {
	return std::clamp(eps, MIN_EPS, MAX_EPS);
}

fixed_point_t PriceCurve::stock_at_ceiling() const {
	// ref * (target / s)^eps = ref * cap  <=>  s = target * cap^(-1/eps)
	return target * afp::pow(cap, -(fixed_point_t::_1 / clamped_eps()));
}

fixed_point_t PriceCurve::stock_at_floor() const {
	return target * afp::pow(cap, fixed_point_t::_1 / clamped_eps());
}

fixed_point_t PriceCurve::mid(const fixed_point_t stock) const {
	const fixed_point_t ceiling = ref * cap;
	if (stock <= 0 || target <= 0) {
		return ceiling;
	}
	const fixed_point_t floor = ref / cap;
	const fixed_point_t lo = stock_at_ceiling();
	const fixed_point_t hi = stock_at_floor();
	if (stock <= lo) {
		return ceiling;
	}
	if (stock >= hi) {
		return floor;
	}
	// Inside the band, u = stock / target lies in [cap^(-1/eps), cap^(1/eps)], so u^-eps is in
	// [1/cap, cap] and cannot saturate.
	const fixed_point_t u = stock / target;
	return std::clamp(ref * afp::pow(u, -clamped_eps()), floor, ceiling);
}

fixed_point_t PriceCurve::integral(const fixed_point_t from, const fixed_point_t to) const {
	if (to <= from) {
		return 0;
	}
	if (target <= 0) {
		return ref * cap * (to - from);
	}
	const fixed_point_t e = clamped_eps();
	const fixed_point_t lo = stock_at_ceiling();
	const fixed_point_t hi = stock_at_floor();

	fixed_point_t total = 0;

	// Below lo the price is the ceiling.
	if (from < lo) {
		total += ref * cap * (std::min(to, lo) - from);
	}

	// Between lo and hi: ref * target * integral of u^-eps du, u = s / target.
	const fixed_point_t m0 = std::max(from, lo);
	const fixed_point_t m1 = std::min(to, hi);
	if (m1 > m0) {
		const fixed_point_t u0 = m0 / target;
		const fixed_point_t u1 = m1 / target;
		const fixed_point_t one_minus_e = fixed_point_t::_1 - e;
		fixed_point_t normalized;
		if (one_minus_e.abs() < fixed_point_t::_0_01) {
			// eps ~= 1: the antiderivative is ln u.
			normalized = afp::ln(m1) - afp::ln(m0); // = ln(u1 / u0); m0 >= lo > 0, and no division by target to underflow
		} else {
			normalized = (afp::pow(u1, one_minus_e) - afp::pow(u0, one_minus_e)) / one_minus_e;
		}
		total += ref * (target * normalized);
	}

	// Above hi the price is the floor.
	if (to > hi) {
		total += ref / cap * (to - std::max(from, hi));
	}

	return total;
}
