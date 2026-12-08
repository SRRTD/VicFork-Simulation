#include "openvic-simulation/additions/market/PriceCurve.hpp"
#include "openvic-simulation/additions/market/RegionalMarkets.hpp"

#include <cstdint>

#include "openvic-simulation/core/object/FixedPoint.hpp"

#include <snitch/snitch_macros_check.hpp>
#include <snitch/snitch_macros_test_case.hpp>

using namespace OpenVic;
using namespace OpenVic::additions::market;

namespace {
	fixed_point_t fx(const double value) {
		return fixed_point_t::parse_raw(static_cast<int64_t>(value * 65536.0 + (value < 0 ? -0.5 : 0.5)));
	}
	double dbl(const fixed_point_t value) {
		return static_cast<double>(value.get_raw_value()) / 65536.0;
	}

	// One good: a staple with GP's grain-like parameters, scaled down.
	memory::vector<GoodParams> one_good() {
		return { GoodParams { .cover_days = 30, .min_stock = 1, .sensitivity = fx(1.2), .spoilage = 0, .weight = 1, .petty_share = 1 } };
	}

	struct Scenario {
		RegionalMarkets markets;
		fixed_point_t produced = 0, consumed = 0, paid_to_producers = 0, paid_by_consumers = 0;

		// Region 0 produces, region 1 consumes; both start at the same price and stock.
		explicit Scenario(bool with_route, fixed_point_t carriage = 1)
			: markets { 2, one_good() } {
			for (size_t r = 0; r < 2; ++r) {
				markets.set_line(r, 0, 300, 10);
				markets.set_market_cash(r, 5000);
				markets.set_trader_cash(r, 5000);
			}
			if (with_route) {
				markets.add_route(0, 1, 2, carriage);
			}
		}

		void day(fixed_point_t production = 12, fixed_point_t consumption = 10) {
			const Fill sold = markets.sell(0, 0, production);
			produced += sold.units;
			paid_to_producers += sold.money;
			const Fill bought = markets.buy(1, 0, consumption, 1000);
			consumed += bought.units;
			paid_by_consumers += bought.money;
			markets.daily_tick();
		}

		fixed_point_t total_cash() const {
			fixed_point_t total = markets.get_carriage_paid();
			for (size_t r = 0; r < 2; ++r) {
				total += markets.get_market_cash(r) + markets.get_trader_cash(r);
			}
			return total;
		}
	};
}

TEST_CASE("PriceCurve prices off the stock", "[additions][regional-market]") {
	const PriceCurve curve { .ref = 10, .target = 100, .eps = 1, .cap = 6 };
	CHECK(curve.mid(100) == 10);
	CHECK(curve.mid(50) > curve.mid(100));
	CHECK(curve.mid(200) < curve.mid(100));
	CHECK(curve.mid(0) == 60);
	CHECK(curve.mid(1) == 60);         // clamped at the ceiling
	CHECK(curve.mid(100000) == fixed_point_t { 10 } / 6); // clamped at the floor
}

TEST_CASE("PriceCurve integral matches a numerical sum", "[additions][regional-market]") {
	for (const double eps : { 0.3, 0.8, 1.0, 1.2, 2.5 }) {
		const PriceCurve curve { .ref = 10, .target = 100, .eps = fx(eps), .cap = 6 };
		// Spans that cross the ceiling, the band and the floor.
		for (const auto [a, b] : { std::pair { 1.0, 40.0 }, std::pair { 40.0, 150.0 }, std::pair { 90.0, 110.0 }, std::pair { 150.0, 2000.0 } }) {
			double sum = 0;
			const int steps = 4000;
			const double h = (b - a) / steps;
			for (int k = 0; k < steps; ++k) {
				sum += dbl(curve.mid(fx(a + (k + 0.5) * h))) * h;
			}
			const double got = dbl(curve.integral(fx(a), fx(b)));
			CHECK(std::abs(got - sum) <= 0.002 * sum + 0.01);
		}
	}
}

TEST_CASE("Buying walks the price curve and pays the merchants", "[additions][regional-market]") {
	RegionalMarkets markets { 1, one_good() };
	markets.set_line(0, 0, 300, 10);
	markets.set_market_cash(0, 1000);

	const fixed_point_t small = markets.quote_buy(0, 0, 1);
	const fixed_point_t large = markets.quote_buy(0, 0, 100);
	CHECK(small > markets.get_mid(0, 0)); // pays the spread
	CHECK(large > small * 100);           // slippage: later units cost more

	const Fill fill = markets.buy(0, 0, 100, large);
	CHECK(fill.units == 100);
	CHECK(fill.money == large);
	CHECK(markets.get_stock(0, 0) == 200);
	CHECK(markets.get_market_cash(0) == 1000 + large);

	markets.daily_tick();
	CHECK(markets.get_mid(0, 0) > 10); // less stock, higher price
}

