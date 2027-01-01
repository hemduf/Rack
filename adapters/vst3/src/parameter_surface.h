#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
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

/** Immutable metadata snapshot published by ParameterSurface::refresh(). */
struct ParameterSnapshot {
	ParameterSlotInfo slots[kAutomationSlotCount];
	std::vector<uint16_t> activeSlots;
};

/** Dynamic all-module-parameter surface exposed to the VST3 host.
 *
 * Like Rack Pro, a fixed pool of 1024 automation slots (VST3 ParamIDs
 * 0..1023) is exposed. Every bounded parameter of every module in the patch
 * is assigned a free slot. Slots of deleted modules are freed and reused by
 * newly added modules; DAW automation clips keep referencing the slot ID, so
 * they become ineffective until that slot is reused (exactly the documented
 * Rack Pro behavior).
 *
 * Threading:
 *  - refresh()/importMapping()/clear() serialize on a private writer mutex
 *    and publish a new immutable metadata snapshot (atomic shared_ptr) plus
 *    lock-free numeric fields.
 *  - getNormalized()/setNormalized() read the numeric fields through a
 *    seqlock without taking any lock, so the audio thread never blocks on UI
 *    metadata refreshes.
 *  - info()/snapshot() read the immutable metadata snapshot without locking.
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

	/** Returns the current immutable metadata snapshot. */
	std::shared_ptr<const ParameterSnapshot> snapshot() const;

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
	struct NumericSlot {
		std::atomic<uint8_t> active;
		std::atomic<int64_t> moduleId;
		std::atomic<int32_t> paramId;
		std::atomic<float> minValue;
		std::atomic<float> maxValue;

		NumericSlot();
	};

	struct NumericValues {
		bool active = false;
		int64_t moduleId = -1;
		int32_t paramId = 0;
		float minValue = 0.f;
		float maxValue = 1.f;
	};

	void publishSnapshotLocked(const std::shared_ptr<const ParameterSnapshot>& snapshot);
	void publishNumericLocked(const ParameterSnapshot& snapshot);
	bool readNumeric(int slot, NumericValues* out) const;

	mutable std::mutex writeMutex_;
	std::shared_ptr<const ParameterSnapshot> snapshot_;
	std::atomic<uint32_t> numericVersion_;
	NumericSlot numeric_[kSlotCount];
};

} // namespace rackvst3
