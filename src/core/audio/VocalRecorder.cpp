// SPDX-License-Identifier: GPL-2.0-or-later
#include "VocalRecorder.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>

#include <QCoreApplication>

#include "VocalTakeWriter.h"

namespace lmms {

VocalRecorder::~VocalRecorder()
{
	stop();
}

bool VocalRecorder::start(const QString& device, Input input, const QString& directory)
{
	if (m_device || m_stopped) { return false; }

	SDL_AudioSpec desired{};
	desired.freq = SampleRate;
	desired.format = AUDIO_F32SYS;
	desired.channels = 2;
	desired.samples = 512;
	desired.callback = capture;
	desired.userdata = this;
	const auto name = device.toUtf8();
	// Request a fixed callback format. SDL converts device-native input as necessary.
	m_device = SDL_OpenAudioDevice(name.isEmpty() ? nullptr : name.constData(), 1, &desired, nullptr, 0);
	if (!m_device)
	{
		m_result.error = QCoreApplication::translate("VocalRecorder",
			"Could not open the microphone. Check the device and Windows microphone permissions.\n%1")
			.arg(QString::fromUtf8(SDL_GetError()));
		return false;
	}

	// Open the destination before starting capture or the backing track.
	std::promise<bool> ready;
	auto opened = ready.get_future();
	m_worker = std::thread(&VocalRecorder::writeTake, this, directory, input, std::move(ready));
	if (!opened.get())
	{
		stop();
		return false;
	}
	SDL_PauseAudioDevice(m_device, 0);
	return true;
}

void SDLCALL VocalRecorder::capture(void* user, Uint8* bytes, int length) noexcept
{
	auto& self = *static_cast<VocalRecorder*>(user);
	if (self.m_overrun.load(std::memory_order_relaxed) || length <= 0) { return; }
	const auto count = static_cast<std::size_t>(length) / sizeof(float);
	// Never splice two sides of a dropout together. Keep the contiguous prefix.
	if (count % 2 || count > self.m_audio.free()
		|| self.m_audio.write(reinterpret_cast<const float*>(bytes), count) != count)
	{
		self.m_overrun.store(true);
	}
}

void VocalRecorder::writeTake(QString directory, Input input, std::promise<bool> ready)
{
	VocalTakeWriter writer;
	if (!writer.open(directory, SampleRate))
	{
		m_result.error = writer.errorString();
		ready.set_value(false);
		return;
	}
	ready.set_value(true);

	std::array<float, 4096> mono;
	constexpr int maxFrames = SampleRate * MaxSeconds;
	while (writer.framesWritten() < maxFrames)
	{
		// stop() closes SDL first. Once stopped, drain even a short final block.
		const bool stopped = m_stopped.load() || m_overrun.load();
		if (m_reader.empty())
		{
			if (stopped) { break; }
			std::this_thread::sleep_for(std::chrono::milliseconds(4));
			continue;
		}

		const auto remaining = static_cast<std::size_t>(maxFrames - writer.framesWritten());
		const auto samples = m_reader.read_max(2 * std::min(remaining, mono.size()));
		const auto count = static_cast<int>(samples.size() / 2);
		float peak = 0.f;
		for (int i = 0; i < count; ++i)
		{
			const float left = samples[2 * i];
			const float right = samples[2 * i + 1];
			mono[i] = input == Input::Left ? left : input == Input::Right ? right : (left + right) * 0.5f;
			peak = std::max(peak, std::abs(mono[i]));
		}
		if (!writer.write(mono.data(), count)) { break; }
		m_frames.store(static_cast<int>(writer.framesWritten()));
		m_result.peak = std::max(m_result.peak, peak);
		if (peak > m_peak.load()) { m_peak.store(peak); }
	}
	const bool complete = writer.finish();
	m_result.frames = static_cast<int>(writer.framesWritten());
	m_result.path = writer.filePath();
	if (!complete) { m_result.error = writer.errorString(); }
	else if (m_overrun)
	{
		m_result.error = QCoreApplication::translate("VocalRecorder",
			"Recording stopped because the disk writer fell behind. Audio up to the interruption was kept.");
	}
	else if (m_result.frames == maxFrames)
	{
		m_result.error = QCoreApplication::translate("VocalRecorder",
			"Recording stopped at the ten-minute limit. Start another take to continue.");
	}
	m_finished.store(true);
}

bool VocalRecorder::interrupted() const
{
	return m_finished.load() || m_overrun.load() ||
		(m_device && SDL_GetAudioDeviceStatus(m_device) != SDL_AUDIO_PLAYING);
}

VocalRecorder::Result VocalRecorder::stop()
{
	bool disconnected = false;
	if (m_device)
	{
		disconnected = SDL_GetAudioDeviceStatus(m_device) == SDL_AUDIO_STOPPED;
		SDL_CloseAudioDevice(m_device); // waits for any callback in progress
		m_device = 0;
	}
	m_stopped.store(true);
	if (m_worker.joinable()) { m_worker.join(); }
	if (disconnected && m_result.error.isEmpty())
	{
		m_result.error = QCoreApplication::translate("VocalRecorder", "The microphone disconnected during recording.");
	}
	return m_result;
}

} // namespace lmms
