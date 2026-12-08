#include "RegionalMarkets.hpp"

#include <algorithm>
#include <utility>

#include "openvic-simulation/additions/math/FixedPow.hpp"
#include "openvic-simulation/core/object/FixedPoint/Math.hpp"
#include "openvic-simulation/utility/Logger.hpp"

using namespace OpenVic;
using namespace OpenVic::additions::market;

namespace afp = OpenVic::additions::fp;

namespace {
	// GP's EMA weight: 1 / days.
	fixed_point_t ema_alpha(const fixed_point_t days) {
		return days > 1 ? fixed_point_t::_1 / days : fixed_point_t::_1;
	}

	// ln(a / b) without forming a / b, which underflows to 0 (or overflows) in fixed point when the
	// two are far apart. Non-positive inputs give 0.
	fixed_point_t log_ratio(const fixed_point_t a, const fixed_point_t b) {
		if (a <= 0 || b <= 0) {
			return 0;
		}
		return afp::ln(a) - afp::ln(b);
	}

	fixed_point_t positive(const fixed_point_t x) {
		return x > 0 ? x : fixed_point_t::_0;
	}
}

RegionalMarkets::RegionalMarkets(const size_t new_region_count, memory::vector<GoodParams> new_goods, const MarketParams new_params)
	: region_count { new_region_count },
	goods { std::move(new_goods) },
	params { new_params },
	lines(new_region_count * goods.size()),
	market_cash(new_region_count),
	trader_cash(new_region_count),
	spoiled(goods.size()) {}

void RegionalMarkets::add_route(const size_t region_a, const size_t region_b, const uint32_t days, const fixed_point_t carriage_per_weight) {
	if (OV_unlikely(region_a >= region_count || region_b >= region_count || region_a == region_b)) {
		spdlog::error_s("RegionalMarkets: invalid route {} - {}", region_a, region_b);
		return;
	}
	routes.push_back({ region_a, region_b, std::max<uint32_t>(days, 1), carriage_per_weight });
}

void RegionalMarkets::set_line(
	const size_t region, const size_t good, const fixed_point_t stock, const fixed_point_t ref_price,
	const std::optional<fixed_point_t> throughput
) {
	Line& l = lines[line(region, good)];
	GoodParams const& g = goods[good];
	l.stock = stock;
	l.ref_price = ref_price;
	l.ref_anchor = ref_price;
	l.mid = ref_price;
	l.spread = params.spread_base;
	const fixed_point_t covered = stock - g.min_stock;
	l.throughput_ema = throughput.has_value() ? positive(*throughput)
		: covered > 0 && g.cover_days > 0 ? covered / g.cover_days : fixed_point_t::_0;
}

void RegionalMarkets::set_market_cash(const size_t region, const fixed_point_t cash) {
	market_cash[region] = cash;
}

void RegionalMarkets::set_trader_cash(const size_t region, const fixed_point_t cash) {
	trader_cash[region] = cash;
}

fixed_point_t RegionalMarkets::target_stock(const size_t line_index) const {
	GoodParams const& g = goods[line_index % goods.size()];
	return g.cover_days * lines[line_index].throughput_ema + g.min_stock;
}

fixed_point_t RegionalMarkets::target_cash(const size_t region) const {
	fixed_point_t turnover = 0;
	for (size_t good = 0; good < goods.size(); ++good) {
		Line const& l = lines[line(region, good)];
		turnover += l.throughput_ema * l.ref_price;
	}
	return params.market_cash_days * turnover;
}

fixed_point_t RegionalMarkets::liquidity(const size_t region) const {
	// GP: below its target cash, the merchants' bid is scaled by cash / target.
	const fixed_point_t target = target_cash(region);
	const fixed_point_t cash = market_cash[region];
	if (target <= 0 || cash >= target) {
		return 1;
	}
	return positive(cash) / target;
}

