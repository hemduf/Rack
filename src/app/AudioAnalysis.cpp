#include <app/AudioAnalysis.hpp>
#include <app/Document.hpp>
#include <context.hpp>
#include <dsp/fft.hpp>
#include <engine/Engine.hpp>
#include <engine/Module.hpp>
#include <engine/Port.hpp>
#include <system.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>


namespace rack {
namespace app {


static const int kMaxSourcesActive = 16;
static const int kMaxSourcesAllocated = 32;
static const double kRetiredGraceSeconds = 0.25;
static const size_t kRingFrames = 65536;
static const size_t kRingMask = kRingFrames - 1;
static const double kPi = 3.14159265358979323846;


bool parseAudioChannelMode(const std::string& text, AudioChannelMode* mode) {
	std::string s = text;
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char) std::tolower(c); });
	if (mode) {
		if (s == "mono" || s.empty()) *mode = AudioChannelMode::Mono;
		else if (s == "left" || s == "l") *mode = AudioChannelMode::Left;
		else if (s == "right" || s == "r") *mode = AudioChannelMode::Right;
		else if (s == "mid" || s == "m") *mode = AudioChannelMode::Mid;
		else if (s == "side" || s == "s") *mode = AudioChannelMode::Side;
		else if (s == "stereo") *mode = AudioChannelMode::Stereo;
		else return false;
	}
	return true;
}


std::string audioChannelModeName(AudioChannelMode mode) {
	switch (mode) {
		case AudioChannelMode::Left: return "left";
		case AudioChannelMode::Right: return "right";
		case AudioChannelMode::Mid: return "mid";
		case AudioChannelMode::Side: return "side";
		case AudioChannelMode::Stereo: return "stereo";
		default: return "mono";
	}
}


static double dbFromAmplitude(double amp, double fullScale = 10.0) {
	double a = std::fabs(amp) / fullScale;
	if (a < 1e-6) a = 1e-6;
	return 20.0 * std::log10(a);
}


static std::string noteNameFromFrequency(double hz) {
	if (hz <= 1.0)
		return "";
	static const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
	double midiD = 69.0 + 12.0 * std::log2(hz / 440.0);
	int midi = (int) std::llround(midiD);
	int idx = midi % 12;
	if (idx < 0) idx += 12;
	int oct = (int) std::floor(midi / 12.0) - 1;
	return std::string(names[idx]) + std::to_string(oct);
}


struct FftState {
	bool enabled = false;
	int size = 0;
	double smoothing = 0.0;
	std::unique_ptr<dsp::RealFFT> fft;
	std::vector<float> ring;
	int ringPos = 0;
	int ringCount = 0;
	int hop = 0;
	int sinceHop = 0;
	// Precomputed Hann window and normalization
	std::vector<float> window;
	double winSum = 0.0;
	double norm = 1.0;
	std::vector<float> windowed;
	std::vector<float> output;
	std::vector<float> smoothDb;
	std::vector<float> latestDb;
	std::shared_ptr<std::vector<float>> latestDbShared;
	std::shared_ptr<std::vector<float>> latestHzShared;
	double peakHz = 0.0;
	double peakDb = -120.0;
	std::string peakNote;
	// Spectrogram column tiles (immutable once published; a new column allocates
	// only rows floats instead of copying the whole matrix on each publish).
	bool spectrogram = false;
	int cols = 0;
	int rows = 0;
	std::vector<int> rowBins;
	std::vector<std::shared_ptr<std::vector<float>>> specColumnTiles;
	int writeCol = 0;
	uint64_t specFrames = 0;

	void reset(int newSize, double newSmoothing, bool newSpectrogram = false, int newCols = 0, int newRows = 0, double sampleRate = 48000.0) {
		enabled = true;
		size = newSize;
		smoothing = std::fmax(0.0, std::fmin(0.95, newSmoothing));
		spectrogram = newSpectrogram;
		cols = newCols;
		rows = newRows;
		fft.reset(new dsp::RealFFT((size_t) size));
		ring.assign((size_t) size, 0.f);
		ringPos = 0;
		ringCount = 0;
		hop = std::max(1, size / 2);
		sinceHop = 0;
		window.assign((size_t) size, 0.f);
		winSum = 0.0;
		for (int i = 0; i < size; i++) {
			float w = size > 1 ? (float) (0.5 - 0.5 * std::cos(2.0 * kPi * i / (double) (size - 1))) : 1.f;
			window[(size_t) i] = w;
			winSum += w;
		}
		norm = winSum > 0.0 ? 2.0 / std::max(1.0, winSum) : 1.0 / (double) std::max(1, size);
		windowed.assign((size_t) size, 0.f);
		output.assign((size_t) size, 0.f);
		int bins = size / 2 + 1;
		smoothDb.assign((size_t) bins, -120.f);
		latestDb.assign((size_t) bins, -120.f);
		latestDbShared.reset();
		latestHzShared = std::make_shared<std::vector<float>>((size_t) bins, 0.f);
		double sr = sampleRate > 0.0 ? sampleRate : 48000.0;
		for (int k = 0; k < bins; k++)
			(*latestHzShared)[(size_t) k] = (float) (k * sr / size);
		peakHz = 0.0;
		peakDb = -120.0;
		peakNote.clear();
		rowBins.clear();
		specColumnTiles.clear();
		if (spectrogram) {
			specColumnTiles.assign((size_t) std::max(0, cols), nullptr);
			writeCol = 0;
			specFrames = 0;
			if (rows > 0 && cols > 0) {
				rowBins.resize((size_t) rows);
				double fMin = 20.0;
				double fMax = std::min(20000.0, sr * 0.5);
				for (int r = 0; r < rows; r++) {
					double t = (double) (rows - 1 - r) / (double) std::max(1, rows - 1);
					double freq = fMin * std::pow(fMax / fMin, t);
					double bin = freq * size / sr;
					int k = (int) std::llround(bin);
					if (k < 0) k = 0;
					if (k >= bins) k = bins - 1;
					rowBins[(size_t) r] = k;
				}
			}
		}
	}

	void push(float sample, double sampleRate, bool computeSpectrum, bool computeSpectrogram) {
		if (!enabled || size <= 0 || !fft)
			return;
		ring[(size_t) ringPos] = sample;
		if (++ringPos >= size)
			ringPos = 0;
		if (ringCount < size)
			ringCount++;
		if (++sinceHop < hop || ringCount < size)
			return;
		sinceHop = 0;
		if (!computeSpectrum && !computeSpectrogram)
			return;

		// Hann-windowed copy in chronological order (oldest sample is at ringPos)
		int first = size - ringPos;
		for (int i = 0; i < first; i++)
			windowed[(size_t) i] = ring[(size_t) (ringPos + i)] * window[(size_t) i];
		for (int i = first; i < size; i++)
			windowed[(size_t) i] = ring[(size_t) (i - first)] * window[(size_t) i];
		fft->rfft(windowed.data(), output.data());
		int bins = size / 2 + 1;
		double sr = sampleRate > 0.0 ? sampleRate : 48000.0;

		if (computeSpectrum) {
			double bestDb = -1e9;
			double bestHz = 0.0;
			for (int k = 0; k < bins; k++) {
				double re = 0.0, im = 0.0;
				if (k == 0) {
					re = output[0];
				}
				else if (k == size / 2) {
					re = output[1];
				}
				else {
					re = output[(size_t) (2 * k)];
					im = output[(size_t) (2 * k + 1)];
				}
				double amp = std::sqrt(re * re + im * im) * norm;
				if (k == 0 || k == size / 2)
					amp *= 0.5;
				double db = dbFromAmplitude(amp);
				if (db < -120.0) db = -120.0;
				float& dst = smoothDb[(size_t) k];
				if (smoothDb[(size_t) k] <= -119.99f && latestDb[(size_t) k] <= -119.99f)
					dst = (float) db;
				else
					dst = (float) ((1.0 - smoothing) * db + smoothing * dst);
				latestDb[(size_t) k] = dst;
				if (k > 0 && dst > bestDb) {
					bestDb = dst;
					bestHz = k * sr / size;
				}
			}
			peakDb = bestDb;
			if (bestHz != peakHz) {
				peakHz = bestHz;
				peakNote = noteNameFromFrequency(bestHz);
			}
			// Copy-on-write immutable shared spectrum buffer: reuse when no
			// published snapshot still references it, otherwise allocate once.
			if (!latestDbShared || latestDbShared.use_count() > 1)
				latestDbShared = std::make_shared<std::vector<float>>(latestDb);
			else
				*latestDbShared = latestDb;
		}
		if (computeSpectrogram && computeSpectrum && rows > 0 && cols > 0 && (int) rowBins.size() == rows) {
			// Map log-spaced rows from the smoothed spectrum using precomputed bins.
			std::shared_ptr<std::vector<float>> tile = std::make_shared<std::vector<float>>((size_t) rows, -120.f);
			for (int r = 0; r < rows; r++) {
				int k = rowBins[(size_t) r];
				float db = latestDb[(size_t) k];
				if (db < -120.f) db = -120.f;
				if (db > 12.f) db = 12.f;
				(*tile)[(size_t) r] = db;
			}
			if ((int) specColumnTiles.size() < cols)
				specColumnTiles.resize((size_t) cols);
			if (writeCol >= 0 && writeCol < cols)
				specColumnTiles[(size_t) writeCol] = tile;
			if (++writeCol >= cols)
				writeCol = 0;
			specFrames++;
		}
	}
};


