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

rack::engine::ParamQuantity* resolveParamQuantity(rack::engine::Engine* engine, int64_t moduleId, int paramId) {
	if (!engine || moduleId < 0 || paramId < 0)
		return nullptr;
	rack::engine::Module* module = engine->getModule(moduleId);
	if (!module)
		return nullptr;
	if (paramId >= static_cast<int>(module->paramQuantities.size()))
		return nullptr;
	return module->paramQuantities[paramId];
}

} // namespace

ParameterSurface::ParameterSurface() = default;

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

	std::unique_lock<std::shared_mutex> lock(mutex_);

	std::map<std::pair<int64_t, int>, int> existing;
	for (int i = 0; i < kSlotCount; i++) {
		if (slots_[i].active)
			existing[std::make_pair(slots_[i].moduleId, slots_[i].paramId)] = i;
	}

	bool changed = false;
	std::vector<bool> seen(kSlotCount, false);
	std::vector<const Target*> unassigned;

	for (const Target& target : targets) {
		auto it = existing.find(std::make_pair(target.moduleId, target.paramId));
		if (it != existing.end() && !seen[it->second]) {
			int slot = it->second;
			seen[slot] = true;
			if (!slots_[slot].sameMetadata(target.info)) {
				slots_[slot] = target.info;
				changed = true;
			}
		}
		else {
			unassigned.push_back(&target);
		}
	}

	// Free slots whose module/parameter disappeared.
	for (int i = 0; i < kSlotCount; i++) {
		if (slots_[i].active && !seen[i]) {
			slots_[i] = ParameterSlotInfo{};
			changed = true;
		}
	}

	// Allocate the lowest free slots to new parameters. This makes slot reuse
	// predictable while preserving the IDs of all remaining modules.
	for (const Target* target : unassigned) {
		int freeSlot = -1;
		for (int i = 0; i < kSlotCount; i++) {
			if (!slots_[i].active) {
				freeSlot = i;
				break;
			}
		}
		if (freeSlot < 0) {
			// 1024 automation targets reached: like Rack Pro, later module
			// parameters are not automatable until slots are freed.
			break;
		}
		slots_[freeSlot] = target->info;
		seen[freeSlot] = true;
		changed = true;
	}

	return changed;
}

ParameterSlotInfo ParameterSurface::info(int slot) const {
	if (slot < 0 || slot >= kSlotCount)
		return {};
	std::shared_lock<std::shared_mutex> lock(mutex_);
	return slots_[slot];
}

bool ParameterSurface::isActive(int slot) const {
	if (slot < 0 || slot >= kSlotCount)
		return false;
	std::shared_lock<std::shared_mutex> lock(mutex_);
	return slots_[slot].active;
}

bool ParameterSurface::getNormalized(int slot, double* value) const {
	if (slot < 0 || slot >= kSlotCount)
		return false;
	std::shared_lock<std::shared_mutex> lock(mutex_);
	const ParameterSlotInfo& entry = slots_[slot];
	if (!entry.active)
		return false;
	rack::Context* context = rack::contextGet();
	rack::engine::ParamQuantity* pq = resolveParamQuantity(context ? context->engine : nullptr, entry.moduleId, entry.paramId);
	if (!pq)
		return false;
	if (value)
		*value = normalizeValue(pq->getValue(), entry.minValue, entry.maxValue);
	return true;
}

bool ParameterSurface::setNormalized(int slot, double value) const {
	if (slot < 0 || slot >= kSlotCount)
		return false;
	std::shared_lock<std::shared_mutex> lock(mutex_);
	const ParameterSlotInfo& entry = slots_[slot];
	if (!entry.active)
		return false;
	rack::Context* context = rack::contextGet();
	rack::engine::ParamQuantity* pq = resolveParamQuantity(context ? context->engine : nullptr, entry.moduleId, entry.paramId);
	if (!pq)
		return false;
	float normalized = clamp01(value);
	float plain = entry.minValue + normalized * (entry.maxValue - entry.minValue);
	pq->setValue(plain);
	return true;
}

std::vector<ParameterSlotBinding> ParameterSurface::exportMapping() const {
	std::shared_lock<std::shared_mutex> lock(mutex_);
	std::vector<ParameterSlotBinding> bindings;
	for (int i = 0; i < kSlotCount; i++) {
		if (!slots_[i].active)
			continue;
		ParameterSlotBinding binding;
		binding.slot = static_cast<uint32_t>(i);
		binding.moduleId = slots_[i].moduleId;
		binding.paramId = slots_[i].paramId;
		bindings.push_back(binding);
	}
	return bindings;
}

void ParameterSurface::importMapping(const std::vector<ParameterSlotBinding>& bindings) {
	std::unique_lock<std::shared_mutex> lock(mutex_);
	for (ParameterSlotInfo& slot : slots_)
		slot = ParameterSlotInfo{};
	for (const ParameterSlotBinding& binding : bindings) {
		if (binding.slot >= static_cast<uint32_t>(kSlotCount) || binding.moduleId < 0 || binding.paramId < 0)
			continue;
		ParameterSlotInfo& slot = slots_[binding.slot];
		slot.active = true;
		slot.moduleId = binding.moduleId;
		slot.paramId = binding.paramId;
	}
}

void ParameterSurface::clear() {
	std::unique_lock<std::shared_mutex> lock(mutex_);
	for (ParameterSlotInfo& slot : slots_)
		slot = ParameterSlotInfo{};
}

} // namespace rackvst3
