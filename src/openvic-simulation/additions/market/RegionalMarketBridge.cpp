#include "RegionalMarketBridge.hpp"

#include <algorithm>
#include <chrono>
#include <atomic>
#include <thread>
#include <mutex>
#include <numeric>
#include <utility>

#include "openvic-simulation/economy/GoodDefinition.hpp"
#include "openvic-simulation/economy/GoodInstance.hpp"
#include "openvic-simulation/map/MapDefinition.hpp"
#include "openvic-simulation/map/ProvinceDefinition.hpp"
#include "openvic-simulation/map/Region.hpp"
#include "openvic-simulation/utility/Logger.hpp"

using namespace OpenVic;
using namespace OpenVic::additions::market;

bool RegionalMarketBridge::initialise(MapDefinition const& map, GoodDefinitionManager const& good_manager, const BridgeParams new_params) {
	params = new_params;
	markets.reset();
	bootstrapped = false;

	// Regions: every non-meta state region, in registry order (deterministic).
	memory::vector<Region const*> regions;
	for (Region const& region : map.get_regions()) {
		if (!region.is_meta && !region.get_provinces().empty()) {
			regions.push_back(&region);
		}
	}
	if (regions.empty()) {
		spdlog::error_s("VicFork regional markets: the map has no state regions; keeping the world market.");
		return false;
	}
	region_count = regions.size();
	const size_t sea_hub = region_count;

	province_to_region.assign(map.get_province_definition_count(), -1);
	for (size_t r = 0; r < regions.size(); ++r) {
		for (ProvinceDefinition const& province : regions[r]->get_provinces()) {
			province_to_region[type_safe::get(province.index)] = static_cast<int32_t>(r);
		}
	}

	memory::vector<GoodParams> goods;
	base_prices.clear();
	for (GoodDefinition const& good : good_manager.get_good_definitions()) {
		base_prices.push_back(good.base_price);
		GoodParams g {};
		g.petty_share = good.is_tradeable ? fixed_point_t::_1 : fixed_point_t::_0;
		goods.push_back(g);
	}
	markets = std::make_unique<RegionalMarkets>(region_count + 1, std::move(goods));

	// Land routes: regions whose provinces share a land or strait adjacency.
	memory::vector<uint8_t> linked((region_count + 1) * (region_count + 1), 0);
	size_t land_routes = 0, sea_routes = 0;
	for (size_t r = 0; r < regions.size(); ++r) {
		ProvinceDefinition const& here = regions[r]->get_provinces().front();
		bool has_port = false;
		for (ProvinceDefinition const& province : regions[r]->get_provinces()) {
			has_port |= province.has_port();
			for (ProvinceDefinition::adjacency_t const& adjacency : province.get_adjacencies()) {
				using type_t = ProvinceDefinition::adjacency_t::type_t;
				if (adjacency.get_type() != type_t::LAND && adjacency.get_type() != type_t::STRAIT) {
					continue;
				}
				const int32_t other = province_to_region[type_safe::get(adjacency.get_to().index)];
				if (other < 0 || static_cast<size_t>(other) == r) {
					continue;
				}
				const size_t lo = std::min(r, static_cast<size_t>(other)), hi = std::max(r, static_cast<size_t>(other));
				if (linked[lo * (region_count + 1) + hi]) {
					continue;
				}
				linked[lo * (region_count + 1) + hi] = 1;
				ProvinceDefinition const& there = regions[other]->get_provinces().front();
				const fixed_point_t distance = map.calculate_distance_between(here, there);
				const uint32_t days = std::max<int64_t>(1, (distance / params.distance_per_day).ceil<int64_t>());
				markets->add_route(lo, hi, days, distance * params.land_carriage_per_distance);
				++land_routes;
			}
		}
		if (has_port) {
			markets->add_route(r, sea_hub, params.sea_days, params.sea_carriage);
			++sea_routes;
		}
	}

	SPDLOG_INFO(
		"VicFork regional markets: {} regions, {} land routes, {} ports linked to the sea hub, {} goods.",
		region_count, land_routes, sea_routes, markets->get_good_count()
	);
	return true;
}

std::optional<size_t> RegionalMarketBridge::get_region_of(const province_index_t province) const {
	const size_t i = type_safe::get(province);
	if (i >= province_to_region.size() || province_to_region[i] < 0) {
		return std::nullopt;
	}
	return static_cast<size_t>(province_to_region[i]);
}

size_t RegionalMarketBridge::region_for(const std::optional<province_index_t> province) const {
	if (province.has_value()) {
		const std::optional<size_t> region = get_region_of(*province);
		if (region.has_value()) {
			return *region;
		}
	}
	return region_count; // the sea hub stands in for anything without a place
}

void RegionalMarketBridge::place_buy(BuyUpToOrder&& order) {
	const std::lock_guard<spin_mutex> guard { lock };
	buys.push_back(std::move(order));
}