struct KWeightCoef {
	double b0 = 0.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
	double c0 = 0.0, c1 = 0.0, c2 = 0.0, d1 = 0.0, d2 = 0.0;
};


static void computeKWeightCoef(KWeightCoef& k, double sampleRate) {
	// ITU-R BS.1770-4 K-weighting. Standard coefficients at 48 kHz; RBJ approximation elsewhere.
	if (std::fabs(sampleRate - 48000.0) < 1.0) {
		k.b0 = 1.53512485958697;
		k.b1 = -2.69169618940638;
		k.b2 = 1.19839281085285;
		k.a1 = -1.69065929318241;
		k.a2 = 0.73248077421585;
		k.c0 = 1.0;
		k.c1 = -2.0;
		k.c2 = 1.0;
		k.d1 = -1.99004745483398;
		k.d2 = 0.99007225036621;
	}
	else {
		// High-shelf 1681.97 Hz +4 dB
		double fs = sampleRate > 0.0 ? sampleRate : 48000.0;
		double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
		double A = std::pow(10.0, G / 40.0);
		double w0 = 2.0 * kPi * f0 / fs;
		double alpha = std::sin(w0) / (2.0 * Q);
		double cosw0 = std::cos(w0);
		double sqA = std::sqrt(A);
		double a0 = (A + 1.0) - (A - 1.0) * cosw0 + 2.0 * sqA * alpha;
		k.b0 = (A * ((A + 1.0) + (A - 1.0) * cosw0 + 2.0 * sqA * alpha)) / a0;
		k.b1 = (-2.0 * A * ((A - 1.0) + (A + 1.0) * cosw0)) / a0;
		k.b2 = (A * ((A + 1.0) + (A - 1.0) * cosw0 - 2.0 * sqA * alpha)) / a0;
		k.a1 = (2.0 * ((A - 1.0) - (A + 1.0) * cosw0)) / a0;
		k.a2 = ((A + 1.0) - (A - 1.0) * cosw0 - 2.0 * sqA * alpha) / a0;
		// High-pass 38.135 Hz Q=0.500327
		f0 = 38.13547087602444;
		Q = 0.5003270373238773;
		w0 = 2.0 * kPi * f0 / fs;
		alpha = std::sin(w0) / (2.0 * Q);
		cosw0 = std::cos(w0);
		a0 = 1.0 + alpha;
		k.c0 = ((1.0 + cosw0) * 0.5) / a0;
		k.c1 = -(1.0 + cosw0) / a0;
		k.c2 = k.c0;
		k.d1 = (-2.0 * cosw0) / a0;
		k.d2 = (1.0 - alpha) / a0;
	}
}


struct SourceCfg {
	bool waveform = false;
	int waveformSamples = 4096;
	bool levels = false;
	bool loudness = false;
	bool spectrum = false;
	int spectrumFft = 2048;
	double spectrumSmoothing = 0.5;
	bool spectrogram = false;
	int spectrogramFft = 2048;
	int spectrogramCols = 128;
	int spectrogramRows = 64;
	double spectrogramSmoothing = 0.5;
	bool stereo = false;
	uint32_t epoch = 0;
};


struct AudioAnalysis::Impl {
	struct Source {
		std::string name;
		int64_t moduleId = 0;
		int portId = 0;
		AudioChannelMode mode = AudioChannelMode::Mono;
		bool active = true;
		double retiredAt = 0.0;
		uint64_t retiredBlock = 0;
		std::atomic<bool> workerBusy {false};

		// Raw SPSC ring: interleaved L,R frames, preallocated.
		std::vector<float> ring;
		std::atomic<uint64_t> writePos {0};
		std::atomic<uint64_t> readPos {0};
		std::atomic<uint64_t> dropped {0};
		std::atomic<uint64_t> discontinuity {0};
		std::atomic<bool> resolved {false};
		std::atomic<bool> stereoPort {false};
		std::atomic<float> sampleRate {48000.f};
		std::atomic<int64_t> lastFrame {0};
		std::atomic<uint64_t> configVersion {1};
		std::atomic<bool> resetIntegratedPending {false};

		// Control-plane config
		std::mutex cfgMutex;
		SourceCfg cfg;

		// Worker state (owned by worker thread only)
		struct Worker {
			bool initialized = false;
			uint32_t appliedVersion = 0;
			SourceCfg appliedCfg;
			FftState fft;
			FftState specFft;
			// waveform ring
			std::vector<float> waveRing;
			int wavePos = 0;
			uint64_t waveCount = 0;
			// levels
			double rmsFastPower = 0.0;
			double rmsSlowPower = 0.0;
			double peakAbs = 0.0;
			double peakHoldDb = -120.0;
			uint64_t clipSamples = 0;
			double lastLevelTime = 0.0;
			// K-weighting
			KWeightCoef kw;
			bool kwValid = false;
			double kx1 = 0.0, kx2 = 0.0, ky1 = 0.0, ky2 = 0.0;
			double hx1 = 0.0, hx2 = 0.0, hy1 = 0.0, hy2 = 0.0;
			std::vector<float> kRing3;
			int kPos3 = 0;
			int kCount3 = 0;
			double kSum3 = 0.0;
			std::vector<float> kRing400;
			int kPos400 = 0;
			int kCount400 = 0;
			double kSum400 = 0.0;
			uint64_t kSamples = 0;
			int blockEnergyCountdown = 0;
			std::vector<double> blockEnergies;
			double integratedLufs = -70.0;
			uint64_t activeBlocks = 0;
			uint64_t gatedBlocks = 0;
			double integratedDurationMs = 0.0;
			// stereo
			std::vector<float> stL, stR;
			std::vector<float> lowL, lowR, midL, midR, highL, highR;
			int stPos = 0;
			uint64_t stCount = 0;
			double lp200L = 0.0, lp200R = 0.0;
			double lp2kL = 0.0, lp2kR = 0.0;
			uint64_t samplesProcessed = 0;
			double appliedSampleRate = 0.0;
		} worker;

		// Snapshot publication
		mutable std::mutex snapMutex;
		AudioSnapshotPtr snapshot;
		uint64_t sequence = 0;
		double lastPublishTime = 0.0;
		double lastDataTime = 0.0;
		double createdAt = 0.0;
		bool publishPending = false;
		uint32_t lastPublishedVersion = 0;
		bool lastPublishedResolved = false;
		bool lastPublishedStereoPort = false;
		uint64_t lastPublishedDropped = 0;
		uint64_t lastPublishedDiscontinuity = 0;

