#pragma once

#include <pluginterfaces/base/funknown.h>

namespace rackvst3 {

Steinberg::FUnknown* createFxInstance(void* context);
Steinberg::FUnknown* createInstrumentInstance(void* context);

} // namespace rackvst3
