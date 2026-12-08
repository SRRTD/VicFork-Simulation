#pragma once

#include "openvic-simulation/core/thread/SpinMutex.hpp"

// VicFork addition: a spin mutex that can live in movable objects (pops sit in a colony). Moving
// or copying gives the new object a fresh, unlocked mutex; objects are only moved while nobody
// holds their lock.
namespace OpenVic::additions::determinism {
	struct moveable_spin_mutex {
		constexpr moveable_spin_mutex() = default;
		moveable_spin_mutex(moveable_spin_mutex const&) {}
		moveable_spin_mutex(moveable_spin_mutex&&) noexcept {}
		moveable_spin_mutex& operator=(moveable_spin_mutex const&) { return *this; }
		moveable_spin_mutex& operator=(moveable_spin_mutex&&) noexcept { return *this; }

		void lock() { mutex.lock(); }
		bool try_lock() { return mutex.try_lock(); }
		void unlock() { mutex.unlock(); }

	private:
		spin_mutex mutex;
	};
}
