#pragma once

#include <cstdint>

// VicFork addition: a stable identity for each market order, so markets can process orders in
// an order that does not depend on which thread placed them first. Upstream appends orders to
// each market in thread-arrival order, which made identical runs diverge.
//
// Layout: kind in the top 4 bits, then two 30-bit fields. Keys are unique per kind and actor;
// an actor places at most one buy and one sell per good per day.
namespace OpenVic::additions::determinism {
	enum struct order_actor_kind : uint64_t {
		Unknown = 0, // callers that pass no key; these keep arrival order among themselves
		Pop = 1,
		ResourceGatheringOperation = 2,
		Country = 3
	};

	constexpr uint64_t order_key(const order_actor_kind kind, const uint64_t a, const uint64_t b = 0) {
		constexpr uint64_t mask = (uint64_t { 1 } << 30) - 1;
		return (static_cast<uint64_t>(kind) << 60) | ((a & mask) << 30) | (b & mask);
	}
}
