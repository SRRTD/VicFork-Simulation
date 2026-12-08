#pragma once

#include <optional>

#include <cstddef>
#include <cstdint>

#include "openvic-simulation/additions/market/PriceCurve.hpp"
#include "openvic-simulation/core/memory/Vector.hpp"
#include "openvic-simulation/core/object/FixedPoint.hpp"

// VicFork addition: regional inventory markets with trade between neighbouring regions, after
// GlobalPatrician's market (GP model 05 §5.1-5.3).
//
// Each region has one market per good, run by its merchants. They hold stock and cash. Everyone
// else trades with them: buyers take stock at the ask, sellers are paid the bid, and large orders
// walk the price curve (PriceCurve). Prices are not solved from an equilibrium: they follow the
// stock the merchants can see. Traders move goods between neighbouring regions when the price gap
// pays for carriage, so price gaps shrink to roughly the cost of carriage.
//
// Phase 1 scope (see the design doc): no taxes, no origin tracking, no carrier capacity, no
// long-distance trade. Everything is fixed point and iterates in index order, so a run is
// deterministic; trade is planned from the state at the start of the day, so the order of routes
// does not change the outcome.
namespace OpenVic::additions::market {
	struct GoodParams {
		fixed_point_t cover_days = 30;  // target stock = cover_days * daily throughput + min_stock
		fixed_point_t min_stock = 1;
		fixed_point_t sensitivity = 1;  // eps of the price curve
		fixed_point_t spoilage = 0;     // share of stock lost per day
		fixed_point_t weight = 1;       // carriage is paid per unit of weight
		fixed_point_t petty_share = 1;  // 0 keeps the good out of trade between regions
	};

	struct MarketParams {
		fixed_point_t price_cap = 6;                                          // GP price_cap
		fixed_point_t spread_base = fixed_point_t::parse_raw(1311);           // GP 0.02
		fixed_point_t spread_vol = fixed_point_t::_0_50;                      // GP spread_vol
		fixed_point_t spread_liquidity = fixed_point_t::_0_10;                // GP spread_liquidity
		fixed_point_t max_spread = fixed_point_t::_0_50;
		fixed_point_t market_cash_days = 30;                                  // GP market_cash_days
		fixed_point_t throughput_ema_days = 30;                               // GP throughput_ema_days
		fixed_point_t volatility_ema_days = 30;                               // GP volatility_ema_days
		fixed_point_t ref_price_adapt = fixed_point_t::_0_01;                 // GP ref_price_adapt
		fixed_point_t ref_price_max_step = fixed_point_t::parse_raw(328);    // GP 0.005
		fixed_point_t petty_intensity = 2;                                    // GP petty_intensity
		fixed_point_t storage_cover = 4;                                      // GP storage_cover
		fixed_point_t route_stock_share = fixed_point_t::_0_25;               // GP: a quarter per route
		// Pooled buys worth less than this get nothing: dust fills round to zero cost when buyers
		// split them (VicFork; GP has no pooling).
		fixed_point_t min_fill_money = fixed_point_t::parse_raw(128);         // ~0.002
		// The reference price stays within anchor / ref_band .. anchor * ref_band. GP lets "normal"
		// drift without bound; over years of glut it decayed 0.5% a day until prices rounded to zero
		// in fixed point (VicFork).
		fixed_point_t ref_band = 16;
	};

	struct Fill {
		fixed_point_t units;
		fixed_point_t money;
	};

	class RegionalMarkets {
	public:
		RegionalMarkets(size_t region_count, memory::vector<GoodParams> goods, MarketParams params = {});

		// A two-way route between neighbouring regions.
		void add_route(size_t region_a, size_t region_b, uint32_t days, fixed_point_t carriage_per_weight);

		// Initial state. Throughput starts at what the stock would cover.
		// Without a throughput, the line assumes its stock is cover_days of demand.
		void set_line(
			size_t region, size_t good, fixed_point_t stock, fixed_point_t ref_price,
			std::optional<fixed_point_t> throughput = std::nullopt
		);
		void set_market_cash(size_t region, fixed_point_t cash);
		void set_trader_cash(size_t region, fixed_point_t cash);

		// Cost of buying, and value of selling, `units` now, without trading.
		[[nodiscard]] fixed_point_t quote_buy(size_t region, size_t good, fixed_point_t units) const;
		[[nodiscard]] fixed_point_t quote_sell(size_t region, size_t good, fixed_point_t units) const;

