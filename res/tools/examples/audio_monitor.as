// Real-time audio analysis example (rack.audio).
//
// Run from the console or attach as a script. Taps a module output port,
// enables spectrum / levels / loudness analysis and prints the latest values.

void main() {
	Module m = rack.module(5592770251209570); // replace with your module id
	if (m.id < 0) {
		println("Module not found; update the id in this example.");
		return;
	}
	AudioSource src = rack.audio.source("vca_out", m.id, 0, "mono");
	src.setWaveform(4096);
	src.setLevels();
	src.setLoudness();
	src.setSpectrum(2048, 0.6);

	AudioSnapshot@ s = src.snapshot();
	if (s is null || !s.valid) {
		println("Waiting for the first audio snapshot...");
		return;
	}
	println("Peak " + s.peakDb + " dBFS, RMS fast " + s.rmsFastDb + " dBFS");
	println("LUFS M/S/I " + s.momentaryLufs + " / " + s.shortTermLufs + " / " + s.integratedLufs);
	println("Spectrum peak " + s.spectrumPeakHz + " Hz (" + s.spectrumPeakNote + ")");
}