		Source() {
			ring.assign(kRingFrames * 2, 0.f);
			createdAt = system::getTime();
		}
	};

	// Compact audio-thread snapshot of resolvable taps, rebuilt at block begin.
	struct ActiveTap {
		Source* src = nullptr;
		engine::Output* port = nullptr;
		uint64_t writePos = 0;
		uint64_t readPos = 0;
		int64_t lastFrame = 0;
		uint64_t droppedDelta = 0;
		bool wrote = false;
	};

	std::mutex listMutex;
	std::atomic<Source*> slots[kMaxSourcesActive];
	std::vector<std::shared_ptr<Source>> allSources;
	std::map<std::string, std::shared_ptr<Source>> byName;
	std::atomic<int> activeSourceCount {0};

	engine::Engine* engine = nullptr;
	std::atomic<uint64_t> blockCounter {0};
	// Audio-thread hazard: true from beginAudioBlock() until endAudioBlock()
	// completes. Retired Sources are never destroyed while this is true.
	std::atomic<bool> audioBlockActive {false};
	ActiveTap activeTaps[kMaxSourcesActive];
	int activeTapCount = 0;

	std::thread workerThread;
	std::atomic<bool> stop {false};
	bool started = false;
	bool restartWorker = false;
	std::condition_variable wakeCv;
	std::mutex wakeMutex;
	uint64_t wakeGeneration = 0;

	Impl() {
		for (int i = 0; i < kMaxSourcesActive; i++)
			slots[i].store(nullptr, std::memory_order_relaxed);
	}
	~Impl() {
		stopWorker();
	}

	void wakeWorker() {
		{
			std::lock_guard<std::mutex> lk(wakeMutex);
			wakeGeneration++;
		}
		wakeCv.notify_all();
	}

	void waitForWork(bool active) {
		std::unique_lock<std::mutex> lk(wakeMutex);
		uint64_t gen = wakeGeneration;
		if (stop.load(std::memory_order_acquire))
			return;
		std::chrono::milliseconds timeout(active ? 4 : 50);
		wakeCv.wait_for(lk, timeout, [&] {
			return stop.load(std::memory_order_acquire) || wakeGeneration != gen;
		});
	}

	void reapRetiredLocked(bool force = false) {
		// Never destroy Sources while an audio block is in progress: the audio
		// thread may still hold pointers from its block snapshot.
		if (audioBlockActive.load(std::memory_order_seq_cst))
			return;
		double now = system::getTime();
		uint64_t completedBlocks = blockCounter.load(std::memory_order_seq_cst);
		allSources.erase(std::remove_if(allSources.begin(), allSources.end(), [&](const std::shared_ptr<Source>& src) {
			if (!src || src->active || src->workerBusy.load(std::memory_order_acquire))
				return false;
			if (src->retiredAt <= 0.0)
				src->retiredAt = now;
			if (force)
				return true;
			// Drain proof: slots are cleared before retirement, no audio block
			// is active, and either a full block completed after retirement or
			// a 1 s fallback elapsed (engine stopped / no blocks).
			double elapsed = now - src->retiredAt;
			if (elapsed < kRetiredGraceSeconds)
				return false;
			bool blockDone = completedBlocks > src->retiredBlock;
			return blockDone || elapsed >= 1.0;
		}), allSources.end());
	}

	void detachListener() {
		if (engine) {
			if (engine->getAudioTapListener() == analysis)
				engine->setAudioTapListener(nullptr);
		}
	}

	void stopWorkerThread() {
		stop.store(true, std::memory_order_release);
		wakeWorker();
		if (workerThread.joinable())
			workerThread.join();
		started = false;
		stop.store(false, std::memory_order_release);
	}

	void stopWorker() {
		stopWorkerThread();
		detachListener();
		engine = nullptr;
	}

	void ensureAttached() {
		if (!APP || !APP->engine)
			return;
		bool changed = (engine != APP->engine);
		if (changed) {
			detachListener();
			engine = APP->engine;
		}
		int activeCount = activeSourceCount.load(std::memory_order_acquire);
		{
			std::lock_guard<std::mutex> lk(listMutex);
			if (allSources.size() > (size_t) std::max(0, activeCount))
				reapRetiredLocked();
		}
		bool hasSources = activeCount > 0;
		if (changed || hasSources) {
			if (engine->getAudioTapListener() != analysis)
				engine->setAudioTapListener(analysis);
		}
		if (hasSources || (changed && restartWorker)) {
			startWorker();
			restartWorker = false;
		}
	}

	AudioAnalysis* analysis = nullptr;

	static double kFilterProcess(Source::Worker& w, double x) {
		// Precomputed ITU-R BS.1770-4 K-weighting coefficients for the sample rate.
		const KWeightCoef& k = w.kw;
		double y = k.b0 * x + k.b1 * w.kx1 + k.b2 * w.kx2 - k.a1 * w.ky1 - k.a2 * w.ky2;
		w.kx2 = w.kx1;
		w.kx1 = x;
		w.ky2 = w.ky1;
		w.ky1 = y;
		double out = k.c0 * y + k.c1 * w.hx1 + k.c2 * w.hx2 - k.d1 * w.hy1 - k.d2 * w.hy2;
		w.hx2 = w.hx1;
		w.hx1 = y;
		w.hy2 = w.hy1;
		w.hy1 = out;
		return out;
	}

	static void prepareLoudness(Source::Worker& w, double sampleRate) {
		computeKWeightCoef(w.kw, sampleRate);
		w.kwValid = true;
		int n400 = std::max(1, (int) std::lround(sampleRate * 0.4));
		int n3 = std::max(n400 + 1, (int) std::lround(sampleRate * 3.0));
		if ((int) w.kRing400.size() != n400)
			w.kRing400.assign((size_t) n400, 0.f);
		else
			std::fill(w.kRing400.begin(), w.kRing400.end(), 0.f);
		if ((int) w.kRing3.size() != n3)
			w.kRing3.assign((size_t) n3, 0.f);
		else
			std::fill(w.kRing3.begin(), w.kRing3.end(), 0.f);
		w.kPos400 = 0;
		w.kCount400 = 0;
		w.kSum400 = 0.0;
		w.kPos3 = 0;
		w.kCount3 = 0;
		w.kSum3 = 0.0;
		w.kSamples = 0;
		w.kx1 = w.kx2 = w.ky1 = w.ky2 = 0.0;
		w.hx1 = w.hx2 = w.hy1 = w.hy2 = 0.0;
		w.blockEnergyCountdown = std::max(1, (int) std::lround(sampleRate * 0.1));
	}

	static void clearLoudness(Source::Worker& w) {
		w.kwValid = false;
		w.kRing400.clear();
		w.kRing3.clear();
		w.kPos400 = 0;
		w.kCount400 = 0;
		w.kSum400 = 0.0;
		w.kPos3 = 0;
		w.kCount3 = 0;
		w.kSum3 = 0.0;
		w.kSamples = 0;
		w.kx1 = w.kx2 = w.ky1 = w.ky2 = 0.0;
		w.hx1 = w.hx2 = w.hy1 = w.hy2 = 0.0;
		w.blockEnergyCountdown = 0;
	}

	static void resetStereoBuffers(Source::Worker& w) {
		w.stL.assign(1024, 0.f);
		w.stR.assign(1024, 0.f);
		w.lowL.assign(1024, 0.f);
		w.lowR.assign(1024, 0.f);
		w.midL.assign(1024, 0.f);
		w.midR.assign(1024, 0.f);
		w.highL.assign(1024, 0.f);
		w.highR.assign(1024, 0.f);
		w.stPos = 0;
		w.stCount = 0;
		w.lp200L = w.lp200R = 0.0;
		w.lp2kL = w.lp2kR = 0.0;
	}

