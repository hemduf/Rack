#pragma once

#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

#include "vst3_ids.h"

namespace rack {

namespace engine {
struct Engine;
}

} // namespace rack

namespace rackvst3 {

/** Metadata for one automation slot exposed to the VST3 host. */
struct ParameterSlotInfo {
	bool active = false;
	int64_t moduleId = -1;
	int paramId = 0;
	std::string title;
	std::string unit;
	float minValue = 0.f;
	float maxValue = 1.f;
	float defaultValue = 0.f;
	bool snap = false;

	bool sameMetadata(const ParameterSlotInfo& other) const {
		return active == other.active && moduleId == other.moduleId && paramId == other.paramId &&
		       title == other.title && unit == other.unit && minValue == other.minValue &&
		       maxValue == other.maxValue && defaultValue == other.defaultValue && snap == other.snap;
	}
};

/** Persistent slot binding stored in the VST3 state. */
struct ParameterSlotBinding {
	uint32_t slot = 0;
	int64_t moduleId = -1;
	int32_t paramId = 0;
};

/** Dynamic all-module-parameter surface exposed to the VST3 host.
 *
 * Like Rack Pro, a fixed pool of 1024 automation slots (VST3 ParamIDs
 * 0..1023) is exposed. Every bounded parameter of every module in the patch
 * is assigned a free slot. Slots of deleted modules are freed and reused by
 * newly added modules; DAW automation clips keep referencing the slot ID, so
 * they become ineffective until that slot is reused (exactly the documented
 * Rack Pro behavior).
 */
class ParameterSurface {
public:
	static constexpr int kSlotCount = kAutomationSlotCount;

	ParameterSurface();

	/** Scans all modules and assigns/updates/frees slots.
	 * Must be called with the Rack context of the instance set.
	 * Returns true if any slot metadata/assignment changed.
	 */
	bool refresh(rack::engine::Engine* engine);

	ParameterSlotInfo info(int slot) const;
	bool isActive(int slot) const;

	/** Returns the current normalized value of the Rack parameter in `slot`. */
	bool getNormalized(int slot, double* value) const;

	/** Applies a normalized host value to the Rack parameter in `slot`.
	 * Must be called with the Rack context of the instance set.
	 */
	bool setNormalized(int slot, double value) const;

	std::vector<ParameterSlotBinding> exportMapping() const;
	/** Restores slot bindings before refresh() validates them. */
	void importMapping(const std::vector<ParameterSlotBinding>& bindings);
	void clear();

private:
	mutable std::shared_mutex mutex_;
	ParameterSlotInfo slots_[kSlotCount];
};

} // namespace rackvst3
