#include "parameter_surface.h"

#include <context.hpp>
#include <engine/Engine.hpp>
#include <engine/Module.hpp>
#include <engine/ParamQuantity.hpp>
#include <plugin/Plugin.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace rackvst3 {

namespace {

float clamp01(double value) {
	if (!std::isfinite(value))
		return 0.f;
	return static_cast<float>(std::clamp(value, 0.0, 1.0));
}

float normalizeValue(float value, float minValue, float maxValue) {
	if (!std::isfinite(value) || !std::isfinite(minValue) || !std::isfinite(maxValue) || maxValue <= minValue)
		return 0.f;
	return clamp01((static_cast<double>(value) - minValue) / (maxValue - minValue));
}

} // namespace

ParameterSurface::NumericSlot::NumericSlot()
	: active(0), moduleId(-1), paramId(0), minValue(0.f), maxValue(1.f) {}

ParameterSurface::ParameterSurface()
	: snapshot_(std::make_shared<ParameterSnapshot>()), numericVersion_(0) {}

std::shared_ptr<const ParameterSnapshot> ParameterSurface::snapshot() const {
	return std::atomic_load_explicit(&snapshot_, std::memory_order_acquire);
}

void ParameterSurface::publishSnapshotLocked(const std::shared_ptr<const ParameterSnapshot>& snapshot) {
	std::atomic_store_explicit(&snapshot_, snapshot, std::memory_order_release);
}

void ParameterSurface::publishNumericLocked(const ParameterSnapshot& snapshot) {
	// Standard seqlock publish: odd version, release fence, relaxed atomic
	// writes, even release version. Readers only touch atomics, so this is
	// race-free without blocking the audio thread.
	uint32_t version = numericVersion_.load(std::memory_order_relaxed);
	numericVersion_.store(version + 1, std::memory_order_relaxed);
	std::atomic_thread_fence(std::memory_order_release);
	for (int i = 0; i < kSlotCount; i++) {
		const ParameterSlotInfo& info = snapshot.slots[i];
		NumericSlot& slot = numeric_[i];
		slot.active.store(info.active ? 1 : 0, std::memory_order_relaxed);
		slot.moduleId.store(info.moduleId, std::memory_order_relaxed);
		slot.paramId.store(info.paramId, std::memory_order_relaxed);
		slot.minValue.store(info.minValue, std::memory_order_relaxed);
		slot.maxValue.store(info.maxValue, std::memory_order_relaxed);
	}
	numericVersion_.store(version + 2, std::memory_order_release);
}

bool ParameterSurface::readNumeric(int slot, NumericValues* out) const {
	if (slot < 0 || slot >= kSlotCount || !out)
		return false;
	const NumericSlot& entry = numeric_[slot];
	while (true) {
		uint32_t v1 = numericVersion_.load(std::memory_order_acquire);
		if (v1 & 1u)
			continue;
		out->active = entry.active.load(std::memory_order_relaxed) != 0;
		out->moduleId = entry.moduleId.load(std::memory_order_relaxed);
		out->paramId = entry.paramId.load(std::memory_order_relaxed);
		out->minValue = entry.minValue.load(std::memory_order_relaxed);
		out->maxValue = entry.maxValue.load(std::memory_order_relaxed);
		std::atomic_thread_fence(std::memory_order_acquire);
		uint32_t v2 = numericVersion_.load(std::memory_order_relaxed);
		if (v1 == v2 && !(v2 & 1u))
			break;
	}
	return true;
}

