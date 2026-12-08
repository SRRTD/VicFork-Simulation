#include <nanobench.h>

#include <array>
#include <cstdint>
#include <optional>

#include "openvic-simulation/additions/math/FixedPow.hpp"
#include "openvic-simulation/core/memory/Vector.hpp"
#include "openvic-simulation/core/object/Colour.hpp"
#include "openvic-simulation/core/object/FixedPoint.hpp"
#include "openvic-simulation/core/stl/containers/TypedSpan.hpp"
#include "openvic-simulation/economy/GoodDefinition.hpp"
#include "openvic-simulation/economy/trading/GoodMarket.hpp"
#include "openvic-simulation/misc/GameRulesManager.hpp"
#include "openvic-simulation/types/TypedIndices.hpp"

#include <snitch/snitch_macros_test_case.hpp>

// VicFork: baselines for the regional-market work.
//
// "Upstream world market" times one day of upstream's GoodMarket clearing at roughly Vic2 scale, so
// the regional markets of phase 1 have a number to beat. Scale (assumptions, adjust when real
// numbers are measured from a loaded Vic2 game): about 30,000 pops in 2,700 provinces, each buying
// about 10 goods, gives about 6,000 buy orders per good per day across 50 goods; about 3,000 sell
// orders per good from RGOs and artisans; 200 countries.
//
// "fp::pow" times the one transcendental call a GlobalPatrician-style market makes per region and
// good per day (the stock-to-price curve), so its cost at 100 regions x 50 goods is visible.

using namespace OpenVic;

namespace {
	constexpr size_t BUY_ORDERS_PER_GOOD = 6000;
	constexpr size_t SELL_ORDERS_PER_GOOD = 3000;
	constexpr size_t COUNTRIES = 200;
	constexpr size_t GOODS = 50;

	// Small deterministic generator so every run places the same orders.
	struct Lcg {
		uint64_t state;
		uint64_t next() {
			state = state * 6364136223846793005ULL + 1442695040888963407ULL;
			return state >> 33;
		}
		fixed_point_t uniform(fixed_point_t lo, fixed_point_t hi) {
			const int64_t span = (hi - lo).get_raw_value();
			return lo + fixed_point_t::parse_raw(static_cast<int64_t>(next() % static_cast<uint64_t>(span)));
		}
	};

	void ignore_buy(void*, BuyResult const&) {}
	void ignore_sell(void*, SellResult const&, memory::vector<fixed_point_t>&) {}

	GoodCategory bench_category { "bench_category", good_category_index_t { 0 } };
	GoodDefinition bench_good {
		"bench_good", colour_rgb_t {}, good_index_t { 0 }, bench_category,
		fixed_point_t { 2 }, true, true, false, false
	};
}

TEST_CASE("VicFork market baseline", "[benchmarks][benchmark-vicfork-market]") {
	GameRulesManager game_rules_manager {};
	GoodMarket market { game_rules_manager, bench_good };

	memory::vector<fixed_point_t> country_map_0(COUNTRIES), country_map_1(COUNTRIES);
	TypedSpan<country_index_t, fixed_point_t> span_0 { country_map_0 };
	TypedSpan<country_index_t, fixed_point_t> span_1 { country_map_1 };
	std::array<memory::vector<fixed_point_t>, GoodMarket::VECTORS_FOR_EXECUTE_ORDERS> reusable_vectors;

	Lcg rng { 42 };
	int dummy_actor = 0;

	ankerl::nanobench::Bench bench;
	bench.title("VicFork market baseline").relative(false).minEpochIterations(5);

	// One good's day; multiply by GOODS for a whole day of upstream clearing.
	bench.run("Upstream world market, 1 good, 6000 buys + 3000 sells", [&] {
		for (size_t i = 0; i < BUY_ORDERS_PER_GOOD; ++i) {
			const fixed_point_t quantity = rng.uniform(fixed_point_t::_0_01, 5);
			market.add_buy_up_to_order({
				std::optional<country_index_t> { country_index_t(rng.next() % COUNTRIES) },
				quantity,
				quantity * rng.uniform(1, 4),
				&dummy_actor,
				ignore_buy
			});
		}
		for (size_t i = 0; i < SELL_ORDERS_PER_GOOD; ++i) {
			market.add_market_sell_order({
				std::optional<country_index_t> { country_index_t(rng.next() % COUNTRIES) },
				rng.uniform(fixed_point_t::_0_01, 10),
				&dummy_actor,
				ignore_sell
			});
		}
		market.execute_orders(span_0, span_1, reusable_vectors);
	});

	fixed_point_t sink = 0;
	bench.batch(100 * GOODS).run("fp::pow, 100 regions x 50 goods", [&] {
		for (size_t i = 0; i < 100 * GOODS; ++i) {
			sink += additions::fp::pow(rng.uniform(fixed_point_t::_0_10, 10), rng.uniform(fixed_point_t::_0_10, 3));
		}
	});
	ankerl::nanobench::doNotOptimizeAway(sink);
}