void RegionalMarketBridge::place_sell(MarketSellOrder&& order, memory::vector<fixed_point_t>&) {
	const std::lock_guard<spin_mutex> guard { lock };
	sells.push_back(std::move(order));
}

void RegionalMarketBridge::execute(GoodInstanceManager& good_instances) {
	if (!is_active()) {
		return;
	}
	const size_t good_count = markets->get_good_count();
	using clock = std::chrono::steady_clock;
	auto lap = [last = clock::now()](uint64_t& into) mutable {
		const clock::time_point now = clock::now();
		into += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now - last).count());
		last = now;
	};
	++timings.days;
	timings.buy_orders += buys.size();
	timings.sell_orders += sells.size();

	// Orders arrive from many threads in no fixed order. Sort them by content so the pooled
	// clearing sees the same sequence on every run: bucket by line with a counting sort, then
	// order each bucket by quantity and budget. Keys are computed once; a comparator that
	// recomputed them cost ~100 ms a day at Vic2 scale.
	const size_t line_count = (region_count + 1) * good_count;
	struct Key {
		uint64_t actor; // sort_key: who placed the order, independent of thread timing
		int64_t a, b;
		size_t index;
		bool operator<(Key const& o) const {
			return actor != o.actor ? actor < o.actor : a != o.a ? a < o.a : b != o.b ? b < o.b : index < o.index;
		}
	};
	auto sort_by_line = [line_count](memory::vector<size_t> const& line_of, memory::vector<Key>& keys, memory::vector<size_t>& out) {
		memory::vector<size_t> start(line_count + 1, 0);
		for (const size_t l : line_of) {
			++start[l + 1];
		}
		for (size_t l = 0; l < line_count; ++l) {
			start[l + 1] += start[l];
		}
		memory::vector<Key> sorted(keys.size());
		memory::vector<size_t> cursor(start.begin(), start.end() - 1);
		for (size_t i = 0; i < keys.size(); ++i) {
			sorted[cursor[line_of[i]]++] = keys[i];
		}
		for (size_t l = 0; l < line_count; ++l) {
			std::sort(sorted.begin() + start[l], sorted.begin() + start[l + 1]);
		}
		out.resize(sorted.size());
		for (size_t i = 0; i < sorted.size(); ++i) {
			out[i] = sorted[i].index;
		}
	};
	memory::vector<size_t> buy_order, sell_order;
	{
		memory::vector<size_t> line_of(buys.size());
		memory::vector<Key> keys(buys.size());
		for (size_t i = 0; i < buys.size(); ++i) {
			BuyUpToOrder const& o = buys[i];
			line_of[i] = region_for(o.province_index_optional) * good_count + type_safe::get(o.good_index);
			keys[i] = { o.sort_key, o.max_quantity.get_raw_value(), o.money_to_spend.get_raw_value(), i };
		}
		sort_by_line(line_of, keys, buy_order);
		line_of.assign(sells.size(), 0);
		keys.resize(sells.size());
		for (size_t i = 0; i < sells.size(); ++i) {
			MarketSellOrder const& o = sells[i];
			line_of[i] = region_for(o.province_index_optional) * good_count + type_safe::get(o.good_index);
			keys[i] = { o.sort_key, o.quantity.get_raw_value(), 0, i };
		}
		sort_by_line(line_of, keys, sell_order);
	}
	lap(timings.sort_ns);

	if (!bootstrapped && (!buys.empty() || !sells.empty())) {
		bootstrap();
	}

	memory::vector<size_t> buy_tickets(buys.size(), SIZE_MAX), sell_tickets(sells.size(), SIZE_MAX);
	memory::vector<fixed_point_t> demand(good_count), supply(good_count), traded(good_count);
	for (const size_t i : sell_order) {
		MarketSellOrder const& o = sells[i];
		const size_t g = type_safe::get(o.good_index);
		supply[g] += o.quantity;
		if (good_instances.get_good_instance_by_index(o.good_index)->get_is_available()) {
			sell_tickets[i] = markets->place_sell(region_for(o.province_index_optional), g, o.quantity);
		}
	}
	for (const size_t i : buy_order) {
		BuyUpToOrder const& o = buys[i];
		const size_t g = type_safe::get(o.good_index);
		demand[g] += o.max_quantity;
		if (good_instances.get_good_instance_by_index(o.good_index)->get_is_available()) {
			buy_tickets[i] = markets->place_buy(region_for(o.province_index_optional), g, o.max_quantity, o.money_to_spend);
		}
	}
	markets->clear_orders();
	lap(timings.clear_ns);

	// Answer each order through its callback. Goods run in parallel, as upstream's per-good
	// clearing does, so the callbacks see the same concurrency they were written for; within a
	// good the order is the sorted one.
	memory::vector<memory::vector<size_t>> sells_by_good(good_count), buys_by_good(good_count);
	for (const size_t i : sell_order) {
		sells_by_good[type_safe::get(sells[i].good_index)].push_back(i);
	}
	for (const size_t i : buy_order) {
		buys_by_good[type_safe::get(buys[i].good_index)].push_back(i);
	}
	std::atomic<size_t> next_good { 0 };
	auto answer_goods = [&]() {
		memory::vector<fixed_point_t> reusable_vector;
		for (size_t g = next_good++; g < good_count; g = next_good++) {
			for (const size_t i : sells_by_good[g]) {
				MarketSellOrder const& o = sells[i];
				const Fill fill = sell_tickets[i] == SIZE_MAX ? Fill {} : markets->get_sell_result(sell_tickets[i]);
				if (fill.units <= 0) {
					// Upstream reports an empty fill this way, and pops warn about zero amounts otherwise.
					o.call_after_trade(SellResult::no_sales_result(o.good_index), reusable_vector);
					continue;
				}
				o.call_after_trade({ o.good_index, fill.units, fill.money }, reusable_vector);
			}
			for (const size_t i : buys_by_good[g]) {
				BuyUpToOrder const& o = buys[i];
				const Fill fill = buy_tickets[i] == SIZE_MAX ? Fill {} : markets->get_buy_result(buy_tickets[i]);
				if (fill.units <= 0 || fill.money <= 0) {
					o.call_after_trade(BuyResult::no_purchase_result(o.good_index));
					continue;
				}
				traded[g] += fill.units;
				// Imports are not tracked yet (phase 2), so no tariff is charged.
				o.call_after_trade({ o.good_index, fill.units, fill.money, fixed_point_t::_0 });
			}
		}
	};
	const size_t worker_count = std::min<size_t>(good_count, std::max(1u, std::thread::hardware_concurrency()));
	{
		memory::vector<std::jthread> workers;
		for (size_t w = 1; w < worker_count; ++w) {
			workers.emplace_back(answer_goods);
		}
		answer_goods();
	}
	buys.clear();
	sells.clear();
	lap(timings.callbacks_ns);

	markets->daily_tick();
	lap(timings.tick_ns);

	// World figures per good: regional mid prices weighted by where the goods are (stock), so
	// the world price is what goods actually cost where they can be bought. Weighting by
	// throughput instead let empty importing regions, priced at the ceiling, drag the world
	// price up even for goods in glut (cotton went to 2.8x base with no demand at all).
	for (size_t g = 0; g < good_count; ++g) {
		fixed_point_t weighted = 0, weight = 0;
		for (size_t r = 0; r <= region_count; ++r) {
			const fixed_point_t w = markets->get_stock(r, g);
			weighted += markets->get_mid(r, g) * w;
			weight += w;
		}
		GoodInstance& instance = *good_instances.get_good_instance_by_index(good_index_t(g));
		const fixed_point_t price = weight > 0 ? weighted / weight : instance.get_price();
		instance.set_from_regional_markets(price, demand[g], supply[g], traded[g]);
	}
	lap(timings.publish_ns);
}

