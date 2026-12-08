#pragma once

#include <cstdint>
#include <memory>
#include <optional>

#include "openvic-simulation/additions/market/RegionalMarkets.hpp"
#include "openvic-simulation/core/memory/Vector.hpp"
#include "openvic-simulation/core/object/FixedPoint.hpp"
#include "openvic-simulation/core/thread/SpinMutex.hpp"
#include "openvic-simulation/economy/trading/BuyUpToOrder.hpp"
#include "openvic-simulation/economy/trading/MarketSellOrder.hpp"
#include "openvic-simulation/types/TypedIndices.hpp"

// VicFork addition: connects the simulation's orders to RegionalMarkets.
//
// Market regions are Vic2's own state regions (map/region.txt), plus one sea hub that every region
// with a port trades with, standing in for seaborne trade until phase 3 adds routes by sea. Land
// routes join regions whose provinces touch. Orders are routed by the province they come from,
// pooled, cleared once a day, and answered through each order's own callback, so pops, RGOs,
// artisans and national stockpiles work unchanged.
//
// Known simplifications of this first build, all to be replaced:
// - On the first day each market is stocked with 30 days of the larger of its demand and supply,
//   and its merchants and traders get 30 days of turnover in cash. That money and those goods are
//   created, not taken from anyone.
// - Imports are reported as zero, so tariffs collect nothing (counter taxes are phase 2).
// - Carriage is a flat rate per map distance; railways and steamships don't change it yet.
namespace OpenVic {
	struct GoodDefinitionManager;
	struct GoodInstanceManager;
	struct MapDefinition;
}

namespace OpenVic::additions::market {
	struct BridgeParams {
		fixed_point_t land_carriage_per_distance = fixed_point_t::parse_raw(131); // ~0.002 per map unit and unit weight
		fixed_point_t distance_per_day = 100;                                     // map units travelled per day
		fixed_point_t sea_carriage = fixed_point_t::_0_50;                        // flat, port to sea hub
		uint32_t sea_days = 10;
		fixed_point_t bootstrap_cover_days = 30;
	};

	// Wall-clock time spent in each phase of execute(), summed over days. Diagnostics only.
	struct BridgeTimings {
		uint64_t sort_ns = 0, clear_ns = 0, callbacks_ns = 0, tick_ns = 0, publish_ns = 0;
		size_t days = 0, buy_orders = 0, sell_orders = 0;
	};

	class RegionalMarketBridge {
	public:
		RegionalMarketBridge() = default;

		// Builds regions and routes from the loaded map. Returns false if the map has no usable regions.
		bool initialise(MapDefinition const& map, GoodDefinitionManager const& goods, BridgeParams params = {});
		[[nodiscard]] bool is_active() const { return markets != nullptr; }

		// Thread safe.
		void place_buy(BuyUpToOrder&& order);
		void place_sell(MarketSellOrder&& order, memory::vector<fixed_point_t>& reusable_vector);

		// Clears the day's orders, runs the markets' day, and publishes world figures per good.
		void execute(GoodInstanceManager& good_instances);

		[[nodiscard]] size_t get_region_count() const { return region_count; }
		[[nodiscard]] std::optional<size_t> get_region_of(province_index_t province) const;
		[[nodiscard]] RegionalMarkets const* get_markets() const { return markets.get(); }
		[[nodiscard]] BridgeTimings const& get_timings() const { return timings; }

	private:
		std::unique_ptr<RegionalMarkets> markets;
		size_t region_count = 0; // land regions; the sea hub is region_count
		BridgeParams params;
		memory::vector<int32_t> province_to_region;
		memory::vector<fixed_point_t> base_prices;
		bool bootstrapped = false;
		BridgeTimings timings;

		spin_mutex lock;
		memory::vector<BuyUpToOrder> buys;
		memory::vector<MarketSellOrder> sells;

		[[nodiscard]] size_t region_for(std::optional<province_index_t> province) const;
		void bootstrap();
	};
}
