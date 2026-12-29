// SPDX-License-Identifier: GPL-2.0-or-later
#include "VocalRecorder.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>

#include <QCoreApplication>
#include <SDL2/SDL_version.h>

#include "VocalTakeWriter.h"

namespace lmms {

VocalRecorder::~VocalRecorder()
{
	stop();
}

QString VocalRecorder::validateDevice(const QString& name, const QStringList& inputs)
{
	if (name.isEmpty()) { return {}; } // Explicit system default.
	const auto matches = inputs.count(name);
	if (!matches || name.contains(QChar::Null))
	{
		return QCoreApplication::translate("VocalRecorder",
			"The selected microphone is no longer available. Select another microphone.");
	}
	if (matches > 1)
	{
		return QCoreApplication::translate("VocalRecorder",
			"Several microphones have this name. Rename one in Windows or explicitly choose the system default.");
	}
	return {};
}

int SDLCALL VocalRecorder::watchDevice(void* user, SDL_Event* event) noexcept
{
	// SDL may run event watches off the GUI thread. Observe without consuming
	// events or calling into SDL, and keep the device ID stable until removal.
#if SDL_VERSION_ATLEAST(2, 0, 4)
	auto& self = *static_cast<VocalRecorder*>(user);
	if (event->type == SDL_AUDIODEVICEREMOVED && event->adevice.iscapture && event->adevice.which == self.m_device)
	{
		self.m_deviceLost.store(true);
	}
#endif
	return 1;
}

bool VocalRecorder::start(const QString& device, Input input, const QString& directory)
{
	if (m_device || m_stopped) { return false; }

	// The dialog's device list may be stale. Never retry a named device as
	// nullptr or let an ambiguous name silently pick the first match.
	if (!device.isEmpty())
	{
		QStringList inputs;
		const int count = SDL_GetNumAudioDevices(1);
		for (int i = 0; i < count; ++i)
		{
			if (const auto name = SDL_GetAudioDeviceName(i, 1)) { inputs.append(QString::fromUtf8(name)); }
		}
		m_result.error = validateDevice(device, inputs);
		if (!m_result.error.isEmpty())
		{
			stop();
			return false;
		}
	}

	// Finish the initial disk flush before opening the mic. An unwritable
	// folder must never activate input, even briefly in the paused state.
	try
	{
		std::promise<bool> ready;
		auto opened = ready.get_future();
		m_worker = std::thread(&VocalRecorder::writeTake, this, directory, input, std::move(ready));
		if (!opened.get())
		{
			stop();
			return false;
		}
	}
	catch (const std::exception&)
	{
		// Thread creation failed or the worker exited before signalling readiness.
		stop();
		if (m_result.error.isEmpty())
		{
			m_result.error = QCoreApplication::translate("VocalRecorder", "Could not start the recording writer.");
		}
		return false;
	}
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
		const auto error = QString::fromUtf8(SDL_GetError());
		stop(); // Join the writer and remove its empty temporary file before setting the error.
		m_result.error = QCoreApplication::translate("VocalRecorder",
			"Could not open the microphone. Check the device and Windows microphone permissions.\n%1").arg(error);
		return false;
	}
	SDL_AddEventWatch(watchDevice, this);
	m_started = true;
	SDL_PauseAudioDevice(m_device, 0);
	if (interrupted())
	{
		stop();
		return false;
	}
	return true;
}

void SDLCALL VocalRecorder::capture(void* user, Uint8* bytes, int length) noexcept
{
	auto& self = *static_cast<VocalRecorder*>(user);
	if (length == 0) { return; }
	constexpr int frameBytes = 2 * sizeof(float);
	const auto frames = static_cast<std::size_t>(std::max(0, length) / frameBytes);
	self.m_received += frames;
	if (self.m_captureEnd.load(std::memory_order_relaxed) != CaptureEnd::None
		|| self.m_deviceLost.load() || self.m_finished.load() || self.m_stopped.load()) { return; }
	if (!bytes || length < 0 || length % frameBytes || reinterpret_cast<std::uintptr_t>(bytes) % alignof(float))
	{
		self.m_captureEnd.store(CaptureEnd::Malformed);
		return;
	}

	// Reject an entire packet on overflow. Only the take limit can intentionally
	// split a packet. Never splice the two sides of a dropout together.
	const auto count = std::min(frames, self.m_frameLimit - self.m_accepted);
	if (count > self.m_audio.free() / 2)
	{
		self.m_captureEnd.store(CaptureEnd::Overrun);
		return;
	}
	const auto written = self.m_audio.write(reinterpret_cast<const float*>(bytes), count * 2);
	self.m_accepted += written / 2;
	if (written != count * 2) { self.m_captureEnd.store(CaptureEnd::Overrun); }
	else if (self.m_accepted == self.m_frameLimit) { self.m_captureEnd.store(CaptureEnd::Limit); }
}