TEST_CASE("A budget limits a purchase and cash limits a sale", "[additions][regional-market]") {
	RegionalMarkets markets { 1, one_good() };
	markets.set_line(0, 0, 300, 10);
	markets.set_market_cash(0, 50);

	const Fill bought = markets.buy(0, 0, 100, 20);
	CHECK(bought.money <= 20);
	CHECK(bought.units < 3);

	const Fill sold = markets.sell(0, 0, 100);
	CHECK(sold.money <= 70); // the merchants' cash, 50 + 20 at most
	// Merchants far below their target cash bid far below the mid (GP's liquidity rule): a small
	// market cannot absorb a large consignment at a fair price.
	CHECK(sold.money < sold.units * 2);
}

TEST_CASE("Shortage raises the price and glut lowers it", "[additions][regional-market]") {
	Scenario short_market { false };
	Scenario glut_market { false };
	for (int day = 0; day < 120; ++day) {
		short_market.markets.buy(0, 0, 12, 1000);
		short_market.markets.daily_tick();
		glut_market.markets.sell(0, 0, 12);
		glut_market.markets.daily_tick();
	}
	CHECK(short_market.markets.get_mid(0, 0) > 20);
	CHECK(glut_market.markets.get_mid(0, 0) < 7);
}

TEST_CASE("Trade between neighbours narrows the price gap to about the carriage", "[additions][regional-market]") {
	Scenario isolated { false };
	Scenario connected { true, 1 };
	for (int day = 0; day < 365; ++day) {
		isolated.day();
		connected.day();
	}
	const double isolated_gap = dbl(isolated.markets.get_mid(1, 0) - isolated.markets.get_mid(0, 0));
	const double connected_gap = dbl(connected.markets.get_mid(1, 0) - connected.markets.get_mid(0, 0));
	CHECK(isolated_gap > 20);
	CHECK(connected_gap > 0);
	// Carriage is 1 a unit and both spreads are a few percent of a ~10 price, so a gap of a few
	// units is what traders leave on the table.
	CHECK(connected_gap < 5);
	CHECK(connected.consumed > isolated.consumed);
}

TEST_CASE("Regional markets conserve goods and money", "[additions][regional-market]") {
	Scenario s { true, 1 };
	const fixed_point_t start_goods = s.markets.get_stock(0, 0) + s.markets.get_stock(1, 0);
	const fixed_point_t start_cash = s.total_cash();
	for (int day = 0; day < 200; ++day) {
		s.day();
	}
	const fixed_point_t goods_now = s.markets.get_stock(0, 0) + s.markets.get_stock(1, 0) + s.markets.get_goods_in_transit(0);
	CHECK(goods_now == start_goods + s.produced - s.consumed - s.markets.get_goods_spoiled(0));
	// Money only moves between accounts: what came in from consumers less what went to producers.
	CHECK(s.total_cash() == start_cash + s.paid_by_consumers - s.paid_to_producers);
}

TEST_CASE("Route order does not change the outcome", "[additions][regional-market]") {
	// A hub with two identical neighbours, routes listed in either order.
	auto run = [](bool reversed) {
		RegionalMarkets m { 3, one_good() };
		for (size_t r = 0; r < 3; ++r) {
			m.set_line(r, 0, 300, 10);
			m.set_market_cash(r, 5000);
			m.set_trader_cash(r, 5000);
		}
		if (reversed) {
			m.add_route(0, 2, 1, 1);
			m.add_route(0, 1, 1, 1);
		} else {
			m.add_route(0, 1, 1, 1);
			m.add_route(0, 2, 1, 1);
		}
		for (int day = 0; day < 100; ++day) {
			m.sell(0, 0, 20);
			m.buy(1, 0, 10, 1000);
			m.buy(2, 0, 10, 1000);
			m.daily_tick();
		}
		return std::pair { m.get_stock(1, 0), m.get_stock(2, 0) };
	};
	const auto forward = run(false);
	const auto backward = run(true);
	CHECK(forward.first == backward.first);
	CHECK(forward.second == backward.second);
	// The twins end alike: within a hundredth of a unit.
	CHECK((forward.first - forward.second).abs() < fixed_point_t::_0_01);
}

TEST_CASE("Regional market run is pinned (determinism)", "[additions][regional-market]") {
	Scenario s { true, 1 };
	for (int day = 0; day < 200; ++day) {
		s.day();
	}
	uint64_t hash = 14695981039346656037ULL;
	for (const fixed_point_t v : { s.markets.get_mid(0, 0), s.markets.get_mid(1, 0), s.markets.get_stock(0, 0),
		s.markets.get_stock(1, 0), s.markets.get_trader_cash(0), s.markets.get_carriage_paid() }) {
		for (int byte = 0; byte < 8; ++byte) {
			hash ^= static_cast<uint64_t>(v.get_raw_value() >> (8 * byte)) & 0xFF;
			hash *= 1099511628211ULL;
		}
	}
	CHECK(hash == 1410512385174494885ULL);
}


