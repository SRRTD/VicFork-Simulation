#include "StateProbe.hpp"

#include <atomic>
#include <cstdint>

#include "openvic-simulation/InstanceManager.hpp"
#include "openvic-simulation/country/CountryInstance.hpp"
#include "openvic-simulation/economy/GoodInstance.hpp"
#include "openvic-simulation/economy/production/ResourceGatheringOperation.hpp"
#include "openvic-simulation/map/ProvinceInstance.hpp"
#include "openvic-simulation/population/Pop.hpp"
#include "openvic-simulation/utility/Logger.hpp"

using namespace OpenVic;

namespace {
	std::atomic_bool probe_enabled { false };

	struct Fnv {
		uint64_t value = 14695981039346656037ULL;
		void add(const int64_t raw) {
			for (int byte = 0; byte < 8; ++byte) {
				value ^= static_cast<uint64_t>(raw >> (8 * byte)) & 0xFF;
				value *= 1099511628211ULL;
			}
		}
	};
}

void additions::determinism::set_state_probe_enabled(const bool enabled) {
	probe_enabled = enabled;
}

bool additions::determinism::is_state_probe_enabled() {
	return probe_enabled;
}

void additions::determinism::log_state_probe(InstanceManager& instance_manager, const std::string_view phase) {
	if (!probe_enabled) {
		return;
	}
	Fnv goods, pops, rgos, countries;
	for (GoodInstance const& good : instance_manager.get_good_instance_manager().get_good_instances()) {
		goods.add(good.get_price().get_raw_value());
		goods.add(good.get_total_supply_yesterday().get_raw_value());
		goods.add(good.get_total_demand_yesterday().get_raw_value());
		goods.add(good.get_quantity_traded_yesterday().get_raw_value());
	}
	for (ProvinceInstance const& province : instance_manager.get_map_instance().get_province_instances()) {
		for (Pop const& pop : province.get_pops()) {
			pops.add(static_cast<int64_t>(pop.vicfork_state_hash()));
		}
		ResourceGatheringOperation const& rgo = province.get_rgo();
		rgos.add(rgo.get_revenue_yesterday().get_raw_value());
		rgos.add(rgo.get_output_quantity_yesterday().get_raw_value());
		rgos.add(rgo.get_unsold_quantity_yesterday().get_raw_value());
		rgos.add(static_cast<int64_t>(type_safe::get(rgo.get_total_employees_count_cache())));
		rgos.add(rgo.get_total_owner_income_cache().get_raw_value());
		rgos.add(rgo.get_total_employee_income_cache().get_raw_value());
	}
	for (CountryInstance& country : instance_manager.get_country_instance_manager().get_country_instances()) {
		countries.add(country.get_cash_stockpile().load().get_raw_value());
		for (auto const& [good, data] : country.get_goods_data()) {
			countries.add(data.stockpile_amount.get_raw_value());
		}
	}
	SPDLOG_INFO(
		"Probe {} {}: goods {:016x} pops {:016x} rgos {:016x} countries {:016x}", instance_manager.get_today(), phase,
		goods.value, pops.value, rgos.value, countries.value
	);
}