	static void clearStereoBuffers(Source::Worker& w) {
		w.stL.clear();
		w.stR.clear();
		w.lowL.clear();
		w.lowR.clear();
		w.midL.clear();
		w.midR.clear();
		w.highL.clear();
		w.highR.clear();
		w.stPos = 0;
		w.stCount = 0;
		w.lp200L = w.lp200R = 0.0;
		w.lp2kL = w.lp2kR = 0.0;
	}

	static void resetWorker(Source& src, const SourceCfg& cfg, double sampleRate, uint32_t version) {
		Source::Worker& w = src.worker;
		w = Source::Worker();
		if (cfg.waveform) {
			w.waveRing.assign(16384, 0.f);
			w.wavePos = 0;
			w.waveCount = 0;
		}
		if (cfg.loudness)
			prepareLoudness(w, sampleRate);
		if (cfg.spectrum)
			w.fft.reset(cfg.spectrumFft, cfg.spectrumSmoothing, false, 0, 0, sampleRate);
		if (cfg.spectrogram)
			w.specFft.reset(cfg.spectrogramFft, cfg.spectrogramSmoothing, true, cfg.spectrogramCols, cfg.spectrogramRows, sampleRate);
		if (cfg.stereo)
			resetStereoBuffers(w);
		w.appliedCfg = cfg;
		w.appliedSampleRate = sampleRate;
		w.appliedVersion = version;
		w.initialized = true;
	}

	static void applyConfig(Source& src, const SourceCfg& cfg, double sampleRate, uint32_t version) {
		Source::Worker& w = src.worker;
		if (!w.initialized) {
			resetWorker(src, cfg, sampleRate, version);
			return;
		}
		const SourceCfg& old = w.appliedCfg;
		bool srChanged = std::fabs(w.appliedSampleRate - sampleRate) > 0.5;
		if (!srChanged && w.appliedVersion == version)
			return;

		// Waveform ring
		if (cfg.waveform) {
			if (!old.waveform || w.waveRing.empty()) {
				w.waveRing.assign(16384, 0.f);
				w.wavePos = 0;
				w.waveCount = 0;
			}
		}
		else if (old.waveform || !w.waveRing.empty()) {
			w.waveRing.clear();
			w.wavePos = 0;
			w.waveCount = 0;
		}

		// Loudness: only (re)allocate/initialize when enabled or the sample rate changed.
		// Integrated block history is deliberately preserved across unrelated changes.
		if (cfg.loudness) {
			if (!old.loudness || srChanged || !w.kwValid || w.kRing400.empty() || w.kRing3.empty())
				prepareLoudness(w, sampleRate);
		}
		else if (old.loudness || !w.kRing400.empty() || !w.kRing3.empty()) {
			clearLoudness(w);
		}

		// Spectrum FFT
		if (cfg.spectrum) {
			if (!old.spectrum || srChanged || old.spectrumFft != cfg.spectrumFft ||
			    old.spectrumSmoothing != cfg.spectrumSmoothing || !w.fft.enabled || w.fft.size != cfg.spectrumFft) {
				w.fft.reset(cfg.spectrumFft, cfg.spectrumSmoothing, false, 0, 0, sampleRate);
			}
		}
		else if (old.spectrum || w.fft.enabled) {
			w.fft = FftState();
		}

		// Spectrogram FFT
		if (cfg.spectrogram) {
			if (!old.spectrogram || srChanged || old.spectrogramFft != cfg.spectrogramFft ||
			    old.spectrogramCols != cfg.spectrogramCols || old.spectrogramRows != cfg.spectrogramRows ||
			    old.spectrogramSmoothing != cfg.spectrogramSmoothing || !w.specFft.enabled || !w.specFft.spectrogram) {
				w.specFft.reset(cfg.spectrogramFft, cfg.spectrogramSmoothing, true, cfg.spectrogramCols, cfg.spectrogramRows, sampleRate);
			}
		}
		else if (old.spectrogram || w.specFft.enabled) {
			w.specFft = FftState();
		}

		// Stereo buffers
		if (cfg.stereo) {
			if (!old.stereo || srChanged || w.stL.empty())
				resetStereoBuffers(w);
		}
		else if (old.stereo || !w.stL.empty()) {
			clearStereoBuffers(w);
		}

		// Levels state (peak/RMS/clip) is intentionally preserved across config changes.
		w.appliedCfg = cfg;
		w.appliedSampleRate = sampleRate;
		w.appliedVersion = version;
	}

	static void computeIntegrated(Source::Worker& w) {
		const double absGatePower = std::pow(10.0, (-70.0 + 0.691) / 10.0);
		double sum = 0.0;
		int n = 0;
		for (double e : w.blockEnergies) {
			if (e > absGatePower) {
				sum += e;
				n++;
			}
		}
		if (n == 0) {
			w.integratedLufs = -70.0;
			w.activeBlocks = 0;
			w.gatedBlocks = 0;
			return;
		}
		double mean = sum / n;
		double relGate = mean * 0.1;
		double sum2 = 0.0;
		int n2 = 0;
		for (double e : w.blockEnergies) {
			if (e > absGatePower && e > relGate) {
				sum2 += e;
				n2++;
			}
		}
		w.activeBlocks = (uint64_t) n;
		w.gatedBlocks = (uint64_t) n2;
		if (n2 > 0 && sum2 > 0.0)
			w.integratedLufs = -0.691 + 10.0 * std::log10(sum2 / n2);
		else
			w.integratedLufs = -70.0;
	}

	static double correlationOf(const std::vector<float>& xs, const std::vector<float>& ys, int count, int pos) {
		int size = (int) xs.size();
		int n = std::min(count, size);
		if (n < 2)
			return 1.0;
		int start = pos - n;
		while (start < 0)
			start += size;
		if (start >= size)
			start %= size;
		double sx = 0.0, sy = 0.0, sxx = 0.0, syy = 0.0, sxy = 0.0;
		int idx = start;
		for (int i = 0; i < n; i++) {
			double x = xs[(size_t) idx];
			double y = ys[(size_t) idx];
			sx += x;
			sy += y;
			sxx += x * x;
			syy += y * y;
			sxy += x * y;
			if (++idx >= size)
				idx = 0;
		}
		double num = sxy - sx * sy / n;
		double den = (sxx - sx * sx / n) * (syy - sy * sy / n);
		if (den <= 1e-18)
			return 1.0;
		double c = num / std::sqrt(den);
		return std::fmax(-1.0, std::fmin(1.0, c));
	}

