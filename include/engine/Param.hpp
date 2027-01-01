#pragma once
#include <common.hpp>
#include <math.hpp>


namespace rack {
namespace engine {


struct Param {
	/** Unstable API. Use setValue() and getValue() instead.
	The storage stays a plain float for ABI/plugin compatibility, while
	getValue()/setValue() perform relaxed atomic accesses so script/UI threads
	can safely read or write parameters while the audio thread processes them.
	*/
	float value = 0.f;

	float getValue() {
#if defined(__GNUC__) || defined(__clang__)
		float out;
		__atomic_load(&value, &out, __ATOMIC_RELAXED);
		return out;
#else
		return value;
#endif
	}

	void setValue(float newValue) {
#if defined(__GNUC__) || defined(__clang__)
		__atomic_store(&value, &newValue, __ATOMIC_RELAXED);
#else
		value = newValue;
#endif
	}
};


} // namespace engine
} // namespace rack
