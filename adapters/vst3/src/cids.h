#pragma once

#include <pluginterfaces/base/funknown.h>

namespace rackvst3 {

// Stable class IDs for the two factory entries. Never change these after release.
const Steinberg::FUID kRackFxProcessorUID(0x7B2F4A91, 0x1C3D4E5F, 0x9A6B7C8D, 0x0E1F2A3B);
const Steinberg::FUID kRackInstrumentProcessorUID(0x5D8E2B73, 0x4F6A1C90, 0x8B2D3E4F, 0x5A6C7D8E);

} // namespace rackvst3