PriceCurve RegionalMarkets::curve(const size_t line_index) const {
	Line const& l = lines[line_index];
	return {
		.ref = l.ref_price,
		.target = target_stock(line_index),
		.eps = goods[line_index % goods.size()].sensitivity,
		.cap = params.price_cap
	};
}

fixed_point_t RegionalMarkets::get_ask(const size_t region, const size_t good) const {
	Line const& l = lines[line(region, good)];
	return l.mid * (fixed_point_t::_1 + l.spread);
}

fixed_point_t RegionalMarkets::get_bid(const size_t region, const size_t good) const {
	Line const& l = lines[line(region, good)];
	return l.mid * (fixed_point_t::_1 - l.spread);
}

fixed_point_t RegionalMarkets::quote_buy(const size_t region, const size_t good, fixed_point_t units) const {
	const size_t i = line(region, good);
	Line const& l = lines[i];
	units = std::min(units, l.stock);
	if (units <= 0) {
		return 0;
	}
	return (fixed_point_t::_1 + l.spread) * curve(i).integral(l.stock - units, l.stock);
}

fixed_point_t RegionalMarkets::sell_value(const size_t region, const size_t good, const fixed_point_t units) const {
	const size_t i = line(region, good);
	Line const& l = lines[i];
	if (units <= 0) {
		return 0;
	}
	return (fixed_point_t::_1 - l.spread) * curve(i).integral(l.stock, l.stock + units) * liquidity(region);
}

fixed_point_t RegionalMarkets::quote_sell(const size_t region, const size_t good, const fixed_point_t units) const {
	return sell_value(region, good, units);
}

Fill RegionalMarkets::buy(const size_t region, const size_t good, fixed_point_t units, const fixed_point_t budget) {
	if (units <= 0) {
		return {};
	}
	Line& l = lines[line(region, good)];
	l.demanded_today += units;
	units = std::min(units, l.stock);
	if (units <= 0 || budget <= 0) {
		return {};
	}
	fixed_point_t cost = quote_buy(region, good, units);
	if (cost > budget) {
		units = OpenVic::fp::mul_div(units, budget, cost);
		cost = std::min(quote_buy(region, good, units), budget);
	}
	if (units <= 0) {
		return {};
	}
	l.stock -= units;
	l.sold_today += units;
	market_cash[region] += cost;
	return { units, cost };
}

Fill RegionalMarkets::sell(const size_t region, const size_t good, fixed_point_t units) {
	if (units <= 0) {
		return {};
	}
	const size_t i = line(region, good);
	Line& l = lines[i];
	// Storage is finite: a glutted market stops buying.
	const fixed_point_t room = params.storage_cover * target_stock(i) - l.stock;
	if (room <= 0) {
		return {};
	}
	units = std::min(units, room);
	fixed_point_t value = sell_value(region, good, units);
	const fixed_point_t cash = positive(market_cash[region]);
	if (value > cash) {
		if (cash <= 0) {
			return {};
		}
		units = OpenVic::fp::mul_div(units, cash, value);
		value = std::min(sell_value(region, good, units), cash);
	}
	if (units <= 0) {
		return {};
	}
	l.stock += units;
	market_cash[region] -= value;
	return { units, value };
}

size_t RegionalMarkets::place_buy(const size_t region, const size_t good, const fixed_point_t units, const fixed_point_t budget) {
	if (orders_cleared) {
		buy_orders.clear();
		sell_orders.clear();
		orders_cleared = false;
	}
	buy_orders.push_back({ line(region, good), positive(units), positive(budget), {} });
	return buy_orders.size() - 1;
}

size_t RegionalMarkets::place_sell(const size_t region, const size_t good, const fixed_point_t units) {
	if (orders_cleared) {
		buy_orders.clear();
		sell_orders.clear();
		orders_cleared = false;
	}
	sell_orders.push_back({ line(region, good), positive(units), 0, {} });
	return sell_orders.size() - 1;
}