void VocalRecorder::writeTake(QString directory, Input input, std::promise<bool> ready)
try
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
	for (;;)
	{
		// Both signals follow the last accepted packet. A UI report of device
		// loss alone cannot guarantee this until SDL_CloseAudioDevice returns.
		const bool stopped = m_stopped.load() || m_captureEnd.load() != CaptureEnd::None;
		if (m_reader.empty())
		{
			if (stopped) { break; }
			std::this_thread::sleep_for(std::chrono::milliseconds(4));
			continue;
		}

		int count;
		float peak = 0.f;
		{
			const auto samples = m_reader.read_max(2 * mono.size());
			count = static_cast<int>(samples.size() / 2);
			for (int i = 0; i < count; ++i)
			{
				const float left = samples[2 * i];
				const float right = samples[2 * i + 1];
				mono[i] = input == Input::Left ? left : input == Input::Right ? right : (left + right) * 0.5f;
				peak = std::max(peak, std::abs(mono[i]));
			}
		} // Release the ring space before potentially slow disk I/O.
		if (!writer.write(mono.data(), count)) { break; }
		m_frames.store(static_cast<int>(writer.framesWritten()));
		m_result.peak = std::max(m_result.peak, peak);
		if (peak > m_peak.load()) { m_peak.store(peak); }
	}
	const bool complete = writer.finish();
	m_result.frames = static_cast<int>(writer.framesWritten());
	m_result.path = writer.filePath();
	if (!complete) { m_result.error = writer.errorString(); }
	m_finished.store(true);
}
catch (...)
{
	// Never allow an exception to escape a worker thread. If startup failed,
	// destroying the unsatisfied promise also releases the waiting owner.
	m_result.error = QStringLiteral("The recording writer stopped unexpectedly.");
	m_finished.store(true);
}

bool VocalRecorder::interrupted() const
{
	if (m_device && m_started && SDL_GetAudioDeviceStatus(m_device) != SDL_AUDIO_PLAYING)
	{
		m_deviceLost.store(true);
	}
	return m_deviceLost.load() || m_captureEnd.load() != CaptureEnd::None || m_finished.load();
}

VocalRecorder::Result VocalRecorder::stop()
{
	if (m_finalized) { return m_result; }
	if (m_device)
	{
		interrupted(); // Latch a device fault even if Stop beats the next UI poll.
		SDL_DelEventWatch(watchDevice, this);
		SDL_CloseAudioDevice(m_device); // waits for any callback in progress
		m_device = 0;
	}
	m_stopped.store(true);
	if (m_worker.joinable()) { m_worker.join(); }
	m_finalized = true;
	m_result.receivedFrames = m_received;
	m_result.acceptedFrames = m_accepted;
	m_result.rejectedFrames = m_received - m_accepted;

	QString reason;
	switch (m_captureEnd.load())
	{
	case CaptureEnd::Overrun:
		reason = QCoreApplication::translate("VocalRecorder", "Recording stopped because the disk writer fell behind.");
		break;
	case CaptureEnd::Malformed:
		reason = QCoreApplication::translate("VocalRecorder", "The microphone supplied an invalid audio packet.");
		break;
	case CaptureEnd::Limit:
		reason = QCoreApplication::translate("VocalRecorder",
			"Recording stopped at the ten-minute limit. Start another take to continue.");
		break;
	case CaptureEnd::None:
		if (m_deviceLost.load())
		{
			reason = QCoreApplication::translate("VocalRecorder", "The microphone paused or disconnected during recording.");
		}
		break;
	}
	if (!reason.isEmpty())
	{
		if (!m_result.error.isEmpty()) { m_result.error += '\n'; }
		m_result.error += reason;
	}
	if (m_result.frames < static_cast<int>(m_accepted))
	{
		if (!m_result.error.isEmpty()) { m_result.error += '\n'; }
		m_result.error += QCoreApplication::translate("VocalRecorder",
			"The writer saved only %1 of %2 accepted frames.").arg(m_result.frames).arg(m_result.acceptedFrames);
	}
	return m_result;
}

} // namespace lmms
