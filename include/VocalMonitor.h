// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef LMMS_VOCAL_MONITOR_H
#define LMMS_VOCAL_MONITOR_H

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <memory>

#include "AudioSdl.h"
#include "VocalMonitorEffects.h"
#include "VocalRecorder.h"

namespace lmms {

// One take, one producer (mic) and one consumer (SDL playback). This is a
// separate, disposable feed. A slow output must never delay the dry writer.
class VocalMonitor
{
public:
	enum class Output { Headphones, TimingOnly };
	explicit VocalMonitor(VocalRecorder::Input input, bool lowCut = false, Output output = Output::Headphones)
		: m_input(input), m_lowCut(lowCut), m_output(output) {}

	~VocalMonitor()
	{
		if (m_owner) { m_owner->stopVocalMonitor(*this); }
	}

	// Only the GUI thread toggles monitoring. Distinguish even a mute/unmute
	// pair between callbacks so no previously queued audio can leak through.
	void setEnabled(bool enabled)
	{
		if (enabled != (m_epoch.load() % 2 == 0)) { ++m_epoch; }
	}

	// GUI-thread poll also handles drivers that stop without a removal event.
	bool lostOutput() const
	{
		if (m_owner && SDL_GetAudioDeviceStatus(m_device) != SDL_AUDIO_PLAYING) { m_lost.store(true); }
		return m_lost.load();
	}
	unsigned dropouts() const { return m_dropouts.load(); }
	// GUI thread only, before attaching the monitor or opening the input.
	bool prepareEffects(int mixerIndex, QString& error);
	bool prepareReferenceEffects(QString& error); // Silent hardware probe only
	unsigned effectFrames() const { return m_effectFrames.load(); }

	// Smoothed age of the first packet mixed in each callback. This excludes
	// Windows buffering, A/D, D/A, Bluetooth and acoustic propagation.
	double delayMs() const
	{
		const auto us = m_delayUs.load();
		return us < 0 ? -1. : us / 1000.;
	}

	void push(const float* input, std::size_t frames, std::size_t channels) noexcept
	{
		const auto epoch = m_epoch.load();
		if (epoch % 2 || m_lost.load() || !input || (channels != 1 && channels != 2)) { return; }
		const auto written = m_written.load(std::memory_order_relaxed);
		if (frames > Capacity - (written - m_read.load(std::memory_order_acquire)))
		{
			m_overflow.store(true);
			return;
		}
		const auto arrived = Clock::now();
		for (std::size_t i = 0; i < frames; ++i)
		{
			const auto left = input[i * channels];
			const auto right = input[i * channels + channels - 1];
			m_queue[(written + i) % Capacity] = {left, right, arrived, epoch};
		}
		m_written.store(written + frames, std::memory_order_release);
	}