void RegionalMarkets::clear_orders() {
	if (orders_cleared) {
		return;
	}
	// Bucket tickets by line (counting sort keeps ticket order inside each line, so the result
	// does not depend on anything but the orders themselves).
	const size_t n_lines = lines.size();
	auto bucket = [n_lines](memory::vector<Order> const& orders, memory::vector<size_t>& start, memory::vector<size_t>& sorted) {
		start.assign(n_lines + 1, 0);
		for (Order const& o : orders) {
			++start[o.line + 1];
		}
		for (size_t i = 0; i < n_lines; ++i) {
			start[i + 1] += start[i];
		}
		memory::vector<size_t> cursor(start.begin(), start.end() - 1);
		sorted.resize(orders.size());
		for (size_t t = 0; t < orders.size(); ++t) {
			sorted[cursor[orders[t].line]++] = t;
		}
	};
	memory::vector<size_t> buy_start, buy_sorted, sell_start, sell_sorted;
	bucket(buy_orders, buy_start, buy_sorted);
	bucket(sell_orders, sell_start, sell_sorted);

	memory::vector<size_t> buys, sells;
	for (size_t i = 0; i < n_lines; ++i) {
		if (buy_start[i] == buy_start[i + 1] && sell_start[i] == sell_start[i + 1]) {
			continue;
		}
		buys.assign(buy_sorted.begin() + buy_start[i], buy_sorted.begin() + buy_start[i + 1]);
		sells.assign(sell_sorted.begin() + sell_start[i], sell_sorted.begin() + sell_start[i + 1]);
		clear_line(i, buys, sells);
	}
	orders_cleared = true;
}

void RegionalMarkets::clear_line(const size_t i, memory::vector<size_t> const& buys, memory::vector<size_t> const& sells) {
	const size_t region = i / goods.size();
	const size_t good = i % goods.size();
	Line& l = lines[i];

	// Sells: one pooled sale; each seller gets its share of units and money. The last seller
	// takes the remainder so the shares add up exactly.
	if (!sells.empty()) {
		fixed_point_t offered = 0;
		for (const size_t t : sells) {
			offered += sell_orders[t].units;
		}
		const Fill pooled = sell(region, good, offered);
		fixed_point_t units_left = pooled.units, money_left = pooled.money;
		for (size_t k = 0; k < sells.size(); ++k) {
			Order& o = sell_orders[sells[k]];
			if (k + 1 == sells.size() || offered <= 0) {
				o.result = { units_left, money_left };
			} else {
				o.result = {
					OpenVic::fp::mul_div(pooled.units, o.units, offered),
					OpenVic::fp::mul_div(pooled.money, o.units, offered)
				};
			}
			units_left -= o.result.units;
			money_left -= o.result.money;
		}
	}

	if (buys.empty()) {
		return;
	}

	// Buys: ration the stock pro rata to what was asked, then cap each buyer by what its budget
	// buys at the pooled average price.
	fixed_point_t asked = 0;
	for (const size_t t : buys) {
		asked += buy_orders[t].units;
	}
	l.demanded_today += asked;
	const fixed_point_t available = std::min(asked, l.stock);
	if (available <= 0 || asked <= 0) {
		return;
	}
	const fixed_point_t average = quote_buy(region, good, available) / available;
	if (average <= 0) {
		return;
	}
	fixed_point_t taken = 0;
	for (const size_t t : buys) {
		Order& o = buy_orders[t];
		const fixed_point_t share = available < asked ? OpenVic::fp::mul_div(o.units, available, asked) : o.units;
		o.result.units = std::min(share, o.budget / average);
		if (o.result.units * average < params.min_fill_money) {
			o.result.units = 0;
		}
		taken += o.result.units;
	}
	if (taken <= 0) {
		return;
	}
	// Fewer units walk less of the curve, so the final average is no higher than the one used
	// for the budget caps, and every buyer can afford its share.
	const fixed_point_t cost = quote_buy(region, good, taken);
	fixed_point_t received = 0;
	for (const size_t t : buys) {
		Order& o = buy_orders[t];
		o.result.money = std::min(OpenVic::fp::mul_div(cost, o.result.units, taken), o.budget);
		received += o.result.money;
	}
	l.stock -= taken;
	l.sold_today += taken;
	market_cash[region] += received;
}

