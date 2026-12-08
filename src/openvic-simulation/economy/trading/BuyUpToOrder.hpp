#pragma once

#include <cstdint>
#include <optional>

#include "openvic-simulation/economy/trading/BuyResult.hpp"
#include "openvic-simulation/types/TypedIndices.hpp"

namespace OpenVic {
	struct GoodBuyUpToOrder {
		using actor_t = void*;
		using callback_t = void(*)(const actor_t, BuyResult const&);

	private:
		const actor_t actor;
		const callback_t after_trade;

	public:
		const std::optional<country_index_t> country_index_optional;
		const fixed_point_t max_quantity;
		const fixed_point_t money_to_spend;
		// VicFork: where the buyer is, for regional markets. Optional so upstream callers still compile.
		const std::optional<province_index_t> province_index_optional;
		// VicFork: stable identity of the actor (additions/determinism/OrderKey.hpp); markets sort by it.
		const uint64_t sort_key;

		constexpr GoodBuyUpToOrder(
			const std::optional<country_index_t> new_country_index_optional,
			const fixed_point_t new_max_quantity,
			const fixed_point_t new_money_to_spend,
			const actor_t new_actor,
			const callback_t new_after_trade,
			const std::optional<province_index_t> new_province_index_optional = std::nullopt,
			const uint64_t new_sort_key = 0
		) : country_index_optional { new_country_index_optional },
			max_quantity { new_max_quantity },
			money_to_spend { new_money_to_spend },
			province_index_optional { new_province_index_optional },
			sort_key { new_sort_key },
			actor { new_actor },
			after_trade { new_after_trade }
			{}

		constexpr void call_after_trade(BuyResult const& buy_result) const {
			after_trade(actor, buy_result);
		}

		//highest price per unit at which the buyer can afford max_quantity
		constexpr fixed_point_t get_affordable_price() const {
			return money_to_spend / max_quantity;
		}
	};

	struct BuyUpToOrder : GoodBuyUpToOrder {
	public:
		const good_index_t good_index;

		constexpr BuyUpToOrder(
			const good_index_t new_good_index,
			const std::optional<country_index_t> new_country_index_optional,
			const fixed_point_t new_max_quantity,
			const fixed_point_t new_money_to_spend,
			const actor_t new_actor,
			const callback_t new_after_trade,
			const std::optional<province_index_t> new_province_index_optional = std::nullopt,
			const uint64_t new_sort_key = 0
		) : GoodBuyUpToOrder {
				new_country_index_optional,
				new_max_quantity,
				new_money_to_spend,
				new_actor,
				new_after_trade,
				new_province_index_optional,
				new_sort_key
			},
			good_index { new_good_index }
			{}

			constexpr void call_after_trade(BuyResult const& buy_result) const {
				GoodBuyUpToOrder::call_after_trade(buy_result);
			}
	};
}