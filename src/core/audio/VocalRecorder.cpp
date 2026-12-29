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

#include "VocalMonitor.h"
#include "VocalTakeWriter.h"

namespace lmms {

namespace {
QStringList inputNames()
{
	QStringList inputs;
	const int count = SDL_GetNumAudioDevices(1);
	for (int i = 0; i < count; ++i)
	{
		inputs.append(QString::fromUtf8(SDL_GetAudioDeviceName(i, 1)));
	}
	return inputs;
}
} // namespace

VocalRecorder::~VocalRecorder()
{
	stop();
}

void VocalRecorder::Timing::observe(qint64 arrivalUs, quint64 frames, quint64 cumulativeFrames) noexcept
{
	if (!packets)
	{
		firstPacketUs = arrivalUs;
		firstPacketFrames = frames;
	}
	lastPacketUs = arrivalUs;
	lastPacketFrames = frames;
	++packets;
	// Regress the difference between delivered audio time and callback
	// time. A delayed final packet alone should not dictate the drift.
	const double elapsed = (arrivalUs - firstPacketUs) / 1000.;
	const double error = (cumulativeFrames - firstPacketFrames) / (SampleRate / 1000.) - elapsed;
	const double delta = elapsed - m_meanTime;
	m_meanTime += delta / packets;
	m_meanError += (error - m_meanError) / packets;
	m_variance += delta * (elapsed - m_meanTime);
	m_covariance += delta * (error - m_meanError);
}

VocalRecorder::PairTiming VocalRecorder::pairTiming(const Result& a, const Result& b)
{
	PairTiming info;
	const auto& first = a.timing;
	const auto& second = b.timing;
	info.durationDeltaMs = (b.frames - a.frames) / (SampleRate / 1000.);
	if (!first.packets || !second.packets)
	{
		info.warning = QCoreApplication::translate("VocalRecorder", "One input supplied no audio packets.");
		return info;
	}
	info.available = true;
	info.startSkewMs = (second.firstPacketUs - first.firstPacketUs) / 1000.;
	const double commonMs = (std::min(first.lastPacketUs, second.lastPacketUs)
		- std::max(first.firstPacketUs, second.firstPacketUs)) / 1000.;
	// Short runs are dominated by packet scheduling jitter. These are
	// diagnostics only. Never trim, pad or stretch either recording here.
	if (commonMs >= 10000. && first.packets >= 100 && second.packets >= 100)
	{
		info.driftAvailable = true;
		info.driftMs = (second.driftRate() - first.driftRate()) * commonMs;
	}
	if (std::abs(info.startSkewMs) > 20. || std::abs(info.durationDeltaMs) > 25. || std::abs(info.driftMs) > 10.)
	{
		info.warning = QCoreApplication::translate("VocalRecorder",
			"Input timing differs. Check alignment at the beginning and end of the two takes. "
			"First packet difference %1 ms, saved duration difference %2 ms (B minus A).")
			.arg(info.startSkewMs, 0, 'f', 1).arg(info.durationDeltaMs, 0, 'f', 1);
		if (info.driftAvailable)
		{
			info.warning += QCoreApplication::translate("VocalRecorder", " Estimated delivery drift %1 ms.")
				.arg(info.driftMs, 0, 'f', 1);
		}
	}
	return info;
}

void VocalRecorder::setLoop(double framesPerPass, int leadFrames, int passes)
{
	if (m_started || m_stopped) { return; }
	if (!std::isfinite(framesPerPass) || framesPerPass > SampleRate * MaxSeconds
		|| (framesPerPass != 0 && framesPerPass < 1) || leadFrames < 0 || leadFrames > SampleRate
		|| passes < 0 || passes > MaxPasses || (passes && (framesPerPass < 1
			|| leadFrames + std::llround(framesPerPass * passes) > static_cast<long long>(m_frameLimit))))
	{
		m_framesPerPass = -1;
		return;
	}
	m_framesPerPass = framesPerPass;
	m_leadFrames = leadFrames;
	m_requestedPasses = passes;
	m_sessionLimit = endOfPass((passes ? passes : MaxPasses) - 1);
}

std::size_t VocalRecorder::endOfPass(int pass) const
{
	if (m_framesPerPass <= 0) { return m_frameLimit; }
	// Round absolute boundaries so fractional samples do not accumulate across passes.
	return std::min<std::size_t>(m_frameLimit, m_leadFrames + std::llround((pass + 1) * m_framesPerPass));
}

QVector<float> VocalRecorder::preview(int channel) const
{
	if (channel < 0 || channel > 1) { return {}; }
	const auto& source = m_preview[channel];
	QVector<float> peaks;
	// The writer never waits on painting or resizing. Retry a snapshot if the
	// writer wrapped onto its oldest element while the GUI was descheduled.
	for (int attempt = 0; attempt < 3; ++attempt)
	{
		const int end = source.count.load();
		const int start = std::max(0, end - PreviewBins);
		peaks.resize(end - start);
		for (int i = start; i < end; ++i) { peaks[i - start] = source.bins[i % source.bins.size()].load(); }
		if (end == source.count.load()) { return peaks; }
	}
	return {};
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

QString VocalRecorder::validatePair(const QString& a, const QString& b, const QStringList& inputs)
{
	const auto key = [](const QString& name) {
		return name.simplified().normalized(QString::NormalizationForm_C).toCaseFolded();
	};
	const auto first = key(a);
	const auto second = key(b);
	if (first.isEmpty() || second.isEmpty() || first == second)
	{
		return QCoreApplication::translate("VocalRecorder",
			"Choose two different inputs by name. The Windows default cannot be paired.");
	}
	for (const auto& name : {a, b})
	{
		if (const auto error = validateDevice(name, inputs); !error.isEmpty()) { return error; }
		const auto label = key(name);
		if (std::count_if(inputs.begin(), inputs.end(), [&](const auto& item) { return key(item) == label; }) != 1)
		{
			return QCoreApplication::translate("VocalRecorder", "Input names are ambiguous. Rename them in Windows.");
		}
	}
	return {};
}

QString VocalRecorder::validateFormat(const SDL_AudioSpec& spec, Input input)
{
	if (spec.channels != 1 && spec.channels != 2)
	{
		return QCoreApplication::translate("VocalRecorder",
			"The input reports %1 channels. Choose a mono or stereo recording device in Windows.")
			.arg(static_cast<int>(spec.channels));
	}
	if (spec.channels == 1 && (input == Input::Right || input == Input::Split))
	{
		return QCoreApplication::translate("VocalRecorder",
			"This microphone has only one channel. Choose Mono mix or Left only.");
	}
	if (input != Input::Mix && input != Input::Left && input != Input::Right && input != Input::Split)
	{
		return QCoreApplication::translate("VocalRecorder", "Select a valid microphone channel.");
	}
	if (spec.freq != SampleRate || spec.format != AUDIO_F32SYS || !spec.samples)
	{
		return QCoreApplication::translate("VocalRecorder",
			"SDL could not supply 48 kHz floating-point audio. Check the input format in Windows.");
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
		self.closeGate();
	}
#endif
	return 1;
}

bool VocalRecorder::start(const QString& device, Input input, const QString& directory)
{
	return prepare(device, input, directory) && begin();
}

void VocalRecorder::linkPair(VocalRecorder& other)
{
	m_peer = &other;
	other.m_peer = this;
	m_gate = other.m_gate = &m_pairGate;
}

bool VocalRecorder::startPair(const QString& device, Input input, const QString& directory,
	VocalRecorder& other, const QString& otherDevice, Input otherInput)
{
	if (m_device || m_stopped) { return false; }
	const auto refuse = [&](const QString& reason) {
		stop();
		m_result.error = reason;
		return false;
	};
	if (this == &other || other.m_device || other.m_stopped || other.m_monitor)
	{
		return refuse(QCoreApplication::translate("VocalRecorder",
			"Pairing requires a separate unused recorder. Monitor only the first input."));
	}
	if (input == Input::Split || otherInput == Input::Split || m_framesPerPass != 0 || other.m_framesPerPass != 0)
	{
		return refuse(QCoreApplication::translate("VocalRecorder",
			"Turn off looping and choose a mono channel for each of the two inputs."));
	}
	if (const auto error = validatePair(device, otherDevice, inputNames()); !error.isEmpty()) { return refuse(error); }

	// Each callback writes to its own ring. Both devices start paused and
	// must successfully unpause before either callback can commit samples.
	linkPair(other);
	if (!prepare(device, input, directory))
	{
		return refuse(QCoreApplication::translate("VocalRecorder", "Input A could not start. %1").arg(stop().error));
	}
	if (!other.prepare(otherDevice, otherInput, directory))
	{
		return refuse(QCoreApplication::translate("VocalRecorder", "Input B could not start. %1").arg(other.stop().error));
	}
	auto priming = Gate::Priming;
	if (!begin() || !other.begin() || !m_pairGate.compare_exchange_strong(priming, Gate::Live))
	{
		return refuse(QCoreApplication::translate("VocalRecorder",
			"One of the inputs stopped during startup. Check both devices and try again."));
	}
	return true;
}

bool VocalRecorder::prepare(const QString& device, Input input, const QString& directory)
{
	if (m_device || m_stopped) { return false; }
	if (m_framesPerPass < 0 || (input == Input::Split && m_requestedPasses > MaxPasses / 2))
	{
		m_result.error = QCoreApplication::translate("VocalRecorder",
			"Check loop length, pass count and input delay. The session must fit within ten minutes and 100 WAVs.");
		stop();
		return false;
	}
	if (input == Input::Split && !m_requestedPasses) { m_sessionLimit = endOfPass(MaxPasses / 2 - 1); }

	// SDL2-compat can perform an implicit downmix even with channel changes
	// allowed, so request the preferred layout wherever SDL can report one.
	// SDL's disk driver reads headerless raw files in the requested format.
	const bool rawFile = qstrcmp(SDL_GetCurrentAudioDriver(), "disk") == 0;
	SDL_AudioSpec preferred{};
	// The dialog's device list may be stale. Never retry a named device as
	// nullptr or let an ambiguous name silently pick the first match.
	if (!device.isEmpty())
	{
		const auto inputs = inputNames();
		m_result.error = validateDevice(device, inputs);
		if (!m_result.error.isEmpty())
		{
			stop();
			return false;
		}
#if SDL_VERSION_ATLEAST(2, 0, 16)
		if (!rawFile && SDL_GetAudioDeviceSpec(inputs.indexOf(device), 1, &preferred) != 0) { preferred = {}; }
#endif
	}
#if SDL_VERSION_ATLEAST(2, 24, 0)
	else if (!rawFile && SDL_GetDefaultAudioInfo(nullptr, &preferred, 1) != 0) { preferred = {}; }
#endif

	if (input == Input::Split && !rawFile && !preferred.channels)
	{
		m_result.error = QCoreApplication::translate("VocalRecorder",
			"Cannot confirm two input channels. Select a named stereo input or use Mono mix.");
		stop();
		return false;
	}

	SDL_AudioSpec desired{};
	desired.freq = SampleRate;
	desired.format = AUDIO_F32SYS;
	desired.channels = preferred.channels ? preferred.channels : 2;
	desired.samples = 512;
	desired.callback = capture;
	desired.userdata = this;
	m_result.error = validateFormat(desired, input);
	if (!m_result.error.isEmpty())
	{
		stop();
		return false;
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
	const auto name = device.toUtf8();
	// SDL must convert the device rate and PCM format to the fixed WAV format.
	// A legacy backend without a preferred spec can still offer native mono.
	SDL_AudioSpec actual{};
	m_device = SDL_OpenAudioDevice(name.isEmpty() ? nullptr : name.constData(), 1, &desired, &actual,
		rawFile ? 0 : SDL_AUDIO_ALLOW_CHANNELS_CHANGE);
	if (!m_device)
	{
		const auto error = QString::fromUtf8(SDL_GetError());
		stop(); // Join the writer and remove its empty temporary file before setting the error.
		m_result.error = QCoreApplication::translate("VocalRecorder",
			"Could not open the microphone. Check the device and Windows microphone permissions.\n%1").arg(error);
		return false;
	}
	SDL_AddEventWatch(watchDevice, this);
	const auto formatError = validateFormat(actual, input);
	if (!formatError.isEmpty())
	{
		stop();
		m_result.error = formatError;
		return false;
	}
	m_channels.store(actual.channels);
	return true;
}

bool VocalRecorder::begin()
{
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
	if (length == 0 || (self.m_gate && self.m_gate->load() != Gate::Live)) { return; }
	const auto arrival = std::chrono::steady_clock::now();
	const auto channels = self.m_channels.load();
	const int frameBytes = static_cast<int>(channels * sizeof(float));
	const auto frames = static_cast<std::size_t>(std::max(0, length) / frameBytes);
	self.m_received += frames;
	if (self.m_captureEnd.load(std::memory_order_relaxed) != CaptureEnd::None
		|| self.m_deviceLost.load() || self.m_finished.load() || self.m_stopped.load()) { return; }
	if (!bytes || length < 0 || length % frameBytes || reinterpret_cast<std::uintptr_t>(bytes) % alignof(float))
	{
		self.endCapture(CaptureEnd::Malformed);
		return;
	}

	// Reject an entire packet on overflow. Only the take limit can intentionally
	// split a packet. Never splice the two sides of a dropout together.
	const auto count = std::min(frames, self.m_sessionLimit - self.m_accepted);
	if (count > self.m_audio.free() / channels)
	{
		self.endCapture(CaptureEnd::Overrun);
		return;
	}
	const auto* samples = reinterpret_cast<const float*>(bytes);
	const auto written = self.m_audio.write(samples, count * channels);
	self.m_accepted += written / channels;
	if (written)
	{
		const auto us = std::chrono::duration_cast<std::chrono::microseconds>(arrival.time_since_epoch()).count();
		self.m_timing.observe(us, written / channels, self.m_accepted);
	}
	if (self.m_monitor && written) { self.m_monitor->push(samples, written / channels, channels); }
	if (written != count * channels) { self.endCapture(CaptureEnd::Overrun); }
	else if (self.m_accepted == self.m_sessionLimit) { self.endCapture(CaptureEnd::Limit); }
}

void VocalRecorder::Preview::add(float magnitude)
{
	peak = std::max(peak, magnitude);
	if (++frames == SampleRate / 50)
	{
		const int index = count.load();
		bins[index % bins.size()].store(peak);
		count.store(index + 1);
		peak = 0.f;
		frames = 0;
	}
}

void VocalRecorder::writeTake(QString directory, Input input, std::promise<bool> ready)
try
{
	const bool split = input == Input::Split;
	const int outputs = split ? 2 : 1;
	const int source = !m_gate ? -1 : m_gate == &m_pairGate ? 0 : 1;
	const int passes = m_framesPerPass > 0 ? MaxPasses / outputs : 1;
	m_result.takes.reserve(passes * outputs);
	std::array<std::array<float, 4096>, 2> audio;
	float leftPeak = 0.f;
	float rightPeak = 0.f;
	double stereoEnergy = 0.;
	double mixEnergy = 0.;

	const auto waitForAudio = [this] {
		for (;;)
		{
			// Observe the end signal before checking for the final callback's data.
			const bool stopped = m_stopped.load() || m_captureEnd.load() != CaptureEnd::None;
			if (!m_reader.empty()) { return true; }
			if (stopped) { return false; }
			std::this_thread::sleep_for(std::chrono::milliseconds(4));
		}
	};

	for (int pass = 0; pass < passes; ++pass)
	{
		// Open the first files before activating the microphone. Later passes
		// wait for at least one frame to avoid an empty file at an exact stop.
		if (pass && !waitForAudio()) { break; }
		std::array<VocalTakeWriter, 2> writers;
		for (int ch = 0; ch < outputs; ++ch)
		{
			if (!writers[ch].open(directory, SampleRate, passes > 1 ? pass : -1, split ? ch : -1, source))
			{
				closeGate();
				m_result.error = writers[ch].errorString();
				if (!pass) { ready.set_value(false); }
				m_finished.store(true);
				return;
			}
		}
		if (!pass) { ready.set_value(true); }

		const int start = m_result.frames;
		const int end = static_cast<int>(endOfPass(pass));
		while (m_result.frames < end && waitForAudio())
		{
			int count;
			float peak = 0.f;
			{
				const auto channels = m_channels.load();
				const auto remaining = std::min<std::size_t>(audio[0].size(), end - m_result.frames);
				const auto samples = m_reader.read_max(channels * remaining);
				count = static_cast<int>(samples.size() / channels);
				for (int i = 0; i < count; ++i)
				{
					if (channels == 1) { audio[0][i] = samples[i]; }
					else
					{
						const float left = samples[2 * i];
						const float right = samples[2 * i + 1];
						leftPeak = std::max(leftPeak, std::abs(left));
						rightPeak = std::max(rightPeak, std::abs(right));
						if (input == Input::Mix)
						{
							audio[0][i] = (left + right) * 0.5f;
							stereoEnergy += left * left + right * right;
							mixEnergy += audio[0][i] * audio[0][i];
						}
						else
						{
							audio[0][i] = input == Input::Right ? right : left;
							if (split) { audio[1][i] = right; }
						}
					}
					for (int ch = 0; ch < outputs; ++ch)
					{
						const auto magnitude = std::abs(audio[ch][i]);
						peak = std::max(peak, magnitude);
						m_preview[ch].add(magnitude);
					}
				}
			} // Release the ring space before potentially slow disk I/O.
			bool written = true;
			for (int ch = 0; ch < outputs; ++ch)
			{
				if (!writers[ch].write(audio[ch].data(), count)) { written = false; }
			}
			if (!written) { closeGate(); break; }

			// Advice may change as more audio arrives. Never adjust gain or
			// channel selection during a take, even if the first bar is silent.
			auto issue = ChannelIssue::None;
			if (leftPeak > QuietPeak && rightPeak <= QuietPeak && input != Input::Left)
			{
				issue = split ? ChannelIssue::SilentRight : ChannelIssue::LeftOnly;
			}
			else if (rightPeak > QuietPeak && leftPeak <= QuietPeak && input != Input::Right)
			{
				issue = split ? ChannelIssue::SilentLeft : ChannelIssue::RightOnly;
			}
			else if (leftPeak > QuietPeak && rightPeak > QuietPeak && mixEnergy < 0.005 * stereoEnergy)
			{
				issue = ChannelIssue::Cancellation;
			}
			m_channelIssue.store(issue);
			m_result.frames += count;
			m_frames.store(m_result.frames);
			m_result.peak = std::max(m_result.peak, peak);
			if (peak > m_peak.load()) { m_peak.store(peak); }
		}

		// Always finalize both sides and retain every playable prefix. If only
		// one side failed, count the common duration but keep its partner intact.
		int common = end - start;
		for (int ch = 0; ch < outputs; ++ch)
		{
			auto& writer = writers[ch];
			if (!writer.finish())
			{
				if (!m_result.error.isEmpty()) { m_result.error += '\n'; }
				m_result.error += writer.errorString();
			}
			const auto frames = static_cast<int>(writer.framesWritten());
			common = std::min(common, frames);
			const auto path = writer.filePath();
			if (!path.isEmpty())
			{
				m_result.takes.push_back(Take{path, frames, pass, ch});
				if (m_result.path.isEmpty()) { m_result.path = path; }
			}
		}
		m_result.frames = start + common;
		m_frames.store(m_result.frames);
		if (!m_result.error.isEmpty() || m_result.frames < end || end == static_cast<int>(m_sessionLimit)) { break; }
	}
	m_result.channelWarning = channelWarning();
	closeGate();
	m_finished.store(true);
}
catch (...)
{
	// Never allow an exception to escape a worker thread. If startup failed,
	// destroying the unsatisfied promise also releases the waiting owner.
	m_result.error = QStringLiteral("The recording writer stopped unexpectedly.");
	closeGate();
	m_finished.store(true);
}

QString VocalRecorder::channelWarning() const
{
	switch (m_channelIssue.load())
	{
	case ChannelIssue::LeftOnly:
		return QCoreApplication::translate("VocalRecorder", "Only the left input has signal. Choose Left only for full level.");
	case ChannelIssue::RightOnly:
		return QCoreApplication::translate("VocalRecorder", "Only the right input has signal. Choose Right only for full level.");
	case ChannelIssue::Cancellation:
		return QCoreApplication::translate("VocalRecorder",
			"The inputs nearly cancel in Mono mix. Choose Left only or Right only and record again.");
	case ChannelIssue::SilentLeft:
		return QCoreApplication::translate("VocalRecorder", "The left input is silent. Check its connection and gain.");
	case ChannelIssue::SilentRight:
		return QCoreApplication::translate("VocalRecorder", "The right input is silent. Check its connection and gain.");
	case ChannelIssue::None: return {};
	}
	return {};
}

bool VocalRecorder::interrupted() const
{
	if (m_device && m_started && SDL_GetAudioDeviceStatus(m_device) != SDL_AUDIO_PLAYING)
	{
		m_deviceLost.store(true);
		closeGate();
	}
	return m_deviceLost.load() || m_captureEnd.load() != CaptureEnd::None || m_finished.load()
		|| (m_gate && m_gate->load() == Gate::Closed);
}

void VocalRecorder::closeInput()
{
	if (m_device)
	{
		interrupted(); // Latch a device fault even if Stop beats the next UI poll.
		SDL_DelEventWatch(watchDevice, this);
		SDL_CloseAudioDevice(m_device); // waits for any callback in progress
		m_device = 0;
	}
	m_stopped.store(true);
}

void VocalRecorder::stopPair(VocalRecorder& other)
{
	if (m_peer != &other) { return; }
	// Close both inputs before waiting for either disk flush. Detaching the
	// peer links here also makes destruction or stop() on either side safe.
	closeGate();
	closeInput();
	other.closeInput();
	m_peer = other.m_peer = nullptr;
	stop();
	other.stop();
	m_gate = other.m_gate = nullptr;
}

VocalRecorder::Result VocalRecorder::stop()
{
	if (m_peer) { stopPair(*m_peer); }
	if (m_finalized) { return m_result; }
	closeInput();
	if (m_worker.joinable()) { m_worker.join(); }
	m_finalized = true;
	m_result.timing = m_timing;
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
		if (m_requestedPasses) { break; } // Intentional end, including a split inside an SDL packet.
		reason = m_sessionLimit < m_frameLimit
			? QCoreApplication::translate("VocalRecorder", "Recording stopped at the limit of %1 WAV files.").arg(MaxPasses)
			: QCoreApplication::translate("VocalRecorder",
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
