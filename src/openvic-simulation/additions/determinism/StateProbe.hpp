#pragma once

#include <string_view>

// VicFork addition: logs fingerprints of the game state at phase boundaries inside a tick, so two
// runs can be compared phase by phase. Off unless enabled (headless -p). Diagnostics only: it
// reads state and never changes it.
namespace OpenVic {
	struct InstanceManager;
}

namespace OpenVic::additions::determinism {
	void set_state_probe_enabled(bool enabled);
	[[nodiscard]] bool is_state_probe_enabled();
	void log_state_probe(InstanceManager& instance_manager, std::string_view phase);
}