	void processSource(Source* src) {
		if (!src)
			return;
		SourceCfg cfg;
		uint32_t version = 0;
		{
			std::lock_guard<std::mutex> lk(src->cfgMutex);
			cfg = src->cfg;
			version = src->configVersion.load(std::memory_order_acquire);
		}
		double sr = src->sampleRate.load(std::memory_order_relaxed);
		if (!(sr > 1000.0))
			sr = 48000.0;

		bool configChanged = false;
		if (!src->worker.initialized) {
			resetWorker(*src, cfg, sr, version);
			configChanged = true;
		}
		else if (src->worker.appliedVersion != version || std::fabs(src->worker.appliedSampleRate - sr) > 0.5) {
			applyConfig(*src, cfg, sr, version);
			configChanged = true;
		}

		Source::Worker& w = src->worker;
		bool integratedReset = src->resetIntegratedPending.exchange(false, std::memory_order_acq_rel);
		if (integratedReset) {
			w.blockEnergies.clear();
			w.integratedLufs = -70.0;
			w.activeBlocks = 0;
			w.gatedBlocks = 0;
			w.integratedDurationMs = 0.0;
		}

		double now = system::getTime();
		bool trackLevels = cfg.levels || cfg.loudness;
		if (trackLevels) {
			// Decay the instantaneous peak over wall time, including idle ticks,
			// so stopping snapshot heartbeats does not freeze the decay.
			if (w.lastLevelTime > 0.0) {
				double dt = now - w.lastLevelTime;
				if (dt > 0.0) {
					w.peakAbs *= std::pow(0.5, dt / 0.1);
					if (w.peakAbs < 1e-7)
						w.peakAbs = 0.0;
				}
			}
			w.lastLevelTime = now;
		}

		uint64_t read = src->readPos.load(std::memory_order_relaxed);
		uint64_t write = src->writePos.load(std::memory_order_acquire);
		uint64_t available = write - read;
		uint64_t maxPerTick = 16384;
		if (available > maxPerTick) {
			// Catch up to the freshest window rather than accumulating latency
			read = write - maxPerTick;
			src->readPos.store(read, std::memory_order_release);
			src->discontinuity.fetch_add(1, std::memory_order_relaxed);
			available = maxPerTick;
		}
		bool newData = available > 0;
		if (newData)
			src->lastDataTime = now;

		bool doLoudness = cfg.loudness && w.kwValid && !w.kRing400.empty() && !w.kRing3.empty();
		bool doWaveform = cfg.waveform && !w.waveRing.empty();
		bool doSpectrum = cfg.spectrum && w.fft.enabled;
		bool doSpectrogram = cfg.spectrogram && w.specFft.enabled && w.specFft.spectrogram;
		bool doStereo = cfg.stereo && !w.stL.empty();

		double alphaFast = 0.0, alphaSlow = 0.0, alpha200 = 0.0, alpha2k = 0.0;
		if (trackLevels) {
			alphaFast = 1.0 - std::exp(-1.0 / std::max(1.0, sr * 0.3));
			alphaSlow = 1.0 - std::exp(-1.0 / std::max(1.0, sr * 1.0));
		}
		if (doStereo) {
			alpha200 = 1.0 - std::exp(-2.0 * kPi * 200.0 / sr);
			alpha2k = 1.0 - std::exp(-2.0 * kPi * 2000.0 / sr);
		}
		int n400 = (int) w.kRing400.size();
		int n3 = (int) w.kRing3.size();
		int blockSizeHop = std::max(1, (int) std::lround(sr * 0.1));
		int waveSize = (int) w.waveRing.size();
		int stSize = (int) w.stL.size();

		for (uint64_t i = 0; i < available; i++) {
			uint64_t pos = read + i;
			size_t ridx = (size_t) ((pos & kRingMask) * 2);
			float rawL = src->ring[ridx];
			float rawR = src->ring[ridx + 1];
			float mono;
			switch (src->mode) {
				case AudioChannelMode::Right: mono = rawR; break;
				case AudioChannelMode::Mid: mono = 0.5f * (rawL + rawR); break;
				case AudioChannelMode::Side: mono = 0.5f * (rawL - rawR); break;
				case AudioChannelMode::Stereo: mono = 0.5f * (rawL + rawR); break;
				default: mono = rawL; break;
			}
			double v = mono;
			if (trackLevels) {
				double a = std::fabs(v);
				if (a > w.peakAbs)
					w.peakAbs = a;
				if (a >= 10.0)
					w.clipSamples = (uint64_t) std::lround(sr * 0.25);
				else if (w.clipSamples > 0)
					w.clipSamples--;
				w.rmsFastPower += alphaFast * (v * v - w.rmsFastPower);
				w.rmsSlowPower += alphaSlow * (v * v - w.rmsSlowPower);
			}

			if (doLoudness) {
				// K-weighting loudness (BS.1770 assumes a normalized +-1 full-scale signal; Rack audio full scale is +-10 V)
				double kv = kFilterProcess(w, v / 10.0);
				double ksq = kv * kv;
				// 400 ms window
				if (w.kCount400 < n400) {
					w.kSum400 += ksq;
					w.kCount400++;
				}
				else {
					w.kSum400 -= w.kRing400[(size_t) w.kPos400];
					w.kSum400 += ksq;
				}
				w.kSum400 = std::fmax(0.0, w.kSum400);
				w.kRing400[(size_t) w.kPos400] = (float) ksq;
				if (++w.kPos400 >= n400)
					w.kPos400 = 0;
				// 3 s window
				if (w.kCount3 < n3) {
					w.kSum3 += ksq;
					w.kCount3++;
				}
				else {
					w.kSum3 -= w.kRing3[(size_t) w.kPos3];
					w.kSum3 += ksq;
				}
				w.kSum3 = std::fmax(0.0, w.kSum3);
				w.kRing3[(size_t) w.kPos3] = (float) ksq;
				if (++w.kPos3 >= n3)
					w.kPos3 = 0;
				if (w.blockEnergyCountdown <= 0)
					w.blockEnergyCountdown = blockSizeHop;
				w.blockEnergyCountdown--;
				if (w.blockEnergyCountdown <= 0) {
					w.blockEnergyCountdown = blockSizeHop;
					if (w.kCount400 >= n400) {
						double power = std::max(1e-12, w.kSum400 / (double) n400);
						if (w.blockEnergies.size() < 4096)
							w.blockEnergies.push_back(power);
						else {
							std::move(w.blockEnergies.begin() + 1, w.blockEnergies.end(), w.blockEnergies.begin());
							w.blockEnergies.back() = power;
						}
						computeIntegrated(w);
						if (w.blockEnergies.size() >= 4)
							w.integratedDurationMs = (double) w.blockEnergies.size() * 100.0;
					}
				}
			}

			// Waveform ring
			if (doWaveform) {
				w.waveRing[(size_t) w.wavePos] = mono;
				if (++w.wavePos >= waveSize)
					w.wavePos = 0;
				if (w.waveCount < (uint64_t) waveSize)
					w.waveCount++;
			}

			// Spectrum and spectrogram
			if (doSpectrum)
				w.fft.push(mono, sr, true, false);
			if (doSpectrogram)
				w.specFft.push(mono, sr, true, true);

			// Stereo analysis
			if (doStereo) {
				float L = rawL;
				float R = rawR;
				w.lp200L += alpha200 * ((double) L - w.lp200L);
				w.lp200R += alpha200 * ((double) R - w.lp200R);
				w.lp2kL += alpha2k * ((double) L - w.lp2kL);
				w.lp2kR += alpha2k * ((double) R - w.lp2kR);
				float lowL = (float) w.lp200L;
				float lowR = (float) w.lp200R;
				float highL = (float) (L - w.lp2kL);
				float highR = (float) (R - w.lp2kR);
				float midL = (float) (w.lp2kL - w.lp200L);
				float midR = (float) (w.lp2kR - w.lp200R);
				int p = w.stPos;
				w.stL[(size_t) p] = L;
				w.stR[(size_t) p] = R;
				w.lowL[(size_t) p] = lowL;
				w.lowR[(size_t) p] = lowR;
				w.midL[(size_t) p] = midL;
				w.midR[(size_t) p] = midR;
				w.highL[(size_t) p] = highL;
				w.highR[(size_t) p] = highR;
				if (++w.stPos >= stSize)
					w.stPos = 0;
				if (w.stCount < (uint64_t) stSize)
					w.stCount++;
			}
			w.samplesProcessed++;
		}
		if (newData) {
			src->readPos.store(read + available, std::memory_order_release);
		}

		bool resolved = src->resolved.load(std::memory_order_acquire);
		bool stereoPort = src->stereoPort.load(std::memory_order_relaxed);
		uint64_t dropped = src->dropped.load(std::memory_order_relaxed);
		uint64_t discontinuity = src->discontinuity.load(std::memory_order_relaxed);
		if (newData)
			src->publishPending = true;

		// Publish on new data (throttled to ~60 Hz) or on real state/config
		// changes. No idle heartbeat: age/stale reflect real data arrival time.
		bool stateChanged = configChanged || integratedReset || src->lastPublishTime <= 0.0 ||
			version != src->lastPublishedVersion ||
			resolved != src->lastPublishedResolved ||
			stereoPort != src->lastPublishedStereoPort ||
			dropped != src->lastPublishedDropped ||
			discontinuity != src->lastPublishedDiscontinuity;
		if (!stateChanged && !src->publishPending)
			return;
		if (!stateChanged) {
			if (src->lastPublishTime > 0.0 && (now - src->lastPublishTime) < 0.016)
				return;
		}

		auto snap = std::make_shared<AudioSnapshot>();
		snap->sourceName = src->name;
		snap->publishedAt = src->lastDataTime > 0.0 ? src->lastDataTime : src->createdAt;
		snap->sequence = ++src->sequence;
		snap->epoch = version;
		snap->engineFrame = src->lastFrame.load(std::memory_order_relaxed);
		snap->sampleRate = (float) sr;
		snap->channels = (src->mode == AudioChannelMode::Stereo) ? 2 : 1;
		snap->droppedSamples = dropped;
		snap->discontinuity = discontinuity;
		snap->valid = resolved && w.samplesProcessed > 0;
		if (!resolved)
			snap->error = "Source offline: module or port not found";

		// Waveform (immutable shared buffer filled once per publish)
		if (cfg.waveform && w.waveCount > 0 && !w.waveRing.empty()) {
			snap->hasWaveform = true;
			int ringSize = (int) w.waveRing.size();
			int n = (int) std::min<uint64_t>((uint64_t) std::max(1, cfg.waveformSamples), std::min<uint64_t>(w.waveCount, w.waveRing.size()));
			std::shared_ptr<std::vector<float>> wf = std::make_shared<std::vector<float>>((size_t) n);
			int start = w.wavePos - n;
			while (start < 0)
				start += ringSize;
			if (start >= ringSize)
				start %= ringSize;
			double sum = 0.0, mn = 1e9, mx = -1e9;
			int crossings = 0;
			bool prevNeg = false;
			int idx = start;
			for (int i = 0; i < n; i++) {
				float v = w.waveRing[(size_t) idx];
				if (++idx >= ringSize)
					idx = 0;
				(*wf)[(size_t) i] = v;
				sum += (double) v * v;
				mn = std::min(mn, (double) v);
				mx = std::max(mx, (double) v);
				if (v < 0.0f) prevNeg = true;
				else if (prevNeg && v >= 0.0f) {
					crossings++;
					prevNeg = false;
				}
			}
			snap->waveform = wf;
			snap->waveformRms = std::sqrt(sum / std::max(1, n));
			snap->waveformMin = mn;
			snap->waveformMax = mx;
			snap->waveformTriggerFound = crossings > 0;
			if (n > 1 && crossings > 0)
				snap->waveformFrequencyHz = (double) crossings * sr / (double) n;
		}

		// Levels / loudness support values (loudness-only still needs lufs* meters)
		double peakDbValue = -120.0;
		double rmsFastDbValue = -120.0;
		double rmsSlowDbValue = -120.0;
		bool clippedValue = false;
		if (trackLevels) {
			peakDbValue = dbFromAmplitude(w.peakAbs);
			rmsFastDbValue = dbFromAmplitude(std::sqrt(std::max(0.0, w.rmsFastPower)));
			rmsSlowDbValue = dbFromAmplitude(std::sqrt(std::max(0.0, w.rmsSlowPower)));
			clippedValue = w.clipSamples > 0;
		}
		double dt = src->lastPublishTime > 0.0 ? std::max(0.0, now - src->lastPublishTime) : 0.0;

		// Levels
		if (cfg.levels) {
			snap->hasLevels = true;
			snap->peak = w.peakAbs;
			snap->peakDb = peakDbValue;
			double decay = 20.0 * dt; // 20 dB/s peak-hold falloff
			w.peakHoldDb = std::max(peakDbValue, w.peakHoldDb - decay);
			snap->peakHoldDb = w.peakHoldDb;
			snap->rmsFastDb = rmsFastDbValue;
			snap->rmsSlowDb = rmsSlowDbValue;
			snap->clipped = clippedValue;
		}

		// Loudness
		if (cfg.loudness) {
			snap->hasLoudness = true;
			double p400 = (n400 > 0 && w.kCount400 >= n400) ? std::max(1e-12, w.kSum400 / (double) n400) : 0.0;
			double p3 = (n3 > 0 && w.kCount3 >= n3) ? std::max(1e-12, w.kSum3 / (double) n3) : 0.0;
			snap->momentaryLufs = p400 > 0.0 ? (-0.691 + 10.0 * std::log10(p400)) : -70.0;
			snap->shortTermLufs = p3 > 0.0 ? (-0.691 + 10.0 * std::log10(p3)) : -70.0;
			snap->integratedLufs = w.integratedLufs;
			snap->integratedActiveBlocks = w.activeBlocks;
			snap->integratedGatedBlocks = w.gatedBlocks;
			snap->integratedDurationMs = w.integratedDurationMs;
			snap->lufsRmsFastDb = rmsFastDbValue;
			snap->lufsRmsSlowDb = rmsSlowDbValue;
			snap->lufsPeakDb = peakDbValue;
			snap->lufsClipped = clippedValue;
		}

		// Spectrum (share immutable copy-on-write buffers; no per-publish copy)
		if (cfg.spectrum && w.fft.enabled && w.fft.latestDbShared && w.fft.latestDbShared->size() >= 2 && w.fft.latestHzShared) {
			snap->hasSpectrum = true;
			snap->fftSize = w.fft.size;
			snap->spectrumDb = w.fft.latestDbShared;
			snap->spectrumHz = w.fft.latestHzShared;
			snap->peakHz = w.fft.latestHzShared->empty() ? 0.0 : w.fft.peakHz;
			if (snap->peakHz > 0.0) {
				double b = snap->peakHz * w.fft.size / sr;
				int k = (int) std::llround(b);
				if (k >= 0 && k < (int) w.fft.latestDbShared->size())
					snap->spectrumPeakDb = (*w.fft.latestDbShared)[(size_t) k];
			}
			snap->peakNote = w.fft.peakNote;
		}

		// Spectrogram: share immutable column tiles (publishing copies only pointers)
		if (cfg.spectrogram && w.specFft.enabled && w.specFft.spectrogram) {
			snap->hasSpectrogram = true;
			snap->spectrogramFftSize = w.specFft.size;
			snap->spectrogramColumns = w.specFft.cols;
			snap->spectrogramRows = w.specFft.rows;
			snap->spectrogramColumnTiles.reserve(w.specFft.specColumnTiles.size());
			for (const auto& tile : w.specFft.specColumnTiles)
				snap->spectrogramColumnTiles.push_back(tile);
			snap->spectrogramColumnWrite = (uint32_t) w.specFft.writeCol;
			snap->spectrogramFrames = w.specFft.specFrames;
		}

		// Stereo (immutable shared buffers)
		if (cfg.stereo && !w.stL.empty()) {
			snap->hasStereo = true;
			snap->stereoAvailable = (src->mode == AudioChannelMode::Stereo) && stereoPort;
			int n = (int) std::min<uint64_t>(w.stCount, (uint64_t) w.stL.size());
			snap->stereoPointCount = n;
			if (n > 0) {
				int start = w.stPos - n;
				while (start < 0)
					start += stSize;
				if (start >= stSize)
					start %= stSize;
				std::shared_ptr<std::vector<float>> xs = std::make_shared<std::vector<float>>((size_t) n);
				std::shared_ptr<std::vector<float>> ys = std::make_shared<std::vector<float>>((size_t) n);
				double mSum = 0.0, sSum = 0.0, lSum = 0.0, rSum = 0.0;
				int idx = start;
				for (int i = 0; i < n; i++) {
					double L = w.stL[(size_t) idx];
					double R = w.stR[(size_t) idx];
					(*xs)[(size_t) i] = (float) L;
					(*ys)[(size_t) i] = (float) R;
					double M = 0.5 * (L + R);
					double S = 0.5 * (L - R);
					mSum += M * M;
					sSum += S * S;
					lSum += L * L;
					rSum += R * R;
					if (++idx >= stSize)
						idx = 0;
				}
				snap->stereoX = xs;
				snap->stereoY = ys;
				int corrCount = w.stCount > 1024 ? 1024 : (int) w.stCount;
				snap->correlation = correlationOf(w.stL, w.stR, corrCount, w.stPos);
				snap->correlationLow = correlationOf(w.lowL, w.lowR, corrCount, w.stPos);
				snap->correlationMid = correlationOf(w.midL, w.midR, corrCount, w.stPos);
				snap->correlationHigh = correlationOf(w.highL, w.highR, corrCount, w.stPos);
				double rmsM = std::sqrt(mSum / std::max(1, n));
				double rmsS = std::sqrt(sSum / std::max(1, n));
				double rmsL = std::sqrt(lSum / std::max(1, n));
				double rmsR = std::sqrt(rSum / std::max(1, n));
				snap->stereoWidth = rmsM > 1e-9 ? rmsS / rmsM : 0.0;
				snap->stereoBalance = (rmsL + rmsR) > 1e-9 ? (rmsR - rmsL) / (rmsR + rmsL) : 0.0;
			}
		}

		// Publish; destroy the previous snapshot outside snapMutex.
		AudioSnapshotPtr oldSnap;
		{
			std::lock_guard<std::mutex> lk(src->snapMutex);
			oldSnap = std::move(src->snapshot);
			src->snapshot = snap;
			src->lastPublishTime = now;
		}
		oldSnap.reset();
		src->publishPending = false;
		src->lastPublishedVersion = version;
		src->lastPublishedResolved = resolved;
		src->lastPublishedStereoPort = stereoPort;
		src->lastPublishedDropped = dropped;
		src->lastPublishedDiscontinuity = discontinuity;
	}

