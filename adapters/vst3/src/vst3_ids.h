#pragma once

namespace rackvst3 {

// Negative driver IDs are reserved by Rack for virtual/built-in drivers:
//   -10 gamepad, -11 keyboard, -12 MIDI loopback.
// The VST3 adapter owns the next slot in both the audio and MIDI registries.
constexpr int kVst3AudioDriverId = -13;
constexpr int kVst3MidiDriverId = -13;
constexpr int kVst3DeviceId = 0;
constexpr const char* kVst3DriverName = "VST3";
constexpr const char* kVst3DeviceName = "VST3";

// Rack's Core Audio modules support up to 16 channels.
constexpr int kRackMaxChannels = 16;
// Two additional input channels are exposed for the VST3 sidechain bus.
constexpr int kSidechainChannelOffset = kRackMaxChannels;
constexpr int kSidechainMaxChannels = 2;
constexpr int kVst3DeviceInputs = kRackMaxChannels + kSidechainMaxChannels;
constexpr int kVst3DeviceOutputs = kRackMaxChannels;

// Fixed pool of automation slots, matching Rack Pro's 1024 automation targets.
// Each slot is assigned to a module parameter; freed slots are reused.
constexpr int kAutomationSlotCount = 1024;

} // namespace rackvst3