void RegionalMarketBridge::bootstrap() {
	// Stock each market with 30 days of its first day's supply, at the good's base price, and give
	// its merchants and traders 30 days of the larger of demand and supply in cash.
	const size_t good_count = markets->get_good_count();
	const size_t line_count = (region_count + 1) * good_count;
	memory::vector<fixed_point_t> flow(line_count);
	for (BuyUpToOrder const& o : buys) {
		flow[region_for(o.province_index_optional) * good_count + type_safe::get(o.good_index)] += o.max_quantity;
	}
	memory::vector<fixed_point_t> supplied(line_count);
	for (MarketSellOrder const& o : sells) {
		supplied[region_for(o.province_index_optional) * good_count + type_safe::get(o.good_index)] += o.quantity;
	}
	bootstrapped = true;
	if (base_prices.empty()) {
		return;
	}
	for (size_t r = 0; r <= region_count; ++r) {
		fixed_point_t turnover = 0;
		for (size_t g = 0; g < good_count; ++g) {
			const size_t i = r * good_count + g;
			// Stock only what is actually produced here: goods nobody makes start scarce, so their
			// price signals artisans to make them instead of selling out of created stock.
			// Throughput is what is demanded here, not what is made: seeding it from supply told
			// producing regions they had buyers for a month and held raw-good prices up.
			markets->set_line(r, g, params.bootstrap_cover_days * supplied[i] + 1, base_prices[g], flow[i]);
			turnover += std::max(flow[i], supplied[i]) * base_prices[g];
		}
		markets->set_market_cash(r, params.bootstrap_cover_days * turnover + 1);
		markets->set_trader_cash(r, params.bootstrap_cover_days * turnover + 1);
	}
}