	void workerLoop() {
		std::vector<std::shared_ptr<Source>> work;
		work.reserve(kMaxSourcesActive);
		while (!stop.load(std::memory_order_acquire)) {
			work.clear();
			bool anyActive = false;
			{
				std::lock_guard<std::mutex> lk(listMutex);
				reapRetiredLocked();
				anyActive = !byName.empty();
				for (auto& kv : byName) {
					const std::shared_ptr<Source>& src = kv.second;
					if (!src)
						continue;
					if (src->workerBusy.exchange(true, std::memory_order_acq_rel))
						continue;
					work.push_back(src);
				}
			}
			for (auto& src : work) {
				processSource(src.get());
				src->workerBusy.store(false, std::memory_order_release);
			}
			waitForWork(anyActive);
		}
	}

	void startWorker() {
		if (started)
			return;
		if (workerThread.joinable())
			workerThread.join();
		stop.store(false, std::memory_order_release);
		workerThread = std::thread([this]() { workerLoop(); });
		started = true;
	}
};


AudioAnalysis::AudioAnalysis() {
	impl = new Impl();
	impl->analysis = this;
}


AudioAnalysis::~AudioAnalysis() {
	impl->stopWorker();
	delete impl;
	impl = nullptr;
}


void AudioAnalysis::ensureAttached() {
	if (impl)
		impl->ensureAttached();
}


