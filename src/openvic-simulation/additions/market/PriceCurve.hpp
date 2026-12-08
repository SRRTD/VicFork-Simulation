#pragma once

#include "openvic-simulation/core/object/FixedPoint.hpp"

// VicFork addition: the inventory-buffer price curve of GlobalPatrician's market (GP model 05 §5.2).
//
//   mid(s) = clamp(ref * (target / s)^eps, ref / cap, ref * cap)
//
// A merchant sector holding stock s against a target stock prices off how full its shelves are.
// Buying q units walks the curve from s down to s - q, so the cost is the integral of the curve
// over that interval; selling walks it upward.
//
// Everything is computed on the stock ratio u = s / target, which keeps every power bounded
// (inside the unclamped band, u^-eps lies in [1/cap, cap]), so fixed-point powers never saturate
// whatever the absolute size of the stock.
namespace OpenVic::additions::market {
	struct PriceCurve {
		fixed_point_t ref;    // reference ("normal") price
		fixed_point_t target; // target stock, > 0
		fixed_point_t eps;    // price sensitivity to stock, clamped to [0.2, 4]
		fixed_point_t cap;    // the price stays within [ref / cap, ref * cap], cap > 1

		static constexpr fixed_point_t MIN_EPS = fixed_point_t::_0_20;
		static constexpr fixed_point_t MAX_EPS = 4;

		// Mid price at stock s. s <= 0 gives the ceiling.
		[[nodiscard]] fixed_point_t mid(fixed_point_t stock) const;

		// Integral of mid(s) over [from, to], from <= to, in closed form and piecewise over the clamp.
		[[nodiscard]] fixed_point_t integral(fixed_point_t from, fixed_point_t to) const;

		// Stock below which the price sits at the ceiling, and above which it sits at the floor.
		[[nodiscard]] fixed_point_t stock_at_ceiling() const;
		[[nodiscard]] fixed_point_t stock_at_floor() const;

	private:
		[[nodiscard]] fixed_point_t clamped_eps() const;
	};
}
