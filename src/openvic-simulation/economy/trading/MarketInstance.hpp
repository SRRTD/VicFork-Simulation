#pragma once

#include "openvic-simulation/core/memory/Vector.hpp"
#include "openvic-simulation/core/object/FixedPoint.hpp"
#include "openvic-simulation/types/TypedIndices.hpp"

namespace OpenVic::additions::market {
	class RegionalMarketBridge;
}

namespace OpenVic {
	struct BuyUpToOrder;
	struct CountryDefines;
	struct GoodInstance;
	struct GoodInstanceManager;
	struct MarketSellOrder;
	struct ThreadPool;

	struct MarketInstance {
	private:
		ThreadPool& thread_pool;
		CountryDefines const& country_defines;
		GoodInstanceManager& good_instance_manager;
		// VicFork: when set and active, orders go to the regional markets instead of the world market.
		additions::market::RegionalMarketBridge* regional_market_bridge = nullptr;
	public:
		constexpr MarketInstance(
			ThreadPool& new_thread_pool,
			CountryDefines const& new_country_defines,
			GoodInstanceManager& new_good_instance_manager
		) : thread_pool { new_thread_pool },
			country_defines { new_country_defines },
			good_instance_manager { new_good_instance_manager } {}

		bool get_is_available(const good_index_t good_index) const;
		fixed_point_t get_max_next_price(const good_index_t good_index) const;
		fixed_point_t get_min_next_price(const good_index_t good_index) const;
		fixed_point_t get_max_money_to_allocate_to_buy_quantity(const good_index_t good_index, const fixed_point_t quantity) const;
		GoodInstance const& get_good_instance(const good_index_t good_index) const;
		void place_buy_up_to_order(BuyUpToOrder&& buy_up_to_order);
		void place_market_sell_order(MarketSellOrder&& market_sell_order, memory::vector<fixed_point_t>& reusable_vector);
		void set_regional_market_bridge(additions::market::RegionalMarketBridge* bridge) { regional_market_bridge = bridge; }
		[[nodiscard]] bool uses_regional_markets() const;
		void execute_orders();
		void record_price_history();
	};
}
