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
	std::vector<float> windowed;
	std::vector<float> output;
	std::vector<float> smoothDb;
	std::vector<float> latestDb;
	std::vector<float> latestHz;
	double peakHz = 0.0;
	double peakDb = -120.0;
	std::string peakNote;
	// Spectrogram
	bool spectrogram = false;
	int cols = 0;
	int rows = 0;
	std::vector<float> specMat;
	int writeCol = 0;
	uint64_t specFrames = 0;

	void reset(int newSize, double newSmoothing, bool newSpectrogram = false, int newCols = 0, int newRows = 0) {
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
		windowed.assign((size_t) size, 0.f);
		output.assign((size_t) size, 0.f);
		int bins = size / 2 + 1;
		smoothDb.assign((size_t) bins, -120.f);
		latestDb.assign((size_t) bins, -120.f);
		latestHz.assign((size_t) bins, 0.f);
		for (int k = 0; k < bins; k++)
			latestHz[(size_t) k] = (float) (k * 48000.0 / size);
		peakHz = 0.0;
		peakDb = -120.0;
		peakNote.clear();
		if (spectrogram) {
			specMat.assign((size_t) std::max(0, cols * rows), -120.f);
			writeCol = 0;
			specFrames = 0;
		}
	}

	void push(float sample, double sampleRate, bool computeSpectrum, bool computeSpectrogram) {
		if (!enabled || size <= 0 || !fft)
			return;
		ring[(size_t) ringPos] = sample;
		ringPos = (ringPos + 1) % size;
		if (ringCount < size)
			ringCount++;
		sinceHop++;
		if (sinceHop < hop || ringCount < size)
			return;
		sinceHop = 0;
		if (!computeSpectrum && !computeSpectrogram)
			return;

		// Hann-windowed copy in chronological order
		double winSum = 0.0;
		for (int i = 0; i < size; i++) {
			float w = (float) (0.5 - 0.5 * std::cos(2.0 * kPi * i / (double) (size - 1)));
			winSum += w;
			windowed[(size_t) i] = ring[(size_t) ((ringPos + i) % size)] * w;
		}
		fft->rfft(windowed.data(), output.data());
		int bins = size / 2 + 1;
		float norm = 2.f / (float) std::max(1.0, winSum);
		if (winSum <= 0.0) norm = 1.f / (float) size;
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
				latestHz[(size_t) k] = (float) (k * sr / size);
				if (k > 0 && dst > bestDb) {
					bestDb = dst;
					bestHz = k * sr / size;
				}
			}
			peakHz = bestHz;
			peakDb = bestDb;
			peakNote = noteNameFromFrequency(bestHz);
		}
		if (computeSpectrogram && computeSpectrum && rows > 0 && cols > 0) {
			// Map log-spaced rows from the smoothed spectrum
			double fMin = 20.0;
			double fMax = std::min(20000.0, sr * 0.5);
			for (int r = 0; r < rows; r++) {
				double t = (double) (rows - 1 - r) / (double) std::max(1, rows - 1);
				double freq = fMin * std::pow(fMax / fMin, t);
				double bin = freq * size / sr;
				int k = (int) std::llround(bin);
				if (k < 0) k = 0;
				if (k >= bins) k = bins - 1;
				float db = latestDb[(size_t) k];
				if (db < -120.f) db = -120.f;
				if (db > 12.f) db = 12.f;
				specMat[(size_t) (writeCol * rows + r)] = db;
			}
			writeCol = (writeCol + 1) % cols;
			specFrames++;
		}
	}
};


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

		// Audio-thread only cached pointers (resolved at block begin)
		engine::Output* audioPort = nullptr;

		// Control-plane config
		std::mutex cfgMutex;
		SourceCfg cfg;

		// Worker state (owned by worker thread only)
		struct Worker {
			uint32_t appliedVersion = 0;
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
			// K-weighting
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
			uint64_t lastBlockSample = 0;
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

		Source() {
			ring.assign(kRingFrames * 2, 0.f);
		}
	};

	std::mutex listMutex;
	std::atomic<Source*> slots[kMaxSourcesActive];
	std::vector<std::unique_ptr<Source>> allSources;
	std::map<std::string, Source*> byName;

	engine::Engine* engine = nullptr;
	std::atomic<uint64_t> blockCounter {0};
	std::thread workerThread;
	std::atomic<bool> stop {false};
	bool started = false;
	std::condition_variable wakeCv;
	std::mutex wakeMutex;

	Impl() {
		for (int i = 0; i < kMaxSourcesActive; i++)
			slots[i].store(nullptr, std::memory_order_relaxed);
	}
	~Impl() {
		stopWorker();
	}

	void reapRetiredLocked() {
		double now = system::getTime();
		allSources.erase(std::remove_if(allSources.begin(), allSources.end(), [&](const std::unique_ptr<Source>& src) {
			if (!src || src->active || src->workerBusy.load(std::memory_order_acquire))
				return false;
			if (src->retiredAt <= 0.0)
				src->retiredAt = now;
			// Two-stage safety: slots are cleared, worker is excluded by
			// listMutex/workerBusy, and either an audio block completed after
			// retirement or a 1 s fallback elapsed (engine stopped).
			double elapsed = now - src->retiredAt;
			if (elapsed < kRetiredGraceSeconds)
				return false;
			bool blockDone = blockCounter.load(std::memory_order_acquire) > src->retiredBlock;
			return blockDone || elapsed >= 1.0;
		}), allSources.end());
	}

	void ensureAttached() {
		if (!APP || !APP->engine)
			return;
		if (engine == APP->engine)
			return;
		if (engine)
			engine->setAudioTapListener(nullptr);
		engine = APP->engine;
		engine->setAudioTapListener(analysis);
	}

	void stopWorker() {
		stop.store(true, std::memory_order_release);
		if (workerThread.joinable())
			workerThread.join();
		if (engine) {
			if (engine->getAudioTapListener() == analysis)
				engine->setAudioTapListener(nullptr);
			engine = nullptr;
		}
	}

	AudioAnalysis* analysis = nullptr;

	static double kFilterProcess(const SourceCfg& cfg, Source::Worker& w, double x, double sampleRate) {
		// ITU-R BS.1770-4 K-weighting. Standard coefficients at 48 kHz; RBJ approximation elsewhere.
		double b0, b1, b2, a1, a2, c0, c1, c2, d1, d2;
		if (std::fabs(sampleRate - 48000.0) < 1.0) {
			b0 = 1.53512485958697;
			b1 = -2.69169618940638;
			b2 = 1.19839281085285;
			a1 = -1.69065929318241;
			a2 = 0.73248077421585;
			c0 = 1.0;
			c1 = -2.0;
			c2 = 1.0;
			d1 = -1.99004745483398;
			d2 = 0.99007225036621;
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
			b0 = (A * ((A + 1.0) + (A - 1.0) * cosw0 + 2.0 * sqA * alpha)) / a0;
			b1 = (-2.0 * A * ((A - 1.0) + (A + 1.0) * cosw0)) / a0;
			b2 = (A * ((A + 1.0) + (A - 1.0) * cosw0 - 2.0 * sqA * alpha)) / a0;
			a1 = (2.0 * ((A - 1.0) - (A + 1.0) * cosw0)) / a0;
			a2 = ((A + 1.0) - (A - 1.0) * cosw0 - 2.0 * sqA * alpha) / a0;
			// High-pass 38.135 Hz Q=0.500327
			f0 = 38.13547087602444;
			Q = 0.5003270373238773;
			w0 = 2.0 * kPi * f0 / fs;
			alpha = std::sin(w0) / (2.0 * Q);
			cosw0 = std::cos(w0);
			a0 = 1.0 + alpha;
			c0 = ((1.0 + cosw0) * 0.5) / a0;
			c1 = -(1.0 + cosw0) / a0;
			c2 = c0;
			d1 = (-2.0 * cosw0) / a0;
			d2 = (1.0 - alpha) / a0;
		}
		double y = b0 * x + b1 * w.kx1 + b2 * w.kx2 - a1 * w.ky1 - a2 * w.ky2;
		w.kx2 = w.kx1;
		w.kx1 = x;
		w.ky2 = w.ky1;
		w.ky1 = y;
		double out = c0 * y + c1 * w.hx1 + c2 * w.hx2 - d1 * w.hy1 - d2 * w.hy2;
		w.hx2 = w.hx1;
		w.hx1 = y;
		w.hy2 = w.hy1;
		w.hy1 = out;
		return out;
	}

	static void resetWorker(Source& src, const SourceCfg& cfg, double sampleRate) {
		Source::Worker& w = src.worker;
		w = Source::Worker();
		w.waveRing.assign(16384, 0.f);
		int n400 = std::max(1, (int) std::lround(sampleRate * 0.4));
		int n3 = std::max(n400 + 1, (int) std::lround(sampleRate * 3.0));
		w.kRing400.assign((size_t) n400, 0.f);
		w.kRing3.assign((size_t) n3, 0.f);
		w.stL.assign(1024, 0.f);
		w.stR.assign(1024, 0.f);
		w.lowL.assign(1024, 0.f);
		w.lowR.assign(1024, 0.f);
		w.midL.assign(1024, 0.f);
		w.midR.assign(1024, 0.f);
		w.highL.assign(1024, 0.f);
		w.highR.assign(1024, 0.f);
		if (cfg.spectrum)
			w.fft.reset(cfg.spectrumFft, cfg.spectrumSmoothing, false, 0, 0);
		if (cfg.spectrogram)
			w.specFft.reset(cfg.spectrogramFft, cfg.spectrogramSmoothing, true, cfg.spectrogramCols, cfg.spectrogramRows);
		w.appliedVersion = cfg.epoch;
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
		int n = std::min(count, (int) xs.size());
		if (n < 2)
			return 1.0;
		double sx = 0.0, sy = 0.0, sxx = 0.0, syy = 0.0, sxy = 0.0;
		for (int i = 0; i < n; i++) {
			int idx = (pos - n + i) % (int) xs.size();
			if (idx < 0) idx += (int) xs.size();
			double x = xs[(size_t) idx];
			double y = ys[(size_t) idx];
			sx += x;
			sy += y;
			sxx += x * x;
			syy += y * y;
			sxy += x * y;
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

		if (src->worker.appliedVersion != version || src->worker.waveRing.empty() ||
		    std::fabs(src->worker.appliedSampleRate - sr) > 0.5) {
			resetWorker(*src, cfg, sr);
			src->worker.appliedVersion = version;
			src->worker.appliedSampleRate = sr;
		}

		Source::Worker& w = src->worker;
		if (src->resetIntegratedPending.exchange(false, std::memory_order_acq_rel)) {
			w.blockEnergies.clear();
			w.integratedLufs = -70.0;
			w.activeBlocks = 0;
			w.gatedBlocks = 0;
			w.integratedDurationMs = 0.0;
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
			src->lastDataTime = system::getTime();

		double alphaFast = 1.0 - std::exp(-1.0 / std::max(1.0, sr * 0.3));
		double alphaSlow = 1.0 - std::exp(-1.0 / std::max(1.0, sr * 1.0));
		double alpha200 = 1.0 - std::exp(-2.0 * kPi * 200.0 / sr);
		double alpha2k = 1.0 - std::exp(-2.0 * kPi * 2000.0 / sr);
		int n400 = (int) w.kRing400.size();
		int n3 = (int) w.kRing3.size();
		int64_t blockSizeHop = std::max(1, (int) std::lround(sr * 0.1));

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
			double a = std::fabs(v);
			if (a > w.peakAbs)
				w.peakAbs = a;
			if (a >= 10.0)
				w.clipSamples = (uint64_t) std::lround(sr * 0.25);
			else if (w.clipSamples > 0)
				w.clipSamples--;
			w.rmsFastPower += alphaFast * (v * v - w.rmsFastPower);
			w.rmsSlowPower += alphaSlow * (v * v - w.rmsSlowPower);

			// K-weighting loudness (BS.1770 assumes a normalized +-1 full-scale signal; Rack audio full scale is +-10 V)
			double kv = kFilterProcess(cfg, w, v / 10.0, sr);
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
			w.kPos400 = (w.kPos400 + 1) % n400;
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
			w.kPos3 = (w.kPos3 + 1) % n3;
			w.kSamples++;
			if (w.kCount400 >= n400 && (w.kSamples % (uint64_t) blockSizeHop) == 0) {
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

			// Waveform ring
			w.waveRing[(size_t) w.wavePos] = mono;
			w.wavePos = (w.wavePos + 1) % (int) w.waveRing.size();
			if (w.waveCount < (uint64_t) w.waveRing.size())
				w.waveCount++;

			// Spectrum and spectrogram
			if (cfg.spectrum)
				w.fft.push(mono, sr, true, false);
			if (cfg.spectrogram)
				w.specFft.push(mono, sr, true, true);

			// Stereo analysis
			if (cfg.stereo) {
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
				w.stPos = (w.stPos + 1) % 1024;
				if (w.stCount < 1024)
					w.stCount++;
			}
			w.samplesProcessed++;
		}
		if (newData) {
			src->readPos.store(read + available, std::memory_order_release);
		}

		double now = system::getTime();
		src->lastFrame.store(src->lastFrame.load(std::memory_order_relaxed), std::memory_order_relaxed);

		// Build snapshot at most ~60 Hz when new data arrived, or occasionally for state changes
		if (!newData && (now - src->lastPublishTime) < 0.05)
			return;
		if (src->lastPublishTime > 0.0 && (now - src->lastPublishTime) < 0.016)
			return;

		auto snap = std::make_shared<AudioSnapshot>();
		snap->sourceName = src->name;
		snap->publishedAt = now;
		snap->sequence = ++src->sequence;
		snap->epoch = version;
		snap->engineFrame = src->lastFrame.load(std::memory_order_relaxed);
		snap->sampleRate = (float) sr;
		snap->channels = (src->mode == AudioChannelMode::Stereo) ? 2 : 1;
		snap->droppedSamples = src->dropped.load(std::memory_order_relaxed);
		snap->discontinuity = src->discontinuity.load(std::memory_order_relaxed);
		bool resolved = src->resolved.load(std::memory_order_acquire);
		snap->valid = resolved && w.samplesProcessed > 0;
		if (!resolved)
			snap->error = "Source offline: module or port not found";

		// Waveform
		if (cfg.waveform && w.waveCount > 0) {
			snap->hasWaveform = true;
			int n = (int) std::min<uint64_t>((uint64_t) std::max(1, cfg.waveformSamples), std::min<uint64_t>(w.waveCount, w.waveRing.size()));
			snap->waveform.resize((size_t) n);
			int start = (w.wavePos - n + (int) w.waveRing.size()) % (int) w.waveRing.size();
			double sum = 0.0, mn = 1e9, mx = -1e9;
			int crossings = 0;
			bool prevNeg = false;
			for (int i = 0; i < n; i++) {
				float v = w.waveRing[(size_t) ((start + i) % (int) w.waveRing.size())];
				snap->waveform[(size_t) i] = v;
				sum += (double) v * v;
				mn = std::min(mn, (double) v);
				mx = std::max(mx, (double) v);
				if (v < 0.0f) prevNeg = true;
				else if (prevNeg && v >= 0.0f) {
					crossings++;
					prevNeg = false;
				}
			}
			snap->waveformRms = std::sqrt(sum / std::max(1, n));
			snap->waveformMin = mn;
			snap->waveformMax = mx;
			snap->waveformTriggerFound = crossings > 0;
			if (n > 1 && crossings > 0)
				snap->waveformFrequencyHz = (double) crossings * sr / (double) n;
		}

		// Levels
		if (cfg.levels) {
			snap->hasLevels = true;
			snap->peak = w.peakAbs;
			snap->peakDb = dbFromAmplitude(w.peakAbs);
			double dt = src->lastPublishTime > 0.0 ? std::max(0.0, now - src->lastPublishTime) : 0.0;
			if (src->lastPublishTime <= 0.0)
				dt = 0.0;
			double decay = 20.0 * dt; // 20 dB/s peak-hold falloff
			w.peakHoldDb = std::max(snap->peakDb, w.peakHoldDb - decay);
			snap->peakHoldDb = w.peakHoldDb;
			snap->rmsFastDb = dbFromAmplitude(std::sqrt(std::max(0.0, w.rmsFastPower)));
			snap->rmsSlowDb = dbFromAmplitude(std::sqrt(std::max(0.0, w.rmsSlowPower)));
			snap->clipped = w.clipSamples > 0;
			// Decay instantaneous peak sample window slowly between blocks
			w.peakAbs *= std::pow(0.5, dt / 0.1);
			if (w.peakAbs < 1e-7)
				w.peakAbs = 0.0;
		}

		// Loudness
		if (cfg.loudness) {
			snap->hasLoudness = true;
			double p400 = (w.kCount400 >= n400) ? std::max(1e-12, w.kSum400 / (double) n400) : 0.0;
			double p3 = (w.kCount3 >= n3) ? std::max(1e-12, w.kSum3 / (double) n3) : 0.0;
			snap->momentaryLufs = p400 > 0.0 ? (-0.691 + 10.0 * std::log10(p400)) : -70.0;
			snap->shortTermLufs = p3 > 0.0 ? (-0.691 + 10.0 * std::log10(p3)) : -70.0;
			snap->integratedLufs = w.integratedLufs;
			snap->integratedActiveBlocks = w.activeBlocks;
			snap->integratedGatedBlocks = w.gatedBlocks;
			snap->integratedDurationMs = w.integratedDurationMs;
			snap->lufsRmsFastDb = snap->rmsFastDb;
			snap->lufsRmsSlowDb = snap->rmsSlowDb;
			snap->lufsPeakDb = snap->peakDb;
			snap->lufsClipped = snap->clipped;
		}

		// Spectrum
		if (cfg.spectrum && w.fft.enabled && w.fft.latestDb.size() >= 2) {
			snap->hasSpectrum = true;
			snap->fftSize = w.fft.size;
			snap->spectrumDb = w.fft.latestDb;
			snap->spectrumHz = w.fft.latestHz;
			// Recompute frequencies for current sample rate
			for (size_t k = 0; k < snap->spectrumHz.size(); k++)
				snap->spectrumHz[k] = (float) ((double) k * sr / (double) w.fft.size);
			snap->peakHz = (double) w.fft.latestHz.empty() ? 0.0 : w.fft.peakHz;
			if (snap->peakHz > 0.0) {
				double b = snap->peakHz * w.fft.size / sr;
				int k = (int) std::llround(b);
				if (k >= 0 && k < (int) w.fft.latestDb.size())
					snap->spectrumPeakDb = w.fft.latestDb[(size_t) k];
			}
			snap->peakNote = noteNameFromFrequency(snap->peakHz);
		}

		// Spectrogram
		if (cfg.spectrogram && w.specFft.enabled && w.specFft.spectrogram) {
			snap->hasSpectrogram = true;
			snap->spectrogramFftSize = w.specFft.size;
			snap->spectrogramColumns = w.specFft.cols;
			snap->spectrogramRows = w.specFft.rows;
			snap->spectrogramDb = w.specFft.specMat;
			snap->spectrogramColumnWrite = (uint32_t) w.specFft.writeCol;
			snap->spectrogramFrames = w.specFft.specFrames;
		}

		// Stereo
		if (cfg.stereo) {
			snap->hasStereo = true;
			snap->stereoAvailable = (src->mode == AudioChannelMode::Stereo) && src->stereoPort.load(std::memory_order_relaxed);
			int n = (int) std::min<uint64_t>(w.stCount, (uint64_t) w.stL.size());
			snap->stereoPointCount = n;
			if (n > 0) {
				int start = (w.stPos - n + (int) w.stL.size()) % (int) w.stL.size();
				snap->stereoX.resize((size_t) n);
				snap->stereoY.resize((size_t) n);
				for (int i = 0; i < n; i++) {
					int idx = (start + i) % (int) w.stL.size();
					snap->stereoX[(size_t) i] = w.stL[(size_t) idx];
					snap->stereoY[(size_t) i] = w.stR[(size_t) idx];
				}
				snap->correlation = correlationOf(w.stL, w.stR, w.stCount > 1024 ? 1024 : (int) w.stCount, w.stPos);
				snap->correlationLow = correlationOf(w.lowL, w.lowR, w.stCount > 1024 ? 1024 : (int) w.stCount, w.stPos);
				snap->correlationMid = correlationOf(w.midL, w.midR, w.stCount > 1024 ? 1024 : (int) w.stCount, w.stPos);
				snap->correlationHigh = correlationOf(w.highL, w.highR, w.stCount > 1024 ? 1024 : (int) w.stCount, w.stPos);
				double mSum = 0.0, sSum = 0.0, lSum = 0.0, rSum = 0.0;
				for (int i = 0; i < n; i++) {
					int idx = (start + i) % (int) w.stL.size();
					double L = w.stL[(size_t) idx];
					double R = w.stR[(size_t) idx];
					double M = 0.5 * (L + R);
					double S = 0.5 * (L - R);
					mSum += M * M;
					sSum += S * S;
					lSum += L * L;
					rSum += R * R;
				}
				double rmsM = std::sqrt(mSum / std::max(1, n));
				double rmsS = std::sqrt(sSum / std::max(1, n));
				double rmsL = std::sqrt(lSum / std::max(1, n));
				double rmsR = std::sqrt(rSum / std::max(1, n));
				snap->stereoWidth = rmsM > 1e-9 ? rmsS / rmsM : 0.0;
				snap->stereoBalance = (rmsL + rmsR) > 1e-9 ? (rmsR - rmsL) / (rmsR + rmsL) : 0.0;
			}
		}

		{
			std::lock_guard<std::mutex> lk(src->snapMutex);
			src->snapshot = snap;
			src->lastPublishTime = now;
		}
	}

	void workerLoop() {
		while (!stop.load(std::memory_order_acquire)) {
			for (int i = 0; i < kMaxSourcesActive; i++) {
				Source* src = slots[i].load(std::memory_order_acquire);
				if (!src)
					continue;
				{
					// Mark busy under listMutex so reapRetiredLocked() cannot
					// destroy this Source while the worker uses it.
					std::lock_guard<std::mutex> lk(listMutex);
					if (slots[i].load(std::memory_order_relaxed) != src)
						continue;
					if (src->workerBusy.exchange(true, std::memory_order_acq_rel))
						continue;
				}
				processSource(src);
				src->workerBusy.store(false, std::memory_order_release);
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(4));
		}
	}

	void startWorker() {
		if (started)
			return;
		stop.store(false, std::memory_order_release);
		workerThread = std::thread([this]() { workerLoop(); });
		started = true;
	}
};


AudioAnalysis::AudioAnalysis() {
	impl = new Impl();
	impl->analysis = this;
	impl->ensureAttached();
	impl->startWorker();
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
	if (impl)
		impl->stopWorker();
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
	std::lock_guard<std::mutex> lk(impl->listMutex);
	impl->reapRetiredLocked();
	auto it = impl->byName.find(name);
	if (it != impl->byName.end()) {
		Impl::Source* s = it->second;
		if (s->moduleId == moduleId && s->portId == portId && s->mode == mode)
			return true;
		if (error) *error = "Audio source '" + name + "' is already bound to another port";
		return false;
	}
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
	std::unique_ptr<Impl::Source> src(new Impl::Source());
	src->name = name;
	src->moduleId = moduleId;
	src->portId = portId;
	src->mode = mode;
	Impl::Source* raw = src.get();
	impl->allSources.push_back(std::move(src));
	impl->byName[name] = raw;
	impl->slots[slot].store(raw, std::memory_order_release);
	return true;
}


bool AudioAnalysis::hasSource(const std::string& name) const {
	std::lock_guard<std::mutex> lk(impl->listMutex);
	return impl->byName.find(name) != impl->byName.end();
}


bool AudioAnalysis::releaseSource(const std::string& name) {
	std::lock_guard<std::mutex> lk(impl->listMutex);
	auto it = impl->byName.find(name);
	if (it == impl->byName.end())
		return false;
	Impl::Source* src = it->second;
	impl->byName.erase(it);
	for (int i = 0; i < kMaxSourcesActive; i++) {
		if (impl->slots[i].load(std::memory_order_relaxed) == src) {
			impl->slots[i].store(nullptr, std::memory_order_release);
			break;
		}
	}
	src->active = false;
	src->retiredAt = system::getTime();
	src->retiredBlock = impl->blockCounter.load(std::memory_order_acquire);
	return true;
}


void AudioAnalysis::clearSources() {
	std::lock_guard<std::mutex> lk(impl->listMutex);
	double now = system::getTime();
	for (auto& kv : impl->byName) {
		Impl::Source* src = kv.second;
		src->active = false;
		src->retiredAt = now;
		src->retiredBlock = impl->blockCounter.load(std::memory_order_acquire);
		for (int i = 0; i < kMaxSourcesActive; i++) {
			if (impl->slots[i].load(std::memory_order_relaxed) == src)
				impl->slots[i].store(nullptr, std::memory_order_release);
		}
	}
	impl->byName.clear();
	impl->reapRetiredLocked();
}


std::vector<AudioSourceInfo> AudioAnalysis::listSources() const {
	std::lock_guard<std::mutex> lk(impl->listMutex);
	std::vector<AudioSourceInfo> out;
	for (const auto& kv : impl->byName) {
		Impl::Source* s = kv.second;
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
	Impl::Source* src = nullptr;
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
	Impl::Source* src = nullptr; \
	{ \
		std::lock_guard<std::mutex> lk(impl->listMutex); \
		auto it = impl->byName.find(NAME); \
		if (it == impl->byName.end()) return false; \
		src = it->second; \
	} \
	std::lock_guard<std::mutex> cfgLk(src->cfgMutex); \
	BODY; \
	src->configVersion.fetch_add(1, std::memory_order_release); \
	return true


bool AudioAnalysis::setWaveform(const std::string& name, int samples) {
	AUDIO_WITH_SOURCE(name, {
		src->cfg.waveform = samples > 0;
		src->cfg.waveformSamples = (int) std::max(16, std::min(16384, samples));
	});
}


bool AudioAnalysis::setLevels(const std::string& name) {
	AUDIO_WITH_SOURCE(name, src->cfg.levels = true);
}


bool AudioAnalysis::setLoudness(const std::string& name) {
	AUDIO_WITH_SOURCE(name, src->cfg.loudness = true);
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
		src->cfg.spectrum = true;
		src->cfg.spectrumFft = fftSize;
		src->cfg.spectrumSmoothing = smoothing;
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
		src->cfg.spectrogram = true;
		src->cfg.spectrogramFft = fftSize;
		src->cfg.spectrogramCols = columns;
		src->cfg.spectrogramRows = rows;
		src->cfg.spectrogramSmoothing = smoothing;
	});
}


bool AudioAnalysis::setStereo(const std::string& name) {
	AUDIO_WITH_SOURCE(name, src->cfg.stereo = true);
}


bool AudioAnalysis::resetIntegrated(const std::string& name) {
	AUDIO_WITH_SOURCE(name, src->resetIntegratedPending.store(true, std::memory_order_release));
}


void AudioAnalysis::beginAudioBlock(engine::Engine* eng, int frames, int64_t blockFrame) {
	if (!impl || !eng)
		return;
	for (int i = 0; i < kMaxSourcesActive; i++) {
		Impl::Source* src = impl->slots[i].load(std::memory_order_acquire);
		if (!src)
			continue;
		engine::Module* m = eng->getModule_NoLock(src->moduleId);
		if (m && src->portId >= 0 && src->portId < (int) m->outputs.size()) {
			src->audioPort = &m->outputs[(size_t) src->portId];
			src->resolved.store(true, std::memory_order_release);
			src->stereoPort.store(src->audioPort->getChannels() > 1, std::memory_order_release);
		}
		else {
			src->audioPort = nullptr;
			src->resolved.store(false, std::memory_order_release);
		}
		src->sampleRate.store(eng->getSampleRate(), std::memory_order_relaxed);
	}
}


void AudioAnalysis::captureAudioFrame(int64_t frame) {
	if (!impl)
		return;
	for (int i = 0; i < kMaxSourcesActive; i++) {
		Impl::Source* src = impl->slots[i].load(std::memory_order_acquire);
		if (!src)
			continue;
		if (!src->audioPort)
			continue;
		engine::Output* port = src->audioPort;
		float l = port->getVoltage(0);
		float r = port->getVoltage(1);
		if (port->getChannels() < 2)
			r = l;
		uint64_t w = src->writePos.load(std::memory_order_relaxed);
		uint64_t rd = src->readPos.load(std::memory_order_acquire);
		if (w - rd >= kRingFrames) {
			src->dropped.fetch_add(1, std::memory_order_relaxed);
			continue;
		}
		size_t idx = (size_t) ((w & kRingMask) * 2);
		src->ring[idx] = l;
		src->ring[idx + 1] = r;
		src->writePos.store(w + 1, std::memory_order_release);
		src->lastFrame.store(frame, std::memory_order_relaxed);
	}
}


void AudioAnalysis::endAudioBlock() {
	if (impl)
		impl->blockCounter.fetch_add(1, std::memory_order_release);
}


} // namespace app
} // namespace rack