void AudioAnalysis::detach() {
	if (impl) {
		// ensureAttached() must restore both listener and worker after detach().
		impl->restartWorker = true;
		impl->stopWorker();
	}
}


bool AudioAnalysis::createOrGetSource(const std::string& name, int64_t moduleId, int portId, const std::string& channelMode, std::string* error) {
	if (!impl)
		return false;
	if (name.empty() || name.size() > 64) {
		if (error) *error = "Audio source name must be 1..64 characters";
		return false;
	}
	AudioChannelMode mode;
	if (!parseAudioChannelMode(channelMode, &mode)) {
		if (error) *error = "Unknown audio channel mode: " + channelMode;
		return false;
	}
	{
		std::lock_guard<std::mutex> lk(impl->listMutex);
		impl->reapRetiredLocked();
		auto it = impl->byName.find(name);
		if (it != impl->byName.end()) {
			Impl::Source* s = it->second.get();
			if (s->moduleId == moduleId && s->portId == portId && s->mode == mode) {
				// Existing source: fall through to ensure attachment/worker.
			}
			else {
				if (error) *error = "Audio source '" + name + "' is already bound to another port";
				return false;
			}
		}
		else {
			if ((int) impl->byName.size() >= kMaxSourcesActive) {
				if (error) *error = "Audio source limit reached (" + std::to_string(kMaxSourcesActive) + ")";
				return false;
			}
			if ((int) impl->allSources.size() >= kMaxSourcesAllocated) {
				if (error) *error = "Audio source allocation limit reached; reload the patch";
				return false;
			}
			int slot = -1;
			for (int i = 0; i < kMaxSourcesActive; i++) {
				if (!impl->slots[i].load(std::memory_order_relaxed)) {
					slot = i;
					break;
				}
			}
			if (slot < 0) {
				if (error) *error = "No free audio tap slot";
				return false;
			}
			std::shared_ptr<Impl::Source> src(new Impl::Source());
			src->name = name;
			src->moduleId = moduleId;
			src->portId = portId;
			src->mode = mode;
			Impl::Source* raw = src.get();
			impl->allSources.push_back(src);
			impl->byName[name] = src;
			impl->slots[slot].store(raw, std::memory_order_seq_cst);
			impl->activeSourceCount.fetch_add(1, std::memory_order_acq_rel);
		}
	}
	// Start listener/worker lazily on first use and wake it immediately.
	impl->ensureAttached();
	impl->startWorker();
	impl->wakeWorker();
	return true;
}


bool AudioAnalysis::hasSource(const std::string& name) const {
	std::lock_guard<std::mutex> lk(impl->listMutex);
	return impl->byName.find(name) != impl->byName.end();
}


bool AudioAnalysis::releaseSource(const std::string& name) {
	std::shared_ptr<Impl::Source> src;
	bool becameEmpty = false;
	{
		std::lock_guard<std::mutex> lk(impl->listMutex);
		auto it = impl->byName.find(name);
		if (it == impl->byName.end())
			return false;
		src = it->second;
		impl->byName.erase(it);
		for (int i = 0; i < kMaxSourcesActive; i++) {
			if (impl->slots[i].load(std::memory_order_relaxed) == src.get()) {
				impl->slots[i].store(nullptr, std::memory_order_seq_cst);
				break;
			}
		}
		src->active = false;
		src->retiredAt = system::getTime();
		src->retiredBlock = impl->blockCounter.load(std::memory_order_seq_cst);
		int count = impl->activeSourceCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
		becameEmpty = count <= 0;
	}
	// Join/wake outside listMutex to avoid lock-order inversion with the worker.
	if (becameEmpty) {
		impl->stopWorkerThread();
		impl->detachListener();
		// setAudioTapListener(nullptr) waited for any in-flight audio block,
		// so all retired sources can now be reclaimed immediately.
		std::lock_guard<std::mutex> lk(impl->listMutex);
		impl->reapRetiredLocked(true);
	}
	else {
		impl->wakeWorker();
	}
	return true;
}


void AudioAnalysis::clearSources() {
	{
		std::lock_guard<std::mutex> lk(impl->listMutex);
		double now = system::getTime();
		for (auto& kv : impl->byName) {
			Impl::Source* src = kv.second.get();
			src->active = false;
			src->retiredAt = now;
			src->retiredBlock = impl->blockCounter.load(std::memory_order_seq_cst);
			for (int i = 0; i < kMaxSourcesActive; i++) {
				if (impl->slots[i].load(std::memory_order_relaxed) == src)
					impl->slots[i].store(nullptr, std::memory_order_seq_cst);
			}
		}
		impl->byName.clear();
		impl->activeSourceCount.store(0, std::memory_order_release);
		impl->reapRetiredLocked();
	}
	impl->stopWorkerThread();
	impl->detachListener();
	{
		std::lock_guard<std::mutex> lk(impl->listMutex);
		impl->reapRetiredLocked(true);
	}
}


