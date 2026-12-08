#include <array>
#include <cstdint>
#include <optional>

#include "openvic-simulation/core/memory/Vector.hpp"
#include "openvic-simulation/core/object/Colour.hpp"
#include "openvic-simulation/core/object/FixedPoint.hpp"
#include "openvic-simulation/core/stl/containers/TypedSpan.hpp"
#include "openvic-simulation/economy/GoodDefinition.hpp"
#include "openvic-simulation/economy/trading/GoodMarket.hpp"
#include "openvic-simulation/misc/GameRulesManager.hpp"
#include "openvic-simulation/types/TypedIndices.hpp"

#include <snitch/snitch_macros_check.hpp>
#include <snitch/snitch_macros_test_case.hpp>

// VicFork: golden run of upstream's GoodMarket.
//
// The regional markets will sit behind a game rule. With that rule off, VicFork must behave exactly
// like upstream. This test replays 60 days of seeded orders through upstream's GoodMarket, under
// both upstream rule sets, and pins a hash of every price and every fill. If it fails after a merge
// from upstream, upstream changed its market: re-pin after reading their change. If it fails after
// a VicFork change, the flag-off path is no longer upstream's.

using namespace OpenVic;

namespace {
	constexpr size_t COUNTRIES = 8;
	constexpr int DAYS = 60;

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

	// FNV-1a over raw fixed-point values.
	struct Hash {
		uint64_t value = 14695981039346656037ULL;
		void add(const int64_t raw) {
			for (int byte = 0; byte < 8; ++byte) {
				value ^= static_cast<uint64_t>(raw >> (8 * byte)) & 0xFF;
				value *= 1099511628211ULL;
			}
		}
	};

	Hash* current_hash = nullptr;

	void record_buy(void*, BuyResult const& result) {
		current_hash->add(result.quantity_bought.get_raw_value());
		current_hash->add(result.money_spent_total.get_raw_value());
		current_hash->add(result.money_spent_on_imports.get_raw_value());
	}
	void record_sell(void*, SellResult const& result, memory::vector<fixed_point_t>&) {
		current_hash->add(result.quantity_sold.get_raw_value());
		current_hash->add(result.money_gained.get_raw_value());
	}

	GoodCategory golden_category { "golden_category", good_category_index_t { 0 } };
	GoodDefinition golden_good {
		"golden_good", colour_rgb_t {}, good_index_t { 0 }, golden_category,
		fixed_point_t { 2 }, true, true, false, false
	};

	uint64_t run_golden(const bool use_exponential_price_changes) {
		GameRulesManager rules {};
		rules.set_use_exponential_price_changes(use_exponential_price_changes);
		GoodMarket market { rules, golden_good };

		memory::vector<fixed_point_t> map_0(COUNTRIES), map_1(COUNTRIES);
		TypedSpan<country_index_t, fixed_point_t> span_0 { map_0 };
		TypedSpan<country_index_t, fixed_point_t> span_1 { map_1 };
		std::array<memory::vector<fixed_point_t>, GoodMarket::VECTORS_FOR_EXECUTE_ORDERS> vectors;

		Hash hash;
		current_hash = &hash;
		Lcg rng { 2026 };
		int actor = 0;
		int days_up = 0, days_down = 0;

		for (int day = 0; day < DAYS; ++day) {
			// Demand swings with a 20-day cycle so prices move both ways.
			const fixed_point_t demand_scale = (day / 10) % 2 == 0 ? fixed_point_t::_0_50 : fixed_point_t { 3 };
			for (int i = 0; i < 40; ++i) {
				// Draw into locals first: MSVC does not evaluate braced-init-lists left to right.
				const fixed_point_t quantity = rng.uniform(fixed_point_t::_0_10, 2) * demand_scale;
				const country_index_t buyer(static_cast<size_t>(rng.next() % COUNTRIES)); // parentheses: MSVC rejects the narrowing in braces
				const fixed_point_t price = rng.uniform(1, 5);
				market.add_buy_up_to_order({
					std::optional<country_index_t> { buyer },
					quantity,
					quantity * price,
					&actor,
					record_buy
				});
			}
			for (int i = 0; i < 20; ++i) {
				const std::optional<country_index_t> country = i % 5 == 0
					? std::nullopt
					: std::optional<country_index_t> { country_index_t(rng.next() % COUNTRIES) };
				const fixed_point_t quantity = rng.uniform(fixed_point_t::_0_10, 3);
				market.add_market_sell_order({ country, quantity, &actor, record_sell });
			}
			market.execute_orders(span_0, span_1, vectors);
			hash.add(market.get_price().get_raw_value());
			hash.add(market.get_quantity_traded_yesterday().get_raw_value());
			days_up += market.get_price_change_yesterday() > 0;
			days_down += market.get_price_change_yesterday() < 0;
		}

		// The scenario must exercise price moves in both directions, or the pin proves little.
		CHECK(days_up > 0);
		CHECK(days_down > 0);

		current_hash = nullptr;
		return hash.value;
	}
}