fixed_point_t RegionalMarkets::get_goods_in_transit(const size_t good) const {
	fixed_point_t total = 0;
	for (Consignment const& c : transit) {
		if (c.good == good) {
			total += c.units;
		}
	}
	return total;
}

void RegionalMarkets::daily_tick() {
	arrivals();
	trade_departures();
	spoil();
	update_prices();
}

void RegionalMarkets::arrivals() {
	// Consignments sell in the order they were shipped; unsold goods wait for the next day.
	// TODO(phase 1b): GP draws the selling order afresh each day so no region is always first.
	size_t kept = 0;
	for (size_t i = 0; i < transit.size(); ++i) {
		Consignment c = transit[i];
		if (c.days_left > 1) {
			--c.days_left;
			transit[kept++] = c;
			continue;
		}
		const Fill fill = sell(c.to, c.good, c.units);
		trader_cash[c.from] += fill.money;
		c.units -= fill.units;
		c.days_left = 1;
		if (c.units > 0) {
			transit[kept++] = c;
		}
	}
	transit.resize(kept);
}

void RegionalMarkets::trade_departures() {
	// Plan every shipment from the state at the start of the phase, then carry them out together,
	// so the order of routes does not matter (GP 05 §5.3, "Order does not matter").
	struct Plan {
		size_t from, to, good;
		uint32_t days;
		fixed_point_t carriage_per_unit;
		fixed_point_t desired;
		fixed_point_t units;
	};
	memory::vector<Plan> plans;
	const size_t n_lines = lines.size();
	memory::vector<fixed_point_t> pipeline_target(n_lines), inbound(n_lines), planned(n_lines), route_count(n_lines);

	for (Consignment const& c : transit) {
		inbound[line(c.to, c.good)] += c.units;
	}

	for (Route const& r : routes) {
		for (int dir = 0; dir < 2; ++dir) {
			const size_t from = dir == 0 ? r.a : r.b;
			const size_t to = dir == 0 ? r.b : r.a;
			for (size_t good = 0; good < goods.size(); ++good) {
				GoodParams const& g = goods[good];
				const size_t src = line(from, good);
				const size_t dst = line(to, good);
				if (g.petty_share <= 0 || lines[src].stock <= 0) {
					continue;
				}
				const fixed_point_t ask = get_ask(from, good);
				const fixed_point_t bid = get_bid(to, good);
				if (ask <= 0 || bid <= 0) {
					continue;
				}
				const fixed_point_t carriage = r.carriage_per_weight * g.weight;
				const fixed_point_t margin = (bid - ask - carriage) / ask;
				if (margin <= 0) {
					continue;
				}
				// The flow answers the margin and the destination's demand.
				const fixed_point_t desired = params.petty_intensity * g.petty_share * margin * lines[dst].throughput_ema;
				if (desired <= 0) {
					continue;
				}
				plans.push_back({ from, to, good, r.days, carriage, desired, 0 });
				pipeline_target[dst] += desired * r.days;
			}
		}
	}

	// Supply line: the pipeline into each line should hold `days` of the desired flow; each route
	// takes its share of the correction (Sterman 2000, as GP does).
	for (Plan& p : plans) {
		const size_t src = line(p.from, p.good);
		const size_t dst = line(p.to, p.good);
		const fixed_point_t days = p.days;
		const fixed_point_t share = OpenVic::fp::mul_div(p.desired * days, fixed_point_t::_1, pipeline_target[dst]);
		const fixed_point_t rate = p.desired + share * (pipeline_target[dst] - inbound[dst]) / days;
		p.units = std::clamp(rate, fixed_point_t::_0, params.route_stock_share * lines[src].stock);
		planned[src] += p.units;
		route_count[src] += 1;
	}

	// Routes out of one line share its stock: n routes may take 1 - 0.75^n of it together.
	memory::vector<fixed_point_t> scale(n_lines, fixed_point_t::_1);
	for (size_t i = 0; i < n_lines; ++i) {
		if (planned[i] <= 0) {
			continue;
		}
		const fixed_point_t keep_share = fixed_point_t::_1 - params.route_stock_share;
		const fixed_point_t cap = (fixed_point_t::_1 - afp::pow(keep_share, route_count[i])) * lines[i].stock;
		if (planned[i] > cap) {
			scale[i] = cap / planned[i];
		}
	}

	for (Plan const& p : plans) {
		const size_t src = line(p.from, p.good);
		fixed_point_t units = p.units * scale[src];
		if (units <= 0) {
			continue;
		}
		// The region's traders pay for goods and carriage from their own cash.
		const fixed_point_t carriage = p.carriage_per_unit * units;
		const fixed_point_t budget = positive(trader_cash[p.from] - carriage);
		// As in GP, traders' purchases count toward the source's throughput: exports are demand.
		const Fill fill = buy(p.from, p.good, units, budget);
		if (fill.units <= 0) {
			continue;
		}
		const fixed_point_t paid_carriage = p.carriage_per_unit * fill.units;
		trader_cash[p.from] -= fill.money + paid_carriage;
		carriage_paid += paid_carriage;
		transit.push_back({ p.from, p.to, p.good, fill.units, p.days });
	}
}