std::vector<AudioSourceInfo> AudioAnalysis::listSources() const {
	std::lock_guard<std::mutex> lk(impl->listMutex);
	std::vector<AudioSourceInfo> out;
	for (const auto& kv : impl->byName) {
		Impl::Source* s = kv.second.get();
		AudioSourceInfo info;
		info.name = s->name;
		info.moduleId = s->moduleId;
		info.portId = s->portId;
		info.channelMode = audioChannelModeName(s->mode);
		info.active = s->active;
		info.resolved = s->resolved.load(std::memory_order_relaxed);
		info.droppedSamples = s->dropped.load(std::memory_order_relaxed);
		info.discontinuity = s->discontinuity.load(std::memory_order_relaxed);
		out.push_back(info);
	}
	return out;
}


AudioSnapshotPtr AudioAnalysis::latest(const std::string& name) const {
	std::shared_ptr<Impl::Source> src;
	{
		std::lock_guard<std::mutex> lk(impl->listMutex);
		auto it = impl->byName.find(name);
		if (it != impl->byName.end())
			src = it->second;
	}
	if (!src)
		return nullptr;
	std::lock_guard<std::mutex> lk(src->snapMutex);
	return src->snapshot;
}


#define AUDIO_WITH_SOURCE(NAME, BODY) \
	std::shared_ptr<Impl::Source> src; \
	{ \
		std::lock_guard<std::mutex> lk(impl->listMutex); \
		auto it = impl->byName.find(NAME); \
		if (it == impl->byName.end()) return false; \
		src = it->second; \
	} \
	bool changed = false; \
	{ \
		std::lock_guard<std::mutex> cfgLk(src->cfgMutex); \
		SourceCfg next = src->cfg; \
		BODY; \
		changed = (next.waveform != src->cfg.waveform || \
			next.waveformSamples != src->cfg.waveformSamples || \
			next.levels != src->cfg.levels || \
			next.loudness != src->cfg.loudness || \
			next.spectrum != src->cfg.spectrum || \
			next.spectrumFft != src->cfg.spectrumFft || \
			next.spectrumSmoothing != src->cfg.spectrumSmoothing || \
			next.spectrogram != src->cfg.spectrogram || \
			next.spectrogramFft != src->cfg.spectrogramFft || \
			next.spectrogramCols != src->cfg.spectrogramCols || \
			next.spectrogramRows != src->cfg.spectrogramRows || \
			next.spectrogramSmoothing != src->cfg.spectrogramSmoothing || \
			next.stereo != src->cfg.stereo); \
		if (changed) { \
			src->cfg = next; \
			src->configVersion.fetch_add(1, std::memory_order_release); \
		} \
	} \
	if (changed) { \
		impl->wakeWorker(); \
	} \
	return true


bool AudioAnalysis::setWaveform(const std::string& name, int samples) {
	int normalizedSamples = (int) std::max(16, std::min(16384, samples));
	AUDIO_WITH_SOURCE(name, {
		next.waveform = samples > 0;
		next.waveformSamples = normalizedSamples;
	});
}


bool AudioAnalysis::setLevels(const std::string& name) {
	AUDIO_WITH_SOURCE(name, next.levels = true);
}


bool AudioAnalysis::setLoudness(const std::string& name) {
	AUDIO_WITH_SOURCE(name, next.loudness = true);
}


bool AudioAnalysis::setSpectrum(const std::string& name, int fftSize, double smoothing) {
	static const int allowed[] = {1024, 2048, 4096, 8192, 16384};
	bool ok = false;
	for (int s : allowed) if (s == fftSize) ok = true;
	if (!ok)
		fftSize = 2048;
	if (!(smoothing >= 0.0 && smoothing < 1.0))
		smoothing = 0.0;
	AUDIO_WITH_SOURCE(name, {
		next.spectrum = true;
		next.spectrumFft = fftSize;
		next.spectrumSmoothing = smoothing;
	});
}


bool AudioAnalysis::setSpectrogram(const std::string& name, int fftSize, int columns, int rows, double smoothing) {
	static const int allowed[] = {1024, 2048, 4096, 8192};
	bool ok = false;
	for (int s : allowed) if (s == fftSize) ok = true;
	if (!ok)
		fftSize = 2048;
	columns = (int) std::max(16, std::min(256, columns));
	rows = (int) std::max(16, std::min(512, rows));
	if (!(smoothing >= 0.0 && smoothing < 1.0))
		smoothing = 0.0;
	AUDIO_WITH_SOURCE(name, {
		next.spectrogram = true;
		next.spectrogramFft = fftSize;
		next.spectrogramCols = columns;
		next.spectrogramRows = rows;
		next.spectrogramSmoothing = smoothing;
	});
}


bool AudioAnalysis::setStereo(const std::string& name) {
	AUDIO_WITH_SOURCE(name, next.stereo = true);
}


bool AudioAnalysis::resetIntegrated(const std::string& name) {
	std::shared_ptr<Impl::Source> src;
	{
		std::lock_guard<std::mutex> lk(impl->listMutex);
		auto it = impl->byName.find(name);
		if (it == impl->byName.end())
			return false;
		src = it->second;
	}
	// Only reset integrated loudness history, never the whole worker/config.
	src->resetIntegratedPending.store(true, std::memory_order_release);
	impl->wakeWorker();
	return true;
}


void AudioAnalysis::beginAudioBlock(engine::Engine* eng, int frames, int64_t blockFrame) {
	if (!impl || !eng)
		return;
	Impl* im = impl;
	im->audioBlockActive.store(true, std::memory_order_seq_cst);
	im->activeTapCount = 0;
	float sampleRate = eng->getSampleRate();
	for (int i = 0; i < kMaxSourcesActive; i++) {
		Impl::Source* src = im->slots[i].load(std::memory_order_seq_cst);
		if (!src)
			continue;
		engine::Module* m = eng->getModule_NoLock(src->moduleId);
		if (m && src->portId >= 0 && src->portId < (int) m->outputs.size()) {
			engine::Output* port = &m->outputs[(size_t) src->portId];
			src->resolved.store(true, std::memory_order_release);
			src->stereoPort.store(port->getChannels() > 1, std::memory_order_release);
			Impl::ActiveTap& tap = im->activeTaps[im->activeTapCount++];
			tap.src = src;
			tap.port = port;
			tap.writePos = src->writePos.load(std::memory_order_relaxed);
			tap.readPos = src->readPos.load(std::memory_order_acquire);
			tap.lastFrame = src->lastFrame.load(std::memory_order_relaxed);
			tap.droppedDelta = 0;
			tap.wrote = false;
		}
		else {
			src->resolved.store(false, std::memory_order_release);
		}
		src->sampleRate.store(sampleRate, std::memory_order_relaxed);
	}
}


void AudioAnalysis::captureAudioFrame(int64_t frame) {
	if (!impl)
		return;
	Impl* im = impl;
	for (int i = 0; i < im->activeTapCount; i++) {
		Impl::ActiveTap& tap = im->activeTaps[i];
		engine::Output* port = tap.port;
		float l = port->getVoltage(0);
		float r = port->getChannels() >= 2 ? port->getVoltage(1) : l;
		if (tap.writePos - tap.readPos >= kRingFrames) {
			tap.droppedDelta++;
			continue;
		}
		size_t idx = (size_t) ((tap.writePos & kRingMask) * 2);
		tap.src->ring[idx] = l;
		tap.src->ring[idx + 1] = r;
		tap.writePos++;
		tap.wrote = true;
		tap.lastFrame = frame;
	}
}


void AudioAnalysis::endAudioBlock() {
	if (!impl)
		return;
	Impl* im = impl;
	for (int i = 0; i < im->activeTapCount; i++) {
		Impl::ActiveTap& tap = im->activeTaps[i];
		if (tap.droppedDelta)
			tap.src->dropped.fetch_add(tap.droppedDelta, std::memory_order_relaxed);
		if (tap.wrote) {
			tap.src->lastFrame.store(tap.lastFrame, std::memory_order_relaxed);
			tap.src->writePos.store(tap.writePos, std::memory_order_release);
		}
	}
	im->activeTapCount = 0;
	im->blockCounter.fetch_add(1, std::memory_order_seq_cst);
	im->audioBlockActive.store(false, std::memory_order_seq_cst);
}


} // namespace app
} // namespace rack