	// Mix into the final interleaved stereo output only, after the backing
	// track has been rendered. Nothing here is routed into a track or export.
	void mix(float* output, std::size_t frames, int rate) noexcept
	{
		if (!output || !frames) { return; }
		if (!supported(frames, rate) || (m_effects.rate() && m_effects.rate() != rate))
		{
			m_lost.store(true);
			return;
		}
		auto read = m_read.load(std::memory_order_relaxed);
		const auto written = m_written.load(std::memory_order_acquire);
		const auto epoch = m_epoch.load();
		const bool overflow = m_overflow.exchange(false);
		if (epoch % 2 || m_lost.load() || overflow)
		{
			if (overflow) { ++m_dropouts; }
			reset();
			m_read.store(written, std::memory_order_release);
			return;
		}
		// A callback already in progress when muted can finish publishing an
		// old packet even after the consumer has seen the new epoch.
		if (m_playEpoch != epoch || (read != written && m_queue[read % Capacity].epoch != epoch))
		{
			reset();
			m_playEpoch = epoch;
			while (read != written && m_queue[read % Capacity].epoch != epoch) { ++read; }
			m_read.store(read, std::memory_order_release);
		}

		// Keep one extra frame for interpolation and a little scheduling
		// headroom at startup. Re-prime after an underrun rather than repeat a
		// stale packet. Resynchronize if different device clocks drift apart.
		const auto available = written - read;
		const double step = static_cast<double>(VocalRecorder::SampleRate) / rate;
		const auto needed = static_cast<std::size_t>(std::ceil(m_phase + frames * step)) + 1;
		// WASAPI may deliver two 512-frame capture packets together, or
		// request two small output callbacks back to back. Start with three
		// packets and leave 26.7 ms in reserve at the end of the first block.
		constexpr std::size_t startup = 3 * 512;
		constexpr std::size_t reserve = 1280;
		if (available < (m_live ? needed : startup))
		{
			if (m_live)
			{
				++m_dropouts;
				// Keep the pending input and fractional sample position. A
				// short interruption need not drop any microphone frames.
				m_live = false;
				m_gain = 0.f;
				m_delayUs.store(-1);
			}
			return;
		}
		const auto now = Clock::now();
		const auto age = now - m_queue[read % Capacity].arrived;
		if (available > needed + 3072 || age > std::chrono::milliseconds(200))
		{
			++m_dropouts;
			reset();
			m_read.store(written, std::memory_order_release);
			return;
		}
		const auto us = static_cast<int>(std::chrono::duration_cast<std::chrono::microseconds>(age).count());
		// Begin partway through a large playback block when necessary. Waiting
		// for a second 4096-frame callback would overflow this 8192-frame ring.
		const auto first = m_live ? 0 : frames - std::min(frames,
			static_cast<std::size_t>((available - reserve) / step));
		m_delayUs.store(m_live ? (m_delayUs.load() * 7 + us) / 8 : us);
		m_live = true;
		const auto ramp = 500.f / rate; // 2 ms fade-in at startup or after a gap
		// One-pole 100 Hz high-pass on the monitor path only.
		const float coefficient = 1.f / (1.f + 628.31853f / rate);
		for (std::size_t i = first; i < frames; ++i)
		{
			const auto& a = m_queue[read % Capacity];
			const auto& b = m_queue[(read + 1) % Capacity];
			const auto phase = static_cast<float>(m_phase);
			const float l = sanitize(a.left + (b.left - a.left) * phase);
			const float r = sanitize(a.right + (b.right - a.right) * phase);
			using Input = VocalRecorder::Input;
			const float mono = m_input == Input::Left ? l : m_input == Input::Right ? r : (l + r) * 0.5f;
			m_gain = std::min(1.f, m_gain + ramp);
			float left = filter(m_input == Input::Split ? l : mono, coefficient, m_left);
			float right = filter(m_input == Input::Split ? r : mono, coefficient, m_right);
			if (m_effects.rate()) { m_effects.process(left, right); }
			add(output[i * 2], left);
			add(output[i * 2 + 1], right);
			m_phase += step;
			const auto advance = static_cast<std::size_t>(m_phase);
			read += advance;
			m_phase -= advance;
		}
		m_read.store(read, std::memory_order_release);
		if (m_effects.rate()) { m_effectFrames.fetch_add(static_cast<unsigned>(frames - first), std::memory_order_relaxed); }
	}

private:
	friend class AudioSdl;
	friend class VocalMonitorTest;
	using Clock = std::chrono::steady_clock;
	struct Frame
	{
		float left, right;
		Clock::time_point arrived;
		unsigned epoch;
	};
	static constexpr std::size_t Capacity = 8192;
	static_assert(std::atomic<std::size_t>::is_always_lock_free && std::atomic<unsigned>::is_always_lock_free
		&& std::atomic<bool>::is_always_lock_free);

	static bool supported(std::size_t frames, int rate) noexcept
	{
		return frames > 0 && frames <= 4096 && rate >= 44100 && rate <= 192000;
	}

	static int SDLCALL watchOutput(void* user, SDL_Event* event) noexcept
	{
		auto& self = *static_cast<VocalMonitor*>(user);
		if (event->type == SDL_AUDIODEVICEREMOVED && !event->adevice.iscapture
			&& event->adevice.which == self.m_device)
		{
			self.m_lost.store(true);
		}
		return 1;
	}

	static float sanitize(float x) { return std::isfinite(x) ? std::clamp(x, -1.f, 1.f) : 0.f; }

	float filter(float sample, float coefficient, float& low) const noexcept
	{
		if (m_lowCut)
		{
			low += (1.f - coefficient) * (sample - low);
			if (std::abs(low) < 1e-20f) { low = 0.f; }
			sample -= low;
		}
		return sample;
	}

	void add(float& output, float sample) const noexcept
	{
		// Apply the limit after all effects, including high-gain chains.
		const float contribution = sanitize(sample) * m_gain * 0.125f; // at most -18 dBFS
		// Timing probes use the real callback schedule without sending any
		// microphone audio to the output, even when the input has full signal.
		if (m_output == Output::Headphones && contribution != 0.f)
		{
			output = std::clamp(output + contribution, -1.f, 1.f);
		}
	}

	void reset() noexcept
	{
		if (m_effects.rate()) { m_effects.reset(); }
		m_phase = 0.;
		m_gain = m_left = m_right = 0.f;
		m_live = false;
		m_delayUs.store(-1);
	}

	const VocalRecorder::Input m_input;
	const bool m_lowCut;
	const Output m_output;
	VocalMonitorEffects m_effects;
	std::atomic<unsigned> m_effectFrames{0};
	AudioSdl* m_owner = nullptr;
	SDL_AudioDeviceID m_device = 0;
	const std::unique_ptr<Frame[]> m_queue = std::make_unique<Frame[]>(Capacity);
	std::atomic<std::size_t> m_written{0}, m_read{0};
	std::atomic<unsigned> m_epoch{0}, m_dropouts{0};
	std::atomic<int> m_delayUs{-1};
	mutable std::atomic<bool> m_lost{false};
	std::atomic<bool> m_overflow{false};
	// Playback callback only.
	unsigned m_playEpoch = 0;
	bool m_live = false;
	double m_phase = 0.;
	float m_gain = 0.f, m_left = 0.f, m_right = 0.f;
};

} // namespace lmms
#endif