void RegionalMarkets::spoil() {
	for (size_t i = 0; i < lines.size(); ++i) {
		const fixed_point_t rate = goods[i % goods.size()].spoilage;
		if (rate <= 0) {
			continue;
		}
		const fixed_point_t lost = lines[i].stock * rate;
		lines[i].stock -= lost;
		spoiled[i % goods.size()] += lost;
	}
}

void RegionalMarkets::update_prices() {
	const fixed_point_t a_thru = ema_alpha(params.throughput_ema_days);
	const fixed_point_t a_vol = ema_alpha(params.volatility_ema_days);

	for (size_t region = 0; region < region_count; ++region) {
		const fixed_point_t target = target_cash(region);
		const fixed_point_t short_cash = target > 0 ? positive(fixed_point_t::_1 - market_cash[region] / target) : fixed_point_t::_0;

		for (size_t good = 0; good < goods.size(); ++good) {
			const size_t i = line(region, good);
			Line& l = lines[i];

			const fixed_point_t demanded = positive(l.demanded_today);
			const fixed_point_t fill_ratio = demanded > 0 ? std::min(fixed_point_t::_1, l.sold_today / demanded) : fixed_point_t::_0;
			l.throughput_ema += a_thru * (demanded - l.throughput_ema);
			l.demanded_today = 0;
			l.sold_today = 0;

			const fixed_point_t mid = std::max(curve(i).mid(std::max(l.stock, fixed_point_t::epsilon)), fixed_point_t::epsilon);
			const fixed_point_t old = l.mid > 0 ? l.mid : mid;
			const fixed_point_t r = log_ratio(mid, old);
			l.volatility += a_vol * (r * r - l.volatility);

			// The reference price learns only from trades that happened: a stock-out with no sales
			// must not drag "normal" upward day after day (GP).
			if (l.ref_price > 0 && fill_ratio > 0) {
				const fixed_point_t step = std::clamp(
					params.ref_price_adapt * fill_ratio * log_ratio(mid, l.ref_price),
					-params.ref_price_max_step, params.ref_price_max_step
				);
				l.ref_price = l.ref_price * afp::exp(step);
				if (l.ref_anchor > 0) {
					l.ref_price = std::clamp(
						l.ref_price,
						std::max(l.ref_anchor / params.ref_band, fixed_point_t::epsilon),
						std::min(l.ref_anchor * params.ref_band, fixed_point_t::usable_max)
					);
				}
			}

			l.spread = std::min(
				params.spread_base + params.spread_vol * OpenVic::fp::sqrt(positive(l.volatility)) + params.spread_liquidity * short_cash,
				params.max_spread
			);
			l.mid = mid;
		}
	}
}