TEST_CASE("Pooled orders: one order clears like a direct trade", "[additions][regional-market]") {
	RegionalMarkets direct { 1, one_good() }, pooled { 1, one_good() };
	for (RegionalMarkets* m : { &direct, &pooled }) {
		m->set_line(0, 0, 300, 10);
		m->set_market_cash(0, 1000);
	}
	const Fill d = direct.buy(0, 0, 50, 10000);
	const size_t ticket = pooled.place_buy(0, 0, 50, 10000);
	pooled.clear_orders();
	CHECK(pooled.get_buy_result(ticket).units == d.units);
	CHECK(pooled.get_buy_result(ticket).money == d.money);
	CHECK(pooled.get_stock(0, 0) == direct.get_stock(0, 0));
}

TEST_CASE("Pooled orders: equal buyers pay the same, whoever comes first", "[additions][regional-market]") {
	RegionalMarkets m { 1, one_good() };
	m.set_line(0, 0, 300, 10);
	m.set_market_cash(0, 1000);
	const size_t first = m.place_buy(0, 0, 40, 10000);
	const size_t second = m.place_buy(0, 0, 40, 10000);
	m.clear_orders();
	CHECK(m.get_buy_result(first).units == m.get_buy_result(second).units);
	CHECK((m.get_buy_result(first).money - m.get_buy_result(second).money).abs() <= fixed_point_t::epsilon * 2);
}

TEST_CASE("Pooled orders: shortage is rationed pro rata and budgets bind", "[additions][regional-market]") {
	RegionalMarkets m { 1, one_good() };
	m.set_line(0, 0, 60, 10);
	m.set_market_cash(0, 1000);
	const size_t big = m.place_buy(0, 0, 90, 100000);
	const size_t small = m.place_buy(0, 0, 30, 100000);
	const size_t poor = m.place_buy(0, 0, 30, 20);
	m.clear_orders();
	// 150 asked of 60 in stock: each gets 60/150 of what it asked, unless its budget binds.
	CHECK((m.get_buy_result(big).units - 36).abs() < fixed_point_t::_0_01);
	CHECK((m.get_buy_result(small).units - 12).abs() < fixed_point_t::_0_01);
	CHECK(m.get_buy_result(poor).money <= 20);
	CHECK(m.get_buy_result(poor).units < 12);
}

TEST_CASE("Pooled orders conserve goods and money", "[additions][regional-market]") {
	RegionalMarkets m { 1, one_good() };
	m.set_line(0, 0, 300, 10);
	m.set_market_cash(0, 3000);
	fixed_point_t goods_in = 0, goods_out = 0, money_in = 0, money_out = 0;
	for (int day = 0; day < 50; ++day) {
		memory::vector<size_t> buys, sells;
		for (int k = 0; k < 7; ++k) {
			sells.push_back(m.place_sell(0, 0, fx(1.3 + k)));
			buys.push_back(m.place_buy(0, 0, fx(2.1 + k), fx(15.0 + 7 * k)));
		}
		m.clear_orders();
		for (const size_t t : sells) {
			goods_in += m.get_sell_result(t).units;
			money_out += m.get_sell_result(t).money;
		}
		for (const size_t t : buys) {
			goods_out += m.get_buy_result(t).units;
			money_in += m.get_buy_result(t).money;
		}
		m.daily_tick();
	}
	CHECK(m.get_stock(0, 0) == 300 + goods_in - goods_out);
	CHECK(m.get_market_cash(0) == 3000 + money_in - money_out);
}

TEST_CASE("Years of glut keep prices positive and the reference price in its band", "[additions][regional-market]") {
	// Regression: on Vic2 data the reference price fell 0.5% a day for years until prices rounded
	// to zero and ln(0) was taken (crash in year 5 of the agents harness).
	RegionalMarkets markets { 1, one_good() };
	markets.set_line(0, 0, 300, fx(0.05));
	markets.set_market_cash(0, 1000000);
	for (int day = 0; day < 5 * 365; ++day) {
		markets.sell(0, 0, 500);           // far more than anyone wants
		markets.buy(0, 0, fx(0.5), 1000);  // a trickle of sales keeps the reference price learning
		markets.daily_tick();
		CHECK(markets.get_mid(0, 0) > 0);
	}
	const MarketParams defaults {};
	CHECK(markets.get_ref_price(0, 0) >= fx(0.05) / defaults.ref_band);
	CHECK(markets.get_mid(0, 0) > 0);
}
