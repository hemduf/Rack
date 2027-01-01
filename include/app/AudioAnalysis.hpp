#pragma once
#include <app/common.hpp>
#include <engine/Engine.hpp>
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>


namespace rack {
namespace app {


/** Channel selection for an audio tap. */
enum class AudioChannelMode {
	Mono,
	Left,
	Right,
	Mid,
	Side,
	Stereo,
};


/** Immutable shared float buffer used by published audio snapshots. */
using AudioFloatBuffer = std::shared_ptr<const std::vector<float>>;


/** Immutable snapshot of the latest analysis results for one audio source. */
struct AudioSnapshot {
	std::string sourceName;
	double publishedAt = 0.0;
	uint64_t sequence = 0;
	uint32_t epoch = 0;
	int64_t engineFrame = 0;
	float sampleRate = 0.f;
	int channels = 0;
	bool valid = false;
	std::string error;
	uint64_t droppedSamples = 0;
	uint64_t discontinuity = 0;

	// Waveform
	bool hasWaveform = false;
	AudioFloatBuffer waveform;
	double waveformRms = 0.0;
	double waveformMin = 0.0;
	double waveformMax = 0.0;
	double waveformFrequencyHz = 0.0;
	bool waveformTriggerFound = false;

	// Levels
	bool hasLevels = false;
	double peak = 0.0;
	double peakDb = -120.0;
	double peakHoldDb = -120.0;
	double rmsFastDb = -120.0;
	double rmsSlowDb = -120.0;
	bool clipped = false;

	// Loudness (ITU-R BS.1770 / EBU R128)
	bool hasLoudness = false;
	double momentaryLufs = -70.0;
	double shortTermLufs = -70.0;
	double integratedLufs = -70.0;
	double lufsRmsFastDb = -120.0;
	double lufsRmsSlowDb = -120.0;
	double lufsPeakDb = -120.0;
	bool lufsClipped = false;
	uint64_t integratedActiveBlocks = 0;
	uint64_t integratedGatedBlocks = 0;
	double integratedDurationMs = 0.0;

	// Spectrum (shared immutable buffers, updated copy-on-write only on new FFT data)
	bool hasSpectrum = false;
	int fftSize = 0;
	AudioFloatBuffer spectrumDb;
	AudioFloatBuffer spectrumHz;
	double peakHz = 0.0;
	double spectrumPeakDb = -120.0;
	std::string peakNote;

	// Spectrogram: immutable column tiles (rows floats per column). Publishing
	// shares the tile pointers; only the newly written column allocates.
	bool hasSpectrogram = false;
	int spectrogramFftSize = 0;
	int spectrogramColumns = 0;
	int spectrogramRows = 0;
	std::vector<AudioFloatBuffer> spectrogramColumnTiles;
	uint32_t spectrogramColumnWrite = 0;
	uint64_t spectrogramFrames = 0;

	// Stereo (shared immutable buffers)
	bool hasStereo = false;
	bool stereoAvailable = false;
	int stereoPointCount = 0;
	AudioFloatBuffer stereoX;
	AudioFloatBuffer stereoY;
	double correlation = 1.0;
	double correlationLow = 1.0;
	double correlationMid = 1.0;
	double correlationHigh = 1.0;
	double stereoWidth = 0.0;
	double stereoBalance = 0.0;

	// Safe accessors (buffers may be null before the first publish).
	size_t waveformSize() const { return waveform ? waveform->size() : 0; }
	float waveformAt(size_t i) const { return (waveform && i < waveform->size()) ? (*waveform)[i] : 0.f; }
	size_t spectrumBinCount() const { return spectrumDb ? spectrumDb->size() : 0; }
	float spectrumDbAt(size_t i) const { return (spectrumDb && i < spectrumDb->size()) ? (*spectrumDb)[i] : -120.f; }
	float spectrumHzAt(size_t i) const { return (spectrumHz && i < spectrumHz->size()) ? (*spectrumHz)[i] : 0.f; }
	size_t spectrogramCellCount() const {
		return (size_t) std::max(0, spectrogramColumns) * (size_t) std::max(0, spectrogramRows);
	}
	bool hasSpectrogramData() const { return !spectrogramColumnTiles.empty(); }
	float spectrogramCell(int col, int row) const {
		if (col < 0 || row < 0 || col >= (int) spectrogramColumnTiles.size())
			return -120.f;
		const AudioFloatBuffer& tile = spectrogramColumnTiles[(size_t) col];
		if (!tile || (uint64_t) col >= spectrogramFrames || row >= (int) tile->size())
			return -120.f;
		return (*tile)[(size_t) row];
	}
	size_t stereoPointSize() const { return stereoX ? stereoX->size() : 0; }
	float stereoXAt(size_t i) const { return (stereoX && i < stereoX->size()) ? (*stereoX)[i] : 0.f; }
	float stereoYAt(size_t i) const { return (stereoY && i < stereoY->size()) ? (*stereoY)[i] : 0.f; }
};

using AudioSnapshotPtr = std::shared_ptr<const AudioSnapshot>;


struct AudioSourceInfo {
	std::string name;
	int64_t moduleId = 0;
	int portId = 0;
	std::string channelMode;
	bool active = false;
	bool resolved = false;
	uint64_t droppedSamples = 0;
	uint64_t discontinuity = 0;
};


/** Document-owned audio tapping and analysis engine.
The audio thread only writes samples into preallocated SPSC rings.
A worker thread performs all DSP and publishes immutable snapshots.
*/
class AudioAnalysis : public engine::AudioTapListener {
public:
	AudioAnalysis();
	~AudioAnalysis();

	/** Attaches to the current Rack engine if available. Safe to call repeatedly. */
	void ensureAttached();
	void detach();

	// Source management (UI/script thread only)
	bool createOrGetSource(const std::string& name, int64_t moduleId, int portId, const std::string& channelMode, std::string* error);
	bool hasSource(const std::string& name) const;
	bool releaseSource(const std::string& name);
	void clearSources();
	std::vector<AudioSourceInfo> listSources() const;
	AudioSnapshotPtr latest(const std::string& name) const;

	// Analysis configuration (UI/script thread only, never from draw callbacks)
	bool setWaveform(const std::string& name, int samples);
	bool setLevels(const std::string& name);
	bool setLoudness(const std::string& name);
	bool setSpectrum(const std::string& name, int fftSize, double smoothing);
	bool setSpectrogram(const std::string& name, int fftSize, int columns, int rows, double smoothing);
	bool setStereo(const std::string& name);
	bool resetIntegrated(const std::string& name);

	// engine::AudioTapListener (audio thread, real-time safe)
	void beginAudioBlock(engine::Engine* engine, int frames, int64_t blockFrame) override;
	void captureAudioFrame(int64_t frame) override;
	void endAudioBlock() override;

	struct Impl;
	Impl* impl;
};


/** Parses a channel mode name; returns false when unknown. */
bool parseAudioChannelMode(const std::string& text, AudioChannelMode* mode);
std::string audioChannelModeName(AudioChannelMode mode);


} // namespace app
} // namespace rack
