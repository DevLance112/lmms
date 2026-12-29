// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef LMMS_VOCAL_TIMING_H
#define LMMS_VOCAL_TIMING_H

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <span>
#include <vector>

#include "SampleFrame.h"

namespace lmms::VocalTiming {

// One short, tapered sweep at -24 dBFS. Matching three independent peaks
// rejects speech, silence and isolated knocks. All positions are at 48 kHz.
constexpr int Rate = 48000;
constexpr int DurationMs = 2450;
constexpr std::array Starts{400, 1050, 1700};

inline auto sweep()
{
	std::array<float, Rate / 25> result;
	for (int i = 0; i < static_cast<int>(result.size()); ++i)
	{
		const double t = i / static_cast<double>(Rate);
		const double window = std::sin(std::numbers::pi * i / result.size());
		result[i] = 0.063 * window * window * std::sin(2 * std::numbers::pi * t * (750 + 37500 * t));
	}
	return result;
}

inline auto reference(int repeatAfterMs = 0)
{
	if (repeatAfterMs < 0 || repeatAfterMs > 300000) { return std::vector<SampleFrame>{}; }
	std::vector<SampleFrame> frames((DurationMs + repeatAfterMs) * (Rate / 1000));
	const auto pulse = sweep();
	for (auto pos : Starts)
	{
		for (std::size_t i = 0; i < pulse.size(); ++i)
		{
			frames[pos * 48 + i] = SampleFrame{pulse[i]};
			if (repeatAfterMs) { frames[(pos + repeatAfterMs) * 48 + i] = SampleFrame{pulse[i]}; }
		}
	}
	return frames;
}

struct Measurement
{
	double delayMs = 0;
	double spreadMs = 0;
	double confidence = 0;
	bool valid() const { return confidence >= 0.22 && spreadMs <= 8; }
};

inline Measurement measure(std::span<const SampleFrame> audio, int offsetMs = 0)
{
	if (offsetMs < 0 || offsetMs > 300000) { return {}; }
	const auto pulse = sweep();
	Measurement result;
	result.confidence = 1;
	std::array<double, Starts.size()> delays;
	double energy = 0;
	for (std::size_t j = 0; j < pulse.size(); j += 4) { energy += pulse[j] * pulse[j]; }
	for (std::size_t k = 0; k < Starts.size(); ++k)
	{
		const int expected = (offsetMs + Starts[k]) * 48;
		double best = 0;
		int lag = 0;
		// 2-frame steps with a decimated reference. Use magnitude for inverted polarity.
		for (int i = expected - 4800; i < expected + 24000 && i + pulse.size() <= audio.size(); i += 2)
		{
			double dot = 0;
			double power = 0;
			for (std::size_t j = 0; j < pulse.size(); j += 4)
			{
				const auto sample = audio[i + j].left();
				dot += sample * pulse[j];
				power += sample * sample;
			}
			const double score = power > 1e-8 ? std::abs(dot) / std::sqrt(power * energy) : 0;
			if (score > best) { best = score; lag = i - expected; }
		}
		delays[k] = lag / 48.;
		result.confidence = std::min(result.confidence, best);
	}
	std::sort(delays.begin(), delays.end());
	result.delayMs = delays[1];
	result.spreadMs = delays.back() - delays.front();
	return result;
}

} // namespace lmms::VocalTiming
#endif
