// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef LMMS_VOCAL_RECORDER_H
#define LMMS_VOCAL_RECORDER_H

#include <atomic>
#include <future>
#include <thread>

#include <QString>
#include <QStringList>
#include <SDL2/SDL_audio.h>
#include <SDL2/SDL_events.h>

#include "LocklessRingBuffer.h"

namespace lmms {

// One instance per take. Only the SDL callback writes to the ring and only the
// file worker reads it. All public methods run on the owning (GUI) thread.
class VocalRecorder
{
public:
	enum class Input { Mix, Left, Right };
	struct Result
	{
		QString path;
		QString error;
		int frames = 0; // Complete mono frames written, including a recoverable prefix.
		float peak = 0;
		// Whole input frames. A disk failure can leave frames < acceptedFrames.
		quint64 receivedFrames = 0;
		quint64 acceptedFrames = 0;
		quint64 rejectedFrames = 0;
		QString channelWarning; // Advice for a new take. The recorded gain is never changed automatically.
	};

	static constexpr int SampleRate = 48000;
	static constexpr int MaxSeconds = 600;
	// A muted USB microphone can deliver dither instead of literal zeros.
	static constexpr float QuietPeak = 0.000032f; // about -90 dBFS

	VocalRecorder() = default;
	~VocalRecorder();
	VocalRecorder(const VocalRecorder&) = delete;
	VocalRecorder& operator=(const VocalRecorder&) = delete;

	// Empty device name explicitly requests the system default.
	bool start(const QString& device, Input input, const QString& directory);
	Result stop();
	bool interrupted() const;
	int inputChannels() const { return m_started ? static_cast<int>(m_channels.load()) : 0; }
	QString channelWarning() const;
	int frames() const { return m_frames.load(); }
	float takePeak() { return m_peak.exchange(0.f); }

private:
	friend class VocalRecorderTest;
	friend class VocalBufferTest;
	friend class VocalLongTakeTest;
	explicit VocalRecorder(std::size_t frameLimit) : m_frameLimit(frameLimit) {}
	enum class CaptureEnd { None, Overrun, Malformed, Limit };
	enum class ChannelIssue { None, LeftOnly, RightOnly, Cancellation };
	static_assert(std::atomic<CaptureEnd>::is_always_lock_free && std::atomic<bool>::is_always_lock_free
		&& std::atomic<std::size_t>::is_always_lock_free);

	static void SDLCALL capture(void* user, Uint8* bytes, int length) noexcept;
	static int SDLCALL watchDevice(void* user, SDL_Event* event) noexcept;
	static QString validateDevice(const QString& name, const QStringList& inputs);
	static QString validateFormat(const SDL_AudioSpec& spec, Input input);
	void writeTake(QString directory, Input input, std::promise<bool> ready);

	// Mono or interleaved stereo. The format is fixed before unpausing capture.
	std::atomic<std::size_t> m_channels{2};
	LocklessRingBuffer<float> m_audio{1 << 19};
	LocklessRingBufferReader<float> m_reader{m_audio};
	const std::size_t m_frameLimit = SampleRate * MaxSeconds;
	// Only the producer touches these until SDL_CloseAudioDevice returns.
	quint64 m_received = 0;
	std::size_t m_accepted = 0;
	std::atomic<CaptureEnd> m_captureEnd{CaptureEnd::None};
	mutable std::atomic<bool> m_deviceLost{false};
	SDL_AudioDeviceID m_device = 0;
	bool m_started = false;
	bool m_finalized = false;
	std::atomic<bool> m_stopped{false};
	std::atomic<bool> m_finished{false};
	std::atomic<ChannelIssue> m_channelIssue{ChannelIssue::None};
	std::atomic<int> m_frames{0};
	std::atomic<float> m_peak{0};
	std::thread m_worker;
	Result m_result; // Read only after the writer has joined.
};

} // namespace lmms

#endif