		// Buy up to `units` for at most `budget`. Unfilled demand still counts toward throughput.
		Fill buy(size_t region, size_t good, fixed_point_t units, fixed_point_t budget);
		// Sell up to `units`. Limited by storage room and by the merchants' cash.
		Fill sell(size_t region, size_t good, fixed_point_t units);

		// Pooled orders. The simulation places thousands of orders per market per day; walking the
		// curve for each one is slow and favours whoever comes first. Placed orders are cleared
		// together by clear_orders(): all sells into a line at one price, then all buys from it at
		// one price, each the average over the whole pooled quantity. Returns a ticket.
		size_t place_buy(size_t region, size_t good, fixed_point_t units, fixed_point_t budget);
		size_t place_sell(size_t region, size_t good, fixed_point_t units);
		// Clears every pooled order. Results stay readable until the next clear_orders().
		void clear_orders();
		[[nodiscard]] Fill get_buy_result(size_t ticket) const { return buy_orders[ticket].result; }
		[[nodiscard]] Fill get_sell_result(size_t ticket) const { return sell_orders[ticket].result; }

		// One day: arrivals, trade departures, spoilage, then new prices.
		void daily_tick();

		[[nodiscard]] size_t get_region_count() const { return region_count; }
		[[nodiscard]] size_t get_good_count() const { return goods.size(); }
		[[nodiscard]] fixed_point_t get_stock(size_t region, size_t good) const { return lines[line(region, good)].stock; }
		[[nodiscard]] fixed_point_t get_mid(size_t region, size_t good) const { return lines[line(region, good)].mid; }
		[[nodiscard]] fixed_point_t get_ask(size_t region, size_t good) const;
		[[nodiscard]] fixed_point_t get_bid(size_t region, size_t good) const;
		[[nodiscard]] fixed_point_t get_ref_price(size_t region, size_t good) const { return lines[line(region, good)].ref_price; }
		[[nodiscard]] fixed_point_t get_throughput(size_t region, size_t good) const { return lines[line(region, good)].throughput_ema; }
		[[nodiscard]] fixed_point_t get_market_cash(size_t region) const { return market_cash[region]; }
		[[nodiscard]] fixed_point_t get_trader_cash(size_t region) const { return trader_cash[region]; }

		// Accounting, for conservation checks.
		[[nodiscard]] fixed_point_t get_goods_in_transit(size_t good) const;
		[[nodiscard]] fixed_point_t get_goods_spoiled(size_t good) const { return spoiled[good]; }
		[[nodiscard]] fixed_point_t get_carriage_paid() const { return carriage_paid; }
		[[nodiscard]] size_t get_consignments_in_transit() const { return transit.size(); }

	private:
		struct Line {
			fixed_point_t stock;
			fixed_point_t ref_price;
			fixed_point_t ref_anchor; // ref_price at set_line; the band below is around it
			fixed_point_t mid;
			fixed_point_t spread;
			fixed_point_t throughput_ema;
			fixed_point_t volatility; // EMA of squared daily log price change
			fixed_point_t demanded_today;
			fixed_point_t sold_today;
		};

		struct Route {
			size_t a, b;
			uint32_t days;
			fixed_point_t carriage_per_weight;
		};

		struct Consignment {
			size_t from, to, good;
			fixed_point_t units;
			uint32_t days_left;
		};

		struct Order {
			size_t line;
			fixed_point_t units;
			fixed_point_t budget; // buys only
			Fill result;
		};

		size_t region_count;
		memory::vector<GoodParams> goods;
		memory::vector<Order> buy_orders;
		memory::vector<Order> sell_orders;
		bool orders_cleared = false;
		MarketParams params;
		memory::vector<Line> lines;
		memory::vector<fixed_point_t> market_cash;
		memory::vector<fixed_point_t> trader_cash;
		memory::vector<Route> routes;
		memory::vector<Consignment> transit;
		memory::vector<fixed_point_t> spoiled;
		fixed_point_t carriage_paid = 0;

		[[nodiscard]] size_t line(size_t region, size_t good) const { return region * goods.size() + good; }
		[[nodiscard]] fixed_point_t target_stock(size_t line_index) const;
		[[nodiscard]] fixed_point_t target_cash(size_t region) const;
		[[nodiscard]] fixed_point_t liquidity(size_t region) const;
		[[nodiscard]] PriceCurve curve(size_t line_index) const;
		[[nodiscard]] fixed_point_t sell_value(size_t region, size_t good, fixed_point_t units) const;

		void clear_line(size_t line_index, memory::vector<size_t> const& buys, memory::vector<size_t> const& sells);
		void arrivals();
		void trade_departures();
		void spoil();
		void update_prices();
	};
}