bool ParameterSurface::refresh(rack::engine::Engine* engine) {
	if (!engine)
		return false;

	struct Target {
		int64_t moduleId;
		int paramId;
		ParameterSlotInfo info;
	};
	std::vector<Target> targets;

	for (int64_t moduleId : engine->getModuleIds()) {
		rack::engine::Module* module = engine->getModule(moduleId);
		if (!module || !module->model)
			continue;
		for (int paramId = 0; paramId < static_cast<int>(module->paramQuantities.size()); paramId++) {
			rack::engine::ParamQuantity* pq = module->paramQuantities[paramId];
			if (!pq)
				continue;
			float minValue = pq->getMinValue();
			float maxValue = pq->getMaxValue();
			if (!pq->isBounded() || !std::isfinite(minValue) || !std::isfinite(maxValue) || maxValue <= minValue)
				continue;

			ParameterSlotInfo info;
			info.active = true;
			info.moduleId = moduleId;
			info.paramId = paramId;
			std::string paramName = pq->name.empty() ? pq->getLabel() : pq->name;
			std::string moduleName = module->model->name;
			info.title = moduleName + ": " + paramName;
			info.unit = pq->unit;
			info.minValue = minValue;
			info.maxValue = maxValue;
			info.defaultValue = pq->getDefaultValue();
			info.snap = pq->snapEnabled;
			targets.push_back({moduleId, paramId, std::move(info)});
		}
	}

	std::lock_guard<std::mutex> writeLock(writeMutex_);
	std::shared_ptr<const ParameterSnapshot> oldSnapshot = std::atomic_load_explicit(&snapshot_, std::memory_order_acquire);
	if (!oldSnapshot)
		oldSnapshot = std::make_shared<ParameterSnapshot>();

	std::map<std::pair<int64_t, int>, int> existing;
	for (int i = 0; i < kSlotCount; i++) {
		if (oldSnapshot->slots[i].active)
			existing[std::make_pair(oldSnapshot->slots[i].moduleId, oldSnapshot->slots[i].paramId)] = i;
	}

	std::shared_ptr<ParameterSnapshot> next = std::make_shared<ParameterSnapshot>();
	bool changed = false;
	std::vector<bool> seen(kSlotCount, false);
	std::vector<const Target*> unassigned;

	for (const Target& target : targets) {
		auto it = existing.find(std::make_pair(target.moduleId, target.paramId));
		if (it != existing.end() && !seen[it->second]) {
			int slot = it->second;
			seen[slot] = true;
			next->slots[slot] = target.info;
			if (!oldSnapshot->slots[slot].sameMetadata(target.info))
				changed = true;
		}
		else {
			unassigned.push_back(&target);
		}
	}

	// Free slots whose module/parameter disappeared.
	for (int i = 0; i < kSlotCount; i++) {
		if (oldSnapshot->slots[i].active && !seen[i])
			changed = true;
	}

	// Allocate the lowest free slots to new parameters. This makes slot reuse
	// predictable while preserving the IDs of all remaining modules.
	for (const Target* target : unassigned) {
		int freeSlot = -1;
		for (int i = 0; i < kSlotCount; i++) {
			if (!seen[i] && !next->slots[i].active) {
				freeSlot = i;
				break;
			}
		}
		if (freeSlot < 0) {
			// 1024 automation targets reached: like Rack Pro, later module
			// parameters are not automatable until slots are freed.
			break;
		}
		next->slots[freeSlot] = target->info;
		seen[freeSlot] = true;
		changed = true;
	}

	if (!changed)
		return false;

	for (int i = 0; i < kSlotCount; i++) {
		if (next->slots[i].active)
			next->activeSlots.push_back(static_cast<uint16_t>(i));
	}

	publishNumericLocked(*next);
	publishSnapshotLocked(next);
	return true;
}

ParameterSlotInfo ParameterSurface::info(int slot) const {
	if (slot < 0 || slot >= kSlotCount)
		return {};
	std::shared_ptr<const ParameterSnapshot> snap = snapshot();
	if (!snap)
		return {};
	return snap->slots[slot];
}

bool ParameterSurface::isActive(int slot) const {
	if (slot < 0 || slot >= kSlotCount)
		return false;
	std::shared_ptr<const ParameterSnapshot> snap = snapshot();
	return snap && snap->slots[slot].active;
}

bool ParameterSurface::getNormalized(int slot, double* value) const {
	NumericValues entry;
	if (!readNumeric(slot, &entry) || !entry.active)
		return false;
	rack::Context* context = rack::contextGet();
	float raw = 0.f;
	if (!context || !context->engine || !context->engine->getModuleParamValue(entry.moduleId, entry.paramId, &raw))
		return false;
	if (value)
		*value = normalizeValue(raw, entry.minValue, entry.maxValue);
	return true;
}

bool ParameterSurface::setNormalized(int slot, double value) const {
	NumericValues entry;
	if (!readNumeric(slot, &entry) || !entry.active)
		return false;
	rack::Context* context = rack::contextGet();
	if (!context || !context->engine)
		return false;
	float normalized = clamp01(value);
	float plain = entry.minValue + normalized * (entry.maxValue - entry.minValue);
	return context->engine->setModuleParamValue(entry.moduleId, entry.paramId, plain);
}

std::vector<ParameterSlotBinding> ParameterSurface::exportMapping() const {
	std::shared_ptr<const ParameterSnapshot> snap = snapshot();
	std::vector<ParameterSlotBinding> bindings;
	if (!snap)
		return bindings;
	for (int i = 0; i < kSlotCount; i++) {
		if (!snap->slots[i].active)
			continue;
		ParameterSlotBinding binding;
		binding.slot = static_cast<uint32_t>(i);
		binding.moduleId = snap->slots[i].moduleId;
		binding.paramId = snap->slots[i].paramId;
		bindings.push_back(binding);
	}
	return bindings;
}

void ParameterSurface::importMapping(const std::vector<ParameterSlotBinding>& bindings) {
	std::lock_guard<std::mutex> writeLock(writeMutex_);
	std::shared_ptr<ParameterSnapshot> next = std::make_shared<ParameterSnapshot>();
	for (const ParameterSlotBinding& binding : bindings) {
		if (binding.slot >= static_cast<uint32_t>(kSlotCount) || binding.moduleId < 0 || binding.paramId < 0)
			continue;
		ParameterSlotInfo& slot = next->slots[binding.slot];
		slot.active = true;
		slot.moduleId = binding.moduleId;
		slot.paramId = binding.paramId;
	}
	for (int i = 0; i < kSlotCount; i++) {
		if (next->slots[i].active)
			next->activeSlots.push_back(static_cast<uint16_t>(i));
	}
	publishNumericLocked(*next);
	publishSnapshotLocked(next);
}

void ParameterSurface::clear() {
	std::lock_guard<std::mutex> writeLock(writeMutex_);
	std::shared_ptr<ParameterSnapshot> next = std::make_shared<ParameterSnapshot>();
	publishNumericLocked(*next);
	publishSnapshotLocked(next);
}

} // namespace rackvst3