TEST_CASE("VicFork golden: upstream GoodMarket under Victoria 2 rules", "[additions][market-golden]") {
	CHECK(run_golden(false) == 18209098973973009662ULL);
}

TEST_CASE("VicFork golden: upstream GoodMarket under exponential pricing", "[additions][market-golden]") {
	CHECK(run_golden(true) == 7973551231002347353ULL);
}

TEST_CASE("VicFork golden: replay is deterministic", "[additions][market-golden]") {
	CHECK(run_golden(false) == run_golden(false));
	CHECK(run_golden(true) == run_golden(true));
}

namespace {
	struct ActorResult {
		int64_t bought = 0, spent = 0, sold = 0, gained = 0;
	};

	void record_actor_buy(void* actor, BuyResult const& result) {
		ActorResult& r = *static_cast<ActorResult*>(actor);
		r.bought += result.quantity_bought.get_raw_value();
		r.spent += result.money_spent_total.get_raw_value();
	}
	void record_actor_sell(void* actor, SellResult const& result, memory::vector<fixed_point_t>&) {
		ActorResult& r = *static_cast<ActorResult*>(actor);
		r.sold += result.quantity_sold.get_raw_value();
		r.gained += result.money_gained.get_raw_value();
	}

	// Runs one scarce day with orders placed in the given sequence; returns each actor's result.
	std::array<ActorResult, 30> run_day_in_order(std::array<size_t, 30> const& sequence) {
		GameRulesManager rules {};
		GoodMarket market { rules, golden_good };
		memory::vector<fixed_point_t> map_0(COUNTRIES), map_1(COUNTRIES);
		TypedSpan<country_index_t, fixed_point_t> span_0 { map_0 };
		TypedSpan<country_index_t, fixed_point_t> span_1 { map_1 };
		std::array<memory::vector<fixed_point_t>, GoodMarket::VECTORS_FOR_EXECUTE_ORDERS> vectors;
		std::array<ActorResult, 30> results {};
		for (const size_t actor : sequence) {
			const uint64_t key = actor + 1;
			if (actor < 20) {
				// Buyers with uneven quantities and budgets, so rounding remainders matter.
				// Every third buyer wants little but could pay for much more, so several buyers hit their
				// cap during rationing; upstream's capping loop is where arrival order can matter.
				const bool capped = actor % 3 == 0;
				const fixed_point_t quantity = capped
					? fixed_point_t::parse_raw(2000 + 911 * static_cast<int64_t>(actor))
					: fixed_point_t::parse_raw(40000 + 7919 * static_cast<int64_t>(actor));
				const fixed_point_t budget = capped ? quantity * 400 : quantity * 3;
				market.add_buy_up_to_order({
					std::nullopt, quantity, budget, &results[actor], record_actor_buy, std::nullopt, key
				});
			} else {
				const fixed_point_t quantity = fixed_point_t::parse_raw(30011 + 10477 * static_cast<int64_t>(actor - 20));
				market.add_market_sell_order({ std::nullopt, quantity, &results[actor], record_actor_sell, std::nullopt, key });
			}
		}
		market.execute_orders(span_0, span_1, vectors);
		return results;
	}
}

TEST_CASE("VicFork determinism: GoodMarket results don't depend on order arrival", "[additions][determinism]") {
	std::array<size_t, 30> forward {}, backward {}, interleaved {};
	for (size_t i = 0; i < 30; ++i) {
		forward[i] = i;
		backward[i] = 29 - i;
		interleaved[i] = (i * 7) % 30; // 7 is coprime with 30, so this is a permutation
	}
	const std::array<ActorResult, 30> a = run_day_in_order(forward);
	const std::array<ActorResult, 30> b = run_day_in_order(backward);
	const std::array<ActorResult, 30> c = run_day_in_order(interleaved);
	for (size_t i = 0; i < 30; ++i) {
		CHECK(a[i].bought == b[i].bought);
		CHECK(a[i].spent == b[i].spent);
		CHECK(a[i].sold == b[i].sold);
		CHECK(a[i].gained == b[i].gained);
		CHECK(a[i].bought == c[i].bought);
		CHECK(a[i].spent == c[i].spent);
		CHECK(a[i].sold == c[i].sold);
		CHECK(a[i].gained == c[i].gained);
	}
}