#include "openvic-simulation/additions/market/RegionalMarkets.hpp"

TEST_CASE("VicFork regional markets, 100 regions x 50 goods", "[benchmarks][benchmark-vicfork-market]") {
	using namespace OpenVic::additions::market;
	constexpr size_t REGIONS = 100;
	constexpr size_t GRID = 10; // regions on a 10 x 10 grid, routes to the 4 neighbours

	memory::vector<GoodParams> goods(GOODS);
	RegionalMarkets markets { REGIONS, goods };
	Lcg rng { 7 };
	for (size_t r = 0; r < REGIONS; ++r) {
		markets.set_market_cash(r, 20000);
		markets.set_trader_cash(r, 20000);
		for (size_t g = 0; g < GOODS; ++g) {
			markets.set_line(r, g, rng.uniform(100, 400), rng.uniform(5, 30));
		}
		if (r % GRID + 1 < GRID) {
			markets.add_route(r, r + 1, 2, rng.uniform(fixed_point_t::_0_10, 2));
		}
		if (r + GRID < REGIONS) {
			markets.add_route(r, r + GRID, 2, rng.uniform(fixed_point_t::_0_10, 2));
		}
	}

	ankerl::nanobench::Bench bench;
	bench.title("VicFork regional markets").relative(false).minEpochIterations(20);
	// A day: each region buys and sells every good once (standing in for pops, RGOs and artisans,
	// which will place many orders; the per-order cost is the buy/sell call), then the daily tick.
	bench.run("1 day: 100 regions x 50 goods, buy + sell + tick", [&] {
		for (size_t r = 0; r < REGIONS; ++r) {
			for (size_t g = 0; g < GOODS; ++g) {
				markets.sell(r, g, rng.uniform(1, 12));
				markets.buy(r, g, rng.uniform(1, 12), 500);
			}
		}
		markets.daily_tick();
	});
}

TEST_CASE("VicFork regional markets, pooled orders at Vic2 scale", "[benchmarks][benchmark-vicfork-market]") {
	using namespace OpenVic::additions::market;
	constexpr size_t REGIONS = 100;
	constexpr size_t GRID = 10;
	// About 6000 buys and 3000 sells per good per day across the map, as in the upstream baseline.
	constexpr size_t BUYS_PER_LINE = BUY_ORDERS_PER_GOOD / REGIONS;
	constexpr size_t SELLS_PER_LINE = SELL_ORDERS_PER_GOOD / REGIONS;

	memory::vector<GoodParams> goods(GOODS);
	RegionalMarkets markets { REGIONS, goods };
	Lcg rng { 11 };
	for (size_t r = 0; r < REGIONS; ++r) {
		markets.set_market_cash(r, 20000);
		markets.set_trader_cash(r, 20000);
		for (size_t g = 0; g < GOODS; ++g) {
			markets.set_line(r, g, rng.uniform(100, 400), rng.uniform(5, 30));
		}
		if (r % GRID + 1 < GRID) {
			markets.add_route(r, r + 1, 2, rng.uniform(fixed_point_t::_0_10, 2));
		}
		if (r + GRID < REGIONS) {
			markets.add_route(r, r + GRID, 2, rng.uniform(fixed_point_t::_0_10, 2));
		}
	}

	ankerl::nanobench::Bench bench;
	bench.title("VicFork regional markets, pooled").relative(false).minEpochIterations(10);
	bench.run("1 day: 300k buys + 150k sells pooled, clear + tick", [&] {
		for (size_t r = 0; r < REGIONS; ++r) {
			for (size_t g = 0; g < GOODS; ++g) {
				for (size_t k = 0; k < SELLS_PER_LINE; ++k) {
					markets.place_sell(r, g, rng.uniform(fixed_point_t::_0_01, fixed_point_t::_0_50));
				}
				for (size_t k = 0; k < BUYS_PER_LINE; ++k) {
					markets.place_buy(r, g, rng.uniform(fixed_point_t::_0_01, fixed_point_t::_0_50), rng.uniform(1, 10));
				}
			}
		}
		markets.clear_orders();
		markets.daily_tick();
	});
}
